/* Fireteam relay - see relay.h. Our own code only. */
#include "relay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#define ACK_TIMEOUT_MS   8000
#define JOIN_TIMEOUT_MS  20000
#define QUIET_TIMEOUT_MS 30000
#define MAP_IDLE_MS      3000

static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

static void plan_reset_all(Relay *r);
static void plan_resplit(Relay *r);
static void store_snapshot(Relay *r);
static void zload_send(Relay *r);

static void rlog(Relay *r, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!r->env.log) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    r->env.log(r->env.u, buf);
}

static uint64_t now(Relay *r) { return r->env.now_ms ? r->env.now_ms(r->env.u) : 0; }

static void buf_set(RelayBuf *b, const uint8_t *p, uint32_t n)
{
    free(b->p);
    b->p = NULL; b->n = 0;
    if (!p || !n) return;
    b->p = (uint8_t *)malloc(n);
    if (!b->p) return;
    memcpy(b->p, p, n);
    b->n = n;
}

static void buf_free(RelayBuf *b) { free(b->p); b->p = NULL; b->n = 0; }

static void list_add(RelayList *l, const uint8_t *p, uint32_t n)
{
    if (l->bytes + n > (64u << 20)) return;          /* cap: 64 MB */
    if (l->n >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 256;
        RelayBuf *nb = (RelayBuf *)realloc(l->b, sizeof(RelayBuf) * (size_t)cap);
        if (!nb) return;
        l->b = nb;
        l->cap = cap;
    }
    l->b[l->n].p = NULL; l->b[l->n].n = 0;
    buf_set(&l->b[l->n], p, n);
    if (l->b[l->n].p) { l->bytes += n; l->n++; }
}

static void list_clear(RelayList *l)
{
    int k;
    for (k = 0; k < l->n; k++) buf_free(&l->b[k]);
    l->n = 0;
    l->bytes = 0;
}

/* ------------------------------------------------------------ inject queue */


static void inject(Relay *r, const uint8_t *p, uint32_t n)
{
    if (r->inject_n >= 8) { rlog(r, "relay: inject queue full, dropped kind %u", p[0]); return; }
    memset(&r->inject[r->inject_n], 0, sizeof(RelayBuf));
    buf_set(&r->inject[r->inject_n], p, n);
    r->inject_n++;
}

/* ------------------------------------------------------------ helpers */

static void send_to(Relay *r, uint64_t to, const uint8_t *p, uint32_t n)
{
    if (to && r->env.send) r->env.send(r->env.u, to, p, n);
}

static void send_kind(Relay *r, uint64_t to, uint8_t kind, const uint8_t *p, uint32_t n)
{
    uint8_t stackbuf[256];
    uint8_t *b = n <= sizeof stackbuf ? stackbuf : (uint8_t *)malloc(n);
    if (!b) return;
    memcpy(b, p, n);
    b[0] = kind;
    send_to(r, to, b, n);
    if (b != stackbuf) free(b);
}

static void send_seal(Relay *r, uint64_t to, const uint64_t s[2])
{
    uint8_t m[17];
    if (s[0] > r->max_seal_out) r->max_seal_out = s[0];
    m[0] = K_SEAL;
    wr64(m + 1, s[0]);
    wr64(m + 9, s[1]);
    send_to(r, to, m, 17);
}

static void send_bye(Relay *r, uint64_t to)
{
    uint8_t m[1] = { K_BYE };
    send_to(r, to, m, 1);
}

static int peer_index(Relay *r, uint64_t id)
{
    int i;
    if (!id) return -1;
    for (i = 0; i < RELAY_MAX_GUESTS; i++)
        if (r->peers[i].id == id) return i;
    return -1;
}

static int extras_active(Relay *r)
{
    int i, n = 0;
    for (i = 1; i < RELAY_MAX_GUESTS; i++) n += r->peers[i].active;
    return n;
}

int relay_guest_count(const Relay *r)
{
    int i, n = 0;
    for (i = 0; i < RELAY_MAX_GUESTS; i++) n += r->peers[i].active;
    return n;
}

static void clear_peer(RelayPeer *p)
{
    buf_free(&p->ready);
    memset(p, 0, sizeof *p);
}

static void reset_seals(Relay *r)
{
    int i;
    r->host_seal[0] = r->host_seal[1] = 0;
    for (i = 0; i < RELAY_MAX_GUESTS; i++) {
        r->peers[i].seal[0] = r->peers[i].seal[1] = 0;
        r->peers[i].sent[0] = r->peers[i].sent[1] = 0;
    }
    memset(r->hash_tick, 0xff, sizeof r->hash_tick);
}

static void reset_session(Relay *r)
{
    int i;
    for (i = 0; i < RELAY_MAX_GUESTS; i++) clear_peer(&r->peers[i]);
    for (i = 0; i < 6; i++) buf_free(&r->lobby[i]);
    buf_free(&r->map_head);
    buf_free(&r->map_where);
    list_clear(&r->map_parts);
    buf_free(&r->start);
    list_clear(&r->history);
    r->ngone = 0;
    r->markn = 0;
    r->max_seal_out = 0;
    r->restore_pending_done = 0;
    r->session_partner = 0;
    reset_seals(r);
    memset(r->names, 0, sizeof r->names);
    memset(r->cursors, 0, sizeof r->cursors);
    plan_reset_all(r);
    r->plan_active = 0;
    r->has_items = 0;
    r->zload_dirty = 0;
}

void relay_init(Relay *r, const RelayEnv *env)
{
    memset(r, 0, sizeof *r);
    r->env = *env;
    r->max_guests = RELAY_MAX_GUESTS;
    r->allow_rejoin = r->promote = 1;
    r->plan_fix = r->protect_refunds = r->budgets = r->lock_loadout = 1;
    r->personal_loadouts = r->personal_charges = 1;
    r->max_picks = 7;
    ch_init(&r->ch);
    memset(r->hash_tick, 0xff, sizeof r->hash_tick);
}

static void copy_name(char out[33], const uint8_t *p, uint32_t n)
{
    uint32_t i, k = 0;
    for (i = 0; i < n && k < 32; i++) out[k++] = (p[i] >= 32 && p[i] < 127) ? (char)p[i] : '?';
    out[k] = 0;
}

/* Hello: u32 protocol, u64 build, u32 name length, name */
static void hello_name(char out[33], const uint8_t *p, uint32_t n)
{
    uint32_t len;
    out[0] = 0;
    if (n < 17) return;
    len = rd32(p + 13);
    if (len > n - 17) len = n - 17;
    copy_name(out, p + 17, len);
}

