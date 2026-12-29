/* hw.c: i registri della EE che il gioco usa. Un trasferimento DMA finisce appena
 * parte: i dati passano subito al frontend grafico, l'interrupt arriva al punto
 * sicuro seguente. */
#include "runtime.h"
#include <stdatomic.h>
#include "frame.h"

static u32 reg[0x1000];          /* 0x10000000-0x1000ffff, un registro ogni 16 byte */
static u64 gs_priv[0x200];       /* 0x12000000-0x12001fff */
#define REG(a) reg[((a) & 0xffff) >> 4]
enum { D_CTRL = 0xe000, D_STAT = 0xe010, D_PCR = 0xe020, D_SQWC = 0xe030, D_RBSR = 0xe040, D_RBOR = 0xe050,
       I_STAT = 0xf000, I_MASK = 0xf010 };
static const u16 chan_base[10] = { 0x8000, 0x9000, 0xa000, 0xb000, 0xb400, 0xc000, 0xc400, 0xc800, 0xd000, 0xd400 };

enum { GS_CSR = 0x100, GS_IMR = 0x101, GS_SIGLBLID = 0x108 };
void hw_init(void) { memset(reg, 0, sizeof reg); memset(gs_priv, 0, sizeof gs_priv); gs_priv[GS_IMR] = 0x7f00; }

/* ---- segnali del GS ----
 * Il gioco misura a che punto è il disegno con SIGNAL e FINISH messi in fondo ai pacchetti, e con l'interrupt del
 * ritorno verticale. Li legge il thread del GS, che li lascia qui; il gioco li riceve al punto sicuro seguente.
 * Il GS vero si ferma a un secondo SIGNAL finché il primo non è stato visto: qui si aspetta in coda. */
enum { EVENTS = 1024 };
static struct { u32 reg; u64 v; } events[EVENTS];
static u32 ev_in, ev_out;
void host_wake(void);
/* ---- la fine dell'immagine ----
 * Il gioco chiude ogni immagine con LABEL e FINISH e aspetta il FINISH prima di scambiare i buffer e cominciare la prossima: così i suoi
 * conti, quelli della VU e quelli del GS si sommano invece di sovrapporsi. Qui i dati passano per copia e lo scambio viaggia in ordine
 * con loro, quindi il FINISH vuol dire soltanto "vai avanti": lo si conferma appena il gioco si ferma ad aspettarlo (non prima: potrebbe
 * dover ancora azzerare il bit). A non farlo correre troppo ci pensa pipe_vblank, due immagini al massimo. Dal pacchetto che va alla catena
 * LABEL e FINISH si tolgono: scartarli all'arrivo contandoli confondeva quelli anticipati con altri ancora in coda. */
/* 2: si conferma anche all'arrivo di un vblank, se il gioco sta lavorando. Con passi più lunghi di due vblank non si fermava mai in tempo: la fine
 * dell'immagine già spedita restava lì, lo scambio perdeva il vblank e 37 ms di lavoro diventavano 50. 1: solo quando si ferma. */
int g_early_finish = 2;
u32 g_early_vblank;                         /* quante conferme date al vblank */
/* Il gioco spedisce anche due immagini prima di fermarsi, e a ogni FINISH ne chiude una sola: le conferme stanno in fila, e una non parte
 * finché il gioco non ha visto la precedente. Fuse in una, l'immagine persa lo fermava per sempre. */
