/* factories, train stations, railways and trains (OpenFront rules, simplified)
 *
 * A finished factory turns every city, port and factory within range
 * (110 original tiles) into a train station. A new station joins a railway
 * passing next to it, or else is linked to up to 4 of its nearest stations by
 * railways over land, straight with one bend; the network changes only where
 * stations come and go. Factories send
 * trains to a random reachable city or port; every city or port a train stops
 * at pays its owner, and the station owner too when it is someone else. */
#include "sim.h"

#define MAX_ADJ 4
#define TRAIN_CAP 16
#define NONE 0xFF
#define SNAP 2    /* a new station this close to a railway joins it */
#define MAX_HOPS 4 /* OpenFront: no new railway to a station this few hops away */

/* the railway graph: adj[i] lists the stations linked to station i, bit k
 * of shapes[i] is the shape of the railway to adj[i][k] (see legs()) */
static uint8_t adj[MAX_UNITS][MAX_ADJ], shapes[MAX_UNITS];
static uint16_t nLinks;
static bool dirty, mend;
static uint8_t bfsPrev[MAX_UNITS], bfsQ[MAX_UNITS];
static uint8_t bfs(uint8_t from, uint8_t to);

void rail_mark_dirty(void) { dirty = true; }

void rail_reset(void)
{
    memset(adj, NONE, sizeof adj);
    nLinks = 0;
    dirty = false;
}

bool is_station(const unit_t *u) { return IS_STATIONABLE(u->type) && BUILT(u) && (u->aux & 1); }

static uint8_t range_tiles(void) { return orig2tiles(110); }

static uint16_t absd(uint16_t a, uint16_t b) { return a > b ? a - b : b - a; }

/* tiles from a to b along the railway */
static uint16_t rail_len(tile_t a, tile_t b) { return absd(tx(a), tx(b)) + absd(ty(a), ty(b)); }

/* A railway from a to b as two straight legs: from a to the bend c (d
 * tiles, steps of s1), then on to b (n tiles in all, steps of s2); steps
 * are tile offsets (mod 2^16), never used on a leg of no tiles. */
typedef struct {
    tile_t c;
    uint16_t d, n, s1, s2;
} legs_t;

/* Railways run straight along rows and columns with one bend (OpenFront lays
 * them with a turn-averse tile search): from the lower of the two tiles along
 * its row first (f = 0) or along its column first (f = 1), the first of the
 * two over land (land_shape(), kept in shapes[]: the terrain never changes).
 * One row lookup per end: walks and trains use this all the time. */
static void legs(tile_t a, tile_t b, uint8_t f, legs_t *l)
{
    uint16_t ax = tx(a), ay = ty(a), bx = tx(b), by = ty(b), dx = absd(ax, bx), dy = absd(ay, by);
    l->n = dx + dy;
    if ((a < b) == !f) { /* along a's row first */
        l->c = TILE(bx, ay);
        l->d = dx;
        l->s1 = 1;
        l->s2 = g_W;
    } else { /* along a's column first */
        l->c = TILE(ax, by);
        l->d = dy;
        l->s1 = g_W;
        l->s2 = 1;
    }
    if (l->c < a) l->s1 = (uint16_t)-l->s1;
    if (b < l->c) l->s2 = (uint16_t)-l->s2;
}

/* the k-th tile of the railway from a to b */
static tile_t rail_at(tile_t a, tile_t b, uint8_t f, uint16_t k)
{
    legs_t l;
    legs(a, b, f, &l);
    return k <= l.d ? (tile_t)(a + (unsigned)l.s1 * k) : (tile_t)(l.c + (unsigned)l.s2 * (k - l.d));
}

enum { W_LAND, W_DRAW, W_ERASE, W_REDRAW };
/* visit the tiles between a and b (stations excluded): W_LAND tells whether
 * all are land, the others set or clear them in the railway bitmap */
static bool walk(tile_t a, tile_t b, uint8_t f, uint8_t op)
{
    legs_t l;
    tile_t t = a;
    uint16_t k;
    legs(a, b, f, &l);
    for (k = 1; k < l.n; k++) {
        t = (tile_t)(t + (k <= l.d ? l.s1 : l.s2));
        if (op == W_LAND) {
            if (!IS_LAND(g_map[t])) return false;
        } else {
            u16b_t u;
            uint8_t *p, m;
            u.v = t;
            p = &g_railbits[g_bitHi[u.b[1]] + g_bitLo[u.b[0]]];
            m = g_bitMask[u.b[0]];
            *p = (uint8_t)(op == W_ERASE ? *p & ~m : *p | m);
            if (op != W_REDRAW) ui_dirty(t);
        }
    }
    return true;
}

