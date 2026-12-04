/* ------------------------------------------------------------ planning with several guests
 *
 * Planning sync in the game (protocol 13), as captured in the logs:
 *   Plan_Edit (guest -> host): u32 a = the guest's edit number, u32 b = 0,
 *     u32 n1 + key, u8 flag, u32 n2 + text. The text holds the guest's WHOLE
 *     money ("money = <float bits>"), its WHOLE loadout ("item = i n" lines)
 *     and its placement changes ("+ p <thing>", "- p <thing>").
 *   Plan (host -> guest): a = plan version, b = the last edit number applied.
 *     A guest keeps its own unapplied edits on top of the host's plan and
 *     drops those numbered <= b.
 *   Plan_Want: a resync request (a = b = 0, no text); numbering starts again.
 * The game expects one guest. With several, the host relay:
 *   - renumbers every guest's edits into one sequence and tells each guest
 *     which of ITS OWN edits a plan covers
 *   - turns each "money = X" into a change against the guest's own view and
 *     applies that change to the shared money, so spending isn't lost
 *   - refuses an edit that refunds a thing another guest placed, or that
 *     spends past the guest's share (personal budgets); the guest then gets
 *     the last plan again, which undoes the refused edit on its screen
 *   - personal loadouts: each guest's "item" lines become changes against
 *     what its screen showed, so levels add up; the host keeps who bought
 *     which levels (by Steam account) and refuses an edit that removes
 *     another guest's levels, picks more than max_picks different items
 *     (first come, first served) or spends past the guest's share of the
 *     side's skill points. Everyone sees the whole loadout. The levels go to
 *     the guests (K_ZLOAD) for splitting the battle stock (charges.h).
 *   - or, without personal loadouts: optionally only player 2 changes it
 */

#define OWN_KEY 160

static int plan_parse(const uint8_t *p, uint32_t n, PlanMsg *m)
{
    uint32_t n1, n2;
    if (n < 18) return 0;
    m->a = rd32(p + 1);
    m->b = rd32(p + 5);
    n1 = rd32(p + 9);
    if (n1 > n - 18) return 0;
    m->key = p + 13;
    m->nkey = n1;
    m->flag = p[13 + n1];
    n2 = rd32(p + 14 + n1);
    if (n2 > n - 18 - n1) return 0;
    m->text = (const char *)p + 18 + n1;
    m->ntext = n2;
    return 1;
}

static uint8_t *plan_build(uint8_t kind, uint32_t a, uint32_t b, const PlanMsg *m, const char *text, uint32_t ntext, uint32_t *outn)
{
    uint32_t n = 18 + m->nkey + ntext;
    uint8_t *o = (uint8_t *)malloc(n);
    if (!o) return NULL;
    o[0] = kind;
    wr32(o + 1, a);
    wr32(o + 5, b);
    wr32(o + 9, m->nkey);
    memcpy(o + 13, m->key, m->nkey);
    o[13 + m->nkey] = m->flag;
    wr32(o + 14 + m->nkey, ntext);
    memcpy(o + 18 + m->nkey, text, ntext);
    *outn = n;
    return o;
}

typedef struct { const char *s, *end; } Lines;

static int next_line(Lines *L, const char **ls, uint32_t *ln)
{
    const char *e;
    if (L->s >= L->end) return 0;
    e = (const char *)memchr(L->s, '\n', (size_t)(L->end - L->s));
    if (!e) e = L->end;
    *ls = L->s;
    *ln = (uint32_t)(e - L->s);
    if (*ln && (*ls)[*ln - 1] == '\r') (*ln)--;
    L->s = e < L->end ? e + 1 : e;
    return 1;
}

static int starts(const char *s, uint32_t n, const char *pfx)
{
    size_t k = strlen(pfx);
    return n >= k && memcmp(s, pfx, k) == 0;
}

static int line_money(const char *s, uint32_t n, float *v)
{
    uint32_t u = 0, i = 8;
    if (!starts(s, n, "money = ") || n == 8) return 0;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) u = u * 10u + (uint32_t)(s[i] - '0');
    memcpy(v, &u, 4);
    return 1;
}

