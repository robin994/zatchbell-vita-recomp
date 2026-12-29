/* interp.c: interprete R5900, l'oracolo contro cui si prova il codice ricompilato.
 * Decodifica per conto suo (non usa lanerc): un errore del decoder non può nascondersi. */
#include "runtime.h"

#define RS (w >> 21 & 31)
#define RT (w >> 16 & 31)
#define RD (w >> 11 & 31)
#define SAF (w >> 6 & 31)
#define IMM ((u32)(s32)(s16)w)
#define G(n) c->r[n].d[0]
#define G32(n) c->r[n].w[0]
#define SET(n, v) do { u64 v_ = (v); if (n) c->r[n].d[0] = v_; } while (0)
#define SET32(n, v) SET(n, SX((u32)(v)))
#define SETQ(n, v) do { v128 v_ = (v); if (n) c->r[n] = v_; } while (0)
#define FS c->f[RD]
#define FT c->f[RT]
#define FD c->f[SAF]

u64 g_interp_count;
u32 g_watch_strat;

static void bad(Ctx *c, u32 pc, u32 w) { rt_fatal(c, "interprete: istruzione %08x a %08x", w, pc); }

static void mmi(Ctx *c, u32 pc, u32 w) {
    v128 s = c->r[RS], t = c->r[RT];
    v128 lo = QMK(c->lo0, c->lo1), hi = QMK(c->hi0, c->hi1), d;
#define PUTHL() (c->lo0 = lo.d[0], c->lo1 = lo.d[1], c->hi0 = hi.d[0], c->hi1 = hi.d[1])
    switch (w & 63) {
    case 0: case 1: case 32: case 33: {
        int one = (w & 63) >= 32;
        u64 *L = one ? &c->lo1 : &c->lo0, *H = one ? &c->hi1 : &c->hi0;
        u64 p = (w & 1) ? (u64)G32(RS) * G32(RT) : (u64)((s64)(s32)G32(RS) * (s32)G32(RT));
        p += MK((u32)*L, (u32)*H);
        *L = SX((u32)p); *H = SX((u32)(p >> 32)); SET32(RD, p);
        return; }
    case 4: SET(RD, plzcw(G(RS))); return;
    case 16: SET(RD, c->hi1); return;
    case 17: c->hi1 = G(RS); return;
    case 18: SET(RD, c->lo1); return;
    case 19: c->lo1 = G(RS); return;
    case 24: { s64 p = (s64)(s32)G32(RS) * (s32)G32(RT); c->lo1 = SX((u32)p); c->hi1 = SX((u32)((u64)p >> 32)); SET32(RD, p); return; }
    case 25: { u64 p = (u64)G32(RS) * G32(RT); c->lo1 = SX((u32)p); c->hi1 = SX((u32)(p >> 32)); SET32(RD, p); return; }
    case 26: divs(G32(RS), G32(RT), &c->lo1, &c->hi1); return;
    case 27: divu(G32(RS), G32(RT), &c->lo1, &c->hi1); return;
    case 48:
        switch (SAF) {
        case 0: d = pmfhl_lw(lo, hi); break;
        case 1: d = pmfhl_uw(lo, hi); break;
        case 2: d = pmfhl_slw(lo, hi); break;
        case 3: d = pmfhl_lh(lo, hi); break;
        case 4: d = pmfhl_sh(lo, hi); break;
        default: bad(c, pc, w); return;
        }
        SETQ(RD, d); return;
    case 52: SETQ(RD, psllh(t, SAF)); return;
    case 54: SETQ(RD, psrlh(t, SAF)); return;
    case 55: SETQ(RD, psrah(t, SAF)); return;
    case 60: SETQ(RD, psllw(t, SAF)); return;
    case 62: SETQ(RD, psrlw(t, SAF)); return;
    case 63: SETQ(RD, psraw(t, SAF)); return;
    case 8:
        switch (SAF) {
#define B(n, f) case n: SETQ(RD, f(s, t)); return;
#define U1(n, f) case n: SETQ(RD, f(t)); return;
        B(0, paddw) B(1, psubw) B(2, pcgtw) B(3, pmaxw) B(4, paddh) B(5, psubh) B(6, pcgth) B(7, pmaxh)
        B(8, paddb) B(9, psubb) B(10, pcgtb) B(16, paddsw) B(17, psubsw) B(18, pextlw) B(19, ppacw)
        B(20, paddsh) B(21, psubsh) B(22, pextlh) B(23, ppach) B(24, paddsb) B(25, psubsb) B(26, pextlb)
        B(27, ppacb) U1(30, pext5) U1(31, ppac5)
        } break;
    case 40:
        switch (SAF) {
        U1(1, pabsw) B(2, pceqw) B(3, pminw) B(4, padsbh) U1(5, pabsh) B(6, pceqh) B(7, pminh) B(10, pceqb)
        B(16, padduw) B(17, psubuw) B(18, pextuw) B(20, padduh) B(21, psubuh) B(22, pextuh) B(24, paddub)
        B(25, psubub) B(26, pextub)
        case 27: SETQ(RD, qfsrv(s, t, c->sa)); return;
        } break;
    case 9:
#define M(n, f) case n: d = f(s, t, &lo, &hi); PUTHL(); SETQ(RD, d); return;
        switch (SAF) {
        M(0, pmaddw) B(2, psllvw) B(3, psrlvw) M(4, pmsubw)
        case 8: SETQ(RD, hi); return;
        case 9: SETQ(RD, lo); return;
        B(10, pinth) M(12, pmultw)
        case 13: pdivw(s, t, &lo, &hi); PUTHL(); return;
        B(14, pcpyld) M(16, pmaddh) M(17, phmadh) B(18, pand) B(19, pxor) M(20, pmsubh) M(21, phmsbh)
        U1(26, pexeh) U1(27, prevh) M(28, pmulth)
        case 29: pdivbw(s, t, &lo, &hi); PUTHL(); return;
        U1(30, pexew) U1(31, prot3w)
        } break;
    case 41:
        switch (SAF) {
        M(0, pmadduw) B(3, psravw)
        case 8: c->hi0 = s.d[0]; c->hi1 = s.d[1]; return;
        case 9: c->lo0 = s.d[0]; c->lo1 = s.d[1]; return;
        B(10, pinteh) M(12, pmultuw)
        case 13: pdivuw(s, t, &lo, &hi); PUTHL(); return;
        B(14, pcpyud) B(18, por) B(19, pnor) U1(26, pexch) U1(27, pcpyh) U1(30, pexcw)
        } break;
    }
    bad(c, pc, w);
}

