/* map renderer: full redraws, incremental repaints, sprites, railways, cursor
 *
 * Everything is drawn straight into video memory (single buffer). Each frame:
 *   0. if the camera moved, slide the picture already on screen (a block
 *      copy) and paint only the strips that came into view
 *   1. repaint the map under sprites that moved, the cursor and changed
 *      buildings (paint_rect: row by row, one colour lookup per tile span)
 *   2. repaint tiles whose owner changed (and their neighbours: borders)
 *   3. draw every visible sprite from pre-built masks */
#include <string.h>
#include <time.h>
#include "ui.h"

int camx, camy;
uint8_t zoom = 2;
uint16_t curx, cury;
uint8_t vy0 = 12, vh = 206;
uint8_t nukeRing;
int16_t r_sel = -1;

#define VRAM ((uint8_t *)0xD40000)

/* tile -> colour; src/asm/preview.s indexes it by its low address byte */
uint8_t colLUT[256] __attribute__((aligned(256)));
/* read by the assembly (src/asm/draw.s) */
uint8_t zsh;           /* log2(zoom) */
uint8_t railLo, railN; /* rail mark inside big tiles: offset and size */
bool railOn;           /* any railway to draw */

/* tiles whose owner changed since the last frame (each frame takes them all) */
#define DQ 1024
static tile_t dq[DQ];
static unsigned dqn;
#define SQ 32
static tile_t sq[SQ];
static uint8_t sqn;
static bool fullReq;
static int drawnCamX, drawnCamY; /* camera of the picture in video memory */

static tile_t drawnAt[MAX_UNITS];
static uint8_t drawnType[MAX_UNITS];
static uint8_t drawnLevel[MAX_UNITS];
static int curSX = -100, curSY, curRing;

/* ----------------------------------------------------------- palette --- */
static const uint8_t nationRGB[20][3] = {
    {255, 150, 0}, {250, 220, 40}, {170, 60, 200}, {0, 190, 190}, {255, 105, 180},
    {120, 70, 30}, {60, 120, 255}, {20, 130, 60}, {190, 255, 90}, {130, 0, 60},
    {255, 190, 150}, {90, 90, 200}, {0, 230, 130}, {200, 120, 255}, {160, 160, 40},
    {255, 80, 120}, {70, 200, 255}, {200, 90, 40}, {110, 40, 140}, {230, 230, 170}};

static void build_masks(void);

/* fixed colours C_BLACK .. C_LOGO3, converted at compile time */
#define RGB(r, g, b) gfx_RGBTo1555(r, g, b)
static const uint16_t baseRGB[C_FILL] = {
    RGB(0, 0, 0), RGB(255, 255, 255), RGB(28, 30, 40), RGB(150, 155, 170),     /* black white panel dim */
    RGB(255, 220, 60), RGB(255, 60, 50), RGB(80, 220, 90), RGB(110, 110, 120), /* yellow red green grey */
    RGB(10, 10, 16), RGB(255, 150, 30), RGB(80, 220, 255), RGB(52, 40, 34),    /* void orange cyan rail */
    RGB(40, 44, 58), RGB(24, 110, 220), RGB(240, 130, 40), RGB(20, 70, 36),    /* bar bg, bar, bar out, dk green */
    RGB(22, 42, 92), RGB(40, 72, 124), RGB(150, 190, 110), RGB(186, 176, 116), /* ocean lake plains highland */
    RGB(226, 226, 216), RGB(96, 214, 40), RGB(120, 196, 50), RGB(150, 220, 90), /* mountain, fallout x3 */
    RGB(70, 8, 8), RGB(255, 140, 110), RGB(235, 45, 45), RGB(180, 26, 26),     /* logo: edge, light, red, dark */
    RGB(14, 14, 22), RGB(40, 46, 64), RGB(0, 0, 0), RGB(0, 0, 0),              /* shadow, key cap */
};

void r_palette(void)
{
    uint16_t i;
    memcpy(gfx_palette, baseRGB, sizeof baseRGB);
    for (i = 0; i < 256; i++) {
        uint8_t b = (uint8_t)i, t = (b >> 5) & 3, c;
        if (!t)
            c = (b & T_VOID) ? C_VOID : C_OCEAN;
        else if (b & T_OWNER)
            c = C_FILL + (b & T_OWNER);
        else
            c = (uint8_t)(((b & T_FALL) ? C_FPLAINS : C_PLAINS) + t - 1);
        colLUT[i] = c;
    }
    build_masks();
}

/* palette entry i = c * k / 9 (each of r, g, b); the result also in palRGB
 * (c may be palRGB: each entry is read before it is written) */
static uint8_t palRGB[3];
static void pal(uint8_t i, const uint8_t *c, uint8_t k)
{
    uint8_t j;
    for (j = 0; j < 3; j++) palRGB[j] = (uint8_t)(c[j] * k / 9);
    gfx_palette[i] = gfx_RGBTo1555(palRGB[0], palRGB[1], palRGB[2]);
}

void r_player_colors(void)
{
    /* team colours: yours (red), blue, yellow, green, purple, orange... with
     * each next member of a team a little darker */
    static const uint8_t teamCol[11] = {6, 1, 7, 2, 0, 3, 4, 5, 8, 9, 11};
    static const uint8_t youRGB[3] = {235, 45, 45};
    uint8_t p, n = 0, members[MAXP / 2] = {0}, grey[3];
    for (p = 1; p < MAXP; p++) {
        uint8_t k = 9, t = g_pl[p].team;
        const uint8_t *c;
        if (g_cfg.teams >= 2 && t) {
            c = t == 1 ? youRGB : nationRGB[teamCol[(t - 2) % 11]];
            k = (uint8_t)(9 - members[t]++ % 6);
        } else if (p == HUMAN) {
            c = youRGB;
        } else if (g_pl[p].type == PT_TRIBE) {
            grey[0] = grey[1] = grey[2] = (uint8_t)(100 + (p * 37) % 80);
            c = grey;
        } else
            c = nationRGB[n++ % 20];
        pal(C_FILL + p, c, k);
        pal(C_BORDER + p, palRGB, 5); /* border: the fill, darker */
    }
}

/* ------------------------------------------------------------- tiles --- */
#define DIFF(n, b) (((n) & T_TERR) && (((n) ^ (b)) & T_OWNER))

static int negW;

static void set_zoom_info(void)
{
    negW = -(int)g_W;
    zsh = zoom == 8 ? 3 : (zoom == 4 ? 2 : (zoom == 2 ? 1 : 0));
    railLo = zoom >> 2;
    railN = zoom >> 1;
}


