/* vu_native.c: le catene di kernel della VU1 che portano la geometria, riscritte dal loro significato.
 *
 * Una catena è una lista di indirizzi in memoria VU: ogni kernel legge il prossimo da vi1 e ci salta. Quelle dei modelli sono
 *     [BLEND_W1_NORMAL | BLEND_W2_NORMAL | BLEND_W2]                    scheletro
 *     [LIGHT_INFINITE_4 | EXECUTE_SET_COLOR]                            quattro luci direzionali, o un colore solo
 *     TRANS_MVP | TRANS_MV [TRANS_MT_NONPROJECTIVE] TRANS_MP            matrice; MT muove la texture
 *     [CLIP_... CLIP_SHARED]                                            ritaglio, e con _CULLFACE scarto delle facce
 *     VIEWPORT_KICK_END[_ARRAY][_NOCONVERT]                             schermo; ARRAY: più strisce in un lotto
 * Qui restano alla CPU solo lo scheletro e la texture: il resto lo fa lo shader e i triangoli li ritaglia la scheda. I vertici partono
 * com'erano, senza passare dal formato del GS. Una catena riconosciuta a metà va bene lo stesso: ogni kernel lavora sul posto.
 *
 * Il lotto, dall'indirizzo T del buffer doppio (tutto in quadword):
 *     T      x vertici, y strisce
 *     T+1    dove stanno x posizioni, y normali, z colori, w UV (lo scrive chi avvia la catena)
 *     posizioni-16   (ARRAY) il GIFtag di ogni striscia; le strisce sono di fila negli stessi vettori
 * e le costanti: 0 vista, 4 vista per proiezione, 0xc proiezione, 0x10 texture, 0x18 GIFtag del lotto intero, 0x1b colore fisso, 0x2b e 0x2c
 * scala e origine dello schermo, 0x4a dove stanno x pesi, y indici (dal buffer), z luci, w matrici delle ossa (assoluti).
 * Luci: 0-2 direzioni (una colonna per luce), 6-9 colori, 14 ambiente; l'alfa è quella del primo colore.
 * Il ritaglio del gioco è sei volte lo schermo (la guardia del GS): quello vero lo fa la forbice. */
#include "vu_neon.h"
#include "gfx.h"
#include "lots.h"

HwSink g_hw_sink;
int g_hw_off;
struct ChainStats g_chains;
/* Triangoli tutti girati come il primo della loro striscia. */
u32 hw_strip(u16 *o, const u8 *f, u32 n, u32 b) {
    u16 *o0 = o;
    for (u32 k = 2; k < n; k++) {
        u32 s = f[k] >> 1 & 1;
        o[0] = (u16)(f[k] & HV_FAN ? b : b + k - 2 + s); o[1] = (u16)(b + k - 1 - s); o[2] = (u16)(b + k); o += f[k] & HV_SKIP ? 0 : 3;
    }
    return (u32)(o - o0);
}

/* ---- chi è chi ---- */
enum { VR_ARRAY = 32 };
u8 vu_role(const char *name) {
    static const struct { const char *name; u8 role; } R[] = {
        { "BLEND_W1_NORMAL", VR_BLEND1N }, { "BLEND_W2_NORMAL", VR_BLEND2N }, { "BLEND_W2", VR_BLEND2 }, { "LIGHT_INFINITE_4", VR_LIGHT4 }, { "EXECUTE_SET_COLOR", VR_COLOR },
        { "TRANS_MV", VR_MV }, { "TRANS_MT_NONPROJECTIVE", VR_MT }, { "TRANS_MVP", VR_MVP }, { "TRANS_MP", VR_MP }, { "FOG_LINEAR", VR_FOG },
        { "CLIP_TRIANGLESTRIP_ARRAY", VR_CLIP }, { "CLIP_TRIANGLESTRIP", VR_CLIP }, { "CLIP_TRIANGLE", VR_CLIP }, { "CLIP_TRIANGLEFAN", VR_CLIP },
        { "CLIP_TRIANGLESTRIP_ARRAY_CULLFACE", VR_CLIP_CULL }, { "CLIP_TRIANGLESTRIP_CULLFACE", VR_CLIP_CULL }, { "CULL_BACKFACE", VR_CULL_BACK }, { "CULL_FRONTFACE", VR_CULL_FRONT },
        { "VIEWPORT_KICK_END_ARRAY", VR_KICK | VR_ARRAY }, { "VIEWPORT_KICK_END_ARRAY_NOCONVERT", VR_KICK_RAW | VR_ARRAY }, { "VIEWPORT_KICK_END", VR_KICK }, { "VIEWPORT_KICK_END_NOCONVERT", VR_KICK_RAW } };
    for (u32 k = 0; k < sizeof R / sizeof *R; k++) if (!strcmp(name, R[k].name)) return R[k].role;
    return VR_NONE;
}