static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* "item = <i> <level>" */
static int line_item(const char *s, uint32_t n, int *item, int *lv)
{
    uint32_t i = 7;
    int a = 0, b = 0, da = 0, db = 0;
    if (!starts(s, n, "item = ")) return 0;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++, da++) a = a * 10 + (s[i] - '0');
    if (i >= n || s[i] != ' ') return 0;
    for (i++; i < n && s[i] >= '0' && s[i] <= '9'; i++, db++) b = b * 10 + (s[i] - '0');
    if (!da || !db || a >= CH_ITEMS || b > 255) return 0;
    *item = a;
    *lv = b;
    return 1;
}

static int text_items(const char *t, uint32_t nt, uint8_t out[CH_ITEMS])
{
    Lines L;
    const char *ls;
    uint32_t ln;
    int it, lv, any = 0;
    L.s = t; L.end = t + nt;
    while (next_line(&L, &ls, &ln)) if (line_item(ls, ln, &it, &lv)) { out[it] = (uint8_t)lv; any = 1; }
    return any;
}

/* ------------------------------------------------------------ who bought which levels */

static LvRec *lv_get(Relay *r, uint64_t id, int create)
{
    int k;
    if (!id) return NULL;
    for (k = 0; k < r->nlvr; k++) if (r->lvr[k].id == id) return &r->lvr[k];
    if (!create) return NULL;
    if (r->nlvr < RELAY_LV_MAX) k = r->nlvr++;
    else { k = r->lvr_next; r->lvr_next = (r->lvr_next + 1) % RELAY_LV_MAX; }
    memset(&r->lvr[k], 0, sizeof r->lvr[k]);
    r->lvr[k].id = id;
    return &r->lvr[k];
}

static int lv_active(Relay *r, uint64_t id)
{
    int j;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) if (r->peers[j].active && r->peers[j].id == id) return 1;
    return 0;
}

/* Levels of item i nobody here owns (bought by someone who left, or before anyone counted). */
static int lv_unowned(Relay *r, int i)
{
    int j, owned = 0;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) {
        LvRec *v = r->peers[j].active ? lv_get(r, r->peers[j].id, 0) : NULL;
        if (v) owned += v->lv[i];
    }
    return r->items[i] > owned ? r->items[i] - owned : 0;
}

/* Take `need` levels of item i from those who left first, then from the last player. */
static void lv_take(Relay *r, int i, int need, uint64_t except)
{
    int k, pass;
    for (pass = 0; pass < 2 && need > 0; pass++)
        for (k = r->nlvr - 1; k >= 0 && need > 0; k--) {
            LvRec *v = &r->lvr[k];
            int a = lv_active(r, v->id), t;
            if (v->id == except || (pass == 0) == a) continue;
            t = v->lv[i] < need ? v->lv[i] : need;
            v->lv[i] = (uint8_t)(v->lv[i] - t);
            need -= t;
        }
}

/* Nobody can own more levels than the loadout has (the host refunded, or a new campaign). */
static void lv_reconcile(Relay *r)
{
    int i, k;
    for (i = 0; i < CH_ITEMS; i++) {
        int total = 0;
        for (k = 0; k < r->nlvr; k++) total += r->lvr[k].lv[i];
        if (total > r->items[i]) lv_take(r, i, total - r->items[i], 0);
    }
}

static void zload_send(Relay *r)
{
    uint8_t m[2 + 20 * RELAY_MAX_GUESTS + CH_ITEMS];
    int j, cnt = 0, acked = 0;
    r->zload_dirty = 0;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) {
        RelayPeer *q = &r->peers[j];
        LvRec *v;
        if (!q->active) continue;
        acked += q->acked;
        m[2 + 20 * cnt] = q->seq_role ? q->seq_role : (uint8_t)(j + 1);
        v = lv_get(r, q->id, 0);
        if (v) memcpy(m + 3 + 20 * cnt, v->lv, CH_ITEMS);
        else memset(m + 3 + 20 * cnt, 0, CH_ITEMS);
        cnt++;
    }
    if (!acked) return;
    m[0] = K_ZLOAD;
    m[1] = (uint8_t)cnt;
    memcpy(m + 2 + 20 * cnt, r->items, CH_ITEMS);
    for (j = 0; j < RELAY_MAX_GUESTS; j++)
        if (r->peers[j].active && r->peers[j].acked) send_to(r, r->peers[j].id, m, (uint32_t)(2 + 20 * cnt + CH_ITEMS));
}