/* colour of a map tile: terrain or owner, darker on borders */
#define TILE_COLOR(mp, c)                                                             \
    do {                                                                              \
        uint8_t b_ = *(mp);                                                           \
        c = colLUT[b_];                                                               \
        if (c >= C_FILL && (DIFF((mp)[1], b_) || DIFF((mp)[-1], b_) ||                 \
                            DIFF((mp)[g_W], b_) || DIFF((mp)[negW], b_)))             \
            c += 32;                                                                  \
    } while (0)

/* The assembly computes the colours itself and reads railways from
 * g_mem->railbits; its view of the palette layout and of the tile bits: */
_Static_assert(C_VOID == 8 && C_RAIL == 11 && C_OCEAN == 16 && C_PLAINS == 18 && C_FPLAINS == 21,
               "draw.s colours");
_Static_assert(C_FILL == 32 && C_BORDER == 64 && T_OWNER == 0x1F && T_TERR == 0x60 && T_FALL == 0x80,
               "draw.s tile colours");
_Static_assert(offsetof(sim_mem_t, railbits) == 0 && sizeof(tile_t) == 2 && SCR_W == 320, "draw.s");

/* tiles already repainted this frame (direct-mapped, by low bits) */
tile_t paintedT[64];

#if defined(CF_NOASM) || defined(CF_SELFTEST)
/* Repaint the map inside a screen rectangle (inclusive, viewport coords).
 * Walks each pixel row tile span by tile span: one colour lookup per tile. */
static void paint_rect_c(int x0, int y0, int x1, int y1)
{
    bool lastRail = false;
    int y, w, tc0, my;
    uint8_t *rowp, xoff0, yoff;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= SCR_W) x1 = SCR_W - 1;
    if (y1 >= vh) y1 = vh - 1;
    if (x0 > x1 || y0 > y1) return;
    w = x1 - x0 + 1;
    rowp = VRAM + (unsigned)(vy0 + y0) * SCR_W + x0;
    tc0 = camx + (x0 >> zsh);
    xoff0 = (uint8_t)(x0 & (zoom - 1));
    my = camy + (y0 >> zsh);
    yoff = (uint8_t)(y0 & (zoom - 1));
    if (zoom == 1) {
        /* one pixel per tile: a straight walk along each row */
        int xin0 = tc0 < 0 ? -tc0 : 0, xin1 = (int)g_W - tc0;
        if (xin0 > w) xin0 = w;
        if (xin1 > w) xin1 = w;
        if (xin1 < xin0) xin1 = xin0;
        for (y = y0; y <= y1; y++, rowp += SCR_W, my++) {
            const uint8_t *mp;
            uint8_t *d = rowp + xin0;
            int k;
            if (my < 0 || my >= (int)g_H || xin0 >= xin1) {
                memset(rowp, C_VOID, w);
                continue;
            }
            if (xin0) memset(rowp, C_VOID, xin0);
            if (xin1 < w) memset(rowp + xin1, C_VOID, w - xin1);
            mp = g_map + g_rowStart[my] + tc0 + xin0;
            for (k = xin0; k < xin1; k++, mp++) {
                uint8_t c;
                TILE_COLOR(mp, c);
                if (railOn && bitget(g_railbits, (tile_t)(mp - g_map))) c = C_RAIL;
                *d++ = c;
            }
        }
        return;
    }
    for (y = y0; y <= y1; y++, rowp += SCR_W) {
        bool railRow = zoom > 2 && (uint8_t)(yoff - railLo) < railN;
        if (y > y0 && yoff && railRow == lastRail)
            memcpy(rowp, rowp - SCR_W, w); /* same tile row, same rail band: as above */
        else if (my < 0 || my >= (int)g_H)
            memset(rowp, C_VOID, w);
        else {
            tile_t rowT = g_rowStart[my];
            const uint8_t *mp = g_map + rowT + tc0;
            uint8_t *d = rowp;
            int mx = tc0, left = w;
            uint8_t span = (uint8_t)(zoom - xoff0), inPos = xoff0;
            while (left > 0) {
                uint8_t c;
                bool rail = false;
                if (span > left) span = (uint8_t)left;
                if (mx < 0 || mx >= (int)g_W)
                    c = C_VOID;
                else {
                    TILE_COLOR(mp, c);
                    if (railOn && bitget(g_railbits, (tile_t)(rowT + mx))) {
                        if (zoom <= 2)
                            c = C_RAIL;
                        else
                            rail = railRow;
                    }
                }
                switch (span) { /* short runs: stores beat a memset call */
                case 1: *d = c; break;
                case 2: d[0] = d[1] = c; break;
                default: memset(d, c, span);
                }
                if (span > 1) {
                    if (rail) {
                        /* rail mark: pixels railLo .. railLo+railN-1 of the tile */
                        uint8_t k;
                        for (k = 0; k < span; k++)
                            if ((uint8_t)(inPos + k - railLo) < railN) d[k] = C_RAIL;
                    }
                }
                d += span;
                left -= span;
                mp++;
                mx++;
                inPos = 0;
                span = zoom;
            }
        }
        lastRail = railRow;
        if (++yoff == zoom) {
            yoff = 0;
            my++;
        }
    }
}

/* repaint one map tile (x, y) unless it was already repainted this frame */
static void repaint_tile_c(int x, int y, tile_t t)
{
    int sx, sy;
    u16b_t u;
    uint8_t slot;
    u.v = t;
    slot = u.b[0] & 63;
    if (paintedT[slot] == t) return;
    paintedT[slot] = t;
    sx = (x - camx) << zsh;
    sy = (y - camy) << zsh;
    if (sx < 0 || sx >= SCR_W || sy < 0 || sy >= vh) return;
    if (sy + zoom > vh) {
        /* cut by the bottom of the view */
        paint_rect_c(sx, sy, sx + zoom - 1, sy + zoom - 1);
        return;
    }
    {
        /* a whole tile: one colour, zoom x zoom pixels, rail mark in the middle */
        uint8_t c, k, *d = VRAM + (unsigned)(sy + vy0) * SCR_W + sx;
        bool rail = false;
        const uint8_t *mp = g_map + t;
        if (x < 0 || y < 0 || x >= (int)g_W || y >= (int)g_H)
            c = C_VOID;
        else {
            TILE_COLOR(mp, c);
            if (railOn && bitget(g_railbits, t)) {
                if (zoom <= 2)
                    c = C_RAIL;
                else
                    rail = true;
            }
        }
        switch (zoom) {
        case 1:
            *d = c;
            break;
        case 2:
            d[0] = d[1] = d[SCR_W] = d[SCR_W + 1] = c;
            break;
        default:
            for (k = 0; k < zoom; k++, d += SCR_W) {
                memset(d, c, zoom);
                if (rail && (uint8_t)(k - railLo) < railN) memset(d + railLo, C_RAIL, railN);
            }
        }
    }
}
#endif
#ifdef CF_NOASM
#define paint_rect paint_rect_c
#define repaint_tile repaint_tile_c
#else
/* the same in assembly, src/asm/draw.s */
void paint_rect(int x0, int y0, int x1, int y1);
void repaint_tile(int x, int y, tile_t t);
#endif

