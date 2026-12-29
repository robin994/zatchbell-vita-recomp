/* zlots.c: i lotti fermi di Zatch, trasformati dalla GPU.
 *
 * In combattimento il 98% della geometria sta sempre allo stesso indirizzo con lo stesso contenuto; la VU la rileggeva dalla RAM (3,6 MB) e la
 * ricalcolava a ogni immagine. Qui un lotto visto due volte uguale passa in un banco della GPU (lots.c) con i suoi indici; lo shader (hw_src in
 * gl.c) fa i conti di vu_zatch.c con le costanti e le ossa di adesso.
 *   - Sono 5000-7000 lotti a immagine, da sei vertici l'uno: costa il lotto, non i vertici. Al GS vanno file intere di lotti con lo stesso stato
 *     (HwRun), quasi sempre un solo tratto di indici perché nel banco stanno nell'ordine in cui il modello li manda.
 *   - Un lotto conosciuto si riconosce dall'indirizzo, senza leggerne il tag (zlot_fast). A ogni immagine un lotto su quattro rilegge una riga
 *     di cache su sedici, a turno (my_turn): se cambia qualcosa si torna alla strada della CPU, e per un po' si controllano tutti.
 *   - Costanti e ossa si confrontano solo se vif.c ha scritto in quella parte della memoria VU (g_zlot_const, g_zlot_bone).
 * Le ossa: ogni lotto ne usa poche e il gioco le carica un po' per volta. La tavolozza cresce finché un osso già usato non cambia; solo allora se ne
 * comincia un'altra, così un personaggio intero sta in un disegno solo. */
#include "vu_neon.h"
#include "gfx.h"
#include "lots.h"
#include "runtime.h"

enum { SLOTS = 1 << 15, WAYS = 4, PHASES = 16, TIRED = 6, REST = 240 };
enum { NEW, SEEN, LIVE, SURE };                                   /* SURE: visto anche che dopo il lotto c'è soltanto il suo avvio */
/* Due righe di cache: la prima serve a disegnare, la seconda a controllare. */
typedef struct {
    u32 at; u8 n, kind, missed, state; u16 gen, seen; u32 first;   /* at: posto nella RAM, più uno; first: primo indice nel banco, o l'impronta finché si impara */
    u16 ni, alpha, prim; u8 bank, turned; u64 used;
    u16 part[PHASES];
} __attribute__((aligned(64))) Lot;
static Lot lots[SLOTS + WAYS];
struct ZlotStats g_zlots;
int g_zlots_off;                                                  /* prove: gpu=0, tutto dalla CPU */
u32 g_zlot_const = 1, g_zlot_bone = 1;                            /* versioni di 0x100-0x110 e delle ossa in memoria VU */
static u32 images, alarm_;
/* A chi tocca il controllo: un lotto su quattro a immagine, che intanto rileggono una delle sedici righe; per otto immagini tutti, appena se ne trova uno
 * cambiato (un'arena nuova al posto della vecchia ne cambia migliaia insieme). Gli altri non toccano né i dati né la seconda riga della scheda. */
static inline int my_turn(u32 at) { return !(((at >> 4) * 0x9e3779b1u >> 13 ^ images) & 3) || (s32)(alarm_ - images) > 0; }
static inline u32 phase_now(void) { return images >> 2 & (PHASES - 1); }
static void changed(void) { alarm_ = images + 9; g_zlots.changed++; }

