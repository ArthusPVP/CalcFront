/* ships: transport boats, ports + trade ships, warships and their shells */
#include "sim.h"

uint8_t g_nTrade, g_nTrain;
#ifdef HOST
unsigned long g_boatTry, g_boatFail; /* harness statistics */
#endif

#define TRADE_CAP 30

/* ticks per tile: a ship sails about one original tile per tick */
static uint8_t ship_delay(void)
{
    uint8_t d = g_L16 >> 4;
    return d < 2 ? 2 : d;
}

unit_t *port_on(uint8_t p, uint8_t comp, tile_t nearTo)
{
    uint8_t i;
    unit_t *best = 0;
    uint16_t bd = 0xFFFF;
    for (i = 0; i < g_unHi; i++) {
        unit_t *u = &g_un[i];
        if (u->type == U_PORT && u->owner == p && BUILT(u) &&
            (!comp || water_next_to(u->pos, comp) != NO_TILE)) {
            uint16_t d = mdist(u->pos, nearTo);
            if (d < bd) {
                bd = d;
                best = u;
            }
        }
    }
    return best;
}

int16_t ship_near(tile_t t, uint8_t r, uint8_t type, uint8_t owner)
{
    uint8_t i;
    int16_t best = -1;
    uint16_t bd = 0xFFFF;
    for (i = 0; i < g_unHi; i++) {
        unit_t *u = &g_un[i];
        uint16_t d;
        if (u->type != type || (owner != 0xFF && u->owner != owner)) continue;
        d = mdist(u->pos, t);
        if (d <= r && d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

/* forget the route (searched again when needed) */
static void route_drop(unit_t *u)
{
    path_release(u->path);
    u->path = 0xFF;
    u->timer2 = 0;
}

/* follow the stored route one tile: 0 moving, 1 arrived, 2 no route */
static uint8_t ship_advance(unit_t *u)
{
    int8_t d;
    if (u->pos == u->dst) return 1;
    d = path_step(u->path, u->timer2);
    if (d < 0) {
        /* end of a truncated route (or none yet): plan the rest, in a tick
         * of its own */
        if (path_busy()) return 0;
        route_drop(u);
        u->path = path_find(u->pos, u->dst);
        d = path_step(u->path, 0);
        if (d < 0) return 2;
    }
    u->timer2++;
    u->dist++;
    u->pos = (tile_t)(u->pos + g_dirofs[d]);
    return u->pos == u->dst;
}

/* one step toward a goal over open water (for short chases) */
static bool ship_greedy(unit_t *u, tile_t goal)
{
    uint8_t comp = g_map[u->pos] & T_COMP, i, best = 0xFF;
    uint16_t bd = mdist(u->pos, goal);
    for (i = 0; i < 4; i++) {
        tile_t n = (tile_t)(u->pos + g_dirofs[i]);
        uint8_t nb = g_map[n];
        uint16_t d;
        if (IS_LAND(nb) || (nb & T_COMP) != comp) continue;
        d = mdist(n, goal);
        if (d < bd || (d == bd && best == 0xFF && (rnd() & 3) == 0)) {
            bd = d;
            best = i;
        }
    }
    if (best == 0xFF) return false;
    u->pos = (tile_t)(u->pos + g_dirofs[best]);
    return true;
}

/* -------------------------------------------------------------- boats --- */
/* The shore tile closest to `target` with the same owner, next to one of the
 * water bodies in `seas` (bit c = water body c). Walks square rings outward
 * and stops as soon as no farther ring can hold a closer tile. */
#define LAND_R 20
static tile_t lBest;
static unsigned lBd;
static int lCx, lCy;
static uint8_t lOwn, lSeas, lComp;

/* consider (x, y) as a landing: land of the target's owner beside one of
 * our seas, closer to the target than the best so far */
static void landing_try(int x, int y)
{
    static const uint8_t bit8[8] = {1, 2, 4, 8, 16, 32, 64, 128};
    tile_t t;
    unsigned d;
    uint8_t k;
    if (x < 1 || y < 1 || x >= (int)g_W - 1 || y >= (int)g_H - 1) return;
    t = TILE(x, y);
    if (!IS_LAND(g_map[t]) || OWNER_OF(t) != lOwn) return;
    d = (unsigned)((x - lCx) * (x - lCx) + (y - lCy) * (y - lCy)); /* < 2^18 */
    if (d >= lBd) return;
    for (k = 0; k < 4; k++) {
        uint8_t nb = g_map[(tile_t)(t + g_dirofs[k])];
        if (!IS_LAND(nb) && (nb & T_COMP) && (lSeas & bit8[nb & T_COMP])) {
            lBd = d;
            lBest = t;
            lComp = nb & T_COMP;
            return;
        }
    }
}

/* The target owner's coast closest to `target`, next to one of the water
 * bodies in `seas` (bit c = water body c). Walks square rings outward and
 * stops as soon as no farther ring can hold a closer tile; aimed deep inland,
 * it looks at the owner's whole land (OpenFront has no distance limit), rows
 * nearest the target first so most are skipped. */
static tile_t landing_near(tile_t target, uint8_t seas, uint8_t *comp)
{
    int r, x, y;
    lOwn = OWNER_OF(target);
    lSeas = seas;
    lCx = (int)tx(target);
    lCy = (int)ty(target);
    lBest = NO_TILE;
    lBd = (unsigned)-1;
    for (r = 0; r <= LAND_R; r++) {
        for (y = lCy - r; y <= lCy + r; y++) {
            int step = (y == lCy - r || y == lCy + r) ? 1 : 2 * r; /* ring only */
            for (x = lCx - r; x <= lCx + r; x += step) landing_try(x, y);
        }
        if (lBest != NO_TILE && lBd <= (unsigned)((r + 1) * (r + 1))) break;
    }
    if (lBest == NO_TILE && lOwn) {
        const player_t *o = PL(lOwn);
        int dy, maxdy = o->maxy - o->miny;
        for (dy = 0; dy <= maxdy && (unsigned)(dy * dy) < lBd; dy++)
            for (x = o->minx; x <= o->maxx; x++) {
                landing_try(x, lCy - dy);
                if (dy) landing_try(x, lCy + dy);
            }
    }
    *comp = lComp;
    return lBest;
}

bool launch_boat(uint8_t p, tile_t target, uint32_t troops)
{
    player_t *pl = PL(p);
    uint8_t comp = 0, def, slot, seas;
    tile_t land, src, w0, w1;
    unit_t *u;
    if (!IS_LAND(g_map[target])) return false;
    def = OWNER_OF(target);
    if (def == p || (def && ALLIED(p, def))) return false;
    if (pl->boats >= 3) return refuse(p, EV_BUSY);
    if (troops > pl->troops) troops = pl->troops;
    if (troops < 100) return refuse(p, EV_NOTROOPS);
    /* land on a sea that touches our own coast: the target's nearest beach
     * may face a sea we cannot reach */
    seas = coast_bodies(p);
    land = seas ? landing_near(target, seas, &comp) : NO_TILE;
    /* leave from our coast closest to the landing by sea */
    src = NO_TILE;
    w0 = w1 = NO_TILE;
    if (land != NO_TILE) {
        w1 = water_next_to(land, comp);
        src = own_shore_by_sea(p, w1, &w0);
    }
#ifdef HOST
    g_boatTry++;
    if (src == NO_TILE) g_boatFail++;
#endif
    if (src == NO_TILE) return refuse(p, EV_NOROUTE);
    slot = path_find(w0, w1);
    if (slot == 0xFF) return refuse(p, EV_NOROUTE);
    u = new_unit(U_BOAT, p, w0);
    if (!u) {
        path_release(slot);
        return false;
    }
    u->dst = w1;
    u->src = land;
    u->aux = def;
    u->path = slot;
    u->troops = troops;
    u->timer = ship_delay();
    pl->troops -= troops;
    pl->boats++;
    return true;
}

void boat_tick(unit_t *u)
{
    uint8_t p = u->owner, o, r;
    uint32_t troops = u->troops;
    tile_t land = u->src;
    if (--u->timer) return;
    u->timer = ship_delay();
    r = ship_advance(u);
    if (!r) return;
    del_unit(u);
    if (!PL(p)->alive) return;
    o = OWNER_OF(land);
    /* landed on a foe's (or no one's) coast: take it and attack from there */
    if (r != 2 && o != p && !(o && ALLIED(p, o))) {
        ui_note(o, EV_BOAT_LAND, p, 0);
        conquer(land, p);
        if (!PL(p)->alive) return;
        if (o && !PL(o)->alive) o = 0;
        if (attack_start_at(p, o, troops, land)) return;
    }
    add_troops(p, troops); /* no route, a friendly coast or no attack: troops back home */
}

/* -------------------------------------------------------------- trade --- */
/* OpenFront: 75000 / (1 + e^(-0.03 (d - 300))) + 50 d, d in original tiles */
static uint32_t trade_gold(uint16_t tiles)
{
    uint32_t d = ((uint32_t)tiles * g_L16) >> 4, s256;
    int32_t k = ((int32_t)300 - (int32_t)d) * 11; /* Q8 exponent of 2 */
    if (k < -2048)
        s256 = 256;
    else if (k > 4096)
        s256 = 0;
    else
        s256 = 65536UL / (256 + fx_exp2((int16_t)(k + 2048)));
    return ((75000UL * s256) >> 8) + 50 * d;
}

/* 125 * 65536 / boost^2 for 0..5 port levels (6 and more: 125), with
 * OpenFront's small-economy boost = 256 + (128 * (6 - lv) / 5) / lv */
static const uint8_t spawnOdds[6] = {48, 55, 86, 103, 114, 120};

void port_tick(uint8_t i)
{
    unit_t *port = &g_un[i], *dst = 0, *u;
    uint8_t p = port->owner, comp, n = 0, k, l, slot;
    static unit_t *cand[48]; /* static: a frame over 128 bytes costs code */
    static uint16_t cdist[48];
    uint16_t lv, nb, close, rate, total = 0, roll;
    tile_t w0, w1;

    if (((uint8_t)g_tick + i) & 7) return;
    if (g_nTrade >= TRADE_CAP) return;

    /* spawn odds per port level, with OpenFront's small-economy boost and
     * pity timer; checked every 8 ticks (at most 125 * 30 = 3750) */
    lv = levels_of(p, U_PORT);
    rate = (uint8_t)((lv < 6 ? spawnOdds[lv] : 125) / (uint8_t)(port->aux2 + 1u));
    rate = (uint16_t)(rate * TRADE_CAP / (uint8_t)(TRADE_CAP - g_nTrade));
    if (!rate) rate = 1;
    for (l = 0; l < port->level; l++) {
        if (rnd_n(rate) == 0) break;
        if (port->aux2 < 250) port->aux2++;
    }
    if (l == port->level) return;
    port->aux2 = 0;

    comp = shore_comp(port->pos);
    for (k = 0; k < g_unHi && n < 48; k++) {
        unit_t *c = &g_un[k];
        if (c->type != U_PORT || !BUILT(c) || c->owner == p || !PL(c->owner)->alive) continue;
        if (!can_trade(p, c->owner) || water_next_to(c->pos, comp) == NO_TILE) continue;
        cand[n] = c;
        cdist[n] = mdist(port->pos, c->pos);
        n++;
    }
    if (!n) return;
    nb = n / 3 < 4 ? 4 : n / 3;
    close = (uint16_t)((300u * 16) / g_L16); /* closer than this pays badly */
    for (k = 0; k < n; k++) {
        const unit_t *c = cand[k];
        uint16_t d = cdist[k];
        uint8_t j, rank = 0, mult = 1;
        if (d >= close) {
            for (j = 0; j < n; j++)
                if (cdist[j] < d) rank++;
            if (rank < nb) mult++;
            if (ALLIED(p, c->owner)) mult++;
        }
        cdist[k] = (uint16_t)(c->level * mult); /* now the weight */
        total += cdist[k];
    }
    roll = rnd_n(total);
    for (k = 0; k < n; k++) {
        if (roll < cdist[k]) {
            dst = cand[k];
            break;
        }
        roll -= cdist[k];
    }
    if (!dst) return;

    w0 = water_next_to(port->pos, comp);
    w1 = water_next_to(dst->pos, comp);
    slot = path_find(w0, w1);
    if (slot == 0xFF) return;
    u = new_unit(U_TRADE, p, w0);
    if (!u) {
        path_release(slot);
        return;
    }
    u->dst = w1;
    u->tgt = dst->pos;
    u->src = port->pos;
    u->path = slot;
    u->aux = dst->owner;
    u->orig = p;
    u->timer = ship_delay();
}

/* send a captured trade ship to the captor's nearest port */
static bool trade_redirect(unit_t *u)
{
    uint8_t comp = g_map[u->pos] & T_COMP;
    unit_t *port = port_on(u->owner, comp, u->pos);
    if (!port) return false;
    route_drop(u);
    u->tgt = port->pos;
    u->dst = water_next_to(port->pos, comp);
    u->aux = u->owner;
    return u->dst != NO_TILE;
}

/* a trade ship sails to its port and pays both ends; a captured one pays its captor */
void trade_tick(unit_t *u)
{
    uint32_t g;
    uint8_t a = u->orig, b = u->aux, r;
    int16_t k;
    bool captured = u->owner != u->orig;
    if (--u->timer) return;
    u->timer = ship_delay();
    k = unit_at(u->tgt);
    if (k < 0 || g_un[k].type != U_PORT || g_un[k].owner != b || !PL(b)->alive) {
        if (!captured || !trade_redirect(u)) {
            del_unit(u);
            return;
        }
    } else if (!captured && (b == a || !can_trade(a, b))) {
        del_unit(u);
        return;
    }
    r = ship_advance(u);
    if (!r) return;
    if (r == 2) {
        del_unit(u);
        return;
    }
    g = gold_mul(trade_gold(u->dist));
    del_unit(u);
    if (captured) {
        if (PL(u->owner)->alive) PL(u->owner)->gold += g;
        return;
    }
    if (PL(a)->alive) PL(a)->gold += g;
    if (PL(b)->alive) PL(b)->gold += g;
}

/* ----------------------------------------------------------- warships --- */
bool warship_spawn(uint8_t p, tile_t at)
{
    uint8_t comp = g_map[at] & T_COMP;
    unit_t *port = port_on(p, comp, at), *u;
    tile_t w;
    if (!port) return false;
    w = water_next_to(port->pos, comp);
    if (w == NO_TILE) return false;
    u = new_unit(U_WARSHIP, p, w);
    if (!u) return false;
    u->level = 0; /* veterancy */
    u->hp = WS_MAXHP(u);
    u->dst = at;
    u->tgt = at;
    u->orig = WS_PATROL;
    u->timer = 1;
    return true;
}

void warship_order(uint8_t idx, tile_t to)
{
    unit_t *u = &g_un[idx];
    if (u->type != U_WARSHIP || IS_LAND(g_map[to]) ||
        (g_map[to] & T_COMP) != (g_map[u->pos] & T_COMP))
        return;
    route_drop(u);
    u->dst = to;
    u->tgt = to;
    u->aux = 0;
    u->orig = WS_PATROL;
}

static bool hostile(uint8_t p, uint8_t o) { return o != p && !ALLIED(p, o); }

/* the hostile ship warship u should shoot or chase: boats first, then
 * warships, then trade ships, the nearest of a kind; 0xFF if none in range */
static uint8_t find_target(unit_t *u, bool retreating)
{
    uint8_t i, best = 0xFF, bestCls = 9, p = u->owner;
    uint8_t r = orig2tiles(130);
    uint16_t bd = 0xFFFF, top = (uint16_t)(ty(u->pos) - r); /* rows top .. top + 2r */
    for (i = 0; i < g_unHi; i++) {
        unit_t *o = &g_un[i];
        uint8_t cls;
        uint16_t d;
        if (!IS_SHIP(o->type)) continue;
        /* more than r rows away is never near(): a cheap first test */
        if ((uint16_t)(ty(o->pos) - top) > 2 * r || !hostile(p, o->owner) || o == u) continue;
        if (o->type == U_BOAT)
            cls = o->hp ? 3 : 0; /* already being shot at: low priority */
        else if (o->type == U_WARSHIP)
            cls = 1;
        else {
            if (retreating || o->aux == p || ALLIED(p, o->aux)) continue;
            cls = 2;
        }
        if (cls > bestCls) continue;
        d = mdist(o->pos, u->pos);
        if (d > 2 * r || !near(o->pos, u->pos, r)) continue;
        if (cls < bestCls || d < bd) {
            bestCls = cls;
            bd = d;
            best = i;
        }
    }
    return best;
}

static void fire(unit_t *u, uint8_t self, uint8_t target)
{
    unit_t *t = &g_un[target], *s;
    uint16_t dmg = (uint16_t)(20 + rnd_n(11)) * (100 + 20 * u->level) / 100;
    s = new_unit(U_SHELL, u->owner, u->pos);
    if (!s) return;
    s->aux = target;
    s->aux2 = self;
    s->level = (uint8_t)dmg;
    s->timer = 40;
    if (t->type == U_BOAT)
        t->hp = 1;   /* one shell sinks a boat: no reload needed */
    else
        u->aux2 = 20; /* reload */
}

/* warships: troops = kills, src = trade ships captured */
static void veterancy(unit_t *ws)
{
    if (ws->level < 3 && ws->troops >= (uint32_t)(5 * (ws->level + 1))) {
        ws->level++;
        g_unChanged = 1;
        ws->hp = (uint8_t)(ws->hp + 20);
    }
}

static void capture_trade(unit_t *ws, unit_t *t)
{
    uint8_t old = t->owner;
    t->owner = ws->owner;
    g_unChanged = 1;
    if (!trade_redirect(t)) {
        del_unit(t);
        return;
    }
    rel_add(old, ws->owner, -10);
    if (++ws->src >= 10) {
        ws->src = 0;
        ws->troops += 5;
        veterancy(ws);
    }
}

static void patrol_step(unit_t *u)
{
    uint8_t r;
    if (u->tgt == NO_TILE || u->pos == u->tgt) {
        uint8_t comp = g_map[u->pos] & T_COMP;
        route_drop(u);
        u->tgt = random_water_near(u->dst, orig2tiles(100) / 2 + 2, comp);
        return;
    }
    if (u->path == 0xFF) {
        if (path_busy()) return;
        u->path = path_find(u->pos, u->tgt);
        u->timer2 = 0;
        if (u->path == 0xFF) {
            u->tgt = NO_TILE;
            return;
        }
    }
    {
        tile_t keep = u->dst;
        u->dst = u->tgt;
        r = ship_advance(u);
        u->dst = keep;
    }
    if (r == 2) u->tgt = NO_TILE;
}

void warship_tick(uint8_t i)
{
    unit_t *u = &g_un[i], *tg = 0;
    uint8_t p = u->owner, comp = g_map[u->pos] & T_COMP, maxhp = (uint8_t)WS_MAXHP(u);
    bool retreating = u->orig == WS_RETREAT;

    if (u->aux2) u->aux2--;

    /* passive repair near an own port */
    if ((g_tick & 15) == 0 && u->hp < maxhp) {
        unit_t *port = port_on(p, comp, u->pos);
        if (port && near(port->pos, u->pos, orig2tiles(150))) u->hp++;
    }

    if (u->orig == WS_DOCKED) {
        unit_t *port = port_on(p, comp, u->pos);
        if (!port || mdist(port->pos, u->pos) > 2) {
            u->orig = WS_PATROL;
        } else if (g_tick & 1) {
            uint16_t h = u->hp + 1 + port->level;
            u->hp = (uint8_t)(h > maxhp ? maxhp : h);
        }
        if (u->hp >= maxhp) {
            u->orig = WS_PATROL;
            u->tgt = NO_TILE;
        }
        return;
    }

    /* decide to go home for repairs */
    if (!retreating && (uint16_t)u->hp * 4 <= (uint16_t)maxhp * 3) {
        unit_t *port = port_on(p, comp, u->pos);
        if (port) {
            route_drop(u);
            u->tgt = water_next_to(port->pos, comp);
            u->orig = WS_RETREAT;
            retreating = true;
        }
    }

    if (((uint8_t)g_tick + i) & 3) {
        if (u->aux) {
            tg = &g_un[u->aux - 1];
            if (!IS_SHIP(tg->type) || !hostile(p, tg->owner)) {
                u->aux = 0;
                tg = 0;
            }
        }
    } else {
        uint8_t t = find_target(u, retreating);
        u->aux = t == 0xFF ? 0 : t + 1;
        if (u->aux) tg = &g_un[t];
    }

    /* shoot boats and warships in range */
    if (tg && tg->type != U_TRADE && !u->aux2 && !(tg->type == U_BOAT && tg->hp))
        fire(u, i, (uint8_t)(u->aux - 1));

    if (--u->timer) return;

    if (tg && tg->type == U_TRADE && !retreating) {
        /* chase: twice as fast, then capture alongside */
        u->timer = ship_delay() / 2; /* ship_delay() >= 2 */
        if (mdist(u->pos, tg->pos) <= 1) {
            capture_trade(u, tg);
            u->aux = 0;
            return;
        }
        route_drop(u);
        if (!ship_greedy(u, tg->pos)) u->aux = 0;
        u->tgt = NO_TILE;
        return;
    }
    u->timer = ship_delay();

    if (retreating) {
        if (u->tgt == NO_TILE || u->pos == u->tgt) {
            u->orig = u->tgt == NO_TILE ? WS_PATROL : WS_DOCKED;
            u->tgt = NO_TILE;
            return;
        }
    }
    patrol_step(u);
    if (retreating && u->tgt == NO_TILE) u->orig = WS_PATROL;
}

/* a moved one step toward b */
static int step_toward(int a, int b) { return a < b ? a + 1 : a > b ? a - 1 : a; }

/* a shell flies two tiles a tick at its target ship and hits alongside */
void shell_tick(unit_t *u)
{
    unit_t *t = &g_un[u->aux];
    uint8_t k;
    if (!IS_SHIP(t->type) || t->owner == u->owner || !u->timer--) {
        u->type = U_NONE;
        return;
    }
    {
        int x = (int)tx(u->pos), y = (int)ty(u->pos), gx = (int)tx(t->pos), gy = (int)ty(t->pos);
        for (k = 0; k < 2 && (x != gx || y != gy); k++) {
            x = step_toward(x, gx);
            y = step_toward(y, gy);
        }
        u->pos = TILE(x, y);
    }
    if (mdist(u->pos, t->pos) > 1) return;
    /* hit */
    u->type = U_NONE;
    if (t->type == U_WARSHIP && t->hp > u->level) {
        t->hp -= u->level;
        return;
    }
    {
        unit_t *ws = &g_un[u->aux2];
        uint8_t victim = t->owner, kind = t->type;
        ui_note(victim, EV_LOST_UNIT, kind, u->owner);
        rel_add(victim, u->owner, -10);
        del_unit(t);
        if (ws->type == U_WARSHIP && ws->owner == u->owner) {
            ws->troops++;
            veterancy(ws);
        }
    }
}
