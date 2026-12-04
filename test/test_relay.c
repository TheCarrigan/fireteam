/*
 * Linux simulation of 2-4 Zombies Aren't Real lockstep peers talking through
 * Fireteam's relay. The game model follows the lockstep behaviour we observed:
 *   stamp:     tick = max(now + delay, my_seal + 1); side = my lockstep side; seq = local_seq++
 *   remote:    accepted only if tick > their_seal and seq == remote_seq (else desync flag)
 *              and filed under side (lockstep_side == 0)
 *   seal:      my_seal = now + delay when it grows; Seal(my_seal, now); receiver keeps the max
 *   stepping:  up to min(my_seal, their_seal); a tick runs its commands sorted by (side, seq)
 *   hash:      every 30 ticks each side sends Hash(tick, world) and compares
 * Network: Steam reliable messages, ordered per pair, random delay.
 */
#include "../src/relay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define MAXP 4
#define MAXQ 200000
#define MAXCMD 20000
#define HASHES 4096

typedef struct { uint64_t tick; uint8_t side; uint32_t seq; uint8_t data[30]; uint32_t len; } Cmd;

typedef struct Game {
    int idx;
    uint64_t sid, partner;
    uint8_t my_side, lockstep_side, desync;
    uint32_t remote_seq, local_seq;
    int running, connected, alive;
    uint64_t tick, my_seal, their_seal[2];
    int delay;
    Cmd q[MAXCMD]; int nq;
    uint64_t world;
    int menu_offs;
    int tags[5];             /* pings tagged per sender role */
    uint64_t own_hash[HASHES], their_hash[HASHES];
    int hash_mismatch;
    unsigned long executed, issued, pings_sent;
    float stock1[CH_STOCK], pending[CH_STOCK];   /* side 1's battle stock; this game's waiting counts */
    int air_used, stock_neg;
    char shown[40];          /* partner name the game would display */
    Relay relay;
} Game;

typedef struct { uint64_t from, to, at; uint32_t n; uint8_t *p; } Msg;

static Game G[MAXP];
static int NP;
static Msg Q[MAXQ]; static int nQ;
static uint64_t T;                  /* ms */
static uint64_t last_at[MAXP][MAXP];
static unsigned rng = 12345;
static int max_lat = 120;
static int verbose;
static int break_offsets;            /* negative control */

static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return (rng >> 8) & 0xffffff; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static int gi(uint64_t sid) { int i; for (i = 0; i < NP; i++) if (G[i].sid == sid) return i; return -1; }

static void net_send(uint64_t from, uint64_t to, const uint8_t *p, uint32_t n)
{
    int a = gi(from), b = gi(to);
    uint64_t at;
    if (a < 0 || b < 0 || nQ >= MAXQ) { fprintf(stderr, "net overflow\n"); exit(2); }
    at = T + 5 + rnd() % (unsigned)max_lat;
    if (at < last_at[a][b]) at = last_at[a][b];      /* per-pair ordering */
    last_at[a][b] = at;
    Q[nQ].from = from; Q[nQ].to = to; Q[nQ].at = at; Q[nQ].n = n;
    Q[nQ].p = malloc(n); memcpy(Q[nQ].p, p, n);
    nQ++;
}

/* ---------------- env for the relay */
static void env_send(void *u, uint64_t to, const uint8_t *p, uint32_t n) { net_send(((Game *)u)->sid, to, p, n); }
static uint64_t env_now(void *u) { (void)u; return T; }
static void env_log(void *u, const char *m) { if (verbose) printf("  [p%d %6llu] %s\n", ((Game *)u)->idx + 1, (unsigned long long)T, m); }
static int env_up(void *u) { return ((Game *)u)->connected; }
static int env_host(void *u) { return ((Game *)u)->my_side == 0; }
static uint64_t env_partner(void *u) { return ((Game *)u)->partner; }
static int env_running(void *u) { return ((Game *)u)->running; }
static void env_set_partner(void *u, uint64_t id) { ((Game *)u)->partner = id; }
static void env_tag_ping(void *u, int role) { if (role >= 0 && role < 5) ((Game *)u)->tags[role]++; }

