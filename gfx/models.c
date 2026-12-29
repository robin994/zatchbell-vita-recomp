/* models.c: un modello intero in un messaggio.
 *
 * Il gioco disegna un modello con un CALL verso una lista preparata una volta per tutte: da 4 a 250 nodi, etichette e pezzi piccoli in mezzo ai lotti.
 * Per spedirla la logica la percorreva ogni volta, un nodo alla volta e quasi sempre fuori dalla cache: più di metà di tutti i nodi della lista,
 * uguali a prima nel 99% dei casi. Qui una lista che si è ripetuta uguale SETTLED volte diventa un elenco: i pezzi piccoli in copia, uno dietro l'altro,
 * e i lotti per indirizzo (lots.c). Da lì la logica manda solo l'elenco e non tocca più la memoria del modello; la VU rilegge un nodo ogni
 * quattro, a turno, e se qualcosa è cambiato percorre la lista vera e fa ricominciare da capo.
 * Tabella e memoria sono della logica; della VU è solo il passaggio a MODEL_STALE. */
#include <stdlib.h>
#include <string.h>
#include "models.h"
#include "gfx.h"
#include "lots.h"
enum { SLOTS = 4096, FULL = 3000, SETTLED = 4, TRIES = 6, ARENA = 6 << 20, NODES = 512, SMALL = 65536, NEVER = 255 };
int g_no_models, g_model_any;
struct ModelStats g_models;
static struct { u32 addr, sum; u8 same, tries; Model *m; } slot[SLOTS];
static _Atomic u32 state[SLOTS], from[SLOTS], to[SLOTS];           /* da parte, stretti: li scorre anche chi legge dal disco */
static u32 used, arena_at; static u8 *arena;
void __attribute__((weak)) pipe_lots_wait(void) {}

static const u8 *at_(u32 a, u32 n) { a &= ~15u; return a < RAM_SIZE && n <= RAM_SIZE - a ? g_stable_lo + a : NULL; }
/* Come pipe_feed: chi viaggia per indirizzo. */
static int is_lot(const u8 *d, u32 n) { return n >= g_lot_min && n <= LOT_MAX && !(n & 15) && !g_no_lots; }

