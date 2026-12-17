/* text helpers and the fixed parts of the screen: status bar, info line and
 * soft keys. Normal mode keeps them slim; pro mode shows every number.
 * Every part remembers what it shows and is only redrawn when that changes:
 * drawing text is slow, comparing a few bytes is not. */

#include <string.h>
#include "ui.h"

bool proMode;
uint8_t topH = 12, infoY = 218, keysY = 228;

/* what each part shows now (bars: widths and text; info line and keys:
 * colour + 1, text, '\n', second text). Never empty, so an emptied part
 * is always redrawn, and an empty first part means the whole bar is. */
static struct {
    char top[4][24], info[76], key[5][24];
} shown;
static const char *shownTip;

void hud_invalidate(void)
{
    memset(&shown, 0, sizeof shown);
    shownTip = 0;
}

void ui_layout(void)
{
    topH = proMode ? 20 : 12;
    infoY = proMode ? 210 : 218;
    keysY = proMode ? 220 : 228;
    hud_invalidate();
}

/* ---------------------------------------------------------------- text --- */
char *s_cat(char *dst, const char *src)
{
    while (*src) *dst++ = *src++;
    *dst = 0;
    return dst;
}

/* v in decimal, with at least `digits` digits (leading zeros) */
static char *s_uint(char *dst, unsigned v, uint8_t digits)
{
    char tmp[8];
    uint8_t i = 0;
    do {
        tmp[i++] = (char)('0' + v % 10);
        v /= 10;
    } while (v || i < digits);
    while (i) *dst++ = tmp[--i];
    *dst = 0;
    return dst;
}

/* v hundredths as "1.23" (two) or v tenths as "1.2" */
static char *s_fixed(char *dst, unsigned v, bool two)
{
    unsigned div = two ? 100 : 10;
    dst = s_uint(dst, v / div, 1);
    *dst++ = '.';
    return s_uint(dst, v % div, 1 + two);
}

/* 950 -> "950", 12345 -> "12.3K", 1234567 -> "1.23M" (3 significant
 * digits, truncated). Works on hundredths of the unit in 24-bit integers:
 * 32-bit divisions are long library calls on the eZ80. */
char *s_num(char *dst, uint32_t v)
{
    unsigned n;
    char unit = 'K';
    if (v < 1000) return s_uint(dst, (unsigned)v, 1);
    if (v >= 1000000) {
        n = (unsigned)(v / 10000);
        unit = 'M';
    } else
        n = (unsigned)v / 10;
    if (n < 1000) /* under 10: two decimals */
        dst = s_fixed(dst, n, true);
    else if (n < 10000) /* under 100: one */
        dst = s_fixed(dst, n / 10, false);
    else
        dst = s_uint(dst, n / 100, 1);
    *dst++ = unit;
    *dst = 0;
    return dst;
}

/* troops are shown divided by 10, like OpenFront does */
char *s_troops(char *dst, uint32_t v) { return s_num(dst, v / 10); }

/* 1234 -> "12.34%" (two decimals) or "12.3%" */
char *s_pct(char *dst, uint16_t p100, bool two)
{
    dst = s_fixed(dst, two ? p100 : (p100 + 5u) / 10, two);
    *dst++ = '%';
    *dst = 0;
    return dst;
}

/* s seconds as m:ss, or h:mm:ss from an hour */
char *s_time(char *dst, uint32_t s)
{
    uint16_t m = (uint16_t)(s / 60);
    if (m >= 60) {
        dst = s_num(dst, m / 60);
        *dst++ = ':';
        dst = s_uint(dst, m % 60, 2);
    } else
        dst = s_uint(dst, m, 1);
    *dst++ = ':';
    return s_uint(dst, (unsigned)(s % 60), 2);
}

/* A small printf: %s string, %n number, %t troops (/10), %T m:ss time (all
 * three uint32_t), %d number (unsigned int), %p 0.01% share with two
 * decimals, %q with one (int). One
 * call per line of text keeps the screens' code small. */
char *s_fmt(char *dst, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    dst = s_vfmt(dst, f, ap);
    va_end(ap);
    return dst;
}

