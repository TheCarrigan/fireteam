/*
 * Fireteam relay - lets 1-3 guests share one Steam co-op session with the host.
 *
 * The game only knows two players: Host (side 0) and one partner (side 1).
 * The host's game keeps talking to its real partner ("primary guest").
 * The proxy on the host fans the host's messages out to the extra guests and
 * merges what the extra guests send into the primary guest's stream, so the
 * host's game sees one partner. Every guest plays on side 1 (a shared side).
 *
 * Determinism rules this module keeps:
 *   - every peer gets every command, and runs it at the same tick
 *   - a tick's side-1 commands sort the same everywhere: each guest's local
 *     command numbers start at a different base (role 1: 0, role 2: 2^30,
 *     role 3: 2^31), so (side, seq) is unique and identical on all peers
 *   - a peer may only step to tick T once everyone has sealed T: the seal a
 *     peer receives is the minimum over all the other players
 *
 * Pure C, no Windows or Steam calls: the DLL and the Linux test both use it
 * through RelayEnv.
 */
#ifndef FIRETEAM_RELAY_H
#define FIRETEAM_RELAY_H
#include <stdint.h>
#include <stddef.h>
#include "charges.h"

/* Game message kinds (protocol 11). */
enum {
    K_HELLO = 1, K_READY = 2, K_SEAL = 3, K_CMD = 4, K_HASH = 5, K_BYE = 6, K_START = 7,
    K_SPEED = 8, K_RESUME = 9, K_PING = 10, K_PONG = 11, K_RETRY = 12, K_PLAN = 13,
    K_PLAN_EDIT = 14, K_PLAN_WANT = 15, K_WHERE = 16, K_RULES = 17, K_NOTE = 18,
    K_CURSOR = 19, K_MARK = 20, K_MENU_OFF = 21, K_MAP_WANT = 22, K_MAP_HEAD = 23,
    K_MAP_PART = 24, K_MAP_ACK = 25,
    /* Fireteam's own kinds; the game never sends these */
    K_ZROLE = 0xC0,     /* host -> guest: u8 role, u32 magic, u8 guests */
    K_ZROLE_ACK = 0xC1, /* guest -> host: u8 role, u32 magic */
    K_ZROSTER = 0xC2,   /* host -> guest: u8 count, then {u8 role, u8 len, name} */
    K_ZCMD = 0xC4,      /* another guest's Cmd (same payload as Cmd) */
    K_ZCURSOR = 0xD3,   /* another player's Cursor: u8 role, then the Cursor payload */
    K_ZPLANSEQ = 0xC5,  /* host -> guest, just before a Plan: u32 seq, u32 plan a, u32 plan b */
    K_ZINCL = 0xC6,     /* host -> rejoined guest: u64 seal; you're in step, stamp commands past it */
    K_ZLOAD = 0xC7,     /* host -> guest: who bought which loadout levels (charges.h) */
    K_ZMARK = 0xD4,     /* another player's ping: u8 role, then the Mark payload */
    K_ZMENU = 0xD5      /* another guest's Menu_Off (same payload) */
};

#define RELAY_MAGIC 0x324D525Au   /* "ZRM2" */
#define RELAY_MAX_GUESTS 3
#define ROLE_SEQ_BASE(role) ((uint32_t)((role) <= 1 ? 0u : ((uint32_t)((role) - 1)) << 30))

typedef struct RelayEnv {
    void *u;
    /* send bytes to a Steam user (reliable, channel 0) */
    void (*send)(void *u, uint64_t to, const uint8_t *p, uint32_t n);
    uint64_t (*now_ms)(void *u);
    void (*log)(void *u, const char *msg);
    /* game state, read live */
    int (*session_up)(void *u);       /* Steam link kind and state Up */
    int (*am_host)(void *u);          /* my side is Host */
    uint64_t (*partner)(void *u);     /* the game's partner SteamID64 */
    int (*lockstep_running)(void *u);
    /* game fields the relay adjusts around handler calls */
    uint8_t *lockstep_side;   /* my side as stamped on commands */
    uint32_t *remote_seq;     /* next expected remote command number */
    uint32_t *local_seq;      /* next local command number */
    uint8_t *my_side;         /* Host/Guest */
    uint8_t *desync_flag;     /* set by the game when a remote command is refused */
    void (*set_partner)(void *u, uint64_t id);   /* point the game's partner at someone else */
    void (*tag_ping)(void *u, int role);         /* mark the newest ping as from player role+1 */
    /* battle stock (guest side), all optional */
    float *stock;             /* my side's battle stock, CH_STOCK floats */
    float *pending;           /* the game's "waiting to run" count per entry, CH_STOCK floats */
    uint64_t *tick;           /* the lockstep tick that has run */
    /* planning (host side), optional: the guests' side's skill points, or -1
     * if unknown; fills the skill point cost of one level of each item */
    int64_t (*loadout_sp)(void *u, int64_t cost[CH_ITEMS]);
} RelayEnv;

