/* Runs Fireteam's detour stubs (src/detour.h) on Linux x86-64 against two fake
 * drawing blocks shaped like the game's: a "battle" block ending in
 * xorps/movaps [rsp+0x630], and a "planning" block that saves xmm13 to
 * [rsp+0x1a0] and clobbers it, ending in cmp qword [rip+d], 0. Checks the
 * block runs once per extra player with the right values, that registers the
 * game relies on survive, and that everything is put back afterwards. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../src/detour.h"

#define MS __attribute__((ms_abi))
uint8_t g_flag;          /* "partner cursor shown" */
uint64_t g_cnt = 7;      /* read by the planning end instruction */
uint64_t g_cursor;       /* which cursor the block is drawing */
uint8_t g_again;
uint64_t seen[16], seen_rbp[16], seen_x13[16]; int nseen;
int begins, ends, extras_left, total_extras;
uint64_t saved_cursor; int pass;
static uint8_t stubs[8192] __attribute__((aligned(4096)));

MS void body(uint64_t rbp, uint64_t x13)
{
    if (nseen < 16) { seen[nseen] = g_cursor; seen_rbp[nseen] = rbp; seen_x13[nseen] = x13; nseen++; }
}
MS void cb_begin(void) { begins++; }
MS void cb_end(void)
{
    ends++;
    g_again = 0;
    if (pass == 0) { saved_cursor = g_cursor; extras_left = total_extras; }
    if (extras_left > 0) { g_cursor = 100 + (uint64_t)(total_extras - extras_left); extras_left--; pass++; g_again = 1; return; }
    g_cursor = saved_cursor; pass = 0;
}

uint64_t battle(void); uint64_t planning(void);
extern uint8_t b_start[], b_restart[], b_end[], p_start[], p_restart[], p_end[];
__asm__(
".text\n.globl battle\nbattle:\n"
"  push %rbp\n  push %rbx\n  sub $0x648, %rsp\n"
"  movabs $0x1122334455667788, %rbp\n"
"  movabs $0x5555aaaa5555aaaa, %rbx\n"
".globl b_start\nb_start:\n  .byte 0x80,0x3d\n  .long g_flag-(.+5)\n  .byte 0\n"   /* cmp byte [rip+g_flag],0 */
"  je b_end\n"
".globl b_restart\nb_restart:\n"
"  mov %rbp, %rcx\n  xor %edx, %edx\n  call body\n"
"  xor %ebp, %ebp\n  movabs $0x1122334455667788, %rbp\n"      /* block rewrites rbp the same way */
".globl b_end\nb_end:\n  xorps %xmm0, %xmm0\n  .byte 0x0f,0x29,0x84,0x24,0x30,0x06,0x00,0x00\n"
"  mov %rbx, %rax\n  add $0x648, %rsp\n  pop %rbx\n  pop %rbp\n  ret\n"
".globl planning\nplanning:\n"
"  push %rbp\n  sub $0x1b0, %rsp\n"
"  movabs $0x1122334455667788, %rbp\n"
"  movabs $0x0abcdef012345678, %rax\n  movq %rax, %xmm13\n"
".globl p_start\np_start:\n  .byte 0x80,0x3d\n  .long g_flag-(.+5)\n  .byte 0\n"
"  movaps %xmm13, 0x1a0(%rsp)\n  je p_end\n"
".globl p_restart\np_restart:\n"
"  mov %rbp, %rcx\n  movq %xmm13, %rdx\n  call body\n"
"  pxor %xmm13, %xmm13\n"                                       /* the block clobbers xmm13 */
".globl p_end\np_end:\n  .byte 0x48,0x83,0x3d\n  .long g_cnt-(.+5)\n  .byte 0\n"  /* cmp qword [rip+g_cnt],0 */
"  setne %al\n  movzbl %al, %eax\n  add $0x1b0, %rsp\n  pop %rbp\n  ret\n"
);

static int run(const char *name, uint64_t (*fn)(void), int flag, int extras, int want_x13)
{
    int i, ok = 1, want_passes = (flag ? 1 : 0) + extras;
    uint64_t r;
    g_flag = (uint8_t)flag; total_extras = extras; nseen = 0; begins = ends = 0; g_cursor = 42;
    r = fn();
    if (nseen != want_passes) { printf("  %s: block ran %d times, want %d\n", name, nseen, want_passes); ok = 0; }
    for (i = 0; i < nseen; i++) {
        uint64_t want = (flag && i == 0) ? 42 : (uint64_t)(100 + i - (flag ? 1 : 0));
        if (seen[i] != want) { printf("  %s: pass %d drew cursor %llu, want %llu\n", name, i, (unsigned long long)seen[i], (unsigned long long)want); ok = 0; }
        if (seen_rbp[i] != 0x1122334455667788ull) { printf("  %s: pass %d rbp wrong\n", name, i); ok = 0; }
        if (want_x13 && seen_x13[i] != 0x0abcdef012345678ull) { printf("  %s: pass %d xmm13 %llx\n", name, i, (unsigned long long)seen_x13[i]); ok = 0; }
    }
    if (g_cursor != 42) { printf("  %s: cursor not restored\n", name); ok = 0; }
    if (fn == battle && r != 0x5555aaaa5555aaaaull) { printf("  %s: rbx lost\n", name); ok = 0; }
    if (fn == planning && r != 1) { printf("  %s: end instruction (cmp [g_cnt]) not run right\n", name); ok = 0; }
    if (ends != extras + 1) { printf("  %s: end callback ran %d times\n", name, ends); ok = 0; }
    printf("%-10s flag %d extras %d: block ran %d times, begin %d, end %d  %s\n", name, flag, extras, nseen, begins, ends, ok ? "OK" : "FAIL");
    return ok;
}

