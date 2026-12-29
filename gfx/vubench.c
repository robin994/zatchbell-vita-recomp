/* vubench.c: solo VIF1 e VU1 di un dump, senza GS. vubench DUMP PRIMO ULTIMO [giri]
 * Prima di PRIMO i dati passano lo stesso (lo stato della VU serve), ma non si misurano. VUGEN=1 usa il C generato, VUCHECK=1 confronta. */
#include "runtime.h"
#include "gfx.h"
#include "vu.h"
#include <time.h>
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); }
void rt_fatal(Ctx *c, const char *f, ...) { va_list a; (void)c; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); exit(1); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void fp(void) { u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); v |= 3u << 22 | 1u << 24; __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
static int count; static u32 hist[2048], verts[2048], tags[8]; static u64 hash = 0xcbf29ce484222325ull;
static void nofeed(int p, const u8 *d, u32 q) { (void)p; if (count > 1) for (q *= 2; q; q--, d += 8) { u64 v; memcpy(&v, d, 8); hash = (hash ^ v) * 0x100000001b3ull; } }
static void kick(const v128 *m, u32 a, u32 mask) {
    if (!count) return;
    const u32 q = gif_packet_size(m, a, mask);
    if (q == 1) return;                                          /* vuoto: non fa niente */
    static FILE *out; static int asked; if (!asked++ && getenv("USCITA")) out = fopen(getenv("USCITA"), "wb");
    static const u32 seen[3][4] = { { ~0u, ~0u, ~0u, 0 }, { 255, 255, 255, 255 }, { 0xffff, 0xffff, ~0u, 0x8ff0 } };       /* ciò che il GS legge di ST, RGBA e XYZF */
    for (u32 k = 0; k < q; k++) {
        u32 w[4]; for (int j = 0; j < 4; j++) { w[j] = m[(a + k) & mask].w[j]; if (k) w[j] &= seen[(k - 1) % 3][j]; else if (j == 3) w[j] = 0; if (w[j] == 0x80000000u) w[j] = 0; hash = (hash ^ w[j]) * 0x100000001b3ull; }
        if (out) fwrite(w, 16, 1, out);
    }
    tags[0]++; tags[1] += q; if (q < 4) tags[2]++;
}
extern void (*g_vu_probe)(const Vu *, u32);
static u32 nb[5], ones, eop, biggest, tag7[4], offs, alphas, wrong;
static void bones(const Vu *v, u32 pc) {
    const v128 *m = v->mem; const u32 t = v->top & 1023, n = m[t].w[0] & 0x7fff; const int skin = pc >= 0xb5 && pc != 0x9c;
    if (pc != 0x5e && pc != 0x9c && pc != 0xb5 && pc != 0x1b9) return;
    if (n > biggest) biggest = n;
    if (!(m[t].w[0] >> 15 & 1) || (m[t].w[1] >> 26) != 0xc || m[t].w[2] != 0x412) eop++;
    if (t + 0x89 + 3 * n > 1024 || (skin ? 6 : 4) * n > 0x88) wrong++;
    offs += m[0x110].f[0] != 0 || m[0x110].f[1] != 0; alphas += m[0x110].f[3] != 1;
    if (skin) { tag7[v->vi[8] & 1]++; if (!(v->vi[8] & 1) && (m[0x107].w[0] & 0x7fff)) tag7[2]++; if (v->vi[11]) tag7[3]++; }
    if (skin) for (u32 k = 0; k < n; k++) { int c = 0; for (int j = 0; j < 4; j++) c += (m[(t + 6 + 6 * k) & 1023].w[j] << 1) != 0; nb[c]++; if (c == 1 && m[(t + 6 + 6 * k) & 1023].f[0] == 1) ones++; }
}
/* FORME=1: ciò che serve per far trasformare i lotti alla GPU */
static v128 FM[1024];
static struct { u32 rigid, skin, toon, vr, vs, vt, stz, posw, colr, cola, ctx, bonechg, n3, few[8], maxbone, two, sumw, cull[2], fog, tint, off, alpha, prims, nrm, bigpos, bign, face, facev; float pmax; } F;
static void shapes(const Vu *v, u32 pc) {
    static v128 was[16], bw[256]; const v128 *m = v->mem; const u32 t = v->top & 1023, n = m[t].w[0] & 0x7fff; const int skin = pc == 0xb5 || pc == 0x1b9;
    if (!skin && pc != 0x5e && pc != 0x9c) return;
    const int toon = skin && !(v->vi[8] & 1); const u32 e = skin ? 6 : 4;
    if (skin) memcpy(FM, m, sizeof FM);
    if (skin) { F.skin++; F.vs += n; if (toon) { F.toon++; F.vt += n; } } else { F.rigid++; F.vr += n; }
    F.cull[v->vi[11] != 0]++;
    { v128 now_[16]; memcpy(now_, m + 0x100, 256); if (!skin) { now_[4] = v->vf[20]; now_[5] = v->vf[19]; } if (memcmp(now_, was, 6 * 16)) F.ctx++;
      if (memcmp(&now_[4], &was[4], 16)) F.fog++; if (memcmp(&now_[5], &was[5], 16)) F.tint++; memcpy(was, now_, 256); }
    F.off += m[0x110].f[0] != 0 || m[0x110].f[1] != 0; F.alpha += m[0x110].f[3] != 1; F.prims += (m[t].w[1] >> 14 & 1) && (m[t].w[1] >> 15 & 0x10f) == 0xc;
    F.face += fabsf(m[t].f[3]) == 1; 
    u32 used[8] = { 0 };
    for (u32 k = 0; k < n; k++) {
        const v128 *q = &m[(t + 1 + e * k)]; F.stz += q[1].f[2] == 1; F.posw += q[3].f[3] == 1;
        int ok = 1; for (int j = 0; j < 3; j++) ok &= q[2].f[j] >= 0 && q[2].f[j] <= 255 && q[2].f[j] == floorf(q[2].f[j]);
        for (int j = 0; j < 4; j++) if (q[2].f[j] > F.pmax) F.pmax = q[2].f[j];
        F.colr += ok; F.cola += q[2].f[3] >= 0 && q[2].f[3] <= 255 && q[2].f[3] == floorf(q[2].f[3]);
        if (skin) { int c = 0; float sw = 0; for (int j = 0; j < 4; j++) if (q[5].f[j] != 0) { c++; sw += q[5].f[j]; const u32 b = q[4].w[j] & 1023; if (b / 4 > F.maxbone) F.maxbone = b / 4; used[b / 4 >> 5] |= 1u << (b / 4 & 31); }
            if (c > 2) F.n3++; if (c == 2) F.two++; F.sumw += fabsf(sw - 1) < 1e-3f; const float l = q[0].f[0] * q[0].f[0] + q[0].f[1] * q[0].f[1] + q[0].f[2] * q[0].f[2]; F.nrm += fabsf(l - 1) < .02f; F.bign += l > 1.02f; }
    }
    if (skin) { u32 c = 0; int chg = 0; for (u32 b = 0; b < 256; b++) if (used[b >> 5] >> (b & 31) & 1) { c++; if (b < 64 && memcmp(&bw[b * 4], &m[b * 4], 64)) { chg = 1; memcpy(&bw[b * 4], &m[b * 4], 64); } } F.bonechg += chg; F.few[c < 7 ? c : 7]++; }
}
static void probe(const Vu *v, u32 pc) { static int on = -1; if (on < 0) on = getenv("FORME") != NULL; if (count && on) shapes(v, pc);
    if (count) { bones(v, pc); hist[pc & 2047]++; verts[pc & 2047] += v->mem[v->top & 1023].w[0] & 0x7fff; } }