/* ownership of placements, keyed by the text after "+ p " / "- p " */
static int own_find(Relay *r, const char *k, uint32_t n)
{
    int i;
    if (n >= OWN_KEY) n = OWN_KEY - 1;
    for (i = 0; i < r->own_n; i++)
        if (r->own[i].n == n && memcmp(r->own[i].key, k, n) == 0) return i;
    return -1;
}

static void own_set(Relay *r, const char *k, uint32_t n, int owner)
{
    int i = own_find(r, k, n);
    if (n >= OWN_KEY) n = OWN_KEY - 1;
    if (i < 0) {
        if (r->own_n < RELAY_OWN_MAX) i = r->own_n++;
        else { i = r->own_next; r->own_next = (r->own_next + 1) % RELAY_OWN_MAX; }
        memcpy(r->own[i].key, k, n);
        r->own[i].n = (uint16_t)n;
    }
    r->own[i].owner = (uint8_t)owner;
}

/* Owner byte: bits 0-1 the guest, 0x40 = refunded (gone), 0x80 = its placement was refused. */
static void own_del(Relay *r, const char *k, uint32_t n)
{
    int i = own_find(r, k, n);
    if (i < 0) own_set(r, k, n, 0x40);
    else r->own[i].owner |= 0x40;
}

/* 2 players, before the fix switches on: still note who placed what. */
static void own_note_edit(Relay *r, int g, const uint8_t *p, uint32_t n)
{
    PlanMsg m;
    Lines L;
    const char *ls;
    uint32_t ln;
    if (!plan_parse(p, n, &m)) return;
    L.s = m.text; L.end = m.text + m.ntext;
    while (next_line(&L, &ls, &ln)) {
        if (starts(ls, ln, "- p ")) own_del(r, ls + 4, ln - 4);
        else if (starts(ls, ln, "+ p ")) own_set(r, ls + 4, ln - 4, g);
    }
}

static int active_guests(Relay *r)
{
    int j, n = 0;
    for (j = 0; j < RELAY_MAX_GUESTS; j++) n += r->peers[j].active;
    return n;
}

static void guest_plan_reset(Relay *r, int g)
{
    int k, w = 0;
    GuestPlan *gp = &r->gp[g];
    gp->last_own = gp->forced_ack = gp->act_floor = 0;
    gp->nhist = 0;
    for (k = 0; k < r->nemap; k++) if (r->emap[k].g != g) r->emap[w++] = r->emap[k];
    r->nemap = w;
}

static void plan_reset_all(Relay *r)
{
    int g;
    for (g = 0; g < RELAY_MAX_GUESTS; g++) { guest_plan_reset(r, g); r->gp[g].entitled = 0; }
    r->merged = 0;
    r->nemap = 0;
    r->has_pool = 0;
    r->own_n = r->own_next = 0;
    buf_free(&r->last_plan);
}

/* Which of guest g's own edits does a plan acknowledging merged edit b cover? */
static uint32_t own_ack(Relay *r, int g, uint32_t b)
{
    uint32_t best = 0;
    int k;
    if (b <= r->gp[g].act_floor) best = b;
    for (k = 0; k < r->nemap; k++)
        if (r->emap[k].g == g && r->emap[k].merged <= b && r->emap[k].own > best) best = r->emap[k].own;
    if (r->gp[g].forced_ack > best && r->gp[g].forced_ack <= r->gp[g].last_own) best = r->gp[g].forced_ack;
    return best;
}

static void emap_push(Relay *r, uint32_t merged, uint32_t own, int g)
{
    if (r->nemap >= RELAY_EMAP_MAX) {
        memmove(r->emap, r->emap + 1, sizeof r->emap[0] * (RELAY_EMAP_MAX - 1));
        r->nemap = RELAY_EMAP_MAX - 1;
    }
    r->emap[r->nemap].merged = merged;
    r->emap[r->nemap].own = own;
    r->emap[r->nemap].g = (uint8_t)g;
    r->nemap++;
}