/* repaint neighbour (x, y) = n of a tile whose owner changed if its border
 * shading can change: owned land on the map (the colour of any other tile
 * does not depend on its neighbours, so it is still right on screen) */
static void repaint_neighbour(int x, int y, tile_t n)
{
    if ((unsigned)x < g_W && (unsigned)y < g_H && colLUT[g_map[n]] >= C_FILL) repaint_tile(x, y, n);
}

void ui_dirty(tile_t t)
{
    if (dqn >= DQ) {
        fullReq = true;
        return;
    }
    dq[dqn++] = t;
}

void ui_dirty_unit(tile_t t)
{
    if (sqn >= SQ) {
        fullReq = true;
        return;
    }
    sq[sqn++] = t;
}

/* ----------------------------------------------------------- sprites --- */
/* (as fast in C as in assembly: measured) */
__attribute__((noinline)) static void px(int x, int y, uint8_t c)
{
    if ((unsigned)x < SCR_W && (unsigned)y < vh) VRAM[(unsigned)(y + vy0) * SCR_W + x] = c;
}

__attribute__((noinline)) static void fill(int x0, int y0, int w, int h, uint8_t c)
{
    uint8_t *p;
    int x1 = x0 + w, y1 = y0 + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SCR_W) x1 = SCR_W;
    if (y1 > vh) y1 = vh;
    w = x1 - x0;
    h = y1 - y0;
    if (w <= 0 || h <= 0) return;
    p = VRAM + (unsigned)(y0 + vy0) * SCR_W + x0;
    while (h--) {
        memset(p, c, w);
        p += SCR_W;
    }
}

/* square outline, side n */
static void outline(int x, int y, int n, uint8_t c)
{
    fill(x, y, n, 1, c);
    fill(x, y + n - 1, n, 1, c);
    fill(x, y, 1, n, c);
    fill(x + n - 1, y, 1, n, c);
}

/* 7x7 glyphs, one byte per row, bit 6 = left: first the ships (a transport
 * boat is an "x", a trade ship a dot, a warship a "+"), then the structures */
#define SHIPS 3
static const uint8_t glyph[SHIPS + 6][7] = {
    {0x00, 0x22, 0x36, 0x1C, 0x36, 0x22, 0x00}, /* transport boat */
    {0x00, 0x00, 0x1C, 0x1C, 0x1C, 0x00, 0x00}, /* trade ship */
    {0x1C, 0x1C, 0x7F, 0x7F, 0x7F, 0x1C, 0x1C}, /* warship */
    {0x03, 0x33, 0x3B, 0x3F, 0x7F, 0x55, 0x7F}, /* city: skyline */
    {0x7F, 0x7F, 0x7F, 0x3E, 0x3E, 0x1C, 0x08}, /* defense post: shield */
    {0x08, 0x1C, 0x08, 0x08, 0x49, 0x2A, 0x1C}, /* port: anchor */
    {0x40, 0x40, 0x49, 0x5B, 0x7F, 0x55, 0x7F}, /* factory: chimney + saw roof */
    {0x08, 0x1C, 0x1C, 0x1C, 0x3E, 0x5D, 0x49}, /* silo: rocket */
    {0x41, 0x22, 0x14, 0x08, 0x1C, 0x3E, 0x7F}, /* SAM: radar */
};

/* pre-built 9x9 masks, in the order of the glyphs: glyph pixel (x, y) is
 * mask pixel (x + 1, y + 1), centre (4, 4). Ships: 0 = transparent, 1 =
 * black outline, 2 = body colour; structure badges: 0 = black frame, 1 =
 * background, 2 = glyph */
#define SM 9
static uint8_t mask[SHIPS + 6][SM][SM];
#define SHIP_MASK(type) mask[(type) - U_BOAT]
#define STRUCT_MASK(type) mask[SHIPS + (type) - U_CITY]

static void build_masks(void)
{
    const uint8_t *g = glyph[0];
    uint8_t k, x, y;
    for (k = 0; k < SHIPS + 6; k++) {
        uint8_t *m = &mask[k][1][1];
        for (y = 0; y < 7; y++, g++, m += SM)
            for (x = 0; x < 7; x++) {
                uint8_t *q = m + x;
                if (*g & (0x40 >> x)) {
                    *q = 2;
                    if (k < SHIPS) {
                        /* outline around a ship's body (idempotent: no clear needed) */
                        if (!q[-1]) q[-1] = 1;
                        if (!q[1]) q[1] = 1;
                        if (!q[-SM]) q[-SM] = 1;
                        if (!q[SM]) q[SM] = 1;
                    }
                } else if (k >= SHIPS)
                    *q = 1;
            }
    }
}

/* C twins of the assembly (src/asm/draw.s) here and below: used with
 * -DCF_NOASM, compared with it by draw_selftest (-DCF_SELFTEST) */

/* a mask lying inside the view, top-left at (x0, y0): colours indexed by
 * mask value (cols[0] = 0xFF: 0 is transparent); false when not inside */
#if defined(CF_NOASM) || defined(CF_SELFTEST)
static bool blit_in_c(const uint8_t *m, uint8_t w, uint8_t h, int x0, int y0, const uint8_t *cols)
{
    uint8_t x, y, *p;
    if (x0 < 0 || y0 < 0 || x0 + w > SCR_W || y0 + h > vh) return false;
    p = VRAM + (unsigned)(y0 + vy0) * SCR_W + x0;
    for (y = 0; y < h; y++, p += SCR_W)
        for (x = 0; x < w; x++, m++)
            if (*m || cols[0] != 0xFF) p[x] = cols[*m];
    return true;
}
#endif
#ifdef CF_NOASM
#define blit_in blit_in_c
#else
bool blit_in(const uint8_t *m, uint8_t w, uint8_t h, int x0, int y0, const uint8_t *cols);
#endif

/* draw a mask with its top-left at (x0, y0); colours indexed by mask value */
static void blit(const uint8_t *m, uint8_t w, uint8_t h, int x0, int y0, const uint8_t *cols)
{
    uint8_t x, y;
    if (blit_in(m, w, h, x0, y0, cols)) return; /* inside the view */
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++, m++)
            if (*m || cols[0] != 0xFF) px(x0 + x, y0 + y, cols[*m]);
}

/* screen centre of tile t: returns x, sets scr_y, and the tile's column and
 * row scr_tx, scr_ty */
