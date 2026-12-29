/* pipe.c: vedi pipe.h. Il gioco copia i dati del DMA nel primo anello e prosegue: da lì in poi
 * nessuno guarda più la sua memoria. */
#include <stdatomic.h>
#include "../gfx/smooth.h"
#include "pipe.h"
#include "../gfx/gfx.h"
#include "../gfx/packet.h"
#include "../gfx/lots.h"
#include "../gfx/models.h"
#include "frame.h"
#include <arm_neon.h>

struct PipeStats g_pipe;
u32 g_bench;
ImageTrace *g_trace_images; u32 g_trace_max;
u64 g_ee_idle;                                                          /* il gioco fermo ad aspettare: lo conta l'host */
static ImageTrace *trace_of(u32 n) { return g_trace_images && n < g_trace_max ? &g_trace_images[n] : NULL; }

/* ---- anello di messaggi a lunghezza variabile ---- */
enum { M_VIF1 = 1, M_GIF2, M_GIF3, M_KICK, M_VBLANK, M_WRAP, M_DRAIN, M_HW, M_CHAIN, M_IMAGE, M_NEW, M_BIND, M_PIECE, M_LOT, M_MODEL, M_READY, M_TILES };
typedef struct {
    u8 *mem; u32 size;
    u32 wr;                                          /* del produttore: scritto ma non ancora pubblicato */
    u32 room_at;                                     /* del produttore: l'ultimo head visto */
    _Atomic u32 tail __attribute__((aligned(64)));   /* pubblicato da chi scrive */
    _Atomic u32 head __attribute__((aligned(64)));   /* restituito da chi legge */
    u32 rd, seen;                                    /* del lettore: letto davvero, e l'ultimo tail visto */
    _Atomic int rsleep, wsleep;
    HostEvent *rev, *wev;
    u64 *wait;                                       /* tempo passato dal produttore ad anello pieno */
} Ring;
static Ring *to_gs_;
static void ring_new(Ring *r, u32 size, u64 *wait) { r->mem = aligned_alloc(64, size + 64); r->size = size; r->rev = host_event_new(); r->wev = host_event_new(); r->wait = wait; }
static void ring_publish(Ring *r) {
    atomic_store(&r->tail, r->wr);
    if (atomic_load(&r->rsleep)) host_event_set(r->rev);
}
/* Posto per un messaggio contiguo di n byte: intestazione da 16 e dati. */
static u8 *ring_put(Ring *r, u32 type, u32 n) {
    if (r == to_gs_) zlots_flush();                              /* prima la fila di lotti rimasta aperta */
    u32 need = 16 + ((n + 15) & ~15u);
    for (;;) {
        u32 at = r->wr % r->size, end = r->size - at, total = need > end ? end + need : need;
        if (total > r->size - (r->wr - r->room_at)) r->room_at = atomic_load(&r->head);
        u32 head = r->room_at, room = r->size - (r->wr - head);
        if (total <= room) {
            if (need > end) { u32 h[4] = { M_WRAP, 0, end, 0 }; memcpy(r->mem + at, h, 16); r->wr += end; at = 0; }
            u32 h[4] = { type, n, need, 0 };
            memcpy(r->mem + at, h, 16);
            r->wr += need;
            return r->mem + at + 16;
        }
        u64 t = host_usec();
        ring_publish(r);
        atomic_store(&r->wsleep, 1);
        if (atomic_load(&r->head) == head) { if (r == to_gs_) PART(1, SEC_IDLE, host_event_wait(r->wev)); else host_event_wait(r->wev); }
        atomic_store(&r->wsleep, 0);
        *r->wait += host_usec() - t;
    }
}
/* Ogni quanto si sveglia chi legge: a pezzi grossi, non a ogni messaggio. */
static void ring_lazy(Ring *r) { if (r->wr - atomic_load_explicit(&r->tail, memory_order_relaxed) >= (r == to_gs_ ? 32768u : 8192u)) ring_publish(r); }      /* un lotto fermo sono 32 byte: 8 KB sono già 250 */
/* Restituisce lo spazio letto. A blocchi, perché ogni operazione atomica è una barriera e sul core del GS aspetta anche le scritture verso la
 * memoria della GPU: farne sei a messaggio, per 2500 messaggi, costava più dei messaggi stessi. */
static void ring_return(Ring *r) {
    if (r->rd == atomic_load_explicit(&r->head, memory_order_relaxed)) return;
    atomic_store(&r->head, r->rd);
    /* chi scrive riparte quando c'è almeno un quarto di spazio, o quando è tutto letto */
    if (atomic_load(&r->wsleep) && atomic_load(&r->tail) - r->rd <= r->size * 3 / 4) host_event_set(r->wev);
}
static u8 *ring_get(Ring *r, u32 *type, u32 *n, u32 *step) {
    for (;;) {
        u32 h = r->rd, m[4];
        if (h == r->seen && h == (r->seen = atomic_load(&r->tail))) { ring_return(r); return NULL; }
        memcpy(m, r->mem + h % r->size, 16);
        if (m[0] == M_WRAP) { r->rd = h + m[2]; continue; }
        *type = m[0]; *n = m[1]; *step = m[2];
        return r->mem + h % r->size + 16;
    }
}
static void ring_done(Ring *r, u32 step) {
    r->rd += step;
    if (r->rd - atomic_load_explicit(&r->head, memory_order_relaxed) >= r->size / 16) ring_return(r);
}
static void ring_wait(Ring *r) {
    atomic_store(&r->rsleep, 1);
    if (atomic_load(&r->head) == atomic_load(&r->tail)) host_event_wait(r->rev);
    atomic_store(&r->rsleep, 0);
}