/* detour_simple: a loop like the ping loop (r12 walks 16-byte entries, the
 * hooked instruction reads [r12-0xc]); the callback must see each r12. */
uint64_t seen_r12[16]; int nr12;
MS void cb_r12(uint64_t r12) { if (nr12 < 16) seen_r12[nr12++] = r12; }
uint8_t entries[8][16];
uint64_t pingloop(void);
extern uint8_t pl_top[];
__asm__(
".text\n.globl pingloop\npingloop:\n"
"  push %r12\n  push %rbx\n  sub $0x28, %rsp\n"
"  lea entries+0xc(%rip), %r12\n  xor %ebx, %ebx\n  xor %eax, %eax\n"
"1:\n"
".globl pl_top\npl_top:\n  .byte 0xf3,0x45,0x0f,0x7e,0x4c,0x24,0xf4\n"      /* movq xmm9, [r12-0xc] */
"  movq %xmm9, %rcx\n  add %rcx, %rax\n"
"  add $16, %r12\n  inc %ebx\n  cmp $4, %ebx\n  jl 1b\n"
"  add $0x28, %rsp\n  pop %rbx\n  pop %r12\n  ret\n"
);

int main(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    uintptr_t t0 = ((uintptr_t)b_start) & ~(uintptr_t)(pg - 1);
    Emit e = { stubs, 0 };
    uint8_t js[16], je[16];
    int fails = 0, f, x;
    mprotect((void *)t0, (size_t)(2 * pg), PROT_READ | PROT_WRITE | PROT_EXEC);
    mprotect(stubs, sizeof stubs, PROT_READ | PROT_WRITE | PROT_EXEC);
    g_flag = 1; if (battle() != 0x5555aaaa5555aaaaull || planning() != 1) { puts("fake blocks broken"); return 1; }
    if (!detour_block(&e, &g_again, b_start, 7, b_end, 11, b_restart, 0, (void (*)(void))cb_begin, (void (*)(void))cb_end, js, je)) { puts("build battle failed"); return 1; }
    memcpy(b_end, je, 11); memcpy(b_start, js, 7);
    if (!detour_block(&e, &g_again, p_start, 7, p_end, 8, p_restart, 0x1a0, (void (*)(void))cb_begin, (void (*)(void))cb_end, js, je)) { puts("build planning failed"); return 1; }
    memcpy(p_end, je, 8); memcpy(p_start, js, 7);
    __builtin___clear_cache((char *)t0, (char *)t0 + 2 * pg);
    for (x = 0; x <= 3; x++) {
        fails += !run("battle", battle, 1, x, 0);
        fails += !run("battle", battle, 0, x, 0);
        fails += !run("planning", planning, 1, x, 1);
        fails += !run("planning", planning, 0, x, 1);
    }
    {
        uint8_t js2[16]; int k; uint64_t want_sum = 0, got_sum;
        uintptr_t t1 = ((uintptr_t)pl_top) & ~(uintptr_t)(pg - 1);
        for (k = 0; k < 8; k++) { uint64_t v = 1000 + k; memcpy(entries[k], &v, 8); }
        for (k = 0; k < 4; k++) want_sum += 1000 + k;
        mprotect((void *)t1, (size_t)(2 * pg), PROT_READ | PROT_WRITE | PROT_EXEC);
        if (!detour_simple(&e, pl_top, 7, (void (*)(void))cb_r12, 1, js2)) { puts("build simple failed"); return 1; }
        memcpy(pl_top, js2, 7);
        __builtin___clear_cache((char *)t1, (char *)t1 + 2 * pg);
        got_sum = pingloop();
        {
            int ok = got_sum == want_sum && nr12 == 4;
            for (k = 0; k < nr12; k++) if (seen_r12[k] != (uint64_t)(uintptr_t)&entries[k][12]) ok = 0;
            printf("simple hook (ping loop): callback saw %d entries, loop sum %s  %s\n", nr12, got_sum == want_sum ? "right" : "WRONG", ok ? "OK" : "FAIL");
            fails += !ok;
        }
    }
    printf(fails ? "%d FAILED\n" : "ALL OK\n", fails);
    return fails != 0;
}