/* ---------------- the game */
static void game_send(Game *g, const uint8_t *p, uint32_t n)
{
    if (!g->connected) return;
    if (g->my_side == 0 && relay_outgoing(&g->relay, g->partner, p, n)) return;
    net_send(g->sid, g->partner, p, n);
}

static void lockstep_reset(Game *g)
{
    g->tick = g->my_seal = g->their_seal[0] = g->their_seal[1] = 0;
    g->remote_seq = g->local_seq = 0;
    g->nq = 0; g->desync = 0;
    g->lockstep_side = g->my_side;
    g->world = 0x9E3779B97F4A7C15ull;
    memset(g->stock1, 0, sizeof g->stock1);
    memset(g->pending, 0, sizeof g->pending);
    g->stock1[8] = 12;                    /* 12 airstrikes for the guests' side */
    memset(g->own_hash, 0, sizeof g->own_hash);
    memset(g->their_hash, 0, sizeof g->their_hash);
    g->running = 1;
}

static void game_handle(void *c, const uint8_t *p, size_t n)
{
    Game *g = c;
    switch (p[0]) {
    case K_SEAL:
        if (n >= 17) {
            uint64_t a = rd64(p + 1), b = rd64(p + 9);
            if (a > g->their_seal[0]) g->their_seal[0] = a;
            if (b > g->their_seal[1]) g->their_seal[1] = b;
        }
        break;
    case K_CMD:
        if (n >= 17 && g->running) {
            uint64_t t = rd64(p + 1); uint32_t s = rd32(p + 9), len = rd32(p + 13);
            if (g->their_seal[0] < t && s == g->remote_seq && g->nq < MAXCMD) {
                Cmd *c2 = &g->q[g->nq++];
                g->remote_seq = s + 1;
                c2->tick = t; c2->side = g->lockstep_side == 0; c2->seq = s;
                c2->len = len > 30 ? 30 : len;
                memcpy(c2->data, p + 17, c2->len);
            } else {
                g->desync = 1;
                if (verbose) printf("  p%d REFUSED cmd tick %llu seq %u (their_seal %llu, expect %u)\n", g->idx + 1,
                                    (unsigned long long)t, s, (unsigned long long)g->their_seal[0], g->remote_seq);
            }
        }
        break;
    case K_HASH:
        if (n >= 17 && g->running) {
            uint64_t t = rd64(p + 1), h = rd64(p + 9);
            g->their_hash[(t / 30) % HASHES] = h;
            if (g->own_hash[(t / 30) % HASHES] && g->own_hash[(t / 30) % HASHES] != h) g->hash_mismatch++;
        }
        break;
    case K_START:
        if (g->my_side == 1) lockstep_reset(g);
        break;
    case K_MENU_OFF:
        g->menu_offs++;
        break;
    case K_MARK:
        break;
    case K_PING: {
        uint8_t m[9]; memcpy(m, p, n < 9 ? n : 9); m[0] = K_PONG; game_send(g, m, 9);
        break;
    }
    case K_BYE:
        if (g->my_side == 1) { g->running = 0; g->connected = 0; }
        break;
    default:
        break;
    }
}

static int cmd_cmp(const void *a, const void *b)
{
    const Cmd *x = a, *y = b;
    if (x->tick != y->tick) return x->tick < y->tick ? -1 : 1;
    if (x->side != y->side) return x->side < y->side ? -1 : 1;     /* the game's comparator */
    return x->seq < y->seq ? -1 : (x->seq > y->seq);
}