enum { EARLY = 16 };
static u64 early_label[EARLY]; static u32 early_in, early_out;   /* li mette chi legge la lista: il gioco, o il thread della VU quando la legge lui */
static int is_finish(const u8 *d, u32 n) {
    u64 r[2];
    if (!g_early_finish || n != 80) return 0;
    memcpy(&r[0], d + 40, 8); memcpy(&r[1], d + 56, 8);
    return r[0] == 0x62 && r[1] == 0x61;
}
static void bare_finish(u8 *to, const u8 *d) { memcpy(to, d, 80); to[40] = to[56] = 0x0f; }     /* NOP al posto di LABEL e FINISH */
/* Mascherato non lo guarda nessuno, salvo dentro un gestore: quello del gioco (0x417940) maschera tutto, legge CSR e solo alla fine lo azzera. */
static int finish_busy(void) { return (gs_priv[GS_CSR] & 2) && (kernel_in_irq() || !(gs_priv[GS_IMR] >> 9 & 1)); }
const u8 *hw_gs_early(const u8 *d, u32 n) {
    static u8 bare[80] __attribute__((aligned(16)));
    if (!is_finish(d, n) || early_in - early_out >= EARLY) return d;
    memcpy(&early_label[early_in % EARLY], d + 32, 8);
    __atomic_store_n(&early_in, early_in + 1, __ATOMIC_RELEASE);
    bare_finish(bare, d);
    return bare;
}
/* Lo stesso, dal thread della VU: la fine dell'immagine si annuncia solo quando la lista è stata letta tutta, perché poi il gioco ne riusa la memoria. */
static u64 chain_label[EARLY]; static u32 chain_labels;
const u8 *hw_chain_piece(const u8 *d, u32 n) {
    static u8 bare[80] __attribute__((aligned(16)));
    if (!is_finish(d, n) || chain_labels >= EARLY) return d;
    memcpy(&chain_label[chain_labels++], d + 32, 8);
    bare_finish(bare, d);
    return bare;
}
void hw_chain_read(void) {
    for (u32 k = 0; k < chain_labels; k++) {
        while (early_in - __atomic_load_n(&early_out, __ATOMIC_ACQUIRE) >= EARLY) host_nap();
        early_label[early_in % EARLY] = chain_label[k];
        __atomic_store_n(&early_in, early_in + 1, __ATOMIC_RELEASE);
    }
    chain_labels = 0;
}
void hw_chain_signal(void) { g_irq = 1; host_wake(); }          /* dopo aver contato la lista tra quelle lette */
void kernel_raise_intc(int cause);
static void gs_irq(void);
int hw_gs_early_ack(void) {
    if (__atomic_load_n(&early_in, __ATOMIC_ACQUIRE) == early_out || kernel_in_irq()) return 0;         /* un gestore del vblank che legge CSR non sta aspettando la fine */
    if (finish_busy()) return g_irq != 0;
    const u64 l = early_label[early_out % EARLY];
    __atomic_store_n(&early_out, early_out + 1, __ATOMIC_RELEASE);
    u32 m = (u32)(l >> 32); u64 *id = &gs_priv[GS_SIGLBLID];
    *id = (*id & ~((u64)m << 32)) | (u64)((u32)l & m) << 32;
    gs_priv[GS_CSR] |= 2;
    gs_irq();
    return 1;
}
void hw_gs_event(u32 r, u64 v) {
    u32 k = ev_in;
    while (k - __atomic_load_n(&ev_out, __ATOMIC_ACQUIRE) >= EVENTS) host_nap();
    events[k % EVENTS].reg = r; events[k % EVENTS].v = v;
    __atomic_store_n(&ev_in, k + 1, __ATOMIC_RELEASE);
    g_irq = 1;
    host_wake();
}
static void gs_irq(void) { if (gs_priv[GS_CSR] & ~(gs_priv[GS_IMR] >> 8) & 15) kernel_raise_intc(0); }
void __attribute__((weak)) pipe_push(void) {}
void hw_gs_poll(void) {
    u32 k = ev_out, n = __atomic_load_n(&ev_in, __ATOMIC_ACQUIRE);
    if (k == n) return;
    for (; k != n; k++) {
        u64 v = events[k % EVENTS].v, *id = &gs_priv[GS_SIGLBLID];
        u32 r = events[k % EVENTS].reg, m = (u32)(v >> 32);
        if (r == 0x60) {
            if (gs_priv[GS_CSR] & 1) break;
            *id = (*id & ~(u64)m) | ((u32)v & m);
            gs_priv[GS_CSR] |= 1;
        } else if (r == 0x61) { if (finish_busy()) break; gs_priv[GS_CSR] |= 2; }
        else *id = (*id & ~((u64)m << 32)) | (u64)((u32)v & m) << 32;
    }
    __atomic_store_n(&ev_out, k, __ATOMIC_RELEASE);
    gs_irq();
}
u32 hw_gs_imr(int set, u32 v) { u32 old = (u32)gs_priv[GS_IMR]; if (set) { gs_priv[GS_IMR] = v; gs_irq(); } return old; }

static void spr_copy(int to_spr, u32 sadr, u32 madr, u32 qwc) {
    for (; qwc--; sadr += 16, madr += 16) {
        void *s = g_spr + (sadr & (SPR_SIZE - 1) & ~15u), *m = mem_ptr(madr & ~0x80000000u, 16);
        if (madr >> 31) m = g_spr + (madr & (SPR_SIZE - 1) & ~15u);
        if (!m) return;
        if (to_spr) memcpy(s, m, 16); else memcpy(m, s, 16);
    }
}

static const u8 *dma_ptr(u32 a, u32 size) {
    if (LIKELY(a < RAM_SIZE - 0x100000)) return g_ram + (a & ~15u);           /* un nodo arriva a 1 MB */
    if (a >> 31) return g_spr + (a & (SPR_SIZE - 1) & ~15u);
    return mem_ptr(a & ~15u, size);
}