static Ring to_vu, to_gs;
static _Atomic u32 chains_out, chains_in;            /* liste spedite e lette per intero */
static HostEvent *chain_ev;
static _Atomic u32 lots_out, lots_in, lots_want;     /* pezzi fermi spediti per indirizzo, e già letti */
static void chain_feed(void *u, const u8 *d, u32 n) { (void)u; PART(1, 49, vif1_feed_held(hw_chain_piece(d, n), n)); }
int pipe_chain_done(void) { return atomic_load(&chains_in) == atomic_load(&chains_out); }
#ifdef PARTS
volatile u32 g_section[2];
#endif
/* lista=2: impronta di ogni lista alla partenza e a lettura finita. Se cambia, il gioco ne ha riusato la memoria troppo presto. */
static u32 chain_sum[64], sum_bad, sum_all;
static void sum_feed(void *u, const u8 *d, u32 n) { u32 h = *(u32 *)u; for (u32 k = 0; k + 4 <= n; k += 4) { u32 w; memcpy(&w, d + k, 4); h = (h ^ w) * 0x01000193u; h ^= h >> 15; } *(u32 *)u = h; }
static void sum_check(u32 tadr, u32 n, const Moving *m, u32 nm) {
    u32 h = 0x811c9dc5u;
    vif1_chain(tadr, m, nm, sum_feed, NULL, &h);
    if (h != chain_sum[n & 63] && ++sum_bad <= 20) rt_log("LISTA %u cambiata durante la lettura, %08x", n, tadr);
    if (++sum_all % 5000 == 0) rt_log("liste controllate %u, cambiate %u", sum_all, sum_bad);
}
static void run_chain(const u8 *d) {                /* messaggio: indirizzo, quanti pezzi copiati, i pezzi (posto e misura), i dati */
    u32 h[2]; Moving m[MOVING];
    memcpy(h, d, 8);
    const u8 *data = d + 16 + h[1] * 16;
    for (u32 k = 0; k < h[1]; k++) { memcpy(&m[k].at, d + 16 + k * 16, 8); m[k].copy = data; data += m[k].size; }
    vif1_forget();
    vif1_chain(h[0], m, h[1], chain_feed, vif1_pair, NULL);                         /* la lista sta ferma finché non è finita */
    vif1_release(); zlots_flush();
    if (g_dma_defer == 2) sum_check(h[0], atomic_load(&chains_in), m, h[1]);
}
/* Un modello intero (gfx/models.c): la stessa sequenza che la logica avrebbe spedito nodo per nodo. */
static void run_model(const Model *m) {
    if (!model_check(m, model_step(m))) {                        /* qualcosa è cambiato: si percorre la lista vera, e la logica ricomincia a impararla */
        model_spoil(m); g_models.live++;
        vif1_chain(m->addr, NULL, 0, chain_feed, NULL, NULL);
        vif1_release();
        return;
    }
    for (u32 k = 0; k < m->nitem; k++) {
        const ModelItem *const i = &m->item[k];
        if (i->slot == ~0u) { vif1_feed(i->p, i->n); continue; }
        if (k + 2 < m->nitem) __builtin_prefetch(m->item[k + 2].p);
        const u32 v = atomic_load_explicit(&g_lot_ready[i->slot], memory_order_relaxed);
        if (v == (lot_key(i->p, i->n) | LOT_STILL)) { PART(1, 56, vif1_lot(i->p, i->n, i->slot)); continue; }
        model_spoil(m);                              /* un lotto non è più fermo: questa volta si legge sul posto */
        if (!(v & LOT_CHANGES)) lot_learn(i->p, i->p, i->n);
        vif1_feed_held(i->p, i->n);
        vif1_release();
    }
}
static void lot_read(void) { if (atomic_fetch_add(&lots_in, 1) + 1 == atomic_load(&lots_out) && atomic_load(&lots_want)) host_event_set(chain_ev); }
static _Atomic u32 flips_out, flips_in;              /* immagini chieste dal gioco e arrivate in fondo */
static HostEvent *flip_ev, *drained;

/* ---- pacchetti ---- */
enum { NPACKET = 4 };
static Packet packets[NPACKET];
static _Atomic u32 pk_sent, pk_done, pk_drain;
static HostEvent *pk_full, *pk_free;
/* Sulla Vita i vertici per la GPU si scrivono subito dove la GPU li legge: memoria senza cache, così un'immagine non si porta via la L2,
 * che serve al gioco. Un posto si riusa quando la GPU ha finito, tre immagini dopo. */
enum { HV_SLOTS = 10, HV_FREE = -2, HV_BUSY = -1 };
static HwVertex *hv_mem[HV_SLOTS];
static u16 *index_mem[HV_SLOTS]; static float (*bone_mem[HV_SLOTS])[3][4]; static PkVertex *gv_mem[HV_SLOTS];       /* stessa vita: niente copie né allocazioni di vitaGL a ogni immagine */
static _Atomic u32 hv_used[HV_SLOTS];
static u32 hv_at;
static int hv_direct;
static HostEvent *gl_ready;
Packet *packet_next(void) {
    u32 k = atomic_load(&pk_sent);
    u64 t = 0;
    while (k - atomic_load(&pk_done) >= NPACKET) { if (!t) t = host_usec(); PART(0, SEC_IDLE, host_event_wait(pk_free)); }
    if (t) g_pipe.gs_wait_out += host_usec() - t;
    if (hv_direct) {                                                    /* un posto che né un pacchetto in volo né la GPU stanno ancora usando */
        u32 frames = g_pipe.frames, best = ~0u;
        for (u32 n = 0; n < HV_SLOTS && best == ~0u; n++) {
            u32 b = (hv_at + n) % HV_SLOTS, used = atomic_load(&hv_used[b]);
            if (used == HV_FREE || (used != HV_BUSY && frames - used >= 3)) best = b;
        }
        if (best == ~0u) best = hv_at;
        hv_at = (best + 1) % HV_SLOTS;
        atomic_store(&hv_used[best], HV_BUSY);
        packets[k % NPACKET].hv = hv_mem[best]; packets[k % NPACKET].index = index_mem[best]; packets[k % NPACKET].gv = gv_mem[best]; packets[k % NPACKET].bone = bone_mem[best]; packets[k % NPACKET].hv_slot = best;
    }
    return &packets[k % NPACKET];
}
void packet_submit(Packet *p) { (void)p; atomic_fetch_add(&pk_sent, 1); host_event_set(pk_full); }