static void game_frame(Game *g)
{
    int i;
    /* receive */
    for (i = 0; i < nQ; i++) {
        Msg *m = &Q[i];
        uint64_t as;
        if (!m->p || m->to != g->sid || m->at > T) continue;
        if (g->alive) {
            if (relay_incoming(&g->relay, m->from, m->p, m->n, &as) && as == g->partner && g->connected)
                relay_handle(&g->relay, m->p, m->n, game_handle, g);
        }
        free(m->p); m->p = NULL;
    }
    if (!g->alive) return;
    if (g->my_side == 0) relay_tick(&g->relay);
    else relay_frame(&g->relay);
    { const char *l = relay_take_label(&g->relay); if (l) snprintf(g->shown, sizeof g->shown, "%s", l); }
    if (!g->running) return;
    /* cursor: x = player number, y = frame time */
    if (rnd() % 100 < 20) {
        uint8_t m[10]; float x = (float)(g->idx + 1), y = (float)T;
        m[0] = K_CURSOR; m[1] = 1; memcpy(m + 2, &x, 4); memcpy(m + 6, &y, 4);
        game_send(g, m, 10);
    }
    if (rnd() % 1000 < 4) {                     /* a ping */
        uint8_t m[9] = { K_MARK, 1, 2, 3, 4, 5, 6, 7, 8 };
        game_send(g, m, 9);
        g->pings_sent++;
    }
    /* local command (not while catching up after a rejoin) */
    if (rnd() % 100 < 35 && !relay_catching_up(&g->relay, g->my_seal)) {
        uint8_t m[17 + 30], d[30];
        uint32_t len = 9;
        Cmd *c;
        uint64_t t;
        int air = g->my_side == 1 && rnd() % 100 < 8;   /* a guest presses airstrike */
        memset(d, 0, sizeof d);
        if (air) {
            len = 0x1e; d[0] = 0; d[1] = 1;
            if (g->stock1[8] - g->pending[8] < 1) air = -1;           /* the button shows none */
        } else {
            d[0] = (uint8_t)(g->idx + 1);
            for (i = 1; i < 9; i++) d[i] = (uint8_t)rnd();
        }
        if (!break_offsets) relay_before_stamp(&g->relay);
        if (air >= 0 && (!air || relay_cmd_allowed(&g->relay, d, len))) {
            t = g->tick + g->delay;
            if (t < g->my_seal + 1) t = g->my_seal + 1;
            c = &g->q[g->nq++];
            c->tick = t; c->side = g->lockstep_side; c->seq = g->local_seq++;
            memcpy(c->data, d, len); c->len = len;
            m[0] = K_CMD; wr64(m + 1, t); wr32(m + 9, c->seq); wr32(m + 13, len); memcpy(m + 17, d, len);
            game_send(g, m, 17 + len);
            if (air) { relay_cmd_stamped(&g->relay, t, c->seq, d, len); g->pending[8] += 1; g->air_used++; }
            g->issued++;
        }
    }
    /* seal */
    if (g->my_seal < g->tick + g->delay) {
        uint8_t m[17];
        g->my_seal = g->tick + g->delay;
        m[0] = K_SEAL; wr64(m + 1, g->my_seal); wr64(m + 9, g->tick);
        game_send(g, m, 17);
    }
    /* step: 1 tick a frame, up to 12 when far behind (catching up) */
    {
    int lim_steps = (g->their_seal[0] > g->tick + 40) ? 12 : 1;
    for (i = 0; i < lim_steps; i++) {
        uint64_t lim = g->my_seal < g->their_seal[0] ? g->my_seal : g->their_seal[0];
        int k, w = 0;
        Cmd run[256]; int nrun = 0;
        if (g->tick >= lim) break;
        g->tick++;
        for (k = 0; k < g->nq; k++) {
            if (g->q[k].tick == g->tick && nrun < 256) run[nrun++] = g->q[k];
            else g->q[w++] = g->q[k];
        }
        g->nq = w;
        qsort(run, nrun, sizeof(Cmd), cmd_cmp);
        for (k = 0; k < nrun; k++) {
            int b;
            g->world ^= run[k].side; g->world *= 0x100000001b3ull;
            for (b = 0; b < (int)run[k].len; b++) { g->world ^= run[k].data[b]; g->world *= 0x100000001b3ull; }
            if (run[k].side == 1 && run[k].len >= 0x1e && run[k].data[0] == 0 && run[k].data[1] == 1) {
                g->stock1[8] -= 1;               /* side 1's airstrike */
                if (g->stock1[8] < 0) g->stock_neg = 1;
                if (g->my_side == 1) { g->pending[8] -= 1; if (g->pending[8] < 0) g->pending[8] = 0; }
                g->world ^= 0xA1; g->world *= 0x100000001b3ull;
            }
            g->executed++;
        }
        if (g->tick % 30 == 0) {
            uint8_t m[17];
            uint64_t slot = (g->tick / 30) % HASHES;
            g->own_hash[slot] = g->world;
            if (g->their_hash[slot] && g->their_hash[slot] != g->world) g->hash_mismatch++;
            m[0] = K_HASH; wr64(m + 1, g->tick); wr64(m + 9, g->world);
            game_send(g, m, 17);
        }
    }
    }
}