u64 g_dma_count[10], g_dma_qwords[10];

/* ---- la lista di un'immagine letta dal core dei vertici ----
 * Letta e copiata dal gioco era il 38% del suo tempo sulla console. Il canale resta occupato (STR) e l'interrupt parte quando la VU l'ha letta tutta,
 * come con il DMA vero: è il gioco a sapere quali memorie può riusare dopo. */
int g_dma_defer = 1;                       /* prove: lista=0 la fa copiare dal gioco; lista=2 controlla che non cambi mentre la VU la legge */
static int chain_busy;
void hw_chain_poll(void) {
    if (!chain_busy || !gfx_chain_done()) return;
    chain_busy = 0;
    REG(0x9000) &= ~0x100u; REG(0x9020) = 0;
    REG(D_STAT) |= 2;
    kernel_raise_dmac(1);
}
/* Ciò che la lista chiama nei dati fissi del gioco (g_moving) lui lo riscrive a ogni giro, anche mentre la VU legge: vale la copia fatta alla partenza. */
_Atomic u32 g_cards_seen;                  /* la scheda di materiale più alta mai chiamata, a byte dall'inizio della tabella */
static const u8 *moved(u32 a, u32 size, const Moving *mv, u32 nmv, const u8 *live) {
    if (a - MOVING_LO >= MOVING_HI - MOVING_LO || a - MOVING_GAP < MATERIALS - MOVING_GAP) return live;      /* nel vuoto in mezzo stanno le liste stesse */
    for (u32 k = 0; k < nmv; k++) if (a - mv[k].at < mv[k].size && a - mv[k].at + size <= mv[k].size) return mv[k].copy + (a - mv[k].at);
    const u32 c = a - MATERIALS;                                                  /* una scheda nuova: questa volta com'è, dalla prossima in copia */
    if (c < MATERIALS_SIZE && c + size > atomic_load_explicit(&g_cards_seen, memory_order_relaxed)) atomic_store_explicit(&g_cards_seen, c + size, memory_order_relaxed);
    return live;
}
/* Testi e quadranti: file di tessere 2D, tre etichette (stato, texel, rettangolo) in 160 byte sempre uguali. Quante se ne sono fatte. */
#ifdef PARTS
#define SECT(k, code) do { u32 o_ = g_section[1]; g_section[1] = (k); code; __asm__ volatile("" ::: "memory"); g_section[1] = o_; } while (0)
extern volatile u32 g_section[2];
#else
#define SECT(k, code) do { code; } while (0)
#endif
static u32 tile_row(u32 tadr, const u8 *t, const Moving *mv, u32 nmv) {
    u32 n = 0, w[12];
    if (t != g_ram + tadr || !vif1_tiles_ok()) return 0;
    for (; tadr + 160 <= RAM_SIZE; tadr += 160, t += 160, n++) {
        memcpy(w, t, 48);
        if (w[0] != 0x30000006 || w[4] != 0x30000004 || w[8] != 0x10000007 || w[3] != 0x50000006 || w[7] != 0x50000004 || w[11] != 0x50000007
            || (w[2] && w[2] != 0x11000000) || (w[6] && w[6] != 0x11000000) || (w[10] && w[10] != 0x11000000) || w[1] >= RAM_SIZE - 96 || w[5] >= RAM_SIZE - 64) break;
        for (int k = 0; k < 160; k += 32) __builtin_prefetch(t + 320 + k);
        u32 next; memcpy(&next, t + 160 + 20, 4); if (next < RAM_SIZE) { __builtin_prefetch(g_ram + next); __builtin_prefetch(g_ram + next + 32); }
        if (!vif1_tile(moved(w[1], 96, mv, nmv, g_ram + w[1]), moved(w[5], 64, mv, nmv, g_ram + w[5]), t + 48)) break;
    }
    return n;
}
void vif1_chain(u32 tadr, const Moving *mv, u32 nmv, void (*feed)(void *u, const u8 *d, u32 n), int (*pair)(const u8 *code, const u8 *d, u32 n), void *u) {
    u32 asr[2] = { 0, 0 };
    const int tadr_tags = tadr & 1, tadr_tie = tadr >> 1 & 1;                /* nei bit bassi: TTE e TIE del canale */
    tadr &= ~15u;
    for (int sp = 0, guard = 0; guard < 200000; guard++) {
        const int tags = tadr_tags;
        const u8 *t = dma_ptr(tadr, 16);
        if (!t) return;
        t = moved(tadr, 16, mv, nmv, t);
        u32 tag, addr, qwc, id;
        SECT(31, (memcpy(&tag, t, 4), memcpy(&addr, t + 4, 4)));
        qwc = tag & 0xffff; id = tag >> 28 & 7;
        const int away = id == 0 || id == 3 || id == 4;
        const u8 *d = away ? dma_ptr(addr, qwc * 16) : t + 16;
        if (!d) return;
        if (away) d = moved(addr, qwc * 16, mv, nmv, d);
        else if (qwc && tadr - MOVING_LO < MOVING_HI - MOVING_LO) t = moved(tadr, 16 + qwc * 16, mv, nmv, dma_ptr(tadr, 16)), d = t + 16;      /* tag e dati dalla stessa parte */
        if (id == 1 && pair && tags && qwc) { const u32 skip = vif1_run(t); if (skip) { tadr += skip; continue; } }
        if (id == 3 && qwc == 6 && pair && tags) { u32 k; SECT(30, k = tile_row(tadr, t, mv, nmv)); if (k) { tadr += k * 160; continue; } }
        /* il prossimo nodo, mentre si lavora su questo */
        extern int g_ahead;                                     /* gfx/unpack.c */
        if (!g_ahead) { }
        else if (id == 5) { __builtin_prefetch(g_ram + (addr & (RAM_SIZE - 1))); __builtin_prefetch(g_ram + (addr & (RAM_SIZE - 1)) + 32); __builtin_prefetch(t + 16); __builtin_prefetch(t + 48); }
        else if (id == 1 && qwc < 9 && pair) {                               /* le costanti fra un modello e l'altro: etichette in fila, si legge più avanti; e se la prossima è una chiamata, dove porta */
            const u8 *const x = t + 16 + qwc * 16;
            __builtin_prefetch(x + 128); __builtin_prefetch(x + 160);
            u32 w[2]; SECT(32, memcpy(w, x, 8));
            if (w[0] >> 28 == 5 && w[1] < RAM_SIZE - 64) { __builtin_prefetch(g_ram + w[1]); __builtin_prefetch(g_ram + w[1] + 32); zrow_ahead(g_ram + w[1]); zrow_ahead(g_ram + w[1] + 16); }
        }
        else if (id == 1) { __builtin_prefetch(t + 16 + qwc * 16); if (pair) zlot_ahead(t + 32 + qwc * 16); if (qwc < 9) __builtin_prefetch(t + 48 + qwc * 16); }     /* un lotto in fila: i dati del prossimo cominciano dopo la sua etichetta */
        else if (id == 3 && pair) {                                         /* lotti in fila: le etichette sono contigue, si guarda due più in là */
            __builtin_prefetch(t + 64);
            u32 w; memcpy(&w, t + 32, 4); if (w >> 28 == 3) { memcpy(&w, t + 36, 4); if (w < RAM_SIZE) zlot_ahead(g_ram + w); }
        }
        else if (id == 3) { __builtin_prefetch(t + 32); __builtin_prefetch(d); }
        /* dopo il tag i dati seguono di solito in memoria: un pezzo solo */
        if (!tags) { if (qwc) feed(u, d, qwc * 16); }                        /* CNK: TTE spento, i codici stanno nei dati */
        else if (!qwc && pair && !(((const u32 *)(const void *)t)[2] | ((const u32 *)(const void *)t)[3])) { }             /* due NOP */
        else if (qwc && pair && ({ int r_; SECT(33, r_ = pair(t + 8, d, qwc * 16)); r_; })) { }
        else if (d == t + 16) feed(u, t + 8, 8 + qwc * 16); else { feed(u, t + 8, 8); if (qwc) feed(u, d, qwc * 16); }
        if (tag >> 31 && tadr_tie) return;                                   /* irq + tie */
        switch (id) {
        case 0: case 7: return;
        case 1: tadr += 16 + qwc * 16; break;
        case 2: tadr = addr; break;
        case 3: case 4: tadr += 16; break;
        case 5: if (sp < 2) asr[sp++] = tadr + 16 + qwc * 16; tadr = addr; break;
        case 6: if (!sp) return; tadr = asr[--sp];
        }
    }
}
struct ListStats g_list;                   /* quanto costa alla logica percorrere le liste del canale 1 */
static void dma_run(int ch) {
    u32 b = chan_base[ch], chcr = REG(b), madr = REG(b + 0x10), qwc = REG(b + 0x20) & 0xffff, tadr = REG(b + 0x30);
    u32 sadr = REG(b + 0x80), total = 0;
    int mode = chcr >> 2 & 3, tte = chcr >> 6 & 1;
    g_dma_count[ch]++;
    if (ch == 1) { MARK(0x10, gfx_chain_wait(); hw_chain_poll()); REG(b) = chcr; }
    if (ch == 1 && g_dma_defer && mode == 1 && !qwc && gfx_chain(tadr | (u32)tte | (chcr >> 7 & 1) << 1)) { chain_busy = 1; return; }
    const u64 t0 = ch == 1 || ch == 2 ? host_usec() : 0; u32 nodes = 0;
    if (g_trace & 2) rt_log("dma%d chcr=%08x madr=%08x qwc=%x tadr=%08x sadr=%x", ch, chcr, madr, qwc, tadr, sadr);
#define XFER(addr, n)                                                         \
    do {                                                                      \
        u32 a_ = (addr), n_ = (n);                                            \
        total += n_;                                                          \
        if (ch == 8 || ch == 9) { spr_copy(ch == 9, sadr, a_, n_); sadr += n_ * 16; } \
        else if (n_ && ch <= 2) { const u8 *p_ = dma_ptr(a_, n_ * 16); if (p_) (ch ? gfx_feed(ch, p_, n_ * 16) : vif0_feed(p_, n_ * 16)); } \
    } while (0)
    if (mode == 0) {
        XFER(madr, qwc);
        madr += qwc * 16;
    } else if (mode == 2) {                 /* interleave: solo scratchpad */
        u32 skip = REG(D_SQWC) & 0xff, take = REG(D_SQWC) >> 16 & 0xff;
        while (qwc) { u32 n = qwc < take || !take ? qwc : take; XFER(madr, n); madr += (n + skip) * 16; qwc -= n; }
    } else {
        u32 asr[2] = { REG(b + 0x40), REG(b + 0x50) };
        int sp = chcr >> 4 & 3, end = 0, guard = 0;
        if (qwc) { XFER(madr, qwc); madr += qwc * 16; }
        while (!end && guard++ < 200000) {
            const u8 *t = ch == 8 ? g_spr + (sadr & (SPR_SIZE - 1)) : dma_ptr(tadr, 16);
            u32 tag, addr;
            if (!t) { rt_log("dma%d: tag fuori memoria %08x", ch, tadr); break; }
            memcpy(&tag, t, 4);
            memcpy(&addr, t + 4, 4);
            nodes++;
            if (ch == 1) {                  /* i nodi sono in fila, i dati no: si chiedono con un nodo d'anticipo (la memoria costa 150 ns, un nodo ne vale 500) */
                __builtin_prefetch(t + 64);
                if ((tag >> 28 & 7) == 1) __builtin_prefetch(t + 16 + (tag & 0xffff) * 16);      /* i dati seguono il nodo e quasi sempre non si leggono: il prossimo nodo è in fondo */
                if ((tag >> 28 & 7) == 3 && (tadr & 0xfff) < 0xfe0) {
                    u32 w[2]; memcpy(w, t + 16, 8);
                    if ((w[0] & 0xffff) < 16 && (w[0] >> 28 & 7) == 3 && (w[1] & 0x7fffffff) < RAM_SIZE - 64) { __builtin_prefetch(g_ram + (w[1] & 0x7ffffff)); if ((w[0] & 0xffff) > 2) __builtin_prefetch(g_ram + (w[1] & 0x7ffffff) + 32); }
                }
            }
            if (tte && ch <= 2) { if (ch) gfx_feed(ch, t + 8, 8); else vif0_feed(t + 8, 8); }
            qwc = tag & 0xffff;
            if (ch == 8) {                  /* catena di destinazione */
                sadr += 16; XFER(addr, qwc);
                end = (tag >> 28 & 7) == 7;
            } else switch (tag >> 28 & 7) {
                case 0: XFER(addr, qwc); end = 1; break;                             /* refe */
                case 1: madr = tadr + 16; XFER(madr, qwc); tadr = madr + qwc * 16; break;  /* cnt */
                case 2: madr = tadr + 16; XFER(madr, qwc); tadr = addr; break;         /* next */
                case 3: case 4: XFER(addr, qwc); tadr += 16; break;                    /* ref, refs */
                case 5: madr = tadr + 16; XFER(madr, qwc);                             /* call */
                    if (sp < 2) asr[sp++] = madr + qwc * 16;
                    tadr = addr; break;
                case 6: madr = tadr + 16; XFER(madr, qwc);                             /* ret */
                    if (sp > 0) tadr = asr[--sp]; else end = 1;
                    break;
                default: madr = tadr + 16; XFER(madr, qwc); end = 1; break;            /* end */
            }
            if ((tag >> 31) && (chcr >> 7 & 1)) end = 1;                             /* irq + tie */
        }
        REG(b + 0x30) = tadr;
    }
    REG(b + 0x10) = madr;
    REG(b + 0x20) = 0;
    REG(b + 0x80) = sadr;
    REG(b) = chcr & ~0x100u;
    g_dma_qwords[ch] += total;
    if (ch == 2) { g_list.us2 += host_usec() - t0; g_list.runs2++; g_list.bytes2 += total * 16; }
    if (ch == 1) { g_list.us += host_usec() - t0; g_list.runs++; g_list.nodes += nodes; g_list.bytes += total * 16; }
    if (ch <= 2) gfx_dma_end(ch, total);
    REG(D_STAT) |= 1u << ch;
    kernel_raise_dmac(ch);
}

