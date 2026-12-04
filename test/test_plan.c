/* Planning with 2-4 players through Fireteam's relay, on Linux.
 * Host game model (from the captured protocol): a Plan_Edit sets the guest
 * money to its "money =" value, adds/removes "+ p"/"- p" things, sets "item"
 * lines, remembers the edit number, and answers with a Plan (version, last
 * edit number, money, "g" lines, items). Guest model: keeps its own unapplied
 * edits on top of the last Plan and drops those numbered <= b.
 * Guests place, refund (their own and each other's), change the loadout and
 * use REFUND ALL at random, concurrently, over a laggy network. Checks:
 *   money is conserved, every screen ends equal to the host's, nobody's thing
 *   is refunded by someone else, nobody spends past their share, and the
 *   loadout is exactly the levels each guest bought, added up, with at most 7
 *   different items. A control run without the fix must fail.
 * Then fixed scripts check personal loadouts edit by edit. */
#include "../src/relay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXP 4
#define MAXK 400
#define MAXQ 100000
#define NITEM 19

typedef struct { char k[64]; } Key;
typedef struct { int n; Key k[MAXK]; } Set;
static int set_has(Set *s, const char *k) { int i; for (i = 0; i < s->n; i++) if (!strcmp(s->k[i].k, k)) return i; return -1; }
static void set_add(Set *s, const char *k) { if (set_has(s, k) < 0 && s->n < MAXK) strcpy(s->k[s->n++].k, k); }
static void set_del(Set *s, const char *k) { int i = set_has(s, k); if (i >= 0) s->k[i] = s->k[--s->n]; }

typedef struct { uint32_t own; int nops; char op[MAXK][66]; float spend; int items[NITEM]; int set_items; } Edit;

typedef struct {
    int idx; uint64_t sid, partner;
    Relay relay;
    /* host game */
    float money; Set g; int items[NITEM]; uint32_t last_a, ver;
    /* guest */
    float bmoney; Set bset; int bitems[NITEM]; int have_base;
    Edit pend[64]; int npend; uint32_t own;
    int my_items[NITEM]; int sent_items;
} P;

typedef struct { uint64_t from, to, at; uint32_t n; uint8_t *p; } Msg;
static P G[MAXP]; static int NP;
static Msg Q[MAXQ]; static int nQ;
static uint64_t T, last_at[MAXP][MAXP];
static unsigned rng;
static float INITIAL = 3000;
static char creator[2000][64]; static int ccount; static int cowner[2000];
static Set ever;                          /* things the host ever had */
static Set removed_by_owner[MAXP];
static int verbose;
static float truth[MAXP][4096];

