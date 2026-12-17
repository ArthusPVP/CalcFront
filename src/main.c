/* CalcFront - an OpenFront-style territory game for the TI-84 Plus CE
 * Game flow, input, menus and saved games. */
#include <tice.h>
#include <keypadc.h>
#include <fileioc.h>
#include <compression.h>
#include <time.h>
#include <string.h>
#include "ce/ui.h"

/* the tile map lives in the unused back half of video memory, followed by
 * the structure bitmap */
uint8_t *g_map = (uint8_t *)0xD52C00;
uint8_t *g_stbits = (uint8_t *)0xD62C00;
#ifndef CF_VERSION /* set by the makefile from git */
#define CF_VERSION "dev"
#endif

/* large scratch buffers live in a temporary RAM variable: static RAM is full */
sim_mem_t *g_mem;
#define TMP_VAR "CFTMP"

static bool alloc_scratch(void)
{
    uint8_t h = ti_Open(TMP_VAR, "w");
    if (!h) return false;
    if (ti_Resize(sizeof(sim_mem_t), h) != (int)sizeof(sim_mem_t)) {
        ti_Close(h);
        ti_Delete(TMP_VAR);
        return false;
    }
    g_mem = ti_GetDataPtr(h);
    ti_Close(h);
    return true;
}

/* Creating, resizing, archiving or deleting a variable that sits before
 * CFTMP in RAM moves CFTMP's data: look its address up again afterwards. */
static void scratch_fix(void)
{
    uint8_t h = ti_Open(TMP_VAR, "r");
    if (h) {
        g_mem = ti_GetDataPtr(h);
        ti_Close(h);
    }
}

/* pro mode is remembered in a one-byte AppVar */
#define SET_VAR "CFSET"

static void settings_load(void)
{
    uint8_t h = ti_Open(SET_VAR, "r"), b = 0;
    if (!h) return;
    if (ti_Read(&b, 1, 1, h) == 1) proMode = b & 1;
    ti_Close(h);
}

static void settings_save(void)
{
    uint8_t h = ti_Open(SET_VAR, "w"), b = proMode;
    if (h) {
        ti_Write(&b, 1, 1, h);
        ti_Close(h);
    }
    scratch_fix();
}

/* ------------------------------------------------------------------ keys --- */
enum {
    K_F1, K_F2, K_F3, K_F4, K_F5, K_CLEAR, K_ENTER, K_PLUS, K_MINUS,
    K_UP, K_DOWN, K_LEFT, K_RIGHT, K_8, K_2, K_4, K_6,
    K_A, K_B, /* MATH and APPS carry the letters A and B */
    K_COUNT
};

static const kb_lkey_t keymap[K_COUNT] = {
    kb_KeyYequ, kb_KeyWindow, kb_KeyZoom, kb_KeyTrace, kb_KeyGraph, kb_KeyClear, kb_KeyEnter,
    kb_KeyAdd, kb_KeySub, kb_KeyUp, kb_KeyDown, kb_KeyLeft, kb_KeyRight,
    kb_Key8, kb_Key2, kb_Key4, kb_Key6, kb_KeyMath, kb_KeyApps};

static uint8_t hold[K_COUNT]; /* frames held, 1 = just pressed */
/* The clock's low 24 bits, for timing keys, messages and ticks in native
 * maths. They wrap every 512 s: only short spans are measured with them, as
 * clock24() - start, so a wrap can at worst make one span last longer. */
static unsigned clock24(void) { return (unsigned)clock(); }

static unsigned pressT[K_COUNT], repT[K_COUNT], scanT; /* clock24() times */

/* auto-repeat in real time: frames can be very short when little happens */
#define REP_DELAY (unsigned)(CLOCKS_PER_SEC * 3 / 10)
#define REP_EVERY (unsigned)(CLOCKS_PER_SEC * 7 / 100)
#define FAST_AFTER (unsigned)(CLOCKS_PER_SEC * 7 / 10)

static void keys_scan(void)
{
    uint8_t i;
    kb_Scan();
    scanT = clock24();
    for (i = 0; i < K_COUNT; i++) {
        if (kb_IsDown(keymap[i])) {
            if (hold[i] < 250) hold[i]++;
            if (hold[i] == 1) pressT[i] = repT[i] = scanT;
        } else
            hold[i] = 0;
    }
}

#define HIT(k) (hold[k] == 1)

static bool rep(uint8_t k)
{
    if (hold[k] == 1) return true;
    if (!hold[k] || scanT - pressT[k] < REP_DELAY || scanT - repT[k] < REP_EVERY) return false;
    repT[k] = scanT;
    return true;
}

/* held long enough to move the cursor faster */
static bool held_long(uint8_t k) { return hold[k] && scanT - pressT[k] >= FAST_AFTER; }

static void keys_wait_release(void)
{
    do {
        kb_Scan();
    } while (kb_AnyKey());
    memset(hold, 0, sizeof hold);
}

/* the next key pressed */
static uint8_t wait_press(void)
{
    uint8_t i;
    keys_wait_release();
    for (;;) {
        keys_scan();
        for (i = 0; i < K_COUNT; i++)
            if (HIT(i)) return i;
    }
}

static uint8_t wait_key(void)
{
    uint8_t k = wait_press();
    /* let go first: the key must not also count in the screen we return to */
    keys_wait_release();
    return k;
}

/* v + 1 or v - 1, from 0 to n - 1 and round */
static uint8_t cycle(uint8_t v, uint8_t n, bool up) { return (uint8_t)((v + (up ? 1 : n - 1)) % n); }

/* ------------------------------------------------------------------ maps --- */
#define MAX_MAPS 32
static char mapNames[MAX_MAPS + 1][9]; /* + the tutorial's, at nMaps */
static uint8_t nMaps;

static void find_maps(void)
{
    void *vat = NULL;
    char *name;
    nMaps = 0;
    while ((name = ti_Detect(&vat, "CFM2")) && nMaps < MAX_MAPS) {
        if (!strcmp(name, "CFTUTOR")) continue;
        strncpy(mapNames[nMaps], name, 8);
        mapNames[nMaps][8] = 0;
        if (nMaps && !strcmp(name, "CFWORLD")) {
            /* World goes first */
            strcpy(mapNames[nMaps], mapNames[0]);
            strcpy(mapNames[0], "CFWORLD");
        }
        nMaps++;
    }
    strcpy(mapNames[nMaps], "CFTUTOR");
}

const uint8_t *plat_map_open(uint8_t idx, uint16_t *size)
{
    uint8_t h;
    const uint8_t *p;
    if (idx > nMaps) return 0;
    h = ti_Open(mapNames[idx], "r");
    if (!h) return 0;
    p = ti_GetDataPtr(h);
    *size = ti_GetSize(h);
    ti_Close(h);
    return p;
}

void plat_map_tiles(const uint8_t *data, uint16_t ntiles, uint8_t comp)
{
    if (comp)
        zx0_Decompress(g_map, data);
    else
        memcpy(g_map, data, ntiles);
}

/* -------------------------------------------------------------- messages --- */
static char msgBuf[48];
static uint8_t msgColor;
static uint8_t msgFrames; /* 0 = no message, 1 = timed, 255 = stays */
static unsigned msgT; /* clock24() when shown */
#define MSG_TIME (unsigned)(CLOCKS_PER_SEC * 3)
static bool infoDirty, keysDirty;
static uint8_t reqPlayer;
static unsigned reqT; /* clock24() when asked */
#define REQ_TIME (unsigned)(CLOCKS_PER_SEC * 20)

enum { M_MAIN, M_BUILD, M_BUILD2, M_NUKE, M_MORE, M_DIPLO, M_SHIP, M_REQ, M_SPAWN, M_PAUSE, M_END,
       M_WATER /* the keys of M_BUILD with the cursor on water */ };
static uint8_t menu, menuBack;
#ifndef CF_PERF
#define PROF_BOOT(i, stmt) stmt
#endif
#ifdef CF_PERF
#define PROF_BOOT(i, stmt)                                                            \
    do {                                                                              \
        clock_t b0_ = clock();                                                        \
        stmt;                                                                         \
        g_boot[i] = clock() - b0_;                                                    \
    } while (0)
clock_t g_perf[12], g_prof[16], g_boot[6];
extern uint8_t g_perfNb, g_perfNm;
static clock_t perfShow[12], perfTotal;
static uint16_t perfFrames;
static uint8_t perfUnits;
static bool perfDirty;

static const char *const perfNames[12] = {"eco", "atk", "uni", "ai", "bld", "mov",
                                          "ers", "til", "cur", "ful", "hud", "msc"};
/* Benchmark (profiling builds only): a fixed game watched at speed x4; at
 * BENCH_TICKS the totals since the start are shown on a full screen. */
#define BENCH_TICKS 2000
static uint32_t benchSum[12], benchFrames;
static uint16_t benchCheck, benchCk[12];
static const uint16_t benchAt[12] = {0, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000};

/* the fixed-point assembly against its C versions: number of mismatches
 * (the other assembly is checked by the self-test build, -DCF_SELFTEST:
 * with it this build would no longer fit in RAM next to the game's work
 * area) */
static uint16_t asm_selftest(void)
{
    uint16_t k, bad = 0;
    /* the tables fx_tables() made at startup */
    uint8_t *t = (uint8_t *)g_mem->hq;
    memcpy(t, fx_logtab, 256);
    memcpy(t + 256, fx_exptab, 512);
    fx_tables_c();
    bad += memcmp(t, fx_logtab, 256) != 0;
    bad += memcmp(t + 256, fx_exptab, 512) != 0;
    /* fixed-point helpers (src/asm/fx.s): every scale of x, every exponent */
    for (k = 0; k < 3000; k++) {
        uint32_t x = ((uint32_t)rnd() << (k % 31)) ^ rnd();
        uint8_t p8 = (uint8_t)rnd();
        int16_t l = (int16_t)((uint16_t)(k % 40) << 8 | (rnd() & 0xFF)); /* ranges 0..39 */
        if (k < 300) x = k;
        if ((k & 63) == 1) l = (int16_t)-l;
        if (fx_log2(x) != fx_log2_c(x)) bad++;
        if (fx_exp2(l) != fx_exp2_c(l)) bad++;
        if (fx_pow(x, p8) != fx_pow_c(x, p8)) bad++;
    }
    return bad;
}

