/* Fireteam charges - see charges.h */
#include "charges.h"
#include <string.h>

/* From the game (build e8c1348d): the table the battle code uses to charge a
 * command to a stock entry (kinds 6 and 16 use no stock), and the loadout
 * item and stock entry names. Fireteam checks the kind table against the game
 * before it turns this on. */
const int8_t ch_kind_stock[CH_KINDS] = {
    0, 8, 9, 10, 7, 14, -1, 13, 16, 20, 21, 22, 31, 32, 33, 26, -1, 34, 35, 36, 37, 38
};
const int8_t ch_item_stock[CH_ITEMS] = {
    8, 0, 7, 10, 9, 14, 16, 20, 21, 22, 31, 32, 33, 26, 34, 35, 36, 37, 38
};
const char *const ch_item_name[CH_ITEMS] = {
    "airstrike", "paratroopers", "helicopter", "stun gas", "fire bomb", "call to arms", "APC", "rally",
    "bus", "cruise missile", "medevac", "bulldozer", "tank", "cure", "nuke", "demolition", "seek & destroy",
    "cluster bomb", "AC-130"
};
const char *const ch_stock_name[CH_STOCK] = {
    "paratroopers", "garrison", "turret", "mine", "c4", "sniper", "mortar", "helicopter", "airstrike",
    "fire bomb", "stun gas", "evac corridor", "evac hold", "decoys", "call to arms", "wall", "APC",
    "battleship", "gas mortar", "fire mortar", "rally", "bus", "cruise missile", "howitzer", "MLRS",
    "railgun", "cure", "chemical mine", "spike strip", "oil slick", "napalm drum", "medevac", "bulldozer",
    "tank", "nuke", "demolition", "seek & destroy", "cluster bomb", "AC-130"
};

