/* unpack.c: UNPACK, comune a VIF0 e VIF1. */
#include "vif.h"
#include "vu.h"
#include "gfx.h"
#include <arm_neon.h>

/* Otto elementi per giro, senza salti in mezzo. I dati arrivano dalla DRAM, dove una riga persa costa quanto quattro vertici: si chiede in anticipo
 * una riga di cache ogni 32 byte. Con g_ahead a 0 non si chiede: nel traduttore di Vita3K ogni richiesta costa una chiamata, un sesto di tutto il thread. */
int g_ahead = 1;
#define EIGHTS(size, BODY) do { \
    for (; n >= 8; n -= 8) { \
        if (g_ahead) for (u32 a_ = 0; a_ < (size) * 8; a_ += 32) __builtin_prefetch(p + 192 + a_); \
        for (int k_ = 0; k_ < 8; k_++) { BODY } \
    } \
    for (; n; n--) { BODY } } while (0)
/* Un formato alla volta, con tutto ciò che è costante già risolto dal compilatore. */
INL int32x4_t element(const u8 *p, int vl, int usn) {
    if (vl == 0) return vreinterpretq_s32_u8(vld1q_u8(p));
    if (vl == 1) return usn ? vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u8(vld1_u8(p)))) : vmovl_s16(vreinterpret_s16_u8(vld1_u8(p)));
    return usn ? vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vld1_u8(p))))) : vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(vld1_u8(p)))));
}
INL void run(v128 *o, u32 step, const u8 *p, u32 n, int vl, int v3, int usn, int mode, int32x4_t row) {
    const u32 size = (v3 ? 3u : 4u) * (4u >> vl);
    const int32x4_t keep = { -1, -1, -1, 0 };
    EIGHTS(size, int32x4_t x = element(p, vl, usn); if (v3) x = vandq_s32(x, keep); vst1q_s32(o->sw, mode ? vaddq_s32(x, row) : x); p += size; o += step;);
}
static void format(v128 *o, u32 step, const u8 *p, u32 n, u32 cmd, u32 usn, u32 mode, int32x4_t row) {
#define F(vl, v3) if (mode) { if (usn) run(o, step, p, n, vl, v3, 1, 1, row); else run(o, step, p, n, vl, v3, 0, 1, row); } \
        else if (usn) run(o, step, p, n, vl, v3, 1, 0, row); else run(o, step, p, n, vl, v3, 0, 0, row)
    switch (cmd & 15) {
    case 8: F(0, 1); break;
    case 9: F(1, 1); break;
    case 10: F(2, 1); break;
    case 12: F(0, 0); break;
    case 13: F(1, 0); break;
    default: F(2, 0);
    }
#undef F
}
/* I formati che il gioco usa davvero, senza maschera: una quadword ogni cl, o tutte di fila. Si leggono 8 o 16 byte alla
 * volta: gli ultimi elementi, che leggerebbero oltre il pacchetto, passano da una copia con lo spazio dopo. */
static int fast(Vif *f, v128 *mem, u32 mask, u32 cmd, u32 usn, u32 addr, u32 num, u32 cl, u32 wl, const u8 *p) {
    static const u8 bytes[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 12, 6, 3, 0, 16, 8, 4, 0 };
    u32 size = bytes[cmd & 15], step = wl == 1 ? cl : 1, over;
    addr &= mask;
    if (!size || f->mode > 1 || !(cl == wl || (wl == 1 && cl > 1)) || addr + (num - 1) * step > mask) return 0;
    const int32x4_t row = f->mode ? vld1q_s32((const s32 *)f->row) : vdupq_n_s32(0);
    over = size == 16 ? 0 : 15 / size;
    if (over > num) over = num;
    if (num > over) format(mem + addr, step, p, num - over, cmd, usn, f->mode, row);
    if (over) {
        u8 end[40];
        memcpy(end, p + (num - over) * size, over * size);
        format(mem + addr + (num - over) * step, step, end, over, cmd, usn, f->mode, row);
    }
    return 1;
}

/* Quello che resta, senza somme: scalari, coppie, e soprattutto le maschere. CNK manda le UV come coppie che lasciano stare z e w, e le posizioni
 * con w preso dalla riga: erano il 40% del thread della VU. Una quadword di fila (cl == wl) e per ogni ciclo tre maschere già pronte. */
