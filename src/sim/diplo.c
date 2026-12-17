/* alliances and relations */
#include "sim.h"

#define ALLY_TICKS16 188 /* 5 minutes, in units of 16 ticks */

/* p's relation to `other` moved by d, kept within -100..100 */
void rel_add(uint8_t p, uint8_t other, int8_t d)
{
    int v; /* 24-bit: native compares */
    if (!p || !other || p == other) return;
    v = PL(p)->rel[other] + d;
    if (v > 100) v = 100;
    if (v < -100) v = -100;
    PL(p)->rel[other] = (int8_t)v;
}

/* a's half of an alliance with b */
static void ally_side(uint8_t a, uint8_t b, uint16_t until)
{
    player_t *pa = PL(a);
    MASKSET(pa->allies, b);
    pa->allyUntil[b] = until;
    MASKCLR(pa->reqFrom, b);
    rel_add(a, b, 40);
    attack_retreat(a, b);
}

/* a and b allied for ALLY_TICKS16 */
static void make_allies(uint8_t a, uint8_t b)
{
    uint16_t until = (uint16_t)((g_tick >> 4) + ALLY_TICKS16);
    ally_side(a, b, until);
    ally_side(b, a, until);
}

/* tells both a and b of event ev about the other */
static void note_both(uint8_t a, uint8_t b, uint8_t ev)
{
    ui_note(a, ev, b, 0);
    ui_note(b, ev, a, 0);
}

/* ends the alliance of a and b on both sides */
static void unally(uint8_t a, uint8_t b)
{
    MASKCLR(PL(a)->allies, b);
    MASKCLR(PL(b)->allies, a);
}

/* `from` asks `to` for an alliance */
void ally_request(uint8_t from, uint8_t to)
{
    /* purgatory: every bot is already allied, and none with you */
    if (from == to || !PL(from)->alive || !PL(to)->alive || ALLIED(from, to) || g_cfg.teams == 1) return;
    if (MASKBIT(PL(from)->reqFrom, to)) {
        /* they already asked us: that is a yes */
        make_allies(from, to);
        note_both(from, to, EV_ALLY_OK);
        return;
    }
    MASKSET(PL(to)->reqFrom, from);
    ui_note(to, EV_ALLY_REQ, from, 0);
}

/* `to` says yes or no to `from`'s request */
void ally_answer(uint8_t from, uint8_t to, bool yes)
{
    if (!MASKBIT(PL(to)->reqFrom, from)) return;
    MASKCLR(PL(to)->reqFrom, from);
    if (yes && PL(from)->alive && PL(to)->alive)
        make_allies(from, to);
    else
        rel_add(from, to, -5);
    ui_note(from, yes ? EV_ALLY_OK : EV_ALLY_NO, to, 0);
}

/* a betrays its ally b (never a teammate) */
void ally_break(uint8_t a, uint8_t b)
{
    uint8_t i;
    if (!ALLIED(a, b) || TEAMMATE(a, b)) return;
    unally(a, b);
    PL(a)->traitor = 300;
    rel_add(b, a, -100);
    /* everyone trusts a traitor less */
    for (i = 1; i <= g_nplayers; i++)
        if (i != a && i != b) rel_add(i, a, -20);
    ui_note(b, EV_BETRAYED, a, 0);
}

/* every 16 ticks: alliances run out (teams' never) */
void diplo_tick(void)
{
    uint8_t a, b;
    uint16_t now = (uint16_t)(g_tick >> 4);
    for (a = 1; a <= g_nplayers; a++) {
        player_t *pa = PL(a);
        if (!pa->alive || !pa->allies) continue;
        for (b = (uint8_t)(a + 1); b <= g_nplayers; b++) {
            if (!MASKBIT(pa->allies, b) || TEAMMATE(a, b)) continue;
            if ((int16_t)(now - pa->allyUntil[b]) >= 0) {
                unally(a, b);
                note_both(a, b, EV_ALLY_END);
            }
        }
    }
}