char *s_vfmt(char *dst, const char *f, va_list ap)
{
    for (; *f; f++) {
        if (*f != '%') {
            *dst++ = *f;
            continue;
        }
        switch (*++f) {
        case '%': *dst++ = '%'; break;
        case 's': dst = s_cat(dst, va_arg(ap, const char *)); break;
        case 'n': dst = s_num(dst, va_arg(ap, uint32_t)); break;
        case 'd': dst = s_num(dst, va_arg(ap, unsigned)); break;
        case 't': dst = s_troops(dst, va_arg(ap, uint32_t)); break;
        case 'T': dst = s_time(dst, va_arg(ap, uint32_t)); break;
        default: dst = s_pct(dst, (uint16_t)va_arg(ap, int), *f == 'p');
        }
    }
    *dst = 0;
    return dst;
}

uint8_t outFronts, outBoats;

uint32_t troops_out(uint8_t p)
{
    uint32_t out = 0;
    uint8_t i;
    const attack_t *a;
    const unit_t *u = g_un;
    outFronts = outBoats = 0;
    for (a = g_at; a < g_at + MAX_ATTACKS; a++)
        if (a->active && a->att == p) out += a->troops, outFronts++;
    for (i = 0; i < g_unHi; i++, u++)
        if (u->type == U_BOAT && u->owner == p) out += u->troops, outBoats++;
    return out;
}

void hud_text(const char *s, int x, uint8_t y, uint8_t color)
{
    gfx_SetTextFGColor(color);
    gfx_PrintStringXY(s, x, y);
}

void hud_panel(void)
{
    gfx_FillScreen(C_PANEL);
    hud_invalidate();
}

static void box(int x, uint8_t y, int w, uint8_t h, uint8_t fill)
{
    gfx_SetColor(fill);
    gfx_FillRectangle_NoClip(x, y, w, h);
}

static void frame_box(int x, uint8_t y, int w, uint8_t h, uint8_t border, uint8_t fill)
{
    box(x, y, w, h, fill);
    gfx_SetColor(border);
    gfx_Rectangle_NoClip(x, y, w, h);
}

/* s centred in the w pixels from x */
static void center_in(const char *s, int x, int w, uint8_t y, uint8_t color)
{
    hud_text(s, x + (w - (int)gfx_GetStringWidth(s)) / 2, y, color);
}

/* s centred on the screen */
void hud_center(const char *s, uint8_t y, uint8_t color) { center_in(s, 0, SCR_W, y, color); }

/* true (and remember s) when s differs from what the part shows */
static bool changed(char *shownNow, const char *s)
{
    if (!strcmp(shownNow, s)) return false;
    strcpy(shownNow, s);
    return true;
}

/* changed() for a part showing text a in colour col and text b */
static bool changed2(char *shownNow, uint8_t col, const char *a, const char *b)
{
    char k[sizeof shown.info], *p;
    k[0] = (char)(col + 1);
    p = s_cat(k + 1, a);
    *p++ = '\n';
    s_cat(p, b);
    return changed(shownNow, k);
}

/* ---------------------------------------------------------------- logo --- */
/* "CALCFRONT" in a bold 7x9 block font, one byte per row (bit 6 = left),
 * drawn 4x with a drop shadow, a dark edge and a light-to-dark gradient */
static const uint8_t logoFont[8][9] = {
    {0x3F, 0x7F, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7F, 0x3F}, /* C */
    {0x1C, 0x3E, 0x63, 0x63, 0x7F, 0x7F, 0x63, 0x63, 0x63}, /* A */
    {0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7F, 0x7F}, /* L */
    {0x7F, 0x7F, 0x60, 0x60, 0x7E, 0x7E, 0x60, 0x60, 0x60}, /* F */
    {0x7E, 0x7F, 0x63, 0x63, 0x7E, 0x7C, 0x6C, 0x66, 0x63}, /* R */
    {0x3E, 0x7F, 0x63, 0x63, 0x63, 0x63, 0x63, 0x7F, 0x3E}, /* O */
    {0x63, 0x73, 0x7B, 0x7F, 0x6F, 0x67, 0x63, 0x63, 0x63}, /* N */
    {0x7F, 0x7F, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C}, /* T */
};