typedef struct {
    uint8_t *p; uint32_t n;
} RelayBuf;
typedef struct { RelayBuf *b; int n, cap; size_t bytes; } RelayList;

typedef struct { int on; float x, y; } RelayCursor;

#define RELAY_OWN_MAX 1024
#define RELAY_EMAP_MAX 256
#define RELAY_PEND_MAX 64
typedef struct { const uint8_t *key; uint32_t nkey; uint8_t flag; const char *text; uint32_t ntext; uint32_t a, b; } PlanMsg;
typedef struct { char key[160]; uint16_t n; uint8_t owner; } OwnRec;
typedef struct { uint32_t own; float delta; int8_t dl[CH_ITEMS]; } PendEdit;
typedef struct { uint32_t seq; float base; uint32_t ack; uint8_t items[CH_ITEMS]; uint8_t has_items; } PlanRec;
#define RELAY_LV_MAX 8
typedef struct { uint64_t id; uint8_t lv[CH_ITEMS]; } LvRec;   /* loadout levels a player bought */
typedef struct { uint32_t seq, a, b; } SeqNote;
#define RELAY_HIST_MAX 256
#define RELAY_REC_MAX 128
typedef struct { uint32_t merged, own; uint8_t g; } EditMap;
typedef struct {
    uint32_t last_own, forced_ack, act_floor;
    PendEdit hist[RELAY_HIST_MAX]; int nhist;   /* every edit's spend, as the guest saw it */
    PlanRec rec[RELAY_REC_MAX]; int nrec;       /* plans sent to it: what money and acks they carried */
    uint32_t seq;
    float entitled;
} GuestPlan;
typedef struct { float x, y; const char *name; int role; } RelayCursorOut;

typedef struct {
    uint64_t id;
    int active;         /* Hello accepted, receives the fan-out */
    int acked;          /* its Fireteam answered the role message */
    uint64_t joined_ms, last_rx_ms;
    uint64_t seal[2];   /* latest Seal it sent */
    uint64_t sent[2];   /* latest Seal we sent it */
    RelayBuf ready;     /* latest Ready it sent */
    char name[33];      /* Steam name from its Hello */
    int zcmd;           /* its commands reach the host game as another player's (not native) */
    int rejoining;      /* joined mid-battle and still catching up: nobody waits for it */
    uint64_t last_cmd_tick;
    int map_state;      /* 0 none, 1 asked for the map, 2 receiving the current transfer */
    uint64_t map_acked;
    uint8_t seq_role;   /* the role its command numbers come from this battle (0: index + 1) */
} RelayPeer;

#define RELAY_STORE_MAX 4096
typedef struct { char key[160]; uint64_t owner; } OwnStore;

typedef struct Relay {
    RelayEnv env;
    int max_guests;                /* from max_players - 1 */
    int allow_rejoin, promote, absent_split;   /* settings */
    /* host side: peers[0] is the game's partner, 1..2 are extra guests */
    RelayPeer peers[RELAY_MAX_GUESTS];
    uint64_t host_seal[2];
    uint64_t session_partner;      /* partner the state below belongs to */
    RelayBuf lobby[6];             /* latest Hello, Rules, Where, Plan, Speed, Ready from the host */
    uint64_t hash_tick[64], hash_val[64];
    /* map transfer kept for every guest that wants it */
    RelayBuf map_head, map_where;
    RelayList map_parts;
    uint64_t map_acked_sent;
    /* battle so far, for a player who rejoins */
    RelayBuf start;
    RelayList history;
    uint64_t max_seal_out;
    uint64_t gone[8]; int ngone;   /* players who left: their Steam events are hidden from the game */
    /* who owned what, by Steam account, across saves */
    OwnStore store[RELAY_STORE_MAX]; int store_n, store_next;
    int restore_pending_done;
    /* guest side */
    int role;                      /* 0 unknown, 1 primary, 2-3 extra */
    uint64_t role_host;
    /* names: index 0 host, 1-3 guests by role */
    char names[RELAY_MAX_GUESTS + 1][33];
    char label[40];                /* what the game should show as its partner */
    int label_dirty;
    int label_changed;             /* the game's partner name is ours, not its own */
    RelayCursor cursors[RELAY_MAX_GUESTS + 1];   /* by role, 0 = host */
    /* planning with several guests (plan.inc) */
    int plan_fix;                  /* settings: renumber edits and fix money */
    int protect_refunds, budgets, lock_loadout;
    int personal_loadouts, personal_charges, max_picks;   /* settings */
    LvRec lvr[RELAY_LV_MAX]; int nlvr, lvr_next;
    uint8_t items[CH_ITEMS]; int has_items;   /* the guests' side's whole loadout, as the host last sent it */
    int zload_dirty;
    Charges ch;                    /* guest side: my share of the battle stock */
    int plan_active;
    GuestPlan gp[RELAY_MAX_GUESTS];
    EditMap emap[RELAY_EMAP_MAX]; int nemap;
    uint32_t merged;
    float pool; int has_pool;
    RelayBuf last_plan;
    OwnRec own[RELAY_OWN_MAX]; int own_n, own_next;
    uint8_t *repl; uint32_t repl_n;
    RelayBuf inject[8]; int inject_n;   /* messages Fireteam hands to its own game */
    unsigned long refused_edits;
    int store_dirty;
    /* pings: who sent each one the game is about to add */
    uint8_t markq[32]; int markn;
    /* guest side: rejoining a battle */
    int rejoined, included;
    uint64_t incl_seal;
    /* guest side: which plan my game last applied */
    SeqNote seqq[16]; int nseqq;
    uint32_t cur_seq;
    /* stats */
    unsigned long relayed_cmds, hash_checks, hash_bad, refused_cmds;
} Relay;

