/* guest.h: lo stato della EE e la semantica delle sue istruzioni, per il C generato,
 * per l'interprete e per il runtime. Gli indirizzi guest restano u32: mai puntatori. */
#pragma once
#include <arm_neon.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define INL static inline __attribute__((always_inline, unused))
extern int g_lang_text, g_lang_ready;
#define LANG_DX(n) (UNLIKELY(g_lang_text & g_lang_ready) ? (u32)(n) : 0u)       /* spostamento dei testi inglesi rispetto ai giapponesi */
#define COLD __attribute__((cold, noinline))

typedef union v128 {
    u64 d[2];
    u32 w[4];
    s32 sw[4];
    u16 h[8];
    s16 sh[8];
    u8 b[16];
    s8 sb[16];
    float f[4];
    float32x4_t q;
} __attribute__((aligned(16))) v128;

typedef struct Ctx {
    v128 r[32];
    v128 vf[32];
    v128 vacc;
    float f[32];
    u64 hi0, lo0, hi1, lo1;
    u32 sa;
    float acc;
    int fc;
    float q, i;
    u16 vi[16];
    u32 cmsar0, status;
    u32 pc;               /* solo interprete */
    struct GThread *thread;
    u32 clip;             /* i 24 bit di VCLIP, 6 per volta */
} Ctx;

typedef void (*GuestFn)(Ctx *);
typedef struct { u32 addr; GuestFn fn; } GuestEntry;
extern const GuestEntry guest_entries[];
extern const u32 guest_entry_count, guest_text_lo, guest_text_hi, guest_entry_point;

/* ---- memoria ---------------------------------------------------------------- */
enum { RAM_SIZE = 32 << 20, SPR_SIZE = 16 << 10 };
/* Prima della RAM c'è una pagina: in fondo sta il segnale delle interruzioni, che il codice generato legge dalla
 * stessa base che ha già in un registro. */
enum { RAM_LEAD = 4096, IRQ_AT = -64 };
extern u8 g_mem[RAM_LEAD + RAM_SIZE + 64];
#define g_ram (g_mem + RAM_LEAD)
#define IRQ_FLAG(m) (*(volatile int *)(void *)((m) + IRQ_AT))
#define g_irq IRQ_FLAG(g_ram)
extern u8 g_spr[SPR_SIZE + 64];

u8 mem_r8(u32 a);
u16 mem_r16(u32 a);
u32 mem_r32(u32 a);
u64 mem_r64(u32 a);
v128 mem_r128(u32 a);
void mem_w8(u32 a, u8 v);
void mem_w16(u32 a, u16 v);
void mem_w32(u32 a, u32 v);
void mem_w64(u32 a, u64 v);
void mem_w128(u32 a, v128 v);
/* Puntatore host a RAM o scratchpad; NULL se `a` non è memoria. */
void *mem_ptr(u32 a, u32 size);

typedef u16 __attribute__((may_alias)) a16;
typedef u32 __attribute__((may_alias)) a32;
typedef u64 __attribute__((may_alias)) a64;
typedef float __attribute__((may_alias)) af32;
typedef v128 __attribute__((may_alias)) a128;

/* Nella build differenziale ogni scrittura annota prima il valore vecchio (diff.c) */
#ifdef GUEST_LOG
extern int g_spec;
void mem_note(u32 a, u32 size);
#define NOTE(a, n) do { if (g_spec) mem_note(a, n); } while (0)
#else
#define NOTE(a, n) ((void)0)
#endif
/* La base della RAM: il codice generato la tiene in una variabile locale opaca (RAM_BASE), così il compilatore
 * la lascia in un registro invece di ricostruirla con due istruzioni a ogni accesso. */
#ifndef RAMB
/* Posti segnati nel 2D: runtime/text.c sposta in orizzontale le immagini, dove il gioco non disegna mai (in verticale le scarterebbe), gfx/rec.c le riconosce e le rimette.
 * L'HUD va a destra, i veli a tutto schermo a sinistra; le coordinate del GS arrivano da -1792 a 2304. */
