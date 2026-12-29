/* vu_zatch.c: il microprogramma della VU1 di Zatch riscritto dal suo significato (l'originale è gen/vu_A.c).
 *
 * Un lotto: M[top] il tag GIF (nel campo w il verso della prima faccia, +1 o -1), poi n vertici. Costanti da 0x100:
 *   100-103 matrice fino ai pixel del GS, 104 nebbia (pendenza, minimo, inizio), 105 colore, 106.x spessore del contorno,
 *   108-10a colori delle luci, 10b ambiente, 10c-10e direzioni, 110.xy scorrimento della texture.
 *   rigido, 4 quadword:  -, ST, colore, posizione
 *   scheletro, 6:        normale, ST, colore, posizione, indirizzi di quattro matrici, quattro pesi
 * Avvii: 5e e 9c rigido; b5 e 1b9 scheletro. vi11 toglie le facce girate; con vi8 = 0 (disegno a
 * fumetto) il colore è la luce, non quello del vertice, e segue la sagoma nera gonfiata lungo le normali, con le facce rovesciate.
 *
 * Quattro vertici alla volta, per componenti, e il pacchetto va dritto nella coda del GS: la memoria della VU non si riscrive, perché
 * nessuno la rilegge (vubench.c confronta tutti i pacchetti). Di quattro ossa quasi sempre ne pesa una sola: le altre si saltano. */
#include "vu_neon.h"
#include "gfx.h"

typedef struct { VF x, y, z, w; } V4;
/* I vertici possono stare nel pacchetto, allineato solo a 4. */
typedef union { float f[4]; u32 w[4]; } __attribute__((packed, aligned(4), may_alias)) Q;
#define FETCH(p, qw) do { if (g_ahead) for (u32 a_ = 0; a_ < (qw) * 16u; a_ += 32) __builtin_prefetch((const u8 *)(p) + 256 + a_); } while (0)
typedef struct { VF x, y; uint32x4_t out; } Tail;                       /* il gruppo prima: la striscia guarda due vertici indietro */

