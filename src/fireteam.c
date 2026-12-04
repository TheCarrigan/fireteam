/*
 * Fireteam v0.2 - 3-4 player co-op mod for Zombies Aren't Real.
 *
 * This is a proxy steam_api64.dll. The game's real DLL is renamed to
 * steam_api64_o.dll; every Steam export is forwarded to it (see exports.def),
 * except the handful wrapped below.
 *
 * v0.2 adds the relay (relay.c): over Steam co-op, the host passes messages
 * between up to three guests, who all play the Guest side together.
 * It also:
 *   - blocks leaderboard score uploads and achievement unlocks (configurable)
 *   - raises the Steam lobby member limit (configurable, 2-4)
 *   - optionally lets the exe be started directly (for running 2-3 local copies)
 *   - checks the game build, finds the co-op functions by byte signature and logs them
 *   - logs co-op traffic in both directions (message kind + size)
 *
 * Only our own code is in this file. It contains no game code.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "MinHook.h"
#include "relay.h"

#define FIRETEAM_VERSION "0.7"
#define GAME_APP_ID    "5185890"

/* ------------------------------------------------------------------ config */

static struct {
    int max_players;        /* lobby member limit, 2..4 */
    int block_leaderboards; /* 1 = never upload scores */
    int block_achievements; /* 1 = never unlock achievements / store stats */
    int direct_launch;      /* 1 = allow starting the exe without Steam relaunching it */
    int log_traffic;        /* 0 = off, 1 = all but Cursor/Ping/Pong, 2 = everything */
    int hooks_enabled;      /* 0 = export wrappers only, no code hooks */
    int relay;              /* 1 = let extra guests join Steam co-op (needs hooks) */
    int menu_label;         /* 1 = add "Fireteam loaded" to the menu's version text */
    int show_names;         /* 1 = the co-op partner text lists every other player */
    int show_cursors;       /* 1 = draw every player's cursor, not just the game's one partner */
    int capture_plans;      /* 1 = write planning messages' text to the log */
    int fix_planning;       /* 1 = keep several guests' planning in step (edit numbers, money) */
    int protect_refunds;    /* 1 = a guest can't refund what another guest placed */
    int personal_budgets;   /* 1 = each guest spends at most their share of the guest money */
    int lock_loadout;       /* 1 = only player 2 changes the guests' loadout */
    int allow_rejoin;       /* 1 = a player can rejoin a battle in progress */
    int promote_guest;      /* 1 = if player 2 leaves, player 3 takes their place */
    int absent_split;       /* 1 = an absent player's saved placements are split among the guests (0: host) */
    int ping_colours;       /* 1 = pings in each player's colour */
    int keep_owners;        /* 1 = remember who placed what across saves */
    int personal_loadouts;  /* 1 = each guest buys their own loadout levels; levels add up */
    int personal_charges;   /* 1 = each guest uses only their share of the battle stock */
    int max_abilities;      /* different abilities on the battle bar (first come, first served) */
} cfg = { 4, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 7 };

static wchar_t g_game_dir[MAX_PATH];

/* [fireteam] in the ini, or [zarmod] in one from before the rename */
#define INI(key, def) GetPrivateProfileIntW(L"fireteam", key, GetPrivateProfileIntW(L"zarmod", key, def, ini), ini)

static void load_config(void)
{
    wchar_t ini[MAX_PATH];
    _snwprintf(ini, MAX_PATH, L"%ls\\fireteam.ini", g_game_dir);
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES)      /* before 0.7 the mod was zarmod */
        _snwprintf(ini, MAX_PATH, L"%ls\\zarmod.ini", g_game_dir);
    cfg.max_players        = INI(L"max_players", cfg.max_players);
    cfg.block_leaderboards = INI(L"block_leaderboards", cfg.block_leaderboards);
    cfg.block_achievements = INI(L"block_achievements", cfg.block_achievements);
    cfg.direct_launch      = INI(L"direct_launch", cfg.direct_launch);
    cfg.log_traffic        = INI(L"log_traffic", cfg.log_traffic);
    cfg.hooks_enabled      = INI(L"hooks_enabled", cfg.hooks_enabled);
    cfg.relay              = INI(L"relay", cfg.relay);
    cfg.menu_label         = INI(L"menu_label", cfg.menu_label);
    cfg.show_names         = INI(L"show_names", cfg.show_names);
    cfg.show_cursors       = INI(L"show_cursors", cfg.show_cursors);
    cfg.capture_plans      = INI(L"capture_plans", cfg.capture_plans);
    cfg.fix_planning       = INI(L"fix_planning", cfg.fix_planning);
    cfg.protect_refunds    = INI(L"protect_refunds", cfg.protect_refunds);
    cfg.personal_budgets   = INI(L"personal_budgets", cfg.personal_budgets);
    cfg.lock_loadout       = INI(L"lock_loadout", cfg.lock_loadout);
    cfg.allow_rejoin       = INI(L"allow_rejoin", cfg.allow_rejoin);
    cfg.promote_guest      = INI(L"promote_guest", cfg.promote_guest);
    cfg.absent_split       = INI(L"absent_owners_split", cfg.absent_split);
    cfg.ping_colours       = INI(L"ping_colours", cfg.ping_colours);
    cfg.keep_owners        = INI(L"keep_owners", cfg.keep_owners);
    cfg.personal_loadouts  = INI(L"personal_loadouts", cfg.personal_loadouts);
    cfg.personal_charges   = INI(L"personal_charges", cfg.personal_charges);
    cfg.max_abilities      = INI(L"max_abilities", cfg.max_abilities);
    if (cfg.max_players < 2) cfg.max_players = 2;
    if (cfg.max_players > 4) cfg.max_players = 4;
}

/* ------------------------------------------------------------------ logging */

static FILE *g_log;
static CRITICAL_SECTION g_log_cs;
static LARGE_INTEGER g_qpf, g_t0;

static void log_open(void)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    SYSTEMTIME st;
    _snwprintf(dir, MAX_PATH, L"%ls\\logs", g_game_dir);
    CreateDirectoryW(dir, NULL);
    GetLocalTime(&st);
    _snwprintf(path, MAX_PATH, L"%ls\\fireteam-%04d%02d%02d-%02d%02d%02d-%lu.txt", dir,
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
    g_log = _wfopen(path, L"w");
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_t0);
}

static void zlog(const char *fmt, ...)
{
    LARGE_INTEGER now;
    va_list ap;
    if (!g_log) return;
    EnterCriticalSection(&g_log_cs);
    QueryPerformanceCounter(&now);
    fprintf(g_log, "%09.3f  ", (double)(now.QuadPart - g_t0.QuadPart) / (double)g_qpf.QuadPart);
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_log_cs);
}

/* ------------------------------------------------------------------ real steam_api64 */

static HMODULE g_real;

static FARPROC real_proc(const char *name)
{
    if (!g_real) {
        wchar_t path[MAX_PATH];
        _snwprintf(path, MAX_PATH, L"%ls\\steam_api64_o.dll", g_game_dir);
        g_real = LoadLibraryW(path);
        if (!g_real) {
            zlog("FATAL: could not load steam_api64_o.dll (error %lu)", GetLastError());
            return NULL;
        }
    }
    return GetProcAddress(g_real, name);
}