int cop0_dma_cond(Ctx *c) { (void)c; IMPURE(); hw_chain_poll(); return ((REG(D_STAT) | ~REG(D_PCR)) & 0x3ff) == 0x3ff; }

int hw_dma_done(int ch) { return REG(D_STAT) >> ch & 1; }
int hw_dma_masked(int ch) { return !(REG(D_STAT) >> (16 + ch) & 1); }
void hw_dma_enable(int ch, int on) { if (on) REG(D_STAT) |= 1u << (16 + ch); else REG(D_STAT) &= ~(1u << (16 + ch)); }
void hw_dma_ack(int ch) { REG(D_STAT) &= ~(1u << ch); }
void hw_vsync(int start) {
    REG(I_STAT) |= start ? 4 : 8;
    if (start) { gs_priv[0x100] |= 8; gs_priv[0x100] ^= 1u << 13; gs_irq(); }   /* CSR: VSINT, FIELD */
}
u64 hw_gs(u32 off) { return gs_priv[(off & 0x1ff0) >> 4]; }

/* Tempo del gioco: un vblank dura 1/g_hz di secondo, qualunque sia la velocità con cui li si manda avanti. L'originale PAL va a 50; qui a 60,
 * come lo schermo della Vita: la logica misura il suo passo con i timer, quindi la partita va alla stessa velocità con più immagini. */