INL V4 turn(VF a, VF b, VF c, VF d) {
    const float32x4x2_t p = vtrnq_f32(a, b), q = vtrnq_f32(c, d);
    return (V4){ vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0])), vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1])),
                 vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0])), vcombine_f32(vget_high_f32(p.val[1]), vget_high_f32(q.val[1])) };
}
/* 1/w. Con esponente zero la VU dà il numero più grande, col segno. */
INL VF inv(VF w) {
#if defined __aarch64__ && !defined STIMA
    VF r = vdivq_f32(vdupq_n_f32(1), w);
#else
    VF r = vrecpeq_f32(w);                                              /* due passi di Newton: l'ultimo bit può differire, molto sotto il sedicesimo di pixel */
    r = vmulq_f32(r, vrecpsq_f32(w, r));
    r = vmulq_f32(r, vrecpsq_f32(w, r));
#endif
    const uint32x4_t b = vreinterpretq_u32_f32(w), big = vorrq_u32(vandq_u32(b, vdupq_n_u32(0x80000000u)), vdupq_n_u32(0x7f7fffffu));
    return vbslq_f32(vtstq_u32(b, vdupq_n_u32(0x7f800000u)), r, vreinterpretq_f32_u32(big));
}
/* Dalla posizione alla terza quadword (x, y, z in 28.4; nebbia e bit che non fa disegnare). */
typedef struct { uint32x4_t x, y, z, f, skip; VF w; } Raw;               /* interi come nella terza quadword; w prima della divisione */
INL VF project_raw(const V4 p, const VF *m, VF fog, float32x2_t sign, int cull, Tail *t, Raw *out) {
#define ROW(k) MLAL(MLAL(MLAL(MULK(p.x, m[0], k), p.y, m[1], k), p.z, m[2], k), p.w, m[3], k)
    const VF w = ROW(3), q = inv(w);
    const VF x = vmulq_f32(ROW(0), q), y = vmulq_f32(ROW(1), q), z = vmulq_f32(ROW(2), q);
#undef ROW
    const VF c2 = vdupq_n_f32(2048.0f), c255 = vdupq_n_f32(255.0f);
    const VF side = vdupq_n_f32(2047.0f), deep = vdupq_n_f32(32752.0f);          /* il programma allarga z di 1/16 e confronta tutto con 2047 */
    uint32x4_t o = vorrq_u32(vorrq_u32(vcagtq_f32(vsubq_f32(c2, x), side), vcagtq_f32(vsubq_f32(c2, y), side)), vcagtq_f32(vsubq_f32(vdupq_n_f32(65536.0f), z), deep));
    uint32x4_t skip = vorrq_u32(vorrq_u32(o, vextq_u32(t->out, o, 3)), vextq_u32(t->out, o, 2));
    if (cull) {
        const VF x1 = vextq_f32(t->x, x, 3), x2 = vextq_f32(t->x, x, 2), y1 = vextq_f32(t->y, y, 3), y2 = vextq_f32(t->y, y, 2);
        const VF c = MLS(vmulq_f32(vsubq_f32(x1, x2), vsubq_f32(y, y2)), vsubq_f32(x, x2), vsubq_f32(y1, y2));
        skip = vorrq_u32(skip, vcleq_f32(vmulq_f32(c, vcombine_f32(sign, sign)), VZERO));
    }
    t->x = x; t->y = y; t->out = o;
    VF f = vaddq_f32(MULK(vaddq_f32(w, DUP(fog, 2)), fog, 0), c255);
    f = VMAX(VMIN(f, c255), DUP(fog, 1));
#define INT(a) vreinterpretq_u32_s32(FTOI_4(a))
    *out = (Raw){ INT(x), INT(y), INT(z), INT(f), skip, w };
#undef INT
    return q;
}
INL VF project(const V4 p, const VF *m, VF fog, float32x2_t sign, int cull, Tail *t, V4 *out) {
    Raw r;
    const VF q = project_raw(p, m, fog, sign, cull, t, &r);
#define F(a) vreinterpretq_f32_u32(a)
    *out = turn(F(r.x), F(r.y), F(r.z), F(vorrq_u32(r.f, vandq_u32(r.skip, vdupq_n_u32(0x8000)))));
    return q;
}
/* ---- vertici pronti ----
 * Il pacchetto GIF serviva solo a farsi ritradurre: sulla console era metà del tempo del GS (36 ms a immagine). Qui i vertici escono già come li vuole
 * la GPU, con gli stessi conti di mesh_vertices in gs.c: x, y e z passano dagli interi del GS. Al GS resta da togliere il centro (XYOFFSET). */