void hud_logo(int y)
{
    static const char word[] = {0, 1, 2, 0, 3, 4, 5, 6, 7}; /* C A L C F R O N T */
    /* pass 0 the shadow, 1 the edge (grown by 2 pixels all round), 2 the
     * gradient (its colour steps every 3 rows) */
    static const struct {
        int8_t dx, dy, grow;
        uint8_t color;
    } look[3] = {{3, 4, 0, C_SHADOW}, {-2, -2, 4, C_LOGO0}, {0, 0, 0, C_LOGO1}};
    uint8_t pass, l, r;
    const int s = 4, x0 = (SCR_W - (9 * 8 - 1) * s) / 2;
    for (pass = 0; pass < 3; pass++)
        for (l = 0; l < 9; l++) {
            const uint8_t *g = logoFont[(uint8_t)word[l]];
            for (r = 0; r < 9; r++) {
                uint8_t bits = (uint8_t)(g[r] << 1), n; /* bit 7 = the next column */
                uint8_t color = (uint8_t)(look[pass].color + (pass == 2 ? r / 3 : 0));
                int x = x0 + l * 8 * s + look[pass].dx;
                while (bits) {
                    /* one rectangle per run of n lit pixels */
                    for (n = 0; bits & 0x80; bits <<= 1) n++;
                    if (n) {
                        box(x, y + r * s + look[pass].dy, n * s + look[pass].grow, s + look[pass].grow, color);
                        x += n * s;
                    } else {
                        bits <<= 1;
                        x += s;
                    }
                }
            }
        }
}

int hud_keycap(const char *s, int x, uint8_t y)
{
    int w = (int)gfx_GetStringWidth(s) + 8;
    uint8_t i;
    frame_box(x, y, w, 13, C_GREY, C_KEYCAP);
    gfx_SetColor(C_PANEL); /* round the corners */
    for (i = 0; i < 4; i++) gfx_SetPixel(x + (i & 1 ? w - 1 : 0), y + (i & 2 ? 12 : 0));
    hud_text(s, x + 4, y + 3, C_WHITE);
    return w;
}

int hud_lines(const char *s, int x, int y, uint8_t color)
{
    gfx_SetTextFGColor(color);
    while (*s) {
        gfx_SetTextXY(x, y);
        while (*s && *s != '\n') gfx_PrintChar(*s++);
        y += 11;
        if (*s == '\n') s++;
    }
    return y;
}

/* ---------------------------------------------------------- status bar --- */
/* troop bar, the status bar's height less a pixel row above and below, w
 * pixels inside its frame: blue = at home, orange = out attacking */
static void troop_bar(int x, int w, unsigned wCur, unsigned wOut, const char *text)
{
    uint8_t h = topH - 2;
    frame_box(x, 1, w + 2, h, C_GREY, C_BARBG);
    if (wCur) box(x + 1, 2, wCur, h - 2, C_BAR);
    if (wOut) box(x + 1 + wCur, 2, wOut, h - 2, C_BARATK);
    center_in(text, x, w + 2, proMode ? 6 : 2, C_WHITE);
}

/* pro mode: two centred lines in a box framed in the first line's colour */
static void box2(int x, int w, uint8_t col, const char *a, const char *b, uint8_t cb)
{
    frame_box(x, 1, w, 18, col, col == C_GREEN ? C_DKGREEN : C_PANEL);
    center_in(a, x, w, 2, col);
    center_in(b, x, w, 11, cb);
}

/* "a|b": b, after cutting the string at the '|' */
static char *second(char *s)
{
    s = strchr(s, '|');
    *s = 0;
    return s + 1;
}