static void fpu(Ctx *c, u32 pc, u32 w) {
    float s = FS, t = FT;
    if (RS == 20) { FD = (float)(s32)F2I(s); return; }
    switch (w & 63) {
    case 0: FD = s + t; return;
    case 1: FD = s - t; return;
    case 2: FD = s * t; return;
    case 3: FD = ps2_div(s, t); return;
    case 4: FD = ps2_sqrt(t); return;
    case 5: FD = I2F(F2I(s) & 0x7fffffffu); return;
    case 6: FD = s; return;
    case 7: FD = I2F(F2I(s) ^ 0x80000000u); return;
    case 22: FD = ps2_rsqrt(s, t); return;
    case 24: c->acc = s + t; return;
    case 25: c->acc = s - t; return;
    case 26: c->acc = s * t; return;
    case 28: { float p = s * t; FD = c->acc + p; return; }
    case 29: { float p = s * t; FD = c->acc - p; return; }
    case 30: { float p = s * t; c->acc = c->acc + p; return; }
    case 31: { float p = s * t; c->acc = c->acc - p; return; }
    case 36: FD = I2F((u32)ps2_ftoi(s)); return;
    case 40: FD = ps2_max(s, t); return;
    case 41: FD = ps2_min(s, t); return;
    case 48: c->fc = 0; return;
    case 50: c->fc = s == t; return;
    case 52: c->fc = s < t; return;
    case 54: c->fc = s <= t; return;
    }
    bad(c, pc, w);
}

