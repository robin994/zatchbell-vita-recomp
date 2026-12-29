/* smooth.c: il gioco fa un passo ogni due vblank, lo schermo ne mostra uno in mezzo.
 *
 * Un pacchetto è una scena intera: vertici che non cambiano, e a parte le matrici che li portano a schermo. Per l'istante intermedio bastano le matrici,
 * a metà tra quelle della scena prima e le sue: né il gioco né la VU rifanno niente. Lo fa il thread GL, che ha margine.
 *
 * Ogni modello disegnato lascia un'etichetta: chi è (da dove vengono i suoi vertici) e con quali matrici. Una matrice si abbina a quella che nella scena
 * prima muoveva gli stessi modelli; se lo stesso modello c'è più volte (casse, ruote) vale la più vicina. Chi non trova la sua resta com'è. */
#include <math.h>
#include <string.h>
#include "smooth.h"

struct SmoothStats g_smoothed;
enum { TAGS = 6144, UNIS = 768, BONES_ALL = 3072 };                    /* di una scena, che può stare in più pacchetti */
typedef struct { PkTag tag[TAGS]; HwParams uni[UNIS]; float bone[BONES_ALL][3][4]; u32 ntag, nuni, nbone; int ok; } Scene;
static Scene two[2], *cur = &two[0], *old = &two[1];
#define was (*old)
static u16 wnext[TAGS], whead[2048];
static HwParams uni[UNIS]; static float bone[BONES_ALL][3][4];

static u32 bucket(u32 key) { return (key * 0x9e3779b1u) >> 21; }
void smooth_begin(void) { cur->ntag = cur->nuni = cur->nbone = 0; cur->ok = 1; }
void smooth_add(const Packet *p, SmoothBase *o) {
    o->uni = cur->nuni; o->bone = cur->nbone;
    if (!cur->ok || cur->ntag + p->ntag > TAGS || cur->nuni + p->nuni > UNIS || cur->nbone + p->nbone > BONES_ALL) { cur->ok = 0; return; }
    for (u32 k = 0; k < p->ntag; k++) {
        PkTag *g = &cur->tag[cur->ntag + k];
        *g = p->tag[k]; g->uni = (u16)(g->uni + o->uni); if (g->bone != 0xffff) g->bone = (u16)(g->bone + o->bone);
    }
    memcpy(cur->uni + o->uni, p->uni, p->nuni * sizeof *p->uni); memcpy(cur->bone + o->bone, p->bone, p->nbone * sizeof *p->bone);
    cur->ntag += p->ntag; cur->nuni += p->nuni; cur->nbone += p->nbone;
}
void smooth_end(void) {
    Scene *t = cur; cur = old; old = t;
    if (!was.ok) return;
    memset(whead, 0xff, sizeof whead);
    for (u32 k = was.ntag; k--;) { u16 *h = &whead[bucket(was.tag[k].key)]; wnext[k] = *h; *h = (u16)k; }
}
void smooth_cut(void) { old->ok = 0; }
/* Dove finisce il centro del modello: è ciò che distingue due copie. */
static void place(const HwParams *u, const float (*b)[3][4], const float *mid, float *o) {
    const float t[3] = { b ? b[0][0][3] : mid[0], b ? b[0][1][3] : mid[1], b ? b[0][2][3] : mid[2] };
    for (int k = 0; k < 4; k++) o[k] = u->u[0][k] * t[0] + u->u[1][k] * t[1] + u->u[2][k] * t[2] + u->u[3][k];
}
static float apart(const float *a, const float *b) {
    const float w = fabsf(a[3]) + fabsf(b[3]) + 1e-3f, x = a[0] - b[0], y = a[1] - b[1], z = (a[3] - b[3]) * 256;       /* pixel sullo schermo, e la distanza sulla stessa scala */
    return (x * x + y * y + z * z) / (w * w);
}
/* Che cosa ha fatto la telecamera: old = new * camera, uguale per tutto ciò che sta fermo. Lo dice un modello che c'è una volta sola; fra alcuni
 * si tiene quello che spiega meglio gli altri. */