static void build_label(Relay *r, int me)
{
    char lab[40];
    int k, others = 0, first = -1;
    size_t used = 0;
    lab[0] = 0;
    for (k = 0; k <= RELAY_MAX_GUESTS; k++) {
        size_t n;
        if (k == me || !r->names[k][0]) continue;
        if (first < 0) first = k;
        others++;
        if (used + 2 >= 32) continue;
        if (used) { lab[used++] = ','; lab[used++] = ' '; }
        n = strlen(r->names[k]);
        if (used + n > 32) n = 32 - used;
        memcpy(lab + used, r->names[k], n);
        used += n;
        lab[used] = 0;
    }
    if (others >= 2 && used > 16 && first >= 0) {   /* the main menu box fits about 16 letters */
        char nm[16];
        snprintf(nm, sizeof nm, "%.11s", r->names[first]);
        snprintf(lab, sizeof lab, "%s +%d", nm, others - 1);
    }
    if (others >= 2) {
        if (strcmp(lab, r->label) != 0 || !r->label_changed) {
            snprintf(r->label, sizeof r->label, "%s", lab);
            r->label_dirty = 1;
            r->label_changed = 1;
        }
        return;
    }
    /* back to 2 players: put the real partner's name back if we changed it */
    if (!r->label_changed || first < 0) return;
    snprintf(r->label, sizeof r->label, "%s", r->names[first]);
    r->label_dirty = 1;
    r->label_changed = 0;
}

const char *relay_take_label(Relay *r)
{
    if (!r->label_dirty) return NULL;
    r->label_dirty = 0;
    return r->label;
}

static int my_role(Relay *r)
{
    if (r->env.am_host(r->env.u)) return r->session_partner ? 0 : -1;
    return r->role ? r->role : -1;
}

int relay_extra_cursors(Relay *r, RelayCursorOut *out)
{
    int me = my_role(r), native = me == 0 ? 1 : 0, k, n = 0;
    if (me < 0 || !r->env.session_up(r->env.u)) return 0;
    for (k = 0; k <= RELAY_MAX_GUESTS && n < RELAY_MAX_GUESTS; k++) {
        if (k == me || k == native || !r->cursors[k].on || !r->names[k][0]) continue;
        out[n].x = r->cursors[k].x;
        out[n].y = r->cursors[k].y;
        out[n].name = r->names[k];
        out[n].role = k;
        n++;
    }
    return n;
}

const char *relay_partner_name(Relay *r)
{
    int me = my_role(r);
    if (me < 0) return "";
    return r->names[me == 0 ? 1 : 0];
}

static void set_cursor(Relay *r, int role, const uint8_t *payload, uint32_t n)
{
    /* Cursor payload: u8 shown, f32 x, f32 y */
    float x, y;
    if (role < 0 || role > RELAY_MAX_GUESTS || n < 9) return;
    memcpy(&x, payload + 1, 4);
    memcpy(&y, payload + 5, 4);
    if (!(x > -1e7f && x < 1e7f) || !(y > -1e7f && y < 1e7f)) return;
    r->cursors[role].on = payload[0] != 0;
    r->cursors[role].x = x;
    r->cursors[role].y = y;
}

static void forward_cursor(Relay *r, int except, int role, const uint8_t *p, uint32_t n)
{
    uint8_t m[32];
    int j;
    if (n < 10 || n > 30) return;
    m[0] = K_ZCURSOR;
    m[1] = (uint8_t)role;
    memcpy(m + 2, p + 1, n - 1);
    for (j = 0; j < RELAY_MAX_GUESTS; j++)
        if (j != except && r->peers[j].active) send_to(r, r->peers[j].id, m, n + 1);
}

/* Host: tell every guest who's in the session, and update my own label. */
static void send_roster(Relay *r)
{
    uint8_t m[2 + (RELAY_MAX_GUESTS + 1) * 34];
    uint32_t n = 2;
    int k, j;
    memset(r->names, 0, sizeof r->names);
    if (r->lobby[0].p) hello_name(r->names[0], r->lobby[0].p, r->lobby[0].n);
    for (j = 0; j < RELAY_MAX_GUESTS; j++)
        if (r->peers[j].active && r->peers[j].name[0]) snprintf(r->names[j + 1], 33, "%s", r->peers[j].name);
    for (k = 0; k <= RELAY_MAX_GUESTS; k++) if (!r->names[k][0]) r->cursors[k].on = 0;
    plan_resplit(r);
    m[0] = K_ZROSTER;
    m[1] = 0;
    for (k = 0; k <= RELAY_MAX_GUESTS; k++) {
        size_t len = strlen(r->names[k]);
        if (!len) continue;
        m[n++] = (uint8_t)k;
        m[n++] = (uint8_t)len;
        memcpy(m + n, r->names[k], len);
        n += (uint32_t)len;
        m[1]++;
    }
    for (j = 0; j < RELAY_MAX_GUESTS; j++)
        if (r->peers[j].active) send_to(r, r->peers[j].id, m, n);
    build_label(r, 0);
}

static void send_role(Relay *r, int i)
{
    uint8_t m[8];
    m[0] = K_ZROLE;
    m[1] = (uint8_t)(i + 1);
    wr32(m + 2, RELAY_MAGIC);
    m[6] = (uint8_t)relay_guest_count(r);
    m[7] = (uint8_t)(r->peers[i].rejoining ? 1 : 0);
    send_to(r, r->peers[i].id, m, 8);
}

static void note_gone(Relay *r, uint64_t id)
{
    int k;
    for (k = 0; k < r->ngone; k++) if (r->gone[k] == id) return;
    if (r->ngone < 8) r->gone[r->ngone++] = id;
    else { memmove(r->gone, r->gone + 1, sizeof r->gone[0] * 7); r->gone[7] = id; }
}

int relay_hide_event(Relay *r, uint64_t who)
{
    int k;
    if (!who || who == r->session_partner) return 0;
    for (k = 0; k < r->ngone; k++) if (r->gone[k] == who) return 1;
    return 0;
}