int g_hz = 60;
static u64 guest_usec(void) {
    static u32 last, most, hz; static u64 at, best, start;
    const u32 n = (u32)g_vblanks;
    if (n != last || hz != (u32)g_hz) { hz = (u32)g_hz; most = 1000000 / hz - 1; start = (u64)n * 1000000 / hz; }      /* il Cortex-A9 non sa dividere: una volta a vblank */
    if (g_frame_lockstep) {                         /* tempo riproducibile: un microsecondo a lettura */
        static u32 reads;
        if (n != last) { last = n; reads = 0; }
        if (reads < most) reads++;
        return start + reads;
    }
    if (n != last) { last = n; at = host_usec(); }
    u64 in = host_usec() - at, t = start + (in > most ? most : in);
    if (t > best) best = t;
    return best;
}
static u64 held, held_bus;               /* istante fermo mentre si legge o si scrive un timer: chiedere l'ora e dividerla per ogni timer costava 20 us a lettura */
static void hold(void) { held = guest_usec(); held_bus = held * 147456ull / 1000; }
static u64 bus_ticks(void) { return held ? held_bus : guest_usec() * 147456ull / 1000; }

/* ---- timer della EE ----
 * `pos` è il conteggio senza avvolgimento da quando si è scritto COUNT; `seen` fin dove gli eventi (confronto e
 * superamento) sono già stati segnalati. Un evento alla volta: il prossimo parte quando il gioco azzera il segnale,
 * così non se ne perde nessuno anche se il tempo avanza a scatti. */