static void vu0_macro(Ctx *c, u32 pc, u32 w) {
    int m = RS & 15, f = w & 63;
    v128 s = c->vf[RD], t = c->vf[RT], bc = VS_B(t.f[w & 3]);
    v128 junk, *d = SAF ? &c->vf[SAF] : &junk;
    if (f < 60) {
        switch (f >> 2) {
        case 0: vu0_add(c, m, d, s, bc); return;
        case 1: vu0_sub(c, m, d, s, bc); return;
        case 2: vu0_madd(c, m, d, s, bc); return;
        case 3: vu0_msub(c, m, d, s, bc); return;
        case 4: vu0_max(c, m, d, s, bc); return;
        case 5: vu0_mini(c, m, d, s, bc); return;
        case 6: vu0_mul(c, m, d, s, bc); return;
        }
        v128 Q = VS_B(c->q), I = VS_B(c->i);
        switch (f) {
        case 28: vu0_mul(c, m, d, s, Q); return;
        case 29: vu0_max(c, m, d, s, I); return;
        case 30: vu0_mul(c, m, d, s, I); return;
        case 31: vu0_mini(c, m, d, s, I); return;
        case 32: vu0_add(c, m, d, s, Q); return;
        case 33: vu0_madd(c, m, d, s, Q); return;
        case 34: vu0_add(c, m, d, s, I); return;
        case 35: vu0_madd(c, m, d, s, I); return;
        case 36: vu0_sub(c, m, d, s, Q); return;
        case 37: vu0_msub(c, m, d, s, Q); return;
        case 38: vu0_sub(c, m, d, s, I); return;
        case 39: vu0_msub(c, m, d, s, I); return;
        case 40: vu0_add(c, m, d, s, t); return;
        case 41: vu0_madd(c, m, d, s, t); return;
        case 42: vu0_mul(c, m, d, s, t); return;
        case 43: vu0_max(c, m, d, s, t); return;
        case 44: vu0_sub(c, m, d, s, t); return;
        case 45: vu0_msub(c, m, d, s, t); return;
        case 46: vu0_opmsub(c, SAF, RD, RT); return;
        case 47: vu0_mini(c, m, d, s, t); return;
        case 48: if (SAF) c->vi[SAF] = (u16)(c->vi[RD] + c->vi[RT]); return;
        case 49: if (SAF) c->vi[SAF] = (u16)(c->vi[RD] - c->vi[RT]); return;
        case 50: if (RT) c->vi[RT] = (u16)(c->vi[RD] + ((s32)(SAF << 27) >> 27)); return;
        case 52: if (SAF) c->vi[SAF] = c->vi[RD] & c->vi[RT]; return;
        case 53: if (SAF) c->vi[SAF] = c->vi[RD] | c->vi[RT]; return;
        case 56: vu0_callms(c, (w >> 6 & 0x7fff) * 8); return;
        }
        bad(c, pc, w);
        return;
    }
    int g = (int)((w & 3) | (w >> 4 & 0x7c)), fsf = RS & 3, ftf = RS >> 2 & 3;
    v128 *A = &c->vacc;
    switch (g) {
    case 0: case 1: case 2: case 3: vu0_add(c, m, A, s, bc); return;
    case 4: case 5: case 6: case 7: vu0_sub(c, m, A, s, bc); return;
    case 8: case 9: case 10: case 11: vu0_madd(c, m, A, s, bc); return;
    case 12: case 13: case 14: case 15: vu0_msub(c, m, A, s, bc); return;
    case 24: case 25: case 26: case 27: vu0_mul(c, m, A, s, bc); return;
    case 16: vu0_itof0(c, m, RT, RD); return;
    case 17: vu0_itof4(c, m, RT, RD); return;
    case 18: vu0_itof12(c, m, RT, RD); return;
    case 19: vu0_itof15(c, m, RT, RD); return;
    case 20: vu0_ftoi0(c, m, RT, RD); return;
    case 21: vu0_ftoi4(c, m, RT, RD); return;
    case 22: vu0_ftoi12(c, m, RT, RD); return;
    case 23: vu0_ftoi15(c, m, RT, RD); return;
    case 28: vu0_mul(c, m, A, s, VS_B(c->q)); return;
    case 29: vu0_abs(c, m, RT, RD); return;
    case 30: vu0_mul(c, m, A, s, VS_B(c->i)); return;
    case 31: vu0_clip(c, RD, RT); return;
    case 32: vu0_add(c, m, A, s, VS_B(c->q)); return;
    case 33: vu0_madd(c, m, A, s, VS_B(c->q)); return;
    case 40: vu0_add(c, m, A, s, t); return;
    case 41: vu0_madd(c, m, A, s, t); return;
    case 42: vu0_mul(c, m, A, s, t); return;
    case 44: vu0_sub(c, m, A, s, t); return;
    case 45: vu0_msub(c, m, A, s, t); return;
    case 46: vu0_opmula(c, RD, RT); return;
    case 47: case 59: return;
    case 48: vu0_move(c, m, RT, RD); return;
    case 49: vu0_mr32(c, m, RT, RD); return;
    case 52: vu0_lqi(c, m, RT, RD); return;
    case 53: vu0_sqi(c, m, RT, RD); return;
    case 54: vu0_lqd(c, m, RT, RD); return;
    case 55: vu0_sqd(c, m, RT, RD); return;
    case 56: vu0_div(c, RD, fsf, RT, ftf); return;
    case 57: vu0_sqrt(c, RT, ftf); return;
    case 58: vu0_rsqrt(c, RD, fsf, RT, ftf); return;
    case 60: if (RT) c->vi[RT] = (u16)c->vf[RD].w[fsf]; return;
    case 61: vu0_mfir(c, m, RT, RD); return;
    case 62: vu0_ilwr(c, m, RT, RD); return;
    case 63: vu0_iswr(c, m, RT, RD); return;
    }
    bad(c, pc, w);
}

