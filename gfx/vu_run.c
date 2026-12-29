/* vu_run.c: sceglie il microprogramma ricompilato in base all'immagine caricata. Con
 * g_vu_check ogni esecuzione è rifatta dall'interprete su una copia e confrontata. */
#include "vu_neon.h"
#include "gfx.h"

int g_vu_check, g_vu_hand = 1;                       /* g_vu_hand: le versioni a mano (VU0 e catene della VU1) */
u64 g_vu_static, g_vu_interp, g_vu_bails, g_vu_checked, g_vu_diffs;

void vu_kernels_changed(void);
static u32 fnv(const u32 *p, u32 n) { u32 h = 0x811c9dc5u; while (n--) h = (h ^ *p++) * 0x01000193u; return h; }
static const VuImage *find(const Vu *v) {
    if (g_vu_kernels[0].name && v->code_mask >= 1024) { vu_kernels_changed(); return &g_vu_kernel_image; }
    for (const VuImage *m = g_vu_images; m->name; m++)
        if (m->vu0 == (v->code_mask < 1024) && fnv(v->code, m->size * 2) == m->hash) return m;
    return NULL;
}
const VuImage *vu_image(const Vu *v) { return find(v); }

/* --- kernel concatenati: a ogni PC d'ingresso si scopre una volta quale kernel c'è sotto --- */
static struct { const VuKernel *k; VuHand *hand; u16 base; u8 role, quiet; } at[2048];
/* Smistano soltanto: leggono la lista e le costanti, mai i vertici. */
static int quiet(const char *n) {
    static const char *const q[] = { "EXECUTE_RENDERLIST", "EXECUTE_ENDSTAGE", "EXECUTE_PATH", "EXECUTE_PRE_PATH", "EXECUTE_END", "EXECUTE_NOP", "CALC_MVP", "XGKICK_GS" };
    for (u32 k = 0; k < sizeof q / sizeof *q; k++) if (!strcmp(n, q[k])) return 1;
    return 0;
}
static const VuKernel *g_missing = (const VuKernel *)&at;                /* segnaposto: guardato e non trovato */
static const VuKernel *lookup(const Vu *v, u32 pc) {
    for (const VuKernel *k = g_vu_kernels; k->name; k++)
        for (const u16 *e = k->entries; *e != 0xffff; e++) {
            if (*e > pc || pc - *e + k->size > 2048) continue;
            u32 b = pc - *e;
            if (v->code[b * 2] == k->first && fnv(v->code + b * 2, k->size * 2) == k->hash) { at[pc].base = (u16)b; at[pc].role = *e ? VR_NONE : vu_role(k->name); at[pc].quiet = (u8)quiet(k->name); at[pc].hand = *e ? NULL : vu_hand(k->name); return k; }
        }
    static int said;
    if (said++ < 20) rt_log("VU: nessun kernel noto a %x (%08x %08x): interprete", pc, v->code[pc * 2], v->code[pc * 2 + 1]);
    return g_missing;
}
u64 g_vu_changes, g_vu_lookups;
static u16 known[2048]; static u32 nknown;                              /* gli ingressi pieni di at */
void vu_kernels_changed(void) { g_vu_changes++; nknown = 0; memset(at, 0, sizeof at); }
/* È cambiato il codice da lo per n istruzioni: si dimenticano i kernel che ci passano sopra e gli ingressi non riconosciuti. */
void vu_kernels_forget(u32 lo, u32 n) {
    g_vu_changes++;
    for (u32 k = 0; k < nknown;) {
        u32 pc = known[k];
        if (at[pc].k != g_missing && (at[pc].base >= lo + n || at[pc].base + at[pc].k->size <= lo)) { k++; continue; }
        memset(&at[pc], 0, sizeof at[pc]);
        known[k] = known[--nknown];
    }
}
/* Il gioco carica e ricarica gli stessi pochi programmi agli stessi posti: prima si provano gli ultimi due kernel visti a questo ingresso. */
static struct { const VuKernel *k; VuHand *hand; u16 base; u8 role, quiet; } seen[2048][2];
static const VuKernel *learn(const Vu *v, u32 pc) {
    g_vu_lookups++; known[nknown++] = (u16)pc;
    for (int j = 0; j < 2; j++) {
        const VuKernel *k = seen[pc][j].k; const u32 b = seen[pc][j].base;
        if (!k || v->code[b * 2] != k->first || fnv(v->code + b * 2, k->size * 2) != k->hash) continue;
        memcpy(&at[pc], &seen[pc][j], sizeof at[pc]);
        return k;
    }
    at[pc].k = lookup(v, pc);
    if (at[pc].k != g_missing) { seen[pc][1] = seen[pc][0]; memcpy(&seen[pc][0], &at[pc], sizeof at[pc]); }
    return at[pc].k;
}
u64 g_vu_kernel_runs;
static u8 role_at(Vu *v, u32 pc) {
    pc &= 2047;
    if (!at[pc].k) learn(v, pc);
    return at[pc].role;
}
/* Gli smistatori non leggono vertici ma scrivono l'intestazione del lotto (T + 1): un pezzo vecchio rimasto lì sopra, scritto dopo, la cancellerebbe. */
void vu_kernels_run(Vu *v, u32 pc) {
    PART(1, 59, vu_settle_hit(v->top & 1023, 2));
    for (;;) {
        pc &= 2047;
        const VuKernel *k = at[pc].k;
        if (!k) k = learn(v, pc);
        int done = 0;
        if (at[pc].role && at[pc].role <= VR_HEADS && g_vu_hand && !g_vu_check) PART(1, 60, done = vu_chain(v, at[pc].role, role_at));
        if (done) { pc = v->pc; continue; }
        PART(1, 61, ({ if (!at[pc].quiet) vu_settle_all(); else vu_settle_hit((v->vi[3] + 1u) & 1023, 1); }));
        if (k == g_missing) { g_vu_bails++; vu_interp(v, pc); return; }
        g_vu_kernel_runs++;
        int r; PART(1, SEC_PROG + (u32)(k - g_vu_kernels), r = (at[pc].hand && g_vu_hand && !g_vu_check ? at[pc].hand : k->run)(v, at[pc].base, pc - at[pc].base));      /* nel profilo ogni kernel ha il suo numero */
        if (r) { if (r < 0) vu_bail(v, pc); return; }
        pc = v->pc;
    }
}
void vu_bail(Vu *v, u32 pc) {
    static u8 seen[2048];
    g_vu_bails++;
    vu_settle_all();
    if (!seen[pc & 2047]) { seen[pc & 2047] = 1; rt_log("VU: ingresso %x non previsto, uso l'interprete", pc); }
    vu_interp(v, pc);
}
static struct { u32 addr[64], hash[64], n; } klog[2];
static int kwho;
static void klog_add(Vu *v, u32 a) {
    u32 k = klog[kwho].n++;
    if (k < 64) { klog[kwho].addr[k] = a; klog[kwho].hash[k] = fnv(v->mem[0].w, (v->mem_mask + 1) * 4); }
}
/* Sui bit: con flush-to-zero un colore impacchettato (denormale) sembrerebbe uguale a zero. */
static int same(u32 a, u32 b) { return a == b || ((a | b) & 0x7fffffffu) == 0; }
static void check(Vu *v, u32 pc, const VuImage *m) {
    static v128 mem[1024];
    Vu o = *v, s = *v;
    u32 n = v->mem_mask + 1, bad = 0, at = 0;
    memcpy(mem, v->mem, n * 16);
    o.mem = mem; o.kick = klog_add; s.kick = klog_add;
    klog[0].n = klog[1].n = 0;
    kwho = 0; vu_interp(&o, pc);
    v128 *keep = v->mem; static v128 mine[1024];
    memcpy(mine, keep, n * 16); s.mem = mine;
    kwho = 1;
    m->run(&s, pc);
    for (u32 k = 0; k < n * 4; k++) if (!same(mem[k / 4].w[k & 3], mine[k / 4].w[k & 3])) { if (!bad) at = k; bad |= 1; }
    for (u32 k = 0; k < 128; k++) if (m->live_vf[k / 32] >> (k % 32) & 1 && !same(o.vf[k / 4].w[k & 3], s.vf[k / 4].w[k & 3])) { if (!bad) at = k; bad |= 2; }
    for (u32 k = 1; k < 16; k++) if (m->live_vi >> k & 1 && o.vi[k] != s.vi[k]) { if (!bad) at = k; bad |= 4; }
    if (o.pc != s.pc) bad |= 8;
    if (klog[0].n != klog[1].n || memcmp(klog[0].addr, klog[1].addr, 4 * (klog[0].n < 64 ? klog[0].n : 64))) bad |= 16;
    g_vu_checked++;
    if (bad && g_vu_diffs++ < 20) rt_log("VU %s pc %x: diversa (%x) a %x: %08x / %08x; fine %x / %x, kick %u / %u", m->name, pc, bad, at,
        bad & 1 ? mem[at / 4].w[at & 3] : bad & 2 ? o.vf[at / 4].w[at & 3] : o.vi[at & 15], bad & 1 ? mine[at / 4].w[at & 3] : bad & 2 ? s.vf[at / 4].w[at & 3] : s.vi[at & 15], o.pc, s.pc, klog[0].n, klog[1].n);
}
void (*g_vu_probe)(const Vu *, u32);                              /* vubench.c: chi parte e con quanti vertici */
int vu_ready(const Vu *v, const VuImage *m) { (void)v; return m && m->hash == 0x67b2db88u && g_vu_hand && !g_vu_check; }
/* Il chiamante azzera *image quando cambia il microcodice. */
void vu_run(Vu *v, u32 pc, const VuImage **image) {
    if (!*image) *image = find(v);
    if (*image != &g_vu_kernel_image && v->code_mask >= 1024) vu_settle_all();
    if (!*image) { g_vu_interp++; vu_interp(v, pc); return; }
    if (g_vu_probe) g_vu_probe(v, pc);
    if (g_vu_check) check(v, pc, *image);
    g_vu_static++;
    if (g_vu_hand && !g_vu_check && vu_ready(v, *image) && vu_zatch(v, pc, NULL, 0)) return;
    (*image)->run(v, pc);
}