/* Percorre la lista fino al RET. Con node la descrive. 0: lista che non si può riassumere; -1: non ancora (un lotto che la VU non conosce). */
static int walk(u32 a, u32 *sum, ModelNode *node, u32 *nnode, u32 *small, u32 *end) {
    u32 h = 2166136261u, s = 0, hi = 0; int later = 0;
    for (u32 k = 0; k < NODES; k++) {
        const u8 *t = at_(a, 16);
        if (!t || a >> 31) return 0;
        u32 w[4]; memcpy(w, t, 16);
        const u32 n = (w[0] & 0xffff) * 16, id = w[0] >> 28 & 7;
        if (w[0] >> 31 || id == 0 || id == 5 || id == 7) return 0;
        if ((id == 3 || id == 4) && w[1] >> 31) return 0;
        const u8 *d = id == 3 || id == 4 ? at_(w[1], n) : at_(a + 16, n);
        if (!d) return 0;
        for (int j = 0; j < 4; j++) h = (h ^ w[j]) * 16777619u;
        u32 copy = 0;
        if (n && is_lot(d, n)) {
            u32 q; const u32 v = lot_state(d, n, &q);
            if (v == LOT_CHANGES) return 0;
            if (v != LOT_STILL && !g_model_any) later = 1;
        } else if (n) {
            copy = n; s += n;
            if (s > SMALL) return 0;
            for (u32 j = 0; j < n; j += 4) { u32 v; memcpy(&v, d + j, 4); h = (h ^ v) * 16777619u; }
        }
        if (node) { node[k].tag = t; memcpy(node[k].w, w, 16); node[k].data = d; node[k].n = copy; }
        if (a + 16 + (id == 3 || id == 4 ? 0 : n) > hi) hi = a + 16 + (id == 3 || id == 4 ? 0 : n);
        if (id == 6) { *sum = h; *nnode = k + 1; *small = s; *end = hi; return later ? -1 : 1; }
        if (id == 2) a = w[1] & ~15u; else a += 16 + (id == 1 ? n : 0);
    }
    return 0;
}
static void reset(void) {
    pipe_lots_wait();                                              /* nessun messaggio in viaggio guarda più gli elenchi */
    memset(slot, 0, sizeof slot);
    for (u32 k = 0; k < SLOTS; k++) atomic_store_explicit(&state[k], 0, memory_order_relaxed);
    used = arena_at = 0; g_models.resets++;
}
static Model *build(u32 i, u32 addr, const ModelNode *node, u32 nnode, u32 small, u32 end) {
    const u32 need = (u32)(sizeof(Model) + nnode * (sizeof(ModelNode) + sizeof(ModelItem)) + small + 64) & ~15u;
    if (!arena && !(arena = aligned_alloc(64, ARENA))) { g_no_models = 1; return NULL; }
    if (arena_at + need > ARENA) return NULL;
    u8 *o = arena + arena_at; arena_at += need;
    u8 *data = o; o += (small + 15) & ~15u;                         /* i dati davanti: allineati a 16 come nella lista */
    Model *m = (Model *)(void *)o; o += (sizeof *m + 7) & ~7u;
    m->addr = addr; m->nnode = nnode; m->turn = m->seen = 0; m->state = &state[i];
    m->node = (ModelNode *)(void *)o; o += nnode * sizeof *node;
    m->item = (ModelItem *)(void *)o;
    memcpy(m->node, node, nnode * sizeof *node);
    ModelItem *it = m->item - 1; u32 ni = 0;
    for (u32 k = 0; k < nnode; k++) {
        ModelNode *q = &m->node[k]; const u32 n = (q->w[0] & 0xffff) * 16;
        if (q->n) {
            memcpy(data, q->data, n); q->copy = data;
            if (ni && it->slot == ~0u) it->n += n; else { it++; ni++; *it = (ModelItem){ data, n, ~0u }; }
            data += n;
        } else if (n) { u32 s = 0; lot_state(q->data, n, &s); it++; ni++; *it = (ModelItem){ q->data, n, s }; }
    }
    m->nitem = ni;
    atomic_store_explicit(&from[i], addr, memory_order_relaxed); atomic_store_explicit(&to[i], end, memory_order_relaxed);
    atomic_store_explicit(&state[i], MODEL_READY, memory_order_release);
    g_models.built++;
    return m;
}
const Model *model_get(u32 addr) {
    static ModelNode node[NODES];
    if (g_no_models || !g_stable_lo || addr >= RAM_SIZE) return NULL;
    u32 i = (addr >> 4) * 0x9e3779b1u >> 20;
    while (slot[i].addr && slot[i].addr != addr) i = (i + 1) % SLOTS;
    if (slot[i].m) {
        if (atomic_load_explicit(&state[i], memory_order_relaxed) == MODEL_READY) { g_models.sent++; g_models.nodes += slot[i].m->nnode; return slot[i].m; }
        slot[i].m = NULL; slot[i].same = 0; slot[i].tries++; g_models.stale++;      /* l'elenco vecchio resta dov'è finché la memoria non finisce */
    }
    g_models.walked++;
    if (!slot[i].addr) {
        if (used >= FULL) { reset(); i = (addr >> 4) * 0x9e3779b1u >> 20; }
        slot[i].addr = addr; used++;
    }
    if (slot[i].tries >= TRIES) return NULL;
    u32 sum, n, small, end;
    const int r = walk(addr, &sum, node, &n, &small, &end);
    if (!r) { slot[i].tries = NEVER; g_models.refused++; return NULL; }
    if (sum != slot[i].sum) { if (slot[i].sum) slot[i].tries++; slot[i].sum = sum; slot[i].same = 0; return NULL; }
    if (slot[i].same < SETTLED) slot[i].same++;
    if (slot[i].same < SETTLED || r < 0) return NULL;
    if (!(slot[i].m = build(i, addr, node, n, small, end)) && !g_no_models) reset();
    return NULL;                                                   /* questa volta viaggia ancora nodo per nodo */
}
void model_forget(const void *p, u32 n) {
    const uintptr_t d = (uintptr_t)p - (uintptr_t)g_stable_lo;
    if (!g_stable_lo || (const u8 *)p < g_stable_lo || d >= RAM_SIZE) return;
    const u32 a = (u32)d, b = a + n;
    for (u32 k = 0; k < SLOTS; k++)
        if (atomic_load_explicit(&state[k], memory_order_relaxed) == MODEL_READY && atomic_load_explicit(&from[k], memory_order_relaxed) < b && atomic_load_explicit(&to[k], memory_order_relaxed) > a) {
            atomic_store(&state[k], MODEL_STALE); g_models.forgot++;
        }
}
void model_spoil(const Model *m) { atomic_store(m->state, MODEL_STALE); }
/* Un livello nuovo può mettere un altro modello allo stesso indirizzo, e non passa per forza da disc_read: model_forget nelle prove non è mai scattata.
 * Tra un livello e l'altro però il disegno si interrompe: un modello che mancava da qualche immagine, o mai usato, si rilegge tutto. */
u32 g_model_image;
u32 model_step(const Model *mm) {
    Model *m = (Model *)mm; const u32 gap = g_model_image + 1 - m->seen;
    const int fresh = !m->seen;
    m->seen = g_model_image + 1;
    return fresh || gap > 2 ? 1 : 4;
}
int model_check(const Model *mm, u32 step) {
    Model *m = (Model *)mm;                                        /* turn lo tocca solo la VU */
    u32 bad = 0;
    for (u32 k = step > 1 ? m->turn++ % step : 0; k < m->nnode; k += step) {
        const ModelNode *q = &m->node[k];
        if (k + step < m->nnode) __builtin_prefetch(m->node[k + step].tag);
        bad |= (u32)memcmp(q->tag, q->w, 16);
        if (q->n) bad |= (u32)memcmp(q->data, q->copy, q->n);
        if (bad) return 0;
    }
    return 1;
}
int model_same_live(const Model *m) {
    static ModelNode node[NODES]; u32 sum, n, small, end;
    const int r = walk(m->addr, &sum, node, &n, &small, &end);
    if (!r || n != m->nnode) return 0;
    const ModelItem *it = m->item; u32 off = 0;
    for (u32 k = 0; k < n; k++) {
        const u32 q = (node[k].w[0] & 0xffff) * 16;
        if (memcmp(node[k].w, m->node[k].w, 16)) return 0;
        if (!q) continue;
        while (off == it->n) { it++; off = 0; }
        if (node[k].n ? it->slot != ~0u || memcmp(it->p + off, node[k].data, q) : it->p != node[k].data || it->n != q || off) return 0;
        off += q;
    }
    return off == it->n && it == m->item + m->nitem - 1;
}
