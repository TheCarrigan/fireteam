/* Fireteam relay: map downloads shared between guests, and ownership saved
 * across sessions. Direct calls into the relay with a tiny message queue.
 *   Map: the host game sends a map in parts, a few ahead of the acks. Player 2
 *   asks first, player 3 asks halfway through, player 4 after it's done. All
 *   must get the whole map, and the host game must only ever see acks that
 *   move forward.
 *   Owners: guests place things, a battle starts (snapshot), the store is
 *   written out; a new session loads it with the plan giving everything to
 *   the host, and the relay must hand back exactly the present guests' things
 *   (absent owners' things: left with the host, or split). */
#include "../src/relay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NG 3
static uint64_t HOST = 1000, GID[NG] = { 1001, 1002, 1003 };
typedef struct { uint64_t to; uint32_t n; uint8_t p[140000]; } QMsg;
static QMsg *Q; static int nq;
static Relay R;
static int running;
static int fails;

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void env_send(void *u, uint64_t to, const uint8_t *p, uint32_t n) { (void)u; if (nq < 4000 && n <= sizeof Q[0].p) { Q[nq].to = to; Q[nq].n = n; memcpy(Q[nq].p, p, n); nq++; } }
static uint64_t env_now(void *u) { (void)u; return 0; }
static void env_log(void *u, const char *m) { (void)u; if (getenv("V")) printf("    %s\n", m); }
static int env_up(void *u) { (void)u; return 1; }
static int env_host(void *u) { (void)u; return 1; }
static uint64_t env_partner(void *u) { (void)u; return GID[0]; }
static int env_running(void *u) { (void)u; return running; }

static void setup(int nguests, int present_mask)
{
    RelayEnv env;
    uint8_t hello[22] = { K_HELLO, 13, 0, 0, 0, 9, 9, 9, 9, 1, 2, 3, 4, 5, 0, 0, 0, 'h', 'e', 'l', 'l', 'o' };
    uint8_t ack[6] = { K_ZROLE_ACK, 1, 0x5A, 0x52, 0x4D, 0x32 };
    uint64_t as;
    int g;
    memset(&env, 0, sizeof env);
    env.send = env_send; env.now_ms = env_now; env.log = env_log; env.session_up = env_up;
    env.am_host = env_host; env.partner = env_partner; env.lockstep_running = env_running;
    relay_init(&R, &env);
    nq = 0;
    relay_outgoing(&R, GID[0], hello, 22);           /* host's Hello: session up */
    relay_incoming(&R, GID[0], ack, 6, &as);
    for (g = 1; g < nguests; g++) {
        if (!(present_mask & (1 << g))) continue;
        relay_session_request(&R, GID[g], 1);
        relay_incoming(&R, GID[g], hello, 22, &as);
    }
}

