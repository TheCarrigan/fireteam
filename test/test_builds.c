/* Checks builds.h against a real game exe on Linux: maps the PE, runs the same
 * function, field and menu-label checks the DLL runs, and applies the label
 * patch to the mapped copy to confirm the result decodes correctly. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../src/builds.h"
#include "../src/charges.h"

int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    long n; uint8_t *file, *img; uint32_t pe, nsec, soi, i, k; const Build *B = NULL; unsigned b; int bad = 0;
    if (!f) return 2;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    file = malloc(n); if (fread(file, 1, n, f) != (size_t)n) return 2; fclose(f);
    pe = *(uint32_t *)(file + 0x3c); nsec = *(uint16_t *)(file + pe + 6);
    soi = *(uint32_t *)(file + pe + 24 + 56);
    img = calloc(1, soi + (1u << 20));     /* + room standing in for "memory near the exe" */
    for (i = 0; i < nsec; i++) {
        uint8_t *s = file + pe + 24 + *(uint16_t *)(file + pe + 20) + 40 * i;
        uint32_t va = *(uint32_t *)(s + 12), rawsz = *(uint32_t *)(s + 16), raw = *(uint32_t *)(s + 20);
        memcpy(img + va, file + raw, rawsz);
    }
    for (b = 0; b < NBUILDS; b++) if (memmem(img, soi, g_builds[b].git, strlen(g_builds[b].git) + 1)) B = &g_builds[b];
    if (!B) { printf("no known build in this exe\n"); return 1; }
    printf("build %s (%s)\n", B->git, B->version);
    for (i = 0; i < NFUNCS; i++) {
        int ok = memcmp(img + B->funcs[i].rva, B->funcs[i].head, 16) == 0;
        printf("  func  %-20s %s\n", B->funcs[i].name, ok ? "OK" : "FAIL"); bad += !ok;
    }
    for (i = 0; i < NFIELDS; i++) {
        const BuildField *fl = &B->fields[i]; int ok = 0;
        for (k = 0; k < NFUNCS; k++) if (!strcmp(B->funcs[k].name, fl->func))
            ok = refers_to(img + B->funcs[k].rva, B->funcs[k].size, img + fl->rva);
        printf("  field %-20s %s\n", fl->name, ok ? "OK" : "FAIL"); bad += !ok;
    }
    {
        char label[128]; size_t vlen = strlen(B->version), ln;
        uint8_t *near = img + soi + 4096;
        ln = (size_t)snprintf(label, sizeof label, "%s + Fireteam 0.7 loaded", B->version);
        memcpy(near, label, ln + 1);
        for (k = 0; k < NLABELS; k++) {
            const BuildLabel *L = &B->labels[k]; uint8_t *lea = img + L->lea_rva; int32_t d; uint32_t l0, l1, nl = (uint32_t)ln;
            memcpy(&d, lea + 3, 4); memcpy(&l0, img + L->len_rva[0], 4); memcpy(&l1, img + L->len_rva[1], 4);
            int ok = lea[0] == 0x48 && lea[1] == 0x8D && !memcmp(lea + 7 + d, B->version, vlen) && l0 == vlen && l1 == vlen;
            d = (int32_t)(near - (lea + 7));
            memcpy(lea + 3, &d, 4); memcpy(img + L->len_rva[0], &nl, 4); memcpy(img + L->len_rva[1], &nl, 4);
            memcpy(&d, lea + 3, 4); memcpy(&l0, img + L->len_rva[0], 4);
            ok = ok && l0 == ln && !memcmp(lea + 7 + d, label, ln);
            printf("  label site %u %s -> \"%.*s\"\n", k + 1, ok ? "OK" : "FAIL", (int)l0, (char *)(lea + 7 + d)); bad += !ok;
        }
    }
    for (k = 0; k < NCURSORSITES; k++) {
        const BuildCursorSite *c = &B->cursor_sites[k];
        int ok = !memcmp(img + c->start, c->start_bytes, c->start_len) && !memcmp(img + c->end, c->end_bytes, c->end_len);
        printf("  cursor block %-9s %s\n", c->name, ok ? "OK" : "FAIL"); bad += !ok;
    }
    for (k = 0; k < NHOOKSITES; k++) {
        const BuildHookSite *hs = &B->hook_sites[k];
        int ok = !memcmp(img + hs->at, hs->bytes, hs->len);
        printf("  hook site %-10s %s\n", hs->name, ok ? "OK" : "FAIL"); bad += !ok;
    }
    for (k = 0; k < NSPCOST; k++) {
        int ok = 0, f;
        for (f = 0; f < NFUNCS; f++) if (!strcmp(B->funcs[f].name, "sp_spent"))
            ok = refers_to(img + B->funcs[f].rva, B->funcs[f].size, img + B->sp_cost[k]);
        if (!ok) { printf("  sp cost %u FAIL\n", k); bad++; }
    }
    printf("  sp costs (%d items) %s\n", NSPCOST, bad ? "checked" : "OK");
    {                                             /* the battle's command kind -> stock table matches charges.c */
        int ok = 1;
        for (k = 0; k < CH_KINDS; k++) {
            uint64_t v; memcpy(&v, img + 0x66b858 + 8 * k, 8);
            if (ch_kind_stock[k] >= 0 ? v != (uint64_t)ch_kind_stock[k] : v != 0) ok = 0;
        }
        printf("  kind -> stock table %s\n", ok ? "OK" : "FAIL"); bad += !ok;
    }
    printf(bad ? "%d FAILED\n" : "ALL OK\n", bad);
    return bad != 0;
}