static void bench_report(void)
{
    char buf[48], *p;
    uint8_t i;
    uint32_t sim = 0;
    hud_panel();
    p = s_cat(buf, "BENCH ");
    p = s_num(p, BENCH_TICKS);
    p = s_cat(p, " ticks, frames ");
    s_num(p, benchFrames);
    hud_center(buf, 6, C_YELLOW);
    for (i = 0; i < 12; i++) {
        uint32_t ms = benchSum[i] * 1000 / CLOCKS_PER_SEC;
        if (i < 4 || i == 11) sim += ms;
        p = s_cat(buf, perfNames[i]);
        p = s_cat(p, "  ");
        p = s_num(p, ms);
        p = s_cat(p, " ms  ");
        p = s_num(p, (i < 4 || i == 11) ? ms * 100 / BENCH_TICKS : ms * 1000 / (benchFrames ? benchFrames : 1));
        s_cat(p, (i < 4 || i == 11) ? " /100t" : " us/fr");
        hud_text(buf, 20, 26 + i * 14, i < 4 || i == 11 ? C_WHITE : C_CYAN);
    }
    p = s_cat(buf, "asm mismatches ");
    s_num(p, asm_selftest());
    hud_center(buf, 226, C_YELLOW);
    p = s_cat(buf, "checksum ");
    for (i = 0; i < 4; i++) *p++ = "0123456789ABCDEF"[(benchCheck >> (12 - 4 * i)) & 15];
    *p = 0;
    hud_center(buf, 214, C_YELLOW);
    p = s_cat(buf, "simulation ");
    p = s_num(p, sim);
    p = s_cat(p, " ms = ");
    p = s_num(p, sim * 10 / BENCH_TICKS);
    s_cat(p, " ms/tick x10");
    hud_center(buf, 200, C_GREEN);
    wait_key();
    {
        static const char *const n2[16] = {"scan_front", "conquer", "calc_max", "recount",
                                           "warship", "port", "boat+trade", "fact+train",
                                           "nat_build", "nat_boat", "navy+nuke", "tribe",
                                           "path_find", "cursor_info", "draw_keys", "hud_top"};
        hud_panel();
        hud_center("BENCH detail (ms over the run)", 4, C_YELLOW);
        {
            unsigned long v[6];
            static const char *const pn[6] = {"routes ", "fails ", "pops ", "max ", "bfs ", "states "};
            v[0] = g_pathCalls;
            v[1] = g_pathFails;
            v[2] = g_pathPops;
            v[3] = g_pathMax;
            v[4] = g_pathBfs;
            v[5] = g_pathStates;
            for (i = 0; i < 6; i++) {
                p = s_cat(buf, pn[i]);
                s_num(p, v[i]);
                hud_text(buf, 12 + (i % 3) * 100, 170 + (i / 3) * 14, C_CYAN);
            }
            for (i = 0; i < 12; i++) {
                uint8_t j;
                p = buf;
                for (j = 0; j < 4; j++) *p++ = "0123456789ABCDEF"[(benchCk[i] >> (12 - 4 * j)) & 15];
                *p = 0;
                hud_text(buf, 12 + (i % 6) * 50, 212 + (i / 6) * 12, C_YELLOW);
            }
            p = s_cat(buf, "overflows ");
            s_num(p, g_pathOverflow);
            hud_text(buf, 12, 198, C_CYAN);
        }
        for (i = 0; i < 16; i++) {
            p = s_cat(buf, n2[i]);
            p = s_cat(p, "  ");
            s_num(p, g_prof[i] * 1000 / CLOCKS_PER_SEC);
            hud_text(buf, 12 + (i / 8) * 160, 24 + (i % 8) * 16, C_WHITE);
        }
        wait_key();
    }
}

static void perf_draw(void)
{
    const char *const *names = perfNames;
    char buf[64], *p;
    uint8_t i;
    gfx_SetColor(C_BLACK);
    gfx_FillRectangle_NoClip(0, 208, SCR_W, 32);
    p = s_num(buf, (uint32_t)(perfTotal * 1000 / CLOCKS_PER_SEC));
    p = s_cat(p, "ms/100t fr");
    p = s_num(p, perfFrames);
    p = s_cat(p, " u");
    p = s_num(p, perfUnits);
    p = s_cat(p, " b");
    p = s_num(p, g_perfNb);
    p = s_cat(p, " m");
    s_num(p, g_perfNm);
    hud_text(buf, 2, 209, C_CYAN);
    for (i = 0; i < 12; i++) {
        p = s_cat(buf, names[i]);
        s_num(p, (uint32_t)(perfShow[i] * 1000 / CLOCKS_PER_SEC));
        hud_text(buf, 2 + (i % 6) * 53, 220 + (i / 6) * 10, C_WHITE);
    }
    hud_invalidate();
}
#endif
static uint8_t speed = 1;
static bool spectate;

static void msg(const char *s, uint8_t color)
{
    strncpy(msgBuf, s, sizeof msgBuf - 1);
    msgColor = color;
    msgFrames = 1;
    msgT = clock24();
    infoDirty = true;
}

static const char *const unitNames[] = {"", "City", "Defense post", "Port", "Factory",
                                        "Missile silo", "SAM launcher", "Boat", "Trade ship",
                                        "Warship", "Atom bomb", "Hydrogen bomb", "MIRV", "", "Train"};

static uint8_t nukeSel; /* the nuke being aimed: its ring is shown, its key fires */

static void aim_nuke(uint8_t type)
{
    uint8_t in;
    nukeSel = type;
    nuke_radius(type, &in, &nukeRing);
}

static void set_menu(uint8_t m)
{
    menu = m;
    keysDirty = true;
    nukeRing = 0;
    if (m != M_SHIP) r_sel = -1;
    if (m == M_NUKE) aim_nuke(U_ATOM);
}

/* back on the map from a full-screen page */
static void map_redraw(void)
{
    gfx_FillScreen(C_BLACK);
    hud_invalidate();
    hud_top();
    infoDirty = keysDirty = true;
}

/* Messages for each event, EV_ATTACKED onward, as s_fmt formats: %s = name
 * of player a (EV_LOST_UNIT: of unit type a), then " to " + name of b if b. Only what needs the player's
 * attention: no trade income, finished buildings or naval small talk. */
static const char *const evText[] = {
    "%s attacks you!", "%s was eliminated", "%s wants an alliance", "%s is now your ally",
    "%s refused", "Alliance ended: %s", "%s betrayed you!", "NUKE incoming from %s",
    "%s landed on your coast!", "Nuke intercepted by SAM", "%s lost%s%s", "Not enough gold",
    "Cannot build here", "No missile silo ready", "No sea route", "Not enough troops",
    "Already 3 boats at sea", "%s countered your attack!", "You stopped %s's attack"};
static const uint8_t evColor[] = {C_RED,   C_YELLOW, C_CYAN,  C_GREEN, C_WHITE, C_YELLOW, C_RED,
                                  C_RED,   C_RED,    C_CYAN,  C_RED,   C_WHITE, C_WHITE,  C_WHITE,
                                  C_WHITE, C_WHITE,  C_WHITE, C_RED,   C_GREEN};

void ui_event(uint8_t type, uint8_t a, uint8_t b)
{
    char buf[48];
    if (type < EV_ATTACKED || type > EV_STOPPED) return;
    if (type == EV_DEAD && b == HUMAN) stats_add(ST_KILLS, 1);
    if (type == EV_DEAD && (a == HUMAN || (g_pl[a].type == PT_TRIBE && b != HUMAN))) return;
    if (type == EV_LOST_UNIT && a == U_TRADE) return; /* trade ships come and go */
    if (type == EV_ALLY_REQ) {
        reqPlayer = a;
        reqT = clock24();
        if (menu < M_REQ) {
            menuBack = menu == M_SHIP ? M_MAIN : menu;
            set_menu(M_REQ);
        }
    }
    s_fmt(buf, evText[type - EV_ATTACKED], type == EV_LOST_UNIT ? unitNames[a] : g_pl[a].name, b ? " to " : "",
          b ? g_pl[b].name : "");
    msg(buf, evColor[type - EV_ATTACKED]);
}

/* ---------------------------------------------------------------- hud bits --- */
/* bit b of a player mask, as MASKBIT; MY_ALLY: allied with you */
static bool mbit(const uint32_t *m, uint8_t b) { return MASKBIT(*m, b); }
#define MY_ALLY(b) mbit(&g_pl[HUMAN].allies, b)

static tile_t cur_tile(void) { return TILE(curx, cury); }

static bool on_water(void) { return !IS_LAND(g_map[cur_tile()]); }

/* owner of the land under the cursor, 0 on water or free land */
static uint8_t owner_at_cursor(void)
{
    uint8_t b = g_map[cur_tile()];
    return IS_LAND(b) ? (b & T_OWNER) : 0;
}

/* the cursor stays off the map's edge rows and columns */
static void cursor_set(int x, int y)
{
    curx = (uint16_t)(x < 1 ? 1 : x > (int)g_W - 2 ? (int)g_W - 2 : x);
    cury = (uint16_t)(y < 1 ? 1 : y > (int)g_H - 2 ? (int)g_H - 2 : y);
}

/* own warship near the cursor, or -1 */
static int16_t own_ship_at_cursor(void)
{
    return ship_near(cur_tile(), zoom >= 4 ? 1 : (zoom == 2 ? 2 : 4), U_WARSHIP, HUMAN);
}

/* the info line under the map: what the cursor is on (pro mode adds
 * terrain, levels, health and the game clock) */
static void cursor_info(void)
{
    char buf[56], clock_[12], *p = buf;
    tile_t t = cur_tile();
    uint8_t b = g_map[t], col = C_DIM, k;
    int16_t s = -1;
    static const char *const terr[] = {", ", ", plains", ", highland", ", mountain"};
    static const uint8_t ships[3] = {U_WARSHIP, U_BOAT, U_TRADE};

    *p = *clock_ = 0;
    if (proMode) s_time(clock_, g_tick / 10);
    /* warships first, then boats, then trade ships, the closest within reach */
    for (k = 0; k < 3 && s < 0; k++) s = ship_near(t, zoom >= 4 ? 0 : 1, ships[k], 0xFF);
    if (s >= 0) {
        const unit_t *u = &g_un[s];
        p = s_fmt(p, "%s - %s", unitNames[u->type], g_pl[u->owner].name);
        if (u->type == U_BOAT)
            s_fmt(p, " %t", u->troops);
        else if (u->type == U_TRADE && u->owner != u->orig)
            s_cat(p, " (captured)");
        else if (u->type == U_WARSHIP && proMode) {
            p = s_fmt(p, " %n%%", (uint32_t)u->hp * 100 / WS_MAXHP(u));
            if (u->level) s_fmt(p, " vet %d", (unsigned)u->level);
        }
        col = u->owner == HUMAN ? C_GREEN : C_WHITE;
    } else if (!IS_LAND(b)) {
        if (proMode && !(b & T_VOID)) s_cat(p, (b & T_COMP) ? "Sea" : "Lake");
    } else {
        static const char *const tag[] = {"", " ally", " tribe", " at war"};
        static const uint8_t tagCol[] = {C_WHITE, C_CYAN, C_WHITE, C_RED};
        uint8_t o = b & T_OWNER, g = 0;
        int16_t i = has_struct(t) ? unit_at(t) : -1;
        if (i >= 0) {
            const unit_t *u = &g_un[i];
            p = s_cat(p, unitNames[u->type]);
            if (proMode) {
                if (u->level > 1) p = s_fmt(p, " L%d", (unsigned)u->level);
                if (is_station(u)) p = s_cat(p, " +rail");
            }
            p = s_fmt(p, "%s - ", BUILT(u) ? "" : " (building)");
        }
        if (!o)
            s_fmt(p, "%s%s", (b & T_FALL) ? "Fallout" : "Free land", proMode ? terr[(b >> 5) & 3] : "");
        else {
            const player_t *pl = &g_pl[o];
            if (o == HUMAN)
                col = C_GREEN;
            else {
                g = MY_ALLY(o) ? 1 : pl->type == PT_TRIBE ? 2 : (attacking(o, HUMAN) || attacking(HUMAN, o)) ? 3 : 0;
                col = tagCol[g];
            }
            s_fmt(p, "%s %t%s", pl->name, pl->troops, tag[g]);
        }
    }
    hud_info(buf, col, clock_);
}

