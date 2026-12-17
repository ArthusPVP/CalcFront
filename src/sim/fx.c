/* fixed-point helpers: log2 / exp2 / pow, random numbers, distances
 * Written for the eZ80: no long 32-bit shift loops, 24-bit math where it fits. */
#include "sim.h"

/* log2 and exp2 tables (src/asm/fx.s reads them too), made at startup
 * (fx_tables() in src/asm/fx.s: clang's version is 4 times its size):
 * static RAM costs no program space. fx_exptab[i] = round(2^15 * 2^(i/256)),
 * fx_logtab[i] = round(256 * log2(1 + i/256)) (255 at most). */
__attribute__((used)) uint8_t fx_logtab[256];
__attribute__((used)) uint16_t fx_exptab[256];
/* 2 bits a step, low bits first: the change of fx_exptab's step + 1, then
 * fx_logtab's step (both tables' steps change slowly) */
__attribute__((used)) const uint8_t fx_steps[128] = {
    0x96, 0x95, 0x28, 0x96, 0x55, 0x26, 0x96, 0x95, 0x95, 0x95, 0x89, 0x65, 0x65, 0x59, 0x59, 0x32,
    0x56, 0x26, 0x66, 0x65, 0x62, 0x56, 0x96, 0x65, 0xC9, 0x58, 0x26, 0x8A, 0x62, 0x96, 0x65, 0x59,
    0x96, 0x65, 0x59, 0x66, 0xA5, 0x28, 0x5A, 0x29, 0x8A, 0x96, 0x65, 0x96, 0x65, 0x96, 0x59, 0x66,
    0x99, 0xC9, 0x8C, 0x99, 0xA5, 0x68, 0x29, 0xA3, 0x65, 0x66, 0x29, 0x57, 0xA3, 0xA5, 0x65, 0x66,
    0x99, 0x59, 0x66, 0x59, 0x96, 0x65, 0x59, 0x96, 0x95, 0x95, 0x95, 0x55, 0x56, 0x59, 0x65, 0x55,
    0x56, 0x95, 0x55, 0x55, 0x56, 0x55, 0x55, 0x59, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x51, 0x55, 0x55, 0x55, 0x54, 0x55, 0x45, 0x55, 0x45, 0x55, 0x45, 0x55, 0x51, 0x15, 0x55,
    0x51, 0x45, 0x15, 0x55, 0x54, 0x51, 0x45, 0x45, 0x45, 0x15, 0x15, 0x15, 0x15, 0x45, 0x45, 0x05};

void fx_tables_c(void)
{
    const uint8_t *s = fx_steps;
    uint16_t e = 32768;
    uint8_t d = 88, v = 0, i = 0, a = 0, b = 0;
    do {
        if (!(i & 3)) {
            a = s[0];
            b = s[64];
            s++;
        }
        fx_exptab[i] = e;
        fx_logtab[i] = v;
        d += (uint8_t)((a & 3) - 1);
        e += d;
        v += b & 3;
        a >>= 2;
        b >>= 2;
    } while (++i);
}

/* Bob Jenkins' small fast 8-bit generator: only byte operations. Its state
 * is one struct so that rnd_get / rnd_set copy it whole (in this order). */
static struct {
    uint8_t a, b, c, d;
} r = {0xF1, 0x37, 0x91, 0x5C};

FORCE_INLINE uint8_t rnd8(void)
{
    uint8_t e = (uint8_t)(r.a - (uint8_t)((r.b << 1) | (r.b >> 7)));
    r.a = (uint8_t)(r.b ^ (uint8_t)((r.c << 4) | (r.c >> 4)));
    r.b = (uint8_t)(r.c + r.d);
    r.c = (uint8_t)(r.d + e);
    r.d = (uint8_t)(e + r.a);
    return r.d;
}

void rnd_seed(uint32_t s)
{
    uint8_t i;
    r.a = 0xF1;
    r.b = (uint8_t)s;
    r.c = (uint8_t)(s >> 8);
    r.d = (uint8_t)(s >> 16) ^ (uint8_t)(s >> 24);
    for (i = 0; i < 32; i++) rnd8();
}

void rnd_get(uint8_t *s) { memcpy(s, &r, sizeof r); }

void rnd_set(const uint8_t *s) { memcpy(&r, s, sizeof r); }

/* two calls, in a fixed order: inside one expression the compiler may make
 * them in either order, and the PC and the calculator would then differ */
uint16_t rnd(void)
{
    u16b_t r;
    r.b[0] = rnd8();
    r.b[1] = rnd8();
    return r.v;
}

/* a random tile in the box x0..x0+w-1, y0..y0+h-1 (x drawn first) */
tile_t rnd_tile(uint16_t x0, uint16_t w, uint16_t y0, uint16_t h)
{
    uint16_t x = (uint16_t)(x0 + rnd_n(w));
    return TILE(x, y0 + rnd_n(h));
}