/* Send guest g a plan, with b rewritten to its own numbering, preceded by a
 * note that lets its Fireteam stamp later edits with "made on top of this". */
static void plan_send_to(Relay *r, int g, const uint8_t *p, uint32_t n, uint32_t merged_b, float money, int has_money)
{
    uint8_t stackbuf[1024], *c, note[13];
    uint32_t ob = own_ack(r, g, merged_b);
    GuestPlan *gp = &r->gp[g];
    PlanRec *rec;
    c = n <= sizeof stackbuf ? stackbuf : (uint8_t *)malloc(n);
    if (!c) return;
    memcpy(c, p, n);
    wr32(c + 5, ob);
    if (gp->nrec >= RELAY_REC_MAX) { memmove(gp->rec, gp->rec + 1, sizeof gp->rec[0] * (RELAY_REC_MAX - 1)); gp->nrec--; }
    rec = &gp->rec[gp->nrec++];
    rec->seq = ++gp->seq;
    rec->base = has_money ? money : (gp->nrec > 1 ? gp->rec[gp->nrec - 2].base : r->pool);
    rec->ack = ob;
    memset(rec->items, 0, sizeof rec->items);
    {
        PlanMsg pm;
        rec->has_items = (uint8_t)(plan_parse(p, n, &pm) && text_items(pm.text, pm.ntext, rec->items));
    }
    if (!rec->has_items && gp->nrec > 1 && gp->rec[gp->nrec - 2].has_items) {
        memcpy(rec->items, gp->rec[gp->nrec - 2].items, sizeof rec->items);
        rec->has_items = 1;
    }
    note[0] = K_ZPLANSEQ;
    wr32(note + 1, rec->seq);
    wr32(note + 5, rd32(p + 1));
    wr32(note + 9, ob);
    send_to(r, r->peers[g].id, note, 13);
    send_to(r, r->peers[g].id, c, n);
    if (c != stackbuf) free(c);
}

/* The money guest g's screen showed when it made edit `own`, stamped `seq`. */
static float guest_money_before(Relay *r, int g, uint32_t seq, uint32_t own)
{
    GuestPlan *gp = &r->gp[g];
    PlanRec *rec = NULL;
    float m;
    int k;
    for (k = gp->nrec - 1; k >= 0; k--) if (gp->rec[k].seq == seq) { rec = &gp->rec[k]; break; }
    if (!rec && gp->nrec) rec = &gp->rec[gp->nrec - 1];     /* unstamped: assume the latest */
    if (!rec) return r->pool;
    m = rec->base;
    for (k = 0; k < gp->nhist; k++)
        if (gp->hist[k].own > rec->ack && gp->hist[k].own < own) m -= gp->hist[k].delta;
    return m;
}

/* The loadout guest g's screen showed when it made edit `own`, stamped `seq`. */
static int guest_items_before(Relay *r, int g, uint32_t seq, uint32_t own, int out[CH_ITEMS])
{
    GuestPlan *gp = &r->gp[g];
    PlanRec *rec = NULL;
    int k, i;
    for (k = gp->nrec - 1; k >= 0; k--) if (gp->rec[k].seq == seq) { rec = &gp->rec[k]; break; }
    if (!rec && gp->nrec) rec = &gp->rec[gp->nrec - 1];
    if (rec && rec->has_items) for (i = 0; i < CH_ITEMS; i++) out[i] = rec->items[i];
    else if (r->has_items) for (i = 0; i < CH_ITEMS; i++) out[i] = r->items[i];
    else return 0;
    for (k = 0; k < gp->nhist; k++)
        if ((!rec || gp->hist[k].own > rec->ack) && gp->hist[k].own < own)
            for (i = 0; i < CH_ITEMS; i++) out[i] += gp->hist[k].dl[i];
    return 1;
}

