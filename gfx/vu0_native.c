/* vu0_native.c: i due programmi di collisione della VU0, riscritti dal loro significato.
 *   sfera:    una sfera (centro vf8, raggio vf27) contro una striscia di triangoli; punti e normali di contatto da 0xdc
 *   segmento: il segmento vf8-vf9 contro la striscia; il contatto più vicino in vf30 e vf31
 * vf1-4 è la matrice, la striscia sta in memoria da 0: xyz e, in w, i bit di ogni vertice. vi7 conta i contatti.
 *
 * Gli originali fanno tutto il conto per ogni triangolo, con cinque CLIP: sul Cortex-A9 ognuno ferma il processore
 * finché la NEON non ha finito. Qui si trasformano e si scartano quattro triangoli per volta, i verdetti passano dalla
 * memoria e solo chi resta rifà i conti dell'originale, nello stesso ordine: i risultati sono uguali al bit. */
#include "vu_neon.h"

enum { TRI = 0x40, FLIP = 0x100, MORE = 0x80, EDGES = 0x3f, OUT = 0xdc, MAX_HITS = 18, MAX_VERTS = 256 };
typedef struct { VF x, y, z; } V3;
static float X[MAX_VERTS + 8] __attribute__((aligned(16))), Y[MAX_VERTS + 8] __attribute__((aligned(16))), Z[MAX_VERTS + 8] __attribute__((aligned(16)));
static u32 W[MAX_VERTS + 8] __attribute__((aligned(16)));
static u8 keep[MAX_VERTS + 16] __attribute__((aligned(16)));

INL V3 sub3(V3 a, V3 b) { return (V3){ vsubq_f32(a.x, b.x), vsubq_f32(a.y, b.y), vsubq_f32(a.z, b.z) }; }
INL V3 cross3(V3 a, V3 b) { return (V3){ MLS(vmulq_f32(a.y, b.z), b.y, a.z), MLS(vmulq_f32(a.z, b.x), b.z, a.x), MLS(vmulq_f32(a.x, b.y), b.x, a.y) }; }
INL VF dot3(V3 a, V3 b) { return MLA(MLA(vmulq_f32(a.x, b.x), a.y, b.y), a.z, b.z); }
INL V3 pick3(uint32x4_t m, V3 a, V3 b) { return (V3){ vbslq_f32(m, a.x, b.x), vbslq_f32(m, a.y, b.y), vbslq_f32(m, a.z, b.z) }; }
INL V3 all3(VF v) { return (V3){ DUP(v, 0), DUP(v, 1), DUP(v, 2) }; }
INL V3 at3(int k) { return (V3){ vld1q_f32(X + k), vld1q_f32(Y + k), vld1q_f32(Z + k) }; }
INL VF flip(VF v, uint32x4_t s) { return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), s)); }
INL VF cross(VF a, VF b) { return vsubq_f32(vmulq_f32(ROT1(a), ROT2(b)), vmulq_f32(ROT1(b), ROT2(a))); }
/* somma di x, y e z nella prima corsia, nell'ordine dell'originale */
INL VF sum(VF v) { return vaddq_f32(vaddq_f32(v, DUP(v, 1)), DUP(v, 2)); }
INL VF point(int k) { VF v = vdupq_n_f32(X[k]); v = vld1q_lane_f32(Y + k, v, 1); return vld1q_lane_f32(Z + k, v, 2); }
INL VF with_w(VF v, u32 w) { return vreinterpretq_f32_u32(vsetq_lane_u32(w, vreinterpretq_u32_f32(v), 3)); }