/* the shape of a railway over land from a to b, or NONE */
static uint8_t land_shape(tile_t a, tile_t b)
{
    uint8_t f;
    for (f = 0; f < 2; f++)
        if (walk(a, b, f, W_LAND)) return f;
    return NONE;
}

static uint8_t degree(uint8_t i)
{
    uint8_t k, n = 0;
    for (k = 0; k < MAX_ADJ; k++)
        if (adj[i][k] != NONE) n++;
    return n;
}

static uint8_t slot_of(uint8_t a, uint8_t b)
{
    uint8_t k;
    for (k = 0; adj[a][k] != b; k++)
        ;
    return k;
}

/* the shape of the railway between linked stations a and b (kept: the
 * walk over land that found it gives the same from either end) */
static uint8_t shape(uint8_t a, uint8_t b)
{
    uint8_t f = (shapes[a] >> slot_of(a, b)) & 1;
#ifdef HOST /* PC check: it is what the walk finds */
    if (f != land_shape(g_un[a].pos, g_un[b].pos)) __builtin_trap();
#endif
    return f;
}

/* a's half of a railway of shape f to b */
static void add_adj(uint8_t a, uint8_t b, uint8_t f)
{
    uint8_t k = slot_of(a, NONE);
    adj[a][k] = b;
    shapes[a] = (uint8_t)((shapes[a] & ~(1u << k)) | (unsigned)f << k);
}

/* lay a railway of shape f between stations a and b */
static void link(uint8_t a, uint8_t b, uint8_t f)
{
    add_adj(a, b, f);
    add_adj(b, a, f);
    walk(g_un[a].pos, g_un[b].pos, f, W_DRAW);
    nLinks++;
}

/* take up the railway between a and b (update() then mends the railways
 * crossing it) */
static void unlink(uint8_t a, uint8_t b)
{
    walk(g_un[a].pos, g_un[b].pos, shape(a, b), W_ERASE);
    mend = true;
    adj[a][slot_of(a, b)] = NONE;
    adj[b][slot_of(b, a)] = NONE;
    nLinks--;
}

static void redraw(void)
{
    uint8_t i, k, j;
    for (i = 0; i < g_unHi; i++)
        for (k = 0; k < MAX_ADJ; k++)
            if ((j = adj[i][k]) != NONE && j > i) walk(g_un[i].pos, g_un[j].pos, shape(i, j), W_REDRAW);
}

/* drop every railway of slot i */
static void drop(uint8_t i)
{
    uint8_t k;
    for (k = 0; k < MAX_ADJ; k++)
        if (adj[i][k] != NONE) unlink(i, adj[i][k]);
}

/* a station unit is deleted: its railways go now, while its tile is known */
void rail_gone(unit_t *u)
{
    drop((uint8_t)(u - g_un));
    dirty = true;
}

/* how far v lies outside the span of a and b */
static uint16_t gap(uint16_t v, uint16_t a, uint16_t b)
{
    uint16_t t;
    if (a > b) t = a, a = b, b = t;
    return v < a ? a - v : v > b ? v - b : 0;
}

/* (x, y) within SNAP of the box spanning a and b */
static bool by_box(uint16_t x, uint16_t y, tile_t a, tile_t b) { return gap(x, tx(a), tx(b)) <= SNAP && gap(y, ty(a), ty(b)) <= SNAP; }

/* a new station next to a railway splits it in two (OpenFront snapping) */
static bool snap(uint8_t s)
{
    tile_t p = g_un[s].pos;
    uint16_t x = tx(p), y = ty(p);
    uint8_t i, k, j, f1, f2;
    for (i = 0; i < g_unHi; i++)
        for (k = 0; k < MAX_ADJ; k++) {
            tile_t a = g_un[i].pos, b;
            legs_t l;
            if ((j = adj[i][k]) == NONE || j < i) continue;
            b = g_un[j].pos;
            if (!by_box(x, y, a, b)) continue; /* the railway stays in that box */
            legs(a, b, shape(i, j), &l);
            if (!by_box(x, y, a, l.c) && !by_box(x, y, l.c, b)) continue;
            if ((f1 = land_shape(a, p)) == NONE || (f2 = land_shape(p, b)) == NONE) continue;
            unlink(i, j);
            link(i, s, f1);
            link(s, j, f2);
            return true;
        }
    return false;
}

/* a new station: onto a railway passing by, else railways to up to 4 nearby
 * stations not already a few hops away. st/sx/sy list the stations. */