static float camera[4][4]; static int still;
static int invert(const float (*m)[4], double o[4][4]) {
    double a[4][8]; for (int i = 0; i < 4; i++) for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i][j] : j - 4 == i;
    for (int c = 0; c < 4; c++) {
        int b = c; for (int i = c + 1; i < 4; i++) if (fabs(a[i][c]) > fabs(a[b][c])) b = i;
        if (fabs(a[b][c]) < 1e-9) return 0;
        for (int j = 0; j < 8; j++) { const double t = a[c][j]; a[c][j] = a[b][j]; a[b][j] = t; }
        const double k = 1 / a[c][c]; for (int j = 0; j < 8; j++) a[c][j] *= k;
        for (int i = 0; i < 4; i++) if (i != c) { const double f = a[i][c]; if (f != 0) for (int j = 0; j < 8; j++) a[i][j] -= f * a[c][j]; }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) o[i][j] = a[i][j + 4];
    return 1;
}
static void carry(const float (*m)[4], const float *a, float *o) { for (int k = 0; k < 4; k++) o[k] = a[0] * m[0][k] + a[1] * m[1][k] + a[2] * m[2][k] + a[3] * m[3][k]; }
static void camera_find(const Scene *p, const u16 *rank, const u16 *many) {
    enum { TRY = 6, ALL = 24 }; const PkTag *n[ALL], *o[ALL]; u32 c = 0, last = ~0u; int best = -1;
    still = 0;
    for (u32 k = 0; k < p->ntag && c < ALL; k++) {
        const PkTag *g = &p->tag[k], *w = NULL; if (rank[k] || many[k] != 1 || g->bone != 0xffff || g->uni == last) continue;
        u32 seen = 0; for (u32 q = whead[bucket(g->key)]; q != 0xffff; q = wnext[q]) if (was.tag[q].key == g->key) { w = &was.tag[q]; seen++; }
        if (seen != 1 || w->bone != 0xffff) continue;
        last = g->uni; n[c] = g; o[c++] = w;
    }
    for (u32 t = 0; t < c && t < TRY; t++) {
        const u32 i = t * c / (c < TRY ? c : TRY); double v[4][4]; float d[4][4]; int good = 0;
        if (!invert(p->uni[n[i]->uni].u, v)) continue;
        for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) { double x = 0; for (int k = 0; k < 4; k++) x += v[a][k] * was.uni[o[i]->uni].u[k][b]; d[a][b] = (float)x; }
        for (u32 k = 0; k < c; k++) { float a[4], q[4], g[4]; place(&p->uni[n[k]->uni], NULL, n[k]->mid, a); place(&was.uni[o[k]->uni], NULL, o[k]->mid, q); carry((const float (*)[4])d, a, g); good += apart(g, q) < 4; }
        if (good > best && good >= 2) { best = good; memcpy(camera, d, sizeof camera); still = 1; }
    }
}
/* Tante copie quante prima: valgono in ordine, il gioco le disegna quasi sempre nello stesso. Ma se una cassa entra in vista mentre un'altra esce il numero
 * resta uguale e l'ordine scala di un posto: una copia lontana sia da dov'è ora sia da dove la porterebbe la telecamera non è la sua, e si prende la più vicina. */
static const PkTag *match(const Scene *p, u32 at) {
    static u16 head[2048], next[TAGS], rank[TAGS], many[TAGS];
    if (!at) {
        memset(head, 0xff, sizeof head);
        for (u32 k = 0; k < p->ntag; k++) {                             /* quante volte c'è ogni modello, e a che punto è questa */
            u16 *h = &head[bucket(p->tag[k].key)]; u32 q = *h;
            while (q != 0xffff && p->tag[q].key != p->tag[k].key) q = next[q];
            if (q == 0xffff) { next[k] = *h; *h = (u16)k; many[k] = 1; rank[k] = 0; }
            else { rank[k] = many[q]++; many[k] = (u16)q; }             /* le copie ricordano dov'è la prima, che tiene il conto */
        }
        camera_find(p, rank, many);
    }
    const PkTag *g = &p->tag[at], *best = NULL;
    const u32 first = rank[at] ? many[at] : at, n = many[first];
    u32 seen = 0; const PkTag *same = NULL;
    for (u32 k = whead[bucket(g->key)]; k != 0xffff; k = wnext[k]) if (was.tag[k].key == g->key) { if (seen == rank[at]) same = &was.tag[k]; seen++; }
    if (!seen) return NULL;
    const float (*b)[3][4] = g->bone == 0xffff ? NULL : (const float (*)[3][4])&p->bone[g->bone];
    float near = 0, a[4], q[4], c[4];
    place(&p->uni[g->uni], b, g->mid, a);
    if (still) carry((const float (*)[4])camera, a, c);
#define FAR_(w_, d_) do { place(&was.uni[(w_)->uni], b ? (const float (*)[3][4])&was.bone[(w_)->bone] : NULL, (w_)->mid, q); d_ = apart(a, q); \
        if (still) { const float e_ = apart(c, q); if (e_ < d_) d_ = e_; } } while (0)
    float own = 1e30f;
    if (seen == n) {
        if (!same || (same->bone == 0xffff) != !b) return NULL;
        FAR_(same, own);
        if (n == 1 || own < 24 * 24) return same;
    }
    for (u32 k = whead[bucket(g->key)]; k != 0xffff; k = wnext[k]) {
        const PkTag *w = &was.tag[k];
        if (w->key != g->key || (w->bone == 0xffff) != !b || (best && w->uni == best->uni && w->bone == best->bone)) continue;
        float d; FAR_(w, d);
        if (!best || d < near) { best = w; near = d; }
    }