/* ---- vertici ---- */
#define AT(a) M[(a) & 1023]
INL VF turn(const v128 *m, VF p) { return MLAL(MLAL(MULK(LD(m[0]), p, 0), LD(m[1]), p, 1), LD(m[2]), p, 2); }
/* Una normale (o ciò che ne resta dopo lo scheletro) in quattro byte, zero a 128. */
INL uint32x2_t pack_normal(VF n) {
    int32x4_t i = vcvtq_s32_f32(vmlaq_f32(vdupq_n_f32(128.5f), vmaxq_f32(vminq_f32(n, vdupq_n_f32(1)), vdupq_n_f32(-1)), vdupq_n_f32(127)));
    uint16x4_t h = vqmovun_s32(i);
    return vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h, h)));
}
INL uint32x2_t pack_color(v128 c) { uint16x4_t h = vmovn_u32(vld1q_u32(c.w)); return vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h, h))); }      /* il GS tiene gli 8 bit bassi */
/* Dopo le luci fatte qui (LIGHT_..._MC_AD, i riflessi) i colori sono numeri in virgola mobile, 0-255: li converte il kick. */
INL uint32x2_t pack_float(v128 c) { uint16x4_t h = vqmovun_s32(vcvtq_s32_f32(LD(c))); return vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(h, h))); }
typedef struct { const v128 *nrm, *col, *idx, *wgt, *bones; u32 n, one, real; const u8 *pos, *uv, *c4; u32 ps, us; const u8 *n3; } Lot;       /* pos e uv: dalla memoria VU o dal pacchetto, col loro passo; c4: colori già in quattro byte */
#define POS(i) vld1q_f32((const float *)(const void *)(l->pos + (i) * l->ps))
#define UV(i) vld1_f32((const float *)(const void *)(l->uv + (i) * l->us))
                       /* one: 0 se il colore è uno per tutti */
#define COL(i) (l->c4 ? vld1_dup_u32((const u32 *)(const void *)(l->c4 + (i) * 4)) : l->real ? pack_float(l->col[i]) : pack_color(l->col[(i) * l->one]))
#define PUT(P, C) do { vst1q_f32(&o->x, (P)); vst1_f32(&o->u, UV(i)); vst1_lane_u32((u32 *)(void *)o->c, (C), 0); } while (0)       /* da NEON alla memoria: passare dai registri ARM ferma il Cortex-A9 */
static void put_plain(HwVertex *o, const Lot *l, int lit) {
    if (lit && l->n3) for (u32 i = 0; i < l->n; i++, o++) { const float *q = (const float *)(const void *)(l->n3 + i * 12); PUT(POS(i), pack_normal(vcombine_f32(vld1_f32(q), vld1_lane_f32(q + 2, vdup_n_f32(0), 0)))); }
    else if (lit) for (u32 i = 0; i < l->n; i++, o++) PUT(POS(i), pack_normal(LD(l->nrm[i])));
    else for (u32 i = 0; i < l->n; i++, o++) PUT(POS(i), pack_color(l->col[i * l->one]));
}
/* Colori per vertice: nello stesso giro il minimo e il massimo dell'alfa, che servono all'intestazione. */
static u32 put_color(HwVertex *o, const Lot *l) {
    uint8x8_t lo = vdup_n_u8(255), hi = vdup_n_u8(0);
    if (l->c4) for (u32 i = 0; i < l->n; i++, o++) { uint32x2_t c = vld1_dup_u32((const u32 *)(const void *)(l->c4 + i * 4)); PUT(POS(i), c); lo = vmin_u8(lo, vreinterpret_u8_u32(c)); hi = vmax_u8(hi, vreinterpret_u8_u32(c)); }
    else if (l->real) for (u32 i = 0; i < l->n; i++, o++) { uint32x2_t c = pack_float(l->col[i]); PUT(POS(i), c); lo = vmin_u8(lo, vreinterpret_u8_u32(c)); hi = vmax_u8(hi, vreinterpret_u8_u32(c)); }
    else for (u32 i = 0; i < l->n; i++, o++) { uint32x2_t c = pack_color(l->col[i]); PUT(POS(i), c); lo = vmin_u8(lo, vreinterpret_u8_u32(c)); hi = vmax_u8(hi, vreinterpret_u8_u32(c)); }
    return vget_lane_u8(lo, 3) | (u32)vget_lane_u8(hi, 3) << 8;
}
static void put_bone1(HwVertex *o, const Lot *l, int lit) {
    for (u32 i = 0; i < l->n; i++, o++) {
        const v128 *m = l->bones + 4 * l->idx[i].w[0];
        PUT(vaddq_f32(turn(m, POS(i)), LD(m[3])), lit ? pack_normal(turn(m, LD(l->nrm[i]))) : COL(i));
    }
}
/* Due ossa: la posizione è pesata, la normale segue solo la prima (così fa l'originale). */
static void put_bone2(HwVertex *o, const Lot *l, int lit, int turned) {
    for (u32 i = 0; i < l->n; i++, o++) {
        const v128 *a = l->bones + 4 * l->idx[i].w[0], *b = l->bones + 4 * l->idx[i].w[1];
        VF p = POS(i), w = LD(l->wgt[i]);
        VF r = MLAL(MULK(vaddq_f32(turn(a, p), LD(a[3])), w, 0), vaddq_f32(turn(b, p), LD(b[3])), w, 1);
        PUT(r, lit ? pack_normal(turned ? turn(a, LD(l->nrm[i])) : LD(l->nrm[i])) : COL(i));
    }
}