int scr_y, scr_tx, scr_ty;
#if defined(CF_NOASM) || defined(CF_SELFTEST)
static int scr_xy_c(tile_t t)
{
    scr_ty = ty_in(t);
    scr_tx = (int)(t - g_rowStart[scr_ty]);
    scr_y = ((scr_ty - camy) << zsh) + (zoom >> 1);
    return ((scr_tx - camx) << zsh) + (zoom >> 1);
}
#endif
#ifdef CF_NOASM
#define scr_xy_a scr_xy_c
#else
int scr_xy_a(tile_t t);
#endif
#define scr_xy(t, x, y) (*(x) = scr_xy_a(t), *(y) = scr_y)

static void draw_struct(const unit_t *u, int cx, int cy)
{
    uint8_t cols[3];
    cols[0] = C_BLACK;
    cols[1] = C_BORDER + u->owner;
    cols[2] = BUILT(u) ? C_WHITE : C_GREY;
    blit(&STRUCT_MASK(u->type)[0][0], SM, SM, cx - 4, cy - 4, cols);
    if ((u->aux & 1) && BUILT(u)) {
        /* train station: yellow corners */
        px(cx - 4, cy - 4, C_YELLOW);
        px(cx + 4, cy - 4, C_YELLOW);
    }
    if (u->level > 1) {
        uint8_t n = u->level, i;
        int x0 = cx - n + 1;
        fill(x0 - 1, cy + 5, 2 * n + 1, 3, C_BLACK);
        for (i = 0; i < n; i++) px(x0 + 2 * i, cy + 6, C_YELLOW);
    }
}

static void draw_ship(const unit_t *u, int cx, int cy)
{
    uint8_t cols[3];
    if (zoom == 1 && u->type == U_TRADE) {
        /* zoomed all the way out: a 2x2 dot in the owner's colour */
        fill(cx - 1, cy - 1, 2, 2, C_FILL + u->owner);
        return;
    }
    cols[0] = 0xFF; /* transparent */
    cols[1] = C_BLACK;
    cols[2] = C_FILL + u->owner;
    blit(&SHIP_MASK(u->type)[0][0], SM, SM, cx - 4, cy - 4, cols);
    if (u->type == U_TRADE && u->owner != u->orig) px(cx, cy, C_BLACK); /* captured */
    if (u->type == U_WARSHIP) {
        uint8_t max = (uint8_t)WS_MAXHP(u), w = (uint8_t)((u->hp * 9u + max - 1) / max), x;
        if (u->hp < max) {
            fill(cx - 5, cy - 7, 11, 3, C_BLACK);
            fill(cx - 4, cy - 6, w, 1, u->hp * 2 > max ? C_GREEN : C_RED);
        }
        for (x = 0; x < u->level; x++) px(cx - 1 + x, cy, C_YELLOW); /* veterancy */
    }
}

static void sprite(const unit_t *u, int cx, int cy)
{
    if (IS_STRUCT(u->type))
        draw_struct(u, cx, cy);
    else if (IS_SHIP(u->type))
        draw_ship(u, cx, cy);
    else if (u->type == U_TRAIN) {
        fill(cx - 2, cy - 2, 5, 5, C_BLACK);
        fill(cx - 1, cy - 1, 3, 3, C_FILL + u->owner);
    } else if (u->type == U_SHELL)
        fill(cx, cy, 2, 2, C_YELLOW);
    else if (IS_NUKE(u->type)) {
        fill(cx - 1, cy - 2, 3, 5, C_RED);
        fill(cx - 2, cy - 1, 5, 3, C_RED);
        px(cx, cy, u->type == U_MIRV ? C_YELLOW : C_WHITE);
    }
}

static void paint_mark(int x0, int y0, int x1, int y1);

/* midpoint circle with per-pixel clipping, drawn a run of points with the
 * same x at a time; colour 0xFF repaints (and marks) the map under it
 * instead (a call per pixel made aiming a nuke slow) */
#define UNDER 0xFF

/* the ring points (x, a..b) of the first octant and their 7 mirror images:
 * 8 one-pixel-wide runs (vertical on the left and right, horizontal on the
 * top and bottom) */
static void ring_octants(int cx, int cy, int x, int a, int b, uint8_t c)
{
    uint8_t k;
    for (k = 0; k < 8; k++) {
        int s = (k & 1) ? -x : x, lo = (k & 2) ? -b : a, n = b - a + 1;
        int X = cx + s, Y = cy + lo, w = 1, h = n;
        if (k & 4) {
            X = cx + lo;
            Y = cy + s;
            w = n;
            h = 1;
        }
        if (c == UNDER)
            paint_mark(X, Y, X + w - 1, Y + h - 1);
        else
            fill(X, Y, w, h, c);
    }
}

static void ring(int cx, int cy, int r, uint8_t c)
{
    int x = r, y = 0, e = 1 - r, y0 = 0; /* y0: start of the run at this x */
    while (x >= y) {
        y++;
        if (e < 0)
            e += 2 * y + 1;
        else {
            ring_octants(cx, cy, x, y0, y - 1, c);
            y0 = y;
            x--;
            e += 2 * (y - x) + 1;
        }
    }
    if (y0 < y) ring_octants(cx, cy, x, y0, y - 1, c);
}

/* -12 < cx < SCR_W + 12 and the same for cy: one unsigned compare each */
static bool on_screen(int cx, int cy)
{
    return (unsigned)(cx + 11) < SCR_W + 23 && (unsigned)(cy + 11) < (unsigned)vh + 23;
}

/* ---------------------------------------------------- dirty-cell grid --- */
/* The viewport is split into 16x16 pixel cells. A cell is marked when the
 * map under it is repainted (1) or a sprite is drawn in it (2); sprites and
 * the cursor are only redrawn where something changed. */
#define CSH 4
#define CW (SCR_W >> CSH)
#define CH 15
uint8_t dcell[CH][CW];  /* (read by the assembly too) */
bool dirtyAny;          /* some cell is marked this frame */
_Static_assert(CW == 20 && CH == 15 && CSH == 4, "draw.s cells");

#if defined(CF_NOASM) || defined(CF_SELFTEST)
static void mark_c(int x0, int y0, int x1, int y1)
{
    int cx, cy;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= SCR_W) x1 = SCR_W - 1;
    if (y1 >= vh) y1 = vh - 1;
    if (x0 > x1 || y0 > y1) return;
    dirtyAny = true;
    for (cy = y0 >> CSH; cy <= y1 >> CSH; cy++)
        for (cx = x0 >> CSH; cx <= x1 >> CSH; cx++) dcell[cy][cx] = 1;
}

static bool touched_c(int x0, int y0, int x1, int y1)
{
    int cx, cy;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= SCR_W) x1 = SCR_W - 1;
    if (y1 >= vh) y1 = vh - 1;
    if (x0 > x1 || y0 > y1) return false;
    for (cy = y0 >> CSH; cy <= y1 >> CSH; cy++)
        for (cx = x0 >> CSH; cx <= x1 >> CSH; cx++)
            if (dcell[cy][cx]) return true;
    return false;
}
#endif
#ifdef CF_NOASM
#define mark mark_c
#define touched touched_c
#else
void mark(int x0, int y0, int x1, int y1);
bool touched(int x0, int y0, int x1, int y1);
#endif

