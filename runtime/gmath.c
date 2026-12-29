/* gmath.c: la matematica della libreria del gioco (sceVu0*, sqrtf), nativa. Gli originali accendono e spengono gli interrupt attorno a ogni conto e
 * passano dai registri della VU0 in memoria; sqrtf cerca un bit alla volta. Stessi risultati, bit per bit: prova con la RAM a fine partita (docs/stato.md). */
#include "runtime.h"
#define A(k) c->r[4 + (k)].w[0]
typedef struct { VF r[4]; } M4;
INL void mul(u8 *const ram, u32 to, const M4 *m, u32 from) {
    for (u32 k = 0; k < 64; k += 16) {                       /* riga per riga: to e from possono essere la stessa matrice */
        const VF v = RQ(from + k); VF a = VMULK(m->r[0], v, 0);
        a = VMLAK(a, m->r[1], v, 1); a = VMLAK(a, m->r[2], v, 2); a = VMLAK(a, m->r[3], v, 3);
        WQ(to + k, a);
    }
}
INL VF v4(float x, float y, float z, float w) { const float f[4] = { x, y, z, w }; return vld1q_f32(f); }
/* 0x227698: r4 = r5 * r6 */
void zm_mul(Ctx *c) { RAM_BASE const u32 b = A(1); const M4 m = { { RQ(b), RQ(b + 16), RQ(b + 32), RQ(b + 48) } }; mul(ram, A(0), &m, A(2)); }
/* 0x227d98: copia */
void zm_copy(Ctx *c) { RAM_BASE const u32 t = A(0), f = A(1); const VF a = RQ(f), b = RQ(f + 16), d = RQ(f + 32), e = RQ(f + 48); WQ(t, a); WQ(t + 16, b); WQ(t + 32, d); WQ(t + 48, e); }
/* 0x227f40: identità */
void zm_unit(Ctx *c) { RAM_BASE const u32 t = A(0); WQ(t, v4(1, 0, 0, 0)); WQ(t + 16, v4(0, 1, 0, 0)); WQ(t + 32, v4(0, 0, 1, 0)); WQ(t + 48, v4(0, 0, 0, 1)); }
/* 0x227cc8: r4 = r5 spostata di r6 */
void zm_move(Ctx *c) {
    RAM_BASE const u32 t = A(0), f = A(1); const VF v = RQ(A(2)), a = RQ(f), b = RQ(f + 16), d = RQ(f + 32), e = RQ(f + 48);
    WQ(t, a); WQ(t + 16, b); WQ(t + 32, d); WQ(t + 48, VMASK(14, vaddq_f32(e, v), e));
}
/* 0x227808: r4 = r5 / |r5|, w = 0 */
void zm_unitv(Ctx *c) {
    RAM_BASE const VF v = RQ(A(1)); VF s = vmulq_f32(v, v);
    s = vaddq_f32(vaddq_f32(s, VDUP(s, 1)), VDUP(s, 2));
    const float q = ps2_div(1, ps2_sqrt(VLANE(s, 0)));
    WQ(A(0), VMASK(14, vmulq_f32(v, vdupq_n_f32(q)), vdupq_n_f32(0)));
}
/* 0x227f98: seno e coseno dell'angolo, dalla serie della libreria (coefficienti a 0x30cc00) sull'angolo portato a pi/2 - |a| */
INL void turn(u8 *const ram, float a, float *sn, float *cs) {
    const float half = I2F(0x3fc90fdbu); const int neg = a < 0;
    a = neg ? half + a : half - a;
    const float a2 = a * a; float s = a, t;
    t = RF(0x30cc0cu) * a * a2; s += t;
    t = RF(0x30cc08u) * a * a2 * a2; s += t;
    t = RF(0x30cc04u) * a * a2 * a2 * a2; s += t;
    t = RF(0x30cc00u) * a * a2 * a2 * a2 * a2; s += t;
    const float q = ps2_sqrt(1 - s * s);
    *cs = s; *sn = neg ? 0 - q : 0 + q;
}
/* 0x228010, 0x228100, 0x2281f8: r4 = rotazione di f12 attorno a z, x, y per r5 */
void zm_turnz(Ctx *c) { RAM_BASE float s, k; turn(ram, c->f[12], &s, &k); const M4 m = { { v4(k, s, 0, 0), v4(0 - s, k, 0, 0), v4(0, 0, 1, 0), v4(0, 0, 0, 1) } }; mul(ram, A(0), &m, A(1)); }
void zm_turnx(Ctx *c) { RAM_BASE float s, k; turn(ram, c->f[12], &s, &k); const M4 m = { { v4(1, 0, 0, 0), v4(0, k, s, 0), v4(0, 0 - s, k, 0), v4(0, 0, 0, 1) } }; mul(ram, A(0), &m, A(1)); }
void zm_turny(Ctx *c) { RAM_BASE float s, k; turn(ram, c->f[12], &s, &k); const M4 m = { { v4(k, 0, 0 - s, 0), v4(0, 1, 0, 0), v4(s, 0, k, 0), v4(0, 0, 0, 1) } }; mul(ram, A(0), &m, A(1)); }
/* 0x22d840, __ieee754_sqrtf: la radice del processore tronca, l'originale arrotonda al più vicino */
void o_0022d840(Ctx *c);
void zm_sqrtf(Ctx *c) {
    const u32 v = F2I(c->f[12]);
    if (UNLIKELY(v - 0x800000u >= 0x7f000000u)) { o_0022d840(c); return; }       /* zero, denormali, negativi, esponente massimo */
    u32 q = F2I(__builtin_sqrtf(c->f[12]));
    const u32 m = (q & 0x7fffff) | 0x800000; const u64 x = (u64)((v & 0x7fffff) | 0x800000) << ((v >> 23 & 1) ? 23 : 24);
    q += x > (u64)m * m + m;
    c->f[0] = I2F(q);
}