static void move_uv(HwVertex *o, u32 n, const v128 *t) {                /* TRANS_MT: la texture scorre o gira */
    const float32x2_t a = vld1_f32(t[0].f), b = vld1_f32(t[1].f), c = vld1_f32(t[3].f);
    for (; n; n--, o++) vst1_f32(&o->u, vadd_f32(vadd_f32(vmul_n_f32(a, o->u), vmul_n_f32(b, o->v)), c));
}

/* ---- costanti ---- */
enum { BY_MVP, BY_MV_MP, BY_MP };
/* 1 se sono cambiate. Si confrontano quelle del gioco: ricalcolarle a ogni lotto costerebbe più del lotto. */
INL int same_q(const v128 *a, const v128 *b, u32 n) {
    uint32x4_t d = vdupq_n_u32(0);
    for (u32 k = 0; k < n; k++) d = vorrq_u32(d, veorq_u32(vld1q_u32(a[k].w), vld1q_u32(b[k].w)));
    const uint32x2_t h = vorr_u32(vget_low_u32(d), vget_high_u32(d));
    return !vget_lane_u64(vreinterpret_u64_u32(h), 0);
}
/* Quasi sempre non è cambiato niente: si confronta sul posto e si copia solo se serve. */
static int params(const v128 *M, u32 lights, int lit, int fog, int by, HwParams *p) {
    static v128 was[2][18];
    static int last = -1;
    v128 *const now = was[lit];
    const v128 *const mat = M + (by == BY_MVP ? 4 : by == BY_MP ? 0xc : 0), *const view = by == BY_MV_MP ? M + 0xc : NULL;
    const int key = lit | by << 1 | (fog && !lit) << 4;
    if (last == key && same_q(now, M + 0x2b, 2) && same_q(now + 2, mat, 4) && (!view || same_q(now + 6, view, 4))
        && (lit ? same_q(now + 10, &AT(lights), 3) && same_q(now + 13, &AT(lights + 6), 4) && same_q(now + 17, &AT(lights + 14), 1) : !fog || same_q(now + 10, M + 0x1e, 1))) return 0;
    last = key;
    memcpy(now, M + 0x2b, 32); memcpy(now + 2, mat, 64);
    if (view) memcpy(now + 6, view, 64); else memset(now + 6, 0, 64);
    if (lit) { memcpy(now + 10, &AT(lights), 48); memcpy(now + 13, &AT(lights + 6), 64); now[17] = AT(lights + 14); }
    else if (fog) now[10] = M[0x1e]; else memset(now + 10, 0, 16);
    memset(p, 0, sizeof *p);
    const float *s = now[0].f, *o = now[1].f;
    for (int c = 0; c < 4; c++) {
        float m[4]; memcpy(m, now[2 + c].f, 16);
        if (by == BY_MV_MP) for (int k = 0; k < 4; k++) m[k] = now[2 + c].f[0] * now[6].f[k] + now[2 + c].f[1] * now[7].f[k] + now[2 + c].f[2] * now[8].f[k] + (c == 3 ? now[9].f[k] : 0);
        for (int k = 0; k < 3; k++) p->u[c][k] = m[k] * s[k] + m[3] * o[k];
        p->u[c][3] = m[3];
    }
    p->u[4][3] = 255;
    if (!lit) { p->u[4][0] = now[10].f[0]; p->u[4][1] = now[10].f[1]; }      /* nebbia */
    if (lit) {
        for (int k = 0; k < 3; k++) {
            p->u[4][k] = now[17].f[k];
            for (int l = 0; l < 4; l++) { p->u[5 + k][l] = now[10 + k].f[l] / 127; p->u[8 + l][k] = now[13 + l].f[k]; }
        }
        float a = now[13].f[3]; p->u[4][3] = a > 255 ? 255 : a < 0 ? 0 : (float)(int)a;
    }
    return 1;
}

/* ---- il 2D sullo schermo largo ----
 * Scritte, icone e menu sono in 640x480 ortografico, un lotto per elemento. Si stringono di WIDE perché tornino proporzionati.
 * - Ciò che va da un lato all'altro resta largo (fasce, veli).
 * - Una fascia che tocca un lato solo ci resta attaccata e si allunga.
 * - L'HUD di gara ha una proiezione sua (z = -1): chi sta a sinistra o a destra va al suo bordo. Menu e pausa restano al centro. */