static uint32_t send_amount(void)
{
    return (g_pl[HUMAN].troops / 100) * g_pl[HUMAN].ratio;
}

/* ------------------------------------------------------------ tutorial --- */
/* Title > Help > Tutorial: a game on the map CFTUTOR, with a prompt above the
 * info line per step; a step ends on the game state. The prompts are read in
 * place from the map file (see tools/tutorial.py). The tutorial pays for the
 * buildings and the nuke it asks for (UI side only: the simulation is as in
 * any game); no saving, so the map's archive pointer stays valid. */
static bool tutorial;
static uint8_t tutStep;
static const char *tutText; /* 0: look it up again */
static game_cfg_t tutCfg = {0, SIZE_NORMAL, DIFF_EASY, 0, 0, 1, 1};

/* text n of the tutorial map: its prompts (0-10), then the help's (see
 * tools/tutorial.py), NUL-terminated between the nation table and the
 * tiles; 0 without the map, or past its texts (an older map) */
static const char *tut_str(uint8_t n)
{
    uint16_t size;
    const uint8_t *m = plat_map_open(nMaps, &size), *p;
    if (!m) return 0;
    p = m + 21; /* variant count */
    p += 1 + *p * 10;
    p += 1 + *p * 18;
    for (; n; n--) p += strlen((const char *)p) + 1;
    return p < m + (m[30] | m[31] << 8) ? (const char *)p : 0; /* the tiles' offset */
}

static void tut_update(void)
{
    /* the unit each step asks for, which the tutorial pays for */
    static const uint8_t asks[] = {0, 0, 0, U_CITY, U_PORT, 0, 0, U_SILO, U_ATOM, 0, 0};
    player_t *me = &g_pl[HUMAN];
    bool done = false;
    switch (tutStep) {
    case 0: done = me->alive; break;
    case 1: done = me->tiles > 9; break;
    case 2: done = me->ratio != 20; break;
    case 3: /* city */
    case 4: /* port */
    case 7: /* silo */
        done = count_units(HUMAN, asks[tutStep]);
        break;
    case 5: done = me->boats; break;
    case 6: done = me->allies; break;
    case 8: done = g_landLeft < g_mi.land; break; /* a nuke landed */
    case 9: done = g_winner; break;
    }
    if (done) {
        uint8_t u = asks[++tutStep];
        tutText = 0;
        if (u) {
            uint32_t cost = unit_cost(HUMAN, u);
            if (me->gold < cost) me->gold = cost;
        }
    }
    if (!tutText) tutText = tut_str(tutStep);
    hud_tip(tutText);
}

/* Soft key labels per menu (0 = filled in below) and the unit each key buys,
 * for its price. In normal mode a key is greyed out when you cannot pay for
 * it; pro mode also prints prices and troop counts under the labels. */
static const char *const keyLabel[M_WATER + 1][5] = {
    [M_MAIN] = {0, "Boat", "Build", "Nuke", "More"},
    [M_BUILD] = {"City", "Port", "Factory", "Defense", "More"},
    [M_BUILD2] = {"Silo", "SAM", "", "", "Back"},
    [M_NUKE] = {"Atom", "Hydro", "MIRV", "", "Back"},
    [M_MORE] = {"Diplo", "Atk -", "Atk +", "Info", 0},
    [M_DIPLO] = {"Ally", "Target", "Embargo", "Retreat", "Back"},
    [M_SHIP] = {"Go here", "", "", "", "Done"},
    [M_REQ] = {"Accept", "Refuse", "", "", ""},
    [M_SPAWN] = {"Start", "", "", "", "Quit"},
    [M_PAUSE] = {"Resume", "Help", "Save", "", "Quit"},
    [M_END] = {"Menu", 0, "", "", ""},
    [M_WATER] = {"Warship", "Port", "", "", "Back"}, /* the port snaps to the nearest coast */
};
/* label colours, matching the help pages; 0 = white */
static const uint8_t keyColor[M_WATER + 1][5] = {
    [M_MAIN] = {C_RED, C_CYAN, C_YELLOW, C_ORANGE},
    [M_NUKE] = {C_ORANGE, C_ORANGE, C_ORANGE},
    [M_MORE] = {C_CYAN, C_RED, C_RED, C_YELLOW},
    [M_DIPLO] = {C_CYAN, C_RED, C_YELLOW},
    [M_REQ] = {C_GREEN, C_RED},
    [M_SPAWN] = {C_GREEN},
};
static const uint8_t keyUnit[M_WATER + 1][4] = {
    [M_BUILD] = {U_CITY, U_PORT, U_FACTORY, U_POST},
    [M_BUILD2] = {U_SILO, U_SAM},
    [M_NUKE] = {U_ATOM, U_HYDRO, U_MIRV},
    [M_WATER] = {U_WARSHIP, U_PORT},
};

/* the menu whose keys are shown */
static uint8_t key_menu(void) { return menu == M_BUILD && on_water() ? M_WATER : menu; }

static void draw_keys(void)
{
    static char c[5][10], spd[10];
    const char *top[5], *bot[5];
    uint8_t col[5], i, o, m = key_menu();
    bool silo = find_silo(HUMAN) >= 0;
    const player_t *me = &g_pl[HUMAN];
    for (i = 0; i < 5; i++) {
        uint8_t u = i < 4 ? keyUnit[m][i] : 0;
        top[i] = keyLabel[m][i];
        bot[i] = c[i];
        col[i] = keyColor[m][i] ? keyColor[m][i] : C_WHITE;
        c[i][0] = 0;
        if (u) {
            uint32_t cost = unit_cost(HUMAN, u);
            fmt_num(c[i], cost);
            if (me->gold < cost || (IS_NUKE(u) && !silo)) col[i] = C_DIM;
        }
    }
    switch (menu) {
    case M_MAIN:
        fmt_troops(c[1], send_amount());
        if (on_water() && own_ship_at_cursor() >= 0) {
            top[0] = "Ship";
            col[0] = C_WHITE;
            bot[0] = "select";
        } else {
            s_fmt(spd, "Atk %d%%", (unsigned)me->ratio);
            top[0] = spd;
            bot[0] = c[1];
        }
        break;
    case M_MORE:
        s_fmt(spd, "Speed x%d", (unsigned)speed);
        top[4] = spd;
        if (me->ratio <= 10) col[1] = C_DIM;
        if (me->ratio >= 100) col[2] = C_DIM;
        break;
    case M_DIPLO:
        o = owner_at_cursor();
        if (o && MY_ALLY(o)) top[0] = "Betray", col[0] = C_RED;
        if (o && TEAMMATE(HUMAN, o)) { /* teammates take donations, in pro mode */
            top[0] = proMode ? "Troops" : "";
            top[1] = proMode ? "Gold" : "";
            col[0] = C_WHITE;
            col[1] = C_YELLOW;
        }
        if (o && mbit(&me->embargo, o)) top[2] = "Trade";
        if (!o || o == HUMAN) col[0] = col[1] = col[2] = C_DIM;
        break;
    case M_SHIP:
        bot[0] = "patrol";
        break;
    case M_SPAWN:
        bot[0] = "here";
        break;
    case M_PAUSE:
        if (!me->alive || tutorial) col[2] = C_DIM;
        break;
    case M_END:
        top[1] = me->alive ? "Continue" : "Watch";
        break;
    }
    if (spectate && menu == M_MAIN) /* watching: no actions */
        for (i = 0; i < 5; i++) top[i] = bot[i] = "";
    hud_keys(top, proMode ? bot : 0, col);
}

/* ---------------------------------------------------------------- screens --- */
/* How to play: four pages. A row is led by key caps ('|' between keys), a
 * unit's sprite or a coloured word, followed by its text (\n breaks lines).
 * The texts are in the tutorial's map file (tools/tutorial.py): the page
 * titles, then each row's lead and text. Here each row's sprite and colour. */
#define CAPS 0xFF
#define HELP_PAGES 4
#define HELP_TEXTS 11 /* the tutorial's prompts come first */
static const uint8_t helpStart[HELP_PAGES + 1] = {0, 6, 12, 18, 24};
static const uint8_t helpIcon[24] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                     U_CITY, U_PORT, U_FACTORY, U_POST, U_SILO, U_SAM,
                                     U_BOAT, U_TRADE, U_WARSHIP, U_ATOM, 0, 0};
static const uint8_t helpColor[24] = {CAPS, CAPS, CAPS, CAPS, CAPS, CAPS,
                                      C_GREEN, C_RED, C_CYAN, C_WHITE, C_YELLOW, C_GREEN,
                                      C_WHITE, C_WHITE, C_WHITE, C_WHITE, C_WHITE, C_WHITE,
                                      C_CYAN, C_WHITE, C_WHITE, C_ORANGE, C_CYAN, C_YELLOW};