#undef FAR_
    if (still && !b && near > 64 * 64) return NULL;                         /* sono tutte altre: questa è appena comparsa */
    if (seen == n && own < 9 * near + 1) return same;                   /* nessuna è molto meglio: resta l'ordine */
    g_smoothed.swapped += seen == n && best != same;
    return best;
}
/* Tre assi: a metà strada si accorciano se tra i due passi hanno girato molto (ruote, bonus). Allora gli assi restano quelli nuovi e si sposta solo il centro. */
static int turned(const float *a, const float *b, int step, int n, float least) {
    float aa = 0, bb = 0, ab = 0;
    for (int k = 0; k < n; k++) { const float x = a[k * step], y = b[k * step]; aa += x * x; bb += y * y; ab += x * y; }
    return ab < least * sqrtf(aa * bb);
}
/* Lo stesso per una matrice che porta a schermo. I suoi assi sono già proiettati: ognuno contiene il centro dello schermo per la sua profondità, e quando
 * passa di traverso allo sguardo cambia segno anche se il modello è fermo e la telecamera curva appena (casse e turbo finivano altrove per un'immagine).
 * Si tolgono la profondità e le scale, e resta la rotazione vera. */
static void facing(const float (*m)[4], float (*o)[3]) {
    static const int I[3] = { 3, 0, 1 };
    for (int k = 0; k < 3; k++) {
        float v[3], n = 0; for (int j = 0; j < 3; j++) v[j] = m[j][I[k]];
        for (int q = 0; q < k; q++) { const float d = v[0] * o[0][q] + v[1] * o[1][q] + v[2] * o[2][q]; for (int j = 0; j < 3; j++) v[j] -= d * o[j][q]; }
        for (int j = 0; j < 3; j++) n += v[j] * v[j];
        n = n > 1e-12f ? 1 / sqrtf(n) : 0;
        for (int j = 0; j < 3; j++) o[j][k] = v[j] * n;
    }
}
static int swung(const float (*a)[4], const float (*b)[4]) {
    float x[3][3], y[3][3]; int s = 0;
    facing(a, x); facing(b, y);
    for (int j = 0; j < 3; j++) s |= turned(x[j], y[j], 1, 3, .9f);
    return s;
}
/* Un osso che gira (le ruote del kart): b = D a, con D una rotazione attorno a un asse che non passa per l'origine. A metà strada si fa la stessa
 * rotazione, attorno allo stesso asse, di una parte dell'angolo. 0 se D non è una rotazione. */