static void drop_peer(Relay *r, int i, const char *why, int say_bye)
{
    RelayPeer *p = &r->peers[i];
    if (!p->id) return;
    rlog(r, "relay: player %d (%016llx) removed: %s", i + 2, (unsigned long long)p->id, why);
    if (say_bye) send_bye(r, p->id);
    if (i > 0 && r->env.lockstep_running(r->env.u)) {
        /* If they left with their menu open, co-op stays paused waiting for
         * their "menu closed": send it for them, to the host and the guests. */
        uint8_t off[9] = { K_MENU_OFF, 0, 0, 0, 0, 0, 0, 0, 0 };
        int j;
        uint64_t t = p->last_cmd_tick > r->host_seal[0] ? p->last_cmd_tick : r->host_seal[0];
        wr64(off + 1, t);                 /* covers any "menu opened" up to now */
        inject(r, off, 9);
        off[0] = K_ZMENU;
        for (j = 0; j < RELAY_MAX_GUESTS; j++)
            if (j != i && r->peers[j].active) send_to(r, r->peers[j].id, off, 9);
        rlog(r, "relay: cleared player %d's menu pause so the game can carry on", i + 2);
    }
    note_gone(r, p->id);
    clear_peer(p);
    send_roster(r);
    r->zload_dirty = 1;
    /* The host's game now waits on the primary guest's Ready only. */
    if (r->peers[0].ready.p && !r->env.lockstep_running(r->env.u)) inject(r, r->peers[0].ready.p, r->peers[0].ready.n);
}

/* Is the host in a Steam session with a partner? Starts or resets our state. */
static int host_session(Relay *r)
{
    uint64_t partner;
    if (!r->env.session_up(r->env.u) || !r->env.am_host(r->env.u)) {
        if (r->session_partner) {
            int i;
            for (i = 1; i < RELAY_MAX_GUESTS; i++)
                if (r->peers[i].active) send_bye(r, r->peers[i].id);
            rlog(r, "relay: session ended");
            reset_session(r);
        }
        return 0;
    }
    partner = r->env.partner(r->env.u);
    if (!partner) return 0;
    if (partner != r->session_partner) {
        if (r->session_partner) reset_session(r);
        r->session_partner = partner;
        r->peers[0].id = partner;
        r->peers[0].active = 1;
        r->peers[0].joined_ms = r->peers[0].last_rx_ms = now(r);
        rlog(r, "relay: session up as host, player 2 is %016llx", (unsigned long long)partner);
        send_role(r, 0);
    }
    return 1;
}

/* The seal peer i may use: the lowest of the host and every other guest. */
static void seal_for(Relay *r, int i, uint64_t out[2])
{
    int j;
    out[0] = r->host_seal[0];
    out[1] = r->host_seal[1];
    for (j = 0; j < RELAY_MAX_GUESTS; j++) {
        if (j == i || !r->peers[j].active || r->peers[j].rejoining) continue;
        out[0] = min64(out[0], r->peers[j].seal[0]);
        out[1] = min64(out[1], r->peers[j].seal[1]);
    }
}

/* The seal the host's game may use: the lowest over every guest. */
static void seal_for_host(Relay *r, uint64_t out[2])
{
    int j, any = 0;
    out[0] = out[1] = UINT64_MAX;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) {
        if (!r->peers[j].active || r->peers[j].rejoining) continue;
        out[0] = min64(out[0], r->peers[j].seal[0]);
        out[1] = min64(out[1], r->peers[j].seal[1]);
        any = 1;
    }
    if (!any) out[0] = out[1] = 0;
    if (out[0] > r->max_seal_out && out[0] != UINT64_MAX) r->max_seal_out = out[0];
}

static void push_seal(Relay *r, int i)
{
    uint64_t s[2];
    RelayPeer *p = &r->peers[i];
    if (!p->active) return;
    seal_for(r, i, s);
    if (s[0] > p->sent[0] || s[1] > p->sent[1]) {
        if (s[0] < p->sent[0]) s[0] = p->sent[0];
        if (s[1] < p->sent[1]) s[1] = p->sent[1];
        send_seal(r, p->id, s);
        p->sent[0] = s[0];
        p->sent[1] = s[1];
    }
}

static void fan_out(Relay *r, int except, uint8_t kind, const uint8_t *p, uint32_t n)
{
    int j;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) {
        if (j == except || !r->peers[j].active) continue;
        if (kind) send_kind(r, r->peers[j].id, kind, p, n);
        else send_to(r, r->peers[j].id, p, n);
    }
}

#include "plan.inc"

static int lobby_slot(uint8_t kind)
{
    switch (kind) {
    case K_HELLO: return 0;
    case K_RULES: return 1;
    case K_WHERE: return 2;
    case K_PLAN:  return 3;
    case K_SPEED: return 4;
    case K_READY: return 5;
    }
    return -1;
}

/* Rebuild a guest Ready so it says "ready" only when every guest is. */
static void merge_ready(Relay *r, uint8_t *p, uint32_t n)
{
    int j, all = 1;
    uint64_t settings = rd64(p + 1);
    for (j = 0; j < RELAY_MAX_GUESTS; j++) {
        RelayPeer *q = &r->peers[j];
        if (!q->active) continue;
        if (!q->ready.p || q->ready.n < 0x12 || !q->ready.p[0x11]) { all = 0; continue; }
        if (rd64(q->ready.p + 1) != settings) {
            all = 0;
            rlog(r, "relay: player %d has different game settings; not ready", j + 2);
        }
    }
    if (n >= 0x12) p[0x11] = (uint8_t)all;
}

/* ------------------------------------------------------------ host: outgoing */

