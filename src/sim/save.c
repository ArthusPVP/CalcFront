/* saving and resuming a game
 *
 * The front end writes its own header (map file name, view), then this
 * stream: magic, core values, players, active attacks (without their sample
 * of front tiles, rescanned on the next tick, except for a landed boat's
 * attack, which only grows from its own front), units, the owner and fallout
 * of every land tile (run-length coded), and the magic again. Water and
 * terrain come from the map file. Rebuilt on load: the structure bitmap,
 * railways, ship routes and the per-tick caches. */
#include <stddef.h>
#include "sim.h"

/* the last magic byte is '1' + the team mode: free-for-all saves are the
 * same as before teams existed */
static char magic[4] = {'C', 'F', 'G', '1'};

typedef struct {
    uint8_t cfg[offsetof(game_cfg_t, teams)]; /* game_cfg_t but its teams */
    uint32_t tick;
    uint16_t w, h, land, landLeft;
    uint8_t S, L16, winner, mirvs, nplayers, unHi, nAtk;
    uint8_t rng[4];
} core_t;

#define ATK_LEN offsetof(attack_t, ring)

/* Land tiles, run-length coded, in blocks [n][n bytes] ending with [0].
 * A byte below 0x40 is one tile with that value; a byte b >= 0x40 is a run of
 * b - 0x40 + 2 tiles of the value in the next byte. Value: owner in bits 0-4,
 * fallout in bit 5. */
#define BLK 128
#define RUN_MAX (0xFF - 0x40 + 2)
static uint8_t blk[BLK + 1]; /* blk[0] = length of the block */
static uint8_t bn, bpos;

/* false from the first failed write or read on: the rest is skipped and the
 * save or load fails, so most steps need no check of their own */
static bool ok;

/* write n bytes unless an earlier write failed */
static void out(const void *p, uint16_t n)
{
    if (ok) ok = plat_save_write(p, n);
}

/* read n bytes unless an earlier read failed; false once a read failed */
static bool in(void *p, uint16_t n)
{
    if (ok) ok = plat_save_read(p, n);
    return ok;
}

/* write the block filled so far; with nothing in it, the [0] that ends the
 * tile stream */
static void put_block(void)
{
    blk[0] = bn;
    out(blk, (uint16_t)(bn + 1));
    bn = 0;
}

static void put(uint8_t b)
{
    blk[1 + bn++] = b;
    if (bn == BLK) put_block();
}

/* n tiles of value v (none for n = 0) */
static void put_run(uint8_t v, uint16_t n)
{
    while (n) {
        uint8_t k = n > RUN_MAX ? RUN_MAX : (uint8_t)n;
        if (k > 1) put((uint8_t)(0x40 + k - 2));
        put(v);
        n -= k;
    }
}

static uint8_t tile_val(uint8_t b) { return (uint8_t)((b & T_OWNER) | ((b & T_FALL) ? 0x20 : 0)); }

bool game_save(void)
{
    core_t c;
    uint8_t i;
    uint16_t t, n = 0, total = (uint16_t)(g_W * g_H);
    uint8_t v = 0xFF;

    memset(&c, 0, sizeof c);
    memcpy(c.cfg, &g_cfg, sizeof c.cfg);
    c.tick = g_tick;
    c.w = g_W;
    c.h = g_H;
    c.land = g_mi.land;
    c.landLeft = g_landLeft;
    c.S = g_S;
    c.L16 = g_L16;
    c.winner = g_winner;
    c.mirvs = g_mirvs;
    c.nplayers = g_nplayers;
    c.unHi = g_unHi;
    for (i = 0; i < MAX_ATTACKS; i++) c.nAtk += g_at[i].active ? 1 : 0;
    rnd_get(c.rng);
    magic[3] = (char)('1' + g_cfg.teams);
    ok = true;
    out(magic, 4);
    out(&c, sizeof c);
    for (i = 1; i <= g_nplayers; i++) out(PL(i), PLAYER_BYTES);
    for (i = 0; i < MAX_ATTACKS; i++) {
        const attack_t *a = &g_at[i];
        if (!a->active) continue;
        out(&i, 1);
        out(a, ATK_LEN);
        if (a->active == 2) out(a->ring, sizeof a->ring); /* a boat's attack keeps its own front */
    }
    for (i = 0; i < g_unHi; i++) out(&g_un[i], UNIT_BYTES);

    bn = 0;
    for (t = 0; t < total; t++) {
        uint8_t b = g_map[t], w;
        if (!IS_LAND(b)) continue;
        w = tile_val(b);
        if (w != v) { /* the run of v ends */
            put_run(v, n);
            v = w;
            n = 0;
        }
        n++;
    }
    put_run(v, n);
    if (bn) put_block();
    put_block(); /* the empty block: end of the tiles */
    out(magic, 4);
    return ok;
}