/* Host game -> guests: a Plan. */
static void plan_outgoing(Relay *r, const uint8_t *p, uint32_t n)
{
    PlanMsg m;
    Lines L;
    const char *ls;
    uint32_t ln;
    float money = 0;
    int has_money = 0, g, nact = active_guests(r);
    if (!plan_parse(p, n, &m)) { fan_out(r, -1, 0, p, n); return; }
    L.s = m.text; L.end = m.text + m.ntext;
    while (next_line(&L, &ls, &ln)) if (line_money(ls, ln, &money)) { has_money = 1; break; }
    if (m.b == 0 && r->merged) {                 /* the host game has forgotten edits: start again */
        r->merged = 0;
        r->nemap = 0;
        for (g = 0; g < RELAY_MAX_GUESTS; g++) r->gp[g].act_floor = 0;
    }
    if (has_money && nact > 0) {
        if (!r->has_pool) {
            for (g = 0; g < RELAY_MAX_GUESTS; g++) r->gp[g].entitled = r->peers[g].active ? money / (float)nact : 0;
            r->has_pool = 1;
            rlog(r, "relay: planning money $%.0f, each guest's share $%.0f", money, money / (float)nact);
        } else if (money != r->pool) {          /* changes not from guest edits (host refunds, REFUND ALL): shared */
            float d = (money - r->pool) / (float)nact;
            for (g = 0; g < RELAY_MAX_GUESTS; g++) if (r->peers[g].active) r->gp[g].entitled += d;
        }
        r->pool = money;
    }
    {
        uint8_t it[CH_ITEMS] = { 0 };
        if (text_items(m.text, m.ntext, it)) {
            int changed = !r->has_items || memcmp(it, r->items, CH_ITEMS) != 0;
            memcpy(r->items, it, CH_ITEMS);
            r->has_items = 1;
            if (changed) { lv_reconcile(r); r->zload_dirty = 1; }
        }
    }
    buf_set(&r->last_plan, p, n);
    for (g = 0; g < RELAY_MAX_GUESTS; g++)
        if (r->peers[g].active) plan_send_to(r, g, p, n, m.b, money, has_money);
    if (r->zload_dirty) zload_send(r);
}

/* Re-split the shared money when the guests change. */
static void plan_resplit(Relay *r)
{
    int g, nact = active_guests(r);
    if (!r->plan_active || !r->has_pool || nact == 0) return;
    for (g = 0; g < RELAY_MAX_GUESTS; g++) r->gp[g].entitled = r->peers[g].active ? r->pool / (float)nact : 0;
}

/* Guest g -> host game: a Plan_Edit. Returns 0 to drop it; else the edit to
 * deliver is left in r->repl. */