int relay_outgoing(Relay *r, uint64_t to, const uint8_t *p, uint32_t n)
{
    uint8_t kind;
    int slot;
    if (n >= 9 && p[0] == K_PLAN_EDIT && r->cur_seq && !r->env.am_host(r->env.u) && r->role) {
        uint8_t *c = (uint8_t *)malloc(n);      /* guest: say which plan this edit was made on */
        if (!c) return 0;
        memcpy(c, p, n);
        wr32(c + 5, r->cur_seq);
        send_to(r, to, c, n);
        free(c);
        return 1;
    }
    if (n < 1 || !host_session(r) || to != r->session_partner) return 0;
    kind = p[0];
    slot = lobby_slot(kind);
    if (slot >= 0) buf_set(&r->lobby[slot], p, n);
    if (kind == K_HELLO) send_roster(r);
    if (kind == K_SEAL && n >= 17) {
        r->host_seal[0] = rd64(p + 1);
        r->host_seal[1] = rd64(p + 9);
    }
    if (kind == K_HASH && n >= 17) {
        uint64_t t = rd64(p + 1);
        r->hash_tick[t % 64] = t;
        r->hash_val[t % 64] = rd64(p + 9);
    }
    if (kind == K_START) {                /* a battle begins: keep what a rejoiner needs */
        int j;
        for (j = 0; j < RELAY_MAX_GUESTS; j++) r->peers[j].seq_role = (uint8_t)(j + 1);
        zload_send(r);                    /* everyone's levels, before the battle */
        buf_set(&r->start, p, n);
        list_clear(&r->history);
        store_snapshot(r);
        r->restore_pending_done = 0;
    }
    if (kind == K_CMD || kind == K_MENU_OFF || kind == K_RESUME || kind == K_SPEED) list_add(&r->history, p, n);
    if (kind == K_MAP_HEAD) {             /* keep every map transfer, for anyone who asks later */
        int j;
        buf_free(&r->map_head);
        list_clear(&r->map_parts);
        buf_set(&r->map_head, p, n);
        buf_set(&r->map_where, r->lobby[2].p, r->lobby[2].n);
        r->map_acked_sent = 0;
        for (j = 0; j < RELAY_MAX_GUESTS; j++) {
            RelayPeer *q = &r->peers[j];
            q->map_state = q->active && q->map_state == 1 ? 2 : 0;
            q->map_acked = 0;
        }
    }
    if (kind == K_MAP_PART) list_add(&r->map_parts, p, n);
    if (r->plan_fix && !r->plan_active && extras_active(r)) {
        r->plan_active = 1;               /* from now on planning edits are renumbered */
        r->merged = r->gp[0].act_floor = r->gp[0].last_own;
    }
    if (kind == K_PLAN && r->plan_active) { plan_outgoing(r, p, n); return 1; }
    if (!extras_active(r)) {
        if (kind == K_SEAL) { r->peers[0].sent[0] = r->host_seal[0]; r->peers[0].sent[1] = r->host_seal[1]; }
        return 0;                         /* plain 2-player: send as is */
    }
    switch (kind) {
    case K_SEAL: {
        int j;
        for (j = 0; j < RELAY_MAX_GUESTS; j++) push_seal(r, j);
        return 1;
    }
    case K_PING:
    case K_PONG:
        return 0;                         /* round trips stay with the primary guest */
    case K_MAP_HEAD:
    case K_MAP_PART: {
        int j;
        for (j = 0; j < RELAY_MAX_GUESTS; j++)
            if (r->peers[j].active && r->peers[j].map_state == 2) send_to(r, r->peers[j].id, p, n);
        return 1;
    }
    case K_HASH: {
        int j;                            /* a rejoiner still catching up would compare too early */
        for (j = 0; j < RELAY_MAX_GUESTS; j++)
            if (r->peers[j].active && !r->peers[j].rejoining) send_to(r, r->peers[j].id, p, n);
        return 1;
    }
    default:
        fan_out(r, -1, 0, p, n);
        return 1;
    }
}

/* ------------------------------------------------------------ host: incoming */

static int host_join(Relay *r, int i, const uint8_t *p, uint32_t n)
{
    RelayPeer *q = &r->peers[i];
    int k;
    int rejoin = r->env.lockstep_running(r->env.u);
    if (rejoin && (!r->allow_rejoin || !r->start.p)) { drop_peer(r, i, "the game has already started (join in the lobby)", 1); return 0; }
    if (!r->peers[0].acked) { drop_peer(r, i, "player 2 isn't running Fireteam 0.2", 1); return 0; }
    if (!r->lobby[0].p || r->lobby[0].n < 13 || n < 13 || memcmp(r->lobby[0].p + 1, p + 1, 12) != 0) {
        drop_peer(r, i, "different game version or co-op protocol", 1);
        return 0;
    }
    q->active = 1;
    q->zcmd = 1;
    q->rejoining = rejoin;
    q->seq_role = (uint8_t)(i + 1);
    r->zload_dirty = 1;
    if (!rejoin) r->restore_pending_done = 0;   /* their saved placements can come back too */
    q->last_rx_ms = now(r);
    hello_name(q->name, p, n);
    rlog(r, "relay: player %d (%016llx, %s) joined; %d players in the session", i + 2,
         (unsigned long long)q->id, q->name, relay_guest_count(r) + 1);
    send_role(r, i);
    for (k = 0; k < 6; k++)
        if (r->lobby[k].p && !(rejoin && k == 5)) send_to(r, q->id, r->lobby[k].p, r->lobby[k].n);
    if (rejoin) {                         /* the battle so far: its start and every command since */
        int h;
        send_to(r, q->id, r->start.p, r->start.n);
        for (h = 0; h < r->history.n; h++) send_to(r, q->id, r->history.b[h].p, r->history.b[h].n);
        q->sent[0] = q->sent[1] = 0;
        push_seal(r, i);
        rlog(r, "relay: player %d rejoins the battle: sent %d commands to catch up on", i + 2, r->history.n);
        send_roster(r);
        return 0;
    }
    if (r->peers[0].ready.p) {             /* host waits for the newcomer too */
        RelayBuf b = { 0, 0 };
        buf_set(&b, r->peers[0].ready.p, r->peers[0].ready.n);
        if (b.p) { merge_ready(r, b.p, b.n); inject(r, b.p, b.n); }
        buf_free(&b);
    }
    send_roster(r);
    return 0;
}