int g_wide = 1;
static int is_hud(const v128 *M) {
    const float *p = M[0xc].f, *w = M[0xf].f;
    return g_wide && p[3] == 0 && M[0xe].f[3] == 0 && w[3] == 1 && p[0] > .000520f && p[0] < .000522f && M[0x2b].f[0] == 1536;
}
/* x' = x * fit[0] + fit[1] in unità del GS (lo schermo va da 1792 a 2304) */
static void hud_fit(const Lot *l, const HwParams *p, int race, float *fit) {
    const float s = 1 / WIDE, L = 2048 - 256, R = 2048 + 256, near = 1.6f;
    float lo = 1e9f, hi = -1e9f, at = 2048;
    for (u32 i = 0; i < l->n; i++) {
        const float *v = (const float *)(const void *)(l->pos + i * l->ps), x = p->u[0][0] * v[0] + p->u[1][0] * v[1] + p->u[2][0] * v[2] + p->u[3][0];
        if (x < lo) lo = x;
        if (x > hi) hi = x;
    }
    int left = lo < L + near, right = hi > R - near;
    fit[0] = 1; fit[1] = 0;
    if (left && right) return;
    if (race) {
        /* conta il centro; una scritta lunga arriva in due lotti, e la coda segue il primo o la parola si spezza */
        static float was_hi, was_y, was_at;
        const float *v = (const float *)(const void *)l->pos, y = p->u[0][1] * v[0] + p->u[1][1] * v[1] + p->u[2][1] * v[2] + p->u[3][1], mid = (lo + hi) / 2;
        int tail = was_at && fabsf(y - was_y) < 1 && fabsf(lo - was_hi) < 16;
        at = tail ? was_at : mid < 1925 ? L : mid > 2156 ? R : 2048;      /* i contatori dell'arena: chiave da 1931, numero della reliquia fino a 2164 */
        float w = l->n == 6 ? hi - lo : 0;
        if (fabsf(w - 25.6f) < .1f) at = mid;                             /* il triangolo sul compagno segue un kart: è già al posto giusto, si stringe e basta */
        else if (w > 14 && w < 25.5f && mid > 2100) at = 2048;            /* la lancetta della partenza resta sul suo arco */
        was_hi = hi; was_y = y; was_at = l->n >= 54 && l->n % 3 == 0 ? at : 0;
    }
    else if (l->n == 6 && right && hi < R + near && hi - lo > 1) { float to = 2048 + (lo - 2048) * s; fit[0] = (hi - to) / (hi - lo); fit[1] = hi - hi * fit[0]; return; }
    else if (l->n == 6 && left && lo > L - near && hi - lo > 1) { float to = 2048 + (hi - 2048) * s; fit[0] = (to - lo) / (hi - lo); fit[1] = lo - lo * fit[0]; return; }
    fit[0] = s; fit[1] = at * (1 - s);
}

