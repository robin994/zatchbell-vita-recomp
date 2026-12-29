/* vu_neon.h: le operazioni VU usate dal C di lanerc/vurec.py. ARMv7 e AArch64. */
#pragma once
#include <arm_neon.h>
#include "runtime.h"
#include "vu.h"

typedef float32x4_t VF;
typedef struct VuImage { const char *name; u32 size, hash; int vu0; void (*run)(Vu *, u32); u32 live_vf[4], live_acc, live_vi; } VuImage;
extern const VuImage g_vu_images[];
/* I kernel di Alchemy: pezzi di microcodice caricati dove capita e concatenati da una lista in memoria
 * VU (`ILW vi4,0(vi1)` ... `JR vi4`). run: 1 finito (bit E), 0 si continua da v->pc, -1 ingresso ignoto. */
typedef struct VuKernel { const char *name; u32 size, first, hash; int (*run)(Vu *, u32 base, u32 off); u16 entries[12]; } VuKernel;
extern const VuKernel g_vu_kernels[];
extern const VuImage g_vu_kernel_image;
void vu_bail(Vu *v, u32 pc);

#define VZERO vdupq_n_f32(0.0f)
#define VF0 vsetq_lane_f32(1.0f, vdupq_n_f32(0.0f), 3)
#define LD(m) vld1q_f32((m).f)
#define ST(m, x) vst1q_f32((m).f, x)
#define LANE(x, k) vgetq_lane_f32(x, k)
#define F2U(x, k) vgetq_lane_u32(vreinterpretq_u32_f32(x), k)
#define SETL(d, s, k) vsetq_lane_f32(vgetq_lane_f32(s, k), d, k)
#define LOHI(l, h) vcombine_f32(vget_low_f32(l), vget_high_f32(h))
#define STM(m, x, d) do { v128 *const m_ = &(m); const VF x_ = (x); \
    if (((d) & 12) == 12) vst1_f32(m_->f, vget_low_f32(x_)); else if ((d) & 8) vst1q_lane_f32(m_->f, x_, 0); else if ((d) & 4) vst1q_lane_f32(m_->f + 1, x_, 1); \
    if (((d) & 3) == 3) vst1_f32(m_->f + 2, vget_high_f32(x_)); else if ((d) & 2) vst1q_lane_f32(m_->f + 2, x_, 2); else if ((d) & 1) vst1q_lane_f32(m_->f + 3, x_, 3); } while (0)
/* d: x=8 y=4 z=2 w=1 */
INL uint32x4_t vu_mask(int d) { const u32 m[4] = { d & 8 ? ~0u : 0, d & 4 ? ~0u : 0, d & 2 ? ~0u : 0, d & 1 ? ~0u : 0 }; return vld1q_u32(m); }
#define BLEND(d, a, b) vbslq_f32(vu_mask(d), a, b)
#ifdef __aarch64__
#define DUP(x, k) vdupq_laneq_f32(x, k)
#define VSUMU(x) vaddvq_u32(x)
#else
#define DUP(x, k) vdupq_lane_f32((k) < 2 ? vget_low_f32(x) : vget_high_f32(x), (k) & 1)
#define VSUMU(x) ({ uint32x2_t s_ = vorr_u32(vget_low_u32(x), vget_high_u32(x)); vget_lane_u32(vpadd_u32(s_, s_), 0); })
#endif
#define MULL(a, b, k) MULK(a, b, k)
#ifdef __aarch64__                                                      /* là vmla sarebbe fusa: qui serve l'arrotondamento doppio */
#define MLA(c, a, b) vaddq_f32(c, vmulq_f32(a, b))
#define MLS(c, a, b) vsubq_f32(c, vmulq_f32(a, b))
#define MLAL(c, a, b, k) MLA(c, a, DUP(b, k))
#define MLSL(c, a, b, k) MLS(c, a, DUP(b, k))
#define MLAN(c, a, x) vaddq_f32(c, vmulq_n_f32(a, x))
#define MLSN(c, a, x) vsubq_f32(c, vmulq_n_f32(a, x))
#define MULK(a, b, k) vmulq_f32(a, DUP(b, k))
#else                                                                   /* su ARMv7 vmla arrotonda due volte, come le due istruzioni */
#define HALF(b, k) ((k) < 2 ? vget_low_f32(b) : vget_high_f32(b))
#define MLA(c, a, b) vmlaq_f32(c, a, b)
#define MLS(c, a, b) vmlsq_f32(c, a, b)
#define MLAL(c, a, b, k) vmlaq_lane_f32(c, a, HALF(b, k), (k) & 1)
#define MLSL(c, a, b, k) vmlsq_lane_f32(c, a, HALF(b, k), (k) & 1)
#define MLAN(c, a, x) vmlaq_n_f32(c, a, x)
#define MLSN(c, a, x) vmlsq_n_f32(c, a, x)
#define MULK(a, b, k) vmulq_lane_f32(a, HALF(b, k), (k) & 1)
#endif
/* MAX e MINI della VU confrontano i bit e li conservano: i programmi ci fanno passare anche
 * interi e colori, che un vmax tra float azzererebbe come denormali. Se b non è negativo basta
 * il confronto tra interi con segno; se lo sono entrambi l'ordine è rovesciato. */
