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
/* 0x1d3968 e 0x1d32d0: l'angolo in gradi riportato tra -180 e 180, poi in radianti */
INL float degrees(float a) {
    a = a - (float)(s32)((u32)ps2_ftoi(ps2_div(a, 360)) * 360u);
    if (a > 180) a = a - 360;
    if (a < -180) a = a + 360;
    return ps2_div(a * I2F(0x40490fdau), 180);
}
/* Quasi tutti gli oggetti girano degli stessi angoli (zero, quello della camera): il seno e il coseno di un angolo già visto si ripescano. */
typedef struct { u32 key, used; float s, k; } Angle;
INL Angle angle(u8 *const ram, float deg, u32 minus) {
    static Angle seen[2][256];
    const u32 key = F2I(deg); Angle *const a = &seen[minus][(key ^ key >> 9 ^ key >> 17) & 255];
    if (UNLIKELY(a->key != key || !a->used)) { const float r = degrees(deg); turn(ram, minus ? I2F(F2I(r) ^ 0x80000000u) : r, &a->s, &a->k); a->key = key; a->used = 1; }
    return *a;
}
INL M4 times(const M4 *m, const M4 *f) {
    M4 o;
    for (u32 k = 0; k < 4; k++) { const VF v = f->r[k]; VF a = VMULK(m->r[0], v, 0); a = VMLAK(a, m->r[1], v, 1); a = VMLAK(a, m->r[2], v, 2); o.r[k] = VMLAK(a, m->r[3], v, 3); }
    return o;
}
INL M4 load(u8 *const ram, u32 a) { const M4 m = { { RQ(a), RQ(a + 16), RQ(a + 32), RQ(a + 48) } }; return m; }
INL void store(u8 *const ram, u32 a, const M4 *m) { WQ(a, m->r[0]); WQ(a + 16, m->r[1]); WQ(a + 32, m->r[2]); WQ(a + 48, m->r[3]); }
INL M4 about_z(const Angle *a, const M4 *f) { const M4 m = { { v4(a->k, a->s, 0, 0), v4(0 - a->s, a->k, 0, 0), v4(0, 0, 1, 0), v4(0, 0, 0, 1) } }; return times(&m, f); }
INL M4 about_x(const Angle *a, const M4 *f) { const M4 m = { { v4(1, 0, 0, 0), v4(0, a->k, a->s, 0), v4(0, 0 - a->s, a->k, 0), v4(0, 0, 0, 1) } }; return times(&m, f); }
INL M4 about_y(const Angle *a, const M4 *f) { const M4 m = { { v4(a->k, 0, 0 - a->s, 0), v4(0, 1, 0, 0), v4(a->s, 0, a->k, 0), v4(0, 0, 0, 1) } }; return times(&m, f); }
INL void shift(M4 *m, float x, float y, float z) { m->r[3] = VMASK(14, vaddq_f32(m->r[3], v4(x, y, z, 1)), m->r[3]); }
/* 0x1da358: la matrice di un oggetto in 0x70000000. r4 = voce della lista da disegnare, r5 = spostamento, r6 = scala; la camera è a *0x3b99d0. */
void zm_object(Ctx *c) {
    RAM_BASE
    const u32 e = A(0), d = A(1), z = A(2), obj = R32(e), cam = R32(0x3b99d0u), SP = 0x70000000u;
    const Angle rx = angle(ram, RF(e + 0x10), 0), ry = angle(ram, RF(e + 0x14), 1), rz = angle(ram, RF(e + 0x18), 0);
    const float x = RF(e + 4) + RF(d), y = RF(e + 8) + RF(d + 4), h = RF(e + 12) + RF(d + 8);
    const M4 one = { { v4(1, 0, 0, 0), v4(0, 1, 0, 0), v4(0, 0, 1, 0), v4(0, 0, 0, 1) } };
    M4 m;
    if (R32(obj + 0x94)) { m = about_z(&rz, &one); m = about_x(&rx, &m); m = about_y(&ry, &m); store(ram, cam + 0x20, &m); }      /* le sole rotazioni: le luci */
    const M4 size = { { v4(RF(e + 0x1c) * RF(z), 0, 0, 0), v4(0, RF(e + 0x20) * RF(z + 4), 0, 0), v4(0, 0, RF(e + 0x24) * RF(z + 8), 0), v4(0, 0, 0, 1) } };
    m = about_z(&rz, &size); m = about_x(&rx, &m);
    const u32 by = R32(e + 0x30);
    if (!R8(e + 0x34) && !(R32(obj + 0xa0) & 0x10)) m = about_y(&ry, &m);
    else {                                                   /* rivolto alla camera, attorno al suo centro */
        const Angle back = angle(ram, 180, 0), look = angle(ram, RF(cam + 0x14), 1);
        const float px = RF(obj + 0x60), py = RF(obj + 0x64), pz = RF(obj + 0x68);
        if (!by) shift(&m, I2F(F2I(px) ^ 0x80000000u), I2F(F2I(py) ^ 0x80000000u), I2F(F2I(pz) ^ 0x80000000u));
        m = about_y(&back, &m); m = about_y(&look, &m);
        if (!by) shift(&m, px, py, pz);
    }
    shift(&m, x, y, h);
    if (by) { const M4 p = load(ram, by); M4 q = p; q.r[3] = vsetq_lane_f32(1, q.r[3], 3); m = times(&m, &q); }
    { const M4 v = load(ram, cam + 0x60); m = times(&v, &m); }
    store(ram, SP, &m);
    c->r[2].w[0] = SP; c->r[2].w[1] = 0;
}
/* 0x2333ec: memset */
void zm_fill(Ctx *c) {
    RAM_BASE const u32 a = A(0), n = A(2);
    if (LIKELY(a < 0x2000000u && n <= 0x2000000u - a)) memset(ram + a, (int)(A(1) & 255), n);
    else for (u32 k = 0; k < n; k++) W8(a + k, A(1));
    c->r[2].w[0] = a; c->r[2].w[1] = SGN(a);
}
/* 0x1dac00: le ossa di un personaggio. r4 = oggetto, r5 = dove scrivere; ogni animazione ha un fotogramma ogni due (32 byte a osso: quaternione e posto). */
void f_0022c448(Ctx *c); void f_0022c370(Ctx *c); void f_0022c548(Ctx *c);
INL float lib(Ctx *c, void (*f)(Ctx *), float x) { c->f[12] = x; f(c); return c->f[0]; }
#define SINF(x) lib(c, f_0022c448, x)
#define COSF(x) lib(c, f_0022c370, x)
#define ACOSF(x) lib(c, f_0022c548, x)
typedef struct { VF q, p; } Joint;
INL VF loose(u8 *const ram, u32 a) { return vreinterpretq_f32_u8(vld1q_u8(ram + (a & 0x1ffffff))); }      /* i dati sono allineati a 4 o a 8 */
INL VF unit3(VF v) {                                         /* la libreria allunga a 1 le prime tre componenti e lascia stare la quarta */
    VF s = vmulq_f32(v, v); s = vaddq_f32(vaddq_f32(s, VDUP(s, 1)), VDUP(s, 2));
    return VMASK(14, vmulq_f32(v, vdupq_n_f32(ps2_div(1, ps2_sqrt(VLANE(s, 0))))), v);
}
static Joint between(Ctx *c, const Joint *from, const Joint *to, float t) {
    const float pi = I2F(0x40490fdau), near_ = I2F(0x3d4cccccu);
    VF a = unit3(from->q), b = unit3(to->q), d = vmulq_f32(a, b);
    float s0, s1, w;
    d = vaddq_f32(vaddq_f32(d, VDUP(d, 1)), VDUP(d, 2)); w = VLANE(d, 0);
    if (w < 0) { a = vmulq_f32(a, vdupq_n_f32(-1)); w = I2F(F2I(w) ^ 0x80000000u); }
    if (!(near_ < w + 1)) {
        float f[4]; vst1q_f32(f, a);
        s0 = SINF((0.5f - t) * pi);
        b = v4(I2F(F2I(f[1]) ^ 0x80000000u), f[0], I2F(F2I(f[3]) ^ 0x80000000u), f[2]);
        s1 = SINF(t * pi);
    } else if (1 - w < near_) { s0 = 1 - t; s1 = t; }
    else { const float o = ACOSF(w), k = ps2_div(1, SINF(o)); s0 = SINF(o * (1 - t)) * k; s1 = SINF(o * t) * k; }
    const Joint r = { vaddq_f32(vmulq_f32(a, vdupq_n_f32(s0)), vmulq_f32(b, vdupq_n_f32(s1))), vmlaq_f32(vmulq_f32(to->p, vdupq_n_f32(t)), from->p, vdupq_n_f32(1 - t)) };
    return r;
}
/* Da quaternione a rotazione, come fa il gioco: arcocoseno, asse e angolo in gradi, seno e coseno. Le animazioni girano in tondo sugli stessi
 * fotogrammi: chi è già passato si ripesca, riconosciuto dai suoi quattro numeri. */