void hud_top(void)
{
    char key[24], buf[24], *p;
    const player_t *me = &g_pl[HUMAN];
    uint16_t pct = land_pct100(HUMAN);
    uint32_t out = troops_out(HUMAN), max = me->maxTroops ? me->maxTroops : 1;
    const int tw = g_cfg.teams >= 2 ? 46 : 0; /* room for your team's land share */
    const int bw = (proMode ? 178 : 196) - tw;
    uint32_t q = max / bw + 1; /* troops a pixel of the bar, so that it fits */
    unsigned wCur = (unsigned)(me->troops >= max ? bw : me->troops / q);
    unsigned wOut = (unsigned)(out >= max ? bw : out / q);

    if (wCur + wOut > (unsigned)bw) wOut = bw - wCur;
    if (!*shown.top[0]) box(0, 0, SCR_W, topH, C_PANEL); /* after hud_invalidate */

    /* the troop bar is keyed by its widths and its text (once a part has
     * changed, its key may be cut up for drawing) */
    buf[0] = (char)(wCur + 1);
    buf[1] = (char)(wOut + 1);
    s_fmt(buf + 2, "%t / %t", me->troops, me->maxTroops);
    if (changed(shown.top[0], buf)) troop_bar(proMode ? 60 : 1, bw, wCur, wOut, buf + 2);

    if (!proMode) {
        /* [==== troops / max ====]  $gold  land% */
        s_fmt(key, "$%n", me->gold);
        if (changed(shown.top[1], key)) {
            box(201 - tw, 0, 66, topH, C_PANEL);
            hud_text(key, 202 - tw, 2, C_YELLOW);
        }
        /* [team% (cyan)] your% (green) */
        p = key;
        if (tw) p = s_fmt(key, "%q ", (int)team_pct100(HUMAN));
        s_pct(p, pct, false);
        if (changed(shown.top[2], key)) {
            int w = (int)gfx_GetStringWidth(p);
            box(268 - tw, 0, SCR_W - 268 + tw, topH, C_PANEL);
            hud_text(p, SCR_W - 2 - w, 2, C_GREEN);
            if (tw) {
                p[-1] = 0;
                hud_text(key, SCR_W - 8 - w - (int)gfx_GetStringWidth(key), 2, C_CYAN);
            }
        }
        return;
    }

    /* pro: [+growth/s | troops out]  [==== troops / max ====]  [$gold | land%] */
    if (tw) { /* [Team | team land%] between the bar and the gold */
        s_pct(key, team_pct100(HUMAN), true);
        if (changed(shown.top[3], key)) box2(63 + bw, 44, C_CYAN, "Team", key, C_CYAN);
    }
    /* troops gained per tick x 10 ticks a second, shown /10: the same number */
    p = s_fmt(key, "+%n/s|", me->growth);
    if (out) s_troops(p, out);
    if (changed(shown.top[1], key)) {
        p = second(key);
        box2(1, 56, C_GREEN, key, out ? "" : "idle", C_DIM);
        if (out) {
            /* crossed swords + troops out attacking, centred under the growth */
            int x = 29 - (int)((gfx_GetStringWidth(p) + 8) / 2);
            gfx_SetColor(C_BARATK);
            gfx_Line_NoClip(x, 11, x + 5, 16);
            gfx_Line_NoClip(x + 5, 11, x, 16);
            hud_text(p, x + 8, 11, C_BARATK);
        }
    }
    s_fmt(key, "$%n|%p", me->gold, (int)pct);
    if (changed(shown.top[2], key)) {
        p = second(key);
        box2(241, 78, C_YELLOW, key, p, C_GREEN);
    }
}

/* the tutorial's prompt, in a box above the info line */
void hud_tip(const char *s)
{
    if (s == shownTip) return;
    shownTip = s;
    box(0, infoY - 36, SCR_W, 36, C_PANEL);
    hud_lines(s, 4, infoY - 34, C_WHITE);
}

/* --------------------------------------------------------------- info --- */
void hud_info(const char *s, uint8_t color, const char *right)
{
    if (!right) right = "";
    if (!changed2(shown.info, color, s, right)) return;
    box(0, infoY, SCR_W, keysY - infoY, C_BLACK);
    hud_text(s, 2, infoY + 1, color);
    if (*right) {
        int x = SCR_W - 2 - (int)gfx_GetStringWidth(right);
        if (x > (int)gfx_GetStringWidth(s) + 8) hud_text(right, x, infoY + 1, C_DIM);
    }
}

/* --------------------------------------------------------------- keys --- */
/* five soft keys above Y= WINDOW ZOOM TRACE GRAPH: a label, and in pro mode
 * a value under it; colors: label colour per key (NULL = white) */
void hud_keys(const char *const *top, const char *const *bottom, const uint8_t *colors)
{
    uint8_t i, h = (uint8_t)(240 - keysY);
    for (i = 0; i < 5; i++) {
        const char *t = top[i] ? top[i] : "", *b = bottom && bottom[i] ? bottom[i] : "";
        uint8_t col = colors ? colors[i] : C_WHITE;
        int x0 = i * 64;
        if (!changed2(shown.key[i], col, t, b)) continue;
        box(x0, keysY, 64, h, C_PANEL);
        if (i) { /* the line left of each key but the first */
            gfx_SetColor(C_GREY);
            gfx_VertLine_NoClip(x0, keysY + 1, h - 2);
        }
        center_in(t, x0, 64, keysY + 2, col);
        center_in(b, x0, 64, keysY + 11, C_YELLOW);
    }
}