static uint32_t rd32c(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

int ch_cost(const uint8_t *d, uint32_t n, int *idx)
{
    int kind;
    if (n < 2 || d[0] != 0) return 0;
    kind = d[1];
    if (kind >= CH_KINDS || ch_kind_stock[kind] < 0) return 0;
    *idx = ch_kind_stock[kind];
    if (kind == 0 || kind == 7) {                 /* squads / decoys: one per spot in the list */
        uint32_t k;
        if (n < 0x1e) return 0;
        k = rd32c(d + 0x1a);
        return k > 1000 ? 0 : (int)k;
    }
    return n >= 0x1e ? 1 : 0;
}

void ch_init(Charges *c) { memset(c, 0, sizeof *c); }

void ch_battle_reset(Charges *c)
{
    memset(c->done, 0, sizeof c->done);
    c->nfly = 0;
}

int ch_set_levels(Charges *c, const uint8_t *p, uint32_t n)
{
    uint32_t k, cnt;
    if (n < 2) return 0;
    cnt = p[1];
    if (cnt > 3 || n < 2 + 20 * cnt + CH_ITEMS) return 0;
    memset(c->listed, 0, sizeof c->listed);
    memset(c->lvl, 0, sizeof c->lvl);
    for (k = 0; k < cnt; k++) {
        const uint8_t *e = p + 2 + 20 * k;
        if (e[0] < 1 || e[0] > 3) continue;
        c->listed[e[0]] = 1;
        memcpy(c->lvl[e[0]], e + 1, CH_ITEMS);
    }
    memcpy(c->items, p + 2 + 20 * cnt, CH_ITEMS);
    c->have = 1;
    return 1;
}

int ch_listed(const Charges *c)
{
    int r, n = 0;
    for (r = 1; r < CH_ROLES; r++) n += c->listed[r];
    return n;
}

void ch_note(Charges *c, int role, uint64_t tick, const uint8_t *d, uint32_t n)
{
    int idx, k = ch_cost(d, n, &idx);
    if (!k || role < 1 || role >= CH_ROLES) return;
    if (c->nfly >= CH_FLY) {                       /* full: count the oldest as run */
        c->done[c->fly[0].role][c->fly[0].idx] += c->fly[0].n;
        memmove(c->fly, c->fly + 1, sizeof c->fly[0] * (CH_FLY - 1));
        c->nfly--;
    }
    c->fly[c->nfly].tick = tick;
    c->fly[c->nfly].role = (uint8_t)role;
    c->fly[c->nfly].idx = (uint8_t)idx;
    c->fly[c->nfly].n = (uint16_t)k;
    c->nfly++;
}

void ch_advance(Charges *c, uint64_t tick)
{
    int k, w = 0;
    for (k = 0; k < c->nfly; k++) {
        if (c->fly[k].tick <= tick) c->done[c->fly[k].role][c->fly[k].idx] += c->fly[k].n;
        else c->fly[w++] = c->fly[k];
    }
    c->nfly = w;
}

static uint32_t used_by(const Charges *c, int role, int idx)
{
    uint32_t u = c->done[role][idx];
    int k;
    for (k = 0; k < c->nfly; k++) if (c->fly[k].role == role && c->fly[k].idx == idx) u += c->fly[k].n;
    return u;
}

static int stock_item(int idx)
{
    int i;
    for (i = 0; i < CH_ITEMS; i++) if (ch_item_stock[i] == idx) return i;
    return -1;
}

void ch_split(const Charges *c, int idx, float stock, uint32_t share[CH_ROLES])
{
    uint64_t ever = 0, rest, w[CH_ROLES] = { 0 }, W = 0, base[CH_ROLES] = { 0 }, frac[CH_ROLES] = { 0 }, given = 0;
    int r, nact = 0, item = stock_item(idx);
    uint32_t owned = 0, unowned = 0;
    memset(share, 0, sizeof(uint32_t) * CH_ROLES);
    ever = stock > 0 ? (uint64_t)(stock + 0.5f) : 0;
    for (r = 1; r < CH_ROLES; r++) ever += c->done[r][idx];
    rest = ever;
    for (r = 1; r < CH_ROLES; r++) {
        if (c->listed[r]) { nact++; continue; }
        share[r] = used_by(c, r, idx);             /* gone: they keep what they used */
        rest = rest > share[r] ? rest - share[r] : 0;
    }
    if (!nact) return;
    if (item >= 0) {
        for (r = 1; r < CH_ROLES; r++) if (c->listed[r]) owned += c->lvl[r][item];
        unowned = c->items[item] > owned ? c->items[item] - owned : 0;
    }
    for (r = 1; r < CH_ROLES; r++) {
        if (!c->listed[r]) continue;
        w[r] = item >= 0 ? (uint64_t)c->lvl[r][item] * (uint64_t)nact + unowned : 1;
        W += w[r];
    }
    if (W == 0) for (r = 1; r < CH_ROLES; r++) if (c->listed[r]) { w[r] = 1; W++; }
    for (r = 1; r < CH_ROLES; r++) {
        if (!c->listed[r]) continue;
        base[r] = rest * w[r] / W;
        frac[r] = rest * w[r] % W;
        given += base[r];
    }
    while (given < rest) {                         /* largest remainder (fewer than nact left); ties to the lower number */
        int best = -1;
        for (r = 1; r < CH_ROLES; r++)
            if (c->listed[r] && frac[r] != UINT64_MAX && (best < 0 || frac[r] > frac[best])) best = r;
        if (best < 0) break;
        base[best]++;
        frac[best] = UINT64_MAX;                   /* one each */
        given++;
    }
    for (r = 1; r < CH_ROLES; r++) if (c->listed[r]) share[r] = (uint32_t)base[r];
}

int32_t ch_left(const Charges *c, int role, int idx, float stock)
{
    uint32_t share[CH_ROLES];
    if (role < 1 || role >= CH_ROLES || idx < 0 || idx >= CH_STOCK) return 0;
    ch_split(c, idx, stock, share);
    return (int32_t)share[role] - (int32_t)used_by(c, role, idx);
}

int ch_allow(Charges *c, int role, const float *stock, const uint8_t *d, uint32_t n)
{
    int idx, k = ch_cost(d, n, &idx);
    if (!k || !c->have || ch_listed(c) < 2 || !c->listed[role]) return 1;
    if (ch_left(c, role, idx, stock[idx]) >= k) return 1;
    c->refused++;
    return 0;
}

void ch_cap(Charges *c, int role, const float *stock, float *pending, int on)
{
    int idx;
    if (on && (!c->have || ch_listed(c) < 2 || role < 1 || role >= CH_ROLES || !c->listed[role])) on = 0;
    for (idx = 0; idx < CH_STOCK; idx++) {
        if (!on && c->off[idx] == 0) continue;
        {
        float gp = pending[idx] - c->off[idx], want = 0;
        if (gp < 0) gp = 0;
        if (on) {
            int32_t left = ch_left(c, role, idx, stock[idx]);
            if (left < 0) left = 0;
            want = stock[idx] - gp - (float)left;
            if (want < 0) want = 0;
        }
        if (want != c->off[idx] || !on) {
            pending[idx] = gp + want;
            c->off[idx] = want;
        }
        }
    }
}
