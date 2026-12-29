/* lots.c: i modelli fermi, copiati e convertiti una volta sola.
 *
 * Il gioco rimanda a ogni immagine circa 700 KB di geometria, un pezzo di lista per lotto, e il 95% è identico a prima e allo stesso indirizzo.
 * Per farlo passare la logica lo copiava, la VU lo spacchettava, lo convertiva e il GS lo copiava di nuovo: sulla console più di metà del tempo.
 *   1. Un pezzo nuovo viaggia in copia. La VU ne tiene l'impronta; dopo SETTLED arrivi uguali scrive «fermo» in g_lot_ready.
 *   2. Da lì la logica manda solo indirizzo e misura (non legge nemmeno i dati) e la VU legge sul posto, senza spacchettare (vu_late).
 *   3. Se la catena del lotto non dipende da altro (tutto viene dal pezzo stesso), i vertici convertiti restano in un banco della
 *      memoria GPU con i loro indici: al GS va un riferimento, HwRef. Con le ossa ci restano i vertici a riposo: li muove la GPU.
 * A ogni arrivo si rilegge una riga su otto, a turno, e sempre la prima: un pezzo cambiato torna a viaggiare in copia. Chi cambia spesso
 * viene segnato e non si guarda più. Tutto dal thread della VU, salvo g_lot_ready che la logica legge soltanto. */
#include <stdatomic.h>
#include <math.h>
#include "runtime.h"
#include "gfx.h"
#include "vu.h"
#include "lots.h"
#include <arm_neon.h>

enum { WAYS = 4, SETTLED = 4, CHANGING = 6, OLD = 120 };
/* La prima riga di cache è quella che si guarda a ogni arrivo, la seconda serve a disegnare, il resto solo a chi impara. */
typedef struct {
    const u8 *p; u32 n, seen; u16 same, missed; u32 part[8], gen; u32 mask; u16 pc, top; u16 redone; u8 quick, pad;
    HwRef ref; u32 pro;
    LotSign sign; u32 sum[4];
} __attribute__((aligned(64))) Entry;
static Entry table[LOT_SLOTS];
_Atomic u32 g_lot_ready[LOT_SLOTS];
const u8 *g_stable_lo, *g_stable_hi;                        /* dove i dati restano fermi: la memoria del gioco */
int g_no_lots = 1, g_no_banks, g_lot_check;                     /* g_lot_check: a ogni arrivo il confronto intero (prove) */
int g_lot_on;                                               /* si sta leggendo un pezzo fermo */
struct LotStats g_lots;
static Entry *cur; static u32 chains;                       /* il pezzo che si sta leggendo, e quante catene ha già avviato */

/* ---- banchi ---- */
static struct { HwVertex *v; HwSkin *skin; u8 *flag; u16 *index; u32 nv, ni, gen, retired; } bank[LOT_BANKS];
static u32 now_, open_, images, fresh;                       /* fresh: vertici convertiti in questa immagine */
enum { FRESH_MAX = 8192, IN_FLIGHT = 16 };
_Atomic u32 g_bank_ver[LOT_BANKS];
void lots_init(void *(*alloc)(u32)) {
    for (u32 k = 0; k < LOT_BANKS; k++) {
        bank[k].v = alloc(BANK_VERTS * sizeof(HwVertex)); bank[k].skin = alloc(BANK_VERTS * sizeof(HwSkin)); bank[k].flag = malloc(BANK_VERTS); bank[k].index = malloc(BANK_VERTS * 3 * sizeof(u16));
        if (!bank[k].v || !bank[k].skin || !bank[k].flag || !bank[k].index) break;
        bank[k].gen = 1; open_ = k + 1;
    }
    rt_log("modelli fermi: %u banchi da %u vertici", open_, BANK_VERTS);
}
const HwVertex *lots_bank(u32 k) { return bank[k].v; }
const HwSkin *lots_skin(u32 k) { return bank[k].skin; }
void lots_image(void) { images++; fresh = 0; }
/* Posto per n vertici nel banco aperto. Quando è pieno a metà, il prossimo (il più vecchio) va in pensione: ciò che serve ancora passa nel banco
 * aperto, un po' per immagine. Si riscrive quando né i pacchetti in viaggio né la GPU possono più guardarlo. */