/* repaint the map in a rectangle and mark its cells */
static void paint_mark(int x0, int y0, int x1, int y1)
{
    paint_rect(x0, y0, x1, y1);
    mark(x0, y0, x1, y1);
}

/* "the box": the screen rectangle (viewport coords, inclusive) of the
 * sprite or cursor at hand, set by box_at / cursor_box; the box_* calls
 * spare each caller passing its four corners */
static int bx0, by0, bx1, by1;
static void box_at(int cx, int cy, const int8_t *ext) /* ext: left, top, right, bottom of (cx, cy) */
{
    bx0 = cx + ext[0];
    by0 = cy + ext[1];
    bx1 = cx + ext[2];
    by1 = cy + ext[3];
}
static bool box_touched(void) { return touched(bx0, by0, bx1, by1); }
static void box_mark(void) { mark(bx0, by0, bx1, by1); }
static void box_paint(void) { paint_mark(bx0, by0, bx1, by1); }

#ifdef CF_PERF
uint8_t g_perfNb, g_perfNm;
#endif

static uint8_t drawnHi; /* every sprite on screen came from a slot below this */
/* slot of the selection box drawn last frame; 0xFF = none (r_sel = -1 as a
 * byte: slots are below MAX_UNITS) */
static uint8_t lastSel = 0xFF;
_Static_assert(MAX_UNITS < 0xFF, "selection slots");

/* screen extent of a sprite around its centre: left, top, right, bottom */
static const int8_t spriteBox[U_TYPES][4] = {
    {0, 0, 0, 0},
    {-9, -4, 9, 7}, {-9, -4, 9, 7}, {-9, -4, 9, 7}, /* buildings: badge, level */
    {-9, -4, 9, 7}, {-9, -4, 9, 7}, {-9, -4, 9, 7}, /* bar below (all alike) */
    {-3, -3, 3, 3},   /* boat */
    {-2, -2, 2, 2},   /* trade ship */
    {-5, -7, 5, 4},   /* warship (health bar above) */
    {-2, -2, 2, 2},   {-2, -2, 2, 2},   {-2, -2, 2, 2}, /* missiles */
    {0, 0, 1, 1},     /* shell */
    {-2, -2, 2, 2},   /* train */
    {0, 0, 0, 0},
};

/* the box of a sprite, or of the selection outline around it */
static void sprite_box(uint8_t type, bool sel, int cx, int cy)
{
    static const int8_t selBox[4] = {-8, -8, 8, 8};
    box_at(cx, cy, sel ? selBox : spriteBox[type]);
}

/* Draw sprites: buildings first, then everything that moves, each in slot
 * order. A sprite is drawn when it moved or changed, or when the map or an
 * earlier sprite was painted where it stands (all = everything). */
static void overlays(bool all)
{
    uint8_t i, hi = g_unHi, sel = (uint8_t)r_sel;
    const unit_t *u;
    PERF_START();
#ifdef CF_PERF
    g_perfNb = g_perfNm = 0;
#endif
    if (hi > drawnHi) drawnHi = hi;
    for (i = 0, u = g_un; i < hi; i++, u++) {
        int cx, cy;
        if (!IS_STRUCT(u->type)) continue;
        drawnAt[i] = NO_TILE;
        drawnType[i] = u->type;
        /* zoomed all the way out the icons would hide the map (issue #10);
         * zoom changes redraw everything, so none is left behind */
        if (zoom == 1 || (!all && !dirtyAny)) continue; /* nothing painted over: still on screen */
        scr_xy(u->pos, &cx, &cy);
        if (!on_screen(cx, cy)) continue;
        box_at(cx, cy, spriteBox[U_CITY]);
        if (!(all || box_touched())) continue;
#ifdef CF_PERF
        g_perfNb++;
#endif
        sprite(u, cx, cy);
        box_mark();
    }
    PERF_ADD(4);
    for (i = 0, u = g_un; i < hi; i++, u++) {
        int cx, cy;
        uint8_t t = u->type;
        bool changed;
        if (t == U_NONE) {
            drawnType[i] = 0; /* moving sprites were erased already, buildings via sq */
            continue;
        }
        if (IS_STRUCT(t)) continue;
        if (zoom == 1 && t == U_TRAIN) {
            /* zoomed all the way out: the railway shows where trains go */
            drawnType[i] = 0;
            continue;
        }
        changed = drawnType[i] != t || drawnAt[i] != u->pos;
        drawnAt[i] = u->pos;
        drawnType[i] = t;
        /* what else forces a repaint: warship health, explosion size */
        drawnLevel[i] = t == U_WARSHIP ? u->hp : u->level;
        if (!all && !changed && !dirtyAny && i != sel && t != U_BOOM) continue;
        scr_xy(u->pos, &cx, &cy);
        if (t == U_BOOM) {
            int r = u->level * zoom;
            ring(cx, cy, r, ((uint8_t)u->timer & 1) ? C_YELLOW : C_RED);
            mark(cx - r, cy - r, cx + r, cy + r);
            continue;
        }
        if (!on_screen(cx, cy)) continue;
        sprite_box(t, i == sel, cx, cy);
        if (!(all || changed || i == sel || box_touched())) continue;
#ifdef CF_PERF
        g_perfNm++;
#endif
        sprite(u, cx, cy);
        box_mark();
        if (i == sel) {
            outline(cx - 8, cy - 8, 17, (clock() & (CLOCKS_PER_SEC / 4)) ? C_YELLOW : C_WHITE);
        }
    }
    PERF_ADD(5);
}

/* the cursor's box (viewport coords), one axis: c0 is the cursor tile's
 * corner, r its nuke ring */
static void cursor_axis(int c0, int r, int *lo, int *hi)
{
    int c = c0 + (zoom >> 1);
    if (zoom >= 4) {
        *lo = c0 - 1;
        *hi = c0 + zoom;
    } else {
        *lo = c - 6;
        *hi = c + 6;
    }
    if (c - r < *lo) *lo = c - r;
    if (c + r > *hi) *hi = c + r;
}

static void cursor_box(int cx, int cy, int r)
{
    cursor_axis(cx, r, &bx0, &bx1);
    cursor_axis(cy, r, &by0, &by1);
}