INL int32x4_t spread(const u8 *p, int vn, int vl, int usn) {
    if (vn >= 2) { int32x4_t x = element(p, vl, usn); return vn == 2 ? vsetq_lane_s32(0, x, 3) : x; }
    if (vn == 1 && vl == 0) { int32x2_t a = vreinterpret_s32_u8(vld1_u8(p)); return vcombine_s32(a, a); }
    if (vn == 1) { int32x2_t a = vget_low_s32(element(p, vl, usn)); return vcombine_s32(a, a); }
    s32 a;
    if (vl == 0) memcpy(&a, p, 4); else if (vl == 1) { u16 h; memcpy(&h, p, 2); a = usn ? h : (s16)h; } else a = usn ? *p : (s8)*p;
    return vdupq_n_s32(a);
}
#define LS(x) vld1q_s32((x).sw)
INL u32 run2(v128 *o, const u8 *p, u32 n, u32 cyc, u32 wl, const Masks *m, int vn, int vl, int usn) {
    const u32 size = (u32)(vn + 1) * (4u >> vl);
    for (; n; n--, p += size, o++) {
        u32 c = cyc < 3 ? cyc : 3;
        if (g_ahead) __builtin_prefetch(p + 192);
        vst1q_s32(o->sw, vorrq_s32(vorrq_s32(vandq_s32(spread(p, vn, vl, usn), LS(m->data[c])), LS(m->fill[c])), vandq_s32(vld1q_s32(o->sw), LS(m->keep[c]))));
        if (++cyc == wl) cyc = 0;
    }
    return cyc;
}
static u32 format2(v128 *o, const u8 *p, u32 n, u32 cyc, u32 wl, const Masks *m, u32 cmd, u32 usn) {
#define G(vn, vl) return usn ? run2(o, p, n, cyc, wl, m, vn, vl, 1) : run2(o, p, n, cyc, wl, m, vn, vl, 0)
    switch (cmd & 15) {
    case 0: G(0, 0); case 1: G(0, 1); case 2: G(0, 2);
    case 4: G(1, 0); case 5: G(1, 1); case 6: G(1, 2);
    case 8: G(2, 0); case 9: G(2, 1); case 10: G(2, 2);
    case 12: G(3, 0); case 13: G(3, 1); default: G(3, 2);
    }
#undef G
}
/* Quasi sempre la maschera è la stessa in tutti i cicli: resta nei registri. Le due forme dei modelli non leggono nemmeno la destinazione. */
INL void run3(v128 *o, const u8 *p, u32 n, const Masks *m, int vn, int vl, int usn) {
    const u32 size = (u32)(vn + 1) * (4u >> vl);
    const int32x4_t data = LS(m->data[0]), keep = LS(m->keep[0]), fill = LS(m->fill[0]);
    EIGHTS(size, vst1q_s32(o->sw, vorrq_s32(vorrq_s32(vandq_s32(spread(p, vn, vl, usn), data), fill), vandq_s32(vld1q_s32(o->sw), keep))); p += size; o++;);
}
static void put_uv(v128 *o, const u8 *p, u32 n) { EIGHTS(8u, vst1_s32(o->sw, vreinterpret_s32_u8(vld1_u8(p))); p += 8; o++;); }
static void put_xyz(v128 *o, const u8 *p, u32 n, int32x4_t w) {
    const uint32x4_t xyz = { ~0u, ~0u, ~0u, 0 };
    EIGHTS(12u, vst1q_s32(o->sw, vbslq_s32(xyz, vreinterpretq_s32_u8(vld1q_u8(p)), w)); p += 12; o++;);
}
static void format3(v128 *o, const u8 *p, u32 n, const Masks *m, u32 cmd, u32 usn) {
#define G(vn, vl) if (usn) run3(o, p, n, m, vn, vl, 1); else run3(o, p, n, m, vn, vl, 0); break
    switch (cmd & 15) {
    case 0: G(0, 0); case 1: G(0, 1); case 2: G(0, 2);
    case 4: G(1, 0); case 5: G(1, 1); case 6: G(1, 2);
    case 8: G(2, 0); case 9: G(2, 1); case 10: G(2, 2);
    case 12: G(3, 0); case 13: G(3, 1); default: G(3, 2);
    }
#undef G
}
VuLate g_vu_late[LATE];
int g_no_late = 1, g_vu_late_n;            /* spento: scrivere subito costa meno che tenere il conto (replay di Vicolo Androidi: 0,58 s contro 0,74). Da riprovare sulla console vera */
u32 g_vu_late_lo, g_vu_late_hi;
static void settle(VuLate *l) {
    if (l->cmd) {
        v128 *o = l->mem + l->at; const u8 *p = l->src;
        const int vn = (int)l->cmd >> 2, vl = (int)l->cmd & 3;
        for (u32 k = 0; k < l->n; k++, o++, p += l->size) vst1q_s32(o->sw, spread(p, vn, vl, l->w));
    }       /* indici e pesi delle ossa (lots.c) */
    else     if (l->size == 8) put_uv(l->mem + l->at, l->src, l->n); else if (l->size == 4) format(l->mem + l->at, 1, l->src, l->n, 14, (u32)l->w, 0, vdupq_n_s32(0)); else put_xyz(l->mem + l->at, l->src, l->n, vsetq_lane_s32(l->w, vdupq_n_s32(0), 3));
    l->src = NULL; g_vu_late_n--;
}
void vu_settle_in(u32 at, u32 n) {
    for (int k = 0; k < LATE; k++) { VuLate *l = &g_vu_late[k]; if (l->src && at < l->at + l->n && l->at < at + n) settle(l); }
}
void vu_late_cover(u32 at, u32 n, int uv) {
    for (int k = 0; k < LATE; k++) {
        VuLate *l = &g_vu_late[k];
        const u32 a = l->at, e = a + l->n, z = at + n;
        if (!l->src || at >= e || a >= z) continue;
        if (uv && (l->size != 8 || l->cmd)) settle(l);
        else if (at <= a && z >= e) { l->src = NULL; g_vu_late_n--; }
        else if (at <= a) { l->src += (z - a) * l->size; l->at = z; l->n = e - z; }
        else if (z >= e) l->n = at - a;
        else settle(l);
    }
}
static int g_vu_late_last;
int vu_late_add(const Vif *f, v128 *mem, const u8 *p, u32 at, u32 n, u32 size, s32 w) {
    static u32 turn;
    if (!f->late || at < f->base || g_no_late || g_vu_check || !g_vu_hand || g_vu_slow || !g_hw_sink.open || g_hw_off) return 0;
    int k = 0;
    while (k < LATE && g_vu_late[k].src) k++;
    if (k == LATE) { k = (int)(turn++ % LATE); settle(&g_vu_late[k]); }
    g_vu_late[k] = (VuLate){ p, mem, at, n, size, w, 0 };
    g_vu_late_last = k;
    if (!g_vu_late_n++) { g_vu_late_lo = at; g_vu_late_hi = at + n; }
    else { if (at < g_vu_late_lo) g_vu_late_lo = at; if (at + n > g_vu_late_hi) g_vu_late_hi = at + n; }
    return 1;
}
static int masked_fast(Vif *f, v128 *mem, u32 top, u32 cmd, u32 usn, u32 addr, u32 num, u32 cl, u32 wl, const u8 *p) {
    u32 size = ((cmd >> 2 & 3) + 1) * (4u >> (cmd & 3)), over = 15 / size, cyc;
    addr &= top;
    if ((cmd & 3) == 3 || f->mode || cl != wl || addr + num - 1 > top) return 0;
    if (over > num) over = num;
    const int same = !(cmd >> 4 & 1) || (f->mask & 255) * 0x01010101u == f->mask;
    const u32 k = (cmd & 15) | (cmd >> 4 & 1 ? (f->mask & 255) << 8 : 0), a = num - over;
    /* le due forme dei modelli: niente maschere da preparare */
    if (same && k == 0xf004 && vu_late_add(f, mem, p, addr, num, 8, 0)) return 1;
    if (same && k == 0x4008 && vu_late_add(f, mem, p, addr, num, 12, (s32)f->row[3])) return 1;
    if (same && k == 0xf004) { put_uv(mem + addr, p, num); return 1; }                               /* legge solo i suoi otto byte */
    if (same && k == 0x4008) {
        u8 end[48];
        const int32x4_t w = vld1q_s32((const s32 *)f->row);
        put_xyz(mem + addr, p, a, w);
        if (over) { memcpy(end, p + a * size, over * size); put_xyz(mem + addr + a, end, over, w); }
        return 1;
    }
    Masks *m = &f->masks;
    u32 now[11] = { 1, f->mask, cmd >> 4 & 1, f->row[0], f->row[1], f->row[2], f->row[3], f->col[0], f->col[1], f->col[2], f->col[3] };
    if (memcmp(f->ready, now, sizeof now)) { memcpy(f->ready, now, sizeof now); for (int c = 0; c < 4; c++) {
        v128 d, k, l;
        for (int j = 0; j < 4; j++) {
            u32 w = cmd >> 4 & 1 ? f->mask >> (2 * (c * 4 + j)) & 3 : 0;
            d.w[j] = w == 0 ? ~0u : 0; k.w[j] = w == 3 ? ~0u : 0; l.w[j] = w == 1 ? f->row[j] : w == 2 ? f->col[c] : 0;
        }
        m->data[c] = d; m->keep[c] = k; m->fill[c] = l;
    } }
    if (same) {
        u8 end[48];
        if (over) memcpy(end, p + a * size, over * size);
        format3(mem + addr, p, a, m, cmd, usn); format3(mem + addr + a, end, over, m, cmd, usn);
        return 1;
    }
    cyc = num > over ? format2(mem + addr, p, num - over, 0, wl, m, cmd, usn) : 0;
    if (over) {
        u8 end[48];
        memcpy(end, p + (num - over) * size, over * size);
        format2(mem + addr + num - over, end, over, cyc, wl, m, cmd, usn);
    }
    return 1;
}