static int room(u32 n) {
    if (!open_ || fresh + n > FRESH_MAX) return 0;
    u32 k = (now_ + 1) % open_;
    if (bank[now_].nv + n > BANK_VERTS / 2 && bank[k].nv && !bank[k].retired) { bank[k].gen++; bank[k].retired = images | 1; }
    if (bank[now_].nv + n > BANK_VERTS) {
        if (bank[k].nv && images - bank[k].retired < IN_FLIGHT) return 0;
        if (bank[k].nv) g_lots.recycled++;
        bank[k].nv = bank[k].ni = bank[k].retired = 0;
        now_ = k;
    }
    fresh += n;
    return 1;
}

/* ---- impronte ---- */
static void digest(const u8 *d, u32 n, u32 *out) {
    uint32x4_t a = vdupq_n_u32(0x9e3779b1u ^ n), b = vdupq_n_u32(0x85ebca77u);
    for (; n >= 32; n -= 32, d += 32) {
        if (g_ahead) __builtin_prefetch(d + 160);
        a = vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d)), a, 0x01000193u);
        b = vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d + 16)), b, 0x01000193u);
        a = veorq_u32(a, vshrq_n_u32(b, 15));
    }
    if (n) a = vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d)), a, 0x01000193u);      /* sempre quadword intere */
    vst1q_u32(out, veorq_u32(vmulq_n_u32(a, 0xcc9e2d51u), vextq_u32(b, b, 1)));
}
static u32 sample(const u8 *d, u32 n, u32 phase) {
    uint32x4_t a = vld1q_u32((const u32 *)(const void *)d);
    for (u32 k = phase * 32; k + 32 <= n; k += 256) {
        a = vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d + k)), a, 0x01000193u);
        a = veorq_u32(vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d + k + 16)), a, 0x85ebca77u), vshrq_n_u32(a, 15));
    }
    u32 v[4]; vst1q_u32(v, a);
    return (v[0] * 31u ^ v[1]) * 31u ^ (v[2] * 31u ^ v[3]);
}

/* ---- arrivi ---- */
/* Un pezzo in copia, che nella memoria del gioco sta a p. */
void lot_learn(const u8 *p, const u8 *d, u32 n) {
    const u32 key = lot_key(p, n), at = lot_slot(p);
    Entry *e = NULL;
    for (u32 k = 0; k < WAYS && !e; k++) if (table[at + k].p == p && table[at + k].n == n) e = &table[at + k];
    if (!e) {
        for (u32 k = 0; k < WAYS; k++) { Entry *o = &table[at + k]; if (!o->p) { e = o; break; } if (images - o->seen > OLD && (!e || images - o->seen > images - e->seen)) e = o; }
        if (!e) { g_lots.full++; return; }
        atomic_store_explicit(&g_lot_ready[e - table], 0, memory_order_relaxed);
        if (e->p) g_lots.evicted++;
        *e = (Entry){ .p = p, .n = n };
    }
    u32 sum[4];
    e->seen = images;
    digest(d, n, sum);
    if (memcmp(sum, e->sum, 16)) {
        memcpy(e->sum, sum, 16);
        e->same = 0;
        if (++e->missed >= CHANGING) { g_lots.changing++; atomic_store_explicit(&g_lot_ready[e - table], key | LOT_CHANGES, memory_order_relaxed); }
        return;
    }
    if (++e->same < SETTLED) return;
    for (u32 k = 0; k < 8; k++) e->part[k] = sample(d, n, k);
    e->same = 0; e->ref.v = NULL; e->quick = 0;
    atomic_store_explicit(&g_lot_ready[e - table], key | LOT_STILL, memory_order_relaxed);
}
/* Un pezzo fermo, da leggere dov'è. 0 se è cambiato in modo da non potersi più leggere: il lotto salta un'immagine. */
int lot_open(const u8 *p, u32 n, u32 slot) {
    const u32 at = lot_slot(p);
    Entry *e = &table[slot & (LOT_SLOTS - 1)];
    if (e->p != p || e->n != n) e = NULL;
    for (u32 k = 0; k < WAYS && !e; k++) if (table[at + k].p == p && table[at + k].n == n) e = &table[at + k];
    if (!e) return 0;
    e->seen = images;
    const u32 k = e->same++ % 8;
    for (u32 a = k * 32; a < n; a += 256) __builtin_prefetch(p + a);
    int ok = sample(p, n, k) == e->part[k];
    if (g_lot_check) { u32 sum[4]; digest(p, n, sum); g_lots.checked++; if (ok && memcmp(sum, e->sum, 16)) g_lots.wrong++; }
    if (!ok) {
        g_lots.changed++;
        memset(e->sum, 0, 16); e->same = 0; e->ref.v = NULL;
        e->missed++;
        atomic_store_explicit(&g_lot_ready[e - table], e->missed >= CHANGING ? lot_key(p, n) | LOT_CHANGES : 0, memory_order_relaxed);
        return 0;
    }
    g_lots.still++;
    cur = e; chains = 0; g_lot_on = 1;
    return 1;
}
/* ---- la strada breve ----
 * In gara i lotti arrivano a decine di fila senza che in mezzo cambi niente fuori dal loro posto in memoria VU: stesse matrici, stessi kernel.
 * Al terzo si sa già che cosa succede, e si manda il riferimento senza rileggere i comandi né far girare i microprogrammi.
 * ctx: la versione di tutto il resto (vif.c la aumenta a ogni comando che lo tocca); pro: impronta delle etichette arrivate prima del lotto. */