/* title: offer the tutorial (returns true when chosen) */
static bool help_screen(bool title)
{
    const char *keys[5] = {"< Prev", "Next >", title ? "Tutorial" : "", "", "Back"};
    uint8_t page = 0, k;
    r_player_colors(); /* sprites in your colours */
    for (;;) {
        char buf[8];
        int y = 34;
        hud_panel();
        hud_center("HOW TO PLAY", 4, C_YELLOW);
        if (!tut_str(HELP_TEXTS + HELP_PAGES + 2 * 24 - 1)) { /* no texts in the tutorial map */
            hud_center("Send CFTUTOR.8xv for the tutorial", 100, C_WHITE);
            goto keys;
        }
        hud_text(tut_str(HELP_TEXTS + page), 8, 18, C_WHITE);
        buf[0] = (char)('1' + page);
        buf[1] = '/';
        buf[2] = (char)('0' + HELP_PAGES);
        buf[3] = 0;
        hud_text(buf, SCR_W - 30, 18, C_DIM);
        gfx_SetColor(C_GREY);
        gfx_HorizLine_NoClip(8, 29, SCR_W - 16);
        for (k = helpStart[page]; k < helpStart[page + 1]; k++) {
            const char *lead = tut_str(HELP_TEXTS + HELP_PAGES + 2 * k);
            uint8_t icon = helpIcon[k], color = helpColor[k];
            if (color == CAPS) {
                /* key caps, one per '|'-separated name */
                const char *p = lead;
                int x = 8;
                while (*p) {
                    uint8_t n = 0;
                    while (*p && *p != '|' && n < sizeof buf - 1) buf[n++] = *p++;
                    buf[n] = 0;
                    if (*p) p++;
                    x += hud_keycap(buf, x, y - 3) + 3;
                }
            } else if (icon) {
                r_icon(icon, 16, y + 3);
                hud_text(lead, 30, y, color);
            } else
                hud_text(lead, 8, y, color);
            y = hud_lines(lead + strlen(lead) + 1, icon ? 130 : 104, y, C_WHITE) + 9;
        }
    keys:
        hud_keys(keys, 0, 0);
        k = wait_key();
        if (k == K_F1 || k == K_LEFT || k == K_F2 || k == K_RIGHT || k == K_ENTER)
            page = cycle(page, HELP_PAGES, !(k == K_F1 || k == K_LEFT));
        else if (k == K_F3 && title) return true;
        else if (k == K_CLEAR || k == K_F5) return false;
    }
}

/* the info and statistics pages: a title, then "label   value" rows */
static int rowY, rowX;

static void page_title(const char *s, int x)
{
    hud_panel();
    hud_center(s, 6, C_YELLOW);
    rowX = x;
}

static void row(const char *label, const char *value, uint8_t col)
{
    hud_text(label, 8, rowY, C_DIM);
    hud_text(*value ? value : "-", rowX, rowY, col);
    rowY += 14;
}

/* a row from a format (see s_fmt) */
static void rowf(const char *label, uint8_t col, const char *f, ...)
{
    char buf[64];
    va_list ap;
    va_start(ap, f);
    s_vfmt(buf, f, ap);
    va_end(ap);
    row(label, buf, col);
}

/* a row listing items, each added (from a format) if it still fits */
static char *listBuf, *listP;

static void list_add(const char *f, ...)
{
    char tmp[40];
    va_list ap;
    va_start(ap, f);
    s_vfmt(s_cat(tmp, listP == listBuf ? "" : ", "), f, ap);
    va_end(ap);
    if (listP == listBuf || gfx_GetStringWidth(listBuf) + gfx_GetStringWidth(tmp) <= 214) listP = s_cat(listP, tmp);
}

static void list_row(const char *label, uint8_t col)
{
    row(label, listBuf, col);
    *(listP = listBuf) = 0;
}

/* everything about your nation that the slim status bar leaves out */
static void you_page(void)
{
    const player_t *me = &g_pl[HUMAN], *pl;
    const attack_t *a;
    char buf[64], *p;
    uint8_t i, n, alive = 0, rank = 1;
    uint32_t out = troops_out(HUMAN);
    static const uint8_t types[] = {U_CITY, U_PORT, U_FACTORY, U_POST, U_SILO, U_SAM};
    static const char *const names[2][6] = {{"city", "port", "factory", "post", "silo", "SAM"},
                                            {"cities", "ports", "factories", "posts", "silos", "SAMs"}};

    page_title("YOUR NATION", 96);
    rowY = 24;
    *(listP = listBuf = buf) = 0;
    rowf("Troops", C_WHITE, "%t / %t   +%t/s", me->troops, me->maxTroops, me->growth * 10);
    if (outFronts || outBoats) {
        p = s_fmt(buf, "%t on %d front%s", out, (unsigned)outFronts, outFronts == 1 ? "" : "s");
        if (outBoats) s_fmt(p, ", %d boat%s", (unsigned)outBoats, outBoats == 1 ? "" : "s");
    }
    list_row("Attacking", C_ORANGE);
    rowf("Gold", C_YELLOW, "$%n", me->gold);

    for (i = 1, pl = &g_pl[1]; i <= g_nplayers; i++, pl++)
        if (pl->alive) {
            alive++;
            rank += pl->tiles > me->tiles;
        }
    rowf("Land", C_GREEN, "%p   rank %d of %d", (int)land_pct100(HUMAN), (unsigned)rank, (unsigned)alive);

    for (i = 0; i < sizeof types; i++)
        if ((n = count_units(HUMAN, types[i]))) list_add("%d %s", (unsigned)n, names[n > 1][i]);
    list_row("Buildings", C_WHITE);
    n = count_units(HUMAN, U_WARSHIP);
    rowf("Navy", C_WHITE, "%d warship%s", (unsigned)n, n == 1 ? "" : "s");

    /* alliances with the time they have left */
    for (i = 2; i <= g_nplayers; i++)
        if (MY_ALLY(i) && !TEAMMATE(HUMAN, i)) {
            uint16_t left = (uint16_t)(me->allyUntil[i] - (uint16_t)(g_tick >> 4));
            list_add("%s %T", g_pl[i].name, (uint32_t)((unsigned)left * 16 / 10)); /* fits in 24 bits */
        }
    list_row("Allies", C_CYAN);

    /* who attacks you, with how many troops */
    for (a = g_at; a < g_at + MAX_ATTACKS; a++)
        if (a->active && a->def == HUMAN && !a->retreat) list_add("%s %t", g_pl[a->att].name, a->troops);
    list_row("Attacked by", *buf ? C_RED : C_WHITE);

    for (i = 2, pl = &g_pl[2]; i <= g_nplayers; i++, pl++)
        if (pl->alive && mbit(&me->embargo, i)) list_add("%s", pl->name);
    list_row("Embargo", C_WHITE);

    if (me->target && g_pl[me->target].alive) row("Target", g_pl[me->target].name, C_WHITE);
    if (me->traitor) row("Traitor", "allies trust you less", C_RED);
    rowf("Game time", C_WHITE, "%T   speed x%d", (uint32_t)(g_tick / 10), (unsigned)speed);
}

/* the leaderboard's header and lines (also the teams') */
static void stat_head(const char *title)
{
    page_title(title, 0);
    hud_text("Land", 172, 22, C_DIM);
    hud_text("Troops", 222, 22, C_DIM);
    hud_text("Gold", 276, 22, C_DIM);
}

static void stat_row(int y, uint8_t id, const char *name, uint8_t col, uint16_t pct, uint32_t troops, uint32_t gold)
{
    char buf[16];
    gfx_SetColor(C_FILL + id);
    gfx_FillRectangle_NoClip(8, y, 8, 8);
    hud_text(name, 22, y, col);
    s_pct(buf, pct, proMode);
    hud_text(buf, 172, y, C_WHITE);
    fmt_troops(buf, troops);
    hud_text(buf, 222, y, C_WHITE);
    fmt_num(buf, gold);
    hud_text(buf, 276, y, C_YELLOW);
}

static void ranks_page(void)
{
    uint8_t order[MAXP], n = 0, i, j;
    char buf[32];
    for (i = 1; i <= g_nplayers; i++)
        if (g_pl[i].alive) order[n++] = i;
    for (i = 0; i + 1 < n; i++)
        for (j = (uint8_t)(i + 1); j < n; j++)
            if (g_pl[order[j]].tiles > g_pl[order[i]].tiles) {
                uint8_t t = order[i];
                order[i] = order[j];
                order[j] = t;
            }
    stat_head("LEADERBOARD");
    for (i = 0; i < n && i < 13; i++) {
        uint8_t id = order[i];
        const player_t *pl;
        int y = 34 + i * 13;
        /* always show the human, on the last line if needed */
        if (i == 12 && g_pl[HUMAN].alive) {
            for (j = 12; j < n; j++)
                if (order[j] == HUMAN) id = HUMAN;
        }
        pl = &g_pl[id];
        stat_row(y, id, pl->name, id == HUMAN ? C_GREEN : (MY_ALLY(id) ? C_CYAN : C_WHITE),
                 land_pct100(id), pl->troops, pl->gold);
    }
    s_fmt(buf, "%d players alive", (unsigned)n);
    hud_center(buf, 34 + 13 * 13 + 2, C_DIM);
}

/* team mode: each team's land, troops and gold */
static void teams_page(void)
{
    uint8_t t, i, n = g_cfg.teams == 1 ? 2 : g_cfg.teams, y = 34;
    char buf[32];
    stat_head("TEAMS");
    for (t = 1; t <= n; t++) {
        uint8_t first = 0, alive = 0;
        uint32_t tr = 0, gold = 0;
        const player_t *pl = &g_pl[1];
        for (i = 1; i <= g_nplayers; i++, pl++)
            if (pl->team == t) {
                if (!first) first = i;
                alive += pl->alive;
                tr += pl->troops;
                gold += pl->gold;
            }
        if (!first) continue;
        s_fmt(buf, g_cfg.teams == 1 ? (t == 1 ? "You" : "Bots, %d alive") : "Team %d, %d alive",
              (unsigned)(g_cfg.teams == 1 ? alive : t), (unsigned)alive);
        stat_row(y, first, buf, t == 1 ? C_GREEN : C_WHITE, team_pct100(first), tr, gold);
        y += 13;
    }
}

/* a set of full-screen pages, one soft key each (the shown one in yellow),
 * Back on the last key; the arrows step through the pages */
static void page_set(const char *const *keys, void (*const *draw)(void), uint8_t n)
{
    uint8_t page = 0, k, col[5];
    for (;;) {
        draw[page]();
        for (k = 0; k < 5; k++) col[k] = k >= n ? C_WHITE : page == k ? C_YELLOW : C_DIM;
        hud_keys(keys, 0, col);
        k = wait_key();
        if (k < n)
            page = k; /* K_F1, K_F2... are 0, 1... */
        else if (k == K_LEFT && page)
            page--;
        else if (k == K_RIGHT && page + 1 < n)
            page++;
        else if (k == K_CLEAR || k == K_F5 || k == K_ENTER)
            break;
    }
}

/* More > Info: your nation, the leaderboard, and the teams in team mode */
static void info_screen(void)
{
    static const char *keys[5] = {"You", "Ranks", "", "", "Back"};
    static void (*const pages[3])(void) = {you_page, ranks_page, teams_page};
    keys[2] = g_cfg.teams ? "Teams" : "";
    page_set(keys, pages, g_cfg.teams ? 3 : 2);
}

/* ---------------------------------------------------------------- saves --- */
/* A saved game is split over AppVars CFSAVE0, CFSAVE1... of up to 8 KB, each
 * moved to the archive as soon as it is full, so saving needs little free
 * RAM. A part stays in RAM if archiving it would start a garbage collect:
 * the OS would ask on a 16-bit screen, wiping the map kept in video memory. */