static void compact_queue(void)
{
    int i, w = 0;
    for (i = 0; i < nQ; i++) if (Q[i].p) Q[w++] = Q[i];
    nQ = w;
}

/* ---------------- a run */
typedef struct { int players; int drop_at_tick; int drop_who; int ticks; int lat; unsigned seed; int broken; int rejoin_at_tick; } Scenario;

static int run(const Scenario *s, const char *name)
{
    int i, ok = 1, extra_drop_done = 0;
    uint64_t drop_tick = 0, rejoin_tick = 0;
    static const char *nm[4] = { "HostName", "guest2two", "guest3three", "fourth" };
    uint8_t hellos[4][40];
    uint32_t hlen[4];
    memset(G, 0, sizeof G); memset(last_at, 0, sizeof last_at);
    for (i = 0; i < nQ; i++) free(Q[i].p);
    nQ = 0; T = 0; rng = s->seed; max_lat = s->lat; NP = s->players; break_offsets = s->broken;

    for (i = 0; i < NP; i++) {
        RelayEnv env = { 0 };
        Game *g = &G[i];
        g->idx = i; g->sid = 76561198000000000ull + 101 * (i + 1); g->alive = 1;
        g->my_side = i == 0 ? 0 : 1;
        g->delay = 6 + (int)(rnd() % 5);
        env.u = g; env.send = env_send; env.now_ms = env_now; env.log = env_log;
        env.session_up = env_up; env.am_host = env_host; env.partner = env_partner; env.lockstep_running = env_running;
        env.lockstep_side = &g->lockstep_side; env.remote_seq = &g->remote_seq; env.local_seq = &g->local_seq;
        env.my_side = &g->my_side; env.desync_flag = &g->desync;
        env.set_partner = env_set_partner; env.tag_ping = env_tag_ping;
        if (g->my_side == 1) { env.stock = g->stock1; env.pending = g->pending; env.tick = &g->tick; }
        relay_init(&g->relay, &env);
        { uint8_t h[17] = { K_HELLO, 13, 0, 0, 0, 0xEF, 0xBE, 0xAD, 0xDE, 1, 2, 3, 4, 0, 0, 0, 0 };
          uint32_t L = (uint32_t)strlen(nm[i]);
          memcpy(hellos[i], h, 17); wr32(hellos[i] + 13, L); memcpy(hellos[i] + 17, nm[i], L); hlen[i] = 17 + L; }
    }
    /* lobby: player 2 is the game's partner, the rest join through the relay */
    G[0].partner = G[1].sid; G[0].connected = 1;
    for (i = 1; i < NP; i++) { G[i].partner = G[0].sid; G[i].connected = 1; }
    net_send(G[1].sid, G[0].sid, hellos[1], hlen[1]);
    game_send(&G[0], hellos[0], hlen[0]);            /* host's own Hello -> relay sees the session */
    for (; T < 400; T += 16) for (i = 0; i < NP; i++) game_frame(&G[i]);
    for (i = 2; i < NP; i++) {
        if (!relay_session_request(&G[0].relay, G[i].sid, 1)) { printf("  join refused\n"); ok = 0; }
        net_send(G[i].sid, G[0].sid, hellos[i], hlen[i]);
    }
    for (; T < 1500; T += 16) { for (i = 0; i < NP; i++) game_frame(&G[i]); compact_queue(); }
    if (relay_guest_count(&G[0].relay) != NP - 1) { printf("  only %d guests joined\n", relay_guest_count(&G[0].relay)); ok = 0; }
    for (i = 2; i < NP; i++) if (G[i].relay.role != i) { printf("  player %d has role %d\n", i + 1, G[i].relay.role); ok = 0; }
    for (i = 0; i < NP; i++) {
        int k, want_any = NP >= 3;
        if (verbose) printf("  p%d shows partner \"%s\"\n", i + 1, G[i].shown);
        for (k = 0; k < NP; k++) {
            int has = strstr(G[i].shown, nm[k]) != NULL;
            const char *plus = strstr(G[i].shown, " +");
            if (plus) {                       /* compact form for the menu: "first +N" */
                if (want_any && atoi(plus + 2) != NP - 2) { printf("  p%d's label count wrong: \"%s\"\n", i + 1, G[i].shown); ok = 0; }
                continue;
            }
            if (want_any && k != i && !has) { printf("  p%d's label lacks %s: \"%s\"\n", i + 1, nm[k], G[i].shown); ok = 0; }
            if (k == i && has) { printf("  p%d's label has its own name\n", i + 1); ok = 0; }
        }
        if (!want_any && G[i].shown[0]) { printf("  2-player game changed a label\n"); ok = 0; }
    }
    if (s->broken) for (i = 2; i < NP; i++) G[i].relay.role = 1;
    { uint8_t st[13] = { K_START }; lockstep_reset(&G[0]); game_send(&G[0], st, 13); }

    while (G[0].tick < (uint64_t)s->ticks && T < 3600000) {
        for (i = 0; i < NP; i++) if (rnd() % 100 < 90) game_frame(&G[i]);   /* uneven frame rates */
        T += 16;
        if (s->drop_at_tick && !extra_drop_done && G[0].tick >= (uint64_t)s->drop_at_tick) {
            uint8_t bye[1] = { K_BYE };
            Game *d = &G[s->drop_who];
            net_send(d->sid, G[0].sid, bye, 1);
            d->running = 0; d->alive = 0; extra_drop_done = 1;
            drop_tick = G[0].tick;
        }
        if (s->rejoin_at_tick && extra_drop_done == 1 && G[0].tick >= (uint64_t)s->rejoin_at_tick) {
            Game *d = &G[s->drop_who];        /* comes back: fresh game, joins the running battle */
            RelayEnv env2 = d->relay.env;
            d->alive = 1; d->running = 0; d->connected = 1; d->desync = 0; d->hash_mismatch = 0;
            memset(d->own_hash, 0, sizeof d->own_hash); memset(d->their_hash, 0, sizeof d->their_hash);
            relay_init(&d->relay, &env2);
            if (!relay_session_request(&G[0].relay, d->sid, 1)) { printf("  rejoin refused\n"); ok = 0; }
            net_send(d->sid, G[0].sid, hellos[s->drop_who], hlen[s->drop_who]);
            extra_drop_done = 2; rejoin_tick = G[0].tick;
        }
        if ((T / 16) % 64 == 0) compact_queue();
    }
    /* compare every checkpoint the peers share */
    {
        int checks = 0, bad = 0, a, b;
        for (a = 0; a < NP; a++) for (b = a + 1; b < NP; b++) {
            int k;
            for (k = 1; k < HASHES; k++) {
                if (!G[a].own_hash[k] || !G[b].own_hash[k]) continue;
                checks++;
                if (G[a].own_hash[k] != G[b].own_hash[k]) bad++;
            }
        }
        if (s->drop_at_tick && s->drop_who == 1 && NP >= 3) {   /* player 2 left: player 3 must have taken over */
            if (G[0].partner != G[2].sid) { printf("  host's partner is not player 3 after player 2 left\n"); ok = 0; }
            if (G[0].tick < (uint64_t)s->ticks) { printf("  game stopped after player 2 left\n"); ok = 0; }
        }
        if (s->rejoin_at_tick) {
            Game *d = &G[s->drop_who];
            printf("  rejoined at tick %llu (left at %llu); rejoiner reached %llu, host %llu, catching up: %d\n",
                   (unsigned long long)rejoin_tick, (unsigned long long)drop_tick, (unsigned long long)d->tick,
                   (unsigned long long)G[0].tick, relay_catching_up(&d->relay, d->my_seal));
            if (d->tick + 100 < G[0].tick || relay_catching_up(&d->relay, d->my_seal)) { printf("  rejoiner never caught up\n"); ok = 0; }
        }
        if (!s->broken && !s->drop_at_tick && NP >= 3) {          /* every ping tagged with its sender */
            int k;
            for (k = 1; k < NP; k++) if (G[k].pings_sent && G[0].tags[k] < 1) { printf("  host never tagged player %d's pings\n", k + 1); ok = 0; }
            if (G[2].pings_sent && G[1].tags[2] < 1) { printf("  player 2 never tagged player 3's pings\n"); ok = 0; }
        }
        {                                     /* the guests' airstrikes: nobody past their share */
            int tot = 0, k;
            for (k = 1; k < NP; k++) tot += G[k].air_used;
            for (k = 0; k < NP; k++) if (G[k].stock_neg) { printf("  p%d's side-1 stock went below 0\n", k + 1); ok = 0; }
            if (tot > 12) { printf("  guests used %d airstrikes of 12\n", tot); ok = 0; }
            if (NP >= 3 && !s->drop_at_tick && !s->broken) {
                for (k = 1; k < NP; k++) {
                    uint32_t share[CH_ROLES];
                    ch_split(&G[k].relay.ch, 8, G[k].stock1[8], share);
                    if (G[k].air_used > (int)share[k] || !G[k].relay.ch.have) {
                        printf("  p%d used %d airstrikes, share %u%s\n", k + 1, G[k].air_used, share[k], G[k].relay.ch.have ? "" : " (no level table)"); ok = 0; }
                }
                if (verbose) printf("  airstrikes used:%s %d %d %d\n", "", G[1].air_used, G[2].air_used, NP > 3 ? G[3].air_used : 0);
            }
        }
        printf("%-44s ticks:", name);
        for (i = 0; i < NP; i++) printf(" %llu", (unsigned long long)G[i].tick);
        printf("  cmds:");
        for (i = 0; i < NP; i++) printf(" %lu", G[i].executed);
        printf("  checkpoints %d, differ %d", checks, bad);
        if (NP >= 3) { int k; printf("  airstrikes"); for (k = 1; k < NP; k++) printf(" %d", G[k].air_used); }
        for (i = 0; i < NP; i++) {
            if (G[i].desync) printf("  p%d-refused", i + 1);
            if (G[i].hash_mismatch) printf("  p%d-hash-mismatch", i + 1);
        }
        printf("  relay hash checks %lu bad %lu\n", G[0].relay.hash_checks, G[0].relay.hash_bad);
        if (G[0].tick < (uint64_t)s->ticks) ok = 0;
        if (bad || checks < 10) ok = 0;
        for (i = 0; i < NP; i++) if (G[i].desync || G[i].hash_mismatch) ok = 0;
        if (G[0].relay.hash_bad) ok = 0;
        for (i = 0; i < NP && s->drop_at_tick == 0; i++) {
            RelayCursorOut co[RELAY_MAX_GUESTS]; int nc = relay_extra_cursors(&G[i].relay, co), k, want = NP - 2;
            if (nc != want) { printf("  p%d draws %d extra cursors, wants %d\n", i + 1, nc, want); ok = 0; }
            for (k = 0; k < nc; k++) {
                int who = (int)co[k].x - 1;   /* x carries the owner's number */
                if (who < 0 || who >= NP || who == i || strcmp(co[k].name, nm[who]) != 0) {
                    printf("  p%d: cursor %d labelled %s belongs to p%d\n", i + 1, k, co[k].name, who + 1); ok = 0; }
                if (who == (i == 0 ? 1 : 0)) { printf("  p%d draws its native partner twice\n", i + 1); ok = 0; }
            }
            if (verbose) printf("  p%d: native partner \"%s\", %d extra cursors\n", i + 1, relay_partner_name(&G[i].relay), nc);
        }
        if (s->drop_at_tick && NP == 3 && !s->rejoin_at_tick) {
            int stay = s->drop_who == 1 ? 2 : 1;           /* the guest who's still there */
            for (i = 0; i < 3; i++) game_frame(&G[i]);
            if (G[0].menu_offs < 1 || G[stay].menu_offs < 1) { printf("  leaver's menu pause not cleared (host %d, p%d %d)\n", G[0].menu_offs, stay + 1, G[stay].menu_offs); ok = 0; }
            if (strcmp(G[0].shown, nm[stay]) != 0) { printf("  host label not restored: \"%s\"\n", G[0].shown); ok = 0; }
        }
    }
    return ok;
}