/* ------------------------------------------------------------------ build check */

#include "builds.h"

static int g_build_ok;
static int g_stock_ok;          /* the battle stock and its command table are as charges.c expects */
static const Build *g_build;
static void *g_func_addr[NFUNCS];
static void *g_field_addr[NFIELDS];

static int section_range(HMODULE mod, const char *name, uint8_t **start, size_t *size)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((uint8_t *)mod + dos->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int i;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (strncmp((char *)sec[i].Name, name, 8) == 0) {
            *start = (uint8_t *)mod + sec[i].VirtualAddress;
            *size = sec[i].Misc.VirtualSize;
            return 1;
        }
    }
    return 0;
}

static int find_bytes(uint8_t *base, size_t size, const char *needle, size_t len)
{
    size_t off;
    for (off = 0; off + len <= size; off++)
        if (memcmp(base + off, needle, len) == 0) return 1;
    return 0;
}

static void scan_game(void)
{
    uint8_t *exe = (uint8_t *)GetModuleHandleW(NULL);
    uint8_t *rdata;
    size_t rdata_size;
    unsigned b, i, j;

    if (!section_range((HMODULE)exe, ".rdata", &rdata, &rdata_size)) {
        zlog("build check: could not read the exe; code hooks disabled");
        return;
    }
    for (b = 0; b < NBUILDS; b++)
        if (find_bytes(rdata, rdata_size, g_builds[b].git, strlen(g_builds[b].git) + 1)) { g_build = &g_builds[b]; break; }
    if (!g_build) {
        zlog("build check: this game build isn't one Fireteam knows; code hooks and the menu label are off.");
        zlog("  supported:");
        for (b = 0; b < NBUILDS; b++) zlog("    %s (%s)", g_builds[b].git, g_builds[b].version);
        return;
    }
    zlog("build check: %s (%s) - supported", g_build->git, g_build->version);
    for (i = 0; i < NFUNCS; i++) {
        const BuildFunc *f = &g_build->funcs[i];
        if (memcmp(exe + f->rva, f->head, 16) != 0) { zlog("  %s: code differs from what Fireteam expects; code hooks off", f->name); return; }
        g_func_addr[i] = exe + f->rva;
    }
    for (i = 0; i < NFIELDS; i++) {
        const BuildField *f = &g_build->fields[i];
        for (j = 0; j < NFUNCS; j++) if (strcmp(g_build->funcs[j].name, f->func) == 0) break;
        if (j == NFUNCS || !refers_to(exe + g_build->funcs[j].rva, g_build->funcs[j].size, exe + f->rva)) {
            zlog("  field %s: not where Fireteam expects; code hooks off", f->name);
            return;
        }
        g_field_addr[i] = exe + f->rva;
    }
    for (i = 0; i < NSPCOST; i++) {
        for (j = 0; j < NFUNCS; j++) if (strcmp(g_build->funcs[j].name, "sp_spent") == 0) break;
        if (j == NFUNCS || !refers_to(exe + g_build->funcs[j].rva, g_build->funcs[j].size, exe + g_build->sp_cost[i])) {
            zlog("  skill point cost %u: not where Fireteam expects; code hooks off", i);
            return;
        }
    }
    g_build_ok = 1;
    zlog("build check: all %d functions and %d fields verified", NFUNCS, NFIELDS);
    {
        const uint64_t *kt = NULL;
        for (i = 0; i < NFIELDS; i++) if (!strcmp(g_build->fields[i].name, "kind_stock")) kt = (const uint64_t *)g_field_addr[i];
        g_stock_ok = kt != NULL;
        for (i = 0; kt && i < CH_KINDS; i++)
            if (kt[i] != (uint64_t)(ch_kind_stock[i] < 0 ? 0 : ch_kind_stock[i])) g_stock_ok = 0;
        if (!g_stock_ok) zlog("  battle stock table differs from what Fireteam expects; personal charges off");
    }
}

static void *target(const char *name)
{
    unsigned i;
    if (!g_build) return NULL;
    for (i = 0; i < NFUNCS; i++)
        if (strcmp(g_build->funcs[i].name, name) == 0) return g_func_addr[i];
    return NULL;
}

static void *field(const char *name)
{
    unsigned i;
    if (!g_build) return NULL;
    for (i = 0; i < NFIELDS; i++)
        if (strcmp(g_build->fields[i].name, name) == 0) return g_field_addr[i];
    return NULL;
}

/* ------------------------------------------------------------------ main menu label */