enum { T_ZRET = 1 << 6, T_CUE = 1 << 7, T_CMPE = 1 << 8, T_OVFE = 1 << 9, T_EQUF = 1 << 10, T_OVFF = 1 << 11 };
static struct Timer { u64 base, start, seen; u32 mode, comp; } tim[4];
static u32 tdiv(const struct Timer *t) { static const u16 d[4] = { 1, 16, 256, 9437 }; return d[t->mode & 3]; }
static u64 tpos(const struct Timer *t) { return t->mode & T_CUE ? t->start + bus_ticks() / tdiv(t) - t->base : t->start; }
static u32 tcount(const struct Timer *t, u64 pos) { return t->mode & T_ZRET && t->comp ? (u32)(pos % t->comp) : (u32)pos & 0xffff; }
static void tset(struct Timer *t, u32 count) { t->start = t->seen = count & 0xffff; t->base = bus_ticks() / tdiv(t); }
static u64 tnext(const struct Timer *t, int over) {
    if (over) return (t->seen | 0xffff) + 1;
    if (t->mode & T_ZRET) { u64 p = t->comp ? t->comp : 65536; return (t->seen / p + 1) * p; }
    u64 x = (t->seen & ~0xffffull) + t->comp;
    return x > t->seen ? x : x + 65536;
}
void hw_timers(void) {
    const int own = !held;
    if (own) hold();
    for (int k = 0; k < 4; k++) {
        struct Timer *t = &tim[k];
        if (!(t->mode & T_CUE)) continue;
        u64 pos = tpos(t);
        for (;;) {
            u64 a = t->mode & T_CMPE ? tnext(t, 0) : ~0ull, b = t->mode & T_OVFE && !(t->mode & T_ZRET) ? tnext(t, 1) : ~0ull, x = a < b ? a : b;
            u32 flag = a <= b ? T_EQUF : T_OVFF;
            if (x > pos) { t->seen = pos; break; }
            if (t->mode & flag) break;
            t->mode |= flag; t->seen = x;
            kernel_raise_intc(9 + k);
        }
    }
    if (own) held = 0;
}
/* Microsecondi al prossimo evento di un timer, per chi aspetta senza far niente; `most` se non ce ne sono prima. */
u32 hw_timer_wait(u32 most) {
    for (int k = 0; k < 4; k++) {
        const struct Timer *t = &tim[k];
        if (!(t->mode & T_CUE) || !(t->mode & (T_CMPE | T_OVFE))) continue;
        u64 pos = tpos(t), a = t->mode & T_CMPE ? tnext(t, 0) : ~0ull, b = t->mode & T_OVFE ? tnext(t, 1) : ~0ull, x = a < b ? a : b;
        u64 us = x <= pos ? 0 : (x - pos) * tdiv(t) * 1000 / 147456 + 1;
        if (us < most) most = (u32)us;
    }
    return most;
}
static u32 timer_read(u32 off) {
    struct Timer *t = &tim[off >> 11];
    hold();
    hw_timers();
    if (g_irq && kernel_ie()) { held = 0; guest_irq(); hold(); }              /* chi legge conteggio e giri insieme deve vederli d'accordo */
    const u32 v = (off & 0xf0) == 0 ? tcount(t, tpos(t)) : (off & 0xf0) == 0x10 ? t->mode : (off & 0xf0) == 0x20 ? t->comp : reg[off >> 4];
    held = 0;
    return v;
}
/* Una scrittura fa ripartire il conto: ciò che è già scaduto va consegnato prima, come sulla PS2, dove l'interrupt sarebbe già arrivato.
 * Il gioco ferma il timer 0 per accodare chi dorme: se l'evento si perdeva lì, i thread addormentati non si svegliavano più. */