static void cursor(void)
{
    /* zoomed out: a white cross on a 3-pixel black one, visible on light and
     * dark ground (x, y, w, h, colour around the tile's centre) */
    static const int8_t cross[7][5] = {
        {-6, -1, 13, 3, C_BLACK}, {-1, -6, 3, 13, C_BLACK}, {-5, 0, 4, 1, C_WHITE}, {2, 0, 4, 1, C_WHITE},
        {0, -5, 1, 4, C_WHITE},   {0, 2, 1, 4, C_WHITE},    {0, 0, 1, 1, C_WHITE}};
    int cx = ((int)curx - camx) << zsh, cy = ((int)cury - camy) << zsh, mx = cx + (zoom >> 1), my = cy + (zoom >> 1);
    if (zoom >= 4) {
        outline(cx, cy, zoom, C_WHITE);
        outline(cx - 1, cy - 1, zoom + 2, C_BLACK);
    } else {
        const int8_t *q;
        for (q = cross[0]; q < cross[0] + sizeof cross; q += 5) fill(mx + q[0], my + q[1], q[2], q[3], (uint8_t)q[4]);
    }
    curSX = cx;
    curSY = cy;
    curRing = nukeRing * zoom;
    if (curRing) ring(mx, my, curRing, C_RED);
}

/* the map back under the cursor (its box: the cross needs no less) and its
 * nuke ring, marked so the sprites there are drawn again */
static void erase_cursor(void)
{
    if (curSX == -100) return;
    cursor_box(curSX, curSY, 0);
    box_paint();
    if (curRing) ring(curSX + (zoom >> 1), curSY + (zoom >> 1), curRing, UNDER);
    curSX = -100;
}

/* -------------------------------------------------------------- frame --- */
void r_reset(void)
{
    dqn = 0;
    sqn = 0;
    fullReq = true;
    memset(drawnAt, 0xFF, sizeof drawnAt);
    memset(drawnType, 0, sizeof drawnType);
    drawnHi = 0;
    curSX = -100;
    nukeRing = 0;
    r_sel = -1;
}

void r_request_full(void) { fullReq = true; }

/* camera on one axis: centred when the map fits in the view (t tiles), else
 * kept inside it */
static int clamp_axis(int cam, int n, int t)
{
    if (n <= t) return -((t - n) >> 1);
    if (cam > n - t) cam = n - t;
    return cam < 0 ? 0 : cam;
}

void r_clamp_cam(void)
{
    set_zoom_info();
    camx = clamp_axis(camx, (int)g_W, SCR_W >> zsh);
    camy = clamp_axis(camy, (int)g_H, vh >> zsh);
}

void r_center(uint16_t x, uint16_t y)
{
    set_zoom_info();
    camx = (int)x - (SCR_W / 2 >> zsh);
    camy = (int)y - (vh >> zsh >> 1);
    r_clamp_cam();
    fullReq = true;
}

/* camera on one axis keeping cursor coordinate cur inside the view (t tiles) */
static int follow_axis(int cur, int cam, int t)
{
    int m = zoom >= 4 ? 2 : 6, a = t / 3;
    if (cur < cam + m) cam = cur - a;
    if (cur >= cam + t - m) cam = cur - t + a;
    return cam;
}

/* keep the cursor inside the view; returns true if the camera moved */
bool r_follow_cursor(void)
{
    int ox = camx, oy = camy;
    set_zoom_info();
    camx = follow_axis((int)curx, camx, SCR_W >> zsh);
    camy = follow_axis((int)cury, camy, vh >> zsh);
    r_clamp_cam();
    return ox != camx || oy != camy; /* r_frame slides the picture */
}

void r_full(void)
{
    set_zoom_info();
    railOn = rail_any();
    fullReq = false;
    dqn = 0;
    sqn = 0;
    paint_rect(0, 0, SCR_W - 1, vh - 1);
    drawnCamX = camx;
    drawnCamY = camy;
    memset(dcell, 1, sizeof dcell);
    dirtyAny = true;
    overlays(true);
    cursor();
}

/* The camera moved by less than a screen: slide the picture in video memory
 * by the same amount (whole tiles), then paint the strips that came into
 * view and mark them so sprites cut by the old edge are drawn again.
 * Returns false when a full redraw is cheaper. */
static bool slide_view(void)
{
    int px = (camx - drawnCamX) << zsh, py = (camy - drawnCamY) << zsh;
    int apx = px < 0 ? -px : px, apy = py < 0 ? -py : py;
    uint8_t *d = VRAM + (unsigned)vy0 * SCR_W;
    if (apx >= SCR_W * 3 / 4 || (unsigned)apy >= (vh * 3u) >> 2) return false;
    /* new pixel (x, y) = old pixel (x + px, y + py), as one block copy of
     * the view from its first kept pixel to its last one: what it also
     * moves at the ends of the rows lands in the strips painted below */
    if (px < 0) d += apx;
    if (py < 0) d += apy * SCR_W;
    memmove(d, d + py * SCR_W + px, (unsigned)(vh - apy) * SCR_W - apx);
    if (px) {
        int x0 = px > 0 ? SCR_W - px : 0;
        paint_mark(x0, 0, x0 + apx - 1, vh - 1);
    }
    if (py) {
        int y0 = py > 0 ? vh - py : 0;
        paint_mark(0, y0, SCR_W - 1, y0 + apy - 1);
    }
    /* the cursor's pixels moved with the picture */
    if (curSX != -100) {
        curSX -= px;
        curSY -= py;
    }
    drawnCamX = camx;
    drawnCamY = camy;
    return true;
}