int g_vu_ready = 1;
typedef struct { u64 skip; uint8x8_t lo, hi; } Sum;
/* c vertici: st le quattro ST (già con lo scorrimento), col i quattro colori interi. */
INL void ready4(PkVertex *o, u32 k, u32 c, const Raw *r, VF q, const V4 st, const VF *col, Sum *a) {
    const uint32x4_t m = vdupq_n_u32(0xffff), z = vminq_u32(vandq_u32(vshrq_n_u32(r->z, 4), vdupq_n_u32(0xffffff)), vdupq_n_u32(Z_MAX));
    const VF e = vdupq_n_f32(1 / 16.0f), one = vdupq_n_f32(1);
    VF u = st.x, v = st.y, w;
    const uint32x4_t same = vceqq_f32(st.z, one);
    if (LIKELY(vget_lane_u64(vreinterpret_u64_u32(vand_u32(vget_low_u32(same), vget_high_u32(same))), 0) == ~0ull)) w = vabsq_f32(r->w);      /* Q = 1/w: il rapporto è ST così com'è */
    else {
        const VF Q = vmulq_f32(st.z, q), i = vbslq_f32(vceqq_f32(Q, VZERO), one, inv(Q));
        u = vmulq_f32(vmulq_f32(u, q), i); v = vmulq_f32(vmulq_f32(v, q), i); w = vabsq_f32(i);
    }
#define N16(j) vmovn_u32(vreinterpretq_u32_f32(col[j]))
    const uint8x8_t c01 = vmovn_u16(vcombine_u16(N16(0), N16(1))), c23 = vmovn_u16(vcombine_u16(N16(2), N16(3)));
#undef N16
    a->lo = vmin_u8(a->lo, vmin_u8(c01, c23)); a->hi = vmax_u8(a->hi, vmax_u8(c01, c23));
    const V4 p = turn(vmulq_f32(vcvtq_f32_u32(vandq_u32(r->x, m)), e), vmulq_f32(vcvtq_f32_u32(vandq_u32(r->y, m)), e), vmulq_f32(vcvtq_f32_u32(z), vdupq_n_f32(1 / (Z_MAX + 1.0f))), w);
    const V4 s = turn(u, v, vmulq_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(r->f, 4), vdupq_n_u32(255))), vdupq_n_f32(1 / 255.0f)), vreinterpretq_f32_u8(vcombine_u8(c01, c23)));
    vst1q_f32(&o[0].x, p.x); vst1q_f32(&o[0].u, s.x);
    if (c > 1) { vst1q_f32(&o[1].x, p.y); vst1q_f32(&o[1].u, s.y); }
    if (c > 2) { vst1q_f32(&o[2].x, p.z); vst1q_f32(&o[2].u, s.z); }
    if (c > 3) { vst1q_f32(&o[3].x, p.w); vst1q_f32(&o[3].u, s.w); }
    static const u32 bit[4] = { 1, 2, 4, 8 };
    const uint32x4_t b = vandq_u32(r->skip, vld1q_u32(bit));
    const uint32x2_t h = vorr_u32(vget_low_u32(b), vget_high_u32(b));
    a->skip |= (u64)(vget_lane_u32(h, 0) | vget_lane_u32(h, 1)) << k;
}
static const Sum none = { 0, { 255, 255, 255, 255, 255, 255, 255, 255 }, { 0 } };
static u32 ready_size(u32 n) { return (u32)sizeof(ReadyMesh) + n * (u32)sizeof(PkVertex); }
static void ready_head(u8 *d, const Q *tag, u32 n, const Sum *a) {
    u8 l[8], h[8];
    vst1_u8(l, a->lo); vst1_u8(h, a->hi);
    const ReadyMesh m = { tag->w[1] >> 15 & 0x7ff, n, a->skip, l[3] < l[7] ? l[3] : l[7], h[3] > h[7] ? h[3] : h[7], { 0, 0 } };
    memcpy(d, &m, sizeof m);
}
static const Tail fresh = { { 0 }, { 0 }, { ~0u, ~0u, ~0u, ~0u } };     /* i primi due vertici non chiudono un triangolo */

/* Dove scrivere q quadword di pacchetti già in fila. Senza coda (prove sul Mac) si passa da qui, un pacchetto per volta. */
static v128 spare[1024];
static v128 *open_(u32 q) { return g_gif_link.open ? (v128 *)(void *)g_gif_link.open(q) : spare; }
static void close_(u32 each, u32 packs) {
    g_gfx.kicks += packs;
    if (g_gif_link.open) g_gif_link.done(); else for (u32 k = 0; k < packs; k++) g_gif_link.kick(spare, k * each, 1023);
}
#define PUT3(o, a, b, c) do { ST((o)[0], a); ST((o)[1], b); ST((o)[2], c); } while (0)