enum { HUD_FAR = 1536, VEIL_FAR = -1760 };
/* 0 niente, -1 HUD di sinistra, 1 di destra, 2 velo; x in pixel, W largo lo schermo */
static inline int hud_side(float x, float W) { return x < -1200 ? 2 : x < HUD_FAR - 64 ? 0 : x < HUD_FAR + W / 2 ? -1 : 1; }
#define RAMB g_ram
#endif
#define RAM_BASE u8 *ram = g_ram; __asm__("" : "+r"(ram));
#define AT_(T, m, a) (*(T *)(void *)((m) + (a)))
#define IN_RAM(a) LIKELY((a) < (u32)RAM_SIZE)
INL u32 R8_(u8 *m, u32 a) { return IN_RAM(a) ? m[a] : mem_r8(a); }
INL u32 R16_(u8 *m, u32 a) { return IN_RAM(a) ? AT_(a16, m, a) : mem_r16(a); }
INL u32 R32_(u8 *m, u32 a) { return IN_RAM(a) ? AT_(a32, m, a) : mem_r32(a); }
INL u64 R64_(u8 *m, u32 a) { return IN_RAM(a) ? AT_(a64, m, a) : mem_r64(a); }
INL v128 R128_(u8 *m, u32 a) { a &= ~15u; return IN_RAM(a) ? AT_(a128, m, a) : mem_r128(a); }
INL void W8_(u8 *m, u32 a, u32 v) { NOTE(a, 1); if (IN_RAM(a)) m[a] = (u8)v; else mem_w8(a, (u8)v); }
INL void W16_(u8 *m, u32 a, u32 v) { NOTE(a, 2); if (IN_RAM(a)) AT_(a16, m, a) = (u16)v; else mem_w16(a, (u16)v); }
INL void W32_(u8 *m, u32 a, u32 v) { NOTE(a, 4); if (IN_RAM(a)) AT_(a32, m, a) = v; else mem_w32(a, v); }
INL void W64_(u8 *m, u32 a, u64 v) { NOTE(a, 8); if (IN_RAM(a)) AT_(a64, m, a) = v; else mem_w64(a, v); }
INL void W128_(u8 *m, u32 a, v128 v) { a &= ~15u; NOTE(a, 16); if (IN_RAM(a)) AT_(a128, m, a) = v; else mem_w128(a, v); }
INL float RF_(u8 *m, u32 a) { if (IN_RAM(a)) return AT_(af32, m, a); u32 v = mem_r32(a); float f; memcpy(&f, &v, 4); return f; }
INL void WF_(u8 *m, u32 a, float f) { NOTE(a, 4); if (IN_RAM(a)) AT_(af32, m, a) = f; else { u32 v; memcpy(&v, &f, 4); mem_w32(a, v); } }
/* coppie LDL/LDR ecc.: accesso intero non allineato */
INL u64 R64U_(u8 *m, u32 a) { u64 v; if (IN_RAM(a)) memcpy(&v, m + a, 8); else { void *p = mem_ptr(a, 8); if (p) memcpy(&v, p, 8); else v = mem_r64(a); } return v; }
INL u32 R32U_(u8 *m, u32 a) { u32 v; if (IN_RAM(a)) memcpy(&v, m + a, 4); else { void *p = mem_ptr(a, 4); if (p) memcpy(&v, p, 4); else v = mem_r32(a); } return v; }
INL void W64U_(u8 *m, u32 a, u64 v) { NOTE(a, 8); if (IN_RAM(a)) memcpy(m + a, &v, 8); else { void *p = mem_ptr(a, 8); if (p) memcpy(p, &v, 8); else mem_w64(a, v); } }
INL void W32U_(u8 *m, u32 a, u32 v) { NOTE(a, 4); if (IN_RAM(a)) memcpy(m + a, &v, 4); else { void *p = mem_ptr(a, 4); if (p) memcpy(p, &v, 4); else mem_w32(a, v); } }
/* Accessi dallo stack pointer: lo stack sta sempre in RAM (STACK_CHECK lo verifica nelle prove). */
#ifdef STACK_CHECK
u32 stack_at(u32 a);
#else
#define stack_at(a) (a)
#endif
INL u32 R8S_(u8 *m, u32 a) { return m[stack_at(a)]; }
INL u32 R16S_(u8 *m, u32 a) { return AT_(a16, m, stack_at(a)); }
INL u32 R32S_(u8 *m, u32 a) { return AT_(a32, m, stack_at(a)); }
INL u64 R64S_(u8 *m, u32 a) { return AT_(a64, m, stack_at(a)); }
INL v128 R128S_(u8 *m, u32 a) { return AT_(a128, m, stack_at(a) & ~15u); }
INL float RFS_(u8 *m, u32 a) { return AT_(af32, m, stack_at(a)); }
INL float32x4_t RQS_(u8 *m, u32 a) { return AT_(a128, m, stack_at(a) & ~15u).q; }
INL u64 R64US_(u8 *m, u32 a) { u64 v; memcpy(&v, m + stack_at(a), 8); return v; }
INL u32 R32US_(u8 *m, u32 a) { u32 v; memcpy(&v, m + stack_at(a), 4); return v; }
INL void W8S_(u8 *m, u32 a, u32 v) { NOTE(a, 1); m[stack_at(a)] = (u8)v; }
INL void W16S_(u8 *m, u32 a, u32 v) { NOTE(a, 2); AT_(a16, m, stack_at(a)) = (u16)v; }
INL void W32S_(u8 *m, u32 a, u32 v) { NOTE(a, 4); AT_(a32, m, stack_at(a)) = v; }
INL void W64S_(u8 *m, u32 a, u64 v) { NOTE(a, 8); AT_(a64, m, stack_at(a)) = v; }
INL void W128S_(u8 *m, u32 a, v128 v) { a &= ~15u; NOTE(a, 16); AT_(a128, m, stack_at(a)) = v; }
INL void WFS_(u8 *m, u32 a, float f) { NOTE(a, 4); AT_(af32, m, stack_at(a)) = f; }
INL void WQS_(u8 *m, u32 a, float32x4_t v) { a &= ~15u; NOTE(a, 16); AT_(a128, m, stack_at(a)).q = v; }
INL void W64US_(u8 *m, u32 a, u64 v) { NOTE(a, 8); memcpy(m + stack_at(a), &v, 8); }
INL void W32US_(u8 *m, u32 a, u32 v) { NOTE(a, 4); memcpy(m + stack_at(a), &v, 4); }
#define R8(a) R8_(RAMB, a)
#define R16(a) R16_(RAMB, a)
/* Il prossimo nodo di una lista concatenata, in anticipo: sulla Vita una riga dalla DRAM costa quanto cento istruzioni. Solo un suggerimento. */
#define AHEAD(r, at, size) do { u32 n_ = (r) < (u32)RAM_SIZE - 0x1000 ? *(const u32 *)(const void *)(ram + (r) + (at)) : 0; if (n_ < (u32)RAM_SIZE - 0x1000) for (u32 k_ = 0; k_ < (size); k_ += 32) __builtin_prefetch(ram + n_ + k_); } while (0)
#define R32(a) R32_(RAMB, a)
#define R64(a) R64_(RAMB, a)
#define R128(a) R128_(RAMB, a)
#define RF(a) RF_(RAMB, a)
#define RQ(a) RQ_(RAMB, a)
#define R64U(a) R64U_(RAMB, a)
#define R32U(a) R32U_(RAMB, a)
#define R8S(a) R8S_(RAMB, a)
#define R16S(a) R16S_(RAMB, a)
#define R32S(a) R32S_(RAMB, a)
#define R64S(a) R64S_(RAMB, a)
#define R128S(a) R128S_(RAMB, a)
#define RFS(a) RFS_(RAMB, a)
#define RQS(a) RQS_(RAMB, a)
#define R64US(a) R64US_(RAMB, a)
#define R32US(a) R32US_(RAMB, a)
#define W8(a, v) W8_(RAMB, a, v)
#define W16(a, v) W16_(RAMB, a, v)
#define W32(a, v) W32_(RAMB, a, v)
#define W64(a, v) W64_(RAMB, a, v)
#define W128(a, v) W128_(RAMB, a, v)
#define WF(a, v) WF_(RAMB, a, v)
#define WQ(a, v) WQ_(RAMB, a, v)
#define W64U(a, v) W64U_(RAMB, a, v)
#define W32U(a, v) W32U_(RAMB, a, v)
#define W8S(a, v) W8S_(RAMB, a, v)
#define W16S(a, v) W16S_(RAMB, a, v)
#define W32S(a, v) W32S_(RAMB, a, v)
#define W64S(a, v) W64S_(RAMB, a, v)
#define W128S(a, v) W128S_(RAMB, a, v)
#define WFS(a, v) WFS_(RAMB, a, v)
#define WQS(a, v) WQS_(RAMB, a, v)
#define W64US(a, v) W64US_(RAMB, a, v)
#define W32US(a, v) W32US_(RAMB, a, v)