#define SAVE_PARTS 8
#define SAVE_PART 8192
static char partName[] = "CFSAVE0";
static uint8_t svH, svPart;
static uint16_t svLeft;
static bool svInRam;
static const char *loadErr;

typedef struct {
    char magic[4];
    char map[9]; /* map AppVar */
    uint8_t zoom, speed;
    uint16_t curx, cury;
} save_hdr_t;

static void part_select(uint8_t i) { partName[6] = (char)('0' + i); }

static void save_delete(void)
{
    uint8_t i;
    for (i = 0; i < SAVE_PARTS; i++) {
        part_select(i);
        ti_Delete(partName);
    }
    scratch_fix();
}

static bool save_exists(void)
{
    uint8_t h;
    part_select(0);
    h = ti_Open(partName, "r");
    if (h) ti_Close(h);
    return h != 0;
}

static void part_close(bool archive)
{
    if (!svH) return;
    if (archive) {
        if (ti_ArchiveHasRoom((uint24_t)ti_GetSize(svH) + 64) && ti_SetArchiveStatus(true, svH))
            ;
        else
            svInRam = true;
    }
    ti_Close(svH);
    svH = 0;
    svPart++;
    scratch_fix();
}

bool plat_save_write(const void *p, uint16_t n)
{
    const uint8_t *s = p;
    while (n) {
        uint16_t k;
        if (!svH) {
            if (svPart >= SAVE_PARTS) return false;
            part_select(svPart);
            svH = ti_Open(partName, "w");
            if (!svH) return false;
            svLeft = SAVE_PART;
        }
        k = n < svLeft ? n : svLeft;
        if (ti_Write(s, k, 1, svH) != 1) return false;
        s += k;
        n -= k;
        svLeft -= k;
        if (!svLeft) part_close(true);
    }
    return true;
}

bool plat_save_read(void *p, uint16_t n)
{
    uint8_t *d = p;
    while (n) {
        size_t got;
        if (!svH) {
            if (svPart >= SAVE_PARTS) return false;
            part_select(svPart);
            svH = ti_Open(partName, "r");
            if (!svH) return false;
        }
        got = ti_Read(d, 1, n, svH);
        d += got;
        n -= (uint16_t)got;
        if (n) part_close(false);
    }
    return true;
}

static bool save_game(void)
{
    save_hdr_t h;
    bool ok;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, "CFS1", 4);
    strcpy(h.map, mapNames[g_cfg.map]);
    h.zoom = zoom;
    h.speed = speed;
    h.curx = curx;
    h.cury = cury;
    save_delete();
    svH = svPart = 0;
    svInRam = false;
    ok = plat_save_write(&h, sizeof h) && game_save();
    part_close(ok);
    if (!ok) save_delete();
    return ok;
}

static bool load_game(void)
{
    save_hdr_t h;
    uint8_t i = 0;
    bool ok = false;
    svH = svPart = 0;
    loadErr = "The saved game is damaged";
    if (plat_save_read(&h, sizeof h) && !memcmp(h.magic, "CFS1", 4)) {
        h.map[8] = 0;
        while (i < nMaps && strcmp(mapNames[i], h.map)) i++;
        if (i == nMaps)
            loadErr = "Its map file is missing";
        else if (game_load(i)) {
            ok = true;
            zoom = h.zoom && h.zoom <= 8 && !(h.zoom & (h.zoom - 1)) ? h.zoom : 2; /* 1 2 4 8 */
            speed = (h.speed == 2 || h.speed == 4) ? h.speed : 1;
            curx = h.curx > 0 && h.curx < g_W - 1 ? h.curx : g_W / 2;
            cury = h.cury > 0 && h.cury < g_H - 1 ? h.cury : g_H / 2;
        }
    }
    part_close(false);
    if (ok) loadErr = 0;
    return ok;
}

/* ----------------------------------------------------------- statistics --- */
/* Lifetime statistics (title screen > Stats), kept in the AppVar CFSTATS and
 * written when a game is left or saved. Counted where the human acts, plus
 * what each tick gave (gold, land): nothing scans the map. A resumed save
 * adds only what is played after it. */
#define ST_VAR "CFSTATS"
#define ST_MAPS 8
static struct {
    struct {
        char name[MAP_NAME_LEN];
        uint16_t n;
    } map[ST_MAPS]; /* games per map */
    uint32_t v[ST_N];
} st;
static uint32_t stGold;
static uint16_t stTiles;
static clock_t stT0;

void stats_add(uint8_t field, uint32_t n)
{
    if (!tutorial) st.v[field] += n; /* the tutorial is not a game */
}

static void stats_load(void)
{
    uint8_t h = ti_Open(ST_VAR, "r");
    if (!h) return;
    ti_Read(&st, 1, sizeof st, h); /* a shorter, older file leaves the rest at 0 */
    ti_Close(h);
}

static void stats_save(void)
{
    uint32_t s = (clock() - stT0) / CLOCKS_PER_SEC;
    uint8_t h = ti_Open(ST_VAR, "w");
    st.v[ST_SECS] += s;
    stT0 += s * CLOCKS_PER_SEC;
    if (h) {
        ti_Write(&st, sizeof st, 1, h);
        /* archived unless that would start a garbage collect (see saves) */
        if (ti_ArchiveHasRoom(sizeof st + 64)) ti_SetArchiveStatus(true, h);
        ti_Close(h);
    }
    scratch_fix();
}

/* gold and land already counted */
static void stats_base(void)
{
    stGold = g_pl[HUMAN].gold;
    stTiles = g_pl[HUMAN].tiles;
}

static void stats_tick(void)
{
    const player_t *me = &g_pl[HUMAN];
    uint16_t p;
    if (me->gold > stGold) stats_add(ST_GOLD, me->gold - stGold);
    if (me->tiles > stTiles) {
        stats_add(ST_TILES, me->tiles - stTiles);
        if ((p = land_pct100(HUMAN)) > st.v[ST_BEST]) st.v[ST_BEST] = p;
    }
    stats_base();
}

/* a new game has started on the current map */
static void stats_new_game(void)
{
    uint8_t i;
    stats_add(ST_PLAYED, 1);
    stats_base();
    /* shortcut: past ST_MAPS different maps the new ones are not counted */
    for (i = 0; i < ST_MAPS; i++) {
        if (!st.map[i].n) strcpy(st.map[i].name, g_mi.name);
        if (!strcmp(st.map[i].name, g_mi.name)) {
            st.map[i].n++;
            break;
        }
    }
}

static void stats_page(void)
{
    static const char *const label[ST_N] = {
        "Time played", "Games played", "Games won", "Games lost", "Purgatory wins",
        "Best land share", "Gold earned", "Troops sent", "Tiles taken", "Buildings placed",
        "Nukes launched", "Boats sent", "Nations defeated"};
    static const char *const fmt[ST_N] = {"%T", "%n", "%n", "%n", "%n", 0, "$%n",
                                          "%t", "%n", "%n", "%n", "%n", "%n"};
    static const uint8_t col[ST_N] = {C_WHITE, C_WHITE, C_GREEN, C_RED, C_GREEN, C_GREEN,
                                      C_YELLOW, C_WHITE, C_WHITE, C_WHITE, C_ORANGE, C_CYAN, C_WHITE};
    char buf[40];
    uint8_t i, m = 0;
    for (i = 1; i < ST_MAPS; i++)
        if (st.map[i].n > st.map[m].n) m = i;
    page_title("STATISTICS", 150);
    rowY = 26;
    for (i = 0; i < ST_N; i++) {
        if (i == ST_PURG && !st.v[i]) continue; /* the mode of issue #19 */
        if (i != ST_BEST)
            rowf(label[i], col[i], fmt[i], st.v[i]);
        else {
            if (st.map[m].n) rowf("Most played map", C_WHITE, "%s (%d)", st.map[m].name, (unsigned)st.map[m].n);
            s_pct(buf, (uint16_t)st.v[i], false);
            row(label[i], buf, col[i]);
        }
    }
}

/* a page of fixed centred lines (About, the low-RAM help) */
typedef struct {
    const char *text;
    uint8_t y, color;
} text_line_t;

static void center_lines(const text_line_t *line, uint8_t n)
{
    for (; n; n--, line++) hud_center(line->text, line->y, line->color);
}

/* the project: version, link, credits */
static void about_page(void)
{
    static const text_line_t lines[] = {
        {"CalcFront " CF_VERSION, 40, C_WHITE},
        {"A fan remake of OpenFront.io", 56, C_DIM},
        {"github.com/ArthusPVP/CalcFront", 80, C_CYAN},
        {"maps (c) OpenFront, CC BY-SA 4.0", 104, C_DIM},
        {"Built with the CE C toolchain and libraries", 120, C_DIM},
        {"Code written with Claude, an AI", 136, C_DIM},
    };
    page_title("ABOUT", 0);
    center_lines(lines, sizeof lines / sizeof *lines);
}

/* title > Stats: your statistics, then About */
static void stats_screen(void)
{
    static const char *const keys[5] = {"Stats", "About", "", "", "Back"};
    static void (*const pages[2])(void) = {stats_page, about_page};
    page_set(keys, pages, 2);
}

/* the home screen's backdrop: the first map (World if present) with a few
 * nations spread over it, as in a game under way */
static void grow(tile_t t, uint8_t owner, uint8_t size)
{
    tile_t *q = g_mem->vlist;
    uint8_t h = 0, e = 0, i;
    if (!IS_LAND(g_map[t]) || OWNER_OF(t)) return;
    g_mapClean = false;
    g_map[t] |= owner;
    q[e++] = t;
    while (h < e && e < size) {
        tile_t c = q[h++];
        for (i = 0; i < 4 && e < size; i++) {
            tile_t m = (tile_t)(c + g_dirofs[(uint8_t)(i + rnd()) & 3]);
            uint8_t b = g_map[m];
            if (!IS_LAND(b) || (b & T_OWNER) || !(rnd() & 3)) continue;
            g_map[m] = b | owner;
            q[e++] = m;
        }
    }
}

static void title_backdrop(void)
{
    uint8_t k, n;
    memset(g_un, 0, sizeof g_un);
    g_unHi = 0;
    if (!map_load_tiles(0, SIZE_NORMAL)) return;
    memset(g_pl, 0, sizeof g_pl);
    rnd_seed(rtc_Time());
    n = g_mi.nnations < 12 ? g_mi.nnations : 12;
    for (k = 1; k <= n; k++) {
        const map_nation_t *mn = &g_nat[rnd_n(g_mi.nnations)];
        g_pl[k].type = k == HUMAN ? PT_HUMAN : PT_NATION;
        grow(TILE(mn->x, mn->y), k, (uint8_t)(60 + rnd_n(150)));
    }
    r_player_colors();
    vy0 = 0; /* the whole screen above the keys, the logo on top */
    vh = keysY;
    r_backdrop();
    /* take the nations off again: the map is then as loaded, and the setup
     * screen can use it without unpacking it a second time */
    {
        uint8_t *p = g_map, *end = g_map + (uint16_t)(g_W * g_H);
        for (; p < end; p++)
            if (IS_LAND(*p)) *p &= (uint8_t)~T_OWNER;
        g_mapClean = true;
    }
}