uint16_t rnd_n(uint16_t n)
{
    u16b_t r;
    if (n < 2) return 0;
    r.v = rnd();
    if (n <= 256) return (uint16_t)(((uint24_t)r.v * n) >> 16); /* fits in 24 bits */
    /* (r * n) >> 16 with r = hi * 256 + lo, in 24-bit steps: the dropped low
     * byte of lo * n can never carry into the result */
    return (uint16_t)(((uint24_t)r.b[1] * n + (((uint24_t)r.b[0] * n) >> 8)) >> 8);
}

typedef union {
    uint32_t v;
    uint8_t b[4];
} u32b_t;

/* log2(x) in Q8; log2(0) = log2(1) = 0. On the calculator fx_log2, fx_exp2
 * and fx_pow are hand-written assembly (src/asm/fx.s); these C versions serve
 * the PC harness and check the assembly in profiling builds. */
uint16_t fx_log2_c(uint32_t x)
{
    u32b_t u;
    u16b_t w, r;
    uint8_t k = 3, msb;
    if (x < 2) return 0;
    u.v = x;
    while (!u.b[k]) k--;
    w.b[1] = u.b[k];
    w.b[0] = k ? u.b[k - 1] : 0;
    msb = (uint8_t)(k * 8 + 7);
    while (!(w.b[1] & 0x80)) {
        w.v += w.v;
        msb--;
    }
    /* the 8 bits after the leading one: bits 14..7 */
    r.b[1] = msb;
    r.b[0] = fx_logtab[(uint8_t)((uint8_t)(w.b[1] + w.b[1]) | (w.b[0] >> 7))];
    return r.v;
}

/* 2^(l/256), l may be negative (result rounds to 0) */
uint32_t fx_exp2_c(int16_t l)
{
    u16b_t u;
    uint24_t m;
    uint8_t ip;
    if (l < 0) return 0;
    u.v = (uint16_t)l;
    ip = u.b[1];
    m = fx_exptab[u.b[0]]; /* Q15 mantissa, 16 bits */
    if (ip >= 15) {
        if (ip > 30) return 0xFFFFFFFFu;
        return (uint32_t)m << (ip - 15);
    }
    return m >> (15 - ip); /* one 24-bit shift instead of a 32-bit loop */
}

uint32_t fx_pow_c(uint32_t x, uint8_t p8)
{
    if (x == 0) return 0;
    return fx_exp2_c((int16_t)(((uint24_t)fx_log2_c(x) * p8) >> 8));
}
#if defined(HOST) || defined(CF_NOASM)
void fx_tables(void) { fx_tables_c(); }
uint16_t fx_log2(uint32_t x) { return fx_log2_c(x); }
uint32_t fx_exp2(int16_t l) { return fx_exp2_c(l); }
uint32_t fx_pow(uint32_t x, uint8_t p8) { return fx_pow_c(x, p8); }
#endif

/* (x * k) >> 8 and >> 4 in 32 bits: one call instead of a multiply and a
 * shift call at every use */
uint32_t mulq8(uint32_t x, uint16_t k) { return (x * k) >> 8; }
uint32_t mulq4(uint32_t x, uint16_t k) { return (x * k) >> 4; }

/* floor(sqrt(v)), one bit of the result at a time from the top (not on a
 * hot path: a few 32-bit multiplications cost less code than 32-bit shifts) */
uint16_t isqrt32(uint32_t v)
{
    uint16_t root = 0, bit = 0x8000;
    do {
        uint16_t t = root + bit; /* root has no bit this low yet */
        if ((uint32_t)t * t <= v) root = t;
        bit >>= 1;
    } while (bit);
    return root;
}

/* dx, dy between two tiles: one row lookup per tile (tx() alone does one) */
FORCE_INLINE void delta(tile_t a, tile_t b, int *dx, int *dy)
{
    int ya = ty_in(a), yb = ty_in(b);
    *dx = (int)(a - g_rowStart[ya]) - (int)(b - g_rowStart[yb]);
    *dy = ya - yb;
}

/* not on a hot path (a nuke's silo): tx() and ty() calls instead of the
 * inlined row lookups of delta() */
uint16_t tdist(tile_t a, tile_t b)
{
    int dx = (int)tx(a) - (int)tx(b), dy = (int)ty(a) - (int)ty(b);
    return isqrt32((uint32_t)((int32_t)dx * dx + (int32_t)dy * dy));
}

uint16_t mdist(tile_t a, tile_t b)
{
    int dx, dy;
    delta(a, b, &dx, &dy);
    return (uint16_t)((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy));
}

bool near(tile_t a, tile_t b, uint8_t r)
{
    int dx, dy;
    delta(a, b, &dx, &dy);
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx > r || dy > r) return false;
    return (uint16_t)(dx * dx + dy * dy) <= (uint16_t)r * r;
}