void r_frame(void)
{
    uint8_t i, hi, sel = (uint8_t)r_sel; /* 0xFF: none, as lastSel */
    uint16_t n;
    const unit_t *u;
    const tile_t *q;
    int ncx, ncy, ncRing = nukeRing * zoom;
    bool curMoved;
    PERF_START();
    railOn = rail_any();
    memset(dcell, 0, sizeof dcell);
    dirtyAny = false;
    memset(paintedT, 0xFF, sizeof paintedT);
    if (fullReq || ((camx != drawnCamX || camy != drawnCamY) && !slide_view())) goto full;
    /* map under sprites that moved, changed or vanished */
    hi = drawnHi > g_unHi ? drawnHi : g_unHi;
    for (i = 0, u = g_un; i < hi; i++, u++) {
        uint8_t dt = drawnType[i];
        if (!dt || IS_STRUCT(dt)) continue;
        if (dt == U_BOOM) {
            if (u->type != U_BOOM) {
                /* explosion over: repaint its whole area once */
                int cx, cy, r = drawnLevel[i] * zoom + 1;
                scr_xy(drawnAt[i], &cx, &cy);
                paint_mark(cx - r, cy - r, cx + r, cy + r);
                drawnType[i] = 0;
            }
            continue;
        }
        if (u->type != dt || u->pos != drawnAt[i] || i == sel || i == lastSel ||
            (dt == U_WARSHIP && u->hp != drawnLevel[i])) {
            int cx, cy;
            scr_xy(drawnAt[i], &cx, &cy);
            if (on_screen(cx, cy)) {
                sprite_box(dt, i == sel || i == lastSel, cx, cy);
                box_paint();
            }
            if (u->type == U_NONE) drawnType[i] = 0;
        }
    }
    if (g_unHi <= drawnHi) {
        while (drawnHi && !drawnType[drawnHi - 1]) drawnHi--;
    }
    lastSel = sel;
    PERF_ADD(6);
    /* the cursor: only when it moved or its nuke ring changed */
    ncx = ((int)curx - camx) << zsh;
    ncy = ((int)cury - camy) << zsh;
    curMoved = ncx != curSX || ncy != curSY || ncRing != curRing;
    if (curMoved) erase_cursor();
    PERF_ADD(8);
    for (i = 0; i < sqn; i++) {
        int cx, cy;
        scr_xy(sq[i], &cx, &cy);
        box_at(cx, cy, spriteBox[U_CITY]);
        box_paint();
    }
    sqn = 0;
    for (n = dqn, q = dq; n; n--) {
        tile_t t = *q++;
        int sx = scr_xy_a(t) - (zoom >> 1), sy = scr_y - (zoom >> 1), x = scr_tx, y = scr_ty;
        /* off screen with its 4 neighbours (vh need not be a multiple of zoom) */
        if (sx < -zoom || sx > SCR_W || sy < -zoom || sy >= vh + zoom) continue;
        /* the tile and its 4 neighbours (their border shading may change) */
        repaint_tile(x, y, t);
        repaint_neighbour(x - 1, y, (tile_t)(t - 1));
        repaint_neighbour(x + 1, y, (tile_t)(t + 1));
        repaint_neighbour(x, y - 1, (tile_t)(t - g_W));
        repaint_neighbour(x, y + 1, (tile_t)(t + g_W));
        mark(sx - zoom, sy - zoom, sx + 2 * zoom - 1, sy + 2 * zoom - 1);
    }
    dqn = 0;
    PERF_ADD(7);
    if (fullReq) goto full;
    overlays(false);
    PERF_SKIP();
    cursor_box(ncx, ncy, ncRing);
    if (curMoved || box_touched()) cursor();
    PERF_ADD(8);
    return;
full:
    r_full();
    PERF_ADD(9);
}

/* the home screen's backdrop: the map at one pixel per tile, centred in the
 * viewport, borders and all (the margins take the panel colour) */
void r_backdrop(void)
{
    uint8_t *p, *end;
    zoom = 2;
    railOn = false;
    r_center(g_W / 2, g_H / 2);
    paint_rect(0, 0, SCR_W - 1, vh - 1);
    /* the title's picture: sea all the way across, no dark sides or edges */
    for (p = VRAM + (unsigned)vy0 * SCR_W, end = p + (unsigned)vh * SCR_W; p < end; p++)
        if (*p == C_VOID) *p = C_OCEAN;
}

/* a unit's sprite at screen position (x, y), in the human's colours (help) */
void r_icon(uint8_t type, int x, int y)
{
    unit_t u;
    uint8_t oy = vy0, oh = vh;
    memset(&u, 0, sizeof u);
    u.type = type;
    u.owner = u.orig = HUMAN;
    u.hp = type == U_WARSHIP ? 100 : 1;
    u.level = type == U_WARSHIP ? 0 : 1;
    vy0 = 0;
    vh = 240;
    sprite(&u, x, y);
    vy0 = oy;
    vh = oh;
}

/* the setup screen's map preview walks the map step/256 tiles a pixel (8.8
 * fixed point, with an 8-bit carry); dt gets the tiles to move on after each
 * of n pixels, then 0xFF (entries stay below: the map has < 65536 tiles) */
static uint8_t pvDt[SCR_W + 1]; /* static: on the stack it makes r_preview's frame far */
static void preview_steps(uint8_t *dt, unsigned n, unsigned step)
{
    uint8_t sh = (uint8_t)(step >> 8), sl = (uint8_t)step, fx = 0;
    do *dt++ = (uint8_t)(sh + ((fx += sl) < sl));
    while (--n);
    *dt = 0xFF;
}

/* one preview row from d, a pixel per dt entry; when shrinking (step > 1
 * tile) a pixel shows land if any of the 2x2 tiles at its corner is, so thin
 * coasts and islands do not vanish */
#if defined(CF_NOASM) || defined(CF_SELFTEST)
static void preview_row_c(uint8_t *d, const uint8_t *src, const uint8_t *dt, unsigned W, bool shrink)
{
    do {
        uint8_t b = *src;
        if (shrink && !IS_LAND(b) && !IS_LAND(b = src[1]) && !IS_LAND(b = src[W])) b = src[W + 1];
        *d++ = colLUT[b];
        src += *dt++;
    } while (*dt != 0xFF);
}
#endif
#ifdef CF_NOASM
#define preview_row preview_row_c
#else
void preview_row(uint8_t *d, const uint8_t *src, const uint8_t *dt, unsigned W, bool shrink);
#endif
_Static_assert(T_TERR == 0x60, "preview.s");

/* whole map, scaled to fill the viewport with its aspect kept (setup screen) */
void r_preview(void)
{
    unsigned W = g_W, H = g_H, step = (W * 256 + SCR_W - 1) / SCR_W, t = (H * 256 + vh - 1) / vh, w, h, pos;
    uint8_t *dst;
    if (t > step) step = t;
    w = W * 256 / step; /* <= SCR_W */
    h = H * 256 / step; /* <= vh */
    preview_steps(pvDt, w, step);
    memset(VRAM + (unsigned)vy0 * SCR_W, C_VOID, (unsigned)vh * SCR_W);
    dst = VRAM + (vy0 + ((vh - h) >> 1)) * SCR_W + ((SCR_W - w) >> 1);
    /* row y shows map row y * step / 256 (pos: 8.8 fixed point) */
    for (pos = 0; h; h--, dst += SCR_W, pos += step)
        preview_row(dst, g_map + g_rowStart[pos >> 8], pvDt, W, step > 256);
}

#ifdef CF_SELFTEST
/* Every assembly routine of src/asm/draw.s against its C twin: the drawing
 * ones draw into their own half of the screen (rows 0-109 and 120-229) and
 * the halves are compared; the others compare results (px and fill are C). Random rectangles,
 * cameras and zooms, railways on and off, coordinates off every edge; 8- and
 * 16-bit arguments reach the assembly with garbage in their upper bytes (as
 * C may pass them). Returns the number of mismatching cases. Railways and
 * fallout are XOR-ed with a pattern for the test (the map then has both)
 * and restored after. */
static uint32_t stSeed;
static uint16_t st_rnd(uint16_t n)
{
    stSeed = stSeed * 1103515245UL + 12345;
    return (uint16_t)((stSeed >> 12) % n);
}