/* Memory within 2 GB of the exe, so the game's rip-relative lea can reach it. */
static uint8_t *alloc_near(uint8_t *near_addr, size_t size)
{
    SYSTEM_INFO si;
    uintptr_t gran, start, a;
    GetSystemInfo(&si);
    gran = si.dwAllocationGranularity;
    start = ((uintptr_t)near_addr) & ~(gran - 1);
    for (a = gran; a < 0x70000000u; a += gran) {
        uint8_t *p;
        if (start > a && (p = VirtualAlloc((void *)(start - a), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) return p;
        if ((p = VirtualAlloc((void *)(start + 0x10000000u + a), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) return p;
    }
    return NULL;
}

static int patch_code(uint8_t *at, const void *bytes, size_t n)
{
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(at, bytes, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return 1;
}

static void patch_menu_label(void)
{
    uint8_t *exe = (uint8_t *)GetModuleHandleW(NULL), *text;
    size_t vlen, n;
    unsigned k, ok = 0;
    char label[128];
    DWORD old;
    if (!cfg.menu_label || !g_build_ok) return;
    vlen = strlen(g_build->version);
    n = (size_t)_snprintf(label, sizeof label, "%s + Fireteam " FIRETEAM_VERSION " loaded", g_build->version);
    if (n >= sizeof label) return;
    /* check every site before changing any */
    for (k = 0; k < NLABELS; k++) {
        const BuildLabel *L = &g_build->labels[k];
        uint8_t *lea = exe + L->lea_rva;
        int32_t disp;
        uint32_t len0, len1;
        memcpy(&disp, lea + 3, 4);
        memcpy(&len0, exe + L->len_rva[0], 4);
        memcpy(&len1, exe + L->len_rva[1], 4);
        if (lea[0] != 0x48 || lea[1] != 0x8D || memcmp(lea + 7 + disp, g_build->version, vlen) != 0 || len0 != vlen || len1 != vlen) {
            zlog("menu label: drawing code differs from what Fireteam expects; label off");
            return;
        }
    }
    text = alloc_near(exe, 4096);
    if (!text) { zlog("menu label: no memory near the game; label off"); return; }
    memcpy(text, label, n + 1);
    VirtualProtect(text, 4096, PAGE_READONLY, &old);
    for (k = 0; k < NLABELS; k++) {
        const BuildLabel *L = &g_build->labels[k];
        uint8_t *lea = exe + L->lea_rva;
        int64_t d = (int64_t)(text - (lea + 7));
        int32_t disp = (int32_t)d;
        uint32_t len = (uint32_t)n;
        if (d != disp) continue;
        if (patch_code(exe + L->len_rva[0], &len, 4) && patch_code(exe + L->len_rva[1], &len, 4) && patch_code(lea + 3, &disp, 4)) ok++;
    }
    zlog("menu label: \"%s\" (%u of %u places)", label, ok, (unsigned)NLABELS);
}

/* ------------------------------------------------------------------ traffic logging hooks */

/* An Odin slice of bytes, passed by pointer under the Windows x64 ABI. */
typedef struct { const uint8_t *data; int64_t len; } OdinBytes;
typedef void (*msg_fn)(OdinBytes *msg, void *ctx);

static const char *MSG_NAMES[] = {
    "None", "Hello", "Ready", "Seal", "Cmd", "Hash", "Bye", "Start", "Speed", "Resume",
    "Ping", "Pong", "Retry", "Plan", "Plan_Edit", "Plan_Want", "Where", "Rules", "Note",
    "Cursor", "Mark", "Menu_Off", "Map_Want", "Map_Head", "Map_Part", "Map_Ack"
};

/* Plan / Plan_Edit / Plan_Want: u32, u32, u32 n1 + key, u8 flag, u32 n2 + text.
 * Logged in full so planning edits can be studied (capture_plans=1). */
static void log_plan_text(const uint8_t *p, int64_t n)
{
    uint32_t n1, n2;
    const uint8_t *t;
    char line[200];
    int64_t i, k = 0, lines = 0;
    if (n < 13) return;
    memcpy(&n1, p + 9, 4);
    if ((int64_t)n1 + 18 > n) { zlog("    (no text part)"); return; }
    memcpy(&n2, p + 14 + n1, 4);
    if ((int64_t)n1 + 18 + n2 > n) { zlog("    (text part cut off)"); return; }
    t = p + 18 + n1;
    { uint32_t a, b; memcpy(&a, p + 1, 4); memcpy(&b, p + 5, 4);
      zlog("    head %u %u, key %u bytes, flag %u, text %u bytes:", a, b, n1, p[13 + n1], n2); }
    for (i = 0; i <= (int64_t)n2 && lines < 400; i++) {
        uint8_t c = i < (int64_t)n2 ? t[i] : '\n';
        if (c == '\n' || k >= (int64_t)sizeof line - 5) {
            line[k] = 0;
            if (k) zlog("    | %s", line);
            k = 0; lines++;
            if (c == '\n') continue;
        }
        if (c == '\r') continue;
        if (c >= 32 && c < 127) line[k++] = (char)c;
        else k += snprintf(line + k, sizeof line - (size_t)k, "\\x%02x", c);
    }
}

static void log_msg(const char *dir, const OdinBytes *m)
{
    unsigned kind;
    if (!cfg.log_traffic || !m || m->len < 1 || !m->data) return;
    kind = m->data[0];
    if (cfg.log_traffic < 2 && (kind == 10 || kind == 11 || kind == 19)) return; /* Ping, Pong, Cursor */
    if (kind < sizeof(MSG_NAMES) / sizeof(MSG_NAMES[0])) {
        if ((kind == 3 || kind == 5) && m->len >= 17) {        /* Seal, Hash: u64 tick + u64 */
            uint64_t a, b; memcpy(&a, m->data + 1, 8); memcpy(&b, m->data + 9, 8);
            zlog("%s %-9s %5lld bytes  tick %llu  value %016llx", dir, MSG_NAMES[kind], (long long)m->len,
                 (unsigned long long)a, (unsigned long long)b);
        } else if (kind == 4 && m->len >= 13) {                   /* Cmd: u64 tick + u32 seq */
            uint64_t t; uint32_t s; memcpy(&t, m->data + 1, 8); memcpy(&s, m->data + 9, 4);
            zlog("%s %-9s %5lld bytes  tick %llu  seq %u", dir, MSG_NAMES[kind], (long long)m->len,
                 (unsigned long long)t, s);
        } else {
            zlog("%s %-9s %5lld bytes", dir, MSG_NAMES[kind], (long long)m->len);
            if (cfg.capture_plans && kind >= 13 && kind <= 15) log_plan_text(m->data, m->len);
        }
    } else {
        zlog("%s kind %u %lld bytes", dir, kind, (long long)m->len);
    }
}

static msg_fn orig_link_send, orig_coop_handle;
typedef uint64_t (*stamp_fn)(char single, int64_t *bytes, int64_t delay, void *ctx);
static stamp_fn orig_stamp;

#define GAME_U8(n)  (*(volatile uint8_t *)field(n))
#define GAME_U64(n) (*(volatile uint64_t *)field(n))
#define GAME_PTR(n) (*(void *volatile *)field(n))


/* ------------------------------------------------------------------ extra players' cursors */

/* The game draws its one partner's cursor in a block of code inside each draw
 * function. Fireteam sends that block round again once per extra player, with
 * the cursor position, name (and Guest colour) swapped in, then puts the
 * game's own values back. */

static Relay g_relay;
static int g_relay_on;

#include "detour.h"

static volatile uint8_t *g_again;           /* set by cursor_end: draw the block once more */

/* Colours for players 3 and 4 (player 2 keeps the game's guest colour, the
 * host its host colour): RGBA 0-1, the way the game stores coop.guest_color. */
static const float g_role_color[RELAY_MAX_GUESTS + 1][4] = {
    { 0, 0, 0, 0 }, { 0, 0, 0, 0 },
    { 90 / 255.0f, 220 / 255.0f, 120 / 255.0f, 1.0f },     /* player 3: green */
    { 200 / 255.0f, 110 / 255.0f, 255 / 255.0f, 1.0f },    /* player 4: purple */
};
static struct {
    int idx, n, swapped;
    uint8_t flag, side;
    uint32_t x, y;
    float color[4];
    uint8_t *name; uint64_t len;
    RelayCursorOut list[RELAY_MAX_GUESTS];
    char names[RELAY_MAX_GUESTS][33];
    char native[33];
} g_cs;

static int coop_drawing(void)
{
    return GAME_U8("coop_state") == 2 && GAME_U8("hello_done") && GAME_U64("screen_mode") == 2 &&
           GAME_U64("overlay") == 0 && GAME_U8("plan_desync") == 0;
}

static void name_save(void)
{
    uint64_t *gp = (uint64_t *)field("partner_name");
    if (g_cs.swapped) return;
    g_cs.name = (uint8_t *)(uintptr_t)gp[0];
    g_cs.len = gp[1];
    g_cs.swapped = 1;
}

static void name_show(const char *s)
{
    uint64_t *gp = (uint64_t *)field("partner_name");
    gp[0] = (uint64_t)(uintptr_t)s;
    gp[1] = strlen(s);
}

static void name_restore(void)
{
    uint64_t *gp = (uint64_t *)field("partner_name");
    if (!g_cs.swapped) return;
    gp[0] = (uint64_t)(uintptr_t)g_cs.name;
    gp[1] = g_cs.len;
    g_cs.swapped = 0;
}

/* Block start: the native partner's cursor gets its own name, not the list. */
static void cursor_begin(void)
{
    const char *pn;
    if (!g_relay_on || !g_relay.label_changed) return;
    pn = relay_partner_name(&g_relay);
    if (!pn || !pn[0]) return;
    name_save();
    snprintf(g_cs.native, sizeof g_cs.native, "%s", pn);
    name_show(g_cs.native);
}

/* Block end: go round again for the next extra player, or put everything back. */
static void cursor_end(void)
{
    uint8_t *cur = (uint8_t *)field("cursor");     /* u8 shown, f32 x at +4, f32 y at +8 */
    uint8_t *side = (uint8_t *)field("my_side");
    *g_again = 0;
    if (g_cs.idx == 0) {
        g_cs.n = (g_relay_on && coop_drawing()) ? relay_extra_cursors(&g_relay, g_cs.list) : 0;
        if (g_cs.n == 0) { name_restore(); return; }
        g_cs.flag = cur[0];
        memcpy(&g_cs.x, cur + 4, 4);
        memcpy(&g_cs.y, cur + 8, 4);
        g_cs.side = *side;
        memcpy(g_cs.color, field("guest_color"), 16);
        name_save();
    }
    if (g_cs.idx < g_cs.n) {
        RelayCursorOut *c = &g_cs.list[g_cs.idx];
        snprintf(g_cs.names[g_cs.idx], 33, "%s", c->name);
        cur[0] = 1;
        memcpy(cur + 4, &c->x, 4);
        memcpy(cur + 8, &c->y, 4);
        *side = 0;                                  /* "my partner is a guest": guest colour */
        memcpy(field("guest_color"), c->role >= 2 ? g_role_color[c->role] : g_cs.color, 16);
        name_show(g_cs.names[g_cs.idx]);
        g_cs.idx++;
        *g_again = 1;
        return;
    }
    cur[0] = g_cs.flag;
    memcpy(cur + 4, &g_cs.x, 4);
    memcpy(cur + 8, &g_cs.y, 4);
    *side = g_cs.side;
    memcpy(field("guest_color"), g_cs.color, 16);
    name_restore();
    g_cs.idx = 0;
}

/* ------------------------------------------------------------------ ping colours */

static float g_ping_orig[2][4];
static int g_ping_saved;

static void ping_each(uint8_t *flag)       /* flag: the ping's flag byte; Fireteam's tag is the next byte */
{
    float *host = (float *)field("host_color"), *guest = (float *)field("guest_color");
    int tag;
    if (!g_ping_saved) { memcpy(g_ping_orig[0], host, 16); memcpy(g_ping_orig[1], guest, 16); g_ping_saved = 1; }
    tag = flag ? flag[1] : 0;
    if (tag < 1 || tag > RELAY_MAX_GUESTS + 1) {
        memcpy(host, g_ping_orig[0], 16);
        memcpy(guest, g_ping_orig[1], 16);
    } else {
        int role = tag - 1;
        const float *c = role == 0 ? g_ping_orig[0] : role == 1 ? g_ping_orig[1] : g_role_color[role];
        memcpy(host, c, 16);
        memcpy(guest, c, 16);
    }
}

static void ping_done(void)
{
    if (!g_ping_saved) return;
    memcpy(field("host_color"), g_ping_orig[0], 16);
    memcpy(field("guest_color"), g_ping_orig[1], 16);
    g_ping_saved = 0;
}

static void patch_pings(void)
{
    uint8_t *exe = (uint8_t *)GetModuleHandleW(NULL), *code;
    uint8_t j[NHOOKSITES][16];
    unsigned k;
    DWORD old;
    Emit e;
    if (!cfg.ping_colours || !g_build_ok || !g_relay_on) return;
    for (k = 0; k < NHOOKSITES; k++) {
        const BuildHookSite *h = &g_build->hook_sites[k];
        if (memcmp(exe + h->at, h->bytes, h->len) != 0) { zlog("pings: drawing code differs; ping colours off"); return; }
    }
    if (!(code = alloc_near(exe, 4096))) { zlog("pings: no memory near the game; ping colours off"); return; }
    VirtualProtect(code, 4096, PAGE_EXECUTE_READWRITE, &old);
    e.p = code; e.n = 0;
    if (!detour_simple(&e, exe + g_build->hook_sites[0].at, g_build->hook_sites[0].len, (void (*)(void))ping_each, 1, j[0]) ||
        !detour_simple(&e, exe + g_build->hook_sites[1].at, g_build->hook_sites[1].len, ping_done, 0, j[1])) {
        zlog("pings: could not build the patch; ping colours off");
        return;
    }
    VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), code, e.n);
    if (!patch_code(exe + g_build->hook_sites[1].at, j[1], g_build->hook_sites[1].len) ||
        !patch_code(exe + g_build->hook_sites[0].at, j[0], g_build->hook_sites[0].len)) {
        zlog("pings: could not patch; ping colours off");
        return;
    }
    zlog("pings: drawn in each player's colour");
}

static void patch_cursors(void)
{
    uint8_t *exe = (uint8_t *)GetModuleHandleW(NULL), *code, *data;
    unsigned k;
    DWORD old;
    Emit e;
    if (!cfg.show_cursors || !g_build_ok || !g_relay_on) return;
    for (k = 0; k < NCURSORSITES; k++) {
        const BuildCursorSite *c = &g_build->cursor_sites[k];
        if (memcmp(exe + c->start, c->start_bytes, c->start_len) != 0 || memcmp(exe + c->end, c->end_bytes, c->end_len) != 0) {
            zlog("cursors: %s drawing code differs from what Fireteam expects; extra cursors off", c->name);
            return;
        }
    }
    code = alloc_near(exe, 4096);
    data = alloc_near(exe, 4096);
    if (!code || !data) { zlog("cursors: no memory near the game; extra cursors off"); return; }
    VirtualProtect(code, 4096, PAGE_EXECUTE_READWRITE, &old);
    g_again = data;
    e.p = code; e.n = 0;
    {
        uint8_t js[NCURSORSITES][16], je[NCURSORSITES][16];
        for (k = 0; k < NCURSORSITES; k++) {          /* build every stub before touching game code */
            const BuildCursorSite *c = &g_build->cursor_sites[k];
            if (!detour_block(&e, (uint8_t *)g_again, exe + c->start, c->start_len, exe + c->end, c->end_len,
                              exe + c->restart, c->xmm13_rsp, cursor_begin, cursor_end, js[k], je[k]))
                goto fail;
        }
        VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old);
        FlushInstructionCache(GetCurrentProcess(), code, e.n);
        for (k = 0; k < NCURSORSITES; k++) {          /* end first: a lone end jump is harmless */
            const BuildCursorSite *c = &g_build->cursor_sites[k];
            if (!patch_code(exe + c->end, je[k], c->end_len) || !patch_code(exe + c->start, js[k], c->start_len)) goto fail;
            zlog("cursors: %s screen patched", c->name);
        }
    }
    return;
fail:
    zlog("cursors: could not build the patch; extra cursors off");
}

/* ------------------------------------------------------------------ relay plumbing */

static Relay g_relay;
static int g_relay_on;
static uint64_t g_lobby;                 /* my lobby, from LobbyCreated */
static uint64_t g_accept[4]; static int g_naccept;   /* sessions to accept after the callback */

typedef void (*ident_clear_fn)(void *);
typedef void (*ident_set_fn)(void *, uint64_t);
typedef uint64_t (*ident_get_fn)(const void *);
typedef int (*send_fn)(void *, const void *, const void *, uint32_t, int, int);
typedef int (*recv_fn)(void *, int, void **, int);
typedef void (*release_fn)(void *);
typedef BOOLEAN (*accept_fn)(void *, const void *);
typedef int (*nmembers_fn)(void *, uint64_t);
typedef uint64_t (*member_fn)(void *, uint64_t, int);
static ident_clear_fn p_ident_clear; static ident_set_fn p_ident_set; static ident_get_fn p_ident_get;
static send_fn p_send; static recv_fn p_recv; static release_fn p_release; static accept_fn p_accept;
static nmembers_fn p_nmembers; static member_fn p_member;

static void make_identity(uint8_t id[136], uint64_t sid)
{
    memset(id, 0, 136);
    p_ident_clear(id);
    p_ident_set(id, sid);
}

static void env_send(void *u, uint64_t to, const uint8_t *p, uint32_t n)
{
    uint8_t id[136];
    void *net = GAME_PTR("net_messages");
    (void)u;
    if (!net || !p_send) return;
    make_identity(id, to);
    if (cfg.log_traffic >= 2) zlog("relay send %u bytes kind %u to %016llx", n, p[0], (unsigned long long)to);
    p_send(net, id, p, n, 0x28 /* reliable, restart broken session */, 0);
}
static uint64_t env_now(void *u) { (void)u; return GetTickCount64(); }
static void env_log(void *u, const char *m) { (void)u; zlog("%s", m); }
static int env_up(void *u) { (void)u; return GAME_U8("link_kind") == 3 && GAME_U8("link_state") == 2; }
static int env_host(void *u) { (void)u; return GAME_U8("my_side") == 0; }
static uint64_t env_partner(void *u) { (void)u; return GAME_U64("partner"); }
static int env_running(void *u) { (void)u; return GAME_U8("running") != 0; }

static void env_set_partner(void *u, uint64_t id)
{
    (void)u;
    GAME_U64("partner") = id;
    zlog("relay: the game's partner is now %016llx", (unsigned long long)id);
}

static void env_tag_ping(void *u, int role)
{
    int64_t n = (int64_t)GAME_U64("ping_count");
    uint8_t *flags = (uint8_t *)field("ping_flags");     /* entry k's flag byte at flags + 16k; Fireteam's tag after it */
    (void)u;
    if (n < 1 || n > 8 || !flags) return;
    flags[(n - 1) * 16 + 1] = (uint8_t)(role + 1);
}

static wchar_t g_store_path[MAX_PATH];

static void store_load(void)
{
    HANDLE h;
    DWORD size, got = 0;
    char *buf;
    wchar_t old[MAX_PATH];
    _snwprintf(g_store_path, MAX_PATH, L"%ls\\fireteam_owners.txt", g_game_dir);
    _snwprintf(old, MAX_PATH, L"%ls\\zarmod_owners.txt", g_game_dir);   /* before the rename; saves go to the new name */
    h = CreateFileW(g_store_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) h = CreateFileW(old, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    size = GetFileSize(h, NULL);
    if (size != INVALID_FILE_SIZE && size < (8u << 20) && (buf = (char *)malloc(size + 1)) != NULL) {
        if (ReadFile(h, buf, size, &got, NULL)) relay_store_load(&g_relay, buf, got);
        free(buf);
        zlog("owners: loaded %d saved placements", g_relay.store_n);
    }
    CloseHandle(h);
}

static void store_save(void)
{
    size_t cap = (size_t)g_relay.store_n * 190 + 256, n;
    char *buf;
    HANDLE h;
    DWORD put;
    if (!relay_store_changed(&g_relay) || !(buf = (char *)malloc(cap))) return;
    n = relay_store_dump(&g_relay, buf, cap);
    h = CreateFileW(g_store_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        WriteFile(h, buf, (DWORD)n, &put, NULL);
        CloseHandle(h);
        zlog("owners: saved who placed what (%d placements)", g_relay.store_n);
    }
    free(buf);
}

static int64_t env_loadout_sp(void *u, int64_t cost[CH_ITEMS]);

static void relay_setup(void)
{
    RelayEnv env;
    if (!cfg.relay) { zlog("relay: off in fireteam.ini"); return; }
    p_ident_clear = (ident_clear_fn)real_proc("SteamAPI_SteamNetworkingIdentity_Clear");
    p_ident_set   = (ident_set_fn)real_proc("SteamAPI_SteamNetworkingIdentity_SetSteamID64");
    p_ident_get   = (ident_get_fn)real_proc("SteamAPI_SteamNetworkingIdentity_GetSteamID64");
    p_send        = (send_fn)real_proc("SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    p_recv        = (recv_fn)real_proc("SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    p_release     = (release_fn)real_proc("SteamAPI_SteamNetworkingMessage_t_Release");
    p_accept      = (accept_fn)real_proc("SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    p_nmembers    = (nmembers_fn)real_proc("SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
    p_member      = (member_fn)real_proc("SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
    if (!p_ident_clear || !p_ident_set || !p_ident_get || !p_send || !p_recv || !p_release || !p_accept || !p_nmembers || !p_member) {
        zlog("relay: Steam functions missing; relay off");
        return;
    }
    memset(&env, 0, sizeof env);
    env.send = env_send; env.now_ms = env_now; env.log = env_log;
    env.session_up = env_up; env.am_host = env_host; env.partner = env_partner; env.lockstep_running = env_running;
    env.lockstep_side = (uint8_t *)field("lockstep_side");
    env.remote_seq    = (uint32_t *)field("remote_seq");
    env.local_seq     = (uint32_t *)field("local_seq");
    env.set_partner   = env_set_partner;
    env.tag_ping      = cfg.ping_colours ? env_tag_ping : NULL;
    env.my_side       = (uint8_t *)field("my_side");
    env.desync_flag   = (uint8_t *)field("desync_flag");
    if (g_stock_ok && cfg.personal_charges) {
        env.stock     = (float *)field("stock");
        env.pending   = (float *)field("pending");
        env.tick      = (uint64_t *)field("tick");
    }
    env.loadout_sp    = env_loadout_sp;
    relay_init(&g_relay, &env);
    g_relay.max_guests = cfg.max_players - 1;
    g_relay.plan_fix = cfg.fix_planning;
    g_relay.protect_refunds = cfg.protect_refunds && cfg.fix_planning;
    g_relay.budgets = cfg.personal_budgets && cfg.fix_planning;
    g_relay.lock_loadout = cfg.lock_loadout && cfg.fix_planning;
    g_relay.personal_loadouts = cfg.personal_loadouts && cfg.fix_planning;
    g_relay.personal_charges = cfg.personal_charges && g_stock_ok;
    g_relay.max_picks = cfg.max_abilities;
    g_relay.allow_rejoin = cfg.allow_rejoin;
    g_relay.promote = cfg.promote_guest;
    g_relay.absent_split = cfg.absent_split;
    if (cfg.keep_owners) store_load();
    g_relay_on = 1;
    zlog("relay: ready (up to %d players over Steam co-op)", cfg.max_players);
}

static int lobby_member(uint64_t who)
{
    void *mm = GAME_PTR("matchmaking");
    int i, n;
    if (!mm) return 0;
    if (!g_lobby) { zlog("relay: lobby unknown, allowing %016llx", (unsigned long long)who); return 1; }
    n = p_nmembers(mm, g_lobby);
    for (i = 0; i < n; i++) if (p_member(mm, g_lobby, i) == who) return 1;
    return 0;
}

/* ------------------------------------------------------------------ code hooks */

typedef struct { void *ctx; } CallCtx;

static void call_handler(void *c, const uint8_t *p, size_t n)
{
    OdinBytes b;
    b.data = p; b.len = (int64_t)n;
    if (p != NULL && n && (p[0] == K_CMD || p[0] == K_MENU_OFF || p[0] == K_READY || p[0] == K_MAP_WANT)) log_msg("game", &b);
    orig_coop_handle(&b, ((CallCtx *)c)->ctx);
}

/* Replace the partner name the game shows, using the game's own allocator
 * (the first field of the Odin context), so the game can free it later. */
typedef struct { void *proc; void *data; } OdinAllocator;
typedef uint64_t (*alloc_proc_fn)(void *data, uint64_t mode, int64_t size, int64_t align,
                                  void *old, int64_t old_size, const void *loc, void *ret, void *ctx);
static const uint8_t g_odin_loc[64];

static void set_partner_name(void *ctx, const char *s)
{
    OdinAllocator *a = (OdinAllocator *)ctx;
    uint8_t **gp = (uint8_t **)field("partner_name");
    int64_t *gl, n = (int64_t)strlen(s), oldn;
    uint8_t *old;
    struct { uint8_t *p; int64_t n; } got = { 0, 0 }, freed = { 0, 0 };
    if (!a || !a->proc || !gp || n <= 0) return;
    gl = (int64_t *)(gp + 1);
    ((alloc_proc_fn)a->proc)(a->data, 0 /* Alloc */, n, 1, NULL, 0, g_odin_loc, &got, ctx);
    if (!got.p) { zlog("names: game allocator refused %lld bytes", (long long)n); return; }
    memcpy(got.p, s, (size_t)n);
    old = *gp; oldn = *gl;
    *gp = got.p; *gl = n;
    if (old) ((alloc_proc_fn)a->proc)(a->data, 1 /* Free */, 0, 0, old, oldn, g_odin_loc, &freed, ctx);
    zlog("names: game now shows \"%s\"", s);
}

/* The guests' side's skill points, worked out by the game's own function when
 * the host sends a plan: it halves the total in co-op (host rounds up), so
 * ask for the whole total and take the guests' half. */
static volatile int64_t g_guest_sp = -1;
typedef int64_t (*sp_total_fn)(void *ctx);

static void note_guest_sp(void *ctx)
{
    sp_total_fn f = (sp_total_fn)target("sp_total");
    volatile uint8_t *st = (volatile uint8_t *)field("coop_state");
    uint8_t save;
    int64_t total;
    if (!f || !st || !ctx || *st != 2) return;
    save = *st;
    *st = 0;
    total = f(ctx);
    *st = save;
    if (total >= 0 && total < 1000000) {
        if (total / 2 != g_guest_sp) zlog("planning: the guests have %lld skill points between them", (long long)(total / 2));
        g_guest_sp = total / 2;
    }
}

static int64_t env_loadout_sp(void *u, int64_t cost[CH_ITEMS])
{
    int i;
    (void)u;
    if (!g_build_ok || g_guest_sp < 0) return -1;
    for (i = 0; i < CH_ITEMS; i++) {
        int64_t c = *(volatile int64_t *)((uint8_t *)GetModuleHandleW(NULL) + g_build->sp_cost[i]);
        cost[i] = c < 2 ? 1 : c;                   /* as the game counts it */
    }
    return g_guest_sp;
}

static void hook_link_send(OdinBytes *msg, void *ctx)
{
    log_msg("send", msg);
    if (cfg.personal_loadouts && msg && msg->len > 0 && msg->data && msg->data[0] == 13 && GAME_U8("my_side") == 0)
        note_guest_sp(ctx);
    orig_link_send(msg, ctx);
}

/* Give saved placements back to their owners with the game's own
 * coop_owned_set, the same way it does between stages of one session. */
typedef struct { const uint8_t *p; int64_t n; } OdinStr;
typedef void (*plan_to_text_fn)(OdinStr *out, void *ctx);
typedef void (*owned_set_fn)(OdinStr *lines_slice, OdinStr *plan, void *ctx);
typedef void (*str_free_fn)(const void *p, int64_t n, OdinAllocator *a, const void *loc, void *ctx);

static void restore_owners(char **lines, void *ctx)
{
    plan_to_text_fn to_text = (plan_to_text_fn)target("plan_to_text");
    owned_set_fn owned_set = (owned_set_fn)target("owned_set");
    str_free_fn str_free = (str_free_fn)target("str_free");
    OdinStr plan = { 0, 0 }, slice, *arr;
    OdinAllocator a;
    int n = 0, k;
    for (n = 0; lines[n]; n++) ;
    arr = (OdinStr *)calloc((size_t)n + 1, sizeof(OdinStr));
    if (arr && to_text && owned_set && str_free && ctx) {
        for (k = 0; k < n; k++) { arr[k].p = (const uint8_t *)lines[k]; arr[k].n = (int64_t)strlen(lines[k]); }
        slice.p = (const uint8_t *)arr;
        slice.n = n;
        to_text(&plan, ctx);
        if (plan.p && plan.n > 0) {
            owned_set(&slice, &plan, ctx);
            zlog("owners: gave %d placements back to the guests", n);
        }
        memcpy(&a, ctx, sizeof a);
        if (plan.p) str_free(plan.p, plan.n, &a, g_odin_loc, ctx);
        relay_restore_done(&g_relay, plan.p != NULL);
    } else {
        relay_restore_done(&g_relay, 0);
    }
    for (k = 0; k < n; k++) free(lines[k]);
    free(lines);
    free(arr);
}

static void hook_coop_handle(OdinBytes *msg, void *ctx)
{
    CallCtx c;
    log_msg("recv", msg);
    if (!g_relay_on || !msg || !msg->data || msg->len < 1) { orig_coop_handle(msg, ctx); return; }
    c.ctx = ctx;
    relay_handle(&g_relay, msg->data, (size_t)msg->len, call_handler, &c);
    if (cfg.keep_owners) {
        char **lines = relay_restore_lines(&g_relay);
        if (lines) restore_owners(lines, ctx);
        if (relay_store_changed(&g_relay)) store_save();
    }
    if (cfg.show_names) {
        const char *label = relay_take_label(&g_relay);
        if (label && label[0]) set_partner_name(ctx, label);
    }
}

static uint64_t hook_stamp(char single, int64_t *bytes, int64_t delay, void *ctx)
{
    uint64_t t;
    const uint8_t *d = (!single && bytes) ? (const uint8_t *)bytes[0] : NULL;
    uint32_t dn = d ? (uint32_t)bytes[1] : 0;
    if (g_relay_on && relay_catching_up(&g_relay, GAME_U64("my_seal")))
        return GAME_U64("tick");                  /* rejoined, still catching up: no commands yet */
    if (g_relay_on) relay_before_stamp(&g_relay);
    if (g_relay_on && d && !relay_cmd_allowed(&g_relay, d, dn))
        return GAME_U64("tick");                  /* past my share of the battle stock: not sent */
    t = orig_stamp(single, bytes, delay, ctx);
    if (g_relay_on && d) {
        int64_t cnt = (int64_t)GAME_U64("cmd_count");
        uint8_t *q = (uint8_t *)GAME_PTR("cmd_queue");
        if (cnt > 0 && q) {                        /* the entry the game just queued */
            uint8_t *e = q + (cnt - 1) * 32;
            uint64_t et; uint32_t es;
            memcpy(&et, e, 8); memcpy(&es, e + 0xc, 4);
            relay_cmd_stamped(&g_relay, et, es, d, dn);
        }
    }
    return t;
}

static void install_hooks(void)
{
    MH_STATUS st;
    if (!cfg.hooks_enabled) { zlog("code hooks: off in fireteam.ini"); return; }
    if (!g_build_ok) return;
    if ((st = MH_Initialize()) != MH_OK) { zlog("code hooks: MinHook init failed (%d)", st); return; }
    if (MH_CreateHook(target("link_send"), (void *)hook_link_send, (void **)&orig_link_send) != MH_OK ||
        MH_CreateHook(target("coop_handle"), (void *)hook_coop_handle, (void **)&orig_coop_handle) != MH_OK ||
        MH_CreateHook(target("lockstep_stamp"), (void *)hook_stamp, (void **)&orig_stamp) != MH_OK) {
        zlog("code hooks: could not create the hooks");
        return;
    }
    if ((st = MH_EnableHook(MH_ALL_HOOKS)) != MH_OK) { zlog("code hooks: enable failed (%d)", st); return; }
    zlog("code hooks: installed on link_send, coop_handle and lockstep_stamp");
    patch_menu_label();
    relay_setup();
    patch_cursors();
    patch_pings();
}

/* ------------------------------------------------------------------ one-time init */

static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK do_init(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    (void)once; (void)p; (void)ctx;
    zlog("Fireteam %s loaded (pid %lu)", FIRETEAM_VERSION, GetCurrentProcessId());
    zlog("config: max_players %d, block_leaderboards %d, block_achievements %d, direct_launch %d, log_traffic %d, hooks_enabled %d, relay %d, menu_label %d, show_names %d, show_cursors %d, capture_plans %d, fix_planning %d, protect_refunds %d, personal_budgets %d, lock_loadout %d, allow_rejoin %d, promote_guest %d, absent_owners_split %d, ping_colours %d, keep_owners %d, personal_loadouts %d, personal_charges %d, max_abilities %d",
         cfg.max_players, cfg.block_leaderboards, cfg.block_achievements, cfg.direct_launch, cfg.log_traffic, cfg.hooks_enabled, cfg.relay, cfg.menu_label, cfg.show_names, cfg.show_cursors, cfg.capture_plans, cfg.fix_planning, cfg.protect_refunds, cfg.personal_budgets, cfg.lock_loadout, cfg.allow_rejoin, cfg.promote_guest, cfg.absent_split, cfg.ping_colours, cfg.keep_owners, cfg.personal_loadouts, cfg.personal_charges, cfg.max_abilities);
    scan_game();
    install_hooks();
    return TRUE;
}

static void ensure_init(void) { InitOnceExecuteOnce(&g_init_once, do_init, NULL, NULL); }

/* ------------------------------------------------------------------ wrapped Steam exports */

typedef uint64_t SteamAPICall_t;
#define k_uAPICallInvalid 0ull

BOOLEAN zar_RestartAppIfNecessary(uint32_t app_id)
{
    BOOLEAN (*real)(uint32_t);
    ensure_init();
    if (cfg.direct_launch) {
        /* What a steam_appid.txt would do: tell the Steam API which game this is, and don't relaunch. */
        SetEnvironmentVariableA("SteamAppId", GAME_APP_ID);
        SetEnvironmentVariableA("SteamGameId", GAME_APP_ID);
        zlog("RestartAppIfNecessary(%u): direct launch allowed, not relaunching through Steam", app_id);
        return 0;
    }
    real = (BOOLEAN (*)(uint32_t))real_proc("SteamAPI_RestartAppIfNecessary");
    return real ? real(app_id) : 0;
}

SteamAPICall_t zar_CreateLobby(void *self, int lobby_type, int max_members)
{
    SteamAPICall_t (*real)(void *, int, int) = (SteamAPICall_t (*)(void *, int, int))real_proc("SteamAPI_ISteamMatchmaking_CreateLobby");
    ensure_init();
    zlog("CreateLobby: type %d, game asked for %d members, using %d", lobby_type, max_members, cfg.max_players);
    return real ? real(self, lobby_type, cfg.max_players) : k_uAPICallInvalid;
}

SteamAPICall_t zar_UploadLeaderboardScore(void *self, uint64_t board, int method, int32_t score,
                                                               const int32_t *details, int detail_count)
{
    SteamAPICall_t (*real)(void *, uint64_t, int, int32_t, const int32_t *, int);
    ensure_init();
    if (cfg.block_leaderboards) {
        zlog("leaderboard upload BLOCKED (board %llu, score %d)", (unsigned long long)board, score);
        return k_uAPICallInvalid;
    }
    real = (SteamAPICall_t (*)(void *, uint64_t, int, int32_t, const int32_t *, int))real_proc("SteamAPI_ISteamUserStats_UploadLeaderboardScore");
    return real ? real(self, board, method, score, details, detail_count) : k_uAPICallInvalid;
}

BOOLEAN zar_SetAchievement(void *self, const char *name)
{
    BOOLEAN (*real)(void *, const char *);
    ensure_init();
    if (cfg.block_achievements) {
        zlog("achievement BLOCKED: %s", name ? name : "(null)");
        return 1;
    }
    real = (BOOLEAN (*)(void *, const char *))real_proc("SteamAPI_ISteamUserStats_SetAchievement");
    return real ? real(self, name) : 0;
}

BOOLEAN zar_StoreStats(void *self)
{
    BOOLEAN (*real)(void *);
    ensure_init();
    if (cfg.block_achievements) return 1;
    real = (BOOLEAN (*)(void *))real_proc("SteamAPI_ISteamUserStats_StoreStats");
    return real ? real(self) : 0;
}

/* ------------------------------------------------------------------ relay: Steam networking wrappers */

/* SteamNetworkingMessage_t: data @0, size @8, identity @16. CallbackMsg_t: id @4, param @8. */
#define MSG_DATA(m)  (*(uint8_t **)((uint8_t *)(m) + 0))
#define MSG_SIZE(m)  (*(int32_t *)((uint8_t *)(m) + 8))
#define MSG_IDENT(m) ((uint8_t *)(m) + 16)

int zar_SendMessageToUser(void *self, const void *identity, const void *data, uint32_t size, int flags, int channel)
{
    send_fn real = p_send ? p_send : (send_fn)real_proc("SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    ensure_init();
    if (g_relay_on && channel == 0 && data && size && identity) {
        if (relay_outgoing(&g_relay, p_ident_get(identity), (const uint8_t *)data, size)) return 1; /* k_EResultOK */
    }
    return real ? real(self, identity, data, size, flags, channel) : 2;
}

/* Rebuilt planning messages: the Steam message keeps its own buffer, and
 * Fireteam's copy is shown to the game until the game releases the message. */
typedef struct { void *msg; uint8_t *orig; int32_t orig_n; uint8_t *ours; } Swap;
static Swap g_swaps[64];

void zar_MessageRelease(void *msg)
{
    typedef void (*fn)(void *);
    static fn real;
    int k;
    if (!real) real = (fn)real_proc("SteamAPI_SteamNetworkingMessage_t_Release");
    for (k = 0; k < 64; k++) {
        if (g_swaps[k].msg == msg && msg) {
            MSG_DATA(msg) = g_swaps[k].orig;
            MSG_SIZE(msg) = g_swaps[k].orig_n;
            free(g_swaps[k].ours);
            g_swaps[k].msg = NULL;
            break;
        }
    }
    if (real) real(msg);
}

int zar_ReceiveMessagesOnChannel(void *self, int channel, void **out, int max)
{
    recv_fn real = p_recv ? p_recv : (recv_fn)real_proc("SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    ensure_init();
    if (!real) return 0;
    if (!g_relay_on || channel != 0) return real(self, channel, out, max);
    while (g_naccept > 0) {
        uint8_t id[136];
        uint64_t who = g_accept[--g_naccept];
        make_identity(id, who);
        zlog("relay: accepting Steam session from %016llx: %s", (unsigned long long)who, p_accept(self, id) ? "ok" : "failed");
    }
    relay_tick(&g_relay);
    relay_frame(&g_relay);
    for (;;) {
        int n = real(self, channel, out, max), i, w = 0;
        if (n < 1) return n;
        for (i = 0; i < n; i++) {
            void *m = out[i];
            uint64_t from = p_ident_get(MSG_IDENT(m)), as = from;
            if (MSG_SIZE(m) > 0 && MSG_DATA(m) &&
                !relay_incoming(&g_relay, from, MSG_DATA(m), (uint32_t)MSG_SIZE(m), &as)) {
                p_release(m);
                continue;
            }
            if (as != from) p_ident_set(MSG_IDENT(m), as);
            {
                uint32_t rn;
                uint8_t *rp = relay_replacement(&g_relay, &rn);
                if (rp) {
                    int k;
                    for (k = 0; k < 64 && g_swaps[k].msg; k++) ;
                    if (k == 64) {
                        zlog("relay: too many rebuilt messages at once; a planning change was dropped");
                        free(rp);
                        p_release(m);
                        continue;
                    }
                    g_swaps[k].msg = m;
                    g_swaps[k].orig = MSG_DATA(m);
                    g_swaps[k].orig_n = MSG_SIZE(m);
                    g_swaps[k].ours = rp;
                    MSG_DATA(m) = rp;
                    MSG_SIZE(m) = (int32_t)rn;
                }
            }
            out[w++] = m;
        }
        if (w > 0) return w;
    }
}

BOOLEAN zar_GetNextCallback(int32_t pipe, void *cb)
{
    typedef BOOLEAN (*fn)(int32_t, void *);
    static fn real;
    BOOLEAN got;
    typedef void (*free_fn)(int32_t);
    static free_fn free_last;
    if (!real) real = (fn)real_proc("SteamAPI_ManualDispatch_GetNextCallback");
    if (!free_last) free_last = (free_fn)real_proc("SteamAPI_ManualDispatch_FreeLastCallback");
    if (!real) return 0;
again:
    got = real(pipe, cb);
    if (got && g_relay_on && cb) {
        int id = *(int32_t *)((uint8_t *)cb + 4);
        uint8_t *param = *(uint8_t **)((uint8_t *)cb + 8);
        if (!param) return got;
        if ((id == 513 && *(int32_t *)param == 1) ||          /* LobbyCreated_t, k_EResultOK */
            (id == 504 && *(int32_t *)(param + 16) == 1)) {   /* LobbyEnter_t, success */
            uint64_t lobby;
            memcpy(&lobby, id == 513 ? param + 8 : param, 8);
            if (lobby != g_lobby) zlog("relay: lobby %016llx", (unsigned long long)lobby);
            g_lobby = lobby;
        } else if (id == 1251) {                               /* SteamNetworkingMessagesSessionRequest_t */
            uint64_t who = p_ident_get(param);
            if (relay_session_request(&g_relay, who, lobby_member(who)) && g_naccept < 4) g_accept[g_naccept++] = who;
        } else if (id == 506) {                                /* LobbyChatUpdate_t: someone left the lobby */
            uint64_t who, lobby;
            uint32_t state;
            memcpy(&lobby, param, 8);
            memcpy(&who, param + 8, 8);
            memcpy(&state, param + 24, 4);
            if (lobby == g_lobby && (state & (2 | 4 | 8 | 16))) relay_session_failed(&g_relay, who);
            if (lobby == g_lobby && (state & (2 | 4 | 8 | 16)) && relay_hide_event(&g_relay, who) && free_last) {
                zlog("relay: hid %016llx leaving the lobby from the game", (unsigned long long)who);
                free_last(pipe);
                goto again;
            }
        } else if (id == 1252) {                               /* SteamNetworkingMessagesSessionFailed_t */
            uint64_t who = p_ident_get(param);
            relay_session_failed(&g_relay, who);
            if (relay_hide_event(&g_relay, who) && free_last) { free_last(pipe); goto again; }
        }
    }
    return got;
}

/* ------------------------------------------------------------------ DllMain */

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t *slash;
        DisableThreadLibraryCalls(inst);
        GetModuleFileNameW(NULL, g_game_dir, MAX_PATH);
        slash = wcsrchr(g_game_dir, L'\\');
        if (slash) *slash = 0;
        InitializeCriticalSection(&g_log_cs);
        load_config();
        log_open();
        zlog("Fireteam %s attached", FIRETEAM_VERSION);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log) { zlog("Fireteam detached"); fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
