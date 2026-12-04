/*
 * Game builds Fireteam supports. Every address here was checked against that
 * exact build. Any other build: Fireteam hooks nothing and patches nothing.
 *
 * funcs:  function RVA, size, and its first 16 bytes (checked at load)
 * fields: game variables, each checked by finding an instruction inside the
 *         named function that refers to it
 * label:  where the main menu's version text is drawn: the lea of the
 *         version string, and the two places its length is stored
 */
#ifndef FIRETEAM_BUILDS_H
#define FIRETEAM_BUILDS_H
#include <stdint.h>

#define NFUNCS 14
#define NFIELDS 30
#define NSPCOST 19
#define NCURSORSITES 2
#define NLABELS 2

typedef struct { const char *name; uint32_t rva, size; uint8_t head[16]; } BuildFunc;
typedef struct { const char *name, *func; uint32_t rva; } BuildField;
typedef struct { uint32_t lea_rva, len_rva[2]; } BuildLabel;
/* The partner-cursor drawing block inside a draw function. Fireteam jumps out at
 * `start` (to put the partner's own name back) and at `end` (to run the block
 * again for each extra player, from `restart`). The original bytes at both
 * places are checked first. xmm13_rsp: the block reads xmm13 set before it,
 * saved at [rsp+xmm13_rsp]; 0 if not needed. */
/* A single instruction Fireteam jumps out at, to run a callback first
 * (callback gets r12 in rcx). The instruction is copied as is, so it must not
 * be rip-relative; its bytes are checked first. */
typedef struct { const char *name; uint32_t at; uint8_t len; uint8_t bytes[8]; } BuildHookSite;
#define NHOOKSITES 2

typedef struct {
    const char *name;
    uint32_t start; uint8_t start_len; uint8_t start_bytes[8];
    uint32_t end;   uint8_t end_len;   uint8_t end_bytes[12];
    uint32_t restart;
    uint32_t xmm13_rsp;
} BuildCursorSite;
typedef struct {
    const char *git;        /* as it appears in the exe, e.g. "git:e8c1348d" */
    const char *version;    /* the text the menu shows */
    BuildFunc funcs[NFUNCS];
    BuildField fields[NFIELDS];
    BuildLabel labels[NLABELS];
    BuildCursorSite cursor_sites[NCURSORSITES];
    BuildHookSite hook_sites[NHOOKSITES];     /* ping colours: loop top, loop end */
    uint32_t sp_cost[NSPCOST];  /* skill point cost of one level of each loadout item; each checked in sp_spent */
} Build;