/* v with random garbage above its low `bits` bits */
static unsigned st_junk(unsigned v, uint8_t bits)
{
    return v | (unsigned)st_rnd(65535) << bits;
}

static void st_flip(void)
{
    unsigned i, n = g_rowStart[g_H];
    for (i = 0; i < sizeof g_mem->railbits; i += 3) g_railbits[i] ^= (uint8_t)(0x11 << (i % 4));
    for (i = 0; i < n; i += 7)
        if (g_map[i] & T_TERR) g_map[i] ^= T_FALL;
}

static uint16_t st_cmp(void)
{
    uint8_t y;
    for (y = 0; y < 110; y++)
        if (memcmp(VRAM + (unsigned)y * SCR_W, VRAM + (unsigned)(y + 120) * SCR_W, SCR_W)) return 1;
    return 0;
}

/* the assembly entry points, called with wide arguments */
typedef void (*st_tile_f)(int, int, unsigned);
typedef bool (*st_blit_f)(const uint8_t *, unsigned, unsigned, int, int, const uint8_t *);
typedef int (*st_xy_f)(unsigned);

static uint8_t stCells[2][CH][CW];

uint16_t draw_selftest(void)
{
    uint16_t k, bad = 0;
    uint8_t oz = zoom, oy = vy0, oh = vh;
    int ox = camx, oc = camy;
    bool orail = railOn;
    stSeed = 2024;
    st_flip();
    memset(VRAM, C_BLACK, SCR_W * 240);
    vh = 110;
    for (k = 0; k < 800; k++) {
        int x0 = (int)st_rnd(380) - 30, y0 = (int)st_rnd(150) - 20, x1, y1;
        uint8_t c = (uint8_t)st_rnd(256);
        zoom = (uint8_t)(1 << st_rnd(4));
        set_zoom_info();
        railOn = k & 1;
        camx = (int)st_rnd(g_W + 80) - 60;
        camy = (int)st_rnd(g_H + 60) - 40;
        switch (k % 8) {
        case 0:
        case 1:
            x1 = x0 + (int)st_rnd(k & 8 ? 340 : 40) - 3;
            y1 = y0 + (int)st_rnd(k & 16 ? 130 : 30) - 3;
            vy0 = 0;
            paint_rect(x0, y0, x1, y1);
            vy0 = 120;
            paint_rect_c(x0, y0, x1, y1);
            break;
        case 2: {
            /* a tile and its neighbours, as the dirty-tile queue does */
            int x = camx + (int)st_rnd(SCR_W / zoom + 4) - 2, y = camy + (int)st_rnd(110 / zoom + 4) - 2, d;
            tile_t t = (tile_t)((unsigned)y < g_H ? g_rowStart[y] + x : (unsigned)x);
            for (d = 0; d < 5; d++) {
                int dx = d == 1 ? -1 : d == 2 ? 1 : 0, dy = d == 3 ? -1 : d == 4 ? 1 : 0;
                tile_t tt = (tile_t)(t + dx + dy * (int)g_W);
                memset(paintedT, 0xFF, sizeof paintedT);
                vy0 = 0;
                ((st_tile_f)(void (*)(void))repaint_tile)(x + dx, y + dy, st_junk(tt, 16));
                memset(paintedT, 0xFF, sizeof paintedT);
                vy0 = 120;
                repaint_tile_c(x + dx, y + dy, tt);
            }
            break;
        }
        case 3: {
            uint8_t cols[3];
            const uint8_t *m = &mask[st_rnd(SHIPS + 6)][0][0];
            bool a;
            cols[0] = st_rnd(2) ? 0xFF : c;
            cols[1] = (uint8_t)(c + 1);
            cols[2] = (uint8_t)(c + 2);
            x0 = (int)st_rnd(340) - 12;
            y0 = (int)st_rnd(130) - 12;
            vy0 = 0;
            a = ((st_blit_f)(void (*)(void))blit_in)(m, st_junk(9, 8), st_junk(9, 8), x0, y0, cols);
            vy0 = 120;
            bad += a != blit_in_c(m, 9, 9, x0, y0, cols);
            break;
        }
        case 4:
        case 5: {
            bool da, t;
            uint8_t i;
            memset(dcell, 0, sizeof dcell);
            for (i = 0; i < 4; i++) dcell[st_rnd(CH)][st_rnd(CW)] = 1;
            x1 = x0 + (int)st_rnd(60) - 5;
            y1 = y0 + (int)st_rnd(60) - 5;
            t = touched(x0, y0, x1, y1);
            bad += t != touched_c(x0, y0, x1, y1);
            memcpy(stCells[0], dcell, sizeof dcell);
            dirtyAny = false;
            mark(x0, y0, x1, y1);
            da = dirtyAny;
            memcpy(stCells[1], dcell, sizeof dcell);
            memcpy(dcell, stCells[0], sizeof dcell);
            dirtyAny = false;
            mark_c(x0, y0, x1, y1);
            bad += da != dirtyAny || memcmp(stCells[1], dcell, sizeof dcell) != 0;
            break;
        }
        default: {
            /* screen centre of a tile, and the on-screen test */
            tile_t t = (tile_t)st_rnd(g_rowStart[g_H]);
            int sx = scr_xy_c(t), sy = scr_y, tx_ = scr_tx, ty_ = scr_ty, cx, cy;
            bad += ((st_xy_f)(void (*)(void))scr_xy_a)(st_junk(t, 16)) != sx || scr_y != sy || scr_tx != tx_ || scr_ty != ty_;
            cx = (int)st_rnd(400) - 40;
            cy = (int)st_rnd(200) - 40;
            bad += on_screen(cx, cy) != (cx > -12 && cx < SCR_W + 12 && cy > -12 && cy < vh + 12);
        }
        }
        bad += st_cmp();
    }
    /* setup-screen preview rows (src/asm/preview.s), growing and shrinking
     * (steps 256 and 257 on the edge), from random tiles of this map */
    for (k = 0; k < 300; k++) {
        unsigned step = k < 2 ? 256 + k : 48 + st_rnd(1000), n = (g_W - 2) * 256 / step;
        const uint8_t *s = g_map + g_rowStart[st_rnd(g_H - 1)] + st_rnd(g_W);
        if (n > SCR_W) n = SCR_W;
        preview_steps(pvDt, 1 + st_rnd(n), step);
        preview_row(VRAM, s, pvDt, g_W, step > 256);
        preview_row_c(VRAM + 120 * SCR_W, s, pvDt, g_W, step > 256);
        bad += st_cmp();
    }
    st_flip();
    zoom = oz;
    vy0 = oy;
    vh = oh;
    camx = ox;
    camy = oc;
    railOn = orail;
    set_zoom_info();
    memset(dcell, 0, sizeof dcell);
    fullReq = true;
    return bad;
}
#endif