static int host_incoming(Relay *r, int i, uint8_t *p, uint32_t n, uint64_t *deliver_as)
{
    RelayPeer *q = &r->peers[i];
    uint8_t kind = p[0];
    int extra = i > 0;
    *deliver_as = r->session_partner;

    if (extra && !q->active) {
        if (kind == K_HELLO) return host_join(r, i, p, n);
        return 0;
    }
    q->last_rx_ms = now(r);

    switch (kind) {
    case K_ZROLE_ACK:
        if (n >= 6 && rd32(p + 2) == RELAY_MAGIC && !q->acked) {
            q->acked = 1;
            rlog(r, "relay: player %d's Fireteam answered (role %u)", i + 2, p[1]);
        }
        return 0;
    case K_SEAL: {
        int j;
        uint64_t s[2];
        if (n < 17) return 0;
        q->seal[0] = rd64(p + 1);
        q->seal[1] = rd64(p + 9);
        if (q->rejoining && q->seal[1] + 60 >= r->host_seal[1]) {
            uint8_t m[9];                 /* caught up: everyone waits for it again */
            q->rejoining = 0;
            m[0] = K_ZINCL;
            wr64(m + 1, r->max_seal_out);
            send_to(r, q->id, m, 9);
            rlog(r, "relay: player %d has caught up (tick %llu)", i + 2, (unsigned long long)q->seal[1]);
        }
        if (extras_active(r)) {
            seal_for_host(r, s);
            wr64(p + 1, s[0]);
            wr64(p + 9, s[1]);
            for (j = 0; j < RELAY_MAX_GUESTS; j++) if (j != i) push_seal(r, j);
        }
        return 1;
    }
    case K_CMD:
        if (n < 17) return 0;
        q->last_cmd_tick = rd64(p + 1);
        if (extra || q->zcmd) p[0] = K_ZCMD;          /* host game runs it as another side-1 command */
        if (extras_active(r)) { fan_out(r, i, K_ZCMD, p, n); r->relayed_cmds++; }
        { uint8_t k0 = p[0]; p[0] = K_ZCMD; list_add(&r->history, p, n); p[0] = k0; }
        return 1;
    case K_HASH:
        if (q->rejoining) return 0;
        if (!extra) return 1;
        if (n >= 17) {
            uint64_t t = rd64(p + 1), h = rd64(p + 9);
            if (r->hash_tick[t % 64] == t) {
                r->hash_checks++;
                if (r->hash_val[t % 64] != h) {
                    r->hash_bad++;
                    rlog(r, "relay: DESYNC player %d's world hash differs at tick %llu", i + 2, (unsigned long long)t);
                }
            }
        }
        return 0;
    case K_READY:
        if (n < 0x12) return 0;
        buf_set(&q->ready, p, n);
        if (extras_active(r)) merge_ready(r, p, n);
        return 1;
    case K_PING:
        if (!extra) return 1;
        send_kind(r, q->id, K_PONG, p, n);
        return 0;
    case K_HELLO:
        if (extra) return 0;
        hello_name(q->name, p, n);
        send_roster(r);
        return 1;
    case K_CURSOR:
        if (extras_active(r)) forward_cursor(r, i, i + 1, p, n);
        if (!extra) return 1;               /* the host's game draws player 2 itself */
        set_cursor(r, i + 1, p + 1, n - 1); /* Fireteam draws the others */
        return 0;
    case K_PONG:
        return !extra;
    case K_BYE:
        if (!extra) return relay_primary_left(r, "left") ? 0 : 1;
        drop_peer(r, i, "left", 0);
        return 0;
    case K_MENU_OFF:
        fan_out(r, i, K_ZMENU, p, n);
        { uint8_t k0 = p[0]; p[0] = K_ZMENU; list_add(&r->history, p, n); p[0] = k0; }
        return 1;
    case K_MARK:
        if (n > 30) return 0;
        if (extras_active(r)) {           /* the others see it in this player's colour */
            uint8_t m[32];
            m[0] = K_ZMARK; m[1] = (uint8_t)(i + 1);
            memcpy(m + 2, p + 1, n - 1);
            fan_out(r, i, 0, m, n + 1);
        }
        if (r->markn < 32) r->markq[r->markn++] = (uint8_t)(i + 1);
        return 1;
    case K_RESUME:
    case K_SPEED:
        list_add(&r->history, p, n);
        fan_out(r, i, 0, p, n);
        return 1;
    case K_NOTE:
        fan_out(r, i, 0, p, n);
        return 1;
    case K_PLAN_EDIT:
        if (!r->plan_active) {            /* 2 players: just note the guest's numbering */
            if (n >= 5) r->gp[i].last_own = rd32(p + 1);
            own_note_edit(r, i, p, n);
            if (r->plan_fix && extras_active(r)) {
                r->plan_active = 1;
                r->merged = r->gp[0].act_floor = r->gp[0].last_own;
            } else return 1;
        }
        return plan_edit_in(r, i, p, n);
    case K_PLAN_WANT:
        guest_plan_reset(r, i);
        return 1;
    case K_MAP_WANT:
        if (!extras_active(r)) { q->map_state = 1; return 1; }
        if (r->map_head.p && r->map_where.n == r->lobby[2].n &&
            (!r->map_where.n || memcmp(r->map_where.p, r->lobby[2].p, r->map_where.n) == 0)) {
            int k;                        /* already sending (or sent) this map: catch them up */
            q->map_state = 2;
            q->map_acked = 0;
            send_to(r, q->id, r->map_head.p, r->map_head.n);
            for (k = 0; k < r->map_parts.n; k++) send_to(r, q->id, r->map_parts.b[k].p, r->map_parts.b[k].n);
            rlog(r, "relay: player %d joins the map download (%d parts so far)", i + 2, r->map_parts.n);
            return 0;
        }
        q->map_state = 1;
        return 1;
    case K_MAP_ACK: {
        int j, any = 0;
        uint64_t mn = UINT64_MAX;
        if (!extras_active(r) || n < 17) return 1;
        q->map_acked = rd64(p + 9);
        for (j = 0; j < RELAY_MAX_GUESTS; j++)   /* the host's game goes at the slowest guest's pace */
            if (r->peers[j].active && r->peers[j].map_state == 2) { mn = min64(mn, r->peers[j].map_acked); any = 1; }
        if (!any || mn <= r->map_acked_sent) return 0;
        r->map_acked_sent = mn;
        wr64(p + 9, mn);
        return 1;
    }
    default:
        return 1;
    }
}