static int plan_edit_in(Relay *r, int g, const uint8_t *p, uint32_t n)
{
    PlanMsg m;
    Lines L;
    const char *ls;
    uint32_t ln, outn;
    float mnew = 0, delta = 0;
    int has_money = 0, refuse = 0, nact = active_guests(r);
    int has_items = 0, any_dl = 0, i, dl[CH_ITEMS];
    uint8_t newv[CH_ITEMS];
    LvRec *me = NULL;
    GuestPlan *gp = &r->gp[g];
    char why[200];
    char *text;
    uint32_t tn = 0;
    if (!plan_parse(p, n, &m)) return 1;
    memset(dl, 0, sizeof dl);
    memset(newv, 0, sizeof newv);
    if (m.a <= gp->last_own) guest_plan_reset(r, g);
    gp->last_own = m.a;
    why[0] = 0;
    L.s = m.text; L.end = m.text + m.ntext;
    while (next_line(&L, &ls, &ln)) {
        if (line_money(ls, ln, &mnew)) has_money = 1;
        else if (starts(ls, ln, "- p ")) {
            int o = own_find(r, ls + 4, ln - 4);
            if (o >= 0 && (r->own[o].owner & 0xC0) && !refuse) {
                refuse = 1;                      /* it doesn't exist on the host */
                snprintf(why, sizeof why, "it refunds something %s", (r->own[o].owner & 0x80) ? "whose placement was refused" : "already refunded");
            } else if (r->protect_refunds && o >= 0 && (r->own[o].owner & 3) != g && r->peers[r->own[o].owner & 3].active && !refuse) {
                refuse = 1;
                snprintf(why, sizeof why, "it refunds player %d's %.*s", (r->own[o].owner & 3) + 2,
                         (int)(memchr(ls + 4, ' ', ln - 4) ? (const char *)memchr(ls + 4, ' ', ln - 4) - (ls + 4) : 1), ls + 4);
            }
        }
    }
    if (has_money) delta = guest_money_before(r, g, m.b, m.a) - mnew;
    if (r->personal_loadouts && text_items(m.text, m.ntext, newv)) {
        int before[CH_ITEMS];
        if (guest_items_before(r, g, m.b, m.a, before)) {
            has_items = 1;
            for (i = 0; i < CH_ITEMS; i++) { dl[i] = (int)newv[i] - before[i]; any_dl |= dl[i] != 0; }
        }
    }
    if (gp->nhist >= RELAY_HIST_MAX) { memmove(gp->hist, gp->hist + 1, sizeof gp->hist[0] * (RELAY_HIST_MAX - 1)); gp->nhist--; }
    gp->hist[gp->nhist].own = m.a;
    gp->hist[gp->nhist].delta = has_money ? delta : 0;
    for (i = 0; i < CH_ITEMS; i++) gp->hist[gp->nhist].dl[i] = (int8_t)(dl[i] < -127 ? -127 : dl[i] > 127 ? 127 : dl[i]);
    gp->nhist++;
    if (!refuse && r->budgets && nact >= 2 && r->has_pool && delta > 0.01f && delta > gp->entitled + 0.5f) {
        refuse = 1;
        snprintf(why, sizeof why, "it costs $%.0f and player %d has $%.0f of their share left", delta, g + 2, gp->entitled);
    }
    if (!refuse && any_dl) {
        me = lv_get(r, r->peers[g].id, 1);
        for (i = 0; i < CH_ITEMS && !refuse && me; i++)
            if (dl[i] < 0 && -dl[i] > me->lv[i] + lv_unowned(r, i)) {
                refuse = 1;
                snprintf(why, sizeof why, "it takes away %s levels another player bought", ch_item_name[i]);
            }
        if (!refuse && r->max_picks > 0) {
            int nb = 0, na = 0;
            for (i = 0; i < CH_ITEMS; i++) { nb += r->items[i] > 0; na += (int)r->items[i] + dl[i] > 0; }
            if (na > nb && na > r->max_picks) {
                refuse = 1;
                snprintf(why, sizeof why, "the battle bar already has %d abilities (first come, first served)", nb);
            }
        }
        if (!refuse && me && r->budgets && nact >= 2 && r->env.loadout_sp) {
            int64_t cost[CH_ITEMS], sp, share, sb = 0, sa = 0;
            int rank = 0, j;
            memset(cost, 0, sizeof cost);
            sp = r->env.loadout_sp(r->env.u, cost);
            for (j = 0; j < g; j++) rank += r->peers[j].active;
            if (sp > 0) {
                share = sp / nact + (rank < sp % nact ? 1 : 0);
                for (i = 0; i < CH_ITEMS; i++) {
                    int nv = (int)me->lv[i] + dl[i];
                    sb += cost[i] * me->lv[i];
                    sa += cost[i] * (nv > 0 ? nv : 0);
                }
                if (sa > sb && sa > share) {
                    refuse = 1;
                    snprintf(why, sizeof why, "it needs %lld skill points and player %d's share is %lld",
                             (long long)sa, g + 2, (long long)share);
                }
            }
        }
    }
    if (refuse) {
        PlanMsg lm;
        r->refused_edits++;
        L.s = m.text; L.end = m.text + m.ntext;   /* its new things never existed on the host */
        while (next_line(&L, &ls, &ln))
            if (starts(ls, ln, "+ p ") && own_find(r, ls + 4, ln - 4) < 0) own_set(r, ls + 4, ln - 4, 0x80 | g);
        gp->forced_ack = m.a;
        rlog(r, "relay: refused player %d's planning change %u: %s", g + 2, m.a, why);
        if (r->last_plan.p && plan_parse(r->last_plan.p, r->last_plan.n, &lm)) {   /* undo it on their screen */
            float lmoney = 0;
            int lhas = 0;
            L.s = lm.text; L.end = lm.text + lm.ntext;
            while (next_line(&L, &ls, &ln)) if (line_money(ls, ln, &lmoney)) { lhas = 1; break; }
            plan_send_to(r, g, r->last_plan.p, r->last_plan.n, lm.b, lmoney, lhas);
        }
        return 0;
    }
    /* accept: who bought what */
    if (any_dl && !me) me = lv_get(r, r->peers[g].id, 1);
    if (any_dl && me) {
        for (i = 0; i < CH_ITEMS; i++) {
            int nv = (int)me->lv[i] + dl[i], ni = (int)r->items[i] + dl[i];
            if (!dl[i]) continue;
            if (nv < 0) { lv_take(r, i, -nv, me->id); nv = 0; }
            me->lv[i] = (uint8_t)(nv > 255 ? 255 : nv);
            r->items[i] = (uint8_t)(ni < 0 ? 0 : ni > 255 ? 255 : ni);
        }
        r->zload_dirty = 1;
    }
    /* rebuild the text */
    text = (char *)malloc(m.ntext + 64 + (has_items ? CH_ITEMS * 8 : 0));
    if (!text) return 1;
    L.s = m.text; L.end = m.text + m.ntext;
    while (next_line(&L, &ls, &ln)) {
        if (has_money && starts(ls, ln, "money = ")) {
            tn += (uint32_t)snprintf(text + tn, 64, "money = %u", fbits(r->pool - delta));
        } else if (has_items && starts(ls, ln, "item = ")) {
            int it, lv;                          /* the whole loadout, with this guest's change */
            if (line_item(ls, ln, &it, &lv)) tn += (uint32_t)snprintf(text + tn, 32, "item = %d %u", it, r->items[it]);
            else { memcpy(text + tn, ls, ln); tn += ln; }
        } else if (!r->personal_loadouts && r->lock_loadout && g != 0 && starts(ls, ln, "item = ")) {
            continue;                            /* only player 2 changes the loadout */
        } else {
            if (starts(ls, ln, "- p ")) own_del(r, ls + 4, ln - 4);
            else if (starts(ls, ln, "+ p ")) own_set(r, ls + 4, ln - 4, g);
            memcpy(text + tn, ls, ln);
            tn += ln;
        }
        text[tn++] = '\n';
    }
    if (tn && m.ntext && m.text[m.ntext - 1] != '\n') tn--;   /* keep the original's last-line ending */
    if (has_money) {
        gp->entitled -= delta;
        r->pool -= delta;
    }
    r->merged++;
    emap_push(r, r->merged, m.a, g);
    free(r->repl);
    r->repl = plan_build(p[0], r->merged, 0, &m, text, tn, &outn);
    r->repl_n = r->repl ? outn : 0;
    free(text);
    return 1;
}