typedef union { float f[4]; u32 w[4]; } __attribute__((packed, aligned(4), may_alias)) Q;
static u16 part_of(const u8 *d, u32 size, u32 phase) {
    uint32x4_t a = vdupq_n_u32(0x9e3779b1u);
    for (u32 k = phase * 32; k + 16 <= size; k += PHASES * 32) {
        a = vmlaq_n_u32(vld1q_u32((const u32 *)(const void *)(d + k)), a, 0x01000193u);
        if (k + 32 <= size) a = veorq_u32(vmlaq_n_u32(vld1q_u32((const u32 *)(const void *)(d + k + 16)), a, 0x85ebca77u), vshrq_n_u32(a, 15));
    }
    u32 v[4]; vst1q_u32(v, a);
    const u32 h = ((v[0] * 31u ^ v[1]) * 31u ^ v[2]) * 31u ^ v[3];
    return (u16)(h ^ h >> 16);
}
static u32 whole(const u8 *d, u32 size) {
    uint32x4_t a = vdupq_n_u32(size);
    for (u32 k = 0; k + 16 <= size; k += 16) { if (!(k & 31)) __builtin_prefetch(d + k + 160); a = vmlaq_n_u32(vld1q_u32((const u32 *)(const void *)(d + k)), a, 0x01000193u); a = veorq_u32(a, vshrq_n_u32(a, 13)); }
    u32 v[4]; vst1q_u32(v, a);
    return ((v[0] * 31u ^ v[1]) * 31u ^ v[2]) * 31u ^ v[3];
}
static u8 byte(float x) { return (u8)(x <= 0 ? 0 : x >= 255 ? 255 : x + .5f); }
/* I vertici com'erano nel pacchetto, nel formato dei banchi. 0 se una forma non si può dire così, -1 se non c'è posto adesso. */
static int build(Lot *l, const Q *in, u32 n, int skin, int toon) {
    HwVertex v[256]; HwSkin w[256]; u8 f[256];
    const Q *s = in + 1; const u32 each = skin ? 6 : 4; const int g = in->f[3] < 0;
    u32 lo = 255, hi = 0; u64 used = 0;
    if (n > 34) return 0;
    for (u32 k = 0; k < n; k++, s += each) {
        if (s[1].f[2] != 1 || s[3].f[3] != 1) return 0;
        for (int j = 0; j < 4; j++) if (!(s[2].f[j] >= 0 && s[2].f[j] < 256)) return 0;
        v[k] = (HwVertex){ s[3].f[0], s[3].f[1], s[3].f[2], s[1].f[0], s[1].f[1], { byte(s[2].f[0]), byte(s[2].f[1]), byte(s[2].f[2]), (u8)s[2].f[3] } };
        const u32 al = v[k].c[3];
        if (al < lo) lo = al;
        if (al > hi) hi = al;
        if (toon && s[0].f[3] != 0) return 0;
        if (toon) for (int j = 0; j < 3; j++) { if (fabsf(s[0].f[j]) > 1.001f) return 0; v[k].c[j] = (u8)(s[0].f[j] * 127 + 128.5f); }
        if (skin) {
            int a = -1, b = -1;
            for (int j = 0; j < 4; j++) if (s[5].f[j] != 0) { if (a < 0) a = j; else if (b < 0) b = j; else return 0; }
            if (a < 0) return 0;
            const u32 pa = s[4].w[a] & 1023, pb = b < 0 ? pa : s[4].w[b] & 1023; const float wa = s[5].f[a], wb = b < 0 ? 0 : s[5].f[b];
            if ((pa | pb) & 3 || pa >= BONES * 4 || pb >= BONES * 4 || wa < 0 || wb < 0 || fabsf(wa + wb - 1) > 1e-3f) return 0;
            const u32 q = b < 0 ? 65535 : (u32)(wa * 65535 + .5f);
            w[k] = (HwSkin){ (u8)(pa / 4), (u8)(pb / 4), (u8)(q >> 8), (u8)q };
            used |= 1ull << pa / 4 | 1ull << pb / 4;
        }
        f[k] = (u8)((k < 2 ? HV_SKIP : 0) | ((k & 1) != (u32)g ? HV_FLIP : 0));      /* il verso della prima faccia sta nel tag; poi si alterna */
    }
    u32 b, first, ni, gen;
    if (!bank_put(v, skin ? w : NULL, f, n, &b, &first, &ni, &gen)) return -1;
    l->bank = (u8)b; l->first = first; l->ni = (u16)ni; l->gen = (u16)gen; l->alpha = (u16)(lo | hi << 8); l->used = used;
    return 1;
}
/* Le costanti dell'ultimo lotto spedito, e le ossa della tavolozza aperta. */
static struct { v128 m[17], tint, fog; int ok; u32 ver[2]; } last;      /* ver: a quale versione erano uguali, senza e con le luci */
static u64 defined, checked; static u32 bone_ver; static v128 bone[BONES][4];
static struct { HwMesh m; HwRun r; u32 lo, hi; float ta; } run;
void zlots_forget(void) { zlots_flush(); last.ok = 0; last.ver[0] = last.ver[1] = 0; defined = 0; }
void zlots_image(void) { images++; zlots_forget(); }
static int same4(const v128 *a, const v128 *b, u32 n) {
    uint32x4_t d = vdupq_n_u32(0);
    for (u32 k = 0; k < n; k++) d = vorrq_u32(d, veorq_u32(vld1q_u32(a[k].w), vld1q_u32(b[k].w)));
    const uint32x2_t h = vorr_u32(vget_low_u32(d), vget_high_u32(d));
    return !vget_lane_u64(vreinterpret_u64_u32(h), 0);
}
static struct { HwParams par; u32 head[4]; struct { u32 id[4]; float r[3][4]; } b[BONES]; } extra;      /* ciò che la fila manda prima dei lotti */
/* La fila aperta va al GS. La chiama anche chi sta per scrivere altro nella coda. */
void zlots_flush(void) {
    if (!run.r.ni) return;
    const u32 params = run.m.what & HW_PARAMS ? sizeof extra.par : 0, bones = run.m.what & HW_BONES ? 16 + extra.head[0] * 64 : 0, nr = run.r.nr, size = 16 + nr * 8;
    const u32 lo = (u32)((float)run.lo * run.ta), hi = (u32)((float)run.hi * run.ta);
    run.m.n = run.r.ni; run.m.alpha = (lo > 255 ? 255 : lo) | (hi > 255 ? 255 : hi) << 8;
    HwMesh m = run.m; HwRun r = run.r;
    run.r.ni = 0;                                                 /* open() ripassa da qui */
    u8 *o; PART(1, 45, o = g_hw_sink.open(&m, params + bones + size));
    if (params) { memcpy(o, &extra.par, params); o += params; }
    if (bones) { memcpy(o, extra.head, bones); o += bones; }
    memcpy(o, &r, size);
    g_hw_sink.done();
    g_zlots.runs++; g_zlots.pieces += nr;
}
static void constants(const v128 *M, int skin, const v128 *tint, const v128 *fog, float ta) {
    HwParams *const par = &extra.par;
    /* z/w = 32768 + C/w, e il programma tiene solo z oltre 32784: si vede dove w ha il segno di C, che qui è negativo. Alla GPU serve w positiva. */
    const float side = M[0x103].f[2] - 32768 * M[0x103].f[3] < 0 ? -1 : 1;
    (void)skin;
    for (int k = 0; k < 4; k++) for (int j = 0; j < 4; j++) par->u[k][j] = M[0x100 + k].f[j] * side;
    memcpy(par->u[4], fog, 16); memcpy(par->u[5], tint, 16); par->u[5][3] = ta;
    par->u[6][0] = last.m[6].f[0]; par->u[6][1] = M[0x110].f[0]; par->u[6][2] = M[0x110].f[1]; par->u[6][3] = side;
    memcpy(par->u[7], &last.m[12], 16); memcpy(par->u[8], &last.m[8], 16); memcpy(par->u[9], &last.m[9], 16); memcpy(par->u[10], &last.m[10], 16);
    memcpy(par->u[11], &last.m[11], 16); memcpy(par->u[12], &last.m[13], 16); memcpy(par->u[13], &last.m[14], 16);
    g_zlots.params++;
}
/* Aggiunge il lotto alla fila, con le costanti e le ossa che gli servono. */
static void add(const Lot *l, const Vu *v, int skin, int toon) {
    const v128 *const M = v->mem;
    int fresh = 0;
    if (last.ver[toon] != g_zlot_const) {
        const v128 *const tint = skin ? &M[0x105] : &v->vf[19], *const fog = skin ? &M[0x104] : &v->vf[20];
        fresh = !last.ok || !same4(last.m, M + 0x100, 4) || !same4(&last.m[16], M + 0x110, 1) || !same4(&last.tint, tint, 1) || !same4(&last.fog, fog, 1);
        if (!fresh && toon) fresh = !same4(&last.m[6], M + 0x106, 1) || !same4(&last.m[8], M + 0x108, 7);
        if (fresh) {
            zlots_flush();
            last.ok = 1; memcpy(last.m, M + 0x100, 4 * 16); if (toon) memcpy(&last.m[6], M + 0x106, 9 * 16); last.m[16] = M[0x110]; last.tint = *tint; last.fog = *fog;
            run.ta = tint->f[3] * (skin ? 1 : M[0x110].f[3]);
            constants(M, skin, tint, fog, run.ta);
            last.ver[!toon] = 0;
        }
        last.ver[toon] = g_zlot_const;
    }
    u32 nnew = 0;
    if (skin) {
        if (bone_ver != g_zlot_bone) { bone_ver = g_zlot_bone; checked = 0; }
        if (l->used & ~checked) {
            int reset = !defined;
            for (u64 b = l->used & defined & ~checked; b; b &= b - 1) { const u32 k = (u32)__builtin_ctzll(b); if (!same4(bone[k], M + 4 * k, 4)) { defined = 0; checked = 0; reset = 1; break; } }
            if (l->used & ~defined) {
                zlots_flush();
                for (u64 b = l->used & ~defined; b; b &= b - 1) {        /* per righe */
                    const u32 k = (u32)__builtin_ctzll(b);
                    memcpy(bone[k], M + 4 * k, 64);
                    const float32x4x4_t t = vld4q_f32(M[4 * k].f);
                    extra.b[nnew].id[0] = k; vst1q_f32(extra.b[nnew].r[0], t.val[0]); vst1q_f32(extra.b[nnew].r[1], t.val[1]); vst1q_f32(extra.b[nnew].r[2], t.val[2]); nnew++;
                }
                extra.head[0] = nnew; extra.head[1] = (u32)reset;
                g_zlots.bones += nnew; g_zlots.palettes += (u32)reset;
                defined |= l->used;
            }
            checked |= l->used;
        }
    }
    const u32 what = HW_REF | (skin ? HW_SKIN : 0) | (toon ? HW_TOON : 0) | (v->vi[11] ? HW_CULL_FRONT : 0), lo = l->alpha & 255, hi = l->alpha >> 8;
    g_zlots.hits++; g_zlots.verts += l->n;
    if (run.r.ni) {
        u32 *const end = run.r.r[run.r.nr - 1];
        if ((run.m.what & ~(u32)(HW_PARAMS | HW_BONES)) == what && run.m.prim == l->prim && run.r.bank == l->bank && run.r.ni + l->ni <= RUN_INDEX && (end[0] + end[1] == l->first || run.r.nr < RUN_MAX)) {
            if (end[0] + end[1] == l->first) end[1] += l->ni; else { end[2] = l->first; end[3] = l->ni; run.r.nr++; }
            run.r.ni += l->ni;
            if (lo < run.lo) run.lo = lo;
            if (hi > run.hi) run.hi = hi;
            return;
        }
        zlots_flush();
    }
    run.m = (HwMesh){ what | (fresh ? HW_PARAMS : 0) | (nnew ? HW_BONES : 0), 0, l->prim, 0 };
    run.r.bank = l->bank; run.r.nr = 1; run.r.ni = l->ni; run.r.r[0][0] = l->first; run.r.r[0][1] = l->ni; run.lo = lo; run.hi = hi;
}
INL u32 home(u32 at) { return (at >> 4) * 0x9e3779b1u >> 17; }
void zlot_ahead(const u8 *p) {                                    /* il lotto che viene dopo: la sua scheda e la riga da controllare */
    if (p < g_stable_lo || p >= g_stable_hi) return;
    const Lot *const l = &lots[home((u32)(p - g_stable_lo))];
    __builtin_prefetch(l);
    if (my_turn((u32)(p - g_stable_lo))) { __builtin_prefetch((const u8 *)l + 32); __builtin_prefetch(p + phase_now() * 32); }
}
/* Un lotto conosciuto: 1 se è fatto. num: quadword del lotto; dietro, nel pezzo, ci devono essere solo NOP, NOP, FLUSH e l'avvio. */
int zlot_fast(const Vu *v, u32 top, const u8 *p, u32 num) {
    if (g_zlots_off || p < g_stable_lo || p >= g_stable_hi) return 0;
    const int skin = v->pc == 0x1b9, toon = skin && !(v->vi[8] & 1);
    const u32 at = (u32)(p - g_stable_lo), kind = 1u + (u32)skin + (u32)toon;
    Lot *l = &lots[home(at)], *const e = l + WAYS;
    while (l->at != at + 1 || l->kind != kind) if (++l == e) return 0;
    if (l->state < LIVE || num != 1 + l->n * (skin ? 6u : 4u) || !bank_alive(l->bank, l->gen) || top + 0x89 + 3u * l->n > 1024) return 0;
    if (toon && (v->mem[0x107].w[0] & 0xffff) != 0x8000) return 0;
    if (my_turn(at)) {
        const u32 t = phase_now();
        if (t * 32 + 16 <= num * 16) { u16 h; PART(1, 46, h = part_of(p, num * 16, t)); if (h != l->part[t]) return 0; }      /* se ne occupa zlot() */
        l->seen = (u16)images;
    }
    if (UNLIKELY(l->state == LIVE)) { u32 w[4]; memcpy(w, p + num * 16, 16); if (w[0] | w[1] || (w[2] != 0x10000000 && w[2] != 0x11000000 && w[2]) || w[3] != 0x17000000) return 0; l->state = SURE; }
    g_zlots.quick++;
    PART(1, 44, add(l, v, skin, toon));
    return 1;
}
int zlot(const Vu *v, const u8 *p, u32 n, int skin, int toon) {
    if (g_zlots_off || !g_hw_sink.open || g_hw_off || p < g_stable_lo || p >= g_stable_hi) return 0;
    const Q *const in = (const Q *)(const void *)p;
    const u32 size = 16 + n * (skin ? 96 : 64), kind = 1u + (u32)skin + (u32)toon, at = (u32)(p - g_stable_lo);
    Lot *const h = &lots[home(at)], *l = NULL;
    for (u32 k = 0; k < WAYS && !l; k++) if (h[k].at == at + 1 && h[k].kind == kind) l = &h[k];
    if (l && l->n == n && l->state >= LIVE && bank_alive(l->bank, l->gen)) {
        const u32 t = phase_now();
        l->seen = (u16)images;
        if (t * 32 + 16 <= size && part_of(p, size, t) != l->part[t]) { l->state = NEW; l->missed++; changed(); return 0; }
    } else {
        if (!l) {
            for (u32 k = 0; k < WAYS && !l; k++) if (!h[k].at || (u16)(images - h[k].seen) > 60) l = &h[k];
            if (!l) { g_zlots.full++; return 0; }
            memset(l, 0, sizeof *l); l->at = at + 1; l->kind = (u8)kind;
        }
        if (l->missed >= TIRED) { if ((u16)(images - l->seen) < REST) return 0; l->missed = 0; }      /* cambia di continuo: si riprova ogni tanto */
        l->seen = (u16)images;
        const u32 sum = whole(p, size);
        if (l->state != SEEN || l->first != sum || l->n != n) { if (l->state == SEEN) l->missed++; l->first = sum; l->n = (u8)n; l->state = SEEN; return 0; }
        const int ok = n < 256 ? build(l, in, n, skin, toon) : 0;
        if (ok <= 0) { if (!ok) { l->missed = TIRED; g_zlots.refused++; } return 0; }      /* -1: per questa immagine basta conversioni */
        for (u32 k = 0; k < PHASES; k++) l->part[k] = part_of(p, size, k);
        l->prim = (u16)(in->w[1] >> 15 & 0x7ff); l->state = LIVE; g_zlots.built++;
    }
    add(l, v, skin, toon);
    return 1;
}