/* Vertici della striscia, 0 se è da lasciare al programma ricompilato. */
static u32 transform(const v128 *vf, const v128 *m, u32 limit) {
    u32 n = 0, any = 0;
    if ((m[0].w[3] | m[1].w[3]) & TRI) return 0;             /* chiuderebbe un triangolo con i vertici della chiamata prima */
    do { any |= m[n].w[3]; } while (m[n++].w[3] & MORE && n < limit);
    if (n >= limit) return 0;
    if (!(any & TRI)) return 2;
    const VF a = LD(vf[1]), b = LD(vf[2]), c = LD(vf[3]), t = vaddq_f32(LD(vf[4]), VZERO);
    const VF tx = DUP(t, 0), ty = DUP(t, 1), tz = DUP(t, 2);
    for (u32 k = 0; k < n; k += 4) {
        float32x4x4_t v = vld4q_f32(m[k].f);
        vst1q_f32(X + k, MLAL(MLAL(MLAL(tx, v.val[0], a, 0), v.val[1], b, 0), v.val[2], c, 0));
        vst1q_f32(Y + k, MLAL(MLAL(MLAL(ty, v.val[0], a, 1), v.val[1], b, 1), v.val[2], c, 1));
        vst1q_f32(Z + k, MLAL(MLAL(MLAL(tz, v.val[0], a, 2), v.val[1], b, 2), v.val[2], c, 2));
        vst1q_u32(W + k, vreinterpretq_u32_f32(v.val[3]));
    }
    return n;
}
INL void verdict(int k, uint32x4_t yes) {                    /* un byte a triangolo */
    uint16x4_t h = vmovn_u32(yes);
    vst1_lane_u32((u32 *)(void *)(keep + k), vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h, h))), 0);
}