/* next byte of the tile stream; reading past its end or a read error
 * clears ok */
static uint8_t get(void)
{
    if (bpos == bn) {
        in(blk, 1);
        if (!blk[0]) ok = false; /* the [0] that ends the stream: too few tiles */
        in(blk + 1, blk[0]);
        bn = blk[0];
        bpos = 0;
    }
    return blk[1 + bpos++];
}

bool game_load(uint8_t mapIdx)
{
    core_t c;
    char m[4];
    uint8_t i;
    uint16_t t, run = 0, total;
    uint8_t v = 0;

    ok = true;
    if (!in(m, 4) || memcmp(m, magic, 3) || (uint8_t)(m[3] - '1') >= MAXP / 2 || !in(&c, sizeof c))
        return false;
    magic[3] = m[3];
    if (!c.nplayers || c.nplayers >= MAXP || c.unHi > MAX_UNITS || c.nAtk > MAX_ATTACKS) return false;
    if (!map_load_tiles(mapIdx, c.cfg[offsetof(game_cfg_t, size)])) return false;
    if (g_W != c.w || g_H != c.h || g_mi.land != c.land) return false; /* not the same map */
    g_mapClean = false;

    memcpy(&g_cfg, c.cfg, sizeof c.cfg);
    g_cfg.teams = (uint8_t)(m[3] - '1');
    g_cfg.map = mapIdx;
    g_tick = c.tick;
    g_landLeft = c.landLeft;
    g_S = c.S;
    g_L16 = c.L16;
    g_winner = c.winner;
    g_mirvs = c.mirvs;
    g_nplayers = c.nplayers;
    rnd_set(c.rng);

    memset(g_pl, 0, sizeof g_pl);
    for (i = 1; i <= g_nplayers; i++)
        if (!in(PL(i), PLAYER_BYTES)) return false;
    teams_init(false); /* the alliances were saved */
    memset(g_at, 0, sizeof g_at);
    for (i = 0; i < c.nAtk; i++) {
        uint8_t k;
        attack_t *a;
        if (!in(&k, 1) || k >= MAX_ATTACKS) return false;
        a = &g_at[k];
        if (!in(a, ATK_LEN)) return false;
        if (a->active == 2) { /* a boat's attack: its own front was saved */
            in(a->ring, sizeof a->ring);
            continue;
        }
        a->head = a->count = 0; /* rescan the front on the next tick */
        a->rescan = 1;
    }
    memset(g_un, 0, sizeof g_un);
    g_unHi = c.unHi;
    for (i = 0; i < g_unHi; i++) {
        unit_t *u = &g_un[i];
        if (!in(u, UNIT_BYTES)) return false;
        if (u->type >= U_TYPES || u->owner > g_nplayers) return false;
        u->path = 0xFF; /* routes are searched again */
        if (IS_SHIP(u->type)) u->timer2 = 0;
        if (IS_STRUCT(u->type)) st_set(u->pos, true);
    }

    bn = bpos = 0;
    total = (uint16_t)(g_W * g_H);
    for (t = 0; t < total; t++) {
        uint8_t b = g_map[t];
        if (!IS_LAND(b)) continue;
        if (!run) {
            v = get();
            run = 1;
            if (v >= 0x40) {
                run = (uint16_t)(v - 0x40 + 2);
                v = get();
            }
            if (!ok || v >= 0x40 || (v & T_OWNER) > g_nplayers) return false;
        }
        g_map[t] = (uint8_t)((b & T_TERR) | (v & T_OWNER) | ((v & 0x20) ? T_FALL : 0));
        run--;
    }
    /* every tile used, the stream's [0] end right after them, and the magic */
    if (run || bpos != bn || !in(blk, 1) || blk[0] || !in(m, 4) || memcmp(m, magic, 4)) return false;

    path_reset();
    path_prepare_begin();
    path_ready();
    coast_rebuild(true);
    rail_reset();
    rail_rebuild();
    units_refresh();
    return true;
}