/* ---- thread ---- */
u32 g_pipe_hash; int g_pipe_hashing;                 /* prove: impronta della geometria che va al GS */
static u32 hash_words(u32 h, const void *p, u32 n) { const u8 *d = p; for (u32 k = 0; k + 4 <= n; k += 4) { u32 w; memcpy(&w, d + k, 4); h = (h ^ w) * 0x01000193u; } return h; }
static u32 hash_verts(u32 h, const u8 *d, u32 n, int uv) {                  /* senza texture le UV sono avanzi della memoria VU: non contano */
    for (u32 k = 0; k < n; k++, d += sizeof(HwVertex)) { HwVertex v; memcpy(&v, d, sizeof v); if (!uv) v.u = v.v = 0; h = hash_words(h, &v, sizeof v); }
    return h;
}
/* Ciò che si disegna, non come viaggia: costanti e ossa in vigore, vertici, strisce. Un lotto per riferimento e lo stesso coi vertici dentro danno la stessa impronta. */
static void hash_message(u32 type, const u8 *d, u32 n) {
    static u8 par[sizeof(HwParams)], pal[BONES * 48];
    if (type == M_KICK) { g_pipe_hash = hash_words((g_pipe_hash ^ type ^ n << 4) * 0x01000193u, d, n); return; }
    if (type != M_HW) return;                                               /* solo la geometria: le texture si spezzano in modo diverso a ogni giro */
    HwMesh m; memcpy(&m, d, sizeof m); d += sizeof m;
    if (m.what & HW_PARAMS) { memcpy(par, d, sizeof par); d += sizeof par; }
    if (m.what & HW_BONES) { u32 nb; memcpy(&nb, d, 4); memcpy(pal, d + 16, nb * 48); d += 16 + nb * 48; }
    u32 h = hash_words(g_pipe_hash ^ m.n ^ m.prim << 12 ^ (m.what & ~(u32)(HW_PARAMS | HW_BONES | HW_REF)) << 24, par, sizeof par);
    if (m.what & HW_MOVE) { h = hash_words(h, d, 32); d += 32; }
    if (m.what & HW_REF) {
        HwRef r; memcpy(&r, d, sizeof r);
        h = hash_words(hash_verts(h, (const u8 *)r.v, m.n, m.prim & 16), r.f, m.n);
        if (m.what & HW_SKIN) h = hash_words(hash_words(h, r.skin, m.n * sizeof *r.skin), pal, r.bones * 48);
    } else h = hash_words(hash_verts(h, d, m.n, m.prim & 16), d + m.n * sizeof(HwVertex), m.n);
    g_pipe_hash = (h ^ m.alpha) * 0x01000193u;
}
/* ELENCO=file (numeri di messaggio, u32) e STESI=file: quei lotti scritti per esteso, costanti e vertici, con ossa e movimento delle UV già applicati come fa lo shader.
 * Serve a confrontare un lotto per riferimento con lo stesso lotto coi vertici dentro. */