static void rigid(const v128 *M, const Q *in, u32 n, VF tint, VF fog, int cull) {
    const VF m[4] = { LD(M[0x100]), LD(M[0x101]), LD(M[0x102]), LD(M[0x103]) };
    const VF off = vcombine_f32(vld1_f32(M[0x110].f), vdup_n_f32(0));
    const Q *s = in + 1;
    const float g = in->f[3]; const float32x2_t sign = vset_lane_f32(-g, vdup_n_f32(g), 1);
    v128 *const pack = open_(1 + 3 * n), *o = pack + 1;
    Tail t = fresh;
    ST(pack[0], LD(*in));
    tint = vsetq_lane_f32(LANE(tint, 3) * M[0x110].f[3], tint, 3);
    for (u32 k = 0; k < n; k += 4, s += 16) {
        const u32 c = n - k;
        V4 p;
        FETCH(s, 16);
        const Q *const p1 = c > 1 ? s + 7 : s + 3, *const p2 = c > 2 ? s + 11 : p1, *const p3 = c > 3 ? s + 15 : p2;        /* mai oltre l'ultimo vertice */
        const VF q = project(turn(LD(s[3]), LD(*p1), LD(*p2), LD(*p3)), m, fog, sign, cull, &t, &p);
#define ONE(j, half, lane, pos) PUT3(o, vmulq_lane_f32(vaddq_f32(LD(s[4 * (j) + 1]), off), vget_##half##_f32(q), lane), FTOI(vmulq_f32(LD(s[4 * (j) + 2]), tint), 0), pos); o += 3
        ONE(0, low, 0, p.x);
        if (c > 1) { ONE(1, low, 1, p.y); }
        if (c > 2) { ONE(2, high, 0, p.z); }
        if (c > 3) { ONE(3, high, 1, p.w); }
#undef ONE
    }
    close_(1 + 3 * n, 1);
}
static void rigid_ready(const v128 *M, const Q *in, u32 n, VF tint, VF fog, int cull) {
    const VF m[4] = { LD(M[0x100]), LD(M[0x101]), LD(M[0x102]), LD(M[0x103]) };
    const VF off = vcombine_f32(vld1_f32(M[0x110].f), vdup_n_f32(0));
    const Q *s = in + 1;
    const float g = in->f[3]; const float32x2_t sign = vset_lane_f32(-g, vdup_n_f32(g), 1);
    u8 *const d = g_gif_link.ready(ready_size(n)); PkVertex *o = (PkVertex *)(void *)(d + sizeof(ReadyMesh));
    Tail t = fresh; Sum a = none;
    tint = vsetq_lane_f32(LANE(tint, 3) * M[0x110].f[3], tint, 3);
    for (u32 k = 0; k < n; k += 4, s += 16, o += 4) {
        const u32 c = n - k;
        Raw r;
        FETCH(s, 16);
        const Q *const p1 = c > 1 ? s + 4 : s, *const p2 = c > 2 ? s + 8 : p1, *const p3 = c > 3 ? s + 12 : p2;
        const VF q = project_raw(turn(LD(s[3]), LD(p1[3]), LD(p2[3]), LD(p3[3])), m, fog, sign, cull, &t, &r);
#define ST_(p) vaddq_f32(LD((p)[1]), off)
#define COL(p) FTOI(vmulq_f32(LD((p)[2]), tint), 0)
        const VF col[4] = { COL(s), COL(p1), COL(p2), COL(p3) };
        ready4(o, k, c, &r, q, turn(ST_(s), ST_(p1), ST_(p2), ST_(p3)), col, &a);
#undef ST_
#undef COL
    }
    ready_head(d, in, n, &a);
    g_gfx.kicks++; g_gif_link.done();
}
/* Un vertice con le sue ossa; norm: serve anche la normale. */
INL VF by_bone(const v128 *b, VF p) { return MLAL(MLAL(MLAL(MULK(LD(b[0]), p, 0), LD(b[1]), p, 1), LD(b[2]), p, 2), LD(b[3]), p, 3); }
static __attribute__((noinline)) void many_bones(const v128 *M, const Q *s, VF *pos, VF *nor) {
    VF p[4], n[4];
    for (int j = 0; j < 4; j++) {
        const v128 *b = M + (s[4].w[j] & 1023 & ~0u);
        if (!(s[5].w[j] << 1) || b > M + 1020) { p[j] = n[j] = VZERO; continue; }
        const VF w = vdupq_n_f32(s[5].f[j]);
        p[j] = vmulq_f32(by_bone(b, LD(s[3])), w); n[j] = vmulq_f32(by_bone(b, LD(s[0])), w);
    }
    *pos = vaddq_f32(vaddq_f32(p[0], p[1]), vaddq_f32(p[2], p[3])); *nor = vaddq_f32(vaddq_f32(n[0], n[1]), vaddq_f32(n[2], n[3]));
}
static void skinned(const v128 *M, const Q *in, u32 n, int cull, int toon) {
    const VF m[4] = { LD(M[0x100]), LD(M[0x101]), LD(M[0x102]), LD(M[0x103]) };
    const VF fog = LD(M[0x104]), tint = LD(M[0x105]), off = vcombine_f32(vld1_f32(M[0x110].f), vdup_n_f32(0));
    const VF fat = vdupq_n_f32(M[0x106].f[0]), black = vsetq_lane_f32(LANE(tint, 3), VZERO, 3);
    const Q *s = in + 1;
    const float g = in->f[3]; const float32x2_t sign = vset_lane_f32(-g, vdup_n_f32(g), 1), back = vneg_f32(sign);
    const u32 each = 1 + 3 * n, packs = toon ? 2 : 1;
    v128 *const pack = open_(each * packs), *o = pack + 1;
    Tail t = fresh, u = fresh;
    for (u32 k = 0; k < packs; k++) ST(pack[k * each], LD(*in));
    for (u32 k = 0; k < n; k += 4, s += 24) {
        const u32 c = n - k < 4 ? n - k : 4;
        VF pos[4], nor[4]; V4 p;
        FETCH(s, 24);
        for (u32 j = 0; j < c; j++) {
            const Q *v = s + 6 * j; const u32 at = v[4].w[0] & 1023;
            if (v[5].w[0] == 0x3f800000u && !((v[5].w[1] | v[5].w[2] | v[5].w[3]) << 1) && at <= 1020) {
                pos[j] = by_bone(M + at, LD(v[3]));
                if (toon) nor[j] = by_bone(M + at, LD(v[0]));
            } else many_bones(M, v, &pos[j], &nor[j]);
            pos[j] = vsetq_lane_f32(v[3].f[3], pos[j], 3);
        }
        for (u32 j = c; j < 4; j++) { pos[j] = pos[c - 1]; if (toon) nor[j] = nor[c - 1]; }
        const V4 w = turn(pos[0], pos[1], pos[2], pos[3]);
        const VF q = project(w, m, fog, sign, cull, &t, &p);
#ifdef EACH                                                             /* newlib ne ha uno suo */
#undef EACH
#endif
#define EACH(DO) DO(0, low, 0, x); if (c > 1) { DO(1, low, 1, y); } if (c > 2) { DO(2, high, 0, z); } if (c > 3) { DO(3, high, 1, w); }
#define FIRST(j, half, lane, r) PUT3(o + 3 * (j), vmulq_lane_f32(vaddq_f32(LD(s[6 * (j) + 1]), off), vget_##half##_f32(q), lane), FTOI(vmulq_f32(LD(s[6 * (j) + 2]), tint), 0), p.r)
        if (!toon) { EACH(FIRST) }
        else {
            const V4 a = turn(nor[0], nor[1], nor[2], nor[3]);
            const VF d0 = LD(M[0x10c]), d1 = LD(M[0x10d]), d2 = LD(M[0x10e]), c0 = LD(M[0x108]), c1 = LD(M[0x109]), c2 = LD(M[0x10a]), am = LD(M[0x10b]);
            const VF lim = vdupq_n_f32(128.0f);
#define SUM(k) MLAL(MLAL(MULK(a.x, d0, k), a.y, d1, k), a.z, d2, k)
            const VF lx = SUM(0), ly = SUM(1), lz = SUM(2);
#undef SUM
#define SUM(k) FTOI(VMAXP(VMIN(vmulq_f32(vaddq_f32(VMAXP(VMIN(MLAL(MLAL(MULK(lx, c0, k), ly, c1, k), lz, c2, k), lim), VZERO), DUP(am, k)), lim), lim), VZERO), 0)
            const V4 l = turn(SUM(0), SUM(1), SUM(2), vreinterpretq_f32_s32(vdupq_n_s32(128)));
#undef SUM
            const V4 h = { MLA(w.x, a.x, fat), MLA(w.y, a.y, fat), MLA(w.z, a.z, fat), w.w };
            V4 e;
            const VF r = project(h, m, fog, back, 1, &u, &e);
            v128 *const o2 = o + each;
#define SECOND(j, half, lane, r_) PUT3(o + 3 * (j), vmulq_lane_f32(vaddq_f32(LD(s[6 * (j) + 1]), off), vget_##half##_f32(q), lane), l.r_, p.r_)
#define THIRD(j, half, lane, r_) PUT3(o2 + 3 * (j), vmulq_lane_f32(LD(s[6 * (j) + 1]), vget_##half##_f32(r), lane), FTOI(vmulq_f32(LD(s[6 * (j) + 2]), black), 0), e.r_)
            EACH(SECOND) EACH(THIRD)
        }
        o += 12;
    }
    close_(each, packs);
#undef EACH
#undef FIRST
#undef SECOND
#undef THIRD
}
static void skinned_ready(const v128 *M, const Q *in, u32 n, int cull, int toon) {
    const VF m[4] = { LD(M[0x100]), LD(M[0x101]), LD(M[0x102]), LD(M[0x103]) };
    const VF fog = LD(M[0x104]), tint = LD(M[0x105]), off = vcombine_f32(vld1_f32(M[0x110].f), vdup_n_f32(0));
    const VF fat = vdupq_n_f32(M[0x106].f[0]), black = vsetq_lane_f32(LANE(tint, 3), VZERO, 3);
    const Q *s = in + 1;
    const float g = in->f[3]; const float32x2_t sign = vset_lane_f32(-g, vdup_n_f32(g), 1), back = vneg_f32(sign);
    const u32 each = ready_size(n);
    u8 *const d = g_gif_link.ready(toon ? 2 * each : each);
    PkVertex *o = (PkVertex *)(void *)(d + sizeof(ReadyMesh)), *o2 = (PkVertex *)(void *)(d + each + sizeof(ReadyMesh));
    Tail t = fresh, u = fresh; Sum a = none, b = none;
    for (u32 k = 0; k < n; k += 4, s += 24, o += 4, o2 += 4) {
        const u32 c = n - k < 4 ? n - k : 4;
        const Q *p[4];
        VF pos[4], nor[4]; Raw r;
        FETCH(s, 24);
        for (u32 j = 0; j < 4; j++) {
            const Q *v = p[j] = s + 6 * (j < c ? j : c - 1); const u32 at = v[4].w[0] & 1023;
            if (j >= c) { pos[j] = pos[c - 1]; if (toon) nor[j] = nor[c - 1]; continue; }
            if (v[5].w[0] == 0x3f800000u && !((v[5].w[1] | v[5].w[2] | v[5].w[3]) << 1) && at <= 1020) {
                pos[j] = by_bone(M + at, LD(v[3]));
                if (toon) nor[j] = by_bone(M + at, LD(v[0]));
            } else many_bones(M, v, &pos[j], &nor[j]);
            pos[j] = vsetq_lane_f32(v[3].f[3], pos[j], 3);
        }
        const V4 w = turn(pos[0], pos[1], pos[2], pos[3]);
        const VF q = project_raw(w, m, fog, sign, cull, &t, &r);
#define COL(j, by) FTOI(vmulq_f32(LD(p[j][2]), by), 0)
        const V4 st = turn(LD(p[0][1]), LD(p[1][1]), LD(p[2][1]), LD(p[3][1]));
        const V4 moved = { vaddq_f32(st.x, DUP(off, 0)), vaddq_f32(st.y, DUP(off, 1)), st.z, st.w };
        if (!toon) { const VF col[4] = { COL(0, tint), COL(1, tint), COL(2, tint), COL(3, tint) }; ready4(o, k, c, &r, q, moved, col, &a); continue; }
        const V4 e = turn(nor[0], nor[1], nor[2], nor[3]);
        const VF d0 = LD(M[0x10c]), d1 = LD(M[0x10d]), d2 = LD(M[0x10e]), c0 = LD(M[0x108]), c1 = LD(M[0x109]), c2 = LD(M[0x10a]), am = LD(M[0x10b]);
        const VF lim = vdupq_n_f32(128.0f);
#define SUM(k) MLAL(MLAL(MULK(e.x, d0, k), e.y, d1, k), e.z, d2, k)
        const VF lx = SUM(0), ly = SUM(1), lz = SUM(2);
#undef SUM
#define SUM(k) FTOI(VMAXP(VMIN(vmulq_f32(vaddq_f32(VMAXP(VMIN(MLAL(MLAL(MULK(lx, c0, k), ly, c1, k), lz, c2, k), lim), VZERO), DUP(am, k)), lim), lim), VZERO), 0)
        const V4 l = turn(SUM(0), SUM(1), SUM(2), vreinterpretq_f32_s32(vdupq_n_s32(128)));
#undef SUM
        const VF lit[4] = { l.x, l.y, l.z, l.w }, dark[4] = { COL(0, black), COL(1, black), COL(2, black), COL(3, black) };
#undef COL
        ready4(o, k, c, &r, q, moved, lit, &a);
        const V4 h = { MLA(w.x, e.x, fat), MLA(w.y, e.y, fat), MLA(w.z, e.z, fat), w.w };
        const VF q2 = project_raw(h, m, fog, back, 1, &u, &r);
        ready4(o2, k, c, &r, q2, st, dark, &b);
    }
    ready_head(d, in, n, &a);
    if (toon) ready_head(d + each, in, n, &b);
    g_gfx.kicks += toon ? 2 : 1; g_gif_link.done();
}
/* 1 se il lotto è fatto; 0: tocca al microprogramma ricompilato (avvii che caricano le costanti, forme mai viste), che vuole i dati in memoria VU. */
int vu_zatch(Vu *v, u32 pc, const u8 *lent, u32 got) {
    const int skin = pc == 0xb5 || pc == 0x1b9; const u32 each = skin ? 6 : 4;
    if (!skin && pc != 0x5e && pc != 0x9c) return 0;
    const v128 *const M = v->mem; const u32 top = v->top & 1023;
    const Q *const in = lent ? (const Q *)(const void *)lent : (const Q *)(const void *)(M + top);
    const u32 n = in->w[0] & 0x7fff;
    if (!n || n * each > 0x88 || top + 0x89 + 3 * n > 1024 || (in->w[0] >> 15) != 1 || in->w[1] >> 26 != 0xc || in->w[2] != 0x412) return 0;
    if (lent && got < 1 + n * each) return 0;
    if (skin && !(v->vi[8] & 1) && (M[0x107].w[0] & 0xffff) != 0x8000) return 0;      /* tra una passata e l'altra il gioco manda un pacchetto vuoto */
    if (lent && n >= 3 && (in->w[1] >> 14 & 1) && (in->w[1] >> 15 & 0x10f) == 0xc) {      /* un lotto fermo: lo trasforma la GPU */
        const int toon = skin && !(v->vi[8] & 1);
        if (zlot(M, lent, n, skin, toon, v->vi[11] != 0, skin ? &M[0x105] : &v->vf[19], skin ? &M[0x104] : &v->vf[20])) { g_gfx.kicks += toon ? 2 : 1; v->pc = skin ? 0x1b9 : 0x9c; return 1; }
    }
    /* pronti: solo le strisce sfumate con ST che dicono da sé il loro PRIM; le altre dal pacchetto, che gs.c sa leggere in ogni forma */
    const int ready = g_vu_ready && g_gif_link.ready && n >= 3 && (in->w[1] >> 14 & 1) && (in->w[1] >> 15 & 0x10f) == 0xc;
    if (skin) {
        const int toon = !(v->vi[8] & 1);
        (ready ? skinned_ready : skinned)(M, in, n, v->vi[11] != 0, toon); v->pc = 0x1b9;
    } else { (ready ? rigid_ready : rigid)(M, in, n, LD(v->vf[19]), LD(v->vf[20]), v->vi[11] != 0); v->pc = 0x9c; }
    return 1;
}
