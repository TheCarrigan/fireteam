/*
 * Fireteam charges - each guest gets their own share of side 1's battle stock.
 *
 * In the game every guest shares side 1, so they share one battle stock
 * (charges of airstrike, paratroopers and so on). Levels add up: the side's
 * loadout is the sum of everyone's levels, so the stock is too. This module
 * splits every stock entry between the guests in proportion to the levels
 * each one bought, and lets a guest's own game use only its share:
 *   - the buttons show what's left of your share (the game's own "waiting to
 *     run" count per entry is raised, which the buttons subtract)
 *   - a command past your share is not sent
 * Nothing here changes the battle itself: every game still runs every command.
 *
 * Accounting, per stock entry:
 *   ever  = stock now + every use that has already run (all players)
 *   share = ever split by levels (largest remainder, ties to the lower number)
 *   left  = share - my uses (run or still waiting for their tick)
 * A player who left keeps exactly what they used; the rest is split between
 * the ones still here, with the leaver's levels and unowned levels shared out
 * evenly.
 *
 * Pure C: the DLL and the Linux tests both use it.
 */
#ifndef FIRETEAM_CHARGES_H
#define FIRETEAM_CHARGES_H
#include <stdint.h>

#define CH_ITEMS 19        /* loadout items */
#define CH_STOCK 39        /* battle stock entries */
#define CH_KINDS 22        /* battle command kinds */
#define CH_ROLES 4         /* by command-number role, 1..3 (0 unused) */
#define CH_FLY 512

typedef struct { uint64_t tick; uint8_t role, idx; uint16_t n; } ChUse;

typedef struct {
    int have;                           /* a level table came from the host */
    uint8_t listed[CH_ROLES];           /* in the session now */
    uint8_t lvl[CH_ROLES][CH_ITEMS];
    uint8_t items[CH_ITEMS];            /* the side's whole loadout */
    uint32_t done[CH_ROLES][CH_STOCK];  /* uses whose tick has run */
    ChUse fly[CH_FLY]; int nfly;        /* uses still waiting for their tick */
    float off[CH_STOCK];                /* how much this module added to the game's waiting counts */
    unsigned long refused;
} Charges;

extern const int8_t ch_kind_stock[CH_KINDS];   /* command kind -> stock entry, -1 if it uses none */
extern const int8_t ch_item_stock[CH_ITEMS];   /* loadout item -> stock entry */
extern const char *const ch_item_name[CH_ITEMS];
extern const char *const ch_stock_name[CH_STOCK];

/* How many of which stock entry a battle command uses (0 = none). */
int ch_cost(const uint8_t *d, uint32_t n, int *idx);

void ch_init(Charges *c);
void ch_battle_reset(Charges *c);                          /* a battle starts: levels stay, uses go */
int ch_set_levels(Charges *c, const uint8_t *p, uint32_t n); /* a ZLOAD message from the host */
int ch_listed(const Charges *c);                           /* players in the table */

/* A command that will run at `tick`, stamped by command-number role `role`. */
void ch_note(Charges *c, int role, uint64_t tick, const uint8_t *d, uint32_t n);
void ch_advance(Charges *c, uint64_t tick);                /* ticks up to `tick` have run */

/* Shares of one stock entry, by role, given the stock now. */
void ch_split(const Charges *c, int idx, float stock, uint32_t share[CH_ROLES]);
int32_t ch_left(const Charges *c, int role, int idx, float stock);

/* May `role` send this command now? */
int ch_allow(Charges *c, int role, const float *stock, const uint8_t *d, uint32_t n);

/* Make the buttons show what's left of `role`'s share (on), or undo it (off). */
void ch_cap(Charges *c, int role, const float *stock, float *pending, int on);

#endif