static void hash_spread(u32 type, const u8 *d) {
    static FILE *out; static u32 *list, count, next, seq; static int set; static u8 par[sizeof(HwParams)]; static float pal[BONES][3][4];
    if (!set++ && getenv("ELENCO")) { FILE *l = fopen(getenv("ELENCO"), "rb"); if (l) { list = malloc(4 << 20); count = (u32)fread(list, 4, 1 << 20, l); fclose(l); } out = fopen(getenv("STESI"), "wb"); }
    const u32 me = seq++;
    if (!out || type != M_HW) { if (next < count && list[next] == me) next++; return; }
    HwMesh m; memcpy(&m, d, sizeof m); d += sizeof m;
    if (m.what & HW_PARAMS) { memcpy(par, d, sizeof par); d += sizeof par; }
    if (m.what & HW_BONES) { u32 nb; memcpy(&nb, d, 4); memcpy(pal, d + 16, nb * 48); d += 16 + nb * 48; }
    if (next >= count || list[next] != me) return;
    next++;
    static HwVertex v[256]; static u8 f[256]; float mv[8] = { 1, 0, 0, 0, 1, 0 };
    if (m.what & HW_MOVE) { const float *t = (const float *)(const void *)d; memcpy(mv, (float[6]){ t[0], t[1], t[2], t[3], t[4], t[5] }, 24); d += 32; } else memcpy(mv, (float[6]){ 1, 0, 0, 0, 1, 0 }, 24);
    if (m.what & HW_REF) {
        HwRef r; memcpy(&r, d, sizeof r); memcpy(v, r.v, m.n * sizeof *v); memcpy(f, r.f, m.n);
        for (u32 k = 0; k < m.n; k++) {
            HwVertex *const o = v + k; const HwVertex q = *o;
            o->u = mv[0] * q.u + mv[1] * q.v + mv[2]; o->v = mv[3] * q.u + mv[4] * q.v + mv[5];
            if (!(m.what & HW_SKIN)) continue;
            const HwSkin s = r.skin[k]; const float w = (float)(s.hi << 8 | s.lo) / 65535; float *const x = &o->x;
            for (int c = 0; c < 3; c++) {
                const float *a = pal[s.a][c], *b = pal[s.b][c];
                x[c] = w * (a[0] * q.x + a[1] * q.y + a[2] * q.z + a[3]) + (1 - w) * (b[0] * q.x + b[1] * q.y + b[2] * q.z + b[3]);
                if (m.what & HW_LIT) { float n = (a[0] * (q.c[0] - 128) + a[1] * (q.c[1] - 128) + a[2] * (q.c[2] - 128)) / 127; o->c[c] = (u8)(128.5f + 127 * (n > 1 ? 1 : n < -1 ? -1 : n)); }
            }
        }
    } else { memcpy(v, d, m.n * sizeof *v); memcpy(f, d + m.n * sizeof *v, m.n); }
    const u32 h[4] = { me, m.n, m.prim, m.what & ~(u32)(HW_PARAMS | HW_BONES | HW_REF | HW_SKIN | HW_MOVE) | m.alpha << 16 };
    fwrite(h, 4, 4, out); fwrite(par, 1, sizeof par, out); fwrite(v, sizeof *v, m.n, out); fwrite(f, 1, m.n, out);
}
static void gs_thread(void *u) {
    (void)u;
    host_fp_vector();
    for (;;) {
        u32 type, n, step;
        u8 *d;
        u64 t0 = host_usec(), w0 = g_pipe.gs_wait_out;
        static u32 images; static u64 before; int flip = 0;
        while ((d = ring_get(&to_gs, &type, &n, &step))) {
            if (g_pipe_hashing) {
                static FILE *f; static int set; static u32 frame; if (!set++) f = getenv("IMPRONTE") ? fopen(getenv("IMPRONTE"), "wb") : NULL;      /* una riga per messaggio, per trovare il primo diverso */
                if (f) g_pipe_hash = 0;
                hash_message(type, d, n);
                if (type == M_VBLANK) frame++;
                if (f && (type == M_HW || type == M_KICK)) { HwMesh m = { 0 }; if (type == M_HW) memcpy(&m, d, sizeof m); fwrite(&(u32[4]){ frame, type << 24 | (m.what & 0xffffff), m.n, g_pipe_hash }, 16, 1, f); hash_spread(type, d);  }
            }
            g_at[4] = type;
            switch (type) {
            case M_GIF2: PART(0, 3, gif_feed(2, d, n / 16)); break;
            case M_GIF3: gif_feed(3, d, n / 16); break;
            case M_KICK: PART(0, 2, gif_packet(d, n / 16)); break;
            case M_HW: PART(0, 21, gif_hw(d)); break;
            case M_READY: PART(0, 22, gif_ready(d, n)); break;
            case M_TILES: PART(0, 23, gif_tiles(d, n)); break;
            case M_IMAGE: { struct Blob *b; memcpy(&b, d, sizeof b); PART(0, 1, gif_image(n > sizeof b ? 3 : 2, b)); break; }
            case M_NEW: image_begin(); break;
            case M_BIND: { ImageSource *s; u32 a[2]; memcpy(a, d, 8); memcpy(&s, d + 8, sizeof s); image_bind(s, a[0], a[1]); break; }
            case M_VBLANK: { u64 r[4]; memcpy(r, d, 32); PART(0, 4, gs_frame(r[0], r[1], r[2], r[3]));
                { u32 us = 0; if (n > 32) memcpy(&us, d + 32, 4); rec_tick(n > 32, us); }
                if (n > 32) { atomic_fetch_add(&flips_in, 1); host_event_set(flip_ev); flip = 1; } break; }
            case M_DRAIN: rec_finish(); atomic_store(&pk_drain, 1); host_event_set(pk_full); while (atomic_load(&pk_done) != atomic_load(&pk_sent)) host_event_wait(pk_free); atomic_store(&pk_drain, 0); host_event_set(drained); break;
            }
            ring_done(&to_gs, step);
            if (type == M_VBLANK) { u64 t = host_usec(); g_pipe.gs += t - t0 - (g_pipe.gs_wait_out - w0); t0 = t; w0 = g_pipe.gs_wait_out;
                if (flip) { ImageTrace *r = trace_of(images++); if (r) r->gs = (u32)(g_pipe.gs - before); before = g_pipe.gs; flip = 0; } }   /* anche se l'anello non si svuota mai */
        }
        g_pipe.gs += host_usec() - t0 - (g_pipe.gs_wait_out - w0);
        g_at[4] = 99;
        PART(0, SEC_IDLE, ring_wait(&to_gs));
    }
}
static void copy_to(Ring *r, int type, const u8 *d, u32 n) {
    while (n) {                                       /* a pezzi: un'immagine può essere più grande dell'anello */
        u32 k = n < 131072 ? n : 131072;
        memcpy(ring_put(r, (u32)type, k), d, k);
        ring_lazy(r);
        d += k; n -= k;
    }
}
static void copy_to_gs(int type, const u8 *d, u32 n) { copy_to(&to_gs, type, d, n); }
/* ---- immagini per riferimento ----
 * Il gioco rimanda a ogni immagine tutte le texture che usa, fino a 3 MB, sempre dagli stessi indirizzi e quasi sempre uguali: farli
 * passare da due core per scoprirlo costava 15 ms. Qui di ogni immagine si rilegge una riga di memoria su 16, più un'altra che gira;
 * se coincidono, al GS va solo il riferimento al contenuto che ha già. Un cambiamento minuscolo si vede al più dopo 16 invii. */
struct RefStats g_refs, g_refs3;
enum { SOURCES = 4096, IMAGE_MIN = 1024 };
/* Due strade: le texture dentro la lista (percorso 2) le guarda il thread della VU, quelle del canale 2 (percorso 3) la logica, che le copiava
 * due volte: 300-475 KB e 2-3 ms a passo. Ognuna ha la sua tabella; il confronto si fa sempre al momento dell'invio. */
static struct Refs { Ring *r; int type; u32 tickets, left, image; struct RefStats *stats; ImageSource source[SOURCES]; } by_vu = { .r = &to_gs, .type = M_GIF2, .stats = &g_refs }, by_game = { .r = &to_vu, .type = M_GIF3, .stats = &g_refs3 };
int g_no_refs, g_no_refs3;