/* ---------------------------------------------------------------- map */
#define PARTS 20
#define PSZ 1000
static int host_sent, host_acked, host_sending, acks_backwards;
static long last_ack_seen = -1;
static void host_send_part(void)
{
    uint8_t m[21 + PSZ];
    int k;
    m[0] = K_MAP_PART; wr64(m + 1, 77); wr64(m + 9, (uint64_t)host_sent * PSZ); wr32(m + 17, PSZ);
    for (k = 0; k < PSZ; k++) m[21 + k] = (uint8_t)(host_sent * 7 + k);
    host_sent++;
    relay_outgoing(&R, GID[0], m, sizeof m);
}
static void host_game(const uint8_t *p, uint32_t n)
{
    if (p[0] == K_MAP_WANT && !host_sending) {
        uint8_t head[13] = { K_MAP_HEAD, 77, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        host_sending = 1; host_sent = 0; host_acked = 0;
        relay_outgoing(&R, GID[0], head, 13);
        while (host_sent < PARTS && host_sent - host_acked < 4) host_send_part();
    } else if (p[0] == K_MAP_ACK && n >= 17) {
        long a = (long)rd64(p + 9);
        if (a < last_ack_seen) acks_backwards++;
        last_ack_seen = a;
        host_acked = (int)(a / PSZ);
        while (host_sent < PARTS && host_sent - host_acked < 4) host_send_part();
        if (host_acked == PARTS) host_sending = 0;
    }
}
static uint64_t got[NG]; static int corrupt[NG];
static void pump(void)
{
    int i;
    for (i = 0; i < nq; i++) {
        int g;
        for (g = 0; g < NG; g++) if (Q[i].to == GID[g]) break;
        if (g == NG) continue;
        if (Q[i].p[0] == K_MAP_HEAD) got[g] = 0;
        else if (Q[i].p[0] == K_MAP_PART) {
            uint64_t off = rd64(Q[i].p + 9);
            if (off == got[g]) {
                int k, part = (int)(off / PSZ);
                for (k = 0; k < PSZ; k++) if (Q[i].p[21 + k] != (uint8_t)(part * 7 + k)) corrupt[g]++;
                got[g] += PSZ;
                {
                    uint8_t a[17]; uint64_t as;
                    a[0] = K_MAP_ACK; wr64(a + 1, 77); wr64(a + 9, got[g]);
                    if (relay_incoming(&R, GID[g], a, 17, &as)) host_game(a, 17);
                }
            }
        }
    }
}
static void map_test(void)
{
    uint8_t where[10] = { K_WHERE, 1, 2, 3, 4, 5, 6, 7, 8, 9 }, want[9] = { K_MAP_WANT, 77 };
    uint64_t as;
    int g, round;
    Q = malloc(sizeof(QMsg) * 4000);
    setup(3, 7);
    relay_outgoing(&R, GID[0], where, 10);
    if (relay_incoming(&R, GID[0], want, 9, &as)) host_game(want, 9);        /* player 2 asks */
    for (round = 0; round < 200; round++) {
        int start = nq;
        pump();
        memmove(Q, Q + start, sizeof(QMsg) * (size_t)(nq - start)); nq -= start;
        if (round == 3 && relay_incoming(&R, GID[1], want, 9, &as)) host_game(want, 9);   /* player 3, halfway */
        if (!nq && round > 10) break;
    }

    {
        /* player 4 joins after it's finished and asks: served from what the relay kept */
        uint8_t hello[22] = { K_HELLO, 13, 0, 0, 0, 9, 9, 9, 9, 1, 2, 3, 4, 5, 0, 0, 0, 'h', 'e', 'l', 'l', 'o' };
        relay_session_request(&R, GID[2], 1);
        relay_incoming(&R, GID[2], hello, 22, &as);
        nq = 0;
        if (relay_incoming(&R, GID[2], want, 9, &as)) host_game(want, 9);
        for (round = 0; round < 50 && nq; round++) { int start = nq; pump(); memmove(Q, Q + start, sizeof(QMsg) * (size_t)(nq - start)); nq -= start; }
    }
    for (g = 0; g < NG; g++) {
        int ok = got[g] == PARTS * PSZ && !corrupt[g];
        printf("map: player %d got %llu of %d bytes%s  %s\n", g + 2, (unsigned long long)got[g], PARTS * PSZ, corrupt[g] ? " (CORRUPT)" : "", ok ? "OK" : "FAIL");
        fails += !ok;
    }
    printf("map: host game saw %d acks go backwards, sent the map %s  %s\n", acks_backwards, host_sent == PARTS ? "once" : "more than once",
           !acks_backwards ? "OK" : "FAIL");
    fails += acks_backwards != 0;
    free(Q);
}

/* ---------------------------------------------------------------- owners */
static uint8_t *planmsg(uint8_t kind, uint32_t a, const char *text, uint32_t *n)
{
    uint32_t tn = (uint32_t)strlen(text), len = 18 + 3 + tn;
    uint8_t *o = malloc(len);
    o[0] = kind; wr32(o + 1, a); wr32(o + 5, 0); wr32(o + 9, 3); memcpy(o + 13, "key", 3);
    o[16] = 0; wr32(o + 17, tn); memcpy(o + 21, text, tn);
    *n = len; return o;
}
static void edit(int g, uint32_t a, const char *text)
{
    uint32_t n; uint64_t as; uint8_t *m = planmsg(K_PLAN_EDIT, a, text, &n);
    relay_incoming(&R, GID[g], m, n, &as);
    free(m);
}
static int has_line(char **lines, const char *l)
{
    int k;
    for (k = 0; lines && lines[k]; k++) if (!strcmp(lines[k], l)) return 1;
    return 0;
}
static void owners_test(void)
{
    static char store[1 << 20];
    size_t sn;
    uint32_t n;
    uint8_t *m;
    char **lines;
    int split;
    Q = malloc(sizeof(QMsg) * 4000);
    /* session 1: all three guests place things */
    setup(3, 7);
    edit(0, 1, "money = 0\n+ p garrison = 1.0 2.0 1\n");
    edit(1, 1, "money = 0\n+ p mortar = 3.0 4.0 1\n");
    edit(2, 1, "money = 0\n+ p turret = 5.0 6.0 1\n");
    m = planmsg(K_PLAN, 5, "money = 0\np gate = 9.0 9.0 1\ng garrison = 1.0 2.0 1\ng mortar = 3.0 4.0 1\ng turret = 5.0 6.0 1\n", &n);
    relay_outgoing(&R, GID[0], m, n); free(m);
    { uint8_t st[13] = { K_START }; relay_outgoing(&R, GID[0], st, 13); }
    sn = relay_store_dump(&R, store, sizeof store);
    printf("owners: saved %s", strchr(store, '\n') + 1);
    for (split = 0; split <= 1; split++) {
        /* session 2: continuing gives the host everything; player 4 (GID[2]) isn't here */
        setup(3, 3);
        R.absent_split = split;
        relay_store_load(&R, store, sn);
        m = planmsg(K_PLAN, 1, "money = 0\np gate = 9.0 9.0 1\np garrison = 1.0 2.0 1\np mortar = 3.0 4.0 1\np turret = 5.0 6.0 1\n", &n);
        relay_outgoing(&R, GID[0], m, n); free(m);
        lines = relay_restore_lines(&R);
        {
            int ok = has_line(lines, "p garrison = 1.0 2.0 1") && has_line(lines, "p mortar = 3.0 4.0 1") &&
                     !has_line(lines, "p gate = 9.0 9.0 1") && has_line(lines, "p turret = 5.0 6.0 1") == split;
            printf("owners (absent player's things %s): gives back%s%s%s%s  %s\n", split ? "split" : "stay with host",
                   has_line(lines, "p garrison = 1.0 2.0 1") ? " garrison(p2)" : "", has_line(lines, "p mortar = 3.0 4.0 1") ? " mortar(p3)" : "",
                   has_line(lines, "p turret = 5.0 6.0 1") ? " turret(p4, absent)" : "", has_line(lines, "p gate = 9.0 9.0 1") ? " gate(host!)" : "",
                   ok ? "OK" : "FAIL");
            fails += !ok;
        }
        if (lines) { int k; for (k = 0; lines[k]; k++) free(lines[k]); free(lines); }
        relay_restore_done(&R, 1);
        if (relay_restore_lines(&R)) { printf("owners: restored twice  FAIL\n"); fails++; }
    }
    free(Q);
}

int main(void)
{
    map_test();
    owners_test();
    printf(fails ? "%d FAILED\n" : "ALL OK\n", fails);
    return fails != 0;
}
