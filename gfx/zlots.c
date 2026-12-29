/* zlots.c: i lotti fermi di Zatch, trasformati dalla GPU.
 *
 * In combattimento il 98% della geometria sta sempre allo stesso indirizzo con lo stesso contenuto; la VU la rileggeva dalla RAM (3,6 MB) e la
 * ricalcolava a ogni immagine. Qui un lotto visto due volte uguale passa in un banco della GPU (lots.c) e da lì al GS va solo un riferimento; lo
 * shader (hw_src in gl.c) fa i conti di vu_zatch.c con le costanti e le ossa di adesso.
 * A ogni arrivo si rileggono il tag e un ottavo delle righe, a turno: se cambia qualcosa si torna alla strada della CPU.
 * Le ossa: ogni lotto ne usa poche e il gioco le carica un po' per volta. La tavolozza cresce finché un osso già usato non cambia; solo allora se ne
 * comincia un'altra, così un personaggio intero sta in un disegno solo. */
#include "vu_neon.h"
#include "gfx.h"
#include "lots.h"
#include "runtime.h"

enum { SLOTS = 1 << 14, WAYS = 4, TIRED = 6, REST = 240 };
typedef struct {
    const u8 *p; u16 n, bone_hi; u8 kind, turn, missed, live; u32 sum, seen;
    u16 part[8]; u32 gen; u64 used;
    HwRef ref;
} __attribute__((aligned(32))) Lot;
static Lot lots[SLOTS];
struct ZlotStats g_zlots;
int g_zlots_off;                                                  /* prove: gpu=0, tutto dalla CPU */
static u32 images;