static u32 image_sum(const u8 *d, u32 n, u32 phase) {
    uint32x4_t a = vdupq_n_u32(0x9e3779b1u);
    /* Una tavolozza cambia anche di quattro colori soli: a campione sfuggiva per qualche invio. Fino a 4 KB si legge tutto. */
    const u32 step = n <= 4096 ? 32 : 512;
    for (u32 k = n <= 4096 ? 0 : phase * 32; k + 32 <= n; k += step) {
        __builtin_prefetch(d + k + 2048);
        a = vmlaq_n_u32(vld1q_u32((const u32 *)(const void *)(d + k)), a, 0x01000193u);
        a = veorq_u32(vmlaq_n_u32(vld1q_u32((const u32 *)(const void *)(d + k + 16)), a, 0x85ebca77u), vshrq_n_u32(a, 15));
    }
    u32 v[4]; vst1q_u32(v, a);
    return (v[0] * 31u ^ v[1]) * 31u ^ (v[2] * 31u ^ v[3]);
}
static void image_send(struct Refs *w, const u8 *d, u32 n) {
    u32 i = (u32)((uintptr_t)d >> 4) * 0x9e3779b1u >> 20;
    ImageSource *s = &w->source[i], *o = &w->source[i ^ 1];
    if ((s->d != d || s->n != n) && ((o->d == d && o->n == n) || (s->d && !o->d))) s = o;
    if (s->d == d && s->n == n) {
        u32 p = 1 + s->turn % 15;
        s->turn++;
        const int same = image_sum(d, n, 0) == s->sum[0] && (n <= 4096 || image_sum(d, n, p) == s->sum[p]);
        if (same) {
            if (image_pin(s)) {      /* 16 byte, non solo il puntatore: percorso 3 */
                memcpy(ring_put(w->r, M_IMAGE, w == &by_game ? 16 : sizeof s->blob), &s->blob, sizeof s->blob); ring_lazy(w->r); w->stats->refs++; return;
            }
        } else s->d = NULL;
    }
    if (s->d != d || s->n != n) { s->d = d; s->n = n; s->turn = 0; for (u32 p = 0; p < (n <= 4096 ? 1u : 16u); p++) s->sum[p] = image_sum(d, n, p); }
    s->ticket = ++w->tickets;
    w->stats->sent++; w->stats->bytes += n;
    ring_put(w->r, M_NEW, 0);
    copy_to(w->r, w->type, d, n);
    u8 *m = ring_put(w->r, M_BIND, 8 + sizeof s);
    memcpy(m, &(u32[2]){ s->ticket, n }, 8); memcpy(m + 8, &s, sizeof s);
    ring_lazy(w->r);
}
static void send_gif(struct Refs *w, const u8 *d, u32 qwc, int stable) {
    u32 left = w->left, image = w->image;            /* quadword del tag ancora aperto; image: è un'immagine e non ne è passato ancora niente */
    u32 from = 0, at = 0;
    while (at < qwc) {
        if (!left) {
            u32 t[2]; memcpy(t, d + at * 16, 8);
            u32 loops = t[0] & 0x7fff, regs = t[1] >> 28 ? t[1] >> 28 : 16, flg = t[1] >> 26 & 3;
            left = flg == 0 ? loops * regs : flg == 1 ? (loops * regs + 1) / 2 : loops; image = flg >= 2;
            at++;
            continue;                                /* sul canale 2 l'etichetta viaggia da sola e l'immagine è il pezzo dopo */
        }
        if (image && stable && left <= qwc - at && left * 16 >= IMAGE_MIN) {
            copy_to(w->r, w->type, d + from * 16, (at - from) * 16);
            image_send(w, d + at * 16, left * 16);
            at += left; left = 0; from = at;
            continue;
        }
        u32 k = left < qwc - at ? left : qwc - at;
        at += k; left -= k; image = 0;
    }
    copy_to(w->r, w->type, d + from * 16, (at - from) * 16);
    w->left = left; w->image = image;
}
static void link_gif(int path, const u8 *d, u32 qwc) {
    if (path != 2) { copy_to_gs(M_GIF3, d, qwc * 16); return; }
    PART(1, 1, send_gif(&by_vu, d, qwc, d >= g_stable_lo && d < g_stable_hi && !g_no_refs));
}
static void link_kick(const v128 *mem, u32 a, u32 mask) {
    u32 q = gif_packet_size(mem, a, mask), k;
    u8 *o;
    if (!q) return;
    o = ring_put(&to_gs, M_KICK, q * 16);
    a &= mask;
    k = mask + 1 - a < q ? mask + 1 - a : q;
    memcpy(o, &mem[a], k * 16);
    if (k < q) memcpy(o + k * 16, mem, (q - k) * 16);
    ring_lazy(&to_gs);
}
static u8 *link_open(u32 q) { return ring_put(&to_gs, M_KICK, q * 16); }
static void link_tiles(const u8 *first, const u8 *more, u32 n) {
    if (by_vu.left) { for (u32 k = 0; k <= n; k++) { u8 t[TILE]; memcpy(t, first, TILE); if (k) { const u8 *m = more + (k - 1) * TILE_MORE; memcpy(t + 96, m, 64); memcpy(t + 224, m + 64, 8); memcpy(t + 256, m + 72, 8); } link_gif(2, t, TILE / 16); } return; }
    u8 *const o = ring_put(&to_gs, M_TILES, TILE + n * TILE_MORE);
    memcpy(o, first, TILE); memcpy(o + TILE, more, n * TILE_MORE);
    ring_publish(&to_gs);
}
static u8 *link_ready(u32 n) { return ring_put(&to_gs, M_READY, n); }
static void link_done(void) { ring_lazy(&to_gs); }
static u8 *hw_begin(const HwMesh *m, u32 size) { u8 *o = ring_put(&to_gs, M_HW, sizeof *m + size); memcpy(o, m, sizeof *m); return o + sizeof *m; }
static void hw_end(void) { ring_lazy(&to_gs); }