/* Accessi a un puntatore già controllato (lanerc/fields.py): base e spiazzamento separati, così diventano una sola istruzione. */
#define FIELDS(r) ((r) < (u32)RAM_SIZE - 0x8000)
#define FIELDSL(r) ((r) - 0x1000u < (u32)RAM_SIZE - 0x9000)
#define FIELDSQ(r) (FIELDS(r) && !((r) & 15))
#define FIELDSLQ(r) (FIELDSL(r) && !((r) & 15))
#define FP_(T, r, k) AT_(T, RAMB + (r), k)
#define F16_(T, r, k) (*(T *)(void *)(RAMB + (((r) + (u32)(k)) & ~15u)))
#define R8P(r, k) ((u32)(RAMB + (r))[k])
#define R16P(r, k) ((u32)FP_(a16, r, k))
#define R32P(r, k) ((u32)FP_(a32, r, k))
#define R64P(r, k) ((u64)FP_(a64, r, k))
#define RFP(r, k) ((float)FP_(af32, r, k))
#define R128P(r, k) F16_(a128, r, k)
#define RQP(r, k) (F16_(a128, r, k).q)
#define R128AP(r, k) FP_(a128, r, k)
#define RQAP(r, k) (FP_(a128, r, k).q)
INL u64 r64up(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }
INL u32 r32up(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
INL void w64up(u8 *p, u64 v) { memcpy(p, &v, 8); }
INL void w32up(u8 *p, u32 v) { memcpy(p, &v, 4); }
#define R64UP(r, k) r64up(RAMB + (r) + (k))
#define R32UP(r, k) r32up(RAMB + (r) + (k))
#define NOTED(r, k, n) NOTE((r) + (u32)(k), n)
#define W8P(r, k, v) do { u32 w_ = (v); NOTED(r, k, 1); (RAMB + (r))[k] = (u8)w_; } while (0)
#define W16P(r, k, v) do { u32 w_ = (v); NOTED(r, k, 2); FP_(a16, r, k) = (u16)w_; } while (0)
#define W32P(r, k, v) do { u32 w_ = (v); NOTED(r, k, 4); FP_(a32, r, k) = w_; } while (0)
#define W64P(r, k, v) do { u64 w_ = (v); NOTED(r, k, 8); FP_(a64, r, k) = w_; } while (0)
#define WFP(r, k, v) do { float w_ = (v); NOTED(r, k, 4); FP_(af32, r, k) = w_; } while (0)
#define W128P(r, k, v) do { v128 w_ = (v); NOTED(r, k, 16); F16_(a128, r, k) = w_; } while (0)
#define WQP(r, k, v) do { float32x4_t w_ = (v); NOTED(r, k, 16); F16_(a128, r, k).q = w_; } while (0)
#define W128AP(r, k, v) do { v128 w_ = (v); NOTED(r, k, 16); FP_(a128, r, k) = w_; } while (0)
#define WQAP(r, k, v) do { float32x4_t w_ = (v); NOTED(r, k, 16); FP_(a128, r, k).q = w_; } while (0)
#define W64UP(r, k, v) do { u64 w_ = (v); NOTED(r, k, 8); w64up(RAMB + (r) + (k), w_); } while (0)
#define W32UP(r, k, v) do { u32 w_ = (v); NOTED(r, k, 4); w32up(RAMB + (r) + (k), w_); } while (0)

/* ---- interi ------------------------------------------------------------------- */
#define SGN(x) ((u32)((s32)(x) >> 31))
#define SX(x) ((u64)(s64)(s32)(x))
#define MK(l, h) ((u64)(u32)(l) | (u64)(u32)(h) << 32)
INL v128 QMK(u64 l, u64 h) { v128 v; v.d[0] = l; v.d[1] = h; return v; }
#define QZ QMK(0, 0)

INL void divs(u32 a, u32 b, u64 *lo, u64 *hi) {
    if (b == 0) { *lo = (s32)a < 0 ? 1 : ~0ull; *hi = SX(a); }
    else if (a == 0x80000000u && b == 0xffffffffu) { *lo = SX(a); *hi = 0; }
    else { *lo = SX((u32)((s32)a / (s32)b)); *hi = SX((u32)((s32)a % (s32)b)); }
}
INL void divu(u32 a, u32 b, u64 *lo, u64 *hi) {
    if (b == 0) { *lo = ~0ull; *hi = SX(a); }
    else { *lo = SX(a / b); *hi = SX(a % b); }
}
INL u32 lwl(u32 a, u32 rt) { u32 s = (a & 3) * 8, m = R32(a & ~3u); return s == 24 ? m : (rt & (0x00ffffffu >> s)) | m << (24 - s); }
INL u32 lwr(u32 a, u32 rt) { u32 s = (a & 3) * 8, m = R32(a & ~3u); return s == 0 ? m : (rt & (0xffffff00u << (24 - s))) | m >> s; }
INL void swl(u32 a, u32 rt) { u32 s = (a & 3) * 8, b = a & ~3u; W32(b, s == 24 ? rt : (R32(b) & (0xffffff00u << s)) | rt >> (24 - s)); }
INL void swr(u32 a, u32 rt) { u32 s = (a & 3) * 8, b = a & ~3u; W32(b, s == 0 ? rt : (R32(b) & (0x00ffffffu >> (24 - s))) | rt << s); }
INL u64 ldl(u32 a, u64 rt) { u32 s = (a & 7) * 8; u64 m = R64(a & ~7u); return s == 56 ? m : (rt & (~0ull >> (s + 8))) | m << (56 - s); }
INL u64 ldr(u32 a, u64 rt) { u32 s = (a & 7) * 8; u64 m = R64(a & ~7u); return s == 0 ? m : (rt & (~0ull << (64 - s))) | m >> s; }
INL void sdl(u32 a, u64 rt) { u32 s = (a & 7) * 8, b = a & ~7u; W64(b, s == 56 ? rt : (R64(b) & (~0ull << (s + 8))) | rt >> (56 - s)); }
INL void sdr(u32 a, u64 rt) { u32 s = (a & 7) * 8, b = a & ~7u; W64(b, s == 0 ? rt : (R64(b) & (~0ull >> (64 - s))) | rt << s); }

/* ---- virgola mobile --------------------------------------------------------------
 * La FPU della EE tronca, azzera i denormali e non conosce infiniti né NaN. L'unità
 * del processore ospite gira in "verso zero" + flush-to-zero (host_fp_mode): così un
 * overflow satura da sé al massimo finito, come sulla PS2. Restano i casi speciali. */
INL u32 F2I(float f) { u32 v; memcpy(&v, &f, 4); return v; }
INL float I2F(u32 v) { float f; memcpy(&f, &v, 4); return f; }
INL float ps2_div(float a, float b) {
    if (UNLIKELY((F2I(b) & 0x7f800000u) == 0)) return I2F(((F2I(a) ^ F2I(b)) & 0x80000000u) | 0x7f7fffffu);
    return a / b;
}
INL float ps2_sqrt(float a) { a = I2F(F2I(a) & 0x7fffffffu); return (F2I(a) & 0x7f800000u) == 0 ? 0.0f : __builtin_sqrtf(a); }
INL float ps2_rsqrt(float a, float b) { return ps2_div(a, ps2_sqrt(b)); }
/* Confronto tra interi, come fa la EE: vale anche per i valori che IEEE chiama NaN */
INL s32 ps2_ord(float f) { s32 v = (s32)F2I(f); return v < 0 ? (s32)(0x80000000u - (u32)v) : v; }
INL float ps2_max(float a, float b) { return ps2_ord(a) >= ps2_ord(b) ? a : b; }
INL float ps2_min(float a, float b) { return ps2_ord(a) <= ps2_ord(b) ? a : b; }
INL s32 ps2_ftoi(float f) {
    u32 v = F2I(f);
    if (UNLIKELY((v & 0x7fffffffu) >= 0x4f000000u)) return v >> 31 ? (s32)0x80000000 : 0x7fffffff;
    return (s32)f;
}

/* ---- MMI -------------------------------------------------------------------------- */
#define EACH(n, e) do { for (int k = 0; k < (n); k++) { e; } } while (0)
#define MMI2(name, n, e) INL v128 name(v128 s, v128 t) { v128 d; EACH(n, e); return d; }
#define MMI1(name, n, e) INL v128 name(v128 t) { v128 d; EACH(n, e); return d; }
INL s32 sat16(s32 v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
INL s32 sat8(s32 v) { return v > 127 ? 127 : v < -128 ? -128 : v; }
INL s32 sat32(s64 v) { return v > 0x7fffffffll ? 0x7fffffff : v < -0x80000000ll ? (s32)0x80000000 : (s32)v; }
MMI2(paddw, 4, d.w[k] = s.w[k] + t.w[k])
MMI2(psubw, 4, d.w[k] = s.w[k] - t.w[k])
MMI2(pcgtw, 4, d.w[k] = s.sw[k] > t.sw[k] ? ~0u : 0)
MMI2(pceqw, 4, d.w[k] = s.w[k] == t.w[k] ? ~0u : 0)
MMI2(pmaxw, 4, d.sw[k] = s.sw[k] > t.sw[k] ? s.sw[k] : t.sw[k])
MMI2(pminw, 4, d.sw[k] = s.sw[k] < t.sw[k] ? s.sw[k] : t.sw[k])
MMI2(paddh, 8, d.h[k] = (u16)(s.h[k] + t.h[k]))
MMI2(psubh, 8, d.h[k] = (u16)(s.h[k] - t.h[k]))
MMI2(pcgth, 8, d.h[k] = s.sh[k] > t.sh[k] ? 0xffff : 0)
MMI2(pceqh, 8, d.h[k] = s.h[k] == t.h[k] ? 0xffff : 0)
MMI2(pmaxh, 8, d.sh[k] = s.sh[k] > t.sh[k] ? s.sh[k] : t.sh[k])
MMI2(pminh, 8, d.sh[k] = s.sh[k] < t.sh[k] ? s.sh[k] : t.sh[k])
MMI2(paddb, 16, d.b[k] = (u8)(s.b[k] + t.b[k]))
MMI2(psubb, 16, d.b[k] = (u8)(s.b[k] - t.b[k]))
MMI2(pcgtb, 16, d.b[k] = s.sb[k] > t.sb[k] ? 0xff : 0)
MMI2(pceqb, 16, d.b[k] = s.b[k] == t.b[k] ? 0xff : 0)
MMI2(paddsw, 4, d.sw[k] = sat32((s64)s.sw[k] + t.sw[k]))
MMI2(psubsw, 4, d.sw[k] = sat32((s64)s.sw[k] - t.sw[k]))
MMI2(paddsh, 8, d.sh[k] = (s16)sat16(s.sh[k] + t.sh[k]))
MMI2(psubsh, 8, d.sh[k] = (s16)sat16(s.sh[k] - t.sh[k]))
MMI2(paddsb, 16, d.sb[k] = (s8)sat8(s.sb[k] + t.sb[k]))
MMI2(psubsb, 16, d.sb[k] = (s8)sat8(s.sb[k] - t.sb[k]))
MMI2(padduw, 4, d.w[k] = s.w[k] + t.w[k] < s.w[k] ? ~0u : s.w[k] + t.w[k])
MMI2(psubuw, 4, d.w[k] = s.w[k] < t.w[k] ? 0 : s.w[k] - t.w[k])
MMI2(padduh, 8, d.h[k] = (u16)(s.h[k] + t.h[k] > 0xffff ? 0xffff : s.h[k] + t.h[k]))
MMI2(psubuh, 8, d.h[k] = (u16)(s.h[k] < t.h[k] ? 0 : s.h[k] - t.h[k]))
MMI2(paddub, 16, d.b[k] = (u8)(s.b[k] + t.b[k] > 0xff ? 0xff : s.b[k] + t.b[k]))
MMI2(psubub, 16, d.b[k] = (u8)(s.b[k] < t.b[k] ? 0 : s.b[k] - t.b[k]))
MMI2(padsbh, 8, d.h[k] = (u16)(k < 4 ? s.h[k] - t.h[k] : s.h[k] + t.h[k]))
MMI2(pextlw, 4, d.w[k] = k & 1 ? s.w[k / 2] : t.w[k / 2])
MMI2(pextuw, 4, d.w[k] = k & 1 ? s.w[2 + k / 2] : t.w[2 + k / 2])
MMI2(pextlh, 8, d.h[k] = k & 1 ? s.h[k / 2] : t.h[k / 2])
MMI2(pextuh, 8, d.h[k] = k & 1 ? s.h[4 + k / 2] : t.h[4 + k / 2])
MMI2(pextlb, 16, d.b[k] = k & 1 ? s.b[k / 2] : t.b[k / 2])
MMI2(pextub, 16, d.b[k] = k & 1 ? s.b[8 + k / 2] : t.b[8 + k / 2])
MMI2(ppacw, 4, d.w[k] = k < 2 ? t.w[2 * k] : s.w[2 * k - 4])
MMI2(ppach, 8, d.h[k] = k < 4 ? t.h[2 * k] : s.h[2 * k - 8])
MMI2(ppacb, 16, d.b[k] = k < 8 ? t.b[2 * k] : s.b[2 * k - 16])
MMI2(pinth, 8, d.h[k] = k & 1 ? s.h[4 + k / 2] : t.h[k / 2])
MMI2(pinteh, 8, d.h[k] = k & 1 ? s.h[k - 1] : t.h[k])
MMI2(pcpyld, 2, d.d[k] = k ? s.d[0] : t.d[0])
MMI2(pcpyud, 2, d.d[k] = k ? t.d[1] : s.d[1])
MMI2(pand, 2, d.d[k] = s.d[k] & t.d[k])
MMI2(por, 2, d.d[k] = s.d[k] | t.d[k])
MMI2(pxor, 2, d.d[k] = s.d[k] ^ t.d[k])
MMI2(pnor, 2, d.d[k] = ~(s.d[k] | t.d[k]))
MMI2(psllvw, 2, d.d[k] = SX(t.w[2 * k] << (s.w[2 * k] & 31)))
MMI2(psrlvw, 2, d.d[k] = SX(t.w[2 * k] >> (s.w[2 * k] & 31)))
MMI2(psravw, 2, d.d[k] = SX((u32)(t.sw[2 * k] >> (s.w[2 * k] & 31))))
MMI1(pabsw, 4, d.sw[k] = t.w[k] == 0x80000000u ? 0x7fffffff : t.sw[k] < 0 ? -t.sw[k] : t.sw[k])
MMI1(pabsh, 8, d.sh[k] = (s16)(t.h[k] == 0x8000 ? 0x7fff : t.sh[k] < 0 ? -t.sh[k] : t.sh[k]))
MMI1(pext5, 4, d.w[k] = (t.w[k] & 0x1f) << 3 | (t.w[k] & 0x3e0) << 6 | (t.w[k] & 0x7c00) << 9 | (t.w[k] & 0x8000) << 16)
MMI1(ppac5, 4, d.w[k] = (t.w[k] >> 3 & 0x1f) | (t.w[k] >> 6 & 0x3e0) | (t.w[k] >> 9 & 0x7c00) | (t.w[k] >> 16 & 0x8000))
MMI1(pexeh, 8, d.h[k] = t.h[(k & 1) ? k : k ^ 2])
MMI1(prevh, 8, d.h[k] = t.h[k ^ 3])
MMI1(pexch, 8, d.h[k] = t.h[(k & 3) == 1 ? k + 1 : (k & 3) == 2 ? k - 1 : k])
MMI1(pcpyh, 8, d.h[k] = t.h[k & 4])
INL v128 pexew(v128 t) { v128 d = t; d.w[0] = t.w[2]; d.w[2] = t.w[0]; return d; }
INL v128 pexcw(v128 t) { v128 d = t; d.w[1] = t.w[2]; d.w[2] = t.w[1]; return d; }
INL v128 prot3w(v128 t) { v128 d = t; d.w[0] = t.w[1]; d.w[1] = t.w[2]; d.w[2] = t.w[0]; return d; }
#define MMISH(name, n, e) INL v128 name(v128 t, int a) { v128 d; EACH(n, e); return d; }
MMISH(psllh, 8, d.h[k] = (u16)(t.h[k] << (a & 15)))
MMISH(psrlh, 8, d.h[k] = (u16)(t.h[k] >> (a & 15)))
MMISH(psrah, 8, d.sh[k] = (s16)(t.sh[k] >> (a & 15)))
MMISH(psllw, 4, d.w[k] = t.w[k] << a)
MMISH(psrlw, 4, d.w[k] = t.w[k] >> a)
MMISH(psraw, 4, d.sw[k] = t.sw[k] >> a)
INL v128 qfsrv(v128 s, v128 t, u32 sa) { u8 x[32]; v128 d; memcpy(x, &t, 16); memcpy(x + 16, &s, 16); memcpy(&d, x + (sa & 15), 16); return d; }
INL u64 plzcw(u64 v) {
    u32 r[2];
    EACH(2, u32 x = (u32)(v >> (32 * k)); x ^= SGN(x); r[k] = x ? (u32)__builtin_clz(x) - 1 : 31);
    return MK(r[0], r[1]);
}
INL v128 pmfhl_lw(v128 lo, v128 hi) { v128 d; d.w[0] = lo.w[0]; d.w[1] = hi.w[0]; d.w[2] = lo.w[2]; d.w[3] = hi.w[2]; return d; }
INL v128 pmfhl_uw(v128 lo, v128 hi) { v128 d; d.w[0] = lo.w[1]; d.w[1] = hi.w[1]; d.w[2] = lo.w[3]; d.w[3] = hi.w[3]; return d; }
INL v128 pmfhl_lh(v128 lo, v128 hi) { v128 d; EACH(2, d.h[4 * k] = lo.h[4 * k]; d.h[4 * k + 1] = lo.h[4 * k + 2]; d.h[4 * k + 2] = hi.h[4 * k]; d.h[4 * k + 3] = hi.h[4 * k + 2]); return d; }
INL v128 pmfhl_sh(v128 lo, v128 hi) { v128 d; EACH(2, d.sh[4 * k] = (s16)sat16(lo.sw[2 * k]); d.sh[4 * k + 1] = (s16)sat16(lo.sw[2 * k + 1]); d.sh[4 * k + 2] = (s16)sat16(hi.sw[2 * k]); d.sh[4 * k + 3] = (s16)sat16(hi.sw[2 * k + 1])); return d; }
INL v128 pmfhl_slw(v128 lo, v128 hi) { v128 d; EACH(2, d.d[k] = (u64)(s64)sat32((s64)MK(lo.w[2 * k], hi.w[2 * k]))); return d; }
/* prodotti a 32 bit: due per volta, in HI:LO e in rd */
INL v128 pmul_w(v128 s, v128 t, v128 *lo, v128 *hi, int mode, int sign) {
    v128 d;
    for (int k = 0; k < 2; k++) {
        u64 p = sign ? (u64)((s64)s.sw[2 * k] * t.sw[2 * k]) : (u64)s.w[2 * k] * t.w[2 * k];
        u64 a = MK(lo->w[2 * k], hi->w[2 * k]);
        if (mode) p = mode > 0 ? a + p : a - p;
        lo->d[k] = SX((u32)p); hi->d[k] = SX((u32)(p >> 32)); d.d[k] = p;
    }
    return d;
}
INL v128 pmultw(v128 s, v128 t, v128 *l, v128 *h) { return pmul_w(s, t, l, h, 0, 1); }
INL v128 pmultuw(v128 s, v128 t, v128 *l, v128 *h) { return pmul_w(s, t, l, h, 0, 0); }
INL v128 pmaddw(v128 s, v128 t, v128 *l, v128 *h) { return pmul_w(s, t, l, h, 1, 1); }
INL v128 pmadduw(v128 s, v128 t, v128 *l, v128 *h) { return pmul_w(s, t, l, h, 1, 0); }
INL v128 pmsubw(v128 s, v128 t, v128 *l, v128 *h) { return pmul_w(s, t, l, h, -1, 1); }
/* prodotti a 16 bit: 0,1 -> LO.w0,w1; 2,3 -> HI.w0,w1; 4,5 -> LO.w2,w3; 6,7 -> HI.w2,w3 */
INL v128 pmul_h(v128 s, v128 t, v128 *lo, v128 *hi, int mode) {
    v128 d;
    for (int k = 0; k < 8; k++) {
        u32 p = (u32)(s.sh[k] * t.sh[k]), *a = &((k & 2) ? hi : lo)->w[(k >> 2) * 2 + (k & 1)];
        *a = mode ? mode > 0 ? *a + p : *a - p : p;
    }
    d.w[0] = lo->w[0]; d.w[1] = hi->w[0]; d.w[2] = lo->w[2]; d.w[3] = hi->w[2];
    return d;
}
INL v128 pmulth(v128 s, v128 t, v128 *l, v128 *h) { return pmul_h(s, t, l, h, 0); }
INL v128 pmaddh(v128 s, v128 t, v128 *l, v128 *h) { return pmul_h(s, t, l, h, 1); }
INL v128 pmsubh(v128 s, v128 t, v128 *l, v128 *h) { return pmul_h(s, t, l, h, -1); }
INL v128 phadd_h(v128 s, v128 t, v128 *lo, v128 *hi, int sub) {
    v128 d;
    for (int k = 0; k < 4; k++) {
        s32 a = s.sh[2 * k + 1] * t.sh[2 * k + 1], b = s.sh[2 * k] * t.sh[2 * k];
        d.w[k] = sub ? (u32)a - (u32)b : (u32)a + (u32)b;
        ((k & 1) ? hi : lo)->w[k & 2] = d.w[k];
        ((k & 1) ? hi : lo)->w[(k & 2) + 1] = sub ? ~(u32)a : (u32)a;
    }
    return d;
}
INL v128 phmadh(v128 s, v128 t, v128 *l, v128 *h) { return phadd_h(s, t, l, h, 0); }
INL v128 phmsbh(v128 s, v128 t, v128 *l, v128 *h) { return phadd_h(s, t, l, h, 1); }
INL v128 pdivw(v128 s, v128 t, v128 *l, v128 *h) { EACH(2, divs(s.w[2 * k], t.w[2 * k], &l->d[k], &h->d[k])); return *l; }
INL v128 pdivuw(v128 s, v128 t, v128 *l, v128 *h) { EACH(2, divu(s.w[2 * k], t.w[2 * k], &l->d[k], &h->d[k])); return *l; }
INL v128 pdivbw(v128 s, v128 t, v128 *l, v128 *h) {
    EACH(4, u64 q; u64 r; divs(s.w[k], (u32)(s32)t.sh[0], &q, &r); l->w[k] = (u32)q; h->w[k] = (u32)(s32)(s16)r);
    return *l;
}

/* ---- VU0 in modo macro ------------------------------------------------------------ */
#define VD(m, k) ((m) & (8 >> (k)))
INL v128 VS_B(float x) { v128 v; EACH(4, v.f[k] = x); return v; }
/* La forma veloce, per il C generato (lanerc/emit.py): registri vf in variabili NEON */
typedef float32x4_t VF;
INL VF RQ_(u8 *m, u32 a) { a &= ~15u; return IN_RAM(a) ? AT_(a128, m, a).q : mem_r128(a).q; }
INL void WQ_(u8 *m, u32 a, VF v) { a &= ~15u; NOTE(a, 16); if (IN_RAM(a)) AT_(a128, m, a).q = v; else { v128 t; t.q = v; mem_w128(a, t); } }
INL v128 VTOQ(VF v) { v128 t; t.q = v; return t; }
#define QTOV(x) ((x).q)
#define VLANE(v, k) vgetq_lane_f32(v, k)
#ifdef __aarch64__
#define VDUP(v, k) vdupq_laneq_f32(v, k)
#define VMULK(a, v, k) vmulq_laneq_f32(a, v, k)
#define VMLA(c, a, b) vaddq_f32(c, vmulq_f32(a, b))                    /* qui vmla sarebbe fusa: servono due arrotondamenti */
#define VMLS(c, a, b) vsubq_f32(c, vmulq_f32(a, b))
#define VMLAK(c, a, v, k) vaddq_f32(c, VMULK(a, v, k))
#define VMLSK(c, a, v, k) vsubq_f32(c, VMULK(a, v, k))
#else
#define VHALF(v, k) ((k) < 2 ? vget_low_f32(v) : vget_high_f32(v))
#define VDUP(v, k) vdupq_lane_f32(VHALF(v, k), (k) & 1)
#define VMULK(a, v, k) vmulq_lane_f32(a, VHALF(v, k), (k) & 1)
#define VMLA(c, a, b) vmlaq_f32(c, a, b)
#define VMLS(c, a, b) vmlsq_f32(c, a, b)
#define VMLAK(c, a, v, k) vmlaq_lane_f32(c, a, VHALF(v, k), (k) & 1)
#define VMLSK(c, a, v, k) vmlsq_lane_f32(c, a, VHALF(v, k), (k) & 1)
#endif
INL VF VMASK(int m, VF a, VF old) {
    if (m == 14) return vsetq_lane_f32(vgetq_lane_f32(old, 3), a, 3);
    if (m == 1) return vsetq_lane_f32(vgetq_lane_f32(a, 3), old, 3);
    if (m == 8) return vsetq_lane_f32(vgetq_lane_f32(a, 0), old, 0);
    if (m == 4) return vsetq_lane_f32(vgetq_lane_f32(a, 1), old, 1);
    if (m == 2) return vsetq_lane_f32(vgetq_lane_f32(a, 2), old, 2);
    if (m == 12) return vcombine_f32(vget_low_f32(a), vget_high_f32(old));
    const u32 k[4] = { m & 8 ? ~0u : 0, m & 4 ? ~0u : 0, m & 2 ? ~0u : 0, m & 1 ? ~0u : 0 };
    return vbslq_f32(vld1q_u32(k), a, old);
}
/* (a.y*b.z, a.z*b.x, a.x*b.y) */
INL VF VOPM(VF a, VF b) {
    VF y = vextq_f32(a, a, 1), z = vextq_f32(b, b, 2);
    y = vsetq_lane_f32(vgetq_lane_f32(a, 0), y, 2);
    z = vcombine_f32(vset_lane_f32(vgetq_lane_f32(b, 0), vget_low_f32(z), 1), vdup_n_f32(vgetq_lane_f32(b, 1)));
    return vmulq_f32(y, z);
}
INL int32x4_t VORD(VF a) { int32x4_t v = vreinterpretq_s32_f32(a); return vbslq_s32(vcltq_s32(v, vdupq_n_s32(0)), vsubq_s32(vdupq_n_s32((s32)0x80000000), v), v); }
INL VF VMAXQ(VF a, VF b) { return vbslq_f32(vcgeq_s32(VORD(a), VORD(b)), a, b); }
INL VF VMINQ(VF a, VF b) { return vbslq_f32(vcleq_s32(VORD(a), VORD(b)), a, b); }
#define VS_V(c, n) ((c)->vf[n])
INL void vf_set(Ctx *c, int n, v128 v) { if (n) c->vf[n] = v; }
#define VUOP(name, e) INL void vu0_##name(Ctx *c, int m, v128 *d, v128 s, v128 t) { v128 *A = &c->vacc; (void)A; EACH(4, if (VD(m, k)) d->f[k] = e); }
VUOP(add, s.f[k] + t.f[k])
VUOP(sub, s.f[k] - t.f[k])
VUOP(mul, s.f[k] * t.f[k])
VUOP(madd, A->f[k] + s.f[k] * t.f[k])
VUOP(msub, A->f[k] - s.f[k] * t.f[k])
VUOP(max, ps2_max(s.f[k], t.f[k]))
VUOP(mini, ps2_min(s.f[k], t.f[k]))
#define VUUN(name, e) INL void vu0_##name(Ctx *c, int m, int ft, int fs) { if (!ft) return; v128 s = c->vf[fs]; v128 *d = &c->vf[ft]; EACH(4, if (VD(m, k)) { e; }); }
VUUN(move, d->w[k] = s.w[k])
VUUN(mr32, d->w[k] = s.w[(k + 1) & 3])
VUUN(abs, d->w[k] = s.w[k] & 0x7fffffffu)
VUUN(itof0, d->f[k] = (float)s.sw[k])
VUUN(itof4, d->f[k] = (float)s.sw[k] * (1.0f / 16))
VUUN(itof12, d->f[k] = (float)s.sw[k] * (1.0f / 4096))
VUUN(itof15, d->f[k] = (float)s.sw[k] * (1.0f / 32768))
VUUN(ftoi0, d->sw[k] = ps2_ftoi(s.f[k]))
VUUN(ftoi4, d->sw[k] = ps2_ftoi(s.f[k] * 16))
VUUN(ftoi12, d->sw[k] = ps2_ftoi(s.f[k] * 4096))
VUUN(ftoi15, d->sw[k] = ps2_ftoi(s.f[k] * 32768))
INL void vu0_mfir(Ctx *c, int m, int ft, int is) { if (ft) EACH(4, if (VD(m, k)) c->vf[ft].sw[k] = (s16)c->vi[is]); }
INL void vu0_opmula(Ctx *c, int fs, int ft) {
    v128 s = c->vf[fs], t = c->vf[ft];
    c->vacc.f[0] = s.f[1] * t.f[2]; c->vacc.f[1] = s.f[2] * t.f[0]; c->vacc.f[2] = s.f[0] * t.f[1];
}
INL void vu0_opmsub(Ctx *c, int fd, int fs, int ft) {
    v128 s = c->vf[fs], t = c->vf[ft];
    float x = c->vacc.f[0] - s.f[1] * t.f[2], y = c->vacc.f[1] - s.f[2] * t.f[0], z = c->vacc.f[2] - s.f[0] * t.f[1];
    if (fd) { c->vf[fd].f[0] = x; c->vf[fd].f[1] = y; c->vf[fd].f[2] = z; }
}
INL void vu0_div(Ctx *c, int fs, int fsf, int ft, int ftf) { c->q = ps2_div(c->vf[fs].f[fsf], c->vf[ft].f[ftf]); }
INL void vu0_sqrt(Ctx *c, int ft, int ftf) { c->q = ps2_sqrt(c->vf[ft].f[ftf]); }
INL void vu0_rsqrt(Ctx *c, int fs, int fsf, int ft, int ftf) { c->q = ps2_rsqrt(c->vf[fs].f[fsf], c->vf[ft].f[ftf]); }
extern v128 g_vu0_mem[256];
#define VU0M(a) g_vu0_mem[(a) & 255]
INL void vu0_lqi(Ctx *c, int m, int ft, int is) { v128 s = VU0M(c->vi[is]); if (ft) EACH(4, if (VD(m, k)) c->vf[ft].w[k] = s.w[k]); if (is) c->vi[is]++; }
INL void vu0_sqi(Ctx *c, int m, int it, int fs) { v128 *d = &VU0M(c->vi[it]); EACH(4, if (VD(m, k)) d->w[k] = c->vf[fs].w[k]); if (it) c->vi[it]++; }
INL void vu0_lqd(Ctx *c, int m, int ft, int is) { if (is) c->vi[is]--; v128 s = VU0M(c->vi[is]); if (ft) EACH(4, if (VD(m, k)) c->vf[ft].w[k] = s.w[k]); }
INL void vu0_sqd(Ctx *c, int m, int it, int fs) { if (it) c->vi[it]--; v128 *d = &VU0M(c->vi[it]); EACH(4, if (VD(m, k)) d->w[k] = c->vf[fs].w[k]); }
INL void vu0_ilwr(Ctx *c, int m, int it, int is) { v128 s = VU0M(c->vi[is]); EACH(4, if (VD(m, k) && it) c->vi[it] = (u16)s.w[k]); }
INL void vu0_iswr(Ctx *c, int m, int it, int is) { EACH(4, if (VD(m, k)) VU0M(c->vi[is]).w[k] = c->vi[it]); }
INL void vu0_clip(Ctx *c, int fs, int ft) {
    float w = fabsf(c->vf[ft].f[3]);
    u32 r = 0;
    for (int k = 0; k < 3; k++) r |= (u32)(c->vf[fs].f[k] > w) << (2 * k) | (u32)(c->vf[fs].f[k] < -w) << (2 * k + 1);
    c->clip = (c->clip << 6 | r) & 0xffffff;
}
u32 vu0_cfc(Ctx *c, int n);
void vu0_ctc(Ctx *c, int n, u32 v);
void vu0_callms(Ctx *c, u32 addr);

/* ---- sistema ------------------------------------------------------------------------ */
void guest_syscall(Ctx *c, u32 pc);
void guest_call(Ctx *c, u32 addr);
void guest_break(Ctx *c, u32 pc);
void guest_bad_jump(Ctx *c, u32 addr);
void guest_stop(Ctx *c, u32 pc);
void guest_irq(void);
u32 cop0_read(Ctx *c, int n);
void cop0_write(Ctx *c, int n, u32 v);
void cop0_ie(Ctx *c, int on);
int cop0_dma_cond(Ctx *c);
/* -DGUEST_PROF: ogni funzione segna il suo indirizzo mentre gira; sulla Vita un thread lo campiona (vita/host_vita.c). */
#ifdef GUEST_PROF
extern volatile u32 g_prof;
INL void prof_out(u32 *was) { g_prof = *was; }
#define PROF(a) u32 __attribute__((cleanup(prof_out))) prof_was = g_prof; g_prof = (a);
#elif defined(GUEST_EDGES)                                          /* chi chiama chi e quante volte: per mettere vicine le funzioni calde (tools/ordine.py) */
extern u32 g_prof; void prof_edge(u32 from, u32 to);
INL void prof_out(u32 *was) { g_prof = *was; }
#define PROF(a) u32 __attribute__((cleanup(prof_out))) prof_was = g_prof; prof_edge(prof_was, a); g_prof = (a);
#elif defined(GUEST_SEEN)                                           /* sul Mac: quali funzioni girano e, per quelle in GUARDA=, argomenti e risultato (host_posix.c) */
typedef struct { struct Ctx *c; u32 at; } GuestSeen;
int guest_seen(struct Ctx *c, u32 at); void guest_left(GuestSeen *s);
#define PROF(a) GuestSeen __attribute__((cleanup(guest_left))) seen = { c, guest_seen(c, a) ? (a) : 0 };
#else
#define PROF(a)
#endif
/* Punto sicuro: a ogni salto all'indietro il gioco può essere interrotto. Lo stato vive
 * in variabili locali e il gestore usa un contesto suo, quindi non c'è nulla da salvare. */
#define SAFEPOINT() do { if (UNLIKELY(IRQ_FLAG(RAMB))) guest_irq(); } while (0)