uint8_t *relay_replacement(Relay *r, uint32_t *n)
{
    uint8_t *p = r->repl;
    *n = r->repl_n;
    r->repl = NULL;
    r->repl_n = 0;
    return p;
}

/* guest side: remember which plan the game is about to apply */
static void guest_seq_note(Relay *r, const uint8_t *p, uint32_t n)
{
    if (n < 13) return;
    if (r->nseqq >= 16) { memmove(r->seqq, r->seqq + 1, sizeof r->seqq[0] * 15); r->nseqq = 15; }
    r->seqq[r->nseqq].seq = rd32(p + 1);
    r->seqq[r->nseqq].a = rd32(p + 5);
    r->seqq[r->nseqq].b = rd32(p + 9);
    r->nseqq++;
}

static void guest_plan_applied(Relay *r, const uint8_t *p, size_t n)
{
    uint32_t a, b;
    int k;
    if (n < 9) return;
    a = rd32(p + 1);
    b = rd32(p + 5);
    for (k = 0; k < r->nseqq; k++) {
        if (r->seqq[k].a == a && r->seqq[k].b == b) {
            r->cur_seq = r->seqq[k].seq;
            memmove(r->seqq, r->seqq + k + 1, sizeof r->seqq[0] * (size_t)(r->nseqq - k - 1));
            r->nseqq -= k + 1;
            return;
        }
    }
}