/* ---- la catena ---- */
ChainLast g_chain_last;
static void strip_flags(u8 *f, u32 kind, u32 strips, int array, u32 n, const v128 *tag) {
    if (kind == 4) for (u32 k = 0, a = 0; k < strips; k++) {
        u32 c = array ? tag[k].w[0] & 0x7fff : n;
        static const u8 head[8] = { HV_SKIP, HV_SKIP, 0, HV_FLIP, 0, HV_FLIP, 0, HV_FLIP }, tail[8] = { 0, HV_FLIP, 0, HV_FLIP, 0, HV_FLIP, 0, HV_FLIP };
        vst1_u8(f + a, vld1_u8(head));                                     /* otto alla volta: dopo ci sono 16 byte liberi, e la prossima striscia riscrive i suoi */
        for (u32 i = 8; i < c; i += 8) vst1_u8(f + a + i, vld1_u8(tail));
        a += c;
    } else if (kind == 5) memset(f, HV_FAN, n);
    else for (u32 i = 0; i < n; i++) f[i] = i % 3 != 2;
}
/* Indici e pesi in memoria, e ossa che ci stanno tutte. */
static int bones_fit(const v128 *M, const Lot *l, u32 blend) {
    vu_settle_hit((u32)(l->idx - M), l->n); if (blend != VR_BLEND1N) vu_settle_hit((u32)(l->wgt - M), l->n);
    const u32 room = (1024 - (u32)(l->bones - M)) / 4;
    for (u32 i = 0; i < l->n; i++) if (l->idx[i].w[0] >= room || (blend != VR_BLEND1N && l->idx[i].w[1] >= room)) return 0;
    return 1;
}
/* Un pezzo fermo visto per la prima volta: i vertici come sono, a riposo se hanno le ossa. */
static const HwRef *lot_build(const Lot *l, const LotSign *s, const u8 *li, const u8 *lw, int lit, int one, u32 blend, u32 kind, u32 strips, int array, u32 n, const v128 *tag) {
    static HwVertex raw[256]; static HwSkin skin[256]; static u8 f[256 + 16];
    u32 alpha = one ? (l->col->w[3] & 255) * 0x101 : 0, bones = 0;
    if (lit || one) put_plain(raw, l, lit); else alpha = put_color(raw, l);
    if (blend) for (u32 i = 0; i < n; i++) {
        const u8 a = blend == VR_BLEND1N ? li[i] : li[2 * i], b = blend == VR_BLEND1N ? a : li[2 * i + 1];
        float w = 1;
        if (blend != VR_BLEND1N) memcpy(&w, lw + 8 * i, 4);
        const u32 q = w <= 0 ? 0 : w >= 1 ? 65535 : (u32)(w * 65535 + .5f);
        skin[i] = (HwSkin){ a, b, (u8)(q >> 8), (u8)q };
        if (a >= bones) bones = a + 1u;
        if (b >= bones) bones = b + 1u;
    }
    strip_flags(f, kind, strips, array, n, tag);
    return lot_keep(s, raw, blend ? skin : NULL, bones, f, n, alpha);
}
/* pc è l'ingresso di un kernel con un ruolo. 1 se il lotto è partito: v->pc e vi1 sono dove li avrebbe lasciati la catena. */
int vu_chain(Vu *v, u32 role, u8 (*role_at)(Vu *v, u32 pc)) {
    const v128 *M = v->mem;
    if (!g_hw_sink.open || g_hw_off) return 0;
    u32 p = v->vi[1], T = v->vi[3], blend = 0, cull = 0, resume = 0;
    int lit = 0, one = 0, mv = 0, mt = 0;
#define NEXT() role_at(v, AT(p++).w[0] & 0xffff)
    if (role <= VR_BLEND2) { blend = role; role = NEXT(); }
    for (; role >= VR_LIGHT4 && role <= VR_MT; role = NEXT()) {
        if (role == VR_LIGHT4) lit = 1; else if (role == VR_COLOR) one = 1; else if (role == VR_MV) mv = 1; else mt = 1;
    }
    if (role != (mv ? VR_MP : VR_MVP) && (mv || role != VR_MP)) return 0;
    if (lit && one) return 0;
    int by = mv ? BY_MV_MP : role == VR_MP ? BY_MP : BY_MVP;
    role = NEXT();
    if (role == VR_CLIP || role == VR_CLIP_CULL) {
        if (role == VR_CLIP_CULL) { u32 c = role_at(v, M[0x22].w[0] & 0xffff); cull = c == VR_CULL_BACK ? HW_CULL_BACK : c == VR_CULL_FRONT ? HW_CULL_FRONT : 0; if (!cull) return 0; }
        p++;                                                            /* CLIP_SHARED: non serve */
        resume = 1;                                                     /* chi scarta tutto il lotto deve riprendere dove riprende chi lo disegna: più sotto */
        role = NEXT();
    }
    const int fog = role == VR_FOG;
    if (fog) { if (lit) return 0; role = NEXT(); }                      /* con le luci u[4] serve all'ambiente */
    if (resume && ((M[0x1e].f[2] != 0) != fog || M[0x21].w[0] != AT(p).w[0])) return 0;
    int array = role & VR_ARRAY;
    const u32 kick = role & ~(u32)VR_ARRAY;
    if (kick != VR_KICK && kick != VR_KICK_RAW) return 0;
    const u32 real = kick == VR_KICK && !lit;                            /* colori già calcolati, in virgola mobile */
    if ((lit && kick != VR_KICK) || (real && (one || blend))) return 0;
    vu_settle_hit(T & 1023, 2);                                         /* l'intestazione arriva come quartina di byte: va in memoria prima di leggerla */
    const v128 h = AT(T), at = AT(T + 1);
    LotSign sign = { 0 }; int still = 0;
    u32 n = h.w[0] & 0xffff, strips = array ? h.w[1] & 0xffff : 1, tags = array ? at.w[0] - 16 : 0x18;
    if (n < 3 || n > 256 || !strips || strips > 16) return 0;
    vu_settle_hit(tags & 1023, strips);
    const u32 prim = AT(tags).w[1];
    const u32 pa = at.w[0] & 1023, ta = at.w[3] & 1023;
    Lot l = { M + (at.w[1] & 1023), one ? M + 0x1b : M + (at.w[2] & 1023), NULL, NULL, NULL, n, !one, real, (const u8 *)(M + pa), (const u8 *)(M + ta), NULL, 16, 16, NULL };
    if (pa + n > 1024 || (lit && l.nrm + n > M + 1024) || (!one && l.col + n > M + 1024) || ta + n > 1024) return 0;
    if (blend) {
        const v128 b = M[0x4a];
        l.idx = &AT(b.w[1] + T); l.wgt = &AT(b.w[0] + T); l.bones = M + (b.w[3] & 1023);
        if (l.idx + n > M + 1024 || (blend != VR_BLEND1N && l.wgt + n > M + 1024)) return 0;
    }
#ifdef PARTS
    u32 sec1 = g_section[1]; g_section[1] = 47;
#endif
    const u8 *lp = NULL, *lt = NULL, *ln = NULL, *li = NULL, *lw = NULL;
    if (g_vu_late_n) { lp = vu_late_at(pa, n, 12); lt = vu_late_at(ta, n, 8); if (lit) ln = vu_late_at(at.w[1] & 1023, n, 12); }
    /* un pezzo fermo: forse i vertici sono già sulla GPU */
    if (g_lot_on && lp && lt && !real && !(lit && blend == VR_BLEND2) && lot_holds(lp, n * 12) && lot_holds(lt, n * 8)) {
        const u8 *le = lit ? ln : one ? lp : vu_late_at(at.w[2] & 1023, n, 4);
        still = le && lot_holds(le, n * (lit ? 12 : 4));
        if (blend) {
            li = vu_late_at((u32)(l.idx - M), n, blend == VR_BLEND1N ? 1 : 2); lw = blend == VR_BLEND1N ? li : vu_late_at((u32)(l.wgt - M), n, 8);
            still &= li && lw && lot_holds(li, n) && lot_holds(lw, n);
        }
        if (still) sign = (LotSign){ (u32)lit | cull << 1 | (u32)array << 8 | blend << 16 | (u32)one << 20, n | strips << 16, prim, 0, (u32)((uintptr_t)lp & 4095), (u32)(lt - lp), (u32)(le - lp), (u32)(li - lp), (u32)(lw - lp),
            one ? vget_lane_u32(pack_color(l.col[0]), 0) : 0 };
    }
    if (blend && !still && !bones_fit(M, &l, blend)) return 0;          /* se tocca posizioni o UV, più sotto si leggono dalla memoria */
    if (g_vu_late_n) {                                                  /* posizioni e UV anche dal pacchetto; il resto deve essere in memoria */
        if (lit && !still) vu_settle_hit((u32)(l.nrm - M), n);
        if (lit && still) l.n3 = ln;
        const u32 ca = at.w[2] & 1023;
        const u8 *lc = lit || one || real ? NULL : vu_late_at(ca, n, 4);
        if (!one && !lc && !(lit && still)) vu_settle_hit(ca, n);
        if (!lp) vu_settle_hit(pa, n);
        if (!lt) vu_settle_hit(ta, n);
        if (lp && vu_late_at(pa, n, 12)) { l.pos = lp; l.ps = 12; }        /* se intanto è finito in memoria, si legge da lì */
        if (lc && vu_late_at(ca, n, 4)) l.c4 = lc;
        if (lt && vu_late_at(ta, n, 8)) { l.uv = lt; l.us = 8; }
    }
#ifdef PARTS
    g_section[1] = sec1;
#endif
    /* i GIFtag: stesso PRIM per tutte, ST RGBAQ XYZF2. Il GIFtag del lotto intero non ha ancora il conto dei vertici. */
    u32 sum = array ? 0 : n;
    for (u32 k = 0; k < strips; k++) {
        const v128 g = AT(tags + k);
        if (g.w[1] != prim || (g.w[2] & 0xfff) != 0x412) return 0;
        if (array) sum += g.w[0] & 0x7fff;
        if (array) sign.tags = (sign.tags ^ (g.w[0] & 0x7fff)) * 0x01000193u;      /* in quella sola il conto è un avanzo del lotto di prima */
    }
    HwMesh m = { (lit ? HW_LIT : HW_COLOR) | cull, n, prim >> 15 & 0x7ff, 0 };
    const u32 kind = m.prim & 7;
    if (sum != n || prim >> 28 != 3 || (prim >> 26 & 3) || !(prim >> 14 & 1) || kind < 3 || kind > 5 || (array && kind != 4) || (mt && (M[0x12].f[0] != 0 || M[0x12].f[1] != 0))) return 0;

    const HwRef *ref = still ? lot_find(&sign) : NULL;
    if (still && !ref && lot_wants(n)) ref = lot_build(&l, &sign, li, lw, lit, one, blend, kind, strips, array, n, &AT(tags));
    if (ref && blend && (ref->bones > BONES || ref->bones * 4 > 1024 - (u32)(l.bones - M))) ref = NULL;
    if (still && !ref) { if (blend && !bones_fit(M, &l, blend)) return 0; if (l.n3 && blend) { vu_settle_hit((u32)(l.nrm - M), n); l.n3 = NULL; } }
    static HwParams par, shown;
    static float was[2] = { 1, 0 };
    int fresh; PART(1, 41, fresh = params(M, M[0x4a].w[2], lit, fog, by, &par));
    float fit[2] = { 1, 0 };
    if (!blend && is_hud(M)) hud_fit(&l, &par, M[0xe].f[2] < -.99f, fit);
    if (memcmp(fit, was, sizeof was)) { memcpy(was, fit, sizeof was); fresh = 1; }
    if (fresh) {
        shown = par;
        if (fit[0] != 1) { for (int c = 0; c < 4; c++) shown.u[c][0] *= fit[0]; shown.u[3][0] += fit[1]; }
    }
    if (fresh) m.what |= HW_PARAMS;
    if (ref) {
        static v128 pal[BONES * 4]; static u32 npal;
        ChainLast *const L = &g_chain_last;
        L->what = sign.what; L->color = sign.color; L->prim = sign.prim; L->tags = sign.tags; L->hud = is_hud(M); L->mt = mt;
        u32 nb = 0;
        if (blend) {
            m.what |= HW_SKIN;
            const u32 max = (1024 - (u32)(l.bones - M)) / 4;
            if (ref->bones > npal || npal > max || !same_q(pal, l.bones, npal * 4)) {      /* tutta, non solo le ossa di questo lotto: i prossimi si fidano */
                nb = (ref->bones + 7) & ~7u; if (nb > BONES) nb = BONES;
                if (nb > max) nb = max;
                memcpy(pal, l.bones, nb * 64); npal = nb; m.what |= HW_BONES;
            }
        }
        m.what |= HW_REF | (mt ? HW_MOVE : 0); m.alpha = lit ? (u32)par.u[4][3] * 0x101 : ref->alpha;
        u8 *o = g_hw_sink.open(&m, (fresh ? sizeof par : 0) + (nb ? 16 + nb * 48 : 0) + (mt ? 32 : 0) + sizeof *ref);
        if (fresh) { memcpy(o, &shown, sizeof par); o += sizeof par; }
        if (nb) {
            memcpy(o, &nb, 4); o += 16;
            for (const v128 *b = pal; b < pal + nb * 4; b += 4, o += 48) {        /* per righe: tre prodotti nello shader */
                const float32x4x2_t x = vtrnq_f32(LD(b[0]), LD(b[1])), y = vtrnq_f32(LD(b[2]), LD(b[3]));
                vst1q_f32((float *)(void *)o, vcombine_f32(vget_low_f32(x.val[0]), vget_low_f32(y.val[0])));
                vst1q_f32((float *)(void *)(o + 16), vcombine_f32(vget_low_f32(x.val[1]), vget_low_f32(y.val[1])));
                vst1q_f32((float *)(void *)(o + 32), vcombine_f32(vget_high_f32(x.val[0]), vget_high_f32(y.val[0])));
            }
        }
        if (mt) { const v128 *t = M + 0x10; const float w[8] = { t[0].f[0], t[1].f[0], t[3].f[0], t[0].f[1], t[1].f[1], t[3].f[1], 0, 0 }; memcpy(o, w, 32); memcpy(L->move, w, 32); o += 32; }
        memcpy(o, ref, sizeof *ref);
        g_hw_sink.done();
        L->mesh = m.what & ~(u32)(HW_PARAMS | HW_BONES); L->alpha = lit ? m.alpha : ~0u; L->bones = blend ? npal : 0;
        g_chains.lots++; g_chains.verts += n; g_chains.fresh += (u32)fresh;
        v->pc = AT(p).w[0] & 0xffff;
        v->vi[1] = (u16)(p + 1);
        return 1;
    }
    if (lit) m.alpha = (u32)par.u[4][3] * 0x101;
    else if (one) m.alpha = (l.col->w[3] & 255) * 0x101;
    else if (blend) {
        uint32x4_t lo = vdupq_n_u32(255), hi = vdupq_n_u32(0);
        for (u32 i = 0; i < n; i++) { uint32x4_t c = l.c4 ? vmovl_u16(vget_low_u16(vmovl_u8(vld1_u8(l.c4 + i * 4)))) : vandq_u32(vld1q_u32(l.col[i].w), vdupq_n_u32(255)); lo = vminq_u32(lo, c); hi = vmaxq_u32(hi, c); }
        m.alpha = vgetq_lane_u32(lo, 3) | vgetq_lane_u32(hi, 3) << 8;
    }
    u8 *o; PART(1, 42, o = g_hw_sink.open(&m, (fresh ? sizeof par : 0) + n * (sizeof(HwVertex) + 1) + 16));
    u8 *head = o;
    if (fresh) { memcpy(o, &shown, sizeof par); o += sizeof par; }
    HwVertex *vx = (HwVertex *)(void *)o;
#ifdef PARTS
    u32 sec = g_section[1]; g_section[1] = !blend ? lit || one ? 43 : 44 : blend == VR_BLEND1N ? 45 : 46;
#endif
    if (!blend && !lit && !one) ((HwMesh *)(void *)head)[-1].alpha = put_color(vx, &l);       /* chi apre il lotto rende il posto subito dopo l'intestazione */
    else if (!blend) put_plain(vx, &l, lit); else if (blend == VR_BLEND1N) put_bone1(vx, &l, lit); else put_bone2(vx, &l, lit, blend == VR_BLEND2N);
#ifdef PARTS
    g_section[1] = sec;
#endif
    if (mt) move_uv(vx, n, M + 0x10);
    u8 *f = o + n * sizeof(HwVertex);
    strip_flags(f, kind, strips, array, n, &AT(tags));
    g_hw_sink.done();
    g_chains.lots++; g_chains.verts += n; g_chains.fresh += (u32)fresh;
    v->pc = AT(p).w[0] & 0xffff;
    v->vi[1] = (u16)(p + 1);
    return 1;
}