static void connect(uint8_t s, const uint8_t *st, const uint16_t *sx, const uint16_t *sy, uint8_t ns)
{
    uint8_t blocked[6], nb = 0, k, sb, j, h, r = range_tiles(), rr = (uint8_t)(r + r / 3);
    uint16_t x = tx(g_un[s].pos), y = ty(g_un[s].pos);
    if (snap(s)) return;
    while (degree(s) < MAX_ADJ && nb < sizeof blocked) {
        uint8_t best = NONE, f;
        uint16_t bd = 0xFFFF;
        bfs(s, NONE);
        for (sb = 0; sb < ns; sb++) {
            uint16_t dx = absd(x, sx[sb]), dy = absd(y, sy[sb]), d;
            if (dx > rr || dy > rr || (uint16_t)(dx * dx + dy * dy) > (uint16_t)rr * rr) continue;
            j = st[sb];
            if (j == s || !(g_un[j].aux & 1) || degree(j) >= MAX_ADJ) continue;
            if (bfsPrev[j] != NONE) {
                uint8_t q = j;
                for (h = 0; q != s; h++) q = bfsPrev[q];
                if (h <= MAX_HOPS) continue;
            }
            for (k = 0; k < nb && blocked[k] != j; k++)
                ;
            if (k < nb) continue;
            d = (uint16_t)(dx + dy);
            if (d < bd) {
                bd = d;
                best = j;
            }
        }
        if (best == NONE) break;
        if ((f = land_shape(g_un[s].pos, g_un[best].pos)) != NONE)
            link(s, best, f);
        else
            blocked[nb++] = best; /* water in the way */
    }
}

/* is (x, y) within r of one of the n factories at columns fx[] and rows
 * fx[MAX_UNITS...]? near()'s test without its row lookups: with many
 * stations and factories (team games) this is most of an update */
static bool by_factory(const uint16_t *fx, uint8_t n, uint16_t x, uint16_t y, uint8_t r)
{
    const uint16_t *fy = fx + MAX_UNITS;
    while (n--) {
        unsigned dx = absd(*fx++, x), dy = absd(*fy++, y);
        if (dx <= r && dy <= r && (uint16_t)(dx * dx + dy * dy) <= r * r) return true;
    }
    return false;
}

/* Station changes since the last call: railways of stations that are gone
 * are taken up, new stations join the network in slot order. A full rebuild
 * (loading a game) is this from an empty network. */
static void update(void)
{
    uint8_t i, sa, nf = 0, ns = 0, np = 0, r = range_tiles();
    /* scratch (free here, bfs() keeps to its own): the stations' and the
     * finished factories' columns and rows, the stations, the new ones */
    uint16_t *sx = g_mem->vlist, *sy = sx + MAX_UNITS, *fx = sy + MAX_UNITS, *fy = fx + MAX_UNITS;
    uint8_t *st = (uint8_t *)(fy + MAX_UNITS), *nw = st + MAX_UNITS;
    dirty = false;
    for (i = 0; i < g_unHi; i++)
        if (g_un[i].type == U_FACTORY && BUILT(&g_un[i])) {
            fx[nf] = tx(g_un[i].pos);
            fy[nf++] = ty(g_un[i].pos);
        }
    for (i = 0; i < g_unHi; i++) {
        unit_t *u = &g_un[i];
        uint16_t x, y;
        if (!IS_STATIONABLE(u->type)) continue; /* deleted stations went in rail_gone() */
        x = tx(u->pos);
        y = ty(u->pos);
        if (!BUILT(u) || !by_factory(fx, nf, x, y, r)) {
            if (u->aux & 1) drop(i);
            u->aux &= (uint8_t)~1;
            continue;
        }
        sx[ns] = x;
        sy[ns] = y;
        st[ns++] = i;
        if (!(u->aux & 1)) nw[np++] = i;
    }
    for (sa = 0; sa < np; sa++) {
        i = nw[sa];
        g_un[i].aux |= 1;
        connect(i, st, sx, sy, ns);
    }
    if (mend) redraw();
    mend = false;
}

/* breadth-first search over the station graph from `from`, up to `to`
 * (NONE: all it reaches); returns the number of stations queued */
static uint8_t bfs(uint8_t from, uint8_t to)
{
    uint8_t qh = 0, qt = 0, k, cur;
    memset(bfsPrev, NONE, sizeof bfsPrev);
    bfsPrev[from] = from;
    bfsQ[qt++] = from;
    while (qh < qt) {
        cur = bfsQ[qh++];
        if (cur == to) break;
        for (k = 0; k < MAX_ADJ; k++) {
            uint8_t n = adj[cur][k];
            if (n == NONE || bfsPrev[n] != NONE) continue;
            bfsPrev[n] = cur;
            bfsQ[qt++] = n;
        }
    }
    return qt;
}

/* the first hop from `from` toward `to` after bfs(from, ...), or NONE */
static uint8_t hop_to(uint8_t from, uint8_t to)
{
    if (bfsPrev[to] == NONE) return NONE;
    while (bfsPrev[to] != from) to = bfsPrev[to];
    return to;
}