u32 g_timer_saved;                       /* quante volte sarebbe successo */
static void timer_write(u32 off, u32 v) {
    struct Timer *t = &tim[off >> 11];
    for (int k = 0; k < 3; k++) {
        hold();
        u32 was = t->mode;
        hw_timers();
        if (!k) g_timer_saved += (t->mode & ~was & (T_EQUF | T_OVFF)) != 0;
        if (!g_irq || !kernel_ie()) break;
        held = 0;
        guest_irq();
    }
    hold();
    hw_timers();
    if ((off & 0xf0) == 0) tset(t, v);
    else if ((off & 0xf0) == 0x10) {
        u32 now = tcount(t, tpos(t)), keep = t->mode & (T_EQUF | T_OVFF) & ~v, change = (t->mode ^ v) & (3 | T_CUE | T_ZRET);
        t->mode = (v & 0x3ff) | keep;
        if (change) tset(t, now);                      /* altro passo: si riparte dal conteggio attuale */
        hw_timers();
    } else if ((off & 0xf0) == 0x20) { t->comp = v & 0xffff; hw_timers(); }
    else reg[off >> 4] = v;
    held = 0;
}

/* Per la sentinella: i timer accesi e lo stato del GS. */
void hw_where(void) {
    for (int k = 0; k < 4; k++) if (tim[k].mode) rt_log("  timer %d: modo %03x, conto %u, confronto %u, visto %u, base %u", k, tim[k].mode, (u32)tpos(&tim[k]), tim[k].comp, (u32)tim[k].seen, (u32)tim[k].base);
    rt_log("  CSR %llx IMR %llx SIGLBLID %llx, eventi %u/%u, conferme in fila %d", (unsigned long long)gs_priv[GS_CSR], (unsigned long long)gs_priv[GS_IMR], (unsigned long long)gs_priv[GS_SIGLBLID], ev_out, ev_in, (int)(early_in - early_out));
}

