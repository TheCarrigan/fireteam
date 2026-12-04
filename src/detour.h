/*
 * Tiny x86-64 code emitter for Fireteam's mid-function jumps. Shared by the DLL
 * and the Linux test (test/test_detour.c), which runs the generated code.
 *
 * detour_block() builds two stubs for a block of game code [start, end):
 *   start stub: call begin(); run the overwritten instruction; jump back
 *   end stub:   call end_fn(); if *again != 0, (reload xmm13 and) jump to
 *               restart to run the block once more; else run the overwritten
 *               instructions and jump back past them
 * and fills jstart/jend with the bytes to write at start and end
 * (a jmp to the stub, then NOPs). Both callbacks run with every register and
 * the flags preserved. Needs rsp 16-byte aligned at both places.
 */
#ifndef FIRETEAM_DETOUR_H
#define FIRETEAM_DETOUR_H
#include <stdint.h>
#include <string.h>

typedef struct { uint8_t *p; size_t n; } Emit;
static void ebytes(Emit *e, const void *b, size_t n) { memcpy(e->p + e->n, b, n); e->n += n; }
static void e8(Emit *e, uint8_t b) { e->p[e->n++] = b; }

/* rel32 to target, measured from the end of this field plus `extra` bytes */
static int e_rel(Emit *e, const uint8_t *target, int extra)
{
    int64_t d = (int64_t)(target - (e->p + e->n + 4 + extra));
    int32_t v = (int32_t)d;
    if (d != v) return 0;
    ebytes(e, &v, 4);
    return 1;
}

static void emit_call_saved(Emit *e, void (*fn)(void))
{
    static const uint8_t pre[] = {
        0x9C, 0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,  /* pushfq; push rax,rcx,rdx,r8-r11 */
        0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,                               /* sub rsp, 0x80 */
        0x0F, 0x11, 0x44, 0x24, 0x20, 0x0F, 0x11, 0x4C, 0x24, 0x30,             /* movups [rsp+..], xmm0-5 */
        0x0F, 0x11, 0x54, 0x24, 0x40, 0x0F, 0x11, 0x5C, 0x24, 0x50,
        0x0F, 0x11, 0x64, 0x24, 0x60, 0x0F, 0x11, 0x6C, 0x24, 0x70,
        0x48, 0xB8 };                                                            /* mov rax, imm64 */
    static const uint8_t post[] = {
        0xFF, 0xD0,                                                              /* call rax */
        0x0F, 0x10, 0x44, 0x24, 0x20, 0x0F, 0x10, 0x4C, 0x24, 0x30,
        0x0F, 0x10, 0x54, 0x24, 0x40, 0x0F, 0x10, 0x5C, 0x24, 0x50,
        0x0F, 0x10, 0x64, 0x24, 0x60, 0x0F, 0x10, 0x6C, 0x24, 0x70,
        0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00,                               /* add rsp, 0x80 */
        0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58, 0x9D }; /* pop ..; popfq */
    uint64_t a = (uint64_t)(uintptr_t)fn;
    ebytes(e, pre, sizeof pre);
    ebytes(e, &a, 8);
    ebytes(e, post, sizeof post);
}

/* Re-emit an overwritten instruction sequence at the stub, fixing rip-relative operands. */
static int emit_moved(Emit *e, const uint8_t *orig, size_t len)
{
    int32_t disp;
    if (len == 7 && orig[0] == 0x80 && orig[1] == 0x3D) {                      /* cmp byte [rip+d], imm8 */
        memcpy(&disp, orig + 2, 4);
        e8(e, 0x80); e8(e, 0x3D);
        if (!e_rel(e, orig + 7 + disp, 1)) return 0;
        e8(e, orig[6]);
        return 1;
    }
    if (len == 8 && orig[0] == 0x48 && orig[1] == 0x83 && orig[2] == 0x3D) { /* cmp qword [rip+d], imm8 */
        memcpy(&disp, orig + 3, 4);
        e8(e, 0x48); e8(e, 0x83); e8(e, 0x3D);
        if (!e_rel(e, orig + 8 + disp, 1)) return 0;
        e8(e, orig[7]);
        return 1;
    }
    if (len == 11 && orig[0] == 0x0F && orig[1] == 0x57 && orig[2] == 0xC0 &&
        orig[3] == 0x0F && orig[4] == 0x29 && orig[5] == 0x84 && orig[6] == 0x24) {  /* xorps; movaps [rsp+d32] */
        ebytes(e, orig, len);
        return 1;
    }
    return 0;
}