static int turn(const float (*a)[4], const float (*b)[4], float t, float (*c)[4]) {
    float i[3][3], d[3][4], r[3][3], ax[3];
    for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) i[k][j] = a[(j + 1) % 3][(k + 1) % 3] * a[(j + 2) % 3][(k + 2) % 3] - a[(j + 1) % 3][(k + 2) % 3] * a[(j + 2) % 3][(k + 1) % 3];
    const float det = a[0][0] * i[0][0] + a[0][1] * i[1][0] + a[0][2] * i[2][0];
    if (fabsf(det) < 1e-12f) return 0;
    for (int j = 0; j < 3; j++) {
        for (int k = 0; k < 3; k++) d[j][k] = (b[j][0] * i[0][k] + b[j][1] * i[1][k] + b[j][2] * i[2][k]) / det;
        const float len = d[j][0] * d[j][0] + d[j][1] * d[j][1] + d[j][2] * d[j][2];
        if (len < .9f || len > 1.1f) return 0;
    }
    for (int j = 0; j < 3; j++) d[j][3] = b[j][3] - d[j][0] * a[0][3] - d[j][1] * a[1][3] - d[j][2] * a[2][3];
    float cs = (d[0][0] + d[1][1] + d[2][2] - 1) / 2; cs = cs > 1 ? 1 : cs < -1 ? -1 : cs;
    const float f = acosf(cs); if (f < .01f || f > 3.1f) return 0;                             /* a mezzo giro l'asse non si ricava più */
    const float sn = 2 * sinf(f);
    ax[0] = (d[2][1] - d[1][2]) / sn; ax[1] = (d[0][2] - d[2][0]) / sn; ax[2] = (d[1][0] - d[0][1]) / sn;
#define ROT(m, f_) do { const float C = cosf(f_), Z = sinf(f_), O = 1 - C, x = ax[0], y = ax[1], z = ax[2]; \
    m[0][0] = C + x * x * O; m[0][1] = x * y * O - z * Z; m[0][2] = x * z * O + y * Z; m[1][0] = y * x * O + z * Z; m[1][1] = C + y * y * O; m[1][2] = y * z * O - x * Z; \
    m[2][0] = z * x * O - y * Z; m[2][1] = z * y * O + x * Z; m[2][2] = C + z * z * O; } while (0)
    const float along = d[0][3] * ax[0] + d[1][3] * ax[1] + d[2][3] * ax[2], k = sinf(f * t / 2) / sinf(f / 2);
    const float w[3] = { d[0][3] - along * ax[0], d[1][3] - along * ax[1], d[2][3] - along * ax[2] };
    float s[3];
    ROT(r, (t - 1) * f / 2);                                            /* spostarsi su un arco: la corda dell'arco più corto è girata di metà di quel che manca */
    for (int j = 0; j < 3; j++) s[j] = k * (r[j][0] * w[0] + r[j][1] * w[1] + r[j][2] * w[2]) + along * t * ax[j];
    ROT(r, t * f);