/* ---- sfera ---- */
typedef struct { VF centre, before, radius; v128 *out; int hits; } Ball;
static void ball_cull(const Ball *s, u32 n) {
    const V3 c = all3(s->centre), p = all3(s->before);
    const VF zero = VZERO, rr = vmulq_f32(vmulq_f32(DUP(s->radius, 3), DUP(s->radius, 3)), vdupq_n_f32(1.001f)), tiny = vdupq_n_f32(1e-30f), below = vdupq_n_f32(-1e-20f);
    for (u32 k = 2; k < n; k += 4) {
        V3 v5 = at3((int)k - 2), v6 = at3((int)k - 1), v7 = at3((int)k);
        uint32x4_t w = vld1q_u32(W + k), rev = vtstq_u32(w, vdupq_n_u32(FLIP)), sg = vshlq_n_u32(vandq_u32(w, vdupq_n_u32(FLIP)), 23);
        V3 e1 = sub3(v6, v5), e2 = sub3(v7, v6), e3 = sub3(v5, v7), q = cross3(e1, e2);
        q.x = flip(q.x, sg); q.y = flip(q.y, sg); q.z = flip(q.z, sg);
        VF d = dot3(sub3(c, v5), q), d0 = dot3(sub3(p, v5), q), nn = dot3(q, q);
        /* fuori da un lato: il prodotto cambia segno due volte coi lati rovesciati, cambia solo il vertice di partenza */
        VF o1 = dot3(sub3(c, pick3(rev, v6, v5)), cross3(e1, q)), o2 = dot3(sub3(c, pick3(rev, v7, v6)), cross3(e2, q)), o3 = dot3(sub3(c, pick3(rev, v5, v7)), cross3(e3, q));
        o1 = flip(o1, sg); o2 = flip(o2, sg); o3 = flip(o3, sg);
        uint32x4_t outside = vorrq_u32(vorrq_u32(vcgtq_f32(o1, zero), vcgtq_f32(o2, zero)), vcgtq_f32(o3, zero));
        uint32x4_t far = vandq_u32(vcgtq_f32(d, zero), vcgtq_f32(vmulq_f32(d, d), MLA(tiny, rr, nn)));
        uint32x4_t behind = vandq_u32(vcltq_f32(d, below), vcltq_f32(d0, zero));
        uint32x4_t no_edge = vorrq_u32(vcleq_f32(d, zero), vceqq_u32(vandq_u32(w, vdupq_n_u32(EDGES)), vdupq_n_u32(0)));
        uint32x4_t no = vorrq_u32(vorrq_u32(far, behind), vandq_u32(outside, no_edge));
        verdict((int)k, vbicq_u32(vtstq_u32(w, vdupq_n_u32(TRI)), no));
    }
}
static void ball_hit(Ball *s, VF normal, u32 w, VF dist) {
    const VF at = vaddq_f32(s->centre, VZERO), r = DUP(s->radius, 0);
    ST(s->out[0], with_w(MLSL(at, normal, s->radius, 0), w));
    ST(s->out[1], SETL(normal, vsubq_f32(r, DUP(dist, 0)), 3));
    s->out += 2; s->hits++;
}
/* La sfera contro un lato visto da fuori: conta il punto più vicino sul lato. */
static int ball_edge(Ball *s, VF e, VF from, u32 w, float dist) {
    const float eps = I2F(0x38d1b717u);
    VF to = vsubq_f32(s->centre, from), len = sum(vmulq_f32(e, e)), t = sum(vmulq_f32(to, e));
    float l = LANE(len, 0), tt = LANE(t, 0);
    if (!(l > eps) || !(dist > eps) || tt > l || tt < 0.0f) return 0;
    float q = ps2_rsqrt(1.0f, l);
    t = vmulq_n_f32(t, q);
    VF n = MLSL(to, vmulq_n_f32(e, q), t, 0), dd = sum(vmulq_f32(n, n));
    float d = LANE(dd, 0), r = LANE(vmulq_f32(s->radius, s->radius), 3);
    if (d > r || !(d > eps)) return 0;
    q = ps2_rsqrt(1.0f, d);
    float32x4_t f = vaddq_f32(vcvtq_f32_s32(vdupq_n_s32((s32)w)), vdupq_n_f32(512.0f));
    ball_hit(s, vmulq_n_f32(n, q), vgetq_lane_u32(vreinterpretq_u32_s32(vcvtq_s32_f32(f)), 0), vmulq_n_f32(dd, q));
    return 1;
}
static void ball_exact(Ball *s, int k) {
    const u32 w = W[k];
    const int rev = (w & FLIP) != 0;
    VF v5 = point(k - 2), v6 = point(k - 1), v7 = point(k), c = s->centre, e1, e2, e3, n;
    if (rev) { e1 = vsubq_f32(v5, v6); e2 = vsubq_f32(v6, v7); e3 = vsubq_f32(v7, v5); n = cross(e2, e1); }
    else { e1 = vsubq_f32(v6, v5); e2 = vsubq_f32(v7, v6); e3 = vsubq_f32(v5, v7); n = cross(e1, e2); }
    const VF s1 = rev ? v6 : v5, s2 = rev ? v7 : v6, s3 = rev ? v5 : v7;
    VF d = sum(vmulq_f32(vsubq_f32(c, v5), n)), d0 = sum(vmulq_f32(vsubq_f32(s->before, v5), n));
    VF o1 = sum(vmulq_f32(vsubq_f32(c, s1), cross(e1, n))), o2 = sum(vmulq_f32(vsubq_f32(c, s2), cross(e2, n))), o3 = sum(vmulq_f32(vsubq_f32(c, s3), cross(e3, n)));
    float q = ps2_rsqrt(1.0f, LANE(sum(vmulq_f32(n, n)), 0));
    int front = !(F2U(d, 0) >> 31);
    d = vmulq_n_f32(d, q);
    float dist = LANE(d, 0), r = LANE(s->radius, 3);
    if (dist > fabsf(r)) return;
    int out = LANE(o1, 0) > 0.0f || LANE(o2, 0) > 0.0f || LANE(o3, 0) > 0.0f || LANE(VMAX(d0, d), 0) < 0.0f;
    if (!out) { ball_hit(s, vmulq_n_f32(n, q), w, d); return; }
    /* bit pari: il lato conta sempre; dispari: solo dalla faccia davanti */
    if ((w & 2 || (front && w & 1)) && ball_edge(s, e1, s1, w, dist)) return;
    if ((w & 8 || (front && w & 4)) && ball_edge(s, e2, s2, w, dist)) return;
    if (w & 0x20 || (front && w & 0x10)) ball_edge(s, e3, s3, w, dist);
}