static const Build g_builds[] = {
    {
        "git:e8c1348d", "v0.45.1-5-ge8c1348dd",
        {
            { "link_send",           0x608a0,  0x35a,  {0x41,0x57,0x41,0x56,0x56,0x57,0x53,0x48,0x81,0xec,0xa0,0x01,0x00,0x00,0x80,0x3d} },
            { "coop_handle",         0x33e2e0, 0x481d, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xec,0x58} },
            { "lockstep_stamp",      0x413ad0, 0x4c8,  {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xec,0xc8} },
            { "lockstep_remote_cmd", 0xa8440,  0x1c4,  {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x83,0xec,0x58} },
            { "steps_available",     0x427aa0, 0x100,  {0x56,0x57,0x80,0x3d,0xd7,0xc4,0x30,0x00,0x00,0x0f,0x84,0xbb,0x00,0x00,0x00,0x48} },
            { "draw_planning",       0x3cabd0, 0x8f3a, {0x55,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x53,0xb8,0xf8,0x19,0x00} },
            { "plan_to_text",        0x40f840, 0x273,  {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xec,0xf8} },
            { "owned_set",           0x3b9fa0, 0x606,  {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xec,0xb8} },
            { "str_free",            0x83f20,  0x59,   {0x48,0x83,0xec,0x68,0x31,0xc0,0x48,0x85,0xc9,0x74,0x49,0x4d,0x8b,0x10,0x4d,0x85} },
            { "side_swap",           0x385aa0, 0x480,  {0x48,0x83,0xec,0x68,0x44,0x0f,0x29,0x5c,0x24,0x50,0x44,0x0f,0x29,0x54,0x24,0x40} },
            { "battle_reset",        0x36ddb0, 0x10b0, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xec,0x38} },
            { "sim_step",            0x4142a0, 0xe320, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0xb8,0x48,0x5b,0x00} },
            { "sp_spent",            0x16f970, 0x4e0,  {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xec,0xb8} },
            { "sp_total",            0x16ac00, 0x1f0,  {0x41,0x57,0x41,0x56,0x41,0x54,0x56,0x57,0x53,0x48,0x83,0xec,0x28,0xb8,0x9f,0x86} },
        },
        {
            { "their_seal",    "lockstep_remote_cmd", 0x733ec8 },
            { "remote_seq",    "lockstep_remote_cmd", 0x733edc },
            { "lockstep_side", "lockstep_remote_cmd", 0x733eb0 },
            { "desync_flag",   "lockstep_remote_cmd", 0x733f60 },
            { "local_seq",     "lockstep_stamp",      0x733ed8 },
            { "my_side",       "coop_handle",         0x733df9 },
            { "running",       "steps_available",     0x733f80 },
            { "partner",       "link_send",           0x733ea8 },
            { "link_kind",     "link_send",           0x733e00 },
            { "link_state",    "link_send",           0x733e01 },
            { "matchmaking",   "link_send",           0x6bc8b0 },
            { "net_messages",  "link_send",           0x6bc8b8 },
            { "partner_name",  "coop_handle",         0x733f70 },
            { "cursor",        "coop_handle",         0x6be9b8 },
            { "coop_state",    "coop_handle",         0x733df8 },
            { "hello_done",    "coop_handle",         0x733f68 },
            { "screen_mode",   "coop_handle",         0x7228f0 },
            { "overlay",       "coop_handle",         0x729c08 },
            { "plan_desync",   "coop_handle",         0x7345d9 },
            { "guest_color",   "draw_planning",       0x71b028 },
            { "host_color",    "draw_planning",       0x71b018 },
            { "ping_flags",    "draw_planning",       0x6be9e0 },
            { "ping_count",    "coop_handle",         0x6bea58 },
            { "tick",          "steps_available",     0x733f88 },
            { "my_seal",       "steps_available",     0x733ec0 },
            { "stock",         "side_swap",           0x723a10 },   /* my side's battle stock, 39 floats */
            { "pending",       "battle_reset",        0x733f94 },   /* waiting-to-run count per stock entry */
            { "cmd_queue",     "lockstep_stamp",      0x733ee0 },   /* commands: {tick, side, seq, data, len}, 32 bytes */
            { "cmd_count",     "lockstep_stamp",      0x733ee8 },
            { "kind_stock",    "sim_step",            0x66b858 },   /* command kind -> stock entry, 22 u64 */
        },
        {
            { 0x2aa137, { 0x2aa148, 0x2aa156 } },
            { 0x38a879, { 0x38a88a, 0x38a89e } },
        },
        {
            { "battle",   0x3d9985, 7, {0x80,0x3d,0x2c,0x50,0x2e,0x00,0x00},
                          0x3d9c13, 11, {0x0f,0x57,0xc0,0x0f,0x29,0x84,0x24,0x30,0x06,0x00,0x00},
                          0x3d9992, 0 },
            { "planning", 0x3cc02d, 7, {0x80,0x3d,0x84,0x29,0x2f,0x00,0x00},
                          0x3cc3a3, 8, {0x48,0x83,0x3d,0xad,0x26,0x2f,0x00,0x00},
                          0x3cc043, 0x1a0 },
        },
        {
            { "ping_each", 0x3cc625, 7, {0xf3,0x45,0x0f,0x7e,0x4c,0x24,0xf4} },
            { "ping_done", 0x3cc89d, 5, {0x4c,0x8b,0x6c,0x24,0x50} },
        },
        { 0x71be38, 0x71be40, 0x71be48, 0x71be50, 0x71be58, 0x71be60, 0x71be68, 0x71be70, 0x71bef0, 0x71be78,
          0x71bf00, 0x71bf10, 0x71bf20, 0x71be80, 0x71be88, 0x71be90, 0x71be98, 0x71bea0, 0x71bea8 },
    },
};
#define NBUILDS (sizeof(g_builds) / sizeof(g_builds[0]))

/* Does an instruction in [fn, fn+size) refer rip-relatively to `target`? */
static int refers_to(const uint8_t *fn, uint32_t size, const uint8_t *target)
{
    uint32_t p;
    for (p = 0; p + 4 <= size; p++) {
        int32_t disp;
        const uint8_t *end;
        memcpy(&disp, fn + p, 4);
        for (end = fn + p + 4; end <= fn + p + 8; end++) {
            if (end != fn + p + 4 && end != fn + p + 5 && end != fn + p + 8) continue;
            if (end + disp == target) return 1;
        }
    }
    return 0;
}

#endif
