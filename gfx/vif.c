/* vif.c: il VIF1. I comandi possono essere spezzati tra un pacchetto DMA e l'altro:
 * quello che non basta resta in `carry`. */
#include "runtime.h"
#include "gfx.h"
#include "vu.h"
#include "vif.h"
#include "lots.h"
#include <arm_neon.h>

static v128 mem1[1024];
static u32 code1[2048 * 2];
static Vu vu1;
static Vif vif;
static u8 carry[1 << 16];
static u32 carry_n, direct_left;
int g_same = 1;                                              /* prove: 0 = nulla si salta */
static struct { u32 ok, v[2][2], card[8]; } same_;            /* vedi again() */
static u32 open_left, open_at;                                          /* quadword che mancano all'UNPACK aperto, e dove vanno */
static int whole_;
static struct { const u8 *p; u32 at, n; } lent;                         /* un lotto che resta nel pacchetto (feed_zatch) */
struct GfxStats g_gfx;
GifLink g_gif_link = { gif_feed, gif_kick, NULL, NULL, NULL };
static const struct VuImage *image1;
void vu_kernels_forget(u32 lo, u32 n);
int g_vu_slow;                                   /* solo interprete */

/* XGKICK_GS non fa scrivere i pezzi in sospeso: qui si scrivono solo quelli che il pacchetto legge davvero. */
static void settle_packet(u32 a) {
    for (u32 n = 0; n < 1024 && g_vu_late_n;) {
        const u32 at = (a + n) & 1023;
        vu_settle_hit(at, 1);
        const v128 *t = &mem1[at];
        const u32 loops = t->w[0] & 0x7fff, regs = t->w[1] >> 28 ? t->w[1] >> 28 : 16, flg = t->w[1] >> 26 & 3;
        const u32 q = flg == 0 ? loops * regs : flg == 1 ? (loops * regs + 1) / 2 : loops;
        if (at + 1 + q > 1024) vu_settle_all(); else if (q) vu_settle_hit(at + 1, q);
        n += 1 + q;
        if (t->w[0] >> 15 & 1) break;
    }
}
static void kick(Vu *v, u32 a) { (void)v; if (g_vu_late_n) settle_packet(a); g_gfx.kicks++; g_gif_link.kick(mem1, a, 1023); }
void vif1_reset(void) {
    memset(&vif, 0, sizeof vif);
    vif.cl = vif.wl = 1; vif.late = 1; memset(g_vu_late, 0, sizeof g_vu_late); g_vu_late_n = 0;
    vu1.mem = mem1; vu1.mem_mask = 1023; vu1.code = code1; vu1.code_mask = 2047; vu1.kick = kick;
}
/* ---- la strada breve dei lotti fermi (lots.c) ---- */
u32 g_held_n, g_held_lo, g_held_hi;
static u32 ctx_ver;                                         /* cambia con tutto ciò che non sta nel posto del lotto */
enum { PRO = 18 };
static struct { u32 at[PRO], w[PRO][3], n, sum; } pro;       /* le etichette delle strisce, arrivate prima del lotto: si scrivono se serve */
enum { HELD = 12 };
typedef struct { const u8 *p; u32 n, at, end, npro, pat[PRO], pw[PRO][3]; } Held;
static Held held[HELD];                                     /* dal più vecchio; sopra uno lungo possono arrivarne di più corti */
static u32 lot_hi, lot_runs; static int lot_simple;
static void pro_flush(void) {
    const u32 n = pro.n;
    pro.n = pro.sum = 0;
    for (u32 k = 0; k < n; k++) { const u32 at = (vif.tops + pro.at[k]) & 1023; vu_late_write(at, 1, 0); mem1[at] = (v128){ .w = { pro.w[k][0], pro.w[k][1], pro.w[k][2], 0 } }; }
}
static void held_range(void) {
    g_held_lo = 1024; g_held_hi = 0;
    for (u32 k = 0; k < g_held_n; k++) { if (held[k].at < g_held_lo) g_held_lo = held[k].at; if (held[k].end > g_held_hi) g_held_hi = held[k].end; }
}
static void held_drop(u32 i) { for (g_held_n--; i < g_held_n; i++) held[i] = held[i + 1]; }
/* Scrive in memoria VU un lotto che era passato dalla strada breve. */
static void held_write_(u32 i) {
    const Held h = held[i];
    const u8 *p = h.p, *const end = p + h.n;
    const int late = g_no_late;
    Vif f = vif;
    held_drop(i); held_range();
    g_lots.written++;
    g_no_late = 1; f.tops = h.at;
    for (u32 k = 0; k < h.npro; k++) { const u32 at = (f.tops + h.pat[k]) & 1023; vu_late_drop(at, 1); mem1[at] = (v128){ .w = { h.pw[k][0], h.pw[k][1], h.pw[k][2], 0 } }; }
    while (p + 4 <= end) {
        u32 w; memcpy(&w, p, 4); p += 4;
        const u32 c = w >> 24 & 127, num = w >> 16 & 255;
        if (c == 0x20) { memcpy(&f.mask, p, 4); p += 4; }
        else if (c >= 0x60) { const u32 n = vif_unpack_size(&f, c, num); if (p + n > end) break; f.late = 0; vu_late_drop((f.tops + (w & 1023)) & 1023, num ? num : 256); vif_unpack(&f, mem1, 1023, c, w & 0xffff, num, p); p += n; }
    }
    g_no_late = late;
}
static void held_write(u32 i) { PART(1, 53, held_write_(i)); }
/* Chi tocca un posto li vuole tutti e nell'ordine: anche quelli sotto, dal più vecchio. */
void vu_held_hit(u32 at, u32 n) {
    u32 last = 0;
    for (u32 k = 0; k < g_held_n; k++) if (at < held[k].end && at + n > held[k].at) last = k + 1;
    while (last--) held_write(0);
}
/* Un lotto nuovo copre per intero quelli di prima nello stesso posto. */
static void held_cover(u32 at, u32 end) {
    const u32 was = g_held_n;
    for (u32 k = 0; k < g_held_n;) if (at <= held[k].at && end >= held[k].end) held_drop(k); else k++;
    if (g_held_n != was) held_range();
}
/* L'ultimo avvio passato dal microprogramma: rifarlo con le stesse costanti lascia i registri come stanno. Vale per 8 (0x15000008), che le carica soltanto. */
static struct { u32 pc, end, con, bone; } loaded = { ~0u, 0, 0, 0 };
static void run(u32 pc) {
    const u32 pc0 = pc;
    if (pc0 == 8 && loaded.pc == 8 && loaded.con == g_zlot_const && !g_vu_check && !g_vif_slow) {
        vu1.pc = (u16)loaded.end; lot_runs++; g_gfx.mscal++; g_vu_static++;
        vu1.top = (u16)vif.tops; vu1.itop = (u16)vif.itops;
        vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
        return;
    }
    if (pro.n) PART(1, 57, pro_flush());
    lot_runs++; g_zlot_const++; g_zlot_bone++;
    g_gfx.mscal++;
    vu1.top = (u16)vif.tops;
    vu1.itop = (u16)vif.itops;
    vif.dbf ^= 1;
    vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    if (g_vu_slow) vu_settle_all();
    if (g_vu_slow) vu_interp(&vu1, pc); else
    PART(1, 40, vu_run(&vu1, pc, &image1));
    loaded.pc = pc0; loaded.end = vu1.pc; loaded.con = g_zlot_const;
}
/* Per le prove che ripartono da metà di un dump: la memoria e il codice della VU com'erano lì. */
void vif1_state(int save) {
    static v128 m[1024]; static u32 c[2048 * 2]; static Vu v; static Vif f;
    if (save) { memcpy(m, mem1, sizeof m); memcpy(c, code1, sizeof c); v = vu1; f = vif; }
    else { memcpy(mem1, m, sizeof m); memcpy(code1, c, sizeof c); vu1 = v; vif = f; image1 = NULL; carry_n = direct_left = open_left = 0; whole_ = 0; lent.p = NULL; }
}
/* Restituisce i byte consumati, 0 se il comando non è completo. */
static u32 command(const u8 *p, u32 n) {
    u32 w, imm, num, cmd, need;
    memcpy(&w, p, 4);
    imm = w & 0xffff; num = w >> 16 & 255; cmd = w >> 24 & 127;
    if (g_lot_on) {
        if (cmd >= 0x60) { const u32 e = (imm & 1023) + (num ? num : 256); if (!(imm >> 15)) { lot_simple = 0; ctx_ver++; } else if (e > lot_hi) lot_hi = e; }
        else if (cmd == 0x14) { if (lot_runs) lot_simple = 0; }
        else if (cmd && cmd != 7 && cmd != 0x20 && cmd != 0x10 && cmd != 0x11 && cmd != 0x13) { lot_simple = 0; ctx_ver++; }
    } else if (cmd == 0x68 && imm >> 15 && num == 1 && (imm & 1023) < PRO && vif.cl == vif.wl && !vif.mode && !g_no_quick && pro.n < PRO) {
        if (n < 16) return 0;
        const u32 k = pro.n++; u32 *const w3 = pro.w[k];
        memcpy(w3, p + 4, 12); pro.at[k] = imm & 1023;
        pro.sum = (((pro.sum ^ (imm & 1023)) * 0x01000193u ^ w3[0]) * 0x01000193u ^ w3[1]) * 0x01000193u ^ w3[2];
        return 16;
    } else if (cmd >= 0x60) { if (pro.n) pro_flush(); ctx_ver++; }
    else if (cmd && cmd != 7 && cmd != 0x20 && cmd != 0x10 && cmd != 0x11 && cmd != 0x13 && cmd != 0x50 && cmd != 0x51) ctx_ver++;
    if (cmd >= 0x60) {
        g_zlot_const++; g_zlot_bone++;
        /* V3-32 di fila: le matrici, due o tre vettori per volta. Sono metà di tutti gli UNPACK, e il percorso generale costa più di loro. */
        if (cmd == 0x68 && vif.cl == vif.wl && num && !vif.mode && !g_unpack_slow) {
            u32 at = ((imm & 1023) + (imm >> 15 ? vif.tops : 0)) & 1023;
            need = 4 + num * 12;
            if (n < need) return 0;
            if (at + num <= 1024) {
                vu_late_write(at, num, 0);
                if (g_lot_on && num >= 3 && vu_late_add(&vif, mem1, p + 4, at, num, 12, 0)) return need;        /* le normali */
                const s32 *s = (const s32 *)(const void *)(p + 4);
                for (v128 *o = mem1 + at; num; num--, o++, s += 3) vst1q_s32(o->sw, vcombine_s32(vld1_s32(s), vld1_lane_s32(s + 2, vdup_n_s32(0), 0)));
                return need;
            }
        }
        need = 4 + vif_unpack_size(&vif, cmd, num);
        if (n < need) return 0;
        PART(1, 2, vif_unpack(&vif, mem1, 1023, cmd, imm, num, p + 4));
        return need;
    }
    switch (cmd) {
    case 0x01: vif.cl = imm & 255; vif.wl = imm >> 8; return 4;
    case 0x02: vif.ofst = imm & 1023; vif.dbf = 0; vif.tops = vif.base; return 4;
    case 0x03: if (vif.base != (imm & 1023)) vu_settle_all(); vif.base = imm & 1023; return 4;
    case 0x04: vif.itops = imm & 1023; return 4;
    case 0x05: vif.mode = imm & 3; return 4;
    case 0x14: case 0x15: run(imm); return 4;
    case 0x17: run(vu1.pc); return 4;
    case 0x20: if (n < 8) return 0; memcpy(&vif.mask, p + 4, 4); return 8;
    case 0x30: if (n < 20) return 0; memcpy(vif.row, p + 4, 16); return 20;
    case 0x31: if (n < 20) return 0; memcpy(vif.col, p + 4, 16); return 20;
    case 0x4a:
        need = 4 + (num ? num : 256) * 8;
        if (n < need) return 0;
        /* Il gioco ricarica di continuo gli stessi pochi kernel, spesso già al loro posto: si dimentica solo ciò che cambia davvero. */
        if ((imm & 2047) + (need - 4) / 8 <= 2048) {
            u32 *c = &code1[(imm & 2047) * 2];
            if (!memcmp(c, p + 4, need - 4)) return need;
            memcpy(c, p + 4, need - 4);
            vu_kernels_forget(imm & 2047, (need - 4) / 8);
            return need;
        }
        image1 = NULL;
        for (u32 k = 0; k < need - 4; k += 4) memcpy(&code1[(imm * 2 + k / 4) & 4095], p + 4 + k, 4);
        return need;
    case 0x50: case 0x51: direct_left = imm ? imm : 65536; return 4;
    case 0x00: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13: return 4;
    default: { static int k; if (k++ < 10) rt_log("VIF1: comando ignoto %08x", w); return 4; }
    }
}
static void feed(const u8 *d, u32 n);
extern void (*g_vu_probe)(const Vu *, u32);
static int held_on;                                                    /* il pezzo resta dov'è fino a vif1_release: un lotto in prestito può aspettare il suo avvio nel pezzo dopo */
static void lent_write(void);
void vif1_feed_held(const u8 *d, u32 n) { held_on = 1; PART(1, 43, feed(d, n)); held_on = 0; }
static void tile_out(void);
void vif1_release(void) { tile_out(); lent_write(); vu_settle_all(); }
void vif1_feed(const u8 *d, u32 n) {
    g_lots.loose++; g_lots.bytes += n;
    PART(1, 52, feed(d, n));
    if (!g_no_late) PART(1, 55, vu_settle_all());                        /* il pacchetto sta per sparire; ciò che resta in sospeso da un pezzo fermo (lots.c) può aspettare */
}
/* Un pezzo fermo, letto dov'è nella memoria del gioco: vertici, UV e colori restano lì finché qualcuno non li chiede. */
void vif1_lot(const u8 *p, u32 n, u32 slot) {
    const int was = g_no_late;
    int ok = 0;
    if (!carry_n && !direct_left) PART(1, 50, ok = lot_open(p, n, slot));
    if (!ok) { if (carry_n || direct_left) feed(p, n); return; }
    LotQuick q;
    const u32 at = vif.tops;
    int quick = 0;
    if (vif.cl == vif.wl && !vif.mode) PART(1, 54, quick = lot_quick(ctx_ver, pro.sum, &q));
    if (quick) {
        const u32 end = at + q.top;
        held_cover(at, end);
        if (g_vu_late_n && at < g_vu_late_hi && end > g_vu_late_lo) vu_late_cover(at, q.top, 0);
        if (g_held_n == HELD) held_write(0);
        Held *const h = &held[g_held_n++];
        h->p = p; h->n = n; h->at = at; h->end = end; h->npro = pro.n;
        for (u32 k = 0; k < pro.n; k++) { h->pat[k] = pro.at[k]; memcpy(h->pw[k], pro.w[k], 12); }
        pro.n = pro.sum = 0;
        held_range();
        vif.mask = q.mask;
        g_gfx.mscal++;
        vu1.top = (u16)at; vu1.itop = (u16)vif.itops;
        vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
        lot_close();
        return;
    }
    const u32 psum = pro.sum, pn = pro.n, ran = g_chains.lots;
    if (g_held_n && lot_top()) held_cover(at, at + lot_top());
    if (pro.n) pro_flush();
    g_no_late = 0; lot_hi = 0; lot_runs = 0; lot_simple = 1;
    PART(1, 51, feed(p, n));
    lot_done(ctx_ver, psum, pn, g_chains.lots - ran, lot_simple && lot_runs == 1, vif.mask, 0, lot_hi);
    g_no_late = was;
    if (direct_left) { direct_left = 0; g_lots.torn++; }
    lot_close();
}
/* ---- la lettura per Zatch ----
 * Il gioco manda sempre le stesse quattordici sequenze: un lotto è UNPACK V4-32 a TOPS, FLUSHE, MSCNT; tra un lotto e l'altro registri per DIRECT e, se
 * cambia oggetto, qualche costante a indirizzo fisso. Qui stanno quei comandi; tutto il resto passa da command(), che resta il riferimento (g_vif_slow).
 *  - I dati di un UNPACK si scrivono man mano che arrivano: dal DMA il comando e i suoi dati sono pezzi diversi, e prima passavano da carry.
 *  - Un lotto arrivato intero non si copia nella memoria della VU: vu_zatch lo legge dal pacchetto. Va scritto (lent_write) solo se lo vuole
 *    qualcun altro, se un altro comando tocca il suo posto, o se il pacchetto finisce prima dell'avvio. */