int g_unpack_slow;                /* solo percorso generico, per confronto */
void vif_unpack(Vif *f, v128 *mem, u32 mem_mask, u32 cmd, u32 imm, u32 num, const u8 *p) {
    if (!num) num = 256;
    int vn = cmd >> 2 & 3, vl = cmd & 3, usn = imm >> 14 & 1, masked = cmd >> 4 & 1;
    u32 addr = (imm & 1023) + (imm >> 15 ? f->tops : 0), wl = f->wl ? f->wl : 256, cl = f->cl;
    if (f->late && (g_vu_late_n | g_held_n)) {                    /* a scriverlo tutto sono solo le quadword di fila senza parti lasciate com'erano */
        u32 a = addr & mem_mask, whole = cl == wl && (!masked || f->mask == 0x40404040u);
        if (cl != wl || a + num > mem_mask + 1) vu_settle_all(); else if (whole) vu_late_write(a, num, 0); else if (f->mask == 0xf0f0f0f0u) vu_late_write(a, num, 1); else vu_settle_hit(a, num);
    }
    if (cmd == 0x6e && num >= 3 && f->late && !g_unpack_slow && !f->mode && cl == wl && (addr & mem_mask) + num <= mem_mask + 1 && vu_late_add(f, mem, p, addr & mem_mask, num, 4, usn)) return;
    if (g_lot_on && (cmd == 0x62 || cmd == 0x64 || cmd == 0x66) && num >= 3 && !g_unpack_slow && !f->mode && cl == wl && (addr & mem_mask) + num <= mem_mask + 1
        && vu_late_add(f, mem, p, addr & mem_mask, num, cmd == 0x62 ? 1 : cmd == 0x66 ? 2 : 8, usn)) { g_vu_late[g_vu_late_last].cmd = cmd & 15; return; }
    if (!masked && !g_unpack_slow && fast(f, mem, mem_mask, cmd, (u32)usn, addr, num, cl, wl, p)) return;
    if (!g_unpack_slow && masked_fast(f, mem, mem_mask, cmd, (u32)usn, addr, num, cl, wl, p)) return;
    for (u32 n = 0, cyc = 0; n < num; n++) {
        v128 v;
        int have = cl >= wl || cyc < cl;
        v128 *d = &mem[addr & mem_mask];
        if (have) {
            if (vl == 3) {
                u16 h; memcpy(&h, p, 2); p += 2;
                v.w[0] = (h & 31u) << 3; v.w[1] = (h >> 5 & 31u) << 3; v.w[2] = (h >> 10 & 31u) << 3; v.w[3] = (u32)(h >> 15) << 7;
            } else {
                for (int k = 0; k <= vn; k++) {
                    if (vl == 0) { memcpy(&v.w[k], p, 4); p += 4; }
                    else if (vl == 1) { u16 h; memcpy(&h, p, 2); p += 2; v.w[k] = usn ? h : (u32)(s32)(s16)h; }
                    else { v.w[k] = usn ? *p : (u32)(s32)(s8)*p; p++; }
                }
                if (vn == 0) v.w[1] = v.w[2] = v.w[3] = v.w[0];
                else if (vn == 1) { v.w[2] = v.w[0]; v.w[3] = v.w[1]; }
                else if (vn == 2) v.w[3] = 0;
            }
        } else v = QZ;
        for (int k = 0; k < 4; k++) {
            u32 m = masked ? f->mask >> (2 * ((cyc < 3 ? cyc : 3) * 4 + (u32)k)) & 3 : 0;
            if (m == 0) {
                if (!have) continue;
                if (f->mode && vl != 3) { v.w[k] += f->row[k]; if (f->mode == 2) f->row[k] = v.w[k]; }
                d->w[k] = v.w[k];
            } else if (m == 1) d->w[k] = f->row[k];
            else if (m == 2) d->w[k] = f->col[cyc < 3 ? cyc : 3];
        }
        addr++;
        if (++cyc == (cl >= wl ? wl : wl)) { cyc = 0; if (cl > wl) addr += cl - wl; }
    }
}
u32 vif_unpack_size(const Vif *f, u32 cmd, u32 num) {
    u32 vn = cmd >> 2 & 3, vl = cmd & 3, c = num ? num : 256, wl = f->wl ? f->wl : 256;
    u32 bits = vl == 3 ? 16 : (32u >> vl) * (vn + 1);
    u32 cnt = wl <= f->cl ? c : f->cl * (c / wl) + (c % wl < f->cl ? c % wl : f->cl);
    return (bits * cnt + 31) / 32 * 4;
}