/* ---- kernel singoli ----
 * TEXGEN_SPHERICAL, i riflessi: la direzione di chi guarda (posizione nello spazio della camera) rimbalza sulla normale, passa per la matrice
 * 0x14-0x17 e finisce sulla mappa sferica: uv = 1/2 + r.xy / (2 |r + z|). L'originale fa due radici scalari per vertice, qui quattro alla volta. */
INL VF rsqrt4(VF x) {
    x = vmaxq_f32(x, vdupq_n_f32(1e-30f));
    VF e = vrsqrteq_f32(x);
    e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(x, e), e));
    return vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(x, e), e));
}
static int hand_texgen(Vu *v, u32 base, u32 off) {
    (void)base; (void)off;
    v128 *const M = v->mem;
    const u32 p = v->vi[1], T = v->vi[3], n = AT(T).w[0] & 0xffff;
    const v128 at = AT(T + 1);
    const u32 pa = at.w[0] & 1023, na = at.w[1] & 1023, ta = at.w[3] & 1023;
    AT(0x4c).w[0] = p;
    const VF a = LD(M[0x14]), b = LD(M[0x15]), c = LD(M[0x16]), d = LD(M[0x17]);
    for (u32 i = 0; i < n; i += 4) {
        const u32 m = n - i < 4 ? n - i : 4;
        const v128 *P[4], *N[4];
        for (u32 k = 0; k < 4; k++) { const u32 j = i + (k < m ? k : m - 1); P[k] = &AT(pa + j); N[k] = &AT(na + j); }
#define SOA(q, x, y, z) float32x4x2_t q##0 = vtrnq_f32(LD(*q[0]), LD(*q[1])), q##1 = vtrnq_f32(LD(*q[2]), LD(*q[3])); \
        const VF x = vcombine_f32(vget_low_f32(q##0 .val[0]), vget_low_f32(q##1 .val[0])), y = vcombine_f32(vget_low_f32(q##0 .val[1]), vget_low_f32(q##1 .val[1])), \
                 z = vcombine_f32(vget_high_f32(q##0 .val[0]), vget_high_f32(q##1 .val[0]))
        SOA(P, px, py, pz); SOA(N, nx, ny, nz);
#undef SOA
        const VF q = rsqrt4(MLA(MLA(vmulq_f32(px, px), py, py), pz, pz)), e = MLA(MLA(vmulq_f32(nx, px), ny, py), nz, pz), e2 = vaddq_f32(e, e);
        const VF x = vmulq_f32(MLS(px, nx, e2), q), y = vmulq_f32(MLS(py, ny, e2), q), z = vmulq_f32(MLS(pz, nz, e2), q);
#define ROW(k) MLAL(MLAL(MLAL(DUP(d, k), x, a, k), y, b, k), z, c, k)
        const VF rx = ROW(0), ry = ROW(1), rz = vaddq_f32(ROW(2), vdupq_n_f32(1));
#undef ROW
        const VF h = vmulq_f32(rsqrt4(MLA(MLA(vmulq_f32(rx, rx), ry, ry), rz, rz)), vdupq_n_f32(.5f));
        const float32x4x2_t uv = vzipq_f32(MLA(vdupq_n_f32(.5f), rx, h), MLA(vdupq_n_f32(.5f), ry, h));
        const float32x2_t o[4] = { vget_low_f32(uv.val[0]), vget_high_f32(uv.val[0]), vget_low_f32(uv.val[1]), vget_high_f32(uv.val[1]) };
        for (u32 k = 0; k < m; k++) vst1_f32(AT(ta + i + k).f, o[k]);
    }
    v->vi[1] = (u16)(p + 1);
    v->pc = AT(p).w[0] & 0x7ff;
    return 0;
}
/* La versione a mano di un kernel, se c'è. Tutte ripartono dalla memoria: nessun kernel legge i registri lasciati da queste. */
VuHand *vu_hand(const char *name) {
    static const struct { const char *name; VuHand *run; } H[] = { { "TEXGEN_SPHERICAL", hand_texgen } };
    for (u32 k = 0; k < sizeof H / sizeof *H; k++) if (!strcmp(name, H[k].name)) return H[k].run;
    return NULL;
}