int g_vif_slow;
static void put(u32 at, const u8 *d, u32 q) {
    if (at < 0x111) {                                                   /* costanti e ossa: il gioco rimanda quasi sempre le stesse */
        if (at + q <= 0x111 && same_mem(mem1[at].b, d, q * 16)) return;
        if (at < 0x100) g_zlot_bone++;
        if (at + q > 0x100) g_zlot_const++;
    }
    float *o = mem1[at].f;
    for (; q >= 2; q -= 2, d += 32, o += 8) {
        if (g_ahead) __builtin_prefetch(d + 256);
        const uint8x16_t a = vld1q_u8(d), b = vld1q_u8(d + 16);
        vst1q_f32(o, vreinterpretq_f32_u8(a)); vst1q_f32(o + 4, vreinterpretq_f32_u8(b));
    }
    if (q) vst1q_f32(o, vreinterpretq_f32_u8(vld1q_u8(d)));
}
static void lent_write(void) { if (lent.p) { put(lent.at, lent.p, lent.n); lent.p = NULL; } }
static void start(u32 pc) {
    if (lent.p) {
        if (!image1) image1 = vu_image(&vu1);
        vu1.top = (u16)vif.tops;
        if (lent.at == vif.tops && vu_ready(&vu1, image1) && ({ int r_; PART(1, 36, r_ = vu_zatch(&vu1, pc, lent.p, lent.n)); r_; })) {
            lent.p = NULL;
            lot_runs++; g_gfx.mscal++; g_vu_static++;
            vu1.itop = (u16)vif.itops;
            vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
            return;
        }
        lent_write();
    }
    run(pc);
}
static int whole_;                                                    /* il comando è arrivato da solo (nell'etichetta DMA): il lotto intero è il pezzo dopo */
static void feed_zatch(const u8 *d, u32 n) {
    while (n) {
        if (carry_n) {                                                  /* un comando spezzato: a mano a mano, finché command() lo accetta */
            const u32 old = carry_n, k = n < 4 - (old & 3) ? n : 4 - (old & 3);
            memcpy(carry + old, d, k); carry_n += k; d += k; n -= k;
            if (direct_left ? carry_n == 16 : open_left ? carry_n == 16 : 0) {
                if (direct_left) { direct_left--; g_gif_link.feed(2, carry, 1); } else { put(open_at++, carry, 1); open_left--; }
                carry_n = 0;
            } else if (!direct_left && !open_left && !(carry_n & 3)) {
                lent_write();
                const u32 used = command(carry, carry_n);
                if (used) { if (used != carry_n) rt_fatal(NULL, "VIF1: conto dei byte errato"); carry_n = 0; }
                else if (carry_n == sizeof carry) rt_fatal(NULL, "VIF1: comando troppo lungo");
            }
            continue;
        }
        if (whole_) {
            whole_ = 0;
            if (!direct_left && !lent.p && n >= open_left * 16) { lent.p = d; lent.at = open_at; lent.n = open_left; d += open_left * 16; n -= open_left * 16; open_left = 0; continue; }
        }
        if (direct_left | open_left) {
            const u32 want = direct_left ? direct_left : open_left, q = n / 16 < want ? n / 16 : want;
            if (q) {
                if (direct_left) { PART(1, 4, g_gif_link.feed(2, d, q)); direct_left -= q; }
                else { put(open_at, d, q); open_at += q; open_left -= q; }
                d += q * 16; n -= q * 16;
            }
            if (!q || (n && n < 16 && (direct_left | open_left))) { memcpy(carry, d, n); carry_n = n; break; }
            continue;
        }
        if (n < 4) { memcpy(carry, d, n); carry_n = n; break; }
        u32 w; memcpy(&w, d, 4);
        const u32 c = w >> 24 & 127, imm = w & 0xffff;
        if (c == 0 || c == 0x10 || c == 0x11) { d += 4; n -= 4; continue; }
        if (c == 0x6c && vif.cl == vif.wl && !vif.mode) {
            const u32 num = w >> 16 & 255 ? w >> 16 & 255 : 256, at = ((imm & 1023) + (imm >> 15 ? vif.tops : 0)) & 1023;
            if (at + num <= 1024) {
                d += 4; n -= 4;
                if (lent.p && at < lent.at + lent.n && at + num > lent.at) lent_write();
                if (imm >> 15 && num > 1 && n >= num * 16 && !lent.p) { lent.p = d; lent.at = at; lent.n = num; d += num * 16; n -= num * 16; }
                else { open_left = num; open_at = at; whole_ = !n && imm >> 15 && num > 1; }
                continue;
            }
        }
        if (c == 0x17 || c == 0x14) { d += 4; n -= 4; start(c == 0x17 ? vu1.pc : imm); continue; }
        if (c == 0x50) { same_.ok = 0; direct_left = imm ? imm : 65536; d += 4; n -= 4; continue; }
        lent_write();
        const u32 used = command(d, n);
        if (used) { d += used; n -= used; continue; }
        if (n > sizeof carry) rt_fatal(NULL, "VIF1: comando troppo lungo");
        memcpy(carry, d, n); carry_n = n; break;
    }
    if (!held_on) lent_write();                                         /* il pacchetto sta per sparire */
}
/* Lo stato del GS che il gioco ripete a ogni pezzo di modello: colore della nebbia, mescolanza e scheda del materiale (TEX0 e CLAMP). Vale finché per il
 * GIF non passa altro (feed_zatch lo azzera a ogni DIRECT, run_chain a ogni lista). */