#define S32(x) vreinterpretq_s32_f32(x)
#define VMAXP(a, b) vreinterpretq_f32_s32(vmaxq_s32(S32(a), S32(b)))
#define VMINP(a, b) vreinterpretq_f32_s32(vminq_s32(S32(a), S32(b)))
INL VF VMAX(VF a, VF b) { uint32x4_t n = vcltq_s32(vandq_s32(S32(a), S32(b)), vdupq_n_s32(0)); return vbslq_f32(n, VMINP(a, b), VMAXP(a, b)); }
INL VF VMIN(VF a, VF b) { uint32x4_t n = vcltq_s32(vandq_s32(S32(a), S32(b)), vdupq_n_s32(0)); return vbslq_f32(n, VMAXP(a, b), VMINP(a, b)); }
#define VABS(a) vabsq_f32(a)
#define ITOF(a, n) ITOF_##n(vreinterpretq_s32_f32(a))
#define ITOF_0(a) vcvtq_f32_s32(a)
#define ITOF_4(a) vcvtq_n_f32_s32(a, 4)
#define ITOF_12(a) vcvtq_n_f32_s32(a, 12)
#define ITOF_15(a) vcvtq_n_f32_s32(a, 15)
#define FTOI(a, n) vreinterpretq_f32_s32(FTOI_##n(a))
#define FTOI_0(a) vcvtq_s32_f32(a)
#define FTOI_4(a) vcvtq_n_s32_f32(a, 4)
#define FTOI_12(a) vcvtq_n_s32_f32(a, 12)
#define FTOI_15(a) vcvtq_n_s32_f32(a, 15)
#define FROMI(x) vreinterpretq_f32_s32(vdupq_n_s32((s16)(x)))
/* EFU: il risultato va in P; la latenza la conosce già chi genera il codice */
INL float vu_len2(VF s) { return LANE(s, 0) * LANE(s, 0) + LANE(s, 1) * LANE(s, 1) + LANE(s, 2) * LANE(s, 2); }
#define ESADD(s, d) vu_len2(s)
#define ERSADD(s, d) ps2_div(1, vu_len2(s))
#define ELENG(s, d) ps2_sqrt(vu_len2(s))
#define ERLENG(s, d) ps2_div(1, ps2_sqrt(vu_len2(s)))
#define EATANxy(s, d) __builtin_atanf(ps2_div(LANE(s, 1), LANE(s, 0)))
#define EATANxz(s, d) __builtin_atanf(ps2_div(LANE(s, 2), LANE(s, 0)))
#define ESUM(s, d) (LANE(s, 0) + LANE(s, 1) + LANE(s, 2) + LANE(s, 3))
#define ESQRT(s, k) ps2_sqrt(LANE(s, k))
#define ERSQRT(s, k) ps2_div(1, ps2_sqrt(LANE(s, k)))
#define ERCPR(s, k) ps2_div(1, LANE(s, k))
#define ESIN(s, k) __builtin_sinf(LANE(s, k))
#define EATAN(s, k) __builtin_atanf(LANE(s, k))
#define EEXP(s, k) __builtin_expf(-LANE(s, k))
/* prodotto esterno: (y,z,x) e (z,x,y) */
INL VF ROT1(VF a) { VF r = vextq_f32(a, a, 1); return SETL(r, vdupq_n_f32(vgetq_lane_f32(a, 0)), 2); }
INL VF ROT2(VF a) { VF r = vextq_f32(a, a, 2); return vcombine_f32(vset_lane_f32(vgetq_lane_f32(a, 0), vget_low_f32(r), 1), vdup_n_f32(vgetq_lane_f32(a, 1))); }
INL u32 MACF(VF r, int d) {
    static const u32 z[4] = { 8, 4, 2, 1 }, s[4] = { 0x80, 0x40, 0x20, 0x10 };
    uint32x4_t b = vreinterpretq_u32_f32(r), m = vorrq_u32(vandq_u32(vceqq_f32(r, VZERO), vld1q_u32(z)),
        vandq_u32(vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(b), 31)), vld1q_u32(s)));
    return VSUMU(m) & (u32)(d * 0x11);
}
INL u32 CLIP(VF a, VF b) {
    static const u32 p[4] = { 1, 4, 16, 0 }, n[4] = { 2, 8, 32, 0 };
    VF l = vabsq_f32(DUP(b, 3));
    return VSUMU(vorrq_u32(vandq_u32(vcgtq_f32(a, l), vld1q_u32(p)), vandq_u32(vcltq_f32(a, vnegq_f32(l)), vld1q_u32(n))));
}