int main(int argc, char **argv)
{
    int fails = 0, r;
    unsigned seed;
    verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    for (seed = 1; seed <= 5; seed++) {
        Scenario s2 = { 2, 0, 0, 3000, 120, seed, 0 };
        Scenario s3 = { 3, 0, 0, 3000, 120, seed, 0 };
        Scenario s4 = { 4, 0, 0, 3000, 200, seed, 0 };
        Scenario sd = { 3, 1200, 2, 3000, 120, seed, 0 };
        Scenario sd4 = { 4, 900, 3, 3000, 150, seed, 0 };
        Scenario sp2 = { 3, 1000, 1, 3000, 120, seed, 0 };
        Scenario sp24 = { 4, 800, 1, 3000, 150, seed, 0 };
        Scenario srj = { 3, 900, 2, 4500, 120, seed, 0, 1800 };
        Scenario srj4 = { 4, 700, 3, 4500, 150, seed, 0, 1500 };
        char nm[64];
        snprintf(nm, sizeof nm, "seed %u: 2 players (plain)", seed);   fails += !(r = run(&s2, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 3 players", seed);           fails += !(r = run(&s3, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 4 players, 200 ms lag", seed); fails += !(r = run(&s4, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 3 players, p3 leaves", seed); fails += !(r = run(&sd, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 4 players, p4 leaves", seed); fails += !(r = run(&sd4, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 3 players, p2 leaves, p3 takes over", seed); fails += !(r = run(&sp2, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 4 players, p2 leaves, p3 takes over", seed); fails += !(r = run(&sp24, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 3 players, p3 leaves and rejoins", seed); fails += !(r = run(&srj, nm)); if (!r) printf("  FAIL\n");
        snprintf(nm, sizeof nm, "seed %u: 4 players, p4 leaves and rejoins", seed); fails += !(r = run(&srj4, nm)); if (!r) printf("  FAIL\n");
    }
    {
        Scenario sb = { 3, 0, 0, 3000, 120, 7, 1 };
        r = run(&sb, "control: 3 players WITHOUT number offsets");
        printf("  control %s (it should break)\n", r ? "did NOT break - test is blind" : "broke as expected");
        if (r) fails++;
    }
    printf(fails ? "\n%d FAILED\n" : "\nALL OK\n", fails);
    return fails != 0;
}