typedef union { float f[4]; u32 w[4]; } __attribute__((packed, aligned(4), may_alias)) Q;
static u16 part_of(const u8 *d, u32 size, u32 phase) {
    uint32x4_t a = vld1q_u32((const u32 *)(const void *)d);
    for (u32 k = phase * 32; k + 16 <= size; k += 256) {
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
    if (n > 256) return 0;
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
    if (!bank_put(v, skin ? w : NULL, f, n, lo | hi << 8, &l->ref, &l->gen)) return -1;
    l->used = used; l->bone_hi = (u16)(used ? 64 - __builtin_clzll(used) : 0);
    return 1;
}
/* Le costanti dell'ultimo lotto spedito, e le ossa della tavolozza aperta. */
static struct { v128 m[17], tint, fog; int ok; } last;
static u64 defined; static v128 bone[BONES][4];
void zlots_forget(void) { last.ok = 0; defined = 0; }
void zlots_image(void) { images++; zlots_forget(); }
static int same4(const v128 *a, const v128 *b, u32 n) {
    uint32x4_t d = vdupq_n_u32(0);
    for (u32 k = 0; k < n; k++) d = vorrq_u32(d, veorq_u32(vld1q_u32(a[k].w), vld1q_u32(b[k].w)));
    const uint32x2_t h = vorr_u32(vget_low_u32(d), vget_high_u32(d));
    return !vget_lane_u64(vreinterpret_u64_u32(h), 0);
}
int zlot(const v128 *M, const u8 *p, u32 n, int skin, int toon, int cull, const v128 *tint, const v128 *fog) {
    if (g_zlots_off || g_hw_off || !g_hw_sink.open || p < g_stable_lo || p >= g_stable_hi) return 0;
    const Q *const in = (const Q *)(const void *)p;
    const u32 size = 16 + n * (skin ? 96 : 64), kind = 1u + (u32)skin + (u32)toon;
    const u32 at = ((u32)(uintptr_t)p >> 2) * 2654435761u >> 18 & ~3u;
    Lot *l = NULL;
    for (u32 k = 0; k < WAYS && !l; k++) if (lots[at + k].p == p && lots[at + k].kind == kind) l = &lots[at + k];
    if (l && l->n == n && l->live && bank_alive(l->ref.bank, l->gen)) {
        const u32 t = l->turn++ & 7;
        if (part_of(p, size, t) != l->part[t]) { l->live = 0; l->missed++; l->sum = 0; l->seen = images; g_zlots.changed++; return 0; }
        l->seen = images;
    } else {
        if (!l) {
            for (u32 k = 0; k < WAYS && !l; k++) if (!lots[at + k].p || images - lots[at + k].seen > 60) l = &lots[at + k];
            if (!l) { g_zlots.full++; return 0; }
            *l = (Lot){ .p = p, .kind = (u8)kind };
        }
        if (l->missed >= TIRED) { if (images - l->seen < REST) return 0; l->missed = 0; }      /* cambia di continuo: si riprova ogni tanto */
        l->seen = images;
        const u32 h = whole(p, size);
        if (l->sum != h || l->n != n) { if (l->n) l->missed++; l->sum = h; l->n = (u16)n; l->live = 0; return 0; }
        const int ok = build(l, in, n, skin, toon);
        if (ok <= 0) { if (!ok) { l->missed = TIRED; g_zlots.refused++; } return 0; }      /* -1: per questa immagine basta conversioni */
        for (u32 k = 0; k < 8; k++) l->part[k] = part_of(p, size, k);
        l->live = 1; g_zlots.built++;
    }
    /* costanti */
    int fresh = !last.ok || !same4(last.m, M + 0x100, 4) || !same4(&last.m[16], M + 0x110, 1) || !same4(&last.tint, tint, 1) || !same4(&last.fog, fog, 1);
    if (!fresh && toon) fresh = !same4(&last.m[6], M + 0x106, 1) || !same4(&last.m[8], M + 0x108, 7);
    if (fresh) { last.ok = 1; memcpy(last.m, M + 0x100, 4 * 16); if (toon) memcpy(&last.m[6], M + 0x106, 9 * 16); last.m[16] = M[0x110]; last.tint = *tint; last.fog = *fog; }
    /* ossa */
    u32 nnew = 0, reset = 0; u8 which[BONES];
    if (skin) {
        for (u64 b = l->used & defined; b; b &= b - 1) { const u32 k = (u32)__builtin_ctzll(b); if (!same4(bone[k], M + 4 * k, 4)) { defined = 0; reset = 1; break; } }
        if (!defined) reset = 1;
        for (u64 b = l->used & ~defined; b; b &= b - 1) { const u32 k = (u32)__builtin_ctzll(b); which[nnew++] = (u8)k; memcpy(bone[k], M + 4 * k, 64); }
        defined |= l->used;
    }
    const float ta = tint->f[3] * (skin ? 1 : M[0x110].f[3]);
    const u32 lo = (u32)((float)(l->ref.alpha & 255) * ta), hi = (u32)((float)(l->ref.alpha >> 8 & 255) * ta);
    const HwMesh m = { HW_REF | (fresh ? HW_PARAMS : 0) | (skin ? HW_SKIN : 0) | (toon ? HW_TOON : 0) | (nnew ? HW_BONES : 0) | (cull ? HW_CULL_FRONT : 0), n, in->w[1] >> 15 & 0x7ff, (lo > 255 ? 255 : lo) | (hi > 255 ? 255 : hi) << 8 };
    u8 *o = g_hw_sink.open(&m, (fresh ? sizeof(HwParams) : 0) + (nnew ? 16 + nnew * 64 : 0) + sizeof(HwRef));
    if (fresh) {
        HwParams par;
        /* z/w = 32768 + C/w, e il programma tiene solo z oltre 32784: si vede dove w ha il segno di C, che qui è negativo. Alla GPU serve w positiva. */
        const float side = M[0x103].f[2] - 32768 * M[0x103].f[3] < 0 ? -1 : 1;
        for (int k = 0; k < 4; k++) for (int j = 0; j < 4; j++) par.u[k][j] = M[0x100 + k].f[j] * side;
        memcpy(par.u[4], fog, 16); memcpy(par.u[5], tint, 16); par.u[5][3] = ta;
        par.u[6][0] = last.m[6].f[0]; par.u[6][1] = M[0x110].f[0]; par.u[6][2] = M[0x110].f[1]; par.u[6][3] = side;
        memcpy(par.u[7], &last.m[12], 16); memcpy(par.u[8], &last.m[8], 16); memcpy(par.u[9], &last.m[9], 16); memcpy(par.u[10], &last.m[10], 16);
        memcpy(par.u[11], &last.m[11], 16); memcpy(par.u[12], &last.m[13], 16); memcpy(par.u[13], &last.m[14], 16);
        memcpy(o, &par, sizeof par); o += sizeof par;
        g_zlots.params++;
    }
    if (nnew) {
        const u32 head[4] = { nnew, reset, 0, 0 };
        memcpy(o, head, 16); o += 16;
        for (u32 k = 0; k < nnew; k++, o += 64) {                         /* per righe */
            const v128 *b = &bone[which[k]][0]; const u32 id[4] = { which[k], 0, 0, 0 }; float r[3][4];
            for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) r[i][j] = b[j].f[i];
            memcpy(o, id, 16); memcpy(o + 16, r, 48);
        }
        g_zlots.bones += nnew; g_zlots.palettes += reset;
    }
    memcpy(o, &l->ref, sizeof l->ref);
    g_hw_sink.done();
    g_zlots.hits++; g_zlots.verts += n;
    return 1;
}
