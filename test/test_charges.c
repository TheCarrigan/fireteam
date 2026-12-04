/* Each guest's share of side 1's battle stock (charges.c), on Linux.
 * Three guests share one stock, as in the game. Each keeps its own Charges
 * and only learns the others' uses when their commands arrive (before the
 * tick they run at, as the lockstep guarantees). The game model: a tick runs
 * its commands and takes them off the stock; it also takes them off the
 * "waiting" count of every side-1 game (clamped at 0), like the real one.
 * Checks: nobody uses more than their share, the stock never goes negative,
 * players who keep trying get all of their share, the buttons never show
 * more than what's left of your share, a leaver keeps what they used and the
 * rest goes to the others, and stock added mid-battle is shared too.
 * A control run without the check must overspend. */
#include "../src/charges.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NG 3
#define MAXC 4096

typedef struct { uint64_t tick; int role; uint8_t d[0x1e + 8 * 4]; uint32_t n; uint64_t arrive[NG + 1]; } Cmd;

static unsigned rng;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return (rng >> 8) & 0xffffff; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static int fails;
static int check(const char *what, int cond) { printf("  %-66s %s\n", what, cond ? "OK" : "FAIL"); fails += !cond; return cond; }

static uint32_t mk(uint8_t *d, int kind, int count)
{
    memset(d, 0, 0x1e + 8 * 4);
    d[0] = 0; d[1] = (uint8_t)kind;
    wr32(d + 0x1a, (uint32_t)count);
    return 0x1e + 8u * (uint32_t)count;
}

static void table(Charges *c, const int lv_air[NG + 1], const int listed[NG + 1], int items_air)
{
    uint8_t m[2 + 20 * 3 + CH_ITEMS];
    int r, k = 0;
    memset(m, 0, sizeof m);
    m[0] = 0xC7;
    for (r = 1; r <= NG; r++) if (listed[r]) { m[2 + 20 * k] = (uint8_t)r; m[3 + 20 * k + 0] = (uint8_t)lv_air[r]; k++; }
    m[1] = (uint8_t)k;
    m[2 + 20 * k + 0] = (uint8_t)items_air;          /* item 0 = airstrike */
    ch_set_levels(c, m, (uint32_t)(2 + 20 * k + CH_ITEMS));
}

/* One battle. Returns 1 if every rule held. */
static int battle(unsigned seed, int lv1, int lv2, int lv3, int stock0, int leave_at, int refill_at, int nocheck, int quiet)
{
    static Cmd cmds[MAXC];
    int ncmd = 0, r, ok = 1, i;
    Charges ch[NG + 1];
    float stock[CH_STOCK], pending[NG + 1][CH_STOCK];
    int lv[NG + 1] = { 0, lv1, lv2, lv3 }, listed[NG + 1] = { 0, 1, 1, 1 };
    int used[NG + 1] = { 0 }, added = 0, overshow = 0, neg = 0, tries[NG + 1] = { 0 };
    uint64_t t;
    const int AIR = 8;                                /* stock entry of airstrike (command kind 1) */
    rng = seed;
    memset(stock, 0, sizeof stock);
    memset(pending, 0, sizeof pending);
    stock[AIR] = (float)stock0;
    for (r = 1; r <= NG; r++) { ch_init(&ch[r]); table(&ch[r], lv, listed, lv1 + lv2 + lv3); ch_battle_reset(&ch[r]); }
    for (t = 1; t <= 3000; t++) {
        /* arrivals: others learn of a command some ms later, always before its tick */
        for (i = 0; i < ncmd; i++)
            for (r = 1; r <= NG; r++)
                if (cmds[i].arrive[r] == t) ch_note(&ch[r], cmds[i].role, cmds[i].tick, cmds[i].d, cmds[i].n);
        /* run tick t */
        for (i = 0; i < ncmd; i++) {
            if (cmds[i].tick != t) continue;
            stock[AIR] -= 1;
            if (stock[AIR] < 0) neg = 1;
            for (r = 1; r <= NG; r++) { pending[r][AIR] -= 1; if (pending[r][AIR] < 0) pending[r][AIR] = 0; }
        }
        if ((int)t == refill_at) { stock[AIR] += 6; added += 6; }   /* inside the tick, e.g. a refund */
        for (r = 1; r <= NG; r++) { ch_advance(&ch[r], t); if (listed[r]) ch_cap(&ch[r], r, stock, pending[r], 1); }
        if ((int)t == leave_at) {                     /* player 4 (role 3) leaves */
            listed[3] = 0;
            for (r = 1; r <= NG; r++) table(&ch[r], lv, listed, lv1 + lv2 + lv3);
        }
        /* the buttons: never more than what's left of my share */
        for (r = 1; r <= NG; r++) {
            float shown = stock[AIR] - pending[r][AIR];
            if (listed[r] && shown > (float)ch_left(&ch[r], r, AIR, stock[AIR]) + 0.01f && ch_listed(&ch[r]) >= 2) overshow++;
        }
        /* players press the button: when it shows something, or regardless in the control */
        for (r = 1; r <= NG; r++) {
            uint8_t d[0x1e + 32]; uint32_t n;
            float shown = stock[AIR] - pending[r][AIR];
            if (!listed[r] || rnd() % 100 >= 20 || ncmd >= MAXC) continue;
            if (!nocheck && shown < 1) continue;
            n = mk(d, 1, 0);
            tries[r]++;
            if (!nocheck && !ch_allow(&ch[r], r, stock, d, n)) continue;
            if (nocheck && stock[AIR] - 0 < 1) continue;   /* the vanilla game still won't fire on an empty stock */
            {
                Cmd *c = &cmds[ncmd++]; int q;
                c->tick = t + 3; c->role = r; memcpy(c->d, d, n); c->n = n;
                for (q = 1; q <= NG; q++) c->arrive[q] = q == r ? 0 : t + 1 + rnd() % 2;
                ch_note(&ch[r], r, c->tick, d, n);
                pending[r][AIR] += 1;                 /* the game's own "waiting" count */
                used[r]++;
            }
        }
    }
    {
        uint32_t share[CH_ROLES];
        int total = used[1] + used[2] + used[3], exhausted = 1;
        ch_advance(&ch[1], 1u << 30);
        ch_split(&ch[1], AIR, stock[AIR], share);
        for (r = 1; r <= NG; r++) if (listed[r] && (int)share[r] != used[r]) exhausted = 0;
        ok = !neg && total <= stock0 + added && !overshow;
        for (r = 1; r <= NG; r++) if (used[r] > (int)share[r] && listed[r]) ok = 0;
        if (!quiet || !ok)
            printf("  levels %d/%d/%d stock %d%s%s: used %d/%d/%d of shares %u/%u/%u%s, stock left %.0f, %s\n",
                   lv1, lv2, lv3, stock0, leave_at ? " (p4 leaves)" : "", refill_at ? " (+6 mid-battle)" : "",
                   used[1], used[2], used[3], share[1], share[2], share[3], exhausted ? " (all used)" : "",
                   stock[AIR], overshow ? "BUTTONS SHOWED TOO MUCH" : "buttons OK");
        if (!nocheck && !exhausted) ok = 0;            /* everyone kept trying, so everyone used all of theirs */
        if (nocheck) return !(total > 0 && (used[1] > (int)share[1] || used[2] > (int)share[2] || used[3] > (int)share[3]));
    }
    return ok;
}