int relay_incoming(Relay *r, uint64_t from, uint8_t *p, uint32_t n, uint64_t *deliver_as)
{
    free(r->repl);
    r->repl = NULL;
    r->repl_n = 0;
    *deliver_as = from;
    if (n < 1) return 1;
    if (host_session(r)) {
        int i = peer_index(r, from);
        if (i < 0) return 1;                  /* not ours; the game decides */
        return host_incoming(r, i, p, n, deliver_as);
    }
    /* guest */
    if (p[0] == K_ZMARK) {
        if (n >= 3 && n <= 32 && r->env.session_up(r->env.u) && from == r->env.partner(r->env.u)) {
            free(r->repl);
            r->repl = (uint8_t *)malloc(n - 1);
            if (!r->repl) return 0;
            r->repl[0] = K_MARK;
            memcpy(r->repl + 1, p + 2, n - 2);
            r->repl_n = n - 1;
            if (r->markn < 32) r->markq[r->markn++] = p[1];
            return 1;
        }
        return 0;
    }
    if (p[0] == K_MARK) {
        if (r->markn < 32) r->markq[r->markn++] = 0;   /* the host's own ping */
        return 1;
    }
    if (p[0] == K_ZINCL) {
        if (n >= 9 && from == r->env.partner(r->env.u)) {
            r->included = 1;
            r->incl_seal = rd64(p + 1);
            rlog(r, "relay: caught up with the battle; commands go through once past %llu", (unsigned long long)r->incl_seal);
        }
        return 0;
    }
    if (p[0] == K_ZLOAD) {
        if (r->env.session_up(r->env.u) && from == r->env.partner(r->env.u) && ch_set_levels(&r->ch, p, n))
            rlog(r, "relay: loadout levels from the host (%d guests)", ch_listed(&r->ch));
        return 0;
    }
    if (p[0] == K_ZPLANSEQ) {
        if (r->env.session_up(r->env.u) && from == r->env.partner(r->env.u)) guest_seq_note(r, p, n);
        return 0;
    }
    if (p[0] == K_ZCURSOR) {
        if (n >= 11 && r->env.session_up(r->env.u) && from == r->env.partner(r->env.u)) set_cursor(r, p[1], p + 2, n - 2);
        return 0;
    }
    if (p[0] == K_ZROSTER) {
        if (n >= 2 && r->env.session_up(r->env.u) && from == r->env.partner(r->env.u)) {
            uint32_t off = 2, k;
            memset(r->names, 0, sizeof r->names);
            for (k = 0; k < p[1] && off + 2 <= n; k++) {
                uint8_t role = p[off], len = p[off + 1];
                if (off + 2 + len > n) break;
                if (role <= RELAY_MAX_GUESTS) copy_name(r->names[role], p + off + 2, len);
                off += 2u + len;
            }
            for (k = 0; k <= RELAY_MAX_GUESTS; k++) if (!r->names[k][0]) r->cursors[k].on = 0;
            if (r->role) build_label(r, r->role);
        }
        return 0;
    }
    if (p[0] == K_ZROLE) {
        if (n >= 7 && rd32(p + 2) == RELAY_MAGIC && r->env.session_up(r->env.u) && from == r->env.partner(r->env.u)) {
            uint8_t ack[6];
            if (r->role != p[1] || r->role_host != from)
                rlog(r, "relay: host says I'm player %u (%u guests so far)", p[1] + 1, p[6]);
            if (r->role_host != from) { r->cur_seq = 0; r->nseqq = 0; }
            if (n >= 8 && p[7]) {
                if (!r->rejoined) rlog(r, "relay: rejoining a battle in progress; catching up");
                r->rejoined = 1;
                r->included = 0;
            }
            r->role = p[1];
            r->role_host = from;
            if (r->names[0][0]) build_label(r, r->role);
            ack[0] = K_ZROLE_ACK;
            ack[1] = p[1];
            wr32(ack + 2, RELAY_MAGIC);
            send_to(r, from, ack, 6);
        }
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ sessions, timers */

int relay_session_request(Relay *r, uint64_t who, int is_lobby_member)
{
    int i, free_slot = -1;
    if (!host_session(r) || who == r->session_partner) return 0;
    if (!is_lobby_member) { rlog(r, "relay: ignoring %016llx (not in my lobby)", (unsigned long long)who); return 0; }
    if (r->env.lockstep_running(r->env.u) && !r->allow_rejoin) {
        rlog(r, "relay: %016llx tried to join after the game started; ignored", (unsigned long long)who);
        return 0;
    }
    for (i = 1; i < RELAY_MAX_GUESTS && i < r->max_guests; i++) {
        if (r->peers[i].id == who) return 1;
        if (!r->peers[i].id && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) { rlog(r, "relay: session full, %016llx ignored", (unsigned long long)who); return 0; }
    r->peers[free_slot].id = who;
    r->peers[free_slot].joined_ms = now(r);
    rlog(r, "relay: accepting %016llx as player %d", (unsigned long long)who, free_slot + 2);
    return 1;
}

void relay_session_failed(Relay *r, uint64_t who)
{
    int i = peer_index(r, who);
    if (i > 0) drop_peer(r, i, "connection lost", 0);
    else if (i == 0 && host_session(r)) relay_primary_left(r, "connection lost");
}

static int g_was_running;

void relay_tick(Relay *r)
{
    int i, running;
    uint64_t t;
    if (!host_session(r)) return;
    running = r->env.lockstep_running(r->env.u) ? 1 : 0;
    if (running != g_was_running) {
        g_was_running = running;
        reset_seals(r);
        r->has_pool = 0;                  /* the next planning phase splits its money afresh */
        rlog(r, "relay: game %s with %d players", running ? "started" : "stopped", relay_guest_count(r) + 1);
    }
    if (r->zload_dirty) zload_send(r);
    t = now(r);
    for (i = 1; i < RELAY_MAX_GUESTS; i++) {
        RelayPeer *q = &r->peers[i];
        if (!q->id) continue;
        if (!q->active && t - q->joined_ms > JOIN_TIMEOUT_MS) drop_peer(r, i, "never said hello", 0);
        else if (q->active && !q->acked && t - q->joined_ms > ACK_TIMEOUT_MS) drop_peer(r, i, "not running Fireteam 0.2", 1);
        else if (q->active && t - q->last_rx_ms > QUIET_TIMEOUT_MS) drop_peer(r, i, "timed out", 1);
    }
    if (!r->peers[0].acked && r->peers[0].active && t - r->peers[0].joined_ms > ACK_TIMEOUT_MS &&
        r->peers[0].joined_ms + ACK_TIMEOUT_MS + 1000 > t)
        rlog(r, "relay: player 2 isn't running Fireteam 0.2; only 2-player co-op is possible");
}

/* ------------------------------------------------------------ handler wrap */

void relay_handle(Relay *r, const uint8_t *p, size_t n, relay_call_fn call, void *c)
{
    int k;
    for (k = 0; k < r->inject_n; k++) {              /* held messages first, in order */
        if (r->inject[k].p) call(c, r->inject[k].p, r->inject[k].n);
        buf_free(&r->inject[k]);
    }
    r->inject_n = 0;
    if (n >= 17 && p[0] == K_ZCMD && r->env.lockstep_side && r->env.remote_seq) {
        uint8_t *b = (uint8_t *)malloc(n);
        uint8_t side, flag_before;
        uint32_t seq_save;
        if (!b) return;
        memcpy(b, p, n);
        b[0] = K_CMD;
        side = *r->env.lockstep_side;
        seq_save = *r->env.remote_seq;
        flag_before = r->env.desync_flag ? *r->env.desync_flag : 0;
        *r->env.lockstep_side = 0;                 /* the game files it under side 1 */
        *r->env.remote_seq = rd32(p + 9);          /* and accepts its own numbering */
        call(c, b, n);
        *r->env.lockstep_side = side;
        *r->env.remote_seq = seq_save;
        if (r->env.desync_flag && *r->env.desync_flag && !flag_before) {
            r->refused_cmds++;
            rlog(r, "relay: game refused another player's command (tick %llu, seq %u)",
                 (unsigned long long)rd64(p + 1), rd32(p + 9));
        } else if (!r->env.am_host(r->env.u)) {
            uint32_t len = rd32(p + 13);
            if (len <= n - 17) ch_note(&r->ch, (int)(rd32(p + 9) >> 30) + 1, rd64(p + 1), p + 17, len);
        }
        free(b);
        return;
    }
    if (n >= 1 && p[0] == K_START && !r->env.am_host(r->env.u)) ch_battle_reset(&r->ch);
    if (n >= 9 && p[0] == K_PLAN && r->role && !r->env.am_host(r->env.u)) guest_plan_applied(r, p, n);
    if (n >= 1 && p[0] == K_MARK) {
        int role = -1;
        if (r->markn > 0) { role = r->markq[0]; memmove(r->markq, r->markq + 1, (size_t)--r->markn); }
        call(c, p, n);
        if (role >= 0 && r->env.tag_ping) r->env.tag_ping(r->env.u, role);
        return;
    }
    if (n >= 1 && p[0] == K_ZMENU && r->env.my_side) {
        uint8_t *b = (uint8_t *)malloc(n);
        uint8_t ms;
        if (!b) return;
        memcpy(b, p, n);
        b[0] = K_MENU_OFF;
        ms = *r->env.my_side;
        *r->env.my_side = 0;                       /* so it lands in side 1's slot */
        call(c, b, n);
        *r->env.my_side = ms;
        free(b);
        return;
    }
    call(c, p, n);
}

void relay_before_stamp(Relay *r)
{
    uint32_t base;
    if (r->role < 2 || !r->env.local_seq) return;
    base = ROLE_SEQ_BASE(r->role);
    if (*r->env.local_seq < base) {
        *r->env.local_seq += base;
        rlog(r, "relay: my command numbers now start at %u (player %d)", base, r->role + 1);
    }
}

/* ------------------------------------------------------------ my share of the battle stock, guest side */

static int my_seq_role(Relay *r)
{
    if (!r->env.local_seq) return r->role;
    return (int)(*r->env.local_seq >> 30) + 1;
}

static int stock_ready(Relay *r)
{
    return r->personal_charges && r->role && r->env.stock && r->env.pending && r->env.tick &&
           !r->env.am_host(r->env.u) && r->env.lockstep_running(r->env.u);
}

int relay_cmd_allowed(Relay *r, const uint8_t *d, uint32_t n)
{
    int idx, k, role;
    if (!stock_ready(r)) return 1;
    ch_advance(&r->ch, *r->env.tick);
    role = my_seq_role(r);
    if (ch_allow(&r->ch, role, r->env.stock, d, n)) return 1;
    k = ch_cost(d, n, &idx);
    rlog(r, "relay: not sending %d %s: that's past my share (%d left)", k, ch_stock_name[idx],
         (int)ch_left(&r->ch, role, idx, r->env.stock[idx]));
    return 0;
}

void relay_cmd_stamped(Relay *r, uint64_t tick, uint32_t seq, const uint8_t *d, uint32_t n)
{
    if (!r->role || r->env.am_host(r->env.u)) return;
    ch_note(&r->ch, (int)(seq >> 30) + 1, tick, d, n);
}

void relay_frame(Relay *r)
{
    if (!r->env.stock || !r->env.pending) return;
    if (stock_ready(r)) {
        ch_advance(&r->ch, *r->env.tick);
        ch_cap(&r->ch, my_seq_role(r), r->env.stock, r->env.pending, 1);
    } else {
        ch_cap(&r->ch, 0, r->env.stock, r->env.pending, 0);
    }
}

/* ------------------------------------------------------------ rejoin, guest side */

int relay_catching_up(Relay *r, uint64_t my_seal)
{
    if (!r->rejoined) return 0;
    if (r->included && my_seal > r->incl_seal) {
        r->rejoined = 0;
        rlog(r, "relay: back in step with the battle");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ player 2 leaves */

static void swap_peers(Relay *r, int a, int b)
{
    RelayPeer tp = r->peers[a];
    GuestPlan tg = r->gp[a];
    RelayCursor tc = r->cursors[a + 1];
    int k;
    r->peers[a] = r->peers[b]; r->peers[b] = tp;
    r->gp[a] = r->gp[b]; r->gp[b] = tg;
    r->cursors[a + 1] = r->cursors[b + 1]; r->cursors[b + 1] = tc;
    for (k = 0; k < r->nemap; k++) {
        if (r->emap[k].g == a) r->emap[k].g = (uint8_t)b;
        else if (r->emap[k].g == b) r->emap[k].g = (uint8_t)a;
    }
    for (k = 0; k < r->own_n; k++) {
        int o = r->own[k].owner & 3, fl = r->own[k].owner & 0xFC;
        if (o == a) r->own[k].owner = (uint8_t)(fl | b);
        else if (o == b) r->own[k].owner = (uint8_t)(fl | a);
    }
}

int relay_primary_left(Relay *r, const char *why)
{
    int k, best = -1;
    if (!r->promote || !host_session(r)) return 0;
    for (k = 1; k < RELAY_MAX_GUESTS; k++)
        if (r->peers[k].active && r->peers[k].acked && !r->peers[k].rejoining) { best = k; break; }
    if (best < 0) return 0;
    rlog(r, "relay: player 2 (%016llx) %s; player %d (%s) takes their place", (unsigned long long)r->peers[0].id,
         why, best + 2, r->peers[best].name);
    swap_peers(r, 0, best);
    r->peers[0].zcmd = 1;
    r->session_partner = r->peers[0].id;
    if (r->env.set_partner) r->env.set_partner(r->env.u, r->peers[0].id);
    send_role(r, 0);
    drop_peer(r, best, why, 0);
    return 1;
}

/* ------------------------------------------------------------ ownership across saves */

static int store_find(Relay *r, const char *k, size_t n)
{
    int i;
    if (n >= sizeof r->store[0].key) n = sizeof r->store[0].key - 1;
    for (i = 0; i < r->store_n; i++)
        if (strlen(r->store[i].key) == n && memcmp(r->store[i].key, k, n) == 0) return i;
    return -1;
}

static void store_set(Relay *r, const char *k, size_t n, uint64_t owner)
{
    int i = store_find(r, k, n);
    if (n >= sizeof r->store[0].key) n = sizeof r->store[0].key - 1;
    if (i < 0) {
        if (!owner) return;
        if (r->store_n < RELAY_STORE_MAX) i = r->store_n++;
        else { i = r->store_next; r->store_next = (r->store_next + 1) % RELAY_STORE_MAX; }
        memcpy(r->store[i].key, k, n);
        r->store[i].key[n] = 0;
    } else if (!owner) {
        r->store[i] = r->store[--r->store_n];
        r->store_dirty = 1;
        return;
    }
    if (r->store[i].owner != owner) r->store_dirty = 1;
    r->store[i].owner = owner;
}

void relay_store_load(Relay *r, const char *text, size_t n)
{
    const char *s = text, *end = text + n;
    while (s < end) {
        const char *e = (const char *)memchr(s, '\n', (size_t)(end - s)), *sp;
        size_t ln;
        if (!e) e = end;
        ln = (size_t)(e - s);
        if (ln && s[ln - 1] == '\r') ln--;
        sp = (const char *)memchr(s, ' ', ln);
        if (sp && sp > s && s[0] != '#') {
            uint64_t id = strtoull(s, NULL, 10);
            if (id) store_set(r, sp + 1, ln - (size_t)(sp + 1 - s), id);
        }
        s = e + 1;
    }
    r->store_dirty = 0;
}

size_t relay_store_dump(Relay *r, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    used += (size_t)snprintf(out, cap, "# Fireteam: who placed what in co-op (Steam account, then the placement). Safe to delete.\n");
    for (i = 0; i < r->store_n && used + 200 < cap; i++)
        used += (size_t)snprintf(out + used, cap - used, "%llu %s\n", (unsigned long long)r->store[i].owner, r->store[i].key);
    r->store_dirty = 0;
    return used;
}

int relay_store_changed(Relay *r) { return r->store_dirty; }

/* At the start of a battle: write down whose each placement in the plan is. */
static void store_snapshot(Relay *r)
{
    PlanMsg m;
    Lines L;
    const char *ls;
    uint32_t ln;
    if (!r->lobby[3].p || !plan_parse(r->lobby[3].p, r->lobby[3].n, &m)) return;
    L.s = m.text; L.end = m.text + m.ntext;
    while (next_line(&L, &ls, &ln)) {
        if (starts(ls, ln, "g ")) {
            int o = own_find(r, ls + 2, ln - 2), s = store_find(r, ls + 2, ln - 2);
            uint64_t id = 0;
            if (o >= 0 && !(r->own[o].owner & 0xC0) && r->peers[r->own[o].owner & 3].id) id = r->peers[r->own[o].owner & 3].id;
            else if (s >= 0) id = r->store[s].owner;
            else id = r->peers[0].id;
            store_set(r, ls + 2, ln - 2, id);
        } else if (starts(ls, ln, "p ")) {
            store_set(r, ls + 2, ln - 2, 0);   /* the host's */
        }
    }
}

static int active_index(Relay *r, uint64_t id)
{
    int j;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) if (r->peers[j].active && r->peers[j].id == id) return j;
    return -1;
}

/* After continuing a campaign the game hands every carried placement to the
 * host. Give the guests' back: the ones who are here get theirs; the ones
 * who aren't leave theirs with the host, or split among the guests here. */
char **relay_restore_lines(Relay *r)
{
    PlanMsg m;
    Lines L;
    const char *ls;
    uint32_t ln;
    char **out;
    int n = 0, cap = 64, rr = 0, gone = 0, nact = active_guests(r);
    if (r->restore_pending_done || !host_session(r) || r->env.lockstep_running(r->env.u) || nact == 0) return NULL;
    if (!r->lobby[3].p || !plan_parse(r->lobby[3].p, r->lobby[3].n, &m)) return NULL;
    out = (char **)calloc((size_t)cap + 1, sizeof(char *));
    if (!out) return NULL;
    L.s = m.text; L.end = m.text + m.ntext;
    while (next_line(&L, &ls, &ln)) {
        int s, g;
        const char *key;
        uint32_t kn;
        if (starts(ls, ln, "g ")) { key = ls + 2; kn = ln - 2; g = -2; }      /* already a guest's: keep it */
        else if (starts(ls, ln, "p ")) {
            key = ls + 2; kn = ln - 2;
            s = store_find(r, key, kn);
            if (s < 0) continue;
            g = active_index(r, r->store[s].owner);
            if (g < 0) {
                gone++;
                if (!r->absent_split) continue;          /* stays the host's */
                for (g = -1; g < 0; rr++) if (r->peers[rr % RELAY_MAX_GUESTS].active) g = rr % RELAY_MAX_GUESTS;
                rr++;
                store_set(r, key, kn, r->peers[g].id);
            }
            own_set(r, key, kn, g);
        } else continue;
        if (n >= cap) {
            char **nb = (char **)realloc(out, sizeof(char *) * ((size_t)cap * 2 + 1));
            if (!nb) break;
            out = nb; cap *= 2;
        }
        out[n] = (char *)malloc(kn + 3);
        if (!out[n]) break;
        out[n][0] = 'p'; out[n][1] = ' ';
        memcpy(out[n] + 2, key, kn);
        out[n][kn + 2] = 0;
        n++;
        out[n] = NULL;
    }
    {
        int restored = 0, k;
        for (k = 0; k < n; k++) restored++;
        if (!n || (gone == 0 && restored == 0)) { free(out); r->restore_pending_done = 1; return NULL; }
    }
    /* only worth it if something actually changes hands */
    {
        int k, changes = 0;
        L.s = m.text; L.end = m.text + m.ntext;
        while (next_line(&L, &ls, &ln)) if (starts(ls, ln, "p ")) for (k = 0; k < n; k++)
            if (strlen(out[k]) == ln && memcmp(out[k], ls, ln) == 0) { changes++; break; }
        if (!changes) {
            for (k = 0; k < n; k++) free(out[k]);
            free(out);
            r->restore_pending_done = 1;
            return NULL;
        }
        rlog(r, "relay: giving %d saved placements back to their owners (%d belonged to players who aren't here: %s)",
             changes, gone, r->absent_split ? "split among the guests" : "they stay the host's");
    }
    return out;
}

void relay_restore_done(Relay *r, int ok)
{
    r->restore_pending_done = 1;
    if (ok && r->lobby[3].p) {            /* ask the host game for a fresh plan so everyone sees it */
        PlanMsg m;
        if (plan_parse(r->lobby[3].p, r->lobby[3].n, &m)) {
            uint32_t on;
            uint8_t *want = plan_build(K_PLAN_WANT, 0, 0, &m, "", 0, &on);
            if (want) { inject(r, want, on); free(want); }
        }
    }
}