void vif1_forget(void) { same_.ok = 0; }
/* Una tessera 2D arriva in tre pezzi: si mandano insieme (gif_tile). Se la terna si interrompe, i pezzi partono com'erano. */
static u8 tile_[TILE] __attribute__((aligned(16))); static u32 tile_n;
/* E quasi sempre sono in fila, uguali salvo i texel e il posto: al GS va lo stato una volta sola, poi 80 byte a tessera. */
enum { TILES = 64 };
void (*g_tiles_sink)(const u8 *first, const u8 *more, u32 n); int g_no_tiles;
static struct { u8 first[TILE], more[TILES][TILE_MORE]; const u8 *head; u32 n, on; } tiles_ __attribute__((aligned(16)));
static void tiles_out(void) {
    const u32 n = tiles_.n; tiles_.on = tiles_.n = 0;
    if (n && g_tiles_sink) { g_tiles_sink(tiles_.first, tiles_.more[0], n); return; }
    g_gif_link.feed(2, tiles_.first, TILE / 16);
    for (u32 k = 0; k < n; k++) { memcpy(tiles_.first + 96, tiles_.more[k], 64); memcpy(tiles_.first + 224, tiles_.more[k] + 64, 8); memcpy(tiles_.first + 256, tiles_.more[k] + 72, 8); g_gif_link.feed(2, tiles_.first, TILE / 16); }
}
static void tile_out(void) { if (tiles_.on) tiles_out(); const u32 n = tile_n; tile_n = 0; if (n) { same_.ok = 0; g_gif_link.feed(2, tile_, n / 16); } }
static int same16(const u8 *a, const u8 *b, u32 n) {
    uint8x16_t d = vdupq_n_u8(0); for (u32 k = 0; k < n; k++) d = vorrq_u8(d, veorq_u8(vld1q_u8(a + k * 16), vld1q_u8(b + k * 16)));
    return !vget_lane_u64(vreinterpret_u64_u8(vorr_u8(vget_low_u8(d), vget_high_u8(d))), 0);
}
/* Una tessera intera: i 96 byte di stato, i 64 texel, i 112 del rettangolo. 0 se non ha la forma attesa. */
int vif1_tile(const u8 *head, const u8 *texel, const u8 *place) {
    u32 a[4], b[4]; memcpy(a, place + 64, 16); memcpy(b, place + 96, 16);
    const u8 *const f = tiles_.first;
    if (tiles_.on && tiles_.n < TILES && !((a[0] | a[1] | b[0] | b[1]) >> 16) && same_mem(a + 2, f + 232, 8) && same_mem(b + 2, f + 264, 8)
        && same16(place, f + 160, 4) && same16(place + 80, f + 240, 1) && (head == tiles_.head || same16(head, f, 6))) {
        u8 *const o = tiles_.more[tiles_.n++]; const u32 at[4] = { a[0], a[1], b[0], b[1] };
        for (int k = 0; k < 64; k += 16) vst1q_u8(o + k, vld1q_u8(texel + k));
        memcpy(o + 64, at, 16);
        return 1;
    }
    u32 t[4]; memcpy(t, head, 16); if (t[0] != 4 || t[1] != 0x10000000 || t[2] != 14) return 0;
    memcpy(t, head + 80, 16); if (t[0] != 0x8004 || t[1] != 0x08000000) return 0;
    memcpy(t, place, 16); if (t[0] != 0x8001 || t[1] != 0x60ab4000) return 0;
    if (tiles_.on) tiles_out();
    memcpy(tiles_.first, head, 96); memcpy(tiles_.first + 96, texel, 64); memcpy(tiles_.first + 160, place, 112);
    tiles_.head = head; tiles_.on = 1; same_.ok = 0;
    return 1;
}
/* Il VIF è in uno stato in cui una tessera può passare di qui, senza la strada generale? */
int vif1_tiles_ok(void) { return !g_no_tiles && g_no_lots && !g_vif_slow && !g_vu_slow && !g_unpack_slow && !g_lot_on && !(carry_n | direct_left | open_left | (u32)whole_ | tile_n) && !lent.p && vif.cl == vif.wl && !vif.mode && g_same; }
static int again(u32 w0, u32 w1, const u8 *d, u32 n) {
    if (w0 && w0 != 0x11000000) return 0;
    const u32 c = w1 >> 24, imm = w1 & 0xffff, num = w1 >> 16 & 255;
    if (c == 0x6c && num && n == num * 16 && imm + num <= 1024) { put(imm, d, num); return 1; }
    u32 t[8];
    if (w1 == 0x50000002 && n == 32) {
        memcpy(t, d, 32);
        if (t[0] != 0x8001 || t[1] != 0x10000000 || t[2] != 14 || (t[6] != 0x42 && t[6] != 0x3d)) return 0;
        const u32 k = t[6] == 0x42;
        if (same_.ok & 1u << k && same_.v[k][0] == t[4] && same_.v[k][1] == t[5]) return 1;
        if (tiles_.on) tiles_out();
        g_gif_link.feed(2, d, 2); same_.ok |= 1u << k; same_.v[k][0] = t[4]; same_.v[k][1] = t[5];
        return 1;
    }
    if (w1 == 0x50000006 && n == 96 && !tile_n) { memcpy(t, d, 16); if (t[0] != 4 || t[1] != 0x10000000 || t[2] != 14) return 0; memcpy(t, d + 80, 16); if (t[0] != 0x8004 || t[1] != 0x08000000) return 0; memcpy(tile_, d, 96); tile_n = 96; return 1; }
    if (w1 == 0x50000004 && n == 64 && tile_n == 96) { memcpy(tile_ + 96, d, 64); tile_n = 160; return 1; }
    if (w1 == 0x50000007 && n == 112 && tile_n == 160) {
        memcpy(t, d, 16);
        if (t[0] == 0x8001 && t[1] == 0x60ab4000 && !g_no_tiles && vif1_tile(tile_, tile_ + 96, d)) { tiles_.head = NULL; tile_n = 0; return 1; }
        if (t[0] == 0x8001 && t[1] == 0x60ab4000) { memcpy(tile_ + 160, d, 112); tile_n = 0; same_.ok = 0; g_gif_link.feed(2, tile_, TILE / 16); return 1; }
    }
    if (!w1 && n == 96) {
        memcpy(t, d, 32);
        if (t[0] || t[1] || (t[2] && t[2] != 0x11000000) || t[3] != 0x50000003 || t[4] != 0x8001 || t[5] != 0x20000000 || t[6] != 0xe6) return 0;
        u32 r[8]; memcpy(r, d + 32, 32);                                /* TEX0; CLAMP con il suo indirizzo, 8 */
        if (r[6] != 8) return 0;
        if (!(same_.ok & 4) || !same_mem(same_.card, r, 32)) { g_gif_link.feed(2, d + 16, 3); same_.ok |= 4; memcpy(same_.card, r, 32); }
        feed_zatch(d + 64, 32);
        return 1;
    }
    return 0;
}
/* La strada breve: un lotto fermo già nella memoria della GPU, dal comando nell'etichetta DMA e dall'indirizzo dei dati. */
int vif1_pair(const u8 *code, const u8 *d, u32 n) {
    u32 w[2]; memcpy(w, code, 8);
    const u32 num = w[1] >> 16 & 255;
    if (!g_no_lots || g_vif_slow || g_vu_slow || g_unpack_slow || g_lot_on) return 0;
    if (UNLIKELY(tile_n | tiles_.on) && w[1] >> 24 != 0x50) tile_out();
    if ((w[1] & 0xff00ffff) != 0x6c008000) return !(carry_n | direct_left | open_left | whole_) && !lent.p && vif.cl == vif.wl && !vif.mode && g_same && ({ int r_; PART(1, 42, r_ = again(w[0], w[1], d, n)); r_; });
    if (w[0] || n != num * 16 + 16 || carry_n | direct_left | open_left || lent.p || vif.cl != vif.wl || vif.mode || (vu1.pc != 0x1b9 && vu1.pc != 0x9c)) return 0;
    if (!g_no_lots || g_vif_slow || !image1 || !vu_ready(&vu1, image1) || g_vu_probe || !({ int r_; PART(1, 41, r_ = zlot_fast(&vu1, vif.tops, d, num)); r_; })) return 0;
    lot_runs++; g_gfx.mscal++; g_vu_static++; g_gfx.kicks++;
    vu1.top = (u16)vif.tops; vu1.itop = (u16)vif.itops;
    vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    return 1;
}
/* Una fila intera di lotti dalla sua prima etichetta DMA (zlot_run): quanti byte saltare, 0 se si va un lotto alla volta. */
u32 vif1_run(const u8 *t) {
    u32 w[2], size; memcpy(w, t + 8, 8);
    if (w[0] || (w[1] & 0xff00ffff) != 0x6c008000 || !g_no_lots || g_vif_slow || g_vu_slow || g_unpack_slow || g_lot_on) return 0;
    if (carry_n | direct_left | open_left | (u32)whole_ || lent.p || vif.cl != vif.wl || vif.mode || (vu1.pc != 0x1b9 && vu1.pc != 0x9c) || !image1 || g_vu_probe || !vu_ready(&vu1, image1)) return 0;
    if (UNLIKELY(tile_n | tiles_.on)) tile_out();
    const u32 other = vif.base + (vif.dbf ? 0 : vif.ofst), n = ({ u32 r_; PART(1, 47, r_ = zlot_run(&vu1, vif.tops > other ? vif.tops : other, t, &size)); r_; });
    if (!n) return 0;
    lot_runs += n; g_gfx.mscal += n; g_vu_static += n; g_gfx.kicks += n;
    if (!(n & 1)) { vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0); }          /* la metà dell'ultimo lotto */
    vu1.top = (u16)vif.tops; vu1.itop = (u16)vif.itops;
    vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    return size;
}
static void feed(const u8 *d, u32 n) {
    if (UNLIKELY(tile_n | tiles_.on)) tile_out();
    if (g_no_lots && !g_lot_on && !g_vif_slow && !g_vu_slow && !g_unpack_slow) { feed_zatch(d, n); return; }
    while (n) {
        if (direct_left && !carry_n) {
            u32 q = n / 16 < direct_left ? n / 16 : direct_left;
            if (q) { PART(1, 4, g_gif_link.feed(2, d, q)); direct_left -= q; d += q * 16; n -= q * 16; continue; }
        }
        if (direct_left) {                                  /* quadword spezzata */
            u32 k = 16 - carry_n < n ? 16 - carry_n : n;
            memcpy(carry + carry_n, d, k); carry_n += k; d += k; n -= k;
            if (carry_n == 16) { carry_n = 0; direct_left--; g_gif_link.feed(2, carry, 1); }
            continue;
        }
        if (carry_n) {
            u32 old = carry_n, k = sizeof carry - carry_n < n ? (u32)sizeof carry - carry_n : n, used;
            if (k > 4096) k = 4096;
            memcpy(carry + carry_n, d, k);
            vu_settle_all();
            used = old + k >= 4 ? command(carry, old + k) : 0;
            vu_settle_all();
            if (used) { carry_n = 0; if (used < old) rt_fatal(NULL, "VIF1: conto dei byte errato"); d += used - old; n -= used - old; }
            else { carry_n += k; d += k; n -= k; }
            continue;
        }
        u32 used = n >= 4 ? command(d, n) : 0;
        if (!used) {
            if (g_lot_on) { g_lots.torn++; return; }             /* riscritto mentre si leggeva: il resto si perde */
            if (n > sizeof carry) rt_fatal(NULL, "VIF1: comando troppo lungo");
            memcpy(carry, d, n); carry_n = n; return;
        }
        d += used; n -= used;
    }
}