static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return (rng >> 8) & 0xffffff; }
static int gi(uint64_t s) { int i; for (i = 0; i < NP; i++) if (G[i].sid == s) return i; return -1; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static float price_of(const char *k) { unsigned h = 5381; while (*k) h = h * 33 + (unsigned char)*k++; return (float)(20 + h % 180); }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void net_send(uint64_t from, uint64_t to, const uint8_t *p, uint32_t n)
{
    int a = gi(from), b = gi(to);
    uint64_t at = T + 5 + rnd() % 150;
    if (a < 0 || b < 0 || nQ >= MAXQ) { puts("net overflow"); exit(2); }
    if (at < last_at[a][b]) at = last_at[a][b];
    last_at[a][b] = at;
    Q[nQ].from = from; Q[nQ].to = to; Q[nQ].at = at; Q[nQ].n = n;
    Q[nQ].p = malloc(n); memcpy(Q[nQ].p, p, n); nQ++;
}
static void env_send(void *u, uint64_t to, const uint8_t *p, uint32_t n) { net_send(((P *)u)->sid, to, p, n); }
static uint64_t env_now(void *u) { (void)u; return T; }
static void env_log(void *u, const char *m) { if (verbose) printf("  [p%d %6llu] %s\n", ((P *)u)->idx + 1, (unsigned long long)T, m); }
static int env_up(void *u) { (void)u; return 1; }
static int env_host(void *u) { return ((P *)u)->idx == 0; }
static uint64_t env_partner(void *u) { return ((P *)u)->partner; }
static int env_running(void *u) { (void)u; return 0; }
static int64_t SP_TOTAL = -1;          /* guests' skill points; -1 = unknown */
static int64_t env_sp(void *u, int64_t cost[NITEM]) { int k; (void)u; for (k = 0; k < NITEM; k++) cost[k] = 1 + (k % 3); return SP_TOTAL; }
static int no_personal;                 /* control: loadout lines passed through as sent */

static void game_send(P *g, const uint8_t *p, uint32_t n)
{
    if (relay_outgoing(&g->relay, g->partner, p, n)) return;
    net_send(g->sid, g->partner, p, n);
}

static const uint8_t KEY[8] = "map_key";
static uint8_t *mk(uint8_t kind, uint32_t a, uint32_t b, const char *text, uint32_t *n)
{
    uint32_t tn = (uint32_t)strlen(text), nk = 7, len = 18 + nk + tn;
    uint8_t *o = malloc(len);
    o[0] = kind; wr32(o + 1, a); wr32(o + 5, b); wr32(o + 9, nk); memcpy(o + 13, KEY, nk);
    o[13 + nk] = 0; wr32(o + 14 + nk, tn); memcpy(o + 18 + nk, text, tn);
    *n = len; return o;
}

static void host_send_plan(P *h)
{
    static char text[64000];
    int k, t = 0;
    uint32_t n; uint8_t *m;
    t += sprintf(text + t, "money = %u\n", fb(h->money));
    for (k = 0; k < h->g.n; k++) t += sprintf(text + t, "g %s\n", h->g.k[k].k);
    for (k = 0; k < NITEM; k++) t += sprintf(text + t, "item = %d %d\n", k, h->items[k]);
    m = mk(K_PLAN, ++h->ver, h->last_a, text, &n);
    game_send(h, m, n);
    free(m);
}

/* the parts of a Plan text */
typedef struct { const char *t; uint32_t n; } Text;
static Text text_of(const uint8_t *p, uint32_t n)
{
    Text x = { 0, 0 };
    uint32_t n1 = rd32(p + 9);
    if (18 + n1 > n) return x;
    x.n = rd32(p + 14 + n1); x.t = (const char *)p + 18 + n1;
    return x;
}

static void host_handle(void *c, const uint8_t *p, size_t n)
{
    P *h = c;
    if (p[0] == K_PLAN_EDIT) {
        Text x = text_of(p, (uint32_t)n);
        char line[256];
        uint32_t i = 0;
        static int reported;
        float before = h->money, after; int q;
        for (q = 0; q < h->g.n; q++) before += price_of(h->g.k[q].k);
        while (i < x.n) {
            uint32_t j = i, L;
            while (j < x.n && x.t[j] != '\n') j++;
            L = j - i < 255 ? j - i : 255; memcpy(line, x.t + i, L); line[L] = 0; i = j + 1;
            if (!strncmp(line, "money = ", 8)) h->money = bf((uint32_t)strtoul(line + 8, 0, 10));
            else if (!strncmp(line, "+ p ", 4)) { set_add(&h->g, line + 4); set_add(&ever, line + 4); }
            else if (!strncmp(line, "- p ", 4)) set_del(&h->g, line + 4);
            else if (!strncmp(line, "item = ", 7)) { int a, b; if (sscanf(line + 7, "%d %d", &a, &b) == 2 && a >= 0 && a < NITEM) h->items[a] = b; }
        }
        if (verbose && strstr(x.t, "p2_1 ") && x.n) printf("  [%llu] host applies edit %u containing p2_1 (has it: %d)\n", (unsigned long long)T, rd32(p + 1), set_has(&h->g, "garrison = p2_1 533.5 1") >= 0);
        h->last_a = rd32(p + 1);
        after = h->money; for (q = 0; q < h->g.n; q++) after += price_of(h->g.k[q].k);
        if (verbose && (after - before > 0.5f || before - after > 0.5f) && reported++ < 3)
            printf("  host edit %u changed the total by %.0f: %.*s\n", rd32(p + 1), after - before, (int)(x.n > 300 ? 300 : x.n), x.t);
        host_send_plan(h);
    } else if (p[0] == K_PLAN_WANT) {
        h->last_a = 0;
        host_send_plan(h);
    } else if (p[0] == K_HELLO) {
        uint8_t hello[22] = { K_HELLO, 13, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 5, 0, 0, 0, 'h', 'o', 's', 't', '!' };
        (void)hello;
    }
}

/* guest: local view */
static void guest_view(P *g, float *money, Set *s, int items[NITEM])
{
    int e, k;
    *money = g->bmoney; *s = g->bset; memcpy(items, g->bitems, sizeof g->bitems);
    for (e = 0; e < g->npend; e++) {
        *money -= g->pend[e].spend;
        for (k = 0; k < g->pend[e].nops; k++) {
            if (g->pend[e].op[k][0] == '+') set_add(s, g->pend[e].op[k] + 2); else set_del(s, g->pend[e].op[k] + 2);
        }
        if (g->pend[e].set_items) memcpy(items, g->pend[e].items, sizeof g->pend[e].items);
    }
}

static void guest_handle(void *c, const uint8_t *p, size_t n)
{
    P *g = c;
    if (p[0] != K_PLAN) return;
    {
        Text x = text_of(p, (uint32_t)n);
        uint32_t b = rd32(p + 5), i = 0;
        int e, w = 0;
        char line[256];
        g->bset.n = 0;
        while (i < x.n) {
            uint32_t j = i, L;
            while (j < x.n && x.t[j] != '\n') j++;
            L = j - i < 255 ? j - i : 255; memcpy(line, x.t + i, L); line[L] = 0; i = j + 1;
            if (!strncmp(line, "money = ", 8)) g->bmoney = bf((uint32_t)strtoul(line + 8, 0, 10));
            else if (!strncmp(line, "g ", 2)) set_add(&g->bset, line + 2);
            else if (!strncmp(line, "item = ", 7)) { int a, v; if (sscanf(line + 7, "%d %d", &a, &v) == 2 && a >= 0 && a < NITEM) g->bitems[a] = v; }
        }
        g->have_base = 1;
        for (e = 0; e < g->npend; e++) if (g->pend[e].own > b) g->pend[w++] = g->pend[e];
        g->npend = w;
    }
}

static void guest_edit(P *g, Edit *e)
{
    static char text[64000];
    float money; Set s; int items[NITEM], k, t = 0;
    uint32_t n; uint8_t *m;
    guest_view(g, &money, &s, items);
    e->own = ++g->own;
    if (e->own < 4096) truth[g->idx][e->own] = e->spend;
    t += sprintf(text + t, "money = %u\n", fb(money - e->spend));
    for (k = 0; k < e->nops; k++) t += sprintf(text + t, "%c p %s\n", e->op[k][0], e->op[k] + 2);
    if (e->set_items) memcpy(items, e->items, sizeof items);
    for (k = 0; k < NITEM; k++) t += sprintf(text + t, "item = %d %d\n", k, items[k]);
    if (verbose) for (k = 0; k < e->nops; k++) if (strstr(e->op[k] + 2, "p2_1 ")) printf("  [%llu] p%d sends edit %u: %c %s (%d ops, view has it: %d)\n", (unsigned long long)T, g->idx + 1, e->own, e->op[k][0], e->op[k] + 2, e->nops, set_has(&s, e->op[k] + 2) >= 0);
    if (g->npend < 64) g->pend[g->npend++] = *e;
    m = mk(K_PLAN_EDIT, e->own, 0, text, &n);
    game_send(g, m, n);
    free(m);
}

static void guest_act(P *g)
{
    static Edit e;
    float money; Set s; int items[NITEM], r = (int)(rnd() % 100), k;
    if (!g->have_base || g->npend >= 60) return;
    guest_view(g, &money, &s, items);
    memset(&e, 0, sizeof e);
    if (r < 50) {                                   /* place */
        char k2[64];
        snprintf(k2, sizeof k2, "garrison = p%d_%d %u.5 1", g->idx + 1, ccount, rnd() % 9000);
        e.nops = 1; e.op[0][0] = '+'; strcpy(e.op[0] + 2, k2); e.spend = price_of(k2);
        if (ccount < 2000) { strcpy(creator[ccount], k2); cowner[ccount] = g->idx; ccount++; }
    } else if (r < 82 && s.n) {                     /* refund something (maybe someone else's) */
        const char *k2 = s.k[rnd() % s.n].k;
        e.nops = 1; e.op[0][0] = '-'; strcpy(e.op[0] + 2, k2); e.spend = -price_of(k2);
        if (k2[12] - '1' == g->idx) set_add(&removed_by_owner[g->idx], k2);
    } else if (r < 95) {                            /* loadout */
        e.set_items = 1; memcpy(e.items, items, sizeof items); e.items[rnd() % NITEM] = (int)(rnd() % 4);
    } else if (s.n) {                               /* REFUND ALL */
        for (k = 0; k < s.n && k < MAXK; k++) {
            e.op[e.nops][0] = '-'; strcpy(e.op[e.nops] + 2, s.k[k].k); e.spend -= price_of(s.k[k].k); e.nops++;
            if (s.k[k].k[12] - '1' == g->idx) set_add(&removed_by_owner[g->idx], s.k[k].k);
        }
    } else return;
    if (e.set_items && g->idx == 1) { memcpy(g->my_items, e.items, sizeof e.items); g->sent_items = 1; }
    guest_edit(g, &e);
}

static void deliver(void)
{
    int i;
    for (i = 0; i < nQ; i++) {
        Msg *m = &Q[i];
        P *g; uint64_t as;
        if (!m->p || m->at > T) continue;
        g = &G[gi(m->to)];
        if (relay_incoming(&g->relay, m->from, m->p, m->n, &as) && as == g->partner) {
            uint32_t rn; uint8_t *rp = relay_replacement(&g->relay, &rn);
            if (rp) { relay_handle(&g->relay, rp, rn, g->idx ? guest_handle : host_handle, g); free(rp); }
            else relay_handle(&g->relay, m->p, m->n, g->idx ? guest_handle : host_handle, g);
        }
        free(m->p); m->p = NULL;
    }
    { int w = 0; for (i = 0; i < nQ; i++) if (Q[i].p) Q[w++] = Q[i]; nQ = w; }
}

static int run(int players, unsigned seed, int fix, int quiet)
{
    int i, ok = 1, steps;
    static const char *nm[4] = { "host", "alpha", "bravo2", "fourth" };
    for (i = 0; i < nQ; i++) free(Q[i].p);
    nQ = 0; T = 0; rng = seed; NP = players; ccount = 0; ever.n = 0;
    memset(last_at, 0, sizeof last_at);
    for (i = 0; i < MAXP; i++) removed_by_owner[i].n = 0;
    for (i = 0; i < NP; i++) {
        RelayEnv env; P *g = &G[i];
        memset(g, 0, sizeof *g);
        g->idx = i; g->sid = 7000 + i;
        memset(&env, 0, sizeof env);
        env.u = g; env.send = env_send; env.now_ms = env_now; env.log = env_log; env.session_up = env_up;
        env.am_host = env_host; env.partner = env_partner; env.lockstep_running = env_running;
        env.loadout_sp = env_sp;
        relay_init(&g->relay, &env);
        g->relay.plan_fix = fix;
        if (no_personal) g->relay.personal_loadouts = g->relay.lock_loadout = 0;
        g->partner = i == 0 ? G[1].sid : 7000;
    }
    G[0].partner = 7001; G[0].money = INITIAL;
    /* lobby: hellos and joins */
    for (i = 0; i < NP; i++) {
        uint8_t h[40]; uint32_t L = (uint32_t)strlen(nm[i]);
        uint8_t base[17] = { K_HELLO, 13, 0, 0, 0, 9, 9, 9, 9, 1, 2, 3, 4, 0, 0, 0, 0 };
        memcpy(h, base, 17); wr32(h + 13, L); memcpy(h + 17, nm[i], L);
        if (i == 0) game_send(&G[0], h, 17 + L);
        else { if (i >= 2) relay_session_request(&G[0].relay, G[i].sid, 1); net_send(G[i].sid, 7000, h, 17 + L); }
        for (steps = 0; steps < 40; steps++) { deliver(); relay_tick(&G[0].relay); T += 16; }
    }
    host_send_plan(&G[0]);
    if (quiet == 2) { for (steps = 0; steps < 60; steps++) { deliver(); relay_tick(&G[0].relay); T += 16; } return 1; }
    for (steps = 0; steps < 3000; steps++) {
        for (i = 1; i < NP; i++) if (rnd() % 100 < 6) guest_act(&G[i]);
        deliver(); relay_tick(&G[0].relay); T += 16;
    }
    for (steps = 0; steps < 400; steps++) { deliver(); T += 16; }   /* drain */
    if (verbose) {
        int gg, k, bad = 0;
        for (gg = 1; gg < NP; gg++) {
            GuestPlan *gp = &G[0].relay.gp[gg - 1];
            for (k = 0; k < gp->nhist; k++) {
                float tr = truth[gg][gp->hist[k].own], d = gp->hist[k].delta;
                if ((d - tr) > 0.5f || (tr - d) > 0.5f) { if (bad++ < 8) printf("  p%d edit %u: relay thought %.0f, really %.0f\n", gg + 1, gp->hist[k].own, d, tr); }
            }
        }
        printf("  %d wrong spends\n", bad);
    }
    {
        float spent[MAXP] = { 0 }, held = 0, share = INITIAL / (float)(NP - 1);
        int k, conv = 1, stolen = 0, overspent = 0, loadout = 1;
        for (k = 0; k < G[0].g.n; k++) {
            int c, own = -1;
            for (c = 0; c < ccount; c++) if (!strcmp(creator[c], G[0].g.k[k].k)) own = cowner[c];
            held += price_of(G[0].g.k[k].k);
            if (own >= 0) spent[own] += price_of(G[0].g.k[k].k);
        }
        for (i = 1; i < NP; i++) {
            float m; Set s; int it[NITEM], j;
            guest_view(&G[i], &m, &s, it);
            if (m < G[0].money - 0.01f || m > G[0].money + 0.01f || s.n != G[0].g.n || memcmp(it, G[0].items, sizeof it)) conv = 0;
            for (j = 0; j < s.n; j++) if (set_has(&G[0].g, s.k[j].k) < 0) conv = 0;
            if (NP >= 3 && spent[i] > share + 0.5f) overspent++;
        }
        for (k = 0; k < ccount; k++) {             /* a thing the host had, its creator never refunded, must still be there */
            if (set_has(&ever, creator[k]) < 0) continue;
            if (set_has(&removed_by_owner[cowner[k]], creator[k]) >= 0) continue;
            if (set_has(&G[0].g, creator[k]) < 0) stolen++;
        }
        if (NP >= 3 && fix) {                      /* levels add up: the loadout is what each guest bought */
            int it2, nd = 0;
            for (it2 = 0; it2 < NITEM; it2++) {
                int sum = 0, j;
                for (j = 0; j < RELAY_MAX_GUESTS; j++) {
                    LvRec *v = NULL; int q;
                    for (q = 0; q < G[0].relay.nlvr; q++) if (G[0].relay.lvr[q].id == G[0].relay.peers[j].id && G[0].relay.peers[j].active) v = &G[0].relay.lvr[q];
                    if (v) sum += v->lv[it2];
                }
                if (sum != G[0].items[it2]) loadout = 0;
                nd += G[0].items[it2] > 0;
            }
            if (nd > 7) loadout = 0;
        }
        {
            float diff = G[0].money + held - INITIAL;
            int money_ok = diff > -0.5f && diff < 0.5f;
            ok = money_ok && conv && (NP < 3 || (!stolen && !overspent && loadout));
            if (!quiet || !ok)
                printf("%d players seed %-3u fix %d: money %s (%.0f + %.0f held vs %.0f), screens %s, refunds of others' things %d, over share %d, loadout %s, refused %lu  %s\n",
                       players, seed, fix, money_ok ? "kept" : "LOST/MADE", G[0].money, held, INITIAL, conv ? "agree" : "DIFFER",
                       stolen, overspent, loadout ? "adds up" : "WRONG", G[0].relay.refused_edits, ok ? "OK" : "FAIL");
        }
    }
    return ok;
}

/* ---------------- scripted personal loadouts */
static void settle(void) { int k; for (k = 0; k < 60; k++) { deliver(); relay_tick(&G[0].relay); T += 16; } }

static void set_item(int gidx, int item, int lv)
{
    static Edit e;
    float money; Set s; int items[NITEM];
    guest_view(&G[gidx], &money, &s, items);
    memset(&e, 0, sizeof e);
    e.set_items = 1; memcpy(e.items, items, sizeof items); e.items[item] = lv;
    guest_edit(&G[gidx], &e);
}

static int lv_of(int gidx, int item)
{
    int q;
    for (q = 0; q < G[0].relay.nlvr; q++) if (G[0].relay.lvr[q].id == G[gidx].sid) return G[0].relay.lvr[q].lv[item];
    return 0;
}

static int check(const char *what, int cond)
{
    printf("  %-62s %s\n", what, cond ? "OK" : "FAIL");
    return !cond;
}

static int script(void)
{
    int bad = 0, k, it[NITEM];
    float m; Set s;
    printf("personal loadouts, step by step (3 players):\n");
    SP_TOTAL = -1;
    run(3, 99, 1, 2);                              /* lobby only (see quiet == 2) */
    set_item(1, 0, 2); settle();
    bad += check("p2 buys airstrike 2: loadout 2, p2 owns 2", G[0].items[0] == 2 && lv_of(1, 0) == 2);
    set_item(2, 0, 3); settle();
    bad += check("p3 adds one: loadout 3, p3 owns 1", G[0].items[0] == 3 && lv_of(2, 0) == 1 && lv_of(1, 0) == 2);
    set_item(2, 0, 0); settle();
    bad += check("p3 can't take p2's levels away (refused)", G[0].items[0] == 3 && lv_of(1, 0) == 2 && lv_of(2, 0) == 1);
    guest_view(&G[2], &m, &s, it);
    bad += check("  and p3's screen shows 3 again", it[0] == 3);
    set_item(2, 0, 2); settle();
    bad += check("p3 removes its own level: loadout 2, p3 owns 0", G[0].items[0] == 2 && lv_of(2, 0) == 0 && lv_of(1, 0) == 2);
    set_item(1, 5, 1); set_item(2, 5, 1); settle();
    bad += check("both add call to arms at once: levels add up to 2", G[0].items[5] == 2 && lv_of(1, 5) == 1 && lv_of(2, 5) == 1);
    for (k = 1; k <= 5; k++) { set_item(1, k == 5 ? 6 : k, 1 + (k == 1)); settle(); }
    { int nd = 0; for (k = 0; k < NITEM; k++) nd += G[0].items[k] > 0;
      bad += check("p2 fills the bar: 7 different abilities", nd == 7); }
    set_item(2, 12, 1); settle();
    bad += check("p3's 8th ability is refused (first come, first served)", G[0].items[12] == 0);
    set_item(2, 1, 1 + G[0].items[1]); settle();
    bad += check("p3 can still add levels to one already on the bar", lv_of(2, 1) == 1);
    for (k = 1; k < NP; k++) {
        int j; guest_view(&G[k], &m, &s, it);
        for (j = 0; j < NITEM; j++) if (it[j] != G[0].items[j]) break;
        bad += check(k == 1 ? "p2's screen shows the whole loadout" : "p3's screen shows the whole loadout", j == NITEM);
    }
    /* skill points: 20 for the guests, so 10 each; costs 1,2,3,1,2,3... */
    run(3, 98, 1, 2);
    SP_TOTAL = 20;
    set_item(1, 2, 3); settle();                   /* helicopter costs 3: 9 */
    bad += check("SP: p2 spends 9 of a 10 share", G[0].items[2] == 3);
    set_item(1, 0, 2); settle();                   /* airstrike costs 1: 11 */
    bad += check("SP: p2 going to 11 is refused", G[0].items[0] == 0);
    set_item(2, 2, 6); settle();                   /* p3 adds 3 helicopter levels: 9 */
    bad += check("SP: p3 still has its own 10", G[0].items[2] == 6 && lv_of(2, 2) == 3);
    SP_TOTAL = -1;
    return bad;
}

int main(int argc, char **argv)
{
    int fails = 0, ctl_broke = 0; unsigned s;
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    if (verbose) { run(3, 20, 1, 0); return 0; }
    for (s = 1; s <= 20; s++) {
        fails += !run(2, s, 1, s > 2);
        fails += !run(3, s, 1, s > 2);
        fails += !run(4, s, 1, s > 2);
    }
    for (s = 1; s <= 5; s++) ctl_broke += !run(3, s, 0, 0);
    printf("control without the fix: %d of 5 runs broke%s\n", ctl_broke, ctl_broke ? " (as it should)" : " - TEST IS BLIND");
    if (!ctl_broke) fails++;
    no_personal = 1; ctl_broke = 0;
    for (s = 1; s <= 5; s++) ctl_broke += !run(3, s, 1, 1);
    no_personal = 0;
    printf("control without personal loadouts: %d of 5 runs broke%s\n", ctl_broke, ctl_broke ? " (as it should)" : " - TEST IS BLIND");
    if (!ctl_broke) fails++;
    fails += script();
    printf(fails ? "%d FAILED\n" : "ALL OK\n", fails);
    return fails != 0;
}