void rail_rebuild(void)
{
    uint8_t i;
    rail_reset();
    memset(g_railbits, 0, sizeof g_mem->railbits);
    for (i = 0; i < g_unHi; i++) g_un[i].aux &= (uint8_t)(IS_STATIONABLE(g_un[i].type) ? ~1 : 0xFF);
    update();
}

bool rail_any(void) { return nLinks != 0; }

void rail_tick(void)
{
    if (dirty && (g_tick & 7) == 3) update();
}

static bool trade_stop(const unit_t *s, uint8_t owner)
{
    return (s->type == U_CITY || s->type == U_PORT) && (s->owner == owner || can_trade(owner, s->owner));
}

void factory_tick(uint8_t i)
{
    unit_t *f = &g_un[i], *t;
    uint8_t p = f->owner, qt, k, cur, n = 0, pick, hop, l;
    uint16_t lv;
    unsigned rate; /* below 2^16: lv is at most MAX_UNITS * MAX_LEVEL */

    if (!is_station(f) || (((uint8_t)g_tick + i) & 7)) return;
    if (f->timer) return; /* cooldown */
    if (g_nTrain >= TRAIN_CAP) return;

    /* OpenFront: rate = (factories + 20) * 165 / 21, sped up for small
     * economies; checked every 8 ticks instead of every tick */
    lv = levels_of(p, U_FACTORY);
    rate = (lv + 20u) * 165 / 21 / 8;
    if (lv < 6) rate = rate * 256 / (256 + ((128u * ((6 - lv) * 256 / 5)) >> 8) / (lv ? lv : 1));
    rate = rate * TRAIN_CAP / (TRAIN_CAP - g_nTrain);
    if (!rate) rate = 1;
    for (l = 0; l < f->level; l++)
        if (rnd_n((uint16_t)rate) == 0) break;
    if (l == f->level) return;

    /* reachable trade destinations */
    qt = bfs(i, NONE);
    for (k = 1; k < qt; k++)
        if (trade_stop(&g_un[bfsQ[k]], p)) n++;
    if (!n) return;
    pick = (uint8_t)rnd_n(n);
    for (k = 1; k < qt; k++) {
        cur = bfsQ[k];
        if (!trade_stop(&g_un[cur], p)) continue;
        if (!pick--) break;
    }
    hop = hop_to(i, cur); /* the search above reached cur */
    if (hop == NONE) return;
    t = new_unit(U_TRAIN, p, f->pos);
    if (!t) return;
    t->src = f->pos;
    t->tgt = g_un[hop].pos;
    t->dst = g_un[cur].pos;
    t->aux = (uint8_t)rail_len(t->src, t->tgt);
    t->aux2 = shape(i, hop);
    t->timer = 2;
    f->timer = 10;
}

/* what a stop pays the train's owner (and the station's): OpenFront's
 * rates, 5000 less for each stop past the 9th, at least 5000 */
static uint32_t train_gold(uint8_t owner, uint8_t stationOwner, uint16_t stops)
{
    int g = stationOwner == owner ? 10000 : ALLIED(owner, stationOwner) ? 35000 : 25000;
    if (stops > 15) stops = 15; /* every rate is down to 5000 by then (24-bit maths) */
    if (stops > 9) g -= (stops - 9) * 5000;
    if (g < 5000) g = 5000;
    return gold_mul((uint32_t)g);
}

void train_tick(unit_t *u)
{
    int16_t k;
    unit_t *st;
    uint8_t hop;
    if (--u->timer) return;
    u->timer = 2;
    if (u->timer2 < u->aux) {
        u->timer2++;
        u->pos = rail_at(u->src, u->tgt, u->aux2, u->timer2);
        if (u->timer2 < u->aux) return;
    }
    /* arrived at the next station */
    k = unit_at(u->tgt);
    if (k < 0 || !is_station(&g_un[k])) {
        del_unit(u);
        return;
    }
    st = &g_un[k];
    if (trade_stop(st, u->owner)) {
        uint32_t g = train_gold(u->owner, st->owner, u->dist);
        PL(u->owner)->gold += g;
        if (st->owner != u->owner) PL(st->owner)->gold += g;
        u->dist++;
    }
    if (u->tgt == u->dst) {
        del_unit(u);
        return;
    }
    {
        int16_t d = unit_at(u->dst);
        if (d < 0 || !is_station(&g_un[d])) {
            del_unit(u);
            return;
        }
        bfs((uint8_t)k, (uint8_t)d);
        hop = hop_to((uint8_t)k, (uint8_t)d);
    }
    if (hop == NONE) {
        del_unit(u);
        return;
    }
    u->src = u->tgt;
    u->tgt = g_un[hop].pos;
    u->timer2 = 0;
    u->aux = (uint8_t)rail_len(u->src, u->tgt);
    u->aux2 = shape((uint8_t)k, hop);
}
