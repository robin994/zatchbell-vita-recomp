/* vu_interp.c: interprete VU con le latenze che si vedono dal codice: attese sui
 * registri VF/VI, flag MAC e CLIP visibili quattro cicli dopo, Q in ritardo, un salto
 * che legge il VI scritto dall'istruzione appena prima vede il valore vecchio. */
#include "runtime.h"
#include "vu.h"

u64 g_vu_cycles;
typedef struct { u64 t; u32 v; } Pend;
#define FLD(k) (w >> (24 - (k)) & 1)

static u32 mac_bits(int k, float r) {
    u32 b = F2I(r), m = 0;
    if ((b & 0x7fffffffu) == 0) m |= 1u << (3 - k);
    if (b >> 31) m |= 0x10u << (3 - k);
    return m;
}

/* La EFU della VU1: un conto alla volta, il risultato arriva in P dopo `lat` cicli. */
static float efu(u32 op, const v128 *s, float x, int *lat) {
    float d = s->f[0] * s->f[0] + s->f[1] * s->f[1] + s->f[2] * s->f[2];
    switch (op) {
    case 0x170: *lat = 11; return d;                                              /* ESADD */
    case 0x171: *lat = 18; return ps2_div(1, d);                                  /* ERSADD */
    case 0x172: *lat = 18; return ps2_sqrt(d);                                    /* ELENG */
    case 0x173: *lat = 24; return ps2_div(1, ps2_sqrt(d));                        /* ERLENG */
    case 0x174: *lat = 54; return __builtin_atanf(ps2_div(s->f[1], s->f[0]));     /* EATANxy */
    case 0x175: *lat = 54; return __builtin_atanf(ps2_div(s->f[2], s->f[0]));     /* EATANxz */
    case 0x176: *lat = 12; return s->f[0] + s->f[1] + s->f[2] + s->f[3];          /* ESUM */
    case 0x178: *lat = 12; return ps2_sqrt(x);                                    /* ESQRT */
    case 0x179: *lat = 18; return ps2_div(1, ps2_sqrt(x));                        /* ERSQRT */
    case 0x17a: *lat = 12; return ps2_div(1, x);                                  /* ERCPR */
    case 0x17c: *lat = 29; return __builtin_sinf(x);                              /* ESIN */
    case 0x17d: *lat = 54; return __builtin_atanf(x);                             /* EATAN */
    default:    *lat = 44; return __builtin_expf(-x);                             /* EEXP */
    }
}
void vu_interp(Vu *v, u32 pc) {
    u64 t = 100, vft[32][4], vit[16], qt = 0, end_guard = 0;
    Pend macq[8] = { { 0, 0 } }, clipq[8] = { { 0, 0 } };
    unsigned mw = 0, cw = 0;
    float qnew = v->q;
    float pnew = v->p; u64 pt = 0; int plat = 0;
    u32 mac = v->mac, clip_now = v->clip;       /* clip_now: valore più recente, su cui si accumula */
    int stop = -1, target = -1;
    int old_vi = 0; u16 old_val = 0;            /* ultimo VI scritto da un'operazione intera */
    memset(vft, 0, sizeof vft);
    memset(vit, 0, sizeof vit);
    v->vf[0].f[0] = v->vf[0].f[1] = v->vf[0].f[2] = 0; v->vf[0].f[3] = 1;
    v->vi[0] = 0;
    for (;;) {
        pc &= v->code_mask;
        u32 lo = v->code[2 * pc], w = v->code[2 * pc + 1];
        int ibit = w >> 31, ebit = w >> 30 & 1, next = (int)pc + 1;
        if (++end_guard > 2000000) { rt_log("VU: programma senza fine a %x", pc); break; }
        /* --- upper: decodifica --- */
        u32 uop = w & 63, us = (uop >= 0x3c) ? 0x40 + ((w >> 4 & 0x7c) | (w & 3)) : uop;
        int ft = w >> 16 & 31, fs = w >> 11 & 31, fd = w >> 6 & 31, nop = us == 0x40 + 0x2f || us == 0x40 + 0x30;
        int bc = -1;                            /* 0-3 campo, 4 Q, 5 I, 6 vettore */
        u32 kind = 0;                           /* 1 add 2 sub 3 madd 4 msub 5 max 6 mini 7 mul 8 opm 9 itof 10 ftoi 11 abs 12 clip */
        int to_acc = 0;
        u32 b = us & 0x3f;
        if (us < 0x40 || !(b >= 0x10 && b <= 0x17) ) {
            static const u8 k4[7] = { 1, 2, 3, 4, 5, 6, 7 };
            to_acc = us >= 0x40;
            if (b < 0x1c) { kind = k4[b >> 2]; bc = b & 3; }
            else switch (b) {
                case 0x1c: kind = 7; bc = 4; break;  case 0x1d: kind = to_acc ? 11 : 5; bc = 5; break;
                case 0x1e: kind = 7; bc = 5; break;  case 0x1f: kind = to_acc ? 12 : 6; bc = 5; break;
                case 0x20: kind = 1; bc = 4; break;  case 0x21: kind = 3; bc = 4; break;
                case 0x22: kind = 1; bc = 5; break;  case 0x23: kind = 3; bc = 5; break;
                case 0x24: kind = 2; bc = 4; break;  case 0x25: kind = 4; bc = 4; break;
                case 0x26: kind = 2; bc = 5; break;  case 0x27: kind = 4; bc = 5; break;
                case 0x28: kind = 1; bc = 6; break;  case 0x29: kind = 3; bc = 6; break;
                case 0x2a: kind = 7; bc = 6; break;  case 0x2b: kind = 5; bc = 6; break;
                case 0x2c: kind = 2; bc = 6; break;  case 0x2d: kind = 4; bc = 6; break;
                case 0x2e: kind = 8; bc = 6; break;  case 0x2f: kind = 6; bc = 6; break;
            }
        } else { to_acc = 0; kind = b < 0x14 ? 9 : 10; bc = 6; }
        if (nop) kind = 0;
        else if (!kind) rt_fatal(NULL, "VU: upper %08x ignota a %x", w, pc);
        /* --- attese --- */
        u64 need = t;
#define WANT(x) do { u64 z_ = (x); if (z_ > need) need = z_; } while (0)
        if (kind) {
            if (kind == 8) { for (int k = 0; k < 3; k++) { WANT(vft[fs][k]); WANT(vft[ft][k]); } }
            else if (kind == 12) { for (int k = 0; k < 3; k++) WANT(vft[fs][k]); WANT(vft[ft][3]); }
            else for (int k = 0; k < 4; k++) if (FLD(k)) { WANT(vft[fs][k]); if (bc == 6 && kind < 9) WANT(vft[ft][k]); }
            if (bc < 4) WANT(vft[ft][bc]);
        }
        u32 l7 = lo >> 25, lsp = 0;
        int lt = lo >> 16 & 31, ls = lo >> 11 & 31, ld = lo >> 6 & 31, fsf = lo >> 21 & 3, ftf = lo >> 23 & 3;
        int it = lt & 15, is = ls & 15, id = ld & 15;
#define LFLD(k) (lo >> (24 - (k)) & 1)
        s32 imm11 = (s32)(lo << 21) >> 21;
        if (!ibit) {
            if (l7 == 0x40) lsp = (lo & 63) >= 0x3c ? 0x100 + ((lo >> 4 & 0x7c) | (lo & 3)) : lo & 63;
            if (l7 == 1 || lsp == 0x130 || lsp == 0x135 || lsp == 0x137) { for (int k = 0; k < 4; k++) if (LFLD(k)) WANT(vft[ls][k]); }
            if (lsp == 0x131) for (int k = 0; k < 4; k++) if (LFLD(k)) WANT(vft[ls][(k + 1) & 3]);
            if (lsp == 0x138 || lsp == 0x13a || lsp == 0x13c || lsp == 0x142 || lsp == 0x143) WANT(vft[ls][fsf]);
            if (lsp >= 0x138 && lsp <= 0x13a) { WANT(vft[lt][ftf]); WANT(qt); }
            if (lsp == 0x13b) WANT(qt);
            if (lsp >= 0x170 && lsp <= 0x176) for (int k = 0; k < 4; k++) if (LFLD(k)) WANT(vft[ls][k]);
            if (lsp >= 0x178 && lsp <= 0x17e && lsp != 0x17b) WANT(vft[ls][fsf]);
            if (lsp >= 0x170 && lsp <= 0x17e) WANT(lsp == 0x17b && pt ? pt - 1 : pt);     /* la EFU fa un conto alla volta */
            /* VI caricati dalla memoria: si aspettano se letti */
            if (l7 != 0x40 ? l7 != 1 : (lsp < 0x100 || (lsp >= 0x134 && lsp < 0x140) || lsp == 0x16c)) WANT(vit[is]);
            if (l7 == 1 || l7 == 5 || l7 == 0x28 || l7 == 0x29 || (l7 == 0x40 && (lsp < 0x100 || lsp == 0x13f || lsp == 0x135 || lsp == 0x137))) WANT(vit[it]);
        }
        t = need;
        if (t >= qt) v->q = qnew;
        if (t >= pt) v->p = pnew;
        for (int k = 0; k < 8; k++) {
            /* le code sono in ordine: l'ultimo valore maturo è quello visibile */
            Pend *p = &macq[(mw + (unsigned)k) & 7]; if (p->t && p->t <= t) { mac = p->v; p->t = 0; }
            p = &clipq[(cw + (unsigned)k) & 7]; if (p->t && p->t <= t) { v->clip = p->v; p->t = 0; }
        }
        /* --- lower: legge prima che l'upper scriva --- */
        int wf = 0; v128 wv = QZ; u32 wm = 0; int wlat = 4;
        int wi = 0; u16 wival = 0; int wialu = 0, wilat = 1;
        int newold = 0; u16 newoldval = 0;
        int kick = -1;
        v128 store; u32 store_a = 0, store_m = 0;
        u32 iold_s = v->vi[is], iold_t = v->vi[it];      /* per i salti */
        if (old_vi) { if (old_vi == is) iold_s = old_val; if (old_vi == it) iold_t = old_val; }
#define BR(c) do { if (c) target = (int)(pc + 1 + (u32)imm11); } while (0)
        int br_before = target;
        target = -1;                             /* un salto nel ritardo di un altro prende il posto dopo */
        if (!ibit) switch (l7) {
            case 0x00: wf = lt; wv = v->mem[(v->vi[is] + (u32)imm11) & v->mem_mask]; wm = lo >> 21 & 15; break;
            case 0x01: store = v->vf[ls]; store_a = v->vi[it] + (u32)imm11; store_m = lo >> 21 & 15; break;
            case 0x04: { v128 *m = &v->mem[(v->vi[is] + (u32)imm11) & v->mem_mask]; wi = it; for (int k = 0; k < 4; k++) if (LFLD(k)) wival = (u16)m->w[k]; wilat = 4; break; }
            case 0x05: for (int k = 0; k < 4; k++) store.w[k] = v->vi[it]; store_a = v->vi[is] + (u32)imm11; store_m = lo >> 21 & 15; break;
            case 0x08: wi = it; wival = (u16)(v->vi[is] + ((lo & 0x7ff) | (lo >> 10 & 0x7800))); wialu = 1; break;
            case 0x09: wi = it; wival = (u16)(v->vi[is] - ((lo & 0x7ff) | (lo >> 10 & 0x7800))); wialu = 1; break;
            case 0x10: wi = 1; wival = (v->clip & 0xffffff) == (lo & 0xffffff); break;
            case 0x11: clip_now = lo & 0xffffff; clipq[cw++ & 7] = (Pend){ t + 4, clip_now }; break;
            case 0x12: wi = 1; wival = (v->clip & lo & 0xffffff) != 0; break;
            case 0x13: wi = 1; wival = ((v->clip | lo) & 0xffffff) == 0xffffff; break;
            case 0x14: wi = it; wival = (v->status & 0xfff) == ((lo & 0x7ff) | (lo >> 10 & 0x800)); break;
            case 0x15: v->status = (v->status & 0x3f) | (((lo & 0x7ff) | (lo >> 10 & 0x800)) & 0xfc0); break;
            case 0x16: wi = it; wival = (u16)(((v->status & ~3u) | ((mac & 15) != 0) | ((mac & 0xf0) != 0) << 1) & ((lo & 0x7ff) | (lo >> 10 & 0x800))); break;     /* Z e S escono coi flag MAC, quattro cicli dopo */
            case 0x17: wi = it; wival = (u16)(v->status | ((lo & 0x7ff) | (lo >> 10 & 0x800))); break;
            case 0x18: wi = it; wival = (mac & 0xffff) == v->vi[is]; break;
            case 0x1a: wi = it; wival = (u16)(mac & v->vi[is]); break;
            case 0x1b: wi = it; wival = (u16)(mac | v->vi[is]); break;
            case 0x1c: wi = it; wival = v->clip & 0xfff; break;
            case 0x20: BR(1); break;
            case 0x21: wi = it; wival = (u16)(pc + 2); BR(1); break;
            case 0x24: target = v->vi[is]; break;
            case 0x25: target = v->vi[is]; wi = it; wival = (u16)(pc + 2); break;
            case 0x28: BR((u16)iold_s == (u16)iold_t); break;
            case 0x29: BR((u16)iold_s != (u16)iold_t); break;
            case 0x2c: BR((s16)iold_s < 0); break;
            case 0x2d: BR((s16)iold_s > 0); break;
            case 0x2e: BR((s16)iold_s <= 0); break;
            case 0x2f: BR((s16)iold_s >= 0); break;
            case 0x40: switch (lsp) {
                case 0x30: wi = id; wival = (u16)(v->vi[is] + v->vi[it]); wialu = 1; break;
                case 0x31: wi = id; wival = (u16)(v->vi[is] - v->vi[it]); wialu = 1; break;
                case 0x32: wi = it; wival = (u16)(v->vi[is] + (u32)((s32)(lo << 21) >> 27)); wialu = 1; break;
                case 0x34: wi = id; wival = v->vi[is] & v->vi[it]; wialu = 1; break;
                case 0x35: wi = id; wival = v->vi[is] | v->vi[it]; wialu = 1; break;
                case 0x130: wf = lt; wv = v->vf[ls]; wm = lo >> 21 & 15; break;
                case 0x131: wf = lt; for (int k = 0; k < 4; k++) wv.w[k] = v->vf[ls].w[(k + 1) & 3]; wm = lo >> 21 & 15; break;
                case 0x134: wf = lt; wv = v->mem[v->vi[is] & v->mem_mask]; wm = lo >> 21 & 15; wi = is; wival = (u16)(v->vi[is] + 1); wialu = 1; break;
                case 0x135: store = v->vf[ls]; store_a = v->vi[it]; store_m = lo >> 21 & 15; wi = it; wival = (u16)(v->vi[it] + 1); wialu = 1; break;
                case 0x136: wi = is; wival = (u16)(v->vi[is] - 1); wialu = 1; wf = lt; wv = v->mem[wival & v->mem_mask]; wm = lo >> 21 & 15; break;
                case 0x137: wi = it; wival = (u16)(v->vi[it] - 1); wialu = 1; store = v->vf[ls]; store_a = wival; store_m = lo >> 21 & 15; break;
                case 0x138: qnew = ps2_div(v->vf[ls].f[fsf], v->vf[lt].f[ftf]); qt = t + 7; break;
                case 0x139: qnew = ps2_sqrt(v->vf[lt].f[ftf]); qt = t + 7; break;
                case 0x13a: qnew = ps2_rsqrt(v->vf[ls].f[fsf], v->vf[lt].f[ftf]); qt = t + 13; break;
                case 0x13b: break;
                case 0x13c: wi = it; wival = (u16)v->vf[ls].w[fsf]; break;
                case 0x13d: wf = lt; for (int k = 0; k < 4; k++) wv.sw[k] = (s16)v->vi[is]; wm = lo >> 21 & 15; break;
                case 0x13e: wi = it; for (int k = 0; k < 4; k++) if (LFLD(k)) wival = (u16)v->mem[v->vi[is] & v->mem_mask].w[k]; wilat = 4; break;
                case 0x13f: for (int k = 0; k < 4; k++) store.w[k] = v->vi[it]; store_a = v->vi[is]; store_m = lo >> 21 & 15; break;
                case 0x140: { u32 x = v->r >> 4 & 1, y = v->r >> 22 & 1; v->r = ((v->r << 1) ^ x ^ y) & 0x7fffff; }   /* RNEXT, poi come RGET */
                /* fall through */
                case 0x141: wf = lt; for (int k = 0; k < 4; k++) wv.w[k] = v->r | 0x3f800000u; wm = lo >> 21 & 15; break;
                case 0x142: v->r = v->vf[ls].w[fsf] & 0x7fffff; break;
                case 0x143: v->r = (v->r ^ v->vf[ls].w[fsf]) & 0x7fffff; break;
                case 0x164: wf = lt; for (int k = 0; k < 4; k++) wv.f[k] = v->p; wm = lo >> 21 & 15; break;
                case 0x170: case 0x171: case 0x172: case 0x173: case 0x174: case 0x175: case 0x176:
                case 0x178: case 0x179: case 0x17a: case 0x17c: case 0x17d: case 0x17e:
                    pnew = efu(lsp, &v->vf[ls], v->vf[ls].f[fsf], &plat); pt = t + (u64)plat; break;
                case 0x17b: break;
                case 0x168: wi = it; wival = v->top; break;
                case 0x169: wi = it; wival = v->itop; break;
                case 0x16c: kick = v->vi[is]; break;
                default: rt_fatal(NULL, "VU: lower %08x ignota a %x", lo, pc);
            } break;
            default: rt_fatal(NULL, "VU: lower %08x ignota a %x", lo, pc);
        }
        /* --- upper: esecuzione --- */
        if (kind) {
            v128 s = v->vf[fs], x, r;
            if (bc < 4) for (int k = 0; k < 4; k++) x.f[k] = v->vf[ft].f[bc];
            else if (bc == 4) for (int k = 0; k < 4; k++) x.f[k] = v->q;
            else if (bc == 5) for (int k = 0; k < 4; k++) x.f[k] = v->i;
            else x = v->vf[ft];
            if (kind == 12) {
                float lim = I2F(F2I(v->vf[ft].f[3]) & 0x7fffffffu);
                u32 c = 0;
                for (int k = 0; k < 3; k++) { if (s.f[k] > lim) c |= 1u << (2 * k); if (s.f[k] < -lim) c |= 2u << (2 * k); }
                clip_now = (clip_now << 6 | c) & 0xffffff;
                clipq[cw++ & 7] = (Pend){ t + 4, clip_now };
            } else {
                u32 m = 0;
                v128 *d = to_acc && kind < 9 ? &v->acc : &v->vf[kind >= 9 ? ft : fd];
                int dest0 = !(to_acc && kind < 9) && (kind >= 9 ? ft : fd) == 0;
                if (kind == 8) {
                    r.f[0] = s.f[1] * x.f[2]; r.f[1] = s.f[2] * x.f[0]; r.f[2] = s.f[0] * x.f[1];
                    if (!to_acc) for (int k = 0; k < 3; k++) r.f[k] = v->acc.f[k] - r.f[k];
                } else for (int k = 0; k < 4; k++) {
                    float a = s.f[k], y = x.f[k];
                    switch (kind) {
                    case 1: r.f[k] = a + y; break;
                    case 2: r.f[k] = a - y; break;
                    case 3: r.f[k] = v->acc.f[k] + a * y; break;
                    case 4: r.f[k] = v->acc.f[k] - a * y; break;
                    case 5: r.f[k] = ps2_max(a, y); break;
                    case 6: r.f[k] = ps2_min(a, y); break;
                    case 7: r.f[k] = a * y; break;
                    case 9: { static const float f[4] = { 1, 1.0f / 16, 1.0f / 4096, 1.0f / 32768 }; r.f[k] = (float)s.sw[k] * f[b & 3]; break; }
                    case 10: { static const float f[4] = { 1, 16, 4096, 32768 }; r.sw[k] = ps2_ftoi(a * f[b & 3]); break; }
                    default: r.w[k] = s.w[k] & 0x7fffffffu;
                    }
                }
                for (int k = 0; k < 4; k++) if (FLD(k)) {
                    if (kind < 5 || kind == 7 || kind == 8) m |= mac_bits(k, r.f[k]);
                    if (!dest0) d->w[k] = r.w[k];
                    if (!to_acc || kind >= 9) vft[kind >= 9 ? ft : fd][k] = t + 4;
                }
                if (kind < 5 || kind == 7 || kind == 8) {
                    macq[mw++ & 7] = (Pend){ t + 4, m };
                    v->status = (v->status & 0xff0) | ((m & 15) ? 1 : 0) | ((m & 0xf0) ? 2 : 0);
                    v->status |= (v->status & 3) << 6;
                }
                if (wf && !(to_acc && kind < 9) && wf == (kind >= 9 ? ft : fd)) wf = 0;    /* vince l'upper */
            }
        }
        /* --- lower: scrive --- */
        if (wf) for (int k = 0; k < 4; k++) if (wm & (8u >> k)) { v->vf[wf].w[k] = wv.w[k]; vft[wf][k] = t + (u64)wlat; }
        if (store_m) { v128 *m = &v->mem[store_a & v->mem_mask]; for (int k = 0; k < 4; k++) if (store_m & (8u >> k)) m->w[k] = store.w[k]; }
        if (wi) {
            if (wialu) { newold = wi; newoldval = v->vi[wi]; }
            v->vi[wi] = wival;
            vit[wi] = t + (u64)wilat;
        }
        if (ibit) v->i = I2F(lo);
        old_vi = newold; old_val = newoldval;
        if (kick >= 0) v->kick(v, (u32)kick & v->mem_mask);
        v->vf[0].f[0] = v->vf[0].f[1] = v->vf[0].f[2] = 0; v->vf[0].f[3] = 1;
        t++;
        /* --- controllo --- */
        if (stop == 0) { if (br_before >= 0) next = br_before; pc = (u32)next; break; }
        if (br_before >= 0) next = br_before;    /* questo era il delay slot */
        if (ebit) stop = 0;
        pc = (u32)next;
    }
    v->q = qnew;
    v->p = pnew;
    v->mac = mac;
    for (int k = 0; k < 8; k++) { Pend *p = &macq[(mw + (unsigned)k) & 7]; if (p->t) v->mac = p->v; }
    v->clip = clip_now;
    v->pc = pc & v->code_mask;
    g_vu_cycles += t - 100;
}