/* Una sola istruzione non di salto */
static void step(Ctx *c, u32 pc, u32 w) {
    u32 a = G32(RS) + IMM;
    switch (w >> 26) {
    case 0:
        switch (w & 63) {
        case 0: SET32(RD, G32(RT) << SAF); return;
        case 2: SET32(RD, G32(RT) >> SAF); return;
        case 3: SET32(RD, (s32)G32(RT) >> SAF); return;
        case 4: SET32(RD, G32(RT) << (G32(RS) & 31)); return;
        case 6: SET32(RD, G32(RT) >> (G32(RS) & 31)); return;
        case 7: SET32(RD, (s32)G32(RT) >> (G32(RS) & 31)); return;
        case 10: if (G(RT) == 0) SET(RD, G(RS)); return;
        case 11: if (G(RT) != 0) SET(RD, G(RS)); return;
        case 12: guest_syscall(c, pc); return;
        case 13: guest_break(c, pc); return;
        case 15: return;
        case 16: SET(RD, c->hi0); return;
        case 17: c->hi0 = G(RS); return;
        case 18: SET(RD, c->lo0); return;
        case 19: c->lo0 = G(RS); return;
        case 20: SET(RD, G(RT) << (G32(RS) & 63)); return;
        case 22: SET(RD, G(RT) >> (G32(RS) & 63)); return;
        case 23: SET(RD, (u64)((s64)G(RT) >> (G32(RS) & 63))); return;
        case 24: { s64 p = (s64)(s32)G32(RS) * (s32)G32(RT); c->lo0 = SX((u32)p); c->hi0 = SX((u32)((u64)p >> 32)); SET32(RD, p); return; }
        case 25: { u64 p = (u64)G32(RS) * G32(RT); c->lo0 = SX((u32)p); c->hi0 = SX((u32)(p >> 32)); SET32(RD, p); return; }
        case 26: divs(G32(RS), G32(RT), &c->lo0, &c->hi0); return;
        case 27: divu(G32(RS), G32(RT), &c->lo0, &c->hi0); return;
        case 32: case 33: SET32(RD, G32(RS) + G32(RT)); return;
        case 34: case 35: SET32(RD, G32(RS) - G32(RT)); return;
        case 36: SET(RD, G(RS) & G(RT)); return;
        case 37: SET(RD, G(RS) | G(RT)); return;
        case 38: SET(RD, G(RS) ^ G(RT)); return;
        case 39: SET(RD, ~(G(RS) | G(RT))); return;
        case 40: SET(RD, c->sa); return;
        case 41: c->sa = G32(RS) & 15; return;
        case 42: SET(RD, (s64)G(RS) < (s64)G(RT)); return;
        case 43: SET(RD, G(RS) < G(RT)); return;
        case 44: case 45: SET(RD, G(RS) + G(RT)); return;
        case 46: case 47: SET(RD, G(RS) - G(RT)); return;
        case 56: SET(RD, G(RT) << SAF); return;
        case 58: SET(RD, G(RT) >> SAF); return;
        case 59: SET(RD, (u64)((s64)G(RT) >> SAF)); return;
        case 60: SET(RD, G(RT) << (SAF + 32)); return;
        case 62: SET(RD, G(RT) >> (SAF + 32)); return;
        case 63: SET(RD, (u64)((s64)G(RT) >> (SAF + 32))); return;
        } break;
    case 1:
        if (RT == 24) { c->sa = (G32(RS) ^ w) & 15; return; }
        if (RT == 25) { c->sa = ((G32(RS) ^ w) & 7) * 2; return; }
        break;
    case 8: case 9: SET32(RT, a); return;
    case 10: SET(RT, (s64)G(RS) < (s64)(s16)w); return;
    case 11: SET(RT, G(RS) < (u64)(s64)(s16)w); return;
    case 12: SET(RT, G(RS) & (w & 0xffff)); return;
    case 13: SET(RT, G(RS) | (w & 0xffff)); return;
    case 14: SET(RT, G(RS) ^ (w & 0xffff)); return;
    case 15: SET32(RT, w << 16); return;
    case 16:
        if (RS == 0) { SET32(RT, cop0_read(c, RD)); return; }
        if (RS == 4) { cop0_write(c, RD, G32(RT)); return; }
        if (RS == 16) { if ((w & 63) >= 56) cop0_ie(c, (w & 63) == 56); return; }
        break;
    case 17:
        if (RS == 0) { SET32(RT, F2I(FS)); return; }
        if (RS == 4) { FS = I2F(G32(RT)); return; }
        if (RS == 2) { SET32(RT, RD == 31 ? (c->fc ? 0x00800000u : 0u) | 0x01000001u : 0x2e30u); return; }
        if (RS == 6) { c->fc = G32(RT) >> 23 & 1; return; }
        fpu(c, pc, w); return;
    case 18:
        if (RS >= 16) { vu0_macro(c, pc, w); return; }
        if (RS == 1) { SETQ(RT, c->vf[RD]); return; }
        if (RS == 5) { vf_set(c, RD, c->r[RT]); return; }
        if (RS == 2) { SET32(RT, vu0_cfc(c, RD)); return; }
        if (RS == 6) { vu0_ctc(c, RD, G32(RT)); return; }
        break;
    case 24: case 25: SET(RT, G(RS) + (u64)(s64)(s16)w); return;
    case 26: SET(RT, ldl(a, G(RT))); return;
    case 27: SET(RT, ldr(a, G(RT))); return;
    case 28: mmi(c, pc, w); return;
    case 30: SETQ(RT, R128(a)); return;
    case 31: W128(a, c->r[RT]); return;
    case 32: SET(RT, (u64)(s64)(s8)R8(a)); return;
    case 33: SET(RT, (u64)(s64)(s16)R16(a)); return;
    case 34: SET32(RT, lwl(a, G32(RT))); return;
    case 35: SET32(RT, R32(a)); return;
    case 36: SET(RT, R8(a)); return;
    case 37: SET(RT, R16(a)); return;
    case 38: SET32(RT, lwr(a, G32(RT))); return;
    case 39: SET(RT, R32(a)); return;
    case 40: W8(a, G32(RT)); return;
    case 41: W16(a, G32(RT)); return;
    case 42: swl(a, G32(RT)); return;
    case 43: W32(a, G32(RT)); return;
    case 44: sdl(a, G(RT)); return;
    case 45: sdr(a, G(RT)); return;
    case 46: swr(a, G32(RT)); return;
    case 47: case 51: return;
    case 49: FT = RF(a); return;
    case 54: vf_set(c, (int)RT, R128(a)); return;
    case 55: SET(RT, R64(a)); return;
    case 57: WF(a, FT); return;
    case 62: W128(a, c->vf[RT]); return;
    case 63: W64(a, G(RT)); return;
    }
    bad(c, pc, w);
}