static void vu_thread(void *u) {
    (void)u;
    host_fp_vector();
    for (;;) {
        u32 type, n, step;
        u8 *d;
        u64 t0 = host_usec(), w0 = g_pipe.vu_wait_out;
        static u32 images; static u64 before;
        while ((d = ring_get(&to_vu, &type, &n, &step))) {
            g_at[5] = type;
            if (type == M_VIF1) vif1_feed(d, n);
            else if (type == M_CHAIN) { PART(1, 0, run_chain(d)); hw_chain_read(); atomic_fetch_add(&chains_in, 1); host_event_set(chain_ev); hw_chain_signal(); }
            else if (type == M_LOT) {
                u32 a[3]; memcpy(a, d, 12);
                PART(1, 56, vif1_lot(g_stable_lo + a[0], a[1], a[2]));
                lot_read();
            }
            else if (type == M_MODEL) { const Model *m; memcpy(&m, d, sizeof m); PART(1, 57, run_model(m)); lot_read(); }
            else if (type == M_PIECE) { u32 a[4]; memcpy(a, d, 16); PART(1, 48, lot_learn(g_stable_lo + a[0], d + 16, a[1])); vif1_feed(d + 16, a[1]); }
            else if (type == M_GIF3) PART(1, 58, copy_to_gs(M_GIF3, d, n));
            else if (type == M_IMAGE || type == M_NEW || type == M_BIND) { memcpy(ring_put(&to_gs, type, n), d, n); ring_lazy(&to_gs); }
            else { if (type == M_VBLANK && n > 32) { lots_image(); zlots_image(); g_model_image++; } memcpy(ring_put(&to_gs, type, n), d, n); ring_publish(&to_gs); }
            ring_done(&to_vu, step);
            if (type == M_VBLANK) { u64 t = host_usec(); g_pipe.vu += t - t0 - (g_pipe.vu_wait_out - w0); t0 = t; w0 = g_pipe.vu_wait_out;
                if (n > 32) { ImageTrace *r = trace_of(images++); if (r) r->vu = (u32)(g_pipe.vu - before); before = g_pipe.vu; } }   /* anche se l'anello non si svuota mai */
        }
        g_pipe.vu += host_usec() - t0 - (g_pipe.vu_wait_out - w0);
        ring_publish(&to_gs);
        g_at[5] = 99;
        PART(1, SEC_IDLE, ring_wait(&to_vu));
    }
}
int __attribute__((weak)) host_film_showing(void) { return 0; }
void __attribute__((weak)) host_film_tick(void) {}
void pipe_wake_gl(void) { host_event_set(pk_full); }      /* comincia un filmato: il thread GL lo mostra da solo finché il gioco non disegna */
/* Quante immagini mostrare per ogni passo del gioco: quante ne passano sullo schermo mentre il core più carico ne prepara uno. Decide la media degli
 * ultimi passi. Se il gioco ce la fa da solo è una: nessuna immagine inventata. */
StepTrace *g_steps; u32 g_steps_max, g_steps_n;
static int smooth_steps(void) {
    static u64 at, vu, gs, idle, wait; static u32 load[24], n; static int steps = 1;
    const u64 now = host_usec();
    const u64 ee = now - at - (g_ee_idle - idle) - (g_pipe.game_wait - wait);
    u64 m = g_pipe.vu - vu > g_pipe.gs - gs ? g_pipe.vu - vu : g_pipe.gs - gs;
    if (ee > m && ee < 1000000) m = ee;
    at = now; vu = g_pipe.vu; gs = g_pipe.gs; idle = g_ee_idle; wait = g_pipe.game_wait;
    const u32 show = g_frame_limit == 50 ? 20000 : 16683;
    if (g_frame_limit != 50 && g_frame_limit != 60) return steps = 1;
    load[n++ % 24] = m < 80000 ? (u32)m : 80000;                         /* un caricamento non conta come carico */
    u32 now6 = 0, all = 0;                                              /* le medie: un picco lo assorbono le due immagini in coda */
    for (u32 k = 0; k < 24; k++) { all += load[k]; if (k < 6) now6 += load[(n - 1 - k) % 24]; }
    if (now6 / 6 > (u32)steps * show * 97 / 100 && steps < 4) { steps++; for (u32 k = 0; k < 24; k++) load[k] = now6 / 6; }
    else if (steps > 1 && all / 24 < (u32)(steps - 1) * show * 92 / 100 && now6 / 6 < (u32)(steps - 1) * show * 92 / 100) steps--;
    return steps;
}
/* Quante immagini per questa scena: tante quanti i vblank che il gioco ci ha messo, così il moto resta uniforme e la logica va al suo passo naturale.
 * Quel che avanza nella divisione (a 50 e a 30) passa alla scena dopo. g_pace: 0 un numero fisso (smooth_steps), 1 i vblank del passo prima, 2 di questo. */