#ifdef CF_SELFTEST
/* Self-test build (-DCF_SELFTEST): at tick 500 of a game, the hand-written
 * assembly against its C versions, on random and edge inputs and on copies
 * of the live game; the screen lists the mismatches (all must be 0). All the
 * tests together do not fit in RAM next to the game's work area: pick some
 * with -DCF_TESTS=mask (1 attack, 2 map, 4 economy, 8 units, 16 draw); the
 * compiler leaves out the others and their C versions; one per build fits. */
#ifndef CF_TESTS
#define CF_TESTS 1
#endif
static void self_test(void)
{
    static const char *const names[5] = {"attack ", "map ", "economy ", "units ", "draw "};
    uint16_t bad[5];
    uint8_t i;
    char buf[32], *p;
    memset(bad, 0xFF, sizeof bad); /* 65535: not in this build */
#if CF_TESTS & 1
    bad[0] = attack_selftest();
#endif
#if CF_TESTS & 2
    bad[1] = map_selftest();
#endif
#if CF_TESTS & 4
    bad[2] = econ_selftest();
#endif
#if CF_TESTS & 8
    bad[3] = units_selftest();
#endif
#if CF_TESTS & 16
    bad[4] = draw_selftest();
#endif
    gfx_FillScreen(C_BLACK);
    hud_center("ASSEMBLY SELF-TEST (mismatches)", 60, C_YELLOW);
    for (i = 0; i < 5; i++) {
        p = s_cat(buf, names[i]);
        if (bad[i] == 0xFFFF)
            s_cat(p, "not in this build");
        else
            s_num(p, bad[i]);
        hud_center(buf, 90 + i * 14, bad[i] == 0xFFFF ? C_DIM : bad[i] ? C_RED : C_GREEN);
    }
    wait_key();
    hud_invalidate(); /* the whole screen was cleared */
    r_request_full();
}
#endif

/* returns 0 to quit, 1 for a new game, 2 to continue the saved one, 3 for
 * the tutorial */
/* a line of the title's tagline: double size, white on a drop shadow */
static void big_line(const char *s, uint8_t y)
{
    int x = (SCR_W - (int)gfx_GetStringWidth(s)) / 2;
    hud_text(s, x + 2, y + 2, C_SHADOW);
    hud_text(s, x, y, C_WHITE);
}

static uint8_t title_screen(void)
{
    static const char *const keys[5] = {"New game", "Continue", "Help", "Stats", "Quit"};
    uint8_t k, col[5] = {C_GREEN, C_DIM, C_WHITE, C_WHITE, C_WHITE};
    bool cont = nMaps && save_exists();
    if (cont) col[1] = C_CYAN;
    ui_layout();
    for (;;) {
        hud_panel();
        if (nMaps) PROF_BOOT(0, title_backdrop());
        hud_logo(16);
        gfx_SetTextScale(2, 2);
        big_line("Conquer the world,", 64);
        big_line("one tile at a time", 84);
        gfx_SetTextScale(1, 1);
        if (loadErr) { /* a saved game shows as the Continue key in colour */
            gfx_SetColor(C_PANEL);
            gfx_FillRectangle_NoClip(0, keysY - 14, SCR_W, 14);
            hud_center(loadErr, keysY - 11, C_YELLOW);
        }
        if (!nMaps) {
            hud_center("No map files found!", 70, C_YELLOW);
            hud_center("Send the CF*.8xv files from maps/calc", 86, C_WHITE);
        }
        hud_keys(keys, 0, col);
        for (;;) {
            k = wait_key();
            if (k == K_F5 || k == K_CLEAR) return 0;
            if (k == K_F3 || k == K_F4) break;
            if ((k == K_F1 || k == K_ENTER) && nMaps) return 1;
            if (k == K_F2 && cont) return 2;
        }
        if (k == K_F4)
            stats_screen();
        else if (help_screen(true)) {
            if (map_variants(nMaps)) return 3;
            loadErr = "Send CFTUTOR.8xv for the tutorial";
        }
    }
}

static game_cfg_t cfg = {0, SIZE_NORMAL, DIFF_MEDIUM, 10, 10, 1, 1, 0};
static const char *const diffNames[] = {"Easy", "Medium", "Hard", "Impossible"};
static const char *const mulNames[N_MULS] = {"x0.5", "x1", "x1.5", "x2", "x3", "x5"};
#define SETUP_ROWS 8
#define SETUP_H 111
/* teams: most teams for the nations chosen (two players or more each) */
static uint8_t max_teams(void) { return cfg.nations < 3 ? 2 : (uint8_t)((cfg.nations + 1) / 2); }

/* nations: as many as the map has, 24 at most */
static uint8_t max_nations(void) { return g_mi.nnations > 24 ? 24 : g_mi.nnations; }

/* The Konami code on this screen (up up down down left right left right,
 * then B and A: the APPS and MATH keys) switches pro mode on or off. */
static const uint8_t konami[10] = {K_UP, K_UP, K_DOWN, K_DOWN, K_LEFT, K_RIGHT, K_LEFT, K_RIGHT, K_B, K_A};
static uint8_t konamiLast[10];

static bool konami_key(uint8_t k)
{
    memmove(konamiLast, konamiLast + 1, 9);
    konamiLast[9] = k;
    if (memcmp(konamiLast, konami, 10)) return false;
    memset(konamiLast, 0xFF, sizeof konamiLast);
    return true;
}

static void setup_draw(uint8_t sel, const char *note)
{
    char buf[24];
    uint8_t i;
    static const char *const labels[SETUP_ROWS] = {"Map", "Size", "Difficulty", "Nations",
                                                   "Tribes", "Gold", "Troops", "Mode"};
    gfx_SetColor(C_PANEL);
    gfx_FillRectangle_NoClip(0, 0, SCR_W, SETUP_H);
    hud_center("NEW GAME", 2, C_YELLOW);
    if (proMode) hud_text("PRO", SCR_W - 30, 2, C_CYAN);
    for (i = 0; i < SETUP_ROWS; i++) {
        int y = 13 + i * 11;
        const char *v = buf;
        hud_text(labels[i], 40, y, i == sel ? C_YELLOW : C_DIM);
        switch (i) {
        case 0: v = g_mi.name; break;
        case 1:
            if (g_mi.nvar < 2)
                v = "Normal (only)";
            else
                s_fmt(buf, "%s%dx%d", cfg.size ? "Large " : "Normal ", (unsigned)g_W, (unsigned)g_H);
            break;
        case 2: v = diffNames[cfg.difficulty]; break;
        case 5:
        case 6: v = mulNames[((uint8_t *)&cfg)[i]]; break;
        case 7:
            v = cfg.teams == 1 ? "Purgatory" : "Free for all";
            if (cfg.teams > 1) s_fmt(buf, "%d teams", (unsigned)cfg.teams), v = buf;
            break;
        default: fmt_num(buf, ((uint8_t *)&cfg)[i]); /* nations, tribes */
        }
        hud_text(v, 154, y, C_WHITE);
    }
    hud_text("<", 140, 13 + sel * 11, C_YELLOW);
    hud_text(">", 290, 13 + sel * 11, C_YELLOW);
    if (note)
        hud_center(note, 101, C_CYAN);
    else
        hud_text("Y= start  CLEAR back  arrows change", 24, 101, C_DIM);
}

static void setup_load_map(void)
{
    memset(g_un, 0, sizeof g_un);
    g_unHi = 0;
    if (cfg.size >= map_variants(cfg.map)) cfg.size = SIZE_NORMAL;
    if (!map_load_tiles(cfg.map, cfg.size)) return;
    if (cfg.nations > max_nations()) cfg.nations = max_nations();
    if (cfg.tribes > 30 - cfg.nations) cfg.tribes = (uint8_t)(30 - cfg.nations);
    vy0 = SETUP_H;
    vh = 240 - SETUP_H;
    r_preview();
}

static bool setup_screen(void)
{
    uint8_t sel = 0, k;
    const char *note = 0;
    hud_panel();
    PROF_BOOT(1, setup_load_map());
    for (;;) {
        setup_draw(sel, note);
        note = 0;
        k = wait_press();
        if (k == K_CLEAR) return false;
        if (k == K_F1 || k == K_ENTER) return true;
        if (((k >= K_UP && k <= K_RIGHT) || k >= K_A) && konami_key(k)) {
            proMode = !proMode;
            settings_save();
            note = proMode ? "PRO MODE ON: every number on screen" : "Pro mode off";
        } else if (k == K_UP || k == K_DOWN)
            sel = cycle(sel, SETUP_ROWS, k == K_DOWN);
        else if (k == K_LEFT || k == K_RIGHT) {
            bool right = k == K_RIGHT;
            uint8_t *v = (uint8_t *)&cfg + sel;
            if (sel == 3 || sel == 4) { /* nations, tribes: 30 players at most */
                if (!right) {
                    if (*v) --*v;
                } else if (cfg.nations + cfg.tribes < 30 && (sel == 4 || cfg.nations < max_nations()))
                    ++*v;
            } else if (sel == 7) { /* free for all, 2 teams ... max_teams() teams, purgatory */
                if (right)
                    cfg.teams = cfg.teams == 1 ? 0 : cfg.teams >= max_teams() ? 1 : cfg.teams ? cfg.teams + 1 : 2;
                else
                    cfg.teams = cfg.teams == 0 ? 1 : cfg.teams == 1 ? max_teams() : cfg.teams == 2 ? 0 : cfg.teams - 1;
            } else { /* map, size, difficulty, gold, troops: cycle */
                uint8_t n = sel == 0 ? nMaps : sel == 1 ? g_mi.nvar > 1 ? 2 : 1 : sel == 2 ? 4 : N_MULS;
                *v = cycle(*v, n, right);
                if (sel < 2 && n > 1) setup_load_map();
            }
            if (cfg.teams > max_teams()) cfg.teams = max_teams(); /* fewer nations */
        }
    }
}

/* ----------------------------------------------------------------- actions --- */

static void act_attack(bool boat)
{
    tile_t t = cur_tile();
    uint8_t b = g_map[t], o = b & T_OWNER, col = C_WHITE;
    uint32_t had = g_pl[HUMAN].troops;
    const char *s = 0;
    if (!IS_LAND(b))
        s = "Aim at land";
    else if (o == HUMAN)
        s = "That is your own land";
    else if (o && MY_ALLY(o))
        s = TEAMMATE(HUMAN, o) ? "That is a teammate" : "That is an ally (Diplo to betray)";
    else if (boat) {
        if (launch_boat(HUMAN, t, send_amount())) {
            s = "Boat launched";
            col = C_GREEN;
            stats_add(ST_BOATS, 1);
        }
    } else if (!borders(HUMAN, o)) {
        s = "No land border - use Boat";
        col = C_YELLOW;
    } else if (!attack_start(HUMAN, o, send_amount(), true))
        s = "Not enough troops";
    if (s) msg(s, col);
    stats_add(ST_TROOPS, had - g_pl[HUMAN].troops);
}