#undef ROT
    for (int j = 0; j < 3; j++) for (int q = 0; q < 4; q++) c[j][q] = r[j][0] * a[0][q] + r[j][1] * a[1][q] + r[j][2] * a[2][q] + (q == 3 ? s[j] : 0);
    return 1;
}
/* Per le prove: dove sta la telecamera nello spazio del modello (il punto che va in x = y = w = 0). */
static int eye(const float (*m)[4], float *e) {
    const float *a = m[0], *b = m[1], *c = m[2], *d = m[3]; static const int I[3] = { 0, 1, 3 };
#define A(i, j) ((j) == 0 ? a[I[i]] : (j) == 1 ? b[I[i]] : (j) == 2 ? c[I[i]] : -d[I[i]])
#define DET(p, q, r) (A(0, p) * (A(1, q) * A(2, r) - A(1, r) * A(2, q)) - A(0, q) * (A(1, p) * A(2, r) - A(1, r) * A(2, p)) + A(0, r) * (A(1, p) * A(2, q) - A(1, q) * A(2, p)))
    const float k = DET(0, 1, 2); if (fabsf(k) < 1e-12f) return 0;
    e[0] = DET(3, 1, 2) / k; e[1] = DET(0, 3, 2) / k; e[2] = DET(0, 1, 3) / k;
#undef DET
#undef A
    return 1;
}
int smooth_pose(float t, SmoothPose *o) {
    static u8 done[UNIS], bdone[BONES_ALL];
    const Scene *p = cur;
    static float before; float moved = 0; u32 seen = 0;                 /* di quanti pixel si sono spostati i modelli, in media, e nel passo prima */
    u32 found = 0, spun = 0, nb = 0, fb = 0, nw = 0; float way[128];
    if (!was.ok || !p->ok || !p->nuni) return 0;
    memcpy(uni, p->uni, p->nuni * sizeof *uni); memcpy(bone, p->bone, p->nbone * sizeof *bone);
    memset(done, 0, p->nuni); memset(bdone, 0, p->nbone);
    for (u32 k = 0; k < p->ntag; k++) {
        const PkTag *g = &p->tag[k];
        const int need_u = !done[g->uni], need_b = g->bone != 0xffff && !bdone[g->bone];
        if (k && !need_u && !need_b) continue;
        const PkTag *w = match(p, k);
        if (!w) continue;                                              /* appena comparso: resta dov'è. Spostarlo con la telecamera lascia indietro ciò che viaggia col kart (le fiamme del turbo) */
        if (need_u) {
            const float (*a)[4] = was.uni[w->uni].u, (*b)[4] = p->uni[g->uni].u; float (*c)[4] = uni[g->uni].u;
            const int s = swung(a, b);
            if (s) for (int i = 0; i < 4; i++) {                        /* c' = b' con il centro del modello a metà strada */
                float d = a[3][i] - b[3][i]; for (int j = 0; j < 3; j++) d += (a[j][i] - b[j][i]) * g->mid[j];
                c[3][i] = b[3][i] + d * (1 - t);
            } else for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) c[j][i] = a[j][i] + (b[j][i] - a[j][i]) * t;
            if (g_steps && nw < 128) { float e[3], f[3]; if (eye(a, e) && eye(b, f)) way[nw++] = sqrtf((e[0] - f[0]) * (e[0] - f[0]) + (e[1] - f[1]) * (e[1] - f[1]) + (e[2] - f[2]) * (e[2] - f[2])); }
            { float A[4], B[4];
              for (int i = 0; i < 4; i++) { A[i] = a[3][i]; B[i] = b[3][i]; for (int j = 0; j < 3; j++) { A[i] += a[j][i] * g->mid[j]; B[i] += b[j][i] * g->mid[j]; } }
              if (A[3] > 1 && B[3] > 1) { const float x = fabsf(A[0] / A[3] - B[0] / B[3]) + fabsf(A[1] / A[3] - B[1] / B[3]); moved += x < 400 ? x : 400; seen++; } }
            done[g->uni] = (u8)(1 + s); found++; spun += (u32)s;
        }
        if (need_b) {
            const u32 n = g[0].bone, m = w->bone;
            u32 left = 40; for (; left && (n + left > p->nbone || m + left > was.nbone); left--) { }
            for (u32 q = 0; q < left; q++) {
                if (q && bdone[n + q]) break;
                const float (*a)[4] = was.bone[m + q], (*b)[4] = p->bone[n + q]; float (*c)[4] = bone[n + q];
                int s = 0; for (int j = 0; j < 3; j++) s |= turned(&a[0][j], &b[0][j], 4, 3, .98f);
                if (!s || !turn(a, b, t, c)) for (int j = 0; j < 3; j++) for (int i = 0; i < 4; i++) c[j][i] = a[j][i] + (b[j][i] - a[j][i]) * t;
                bdone[n + q] = 1;
            }
            fb++;
        }
    }
    for (u32 k = 0; k < p->ntag; k++) nb += p->tag[k].bone != 0xffff && (!k || p->tag[k].bone != p->tag[k - 1].bone);
    g_smoothed.uni += p->nuni; g_smoothed.uni_found += found; g_smoothed.spun += spun; g_smoothed.bone += nb; g_smoothed.bone_found += fb;
    moved = seen ? moved / (float)seen : 0;
    for (u32 i = 1; i < nw; i++) for (u32 j = i; j && way[j - 1] > way[j]; j--) { const float x = way[j]; way[j] = way[j - 1]; way[j - 1] = x; }
    if (nw) g_smoothed.moved = way[nw / 2];                             /* prove (passi=N) */
    const int jump = moved > 60 && moved > 4 * before;                  /* tutto si sposta di colpo: un'altra inquadratura. Una telecamera veloce accelera, non salta */
    if (t * (float)g_smooth_steps < 1.5f) before = moved;               /* una volta per scena */
    if (found * 2 < p->nuni || spun * 2 > found || jump) { g_smoothed.cuts++; return 0; }          /* la telecamera è saltata, o è un'altra scena */
    g_smoothed.images++;
    o->uni = uni; o->bone = (const float (*)[3][4])bone;
    return 1;
}