int g_pace = 1;
static int paced_steps(u32 ticks) {
    static u32 last = 1; static int left;
    const u32 t = g_pace == 1 ? last : ticks;
    last = ticks;
    if (t > 6) { left = 0; return 1; }                                  /* una pausa, non un passo */
    const int num = g_frame_limit == 50 ? 5 : g_frame_limit == 30 ? 3 : 6;
    left += (int)t * num;
    int n = left / 6; if (n < 1) n = 1;
    left -= n * 6; if (left < -6) left = -6;
    return n;
}
static void gl_thread(void *u) {
    (void)u;
    host_gl_open();
    gl_init();
    hv_direct = !(g_gl_test & 128);
    for (u32 k = 0; k < HV_SLOTS; k++) { hv_mem[k] = gl_alloc(sizeof(HwVertex) * PK_HW); index_mem[k] = gl_alloc(sizeof(u16) * PK_INDEX); gv_mem[k] = gl_alloc(sizeof(PkVertex) * PK_GV); bone_mem[k] = gl_alloc(48 * PK_BONES); hv_used[k] = HV_FREE; hv_direct &= hv_mem[k] && index_mem[k] && gv_mem[k] && bone_mem[k]; }
    lots_init(gl_alloc_still);
    host_event_set(gl_ready);
    for (;;) {
        const u32 k = atomic_load(&pk_done);
        u32 n = 0; const Packet *v[NPACKET];
        for (;;) {                                                      /* una scena intera: di solito un pacchetto. Se non ci sono più posti, o qualcuno aspetta che si finisca, quel che c'è */
            while (k + n == atomic_load(&pk_sent)) {
                if (n && atomic_load(&pk_drain)) break;
                if (!n && host_film_showing()) host_film_tick(); else host_event_wait(pk_full);
            }
            if (k + n == atomic_load(&pk_sent)) break;
            v[n] = &packets[(k + n) % NPACKET]; n++;
            if (v[n - 1]->end || n == NPACKET) break;
        }
        const Packet *p = v[n - 1];
        u64 t = host_usec();
        if (g_smooth == 2 && p->end) g_smooth_steps = g_pace ? paced_steps(p->ticks) : smooth_steps();
        gl_run(v, n);
        if (g_steps_max && p->end && g_steps_n < g_steps_max) g_steps[g_steps_n++] = (StepTrace){ (u32)host_usec(), p->at, p->ticks, (u32)g_smooth_steps, g_smoothed.moved };
        if (g_bench && p->end && (g_bench < 30000 ? g_vblanks >= g_bench : p->nindex >= g_bench)) { g_bench = 0; gl_bench(p); }
        g_pipe.gl += host_usec() - t;
        { static u32 images, cmds, index; static u64 before, swap;
          for (u32 j = 0; j < n; j++) { cmds += v[j]->ncmd; index += v[j]->nindex; }
          if (p->end) { ImageTrace *r = trace_of(images++); if (r) { r->gl = (u32)(g_pipe.gl - before); r->swap = (u32)(g_gl.us[0] - swap); r->cmds = cmds; r->index = index; } before = g_pipe.gl; swap = g_gl.us[0]; cmds = index = 0; } }
        for (u32 j = 0; j < n; j++) if (hv_direct) atomic_store(&hv_used[v[j]->hv_slot], p->end ? g_pipe.frames : g_pipe.frames + 1);         /* un pacchetto spezzato è dell'immagine che deve ancora finire */
        if (p->end) g_pipe.frames++;
        atomic_store(&pk_done, k + n);
        host_event_set(pk_free);
    }
}
/* La catena DMA arriva a pezzetti (oltre mille a immagine): finché il messaggio non è pubblicato i dati del VIF1 si accodano lì. */
static u32 open_at, open_n;
static int extend(const u8 *d, u32 n) {
    Ring *r = &to_vu;
    u32 old = 16 + ((open_n + 15) & ~15u), need = 16 + ((open_n + n + 15) & ~15u);
    if (!open_n || r->wr != open_at + old || (s32)(open_at - atomic_load_explicit(&r->tail, memory_order_relaxed)) < 0) return 0;
    if (open_at % r->size + need > r->size || open_at + need - (r->room_at = atomic_load(&r->head)) > r->size) return 0;    /* room_at: ring_put conta che wr non lo superi mai di più di un giro */
    memcpy(r->mem + open_at % r->size + 16 + open_n, d, n);
    open_n += n;
    u32 h[4] = { M_VIF1, open_n, need, 0 };
    memcpy(r->mem + open_at % r->size, h, 16);
    r->wr = open_at + need;
    ring_lazy(r);
    return 1;
}
void pipe_feed(int ch, const u8 *d, u32 n) {
    if (ch == 1 && n >= g_lot_min && n <= LOT_MAX && !(n & 15) && d >= g_stable_lo && d < g_stable_hi && !g_no_lots) {
        u32 slot = 0; const u32 s = lot_state(d, n, &slot), a[4] = { (u32)(d - g_stable_lo), n, slot };
        if (s == LOT_STILL) { memcpy(ring_put(&to_vu, M_LOT, 16), a, 16); atomic_fetch_add_explicit(&lots_out, 1, memory_order_relaxed); ring_lazy(&to_vu); return; }
        if (!s) { u8 *o = ring_put(&to_vu, M_PIECE, 16 + n); memcpy(o, a, 16); memcpy(o + 16, d, n); ring_lazy(&to_vu); return; }
    }
    if (ch == 2) { send_gif(&by_game, d, n / 16, d >= g_stable_lo && d < g_stable_hi && !g_no_refs && !g_no_refs3); return; }
    if (ch == 1 && n < 65536) {
        if (extend(d, n)) return;
        u8 *o = ring_put(&to_vu, M_VIF1, n);
        memcpy(o, d, n);
        open_n = n; open_at = to_vu.wr - 16 - ((n + 15) & ~15u);
        ring_lazy(&to_vu);
        return;
    }
    while (n) {
        u32 k = n < 262144 ? n : 262144;
        memcpy(ring_put(&to_vu, M_VIF1, k), d, k);
        ring_lazy(&to_vu);
        d += k; n -= k;
    }
}
int gfx_model(u32 addr) {
    const Model *const m = model_get(addr);
    if (!m) return 0;
    memcpy(ring_put(&to_vu, M_MODEL, 16), &m, sizeof m);
    atomic_fetch_add_explicit(&lots_out, 1, memory_order_relaxed);
    ring_publish(&to_vu);                            /* 32 byte che valgono decine di lotti: la VU cominci subito */
    return 1;
}
/* Il gioco sta per aspettare: quello che ha scritto deve partire adesso. La coda dell'immagine finisce col FINISH che il gioco attende, e
 * tenuta qui fino al vblank dopo costava un vblank a immagine. */
const char *pipe_state(void) {                      /* per il guardiano: chi aspetta chi */
    static char b[200];
    snprintf(b, sizeof b, "verso VU %u/%u/%u, verso GS %u/%u/%u, attese %d%d %d%d, pacchetti %u/%u, liste %u/%u, immagini %u/%u", to_vu.wr, to_vu.tail, to_vu.head, to_gs.wr, to_gs.tail, to_gs.head,
        to_vu.rsleep, to_vu.wsleep, to_gs.rsleep, to_gs.wsleep, pk_sent, pk_done, chains_out, chains_in, flips_out, flips_in);
    return b;
}
void pipe_push(void) { if (to_vu.wr != atomic_load_explicit(&to_vu.tail, memory_order_relaxed)) ring_publish(&to_vu); }
void pipe_chain_wait(void) {
    u64 t = 0;
    while (atomic_load(&chains_in) != atomic_load(&chains_out)) { if (!t) t = host_usec(); host_event_wait(chain_ev); }
    if (t) g_pipe.game_wait += host_usec() - t;
}
/* I pezzi fermi spediti per indirizzo e non ancora letti: si aspettano solo prima di riscriverli dal disco. Il gioco che ne ritocca uno
 * nel frattempo si vede al più per un'immagine (lots.c rilegge le impronte). Aspettarli a ogni invio rimetteva in fila logica e VU: 40-60 ms. */