u64 hw_read(u32 a, int size) {
    u32 off = a & 0x0fffffffu;
    (void)size;
    if (off >> 16 == 0) {
        off &= 0xfff0;
        if (off < 0x2000) { u32 r; MARK(0x30, r = timer_read(off)); return r; }
        if (off == 0x3020 || off == 0x3c00) gfx_chain_wait();
        if (off == 0x2010 || off == 0x3020 || off == 0x3c00 || off == 0x3800) return 0;   /* IPU, GIF, VIF liberi */
        if (off == 0x9000 || off == D_STAT) hw_chain_poll();
        if (off == 0xf130 || off == 0xf430 || off == 0xf440) return 0;
        if (off == 0xf520) return reg[0xf520 >> 4] | 0x1201;
        return reg[off >> 4];
    }
    if (off >> 24 == 2) {
        if ((off & 0x1ff0) == 0x1000) MARK(0x32, pipe_push(); hw_gs_early_ack(); hw_gs_poll());
        u64 v = gs_priv[(off & 0x1ff0) >> 4];
        if ((off & 0x1ff0) == 0x1000) v |= 0x551b4000ull;       /* CSR: id, FIFO vuota */
        return (off & 4) ? v >> 32 : v;
    }
    return 0;
}

void hw_write(u32 a, u64 v64, int size) {
    u32 off = a & 0x0fffffffu, v = (u32)v64;
    if (off >> 16 == 0) {
        if (size == 8) { u32 sh = (off & 3) * 8; v = (reg[(off & 0xfff0) >> 4] & ~(0xffu << sh)) | (v & 0xff) << sh; }
        if (size == 16) { u32 sh = (off & 2) * 8; v = (reg[(off & 0xfff0) >> 4] & ~(0xffffu << sh)) | (v & 0xffff) << sh; }
        off &= 0xfff0;
        if (off < 0x2000) { MARK(0x31, timer_write(off, v)); return; }
        if (off == D_STAT) { reg[off >> 4] = (reg[off >> 4] & ~(v & 0xffff)) ^ (v & 0xffff0000u); return; }
        if (off == I_STAT) { reg[off >> 4] &= ~v; return; }
        if (off == I_MASK) { reg[off >> 4] ^= v; return; }
        reg[off >> 4] = v;
        if (off >= 0x8000 && off < 0xe000 && (v & 0x100))
            for (int ch = 0; ch < 10; ch++) if (off == chan_base[ch]) { MARK(0x20 + (u32)ch, dma_run(ch)); return; }
        return;
    }
    if (off >> 24 == 2) {
        u64 *g = &gs_priv[(off & 0x1ff0) >> 4];
        if ((off & 0x1ff0) == 0x1000) { *g &= ~(v & 0x1full); hw_gs_poll(); return; }
        if (size == 64) *g = v64;
        else if (off & 4) *g = (*g & 0xffffffffull) | (u64)v << 32;
        else *g = (*g & ~0xffffffffull) | v;
        if ((off & 0x1ff0) == 0x1010) gs_irq();
    }
}
v128 hw_read128(u32 a) { return QMK(hw_read(a, 64), 0); }
void hw_write128(u32 a, v128 v) {
    u32 off = a & 0xfffffff0u;
    if (off == 0x10004000) { vif0_feed(v.b, 16); return; }
    if (off == 0x10005000) { gfx_feed(1, v.b, 16); return; }
    if (off == 0x10006000) { gfx_feed(2, v.b, 16); return; }
    hw_write(a, v.d[0], 64);
}
u32 cop0_read(Ctx *c, int n) {
    (void)c;
    IMPURE();
    if (n == 9) return (u32)(guest_usec() * 294912ull / 1000);
    if (n == 12) return kernel_ie() ? 0x70030c01u | 0x10000u : 0x70020c01u;
    return 0;
}
void cop0_write(Ctx *c, int n, u32 v) { (void)c; (void)n; (void)v; IMPURE(); }
u32 vu0_cfc(Ctx *c, int n) { if (n < 16) return c->vi[n]; if (n == 18) return c->clip; if (n == 20) return F2I(c->i); if (n == 22) return F2I(c->q); return 0; }
void vu0_ctc(Ctx *c, int n, u32 v) { if (n && n < 16) c->vi[n] = (u16)v; else if (n == 18) c->clip = v & 0xffffff; else if (n == 20) c->i = I2F(v); else if (n == 22) c->q = I2F(v); else if (n == 27) c->cmsar0 = v; }
/* Il timer 2 la libreria lo scrive dal modo kernel, con uno stub suo. */
void hle_timer2_count(Ctx *c) { IMPURE(); timer_write(0x1000, arg(c, 0)); }
void hle_timer2_mode(Ctx *c) { IMPURE(); timer_write(0x1010, arg(c, 0)); }
void hle_timer2_comp(Ctx *c) { IMPURE(); timer_write(0x1020, arg(c, 0)); }