typedef struct { u32 q[4]; float r[12]; } __attribute__((aligned(64))) Spin;
static __attribute__((noinline)) void spin_new(Ctx *c, const float *q, float *to) {
    const float o = ACOSF(q[3]), o2 = o + o, k = ps2_div(1, SINF(o2 * 0.5f)), pi = I2F(0x40490fdau);
    const float deg = I2F(F2I(ps2_div(o2 * 180, pi)) ^ 0x80000000u), rad = ps2_div(deg * pi, 180);
    const float sn = I2F(F2I(SINF(rad)) ^ 0x80000000u), cs = COSF(rad);
    float v[4]; vst1q_f32(v, unit3(v4(q[0] * k, q[1] * k, q[2] * k, 1)));
    const float x = v[0], y = v[1], z = v[2], xx = x * x, xy = x * y, xz = x * z, yz = y * z, zz = z * z, yy = y * y;      /* 0x1d2dc8: rotazione attorno a un asse */
    const float R[12] = { xx + (1 - xx) * cs, xy - z * sn - xy * cs, xz + y * sn - xz * cs, 0,  xy + z * sn - xy * cs, yy + (1 - yy) * cs, yz - x * sn - yz * cs, 0,
        xz - y * sn - xz * cs, yz + x * sn - yz * cs, zz + (1 - zz) * cs, 0 };
    memcpy(to, R, sizeof R);
}
INL void spin(Ctx *c, VF v, M4 *r) {
    static Spin seen[8192];
    union { float f[4]; u32 u[4]; } q; vst1q_f32(q.f, v);
    u32 h = (q.u[0] ^ q.u[1] * 5 ^ q.u[2] * 25 ^ q.u[3] * 125) * 0x9e3779b1u; Spin *const s = &seen[h >> 19];
    if (UNLIKELY((s->q[0] ^ q.u[0]) | (s->q[1] ^ q.u[1]) | (s->q[2] ^ q.u[2]) | (s->q[3] ^ q.u[3]) || !(q.u[0] | q.u[1] | q.u[2] | q.u[3]))) { spin_new(c, q.f, s->r); memcpy(s->q, q.u, 16); }
    r->r[0] = vld1q_f32(s->r); r->r[1] = vld1q_f32(s->r + 4); r->r[2] = vld1q_f32(s->r + 8);
}
void o_001dac00(Ctx *c);
void zm_pose(Ctx *c) {
    RAM_BASE
    const u32 obj = A(0), bones = (u32)(s32)(s16)R16(obj + 0x90), tracks = R32(obj + 0xac), sp = c->r[29].w[0]; const s32 nt = (s32)R32(obj + 0xb4);
    if (nt != 1) { o_001dac00(c); return; }                   /* più animazioni mescolate: nelle prove non è mai successo, resta l'originale */
    u32 out = (A(1) + 15) & ~15u, bind = R32(obj + 0x94) + 4;
    W32(out, 0x10000000u + (bones << 2)); W32(out + 4, 0); W32(out + 8, 0x11000000u); W32(out + 12, (bones << 2 & 255) << 16 | 0x6c000000u); W32(obj + 0xb0, out); out += 16;
    struct { u32 a, b; float t, mix; } at[16];               /* gli stessi due fotogrammi per tutte le ossa */
    const s32 n = nt > 16 ? 16 : nt;
    for (s32 k = 0; k < n; k++) {
        const u32 e = tracks + (u32)k * 16, h = R32(e), anim = h ? R32(h) : 0; const float when = RF(e + 4); const s32 count = (s16)R16(anim + 6), wide = (s16)R16(anim + 4);
        s32 f = ps2_ftoi(when); at[k].t = when - (float)f;
        if (R32(e + 8)) f = count ? f % count : f; else if (f >= count) f = count - 1;
        const s32 g = count ? (f + 1) % count : f + 1;
        at[k].a = anim + 8 + (u32)(wide * ((s32)((u32)f + ((u32)f >> 31)) >> 1)) * 32; at[k].b = anim + 8 + (u32)(wide * ((s32)((u32)g + ((u32)g >> 31)) >> 1)) * 32;
        at[k].mix = RF(e + 12);
    }
    M4 r = { { v4(0, 0, 0, 0), v4(0, 0, 0, 0), v4(0, 0, 0, 0), v4(0, 0, 0, 1) } }, b = r, m = r;
    Joint now = { v4(0, 0, 0, 0), v4(0, 0, 0, 0) }, last = now;
    for (s32 j = 0; j < (s32)bones; j++, bind += 0x44, out += 64) {
        for (s32 k = 0; k < n; k++) {
            const u32 pa = at[k].a + (u32)j * 32, pb = at[k].b + (u32)j * 32;
            __builtin_prefetch(ram + ((pa + 96) & 0x1ffffff)); if (pb != pa) __builtin_prefetch(ram + ((pb + 96) & 0x1ffffff));
            if (at[k].t <= 0) { now.q = loose(ram, pa); now.p = loose(ram, pa + 16); }
            else if (at[k].t >= 1) { now.q = loose(ram, pb); now.p = loose(ram, pb + 16); }
            else { const Joint x = { loose(ram, pa), loose(ram, pa + 16) }, y = { loose(ram, pb), loose(ram, pb + 16) }; now = between(c, &x, &y, at[k].t); }
            if (k) { if (at[k].mix <= 0) now = last; else if (!(at[k].mix >= 1)) now = between(c, &last, &now, at[k].mix); }
            last = now;
        }
        spin(c, now.q, &r);
        b.r[0] = loose(ram, bind); b.r[1] = loose(ram, bind + 16); b.r[2] = loose(ram, bind + 32); b.r[3] = loose(ram, bind + 48);
        m = times(&r, &b);
        m.r[3] = VMASK(14, vaddq_f32(m.r[3], now.p), m.r[3]);
        store(ram, out, &m);
    }
    if ((s32)bones > 0) { store(ram, 0x70000000u, &m); store(ram, 0x70000040u, &r); store(ram, 0x70000080u, &b); }
    W32(out, 0x60000000u); W32(out + 4, 0); W32(out + 8, 0); W32(out + 12, 0);
    c->r[29].w[0] = sp; c->r[2].w[0] = out + 16; c->r[2].w[1] = 0;
}