void pipe_lots_wait(void) {
    if (atomic_load(&lots_in) != atomic_load(&lots_out)) {
        u64 t = host_usec();
        atomic_store(&lots_want, 1);
        pipe_push();
        while (atomic_load(&lots_in) != atomic_load(&lots_out)) host_event_wait(chain_ev);
        atomic_store(&lots_want, 0);
        g_pipe.game_wait += host_usec() - t;
    }
}
/* La lista resta dov'è: si aspetta solo che la precedente sia finita, perché il gioco sta per riusarne la memoria. */
int pipe_chain(u32 tadr) {
    pipe_chain_wait();
    if (g_dma_defer == 2) { u32 s = 0x811c9dc5u; vif1_chain(tadr, NULL, 0, sum_feed, NULL, &s); chain_sum[atomic_load(&chains_out) & 63] = s; }
    g_moving[0].size = atomic_load_explicit(&g_cards_seen, memory_order_relaxed);
    u32 h[2] = { tadr, g_moving_n }, size = 16 + h[1] * 16;
    for (u32 k = 0; k < h[1]; k++) size += g_moving[k].size;
    u8 *o = ring_put(&to_vu, M_CHAIN, size), *data = o + 16 + h[1] * 16;
    memcpy(o, h, 8);
    for (u32 k = 0; k < h[1]; k++) { memcpy(o + 16 + k * 16, &g_moving[k].at, 8); memcpy(data, mem_ptr(g_moving[k].at, g_moving[k].size), g_moving[k].size); data += g_moving[k].size; }
    atomic_fetch_add(&chains_out, 1);
    ring_publish(&to_vu);
    return 1;
}
/* Il gioco non sta più di due immagini avanti a quella disegnata: oltre aumenterebbe solo il ritardo dei comandi.
 * Chi decide se disegnare lo chiede a pipe_room; pipe_vblank non ferma mai il gioco, salvo col passo originale. */
int pipe_room(void) { return atomic_load(&flips_out) - atomic_load(&flips_in) < 2; }
void pipe_vblank(const u64 r[4]) {
    static u64 last = ~0ull;
    int flip = r[1] != last;
    last = r[1];
    { u8 *o = ring_put(&to_vu, M_VBLANK, flip ? 40 : 32); const u32 us = (u32)host_usec(); memcpy(o, r, 32); if (flip) memcpy(o + 32, &us, 4); }
    ring_publish(&to_vu);
    if (!flip) return;
    u32 k = atomic_fetch_add(&flips_out, 1) + 1;
    { ImageTrace *r = trace_of(k - 1); static u64 was; u64 busy = host_usec() - g_ee_idle - g_pipe.game_wait; if (r) { r->at = (u32)host_usec(); r->vblank = (u32)g_vblanks; r->ee = (u32)(busy - was); } was = busy; }
    if (g_frame_mode == 1) return;
    u64 t = 0;
    while (k - atomic_load(&flips_in) > 2) { if (!t) t = host_usec(); host_event_wait(flip_ev); }
    if (t) g_pipe.game_wait += host_usec() - t;
}
void pipe_drain(void) { ring_put(&to_vu, M_DRAIN, 0); ring_publish(&to_vu); host_event_wait(drained); }
u32 g_ring_kb = 4096;                       /* prove: anello=KB, verso la VU */
void pipe_start(void) {
    ring_new(&to_vu, g_ring_kb << 10, &g_pipe.game_wait);
    to_gs_ = &to_gs;
    ring_new(&to_gs, g_gl_test & 256 ? 4 << 20 : 512 << 10, &g_pipe.vu_wait_out);  /* piccolo: resta in cache mentre passa da un core all'altro */
    flip_ev = host_event_new(); chain_ev = host_event_new(); drained = host_event_new(); pk_full = host_event_new(); pk_free = host_event_new();
    for (int k = 0; k < NPACKET; k++) {
        packets[k].cmd = malloc(sizeof(PkCmd) * PK_CMDS);
        packets[k].vert = malloc(sizeof(PkVertex) * PK_VERTS);
        packets[k].index = malloc(sizeof(u16) * PK_INDEX);
        packets[k].texel = malloc(PK_TEXELS);
        packets[k].hv = malloc(sizeof(HwVertex) * PK_HW);
        packets[k].uni = malloc(sizeof(HwParams) * PK_UNI);
        packets[k].bone = malloc(sizeof *packets[k].bone * PK_BONES);
        packets[k].tag = malloc(sizeof(PkTag) * PK_TAGS);
        packets[k].cell = malloc(sizeof(PkCell) * PK_CELLS);
        if (!packets[k].cell || !packets[k].tag || !packets[k].index || !packets[k].cmd || !packets[k].vert || !packets[k].texel || !packets[k].hv || !packets[k].uni || !packets[k].bone) rt_fatal(NULL, "memoria finita per i pacchetti");
    }
    g_backend = &rec_backend;
    g_gif_link = (GifLink){ link_gif, link_kick, link_open, link_done, link_ready }; g_tiles_sink = link_tiles;
    g_hw_sink = (HwSink){ hw_begin, hw_end };
    gs_reset();
    vif1_reset();
    gl_ready = host_event_new();
    host_thread(gl_thread, NULL, "gl");
    host_event_wait(gl_ready);
    host_thread(gs_thread, NULL, "gs");
    host_thread(vu_thread, NULL, "vu");
}