static struct { u32 ver, prev; int ok; } ctx = { ~0u, ~0u, 0 };
u32 g_lot_min = LOT_MIN;
int g_no_quick, g_quick_wide = 1;                           /* 0, per le prove: servono due lotti buoni di fila */
int lot_quick(u32 ver, u32 pro, LotQuick *o) {
    const ChainLast *const L = &g_chain_last;
    const Entry *const e = cur;
    if (!ctx.ok || ctx.ver != ver || !e->quick || e->pro != pro || !e->ref.v || bank[e->ref.bank].gen != e->gen) return 0;
    if (e->sign.what != L->what || e->sign.color != L->color || e->ref.bones > L->bones) return 0;
    if (!(e->sign.what >> 8 & 1) && e->sign.prim != L->prim) return 0;      /* un'etichetta sola: sta nel contesto */
    const u32 n = e->sign.n & 0xffff;
    const HwMesh m = { L->mesh, n, e->sign.prim >> 15 & 0x7ff, L->alpha == ~0u ? e->ref.alpha : L->alpha };
    u8 *d = g_hw_sink.open(&m, (L->mt ? 32 : 0) + sizeof e->ref);
    if (L->mt) { memcpy(d, L->move, 32); d += 32; }
    memcpy(d, &e->ref, sizeof e->ref);
    g_hw_sink.done();
    g_chains.lots++; g_chains.verts += n; g_lots.hits++; g_lots.quick++;
    *o = (LotQuick){ e->mask, e->pc, e->top };
    return 1;
}
/* Com'è andata la strada lunga. ran: catene partite; simple: nel pezzo solo dati per il suo posto e un avvio; top: fin dove scrive. */
void lot_done(u32 ver, u32 pro, u32 npro, u32 ran, int simple, u32 mask, u32 pc, u32 top) {
    const ChainLast *const L = &g_chain_last;
    const int good = ran == 1 && simple && chains == 1 && cur->ref.v && bank[cur->ref.bank].gen == cur->gen && !L->hud && !g_no_quick;
    ctx.ok = good && (g_quick_wide || ctx.prev == ver); ctx.ver = ver; ctx.prev = good ? ver : ~0u;      /* due di fila sembravano servire (il primo consuma ciò che trova): 3,1 milioni di messaggi uguali anche con uno solo */
    cur->quick = good && (!(cur->sign.what >> 8 & 1) || npro == cur->sign.n >> 16);
    cur->pro = pro; cur->mask = mask; cur->pc = (u16)pc; cur->top = (u16)top;
}
u32 lot_top(void) { return cur->quick ? cur->top : 0; }
void lot_close(void) { cur = NULL; g_lot_on = 0; }
int lot_holds(const u8 *a, u32 n) { return cur && a >= cur->p && a + n <= cur->p + cur->n; }
/* La prima catena del pezzo: i vertici già convertiti, se niente di ciò che la descrive è cambiato. */
const HwRef *lot_find(const LotSign *s) {
    if (!cur || chains++) return NULL;
    if (g_no_banks || !cur->ref.v || bank[cur->ref.bank].gen != cur->gen || memcmp(&cur->sign, s, sizeof *s)) return NULL;
    g_lots.hits++;
    return &cur->ref;
}
/* Se conviene convertirli adesso. Un lotto che cambia descrizione di continuo (il colore unico che pulsa) dopo un po' si lascia stare. */
int lot_wants(u32 n) { return cur && chains == 1 && !g_no_banks && cur->redone < 24 && room(n); }
int bank_alive(u32 b, u32 gen) { return bank[b].gen == gen; }
/* Un lotto nel banco aperto, con i suoi indici. 0: per questa immagine non c'è posto. */
int bank_put(const HwVertex *v, const HwSkin *skin, const u8 *f, u32 n, u32 alpha, HwRef *out, u32 *gen) {
    if (!room(n)) return 0;
    const u32 b = now_, at = bank[b].nv;
    u16 *x = bank[b].index + bank[b].ni;
    memcpy(bank[b].v + at, v, n * sizeof *v); memcpy(bank[b].flag + at, f, n);
    if (skin) memcpy(bank[b].skin + at, skin, n * sizeof *skin);
    float box[4] = { 9e9f, -9e9f, 9e9f, -9e9f };
    for (u32 k = 0; k < n; k++) { box[0] = fminf(box[0], v[k].u); box[1] = fmaxf(box[1], v[k].u); box[2] = fminf(box[2], v[k].v); box[3] = fmaxf(box[3], v[k].v); }
    *out = (HwRef){ bank[b].v + at, skin ? bank[b].skin + at : NULL, bank[b].flag + at, x, hw_strip(x, f, n, at), b, alpha, 0, { box[0], box[1], box[2], box[3] }, { 0 } };
    *gen = bank[b].gen;
    bank[b].nv += n; bank[b].ni += out->ni;
    atomic_fetch_add(&g_bank_ver[b], 1);
    return 1;
}
const HwRef *lot_keep(const LotSign *s, const HwVertex *v, const HwSkin *skin, u32 bones, const u8 *f, u32 n, u32 alpha) {
    const u32 b = now_, at = bank[b].nv;
    u16 *x = bank[b].index + bank[b].ni;
    if (cur->gen == bank[cur->ref.bank].gen && cur->ref.v) cur->redone++;
    memcpy(bank[b].v + at, v, n * sizeof *v); memcpy(bank[b].flag + at, f, n);
    if (skin) memcpy(bank[b].skin + at, skin, n * sizeof *skin);
    float box[4] = { 9e9f, -9e9f, 9e9f, -9e9f };
    for (u32 k = 0; k < n; k++) {
        if (v[k].u < box[0]) box[0] = v[k].u;
        if (v[k].u > box[1]) box[1] = v[k].u;
        if (v[k].v < box[2]) box[2] = v[k].v;
        if (v[k].v > box[3]) box[3] = v[k].v;
    }
    float lo[3] = { v[0].x, v[0].y, v[0].z }, hi[3] = { v[0].x, v[0].y, v[0].z };
    for (u32 k = 1; k < n; k++) { const float q[3] = { v[k].x, v[k].y, v[k].z }; for (int j = 0; j < 3; j++) { if (q[j] < lo[j]) lo[j] = q[j]; if (q[j] > hi[j]) hi[j] = q[j]; } }
    cur->ref = (HwRef){ bank[b].v + at, skin ? bank[b].skin + at : NULL, bank[b].flag + at, x, hw_strip(x, f, n, at), b, alpha, bones, { box[0], box[1], box[2], box[3] }, { (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2 } };
    cur->gen = bank[b].gen; cur->sign = *s;
    bank[b].nv += n; bank[b].ni += cur->ref.ni;
    atomic_fetch_add(&g_bank_ver[b], 1);
    g_lots.built++; g_lots.verts += n;
    return &cur->ref;
}