void relay_init(Relay *r, const RelayEnv *env);

/* Host game is sending p to `to`. Returns 1 if the relay sent it (possibly
 * rewritten, possibly to several peers) and the caller must not send it. */
int relay_outgoing(Relay *r, uint64_t to, const uint8_t *p, uint32_t n);

/* A message from `from` arrived. Returns 0 to drop it, 1 to give it to the
 * game. *deliver_as is the sender the game should see; p may be rewritten in
 * place (same length). */
int relay_incoming(Relay *r, uint64_t from, uint8_t *p, uint32_t n, uint64_t *deliver_as);

/* After relay_incoming returned 1: a rebuilt message to give the game in
 * place of p (malloc'd; the caller frees it), or NULL to give it p. */
uint8_t *relay_replacement(Relay *r, uint32_t *n);

/* Steam asked whether to accept a session from `who`. Returns 1 if the relay
 * wants it accepted (the game ignores extra guests itself). */
int relay_session_request(Relay *r, uint64_t who, int is_lobby_member);
void relay_session_failed(Relay *r, uint64_t who);

/* Call every frame (timeouts, link-down cleanup). */
void relay_tick(Relay *r);

/* Wraps the game's message handler. `call` runs the game's real handler. */
typedef void (*relay_call_fn)(void *c, const uint8_t *p, size_t n);
void relay_handle(Relay *r, const uint8_t *p, size_t n, relay_call_fn call, void *c);

/* Call before the game stamps a local command. */
void relay_before_stamp(Relay *r);

/* Guest: may this battle command (the bytes the game is about to stamp) be
 * sent? 0 = it's past my share of the stock; don't stamp it. */
int relay_cmd_allowed(Relay *r, const uint8_t *d, uint32_t n);
/* Guest: the game stamped my command for `tick` with number `seq`. */
void relay_cmd_stamped(Relay *r, uint64_t tick, uint32_t seq, const uint8_t *d, uint32_t n);
/* Call every frame on guests too (my share of the stock, on the buttons). */
void relay_frame(Relay *r);

/* Guest: still catching up after rejoining? (Don't let the game stamp commands.) */
int relay_catching_up(Relay *r, uint64_t my_seal);

/* Host: player 2 has left. Returns 1 if another guest took their place (the
 * caller then hides the leaving from the game). */
int relay_primary_left(Relay *r, const char *why);

/* Host: should this Steam event about `who` be hidden from the game? */
int relay_hide_event(Relay *r, uint64_t who);

/* Who owned what, across saves (host). Store lines: "<steamid64> <thing>". */
void relay_store_load(Relay *r, const char *text, size_t n);
size_t relay_store_dump(Relay *r, char *out, size_t cap);
int relay_store_changed(Relay *r);
/* Lines to give back to guests after continuing a campaign ("p <thing>"
 * strings, malloc'd, NULL-terminated array), or NULL if there's nothing. */
char **relay_restore_lines(Relay *r);
void relay_restore_done(Relay *r, int ok);

int relay_guest_count(const Relay *r);

/* The partner name the game should show (everyone else, comma separated), or
 * NULL if nothing changed since the last call. Only set with 3+ players; with
 * 2 it returns the real partner's name once to undo an earlier change. */
const char *relay_take_label(Relay *r);

/* Cursors this game can't draw itself: everyone but me and my native partner.
 * Returns how many were written to out (at most RELAY_MAX_GUESTS). */
int relay_extra_cursors(Relay *r, RelayCursorOut *out);

/* The name the game should put on its native partner's cursor. */
const char *relay_partner_name(Relay *r);

#endif