/* Port snapping: the nearest tile within 8 of the cursor where a port may go
 * (own coast, away from other stations), so a port can be placed by
 * aiming roughly at the shore, from land or from the sea; NO_TILE if none */
#define SNAP_R 8
static tile_t port_snap(void)
{
    int dx, dy, best = SNAP_R * SNAP_R + 1;
    tile_t found = NO_TILE;
    for (dy = -SNAP_R; dy <= SNAP_R; dy++) {
        int y = (int)cury + dy;
        if (y < 1 || y >= (int)g_H - 1) continue;
        for (dx = -SNAP_R; dx <= SNAP_R; dx++) {
            int x = (int)curx + dx, d = dx * dx + dy * dy;
            tile_t u;
            if (x < 1 || x >= (int)g_W - 1 || d >= best) continue;
            u = TILE(x, y);
            if (can_build(HUMAN, U_PORT, u)) {
                best = d;
                found = u;
            }
        }
    }
    return found;
}

/* Diplo keys 0-3 (the messages follow what the simulation reports) */
static void act_diplo(uint8_t k)
{
    uint8_t o = owner_at_cursor(), col = C_WHITE;
    player_t *me = &g_pl[HUMAN], *to = &g_pl[o];
    char buf[48];
    const char *s = buf;
    if (k == 3) {
        attack_retreat(HUMAN, o);
        s = "Retreating";
    } else if (!o || o == HUMAN)
        s = "Aim at another player";
    else if (TEAMMATE(HUMAN, o) && k < 2) {
        /* donations to a teammate (pro mode): a third of your troops (at
         * most the room under their cap) or of your gold */
        uint32_t n = (k ? me->gold : me->troops) / 3, room = to->maxTroops > to->troops ? to->maxTroops - to->troops : 0;
        if (!proMode) return;
        if (k) {
            me->gold -= n;
            to->gold += n;
        } else {
            if (n > room) n = room;
            sub_troops(HUMAN, n);
            add_troops(o, n);
        }
        s_fmt(buf, k ? "Sent $%n to %s" : "Sent %t troops to %s", n, to->name);
        col = C_GREEN;
    } else if (k == 0) {
        if (!MY_ALLY(o)) {
            msg("Alliance request sent", C_WHITE);
            ally_request(HUMAN, o);
            return;
        }
        ally_break(HUMAN, o);
        s_fmt(buf, "You betrayed %s", to->name);
        col = C_RED;
    } else if (k == 1) {
        me->target = me->target == o ? 0 : o;
        s = me->target ? "Target marked for your allies" : "Target cleared";
    } else {
        ((uint8_t *)&me->embargo)[g_bitLo[o]] ^= g_bitMask[o];
        s = mbit(&me->embargo, o) ? "Trade stopped" : "Trade resumed";
    }
    msg(s, col);
}

static void ship_order(void)
{
    tile_t t = cur_tile();
    unit_t *u = r_sel >= 0 ? &g_un[r_sel] : 0;
    if (!u || u->type != U_WARSHIP || u->owner != HUMAN) {
        set_menu(M_MAIN);
        return;
    }
    if (IS_LAND(g_map[t]) || (g_map[t] & T_COMP) != (g_map[u->pos] & T_COMP)) {
        msg("Pick water on the same sea", C_YELLOW);
        return;
    }
    warship_order((uint8_t)r_sel, t);
    msg("Warship on its way", C_GREEN);
    set_menu(M_MAIN);
}

static void softkey(uint8_t k)
{
    tile_t t = cur_tile();
    player_t *me = &g_pl[HUMAN];
    uint8_t m = key_menu(), u = k < 4 ? keyUnit[m][k] : 0, o;
    /* the menu each key opens, + 1 (0: none) */
    static const uint8_t opens[M_WATER + 1][5] = {
        [M_MAIN] = {0, 0, M_BUILD + 1, M_NUKE + 1, M_MORE + 1},
        [M_BUILD] = {0, 0, 0, 0, M_BUILD2 + 1},
        [M_BUILD2] = {0, 0, 0, 0, M_BUILD + 1},
        [M_NUKE] = {0, 0, 0, 0, M_MAIN + 1},
        [M_MORE] = {M_DIPLO + 1},
        [M_DIPLO] = {0, 0, 0, 0, M_MAIN + 1},
        [M_SHIP] = {0, 0, 0, 0, M_MAIN + 1},
        [M_WATER] = {0, 0, 0, 0, M_MAIN + 1},
    };
    if ((o = opens[m][k])) {
        set_menu(o - 1);
        return;
    }
    switch (m) {
    case M_MAIN:
        if (k == 0) {
            int16_t s = on_water() ? own_ship_at_cursor() : -1;
            if (s >= 0) {
                set_menu(M_SHIP);
                r_sel = s;
                msg("Move the cursor, then Go here", C_CYAN);
            } else
                act_attack(false);
        } else
            act_attack(true);
        break;
    case M_WATER:
        if (k == 0) {
            if (build(HUMAN, U_WARSHIP, t)) msg("Warship launched", C_GREEN);
            break;
        }
        /* fall through: Port */
    case M_BUILD:
    case M_BUILD2:
        if (u) {
            bool up, snapped = false;
            if (u == U_PORT && !can_build(HUMAN, U_PORT, t)) {
                tile_t s = port_snap();
                if (s != NO_TILE) {
                    curx = tx(s);
                    cury = ty(s);
                    r_follow_cursor();
                    infoDirty = true;
                    t = s;
                    snapped = true;
                }
            }
            up = has_struct(t);
            if (build(HUMAN, u, t)) {
                msg(up ? "Upgraded" : snapped ? "Port placed on the nearest coast" : "Construction started",
                    C_GREEN);
                stats_add(ST_BUILDS, !up);
            }
        }
        break;
    case M_NUKE:
        if (u && u != nukeSel) { /* first press aims: shows that bomb's ring */
            aim_nuke(u);
            msg(u == U_MIRV ? "Again: fire. Warheads hit all its land" : "Press again to fire", C_ORANGE);
        } else if (u && launch_nuke(HUMAN, u, t)) {
            msg("Missile launched!", C_RED);
            stats_add(ST_NUKES, 1);
        }
        break;
    case M_MORE:
        if (k == 1 && me->ratio > 10) me->ratio -= 10;
        if (k == 2 && me->ratio < 100) me->ratio += 10;
        if (k == 3) {
            info_screen();
            map_redraw();
            r_request_full();
        }
        if (k == 4) speed = speed == 4 ? 1 : speed * 2;
        break;
    case M_DIPLO:
        act_diplo(k);
        break;
    case M_SHIP:
        if (k == 0) ship_order();
        break;
    case M_REQ:
        if (k < 2) {
            ally_answer(reqPlayer, HUMAN, k == 0);
            if (k == 1) msg("Alliance refused", C_WHITE);
            set_menu(menuBack);
        }
        break;
    }
    keysDirty = true;
}

/* -------------------------------------------------------------------- play --- */
static void banner(const char *a, const char *b, uint8_t col)
{
    gfx_SetColor(C_BLACK);
    gfx_FillRectangle_NoClip(50, 80, 220, 56);
    gfx_SetColor(col);
    gfx_Rectangle_NoClip(50, 80, 220, 56);
    gfx_SetTextScale(2, 2);
    hud_center(a, 88, col);
    gfx_SetTextScale(1, 1);
    hud_center(b, 116, C_WHITE);
}

static void pause_banner(const char *sub) { banner("PAUSED", sub, C_YELLOW); }

/* a menu shown with a banner over the map */
static void menu_banner(uint8_t m, const char *a, const char *b, uint8_t col)
{
    set_menu(m);
    r_frame();
    banner(a, b, col);
}

/* back to the main menu with the game running; returns the time to tick from */
static unsigned play_on(void)
{
    set_menu(M_MAIN);
    r_request_full();
    return clock24();
}

/* Pause menu > Save. Only while you are still in the game. */
static void act_save(void)
{
    if (!g_pl[HUMAN].alive) {
        pause_banner("The game is over");
        return;
    }
    pause_banner("Saving...");
    if (!save_game())
        pause_banner("Not enough memory to save");
    else
        pause_banner(svInRam ? "Saved (in RAM: archive full)" : "Game saved");
    stats_save();
}

/* returns true to go back to the title screen, false to quit; with resume,
 * the game was just loaded */