int main(void)
{
    uint32_t share[CH_ROLES];
    Charges c;
    int lv[NG + 1] = { 0, 2, 1, 0 }, listed[NG + 1] = { 0, 1, 1, 1 }, s, broke = 0, idx;
    uint8_t d[0x1e + 32];
    printf("splitting:\n");
    ch_init(&c);
    table(&c, lv, listed, 3);
    ch_split(&c, 8, 9.0f, share);
    check("levels 2/1/0, 9 airstrikes: 6/3/0", share[1] == 6 && share[2] == 3 && share[3] == 0);
    lv[3] = 0; table(&c, lv, listed, 5);           /* 2 levels nobody here owns: shared evenly */
    ch_split(&c, 8, 10.0f, share);
    check("levels 2/1/0 + 2 unowned, 10: weights 8/5/2 -> 6/3/1 (tie goes to the lower)", share[1] == 6 && share[2] == 3 && share[3] == 1);
    ch_split(&c, 13, 7.0f, share);
    check("decoys (no loadout item), 7: 3/2/2", share[1] == 3 && share[2] == 2 && share[3] == 2);
    check("command kind 1 costs 1 airstrike", ch_cost(d, mk(d, 1, 0), &idx) == 1 && idx == 8);
    check("command kind 0 with 3 spots costs 3 paratroopers", ch_cost(d, mk(d, 0, 3), &idx) == 3 && idx == 0);
    check("command kind 6 costs nothing", ch_cost(d, mk(d, 6, 0), &idx) == 0);
    printf("battles (3 guests, everyone keeps pressing):\n");
    for (s = 1; s <= 6; s++) {
        if (!battle(s, 2, 1, 1, 12, 0, 0, 0, s > 2)) fails++;
        if (!battle(s + 100, 3, 0, 1, 8, 0, 0, 0, s > 2)) fails++;
        if (!battle(s + 200, 1, 1, 1, 10, 400, 0, 0, s > 2)) fails++;
        if (!battle(s + 300, 2, 2, 0, 9, 0, 900, 0, s > 2)) fails++;
    }
    for (s = 1; s <= 5; s++) broke += !battle(s, 2, 1, 1, 12, 0, 0, 1, 1);
    printf("control without the check: %d of 5 battles overspent%s\n", broke, broke ? " (as it should)" : " - TEST IS BLIND");
    if (!broke) fails++;
    printf(fails ? "%d FAILED\n" : "ALL OK\n", fails);
    return fails != 0;
}