/* PRONTI=1: gli stessi lotti dal pacchetto GIF e già pronti; i triangoli che arrivano al backend, vertice per vertice. */
static PkVertex *got[2]; static u32 ngot[2], room_[2]; static int side; static u8 rbuf[1 << 16]; static u32 rn;
static void cap_draw(const GsState *s, const GsVertex *v, u32 n) { (void)s; (void)v; (void)n; tags[3]++; }
static void cap_mesh(const GsState *s, const PkVertex *v, u32 n, const u16 *x, u32 ni, u32 lo, u32 hi) {
    (void)n; (void)s;
    if (ngot[side] + ni + 1 > room_[side]) got[side] = realloc(got[side], (room_[side] = room_[side] * 2 + ni + (1 << 20)) * sizeof(PkVertex));
    for (u32 k = 0; k < ni; k++) got[side][ngot[side]++] = v[x[k]];
    got[side][ngot[side]++] = (PkVertex){ .x = (float)lo, .y = (float)hi, .z = -1 };
}
static void cap_kick(const v128 *m, u32 a, u32 mask) { gif_kick(m, a, mask); }
static u8 *cap_ready(u32 n) { rn = n; return rbuf; }
static void cap_done(void) { gif_ready(rbuf, rn); }
static int ready_test(const u8 *keep, size_t used) {
    static const GsBackend cap = { .draw = cap_draw, .mesh = cap_mesh };
    g_backend = &cap; gs_reset();
    for (int t = 0; t < 4; t++) {                                /* il primo giro di ognuno scalda i registri del GS */
        side = t >> 1; ngot[side] = 0; g_vu_ready = side; vif1_state(0);
        g_gif_link = (GifLink){ gif_feed, cap_kick, NULL, side ? cap_done : NULL, side ? cap_ready : NULL };
        for (size_t p = 0; p < used;) { u32 k; memcpy(&k, keep + p, 4); vif1_feed(keep + p + 16, k); p += 16 + ((k + 15) & ~15u); }
        gs_flush();
    }
    float worst[7] = { 0 }; u32 differ[8] = { 0 }, limits = 0;
    for (u32 k = 0; k < ngot[0] && k < ngot[1]; k++) {
        const PkVertex *p = &got[0][k], *q = &got[1][k]; const float *x = &p->x, *y = &q->x;
        if (p->z == -1 || q->z == -1) { limits += memcmp(p, q, sizeof *p) != 0; continue; }
        for (int j = 0; j < 7; j++) if (x[j] != y[j]) { const float e = fabsf(x[j] - y[j]) / (j > 2 && j < 6 ? fmaxf(fabsf(x[j]), j == 3 ? 1e-9f : 1e-2f) : 1); differ[j]++; if (e > worst[j]) worst[j] = e; }
        differ[7] += memcmp(p->c, q->c, 4) != 0;
    }
    printf("vertici %u e %u, limiti diversi %u, lotti lenti %u\n", ngot[0], ngot[1], limits, tags[3]);
    static const char *const name[8] = { "x", "y", "z", "w", "u", "v", "nebbia", "colore" };
    for (int j = 0; j < 8; j++) printf("%s: diversi %u, al massimo %g\n", name[j], differ[j], j < 7 ? (double)worst[j] : 0);
    return 0;
}
int main(int n, char **a) {
    static u8 buf[16 << 20]; u32 h[2]; int fr = 0;
    FILE *f = n > 3 ? fopen(a[1], "rb") : NULL; if (!f) return 1;
    const int first = atoi(a[2]), last = atoi(a[3]), turns = n > 4 ? atoi(a[4]) : 1;
    g_vu_hand = !getenv("VUGEN"); { extern int g_vif_slow; g_vif_slow = getenv("VIFOLD") != NULL; } g_no_lots = 1;
    const u32 most = getenv("UNITI") ? (u32)atoi(getenv("UNITI")) : 0; u32 room8 = 0; size_t head = 0;      /* UNITI=N: i pezzi in messaggi fino a N byte, come nella coda della console; SPEZZA=N li taglia ogni N byte */
    const u32 cut = getenv("SPEZZA") ? (u32)atoi(getenv("SPEZZA")) : 0; const int chk = getenv("VUCHECK") != NULL, held = getenv("FERMI") != NULL;      /* FERMI: i pezzi restano dove sono, come nella lista letta sul posto */
    fp(); g_gif_link = (GifLink){ nofeed, kick, NULL, NULL, NULL }; vif1_reset();
    u8 *keep = NULL; size_t used = 0, room = 0;
    while (fread(h, 4, 2, f) == 2 && h[1] <= sizeof buf && fread(buf, 1, h[1], f) == h[1] && fr < last) {
        if (h[0] == 100) { fr++; continue; }
        if (h[0] != 1) continue;
        if (fr < first) { vif1_feed(buf, h[1]); continue; }
        if (cut && h[1] > cut) { for (u32 at = 0; at < h[1]; at += cut) { const u32 k = h[1] - at < cut ? h[1] - at : cut; if (used + k + 32 > room) keep = realloc(keep, room = room * 2 + k + 32 + (64 << 20)); memcpy(keep + used, &k, 4); memcpy(keep + used + 16, buf + at, k); used += 16 + ((k + 15) & ~15u); } continue; }
        if (most && room8 + h[1] <= most && room8) {
            if (used + h[1] + 48 > room) keep = realloc(keep, room = room * 2 + h[1] + 48 + (64 << 20));
            memcpy(keep + head + 16 + room8, buf, h[1]); room8 += h[1]; memcpy(keep + head, &room8, 4); used = head + 16 + ((room8 + 15) & ~15u); continue;
        }
        head = used; room8 = h[1];
        if (used + h[1] + 32 > room) keep = realloc(keep, room = room * 2 + h[1] + 32 + (64 << 20));
        memcpy(keep + used, &h[1], 4); memcpy(keep + used + 16, buf, h[1]); used += 16 + ((h[1] + 15) & ~15u);
    }
    vif1_state(1);
    if (getenv("PRONTI")) return ready_test(keep, used);
    for (int mode = 0; mode < 2; mode++) {                       /* prima le impronte e i conti, poi il tempo */
        double best = 1e9;
        for (int t = 0; t < (mode ? turns : 1); t++) {
            vif1_state(0); count = mode ? 0 : 2; g_vu_probe = mode ? NULL : probe; g_vu_check = !mode && chk;
            double t0 = now();
            for (size_t p = 0; p < used;) { u32 k; memcpy(&k, keep + p, 4); (held ? vif1_feed_held : vif1_feed)(keep + p + 16, k); p += 16 + ((k + 15) & ~15u); }
            vif1_release();
            t0 = now() - t0; if (t0 < best) best = t0;
        }
        if (mode) printf("%d vblank: %.3f ms l'uno\n", last - first, best * 1000 / (last - first));
        else {
            for (int k = 0; k < 2048; k++) if (hist[k]) printf("ingresso %3x: %7u avvii, %8u vertici\n", k, hist[k], verts[k]);
            printf("ossa a vertice: 0 %u, 1 %u (peso 1: %u), 2 %u, 3 %u, 4 %u; lotto piu lungo %u, tag strani %u, posti strani %u, scorrimento %u, alfa %u; vi8=0 %u, vi8=1 %u, 107 pieno %u, cull %u\n", nb[0], nb[1], ones, nb[2], nb[3], nb[4], biggest, eop, wrong, offs, alphas, tag7[0], tag7[1], tag7[2], tag7[3]);
            if (getenv("FORME")) { printf("FORME rigidi %u (%u vert) scheletro %u (%u) fumetto %u (%u) | st.z=1 %u pos.w=1 %u colore intero %u alfa intera %u | cambi contesto %u nebbia %u tinta %u | scorrimento %u alfa110 %u strisce ok %u verso+-1 %u cull %u/%u\n", F.rigid, F.vr, F.skin, F.vs, F.toon, F.vt, F.stz, F.posw, F.colr, F.cola, F.ctx, F.fog, F.tint, F.off, F.alpha, F.prims, F.face, F.cull[0], F.cull[1]);
                printf("FORME colore massimo %g, tinta %g %g %g %g, nebbia %g %g %g %g, spessore %g, scala uv %g %g %g\n", F.pmax, FM[0x105].f[0], FM[0x105].f[1], FM[0x105].f[2], FM[0x105].f[3], FM[0x104].f[0], FM[0x104].f[1], FM[0x104].f[2], FM[0x104].f[3], FM[0x106].f[0], FM[0x110].f[0], FM[0x110].f[1], FM[0x110].f[3]); printf("FORME ossa: cambi %u, massimo %u, vertici con 2 %u, 3+ %u, somma 1 %u, normale unitaria %u, più lunga %u; ossa a lotto:", F.bonechg, F.maxbone, F.two, F.n3, F.sumw, F.nrm, F.bign); for (int k = 0; k < 8; k++) printf(" %d:%u", k, F.few[k]); putchar('\n'); }
            printf("kick %u (%u brevi), %u quadword, impronta %016llx\nconfrontate %llu, diverse %llu, ripieghi %llu, interprete %llu\n", tags[0], tags[2], tags[1], (unsigned long long)hash, (unsigned long long)g_vu_checked, (unsigned long long)g_vu_diffs, (unsigned long long)g_vu_bails, (unsigned long long)g_vu_interp);
        }
    }
    return 0;
}