enum { RETURN_PC = 0xfffffff0u };

/* Esegue la funzione guest `addr` finché ritorna. */
void interp_call(Ctx *c, u32 addr) {
    u64 ra = c->r[31].d[0];
    u32 pc = addr;
    c->r[31].d[0] = RETURN_PC;
    for (;;) {
        if (pc == (u32)RETURN_PC) break;
        GuestFn hle = hle_find(pc);
        if (hle) { hle(c); pc = G32(31); continue; }
        if (g_call_hook && guest_is_entry(pc) && g_call_hook(c, pc)) { pc = G32(31); continue; }
        for (;;) {                       /* finché non si entra in un'altra funzione */
            u32 w = AT_(a32, g_ram, pc), op = w >> 26, next = pc + 8, t = pc + 4 + (IMM << 2);
            int take = 0, likely = 0, enter = 0;
            if (UNLIKELY(g_spec) && ++g_interp_count > 3000000) diff_abort();
            if (op == 0 && ((w & 63) == 8 || (w & 63) == 9)) {
                t = G32(RS);
                if ((w & 63) == 9) SET32(RD, pc + 8);
                take = enter = 1;
            } else if (op == 2 || op == 3) {
                t = ((pc + 4) & 0xf0000000u) | (w & 0x3ffffffu) << 2;
                if (op == 3) SET32(31, pc + 8);
                take = enter = 1;
            } else if (op == 1 && RT < 24) {
                take = (RT & 1) ? (s64)G(RS) >= 0 : (s64)G(RS) < 0;
                likely = RT & 2;
                if (RT & 16) SET32(31, pc + 8);
            } else if (op >= 4 && op <= 7) {
                take = op == 4 ? G(RS) == G(RT) : op == 5 ? G(RS) != G(RT) : op == 6 ? (s64)G(RS) <= 0 : (s64)G(RS) > 0;
            } else if (op >= 20 && op <= 23) {
                likely = 1;
                take = op == 20 ? G(RS) == G(RT) : op == 21 ? G(RS) != G(RT) : op == 22 ? (s64)G(RS) <= 0 : (s64)G(RS) > 0;
            } else if ((op == 17 || op == 16) && RS == 8) {
                int cond = op == 17 ? c->fc : cop0_dma_cond(c);
                take = (RT & 1) ? cond : !cond;
                likely = RT & 2;
            } else {
                step(c, pc, w);
                pc += 4;
                if (guest_is_entry(pc)) break;
                continue;
            }
            if (take || !likely) step(c, pc + 4, AT_(a32, g_ram, pc + 4));
            u32 from = pc;
            pc = take ? t : next;
            if (take && pc <= from) SAFEPOINT();
            if (enter || guest_is_entry(pc)) break;
        }
    }
    c->r[31].d[0] = ra;
}