static int detour_block(Emit *e, uint8_t *again,
                        uint8_t *start, size_t start_len, uint8_t *end, size_t end_len,
                        uint8_t *restart, uint32_t xmm13_rsp,
                        void (*begin)(void), void (*end_fn)(void),
                        uint8_t jstart[16], uint8_t jend[16])
{
    uint8_t *start_stub, *end_stub, *jne_field;
    int64_t d;
    int32_t rel;
    if (start_len < 5 || end_len < 5 || start_len > 16 || end_len > 16) return 0;
    /* start stub */
    start_stub = e->p + e->n;
    emit_call_saved(e, begin);
    if (!emit_moved(e, start, start_len)) return 0;
    e8(e, 0xE9); if (!e_rel(e, start + start_len, 0)) return 0;
    /* end stub */
    end_stub = e->p + e->n;
    emit_call_saved(e, end_fn);
    e8(e, 0x80); e8(e, 0x3D); if (!e_rel(e, again, 1)) return 0; e8(e, 0x00);   /* cmp byte [again], 0 */
    e8(e, 0x0F); e8(e, 0x85); jne_field = e->p + e->n; e->n += 4;               /* jne again_path */
    if (!emit_moved(e, end, end_len)) return 0;
    e8(e, 0xE9); if (!e_rel(e, end + end_len, 0)) return 0;
    rel = (int32_t)((e->p + e->n) - (jne_field + 4));
    memcpy(jne_field, &rel, 4);
    if (xmm13_rsp) {                                                             /* movaps xmm13, [rsp+d32] */
        static const uint8_t mv[] = { 0x44, 0x0F, 0x28, 0xAC, 0x24 };
        ebytes(e, mv, sizeof mv);
        ebytes(e, &xmm13_rsp, 4);
    }
    e8(e, 0xE9); if (!e_rel(e, restart, 0)) return 0;
    /* the jumps written over the game's code */
    memset(jstart, 0x90, 16);
    memset(jend, 0x90, 16);
    d = start_stub - (start + 5); rel = (int32_t)d; if (d != rel) return 0;
    jstart[0] = 0xE9; memcpy(jstart + 1, &rel, 4);
    d = end_stub - (end + 5); rel = (int32_t)d; if (d != rel) return 0;
    jend[0] = 0xE9; memcpy(jend + 1, &rel, 4);
    return 1;
}
/* Jump out at one plain (not rip-relative) instruction: call fn (with rcx =
 * r12 if pass_r12), run the instruction, jump back. */
static int detour_simple(Emit *e, uint8_t *at, size_t len, void (*fn)(void), int pass_r12, uint8_t jmp[16])
{
    uint8_t *stub;
    int64_t d;
    int32_t rel;
    if (len < 5 || len > 16) return 0;
    stub = e->p + e->n;
    if (pass_r12) {
        /* same as emit_call_saved, with mov rcx, r12 just before the call */
        static const uint8_t pre[] = {
            0x9C, 0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
            0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,
            0x0F, 0x11, 0x44, 0x24, 0x20, 0x0F, 0x11, 0x4C, 0x24, 0x30,
            0x0F, 0x11, 0x54, 0x24, 0x40, 0x0F, 0x11, 0x5C, 0x24, 0x50,
            0x0F, 0x11, 0x64, 0x24, 0x60, 0x0F, 0x11, 0x6C, 0x24, 0x70,
            0x4C, 0x89, 0xE1,                                                        /* mov rcx, r12 */
            0x48, 0xB8 };
        static const uint8_t post[] = {
            0xFF, 0xD0,
            0x0F, 0x10, 0x44, 0x24, 0x20, 0x0F, 0x10, 0x4C, 0x24, 0x30,
            0x0F, 0x10, 0x54, 0x24, 0x40, 0x0F, 0x10, 0x5C, 0x24, 0x50,
            0x0F, 0x10, 0x64, 0x24, 0x60, 0x0F, 0x10, 0x6C, 0x24, 0x70,
            0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00,
            0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58, 0x9D };
        uint64_t a = (uint64_t)(uintptr_t)fn;
        ebytes(e, pre, sizeof pre);
        ebytes(e, &a, 8);
        ebytes(e, post, sizeof post);
    } else {
        emit_call_saved(e, fn);
    }
    ebytes(e, at, len);                                  /* the instruction itself */
    e8(e, 0xE9); if (!e_rel(e, at + len, 0)) return 0;
    memset(jmp, 0x90, 16);
    d = stub - (at + 5); rel = (int32_t)d; if (d != rel) return 0;
    jmp[0] = 0xE9; memcpy(jmp + 1, &rel, 4);
    return 1;
}
#endif