static bool play(bool resume)
{
    unsigned last, hudT = 0; /* clock24() times */
    uint8_t hudN = 0;
    bool spawned = resume, moved;
    uint8_t endSeen; /* end banners already shown: 1 defeat, 2 winner */
    const unsigned period = CLOCKS_PER_SEC / 10;

    if (!resume) {
#ifdef CF_PERF
        PROF_BOOT(2, game_new(&cfg, 0xC0FFEEUL));
#else
        tutCfg.map = nMaps;
        game_new(tutorial ? &tutCfg : &cfg, (uint32_t)clock() * 2654435761UL + rtc_Time());
#endif
        PROF_BOOT(4, game_place_ai());
#ifdef CF_PERF
        PROF_BOOT(3, path_ready());
#endif
        zoom = 2;
        cursor_set(g_W / 2, g_H / 2);
        speed = 1;
        tutStep = 0;
        tutText = 0;
        if (tutorial) { /* the bots: tribes, on islands of their own */
            uint8_t i;
            for (i = 1; i < g_mi.nnations; i++)
                game_spawn(add_player(PT_TRIBE, g_nat[i].name), TILE(g_nat[i].x, g_nat[i].y));
            cursor_set(g_nat[0].x, g_nat[0].y);
        }
    }
    r_player_colors();
    ui_layout();
    vy0 = topH;
    vh = (uint8_t)(infoY - topH - (tutorial ? 36 : 0)); /* room for the prompt */
    r_reset();
    r_center(curx, cury);
    spectate = false;
    endSeen = g_winner ? 2 : 0; /* a loaded game played on after its winner */
    stT0 = clock();
    stats_base();
    msgFrames = 0;
    map_redraw();
#ifdef CF_PERF
    if (!resume) {
        uint16_t k;
        for (k = 0; k < 500; k++) {
            tile_t t = random_land();
            if (t != NO_TILE && game_spawn(HUMAN, t)) {
                curx = tx(t);
                cury = ty(t);
                break;
            }
        }
        r_center(curx, cury);
        memset(benchSum, 0, sizeof benchSum);
        benchCk[0] = sim_checksum();
        memset(g_prof, 0, sizeof g_prof);
        benchFrames = 0;
        spawned = spectate = true;
        speed = 4;
        resume = true;
    }
#endif
#ifdef CF_PERF
    PROF_BOOT(5, r_frame());
    {
        static const char lbl[6][4] = {"bd", "st", "nw", "pp", "ai", "dr"};
        char t[48], *q = t;
        uint8_t b;
        for (b = 0; b < 6; b++) {
            q = s_cat(q, lbl[b]);
            q = s_num(q, (uint32_t)g_boot[b] * 1000 / CLOCKS_PER_SEC);
            *q++ = ' ';
        }
        *q = 0;
        gfx_SetColor(C_BLACK);
        gfx_FillRectangle_NoClip(0, 100, SCR_W, 12);
        hud_text(t, 4, 102, C_CYAN);
        wait_key(); /* start-up timings (ms), until a key */
        r_request_full();
    }
#endif
    if (resume) {
        set_menu(M_MAIN);
        msg("Welcome back!", C_GREEN);
    } else {
        set_menu(M_SPAWN);
        msg("Choose where to start, then press Y=", C_YELLOW);
        msgFrames = 255;
    }
    keys_wait_release();
    last = clock24();

    for (;;) {
        uint8_t i, step;
        keys_scan();
        moved = false;

        /* cursor */
        step = 1;
        for (i = K_UP; i <= K_RIGHT; i++)
            if (held_long(i)) step = zoom < 4 ? 4 - zoom : 1;
        if (menu < M_PAUSE) {
            /* arrows move the cursor, 8 2 4 6 scroll the map: both in the
             * order up down left right (K_UP..K_RIGHT, K_8..K_6) */
            int s[2] = {0, 0};
            uint8_t z = 0;
            for (i = 0; i < 8; i++) {
                bool y = !(i & 2);
                int d;
                if (!rep(K_UP + i)) continue;
                if (i < 4) {
                    d = (i & 1) ? step : -step;
                    cursor_set(curx + (y ? 0 : d), cury + (y ? d : 0));
                    moved = true;
                } else {
                    d = (y ? vh : SCR_W) / zoom / 4;
                    s[!y] = (i & 1) ? d : -d;
                }
            }
            if (moved) r_follow_cursor();

            /* map scrolling */
            if (s[0] || s[1]) {
                int ox = camx, oy = camy;
                camx += s[1];
                camy += s[0];
                r_clamp_cam();
                if (ox != camx || oy != camy) {
                    /* drag the cursor along so it stays on screen; the
                     * renderer slides the picture already drawn */
                    cursor_set((int)curx + camx - ox, (int)cury + camy - oy);
                    moved = true;
                }
            }
            if (HIT(K_PLUS) && zoom < 8) zoom <<= 1, z = 1;
            if (HIT(K_MINUS) && zoom > 1) zoom >>= 1, z = 1;
            if (z) {
                r_center(curx, cury);
                set_menu(menu);
            }
        }
        if (moved) {
            if (msgFrames != 255) infoDirty = true;
            if (menu == M_MAIN || menu == M_BUILD || menu == M_DIPLO) keysDirty = true;
        }

        /* soft keys, then CLEAR as a sixth (K_CLEAR follows K_F5) */
        for (i = 0; i < 6; i++) {
            if (!HIT(K_F1 + i)) continue;
            if (menu == M_SPAWN) {
                if (i == 0) {
                    if (game_spawn(HUMAN, cur_tile())) {
                        path_ready(); /* the rest of the route guide, if any */
                        stats_new_game();
                        spawned = true;
                        last = clock24();
                        set_menu(M_MAIN);
                        msg("Good luck! Attack free land to grow", C_GREEN);
                    } else
                        msg("Pick free land away from others", C_YELLOW);
                }
                if (i >= 4) return true;
            } else if (menu == M_PAUSE) {
                if (i == 0 || i == 5) last = play_on();
                if (i == 1) {
                    help_screen(false);
                    map_redraw();
                    r_full();
                    pause_banner("");
                }
                if (i == 2 && !tutorial) act_save();
                if (i == 4) return true;
            } else if (menu == M_END) {
                if (i == 0 || i == 5) return true;
                if (i == 1) { /* Continue (still alive) or Watch */
                    spectate = !g_pl[HUMAN].alive;
                    last = play_on();
                }
            } else if (i == 5) {
                if (menu == M_MAIN)
                    menu_banner(M_PAUSE, "PAUSED", "", C_YELLOW);
                else if (menu != M_REQ)
                    set_menu(M_MAIN);
            } else if (!spectate)
                softkey(i);
        }
        if (HIT(K_ENTER) && !spectate) {
            if (menu == M_MAIN) act_attack(false);
            else if (menu == M_SHIP) ship_order();
        }

        /* simulation */
        if (spawned && menu < M_SPAWN) {
            unsigned now = clock24(), per = period / speed;
            uint8_t n = 0;
            /* catching up: at most `speed` ticks a frame, and none started
             * after a tenth of a second (slow ticks slow the game down rather
             * than freeze the screen and the keys) */
            while (now - last >= per && n < speed && clock24() - now < period) {
                game_tick();
                stats_tick();
#ifdef CF_SELFTEST
                if (g_tick == 500) self_test();
#endif
#ifdef CF_PERF
                if (g_tick == BENCH_TICKS) benchCheck = sim_checksum();
                {
                    uint8_t q;
                    for (q = 1; q < 12; q++)
                        if (g_tick == benchAt[q]) benchCk[q] = sim_checksum();
                }
#endif
                last += per;
                n++;
            }
            if (now - last > period * 3) last = now;
#ifdef CF_PERF
            {
                static uint16_t frames;
                static unsigned t0;
                frames++;
                if (n && (g_tick % 100) < n) {
                    uint8_t k, units = 0;
                    for (k = 0; k < g_unHi; k++) units += g_un[k].type != U_NONE;
                    perfTotal = now - t0;
                    perfFrames = frames;
                    perfUnits = units;
                    memcpy(perfShow, g_perf, sizeof perfShow);
                    for (k = 0; k < 12; k++) benchSum[k] += g_perf[k];
                    benchFrames += frames;
                    memset(g_perf, 0, sizeof g_perf);
                    t0 = now;
                    frames = 0;
                    perfDirty = true;
                    if (g_tick >= BENCH_TICKS) {
                        bench_report();
                        return true;
                    }
                }
            }
#endif
            /* the status bar every 0.4 s, the keys and info line every 1.6 s
             * (real time: at x4 speed, per tick would be every frame) */
            if (n && now - hudT >= (unsigned)(CLOCKS_PER_SEC * 4 / 10)) {
#ifdef CF_PERF
                clock_t th = clock();
                PROF(15, hud_top());
                g_perf[10] += clock() - th;
#else
                hud_top();
#endif
                hudT = now;
                if (++hudN == 4) {
                    hudN = 0;
                    infoDirty = keysDirty = true;
                }
            }

#ifdef CF_PERF
            if (0) { /* benchmark: leave requests pending, as the PC harness does */
#else
            if (menu == M_REQ && (clock24() - reqT >= REQ_TIME || !mbit(&g_pl[HUMAN].reqFrom, reqPlayer))) {
#endif
                if (mbit(&g_pl[HUMAN].reqFrom, reqPlayer)) ally_answer(reqPlayer, HUMAN, false);
                set_menu(menuBack);
            }
            if (menu == M_SHIP && (r_sel < 0 || g_un[r_sel].type != U_WARSHIP ||
                                   g_un[r_sel].owner != HUMAN))
                set_menu(M_MAIN);
            if (!(endSeen & 1) && !spectate && !g_pl[HUMAN].alive) {
                endSeen |= 1;
                if (g_winner != HUMAN) stats_add(ST_LOST, 1);
                menu_banner(M_END, "DEFEAT", "Your nation has fallen", C_RED);
            } else if (g_winner && !(endSeen & 2)) {
                endSeen |= 2;
                if (g_winner == HUMAN) {
                    stats_add(ST_WON, 1);
                    if (g_cfg.teams == 1) stats_add(ST_PURG, 1);
                    menu_banner(M_END, "VICTORY!", g_cfg.teams == 1 ? "You beat them all" : g_cfg.teams ? "Your team rules the world" : "You rule the world", C_GREEN);
                } else
                    menu_banner(M_END, "GAME OVER", g_pl[g_winner].name, C_YELLOW);
            }
        }

        /* while the player picks a start, build the route guide a row at a time */
        if (menu == M_SPAWN) path_prepare_step();
        if (menu < M_PAUSE) r_frame();
        if (tutorial) tut_update();
#ifdef CF_PERF
        clock_t hudT0 = clock();
        if (infoDirty || keysDirty) perfDirty = true;
#endif
        if (msgFrames == 1 && clock24() - msgT >= MSG_TIME) {
            msgFrames = 0;
            infoDirty = true;
        }
        if (infoDirty) {
            infoDirty = false;
            if (msgFrames)
                hud_info(msgBuf, msgColor, 0);
            else
                PROF(13, cursor_info());
        }
        if (keysDirty) {
            keysDirty = false;
            PROF(14, draw_keys());
        }
#ifdef CF_PERF
        g_perf[10] += clock() - hudT0;
        if (perfDirty) {
            perfDirty = false;
            perf_draw();
        }
#endif
    }
}

int main(void)
{
    bool mem = alloc_scratch();
    sim_tables();
    gfx_Begin();
    r_palette();
    gfx_SetTextTransparentColor(255);
    gfx_SetTextBGColor(255);
    if (!mem) {
        static const text_line_t lines[] = {
            {"Not enough free RAM", 30, C_YELLOW},
            {"CalcFront needs 21K of free RAM", 50, C_WHITE},
            {"1. Archive your programs and variables:", 76, C_WHITE},
            {"2nd + (mem), 2, 1, then enter on each item", 90, C_WHITE},
            {"(a * in front of a name means archived)", 104, C_DIM},
            {"2. Still not enough? Reset the RAM:", 130, C_WHITE},
            {"2nd + (mem), 7, 1, 2", 144, C_WHITE},
            {"Resetting the RAM DELETES everything", 166, C_RED},
            {"that is not archived!", 180, C_RED},
            {"press any key", 210, C_DIM},
        };
        hud_panel();
        center_lines(lines, sizeof lines / sizeof *lines);
        wait_key();
        gfx_End();
        return 0;
    }
    find_maps();
    settings_load();
    stats_load();
    for (;;) {
        uint8_t t = title_screen();
        bool more;
        if (!t) break;
        tutorial = t == 3;
        if (t == 2) {
            hud_panel();
            hud_center("Loading...", 110, C_WHITE);
            if (!load_game()) continue;
        } else if (!tutorial && !setup_screen())
            continue;
        more = play(t == 2);
        stats_save();
        if (!more) break;
    }
    gfx_End();
    ti_Delete(TMP_VAR);
    return 0;
}