/* ---- segmento ---- */
static void ray_cull(VF from, VF to, u32 n) {
    const V3 c = all3(from), p = all3(to);
    for (u32 k = 2; k < n; k += 4) {
        V3 v5 = at3((int)k - 2), v6 = at3((int)k - 1), v7 = at3((int)k);
        uint32x4_t w = vld1q_u32(W + k), rev = vtstq_u32(w, vdupq_n_u32(FLIP)), sg = vshlq_n_u32(vandq_u32(w, vdupq_n_u32(FLIP)), 23);
        V3 a = sub3(v6, v5), q;
        a.x = flip(a.x, sg); a.y = flip(a.y, sg); a.z = flip(a.z, sg);
        q = cross3(a, sub3(v7, pick3(rev, v5, v6)));
        VF d = dot3(sub3(c, v5), q), e = dot3(sub3(p, v5), q);
        verdict((int)k, vbicq_u32(vtstq_u32(w, vdupq_n_u32(TRI)), vcgtq_f32(vmulq_f32(d, e), VZERO)));       /* tutto da una parte */
    }
}
static int ray_exact(VF from, VF to, int k, float *best, VF *at, VF *normal) {
    const u32 w = W[k];
    const int rev = (w & FLIP) != 0;
    VF v5 = point(k - 2), v6 = point(k - 1), v7 = point(k), dir = vsubq_f32(to, from), e1, e2, e3;
    if (rev) { e1 = vsubq_f32(v5, v6); e2 = vsubq_f32(v7, v5); e3 = vsubq_f32(v6, v7); }
    else { e1 = vsubq_f32(v6, v5); e2 = vsubq_f32(v7, v6); e3 = vsubq_f32(v5, v7); }
    VF f5 = vsubq_f32(from, v5), n = cross(e1, e2);
    VF d = sum(vmulq_f32(f5, n)), e = sum(vmulq_f32(vsubq_f32(to, v5), n));
    if (LANE(vmulq_f32(d, e), 0) > 0.0f) return 0;
    float o1 = LANE(sum(vmulq_f32(dir, cross(e1, f5))), 0), o2 = LANE(sum(vmulq_f32(dir, cross(e2, vsubq_f32(from, rev ? v7 : v6)))), 0);
    float o3 = LANE(sum(vmulq_f32(dir, cross(e3, vsubq_f32(from, rev ? v6 : v7)))), 0);
    if (F2U(d, 0) >> 31 ? o1 < 0.0f || o2 < 0.0f || o3 < 0.0f : o1 > 0.0f || o2 > 0.0f || o3 > 0.0f) return 0;
    float t = ps2_div(LANE(d, 0), LANE(vsubq_f32(d, e), 0));
    int farther = (int)(F2U(vsubq_f32(vdupq_n_f32(*best), vdupq_n_f32(t)), 0) >> 31);
    *best = LANE(VMIN(vdupq_n_f32(*best), vaddq_f32(VZERO, vdupq_n_f32(t))), 0);
    if (farther) return 0;
    *at = with_w(MLAN(vaddq_f32(from, VZERO), dir, t), w);
    *normal = SETL(vmulq_n_f32(n, ps2_rsqrt(1.0f, LANE(sum(vmulq_f32(n, n)), 0))), vaddq_f32(VZERO, vdupq_n_f32(t)), 3);
    return 1;
}

/* 1 se eseguito qui: aggiorna solo ciò che il gioco legge (vi7, i contatti da 0xdc, oppure vf30 e vf31). */
int vu0_native(v128 *vf, u16 *vi, v128 *mem, const VuImage *m) {
    int ball = m->hash == 0x0d76fe80u;
    if (!ball && m->hash != 0x5279b00au) return 0;
    u32 n = transform(vf, mem, ball ? OUT : MAX_VERTS - 4);
    if (!n) return 0;
    const VF from = LD(vf[8]), to = LD(vf[9]);
    vi[7] = 0;
    if (n < 3) return 1;
    if (ball) {
        Ball s = { from, to, LD(vf[27]), mem + OUT, 0 };
        ball_cull(&s, n);
        for (u32 k = 2; k < n && s.hits < MAX_HITS; k++) if (keep[k]) ball_exact(&s, (int)k);
        vi[7] = (u16)s.hits;
    } else {
        float best = 1e6f;
        VF at = VZERO, normal = VZERO;
        ray_cull(from, to, n);
        for (u32 k = 2; k < n; k++) if (keep[k]) vi[7] |= (u16)ray_exact(from, to, (int)k, &best, &at, &normal);
        if (vi[7]) { ST(vf[30], at); ST(vf[31], normal); }
    }
    return 1;
}
