/* glplay.c: prova sul Mac del backend: dump -> frontend -> pacchetti -> OpenGL, a 960x544.
 * glplay DUMP CARTELLA [primo [passo [ultimo]]] */
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <time.h>
#include "runtime.h"
#include "gfx.h"
#include "lots.h"
#include "packet.h"
#include "smooth.h"
u64 g_vblanks;
#include "../runtime/pipe.h"
#include <pthread.h>
int g_frame_mode;                         /* pipe.c lo chiede: qui non c'è il ciclo del gioco */
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); }
void rt_fatal(Ctx *c, const char *f, ...) { va_list a; (void)c; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); exit(1); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static _Atomic int shots;
static const char *dir;
static _Atomic int fr;
static GLuint sfbo;
struct HostEvent { pthread_mutex_t m; pthread_cond_t c; int on; };
HostEvent *host_event_new(void) { HostEvent *e = calloc(1, sizeof *e); pthread_mutex_init(&e->m, NULL); pthread_cond_init(&e->c, NULL); return e; }
void host_event_set(HostEvent *e) { pthread_mutex_lock(&e->m); e->on = 1; pthread_cond_signal(&e->c); pthread_mutex_unlock(&e->m); }
void host_event_wait(HostEvent *e) { pthread_mutex_lock(&e->m); while (!e->on) pthread_cond_wait(&e->c, &e->m); e->on = 0; pthread_mutex_unlock(&e->m); }
typedef struct { void (*fn)(void *); void *a; } Start;
static void *tramp(void *p) { Start s = *(Start *)p; free(p); s.fn(s.a); return NULL; }
void host_thread(void (*fn)(void *), void *a, const char *name) { pthread_t t; Start *s = malloc(sizeof *s); (void)name; s->fn = fn; s->a = a; pthread_create(&t, NULL, tramp, s); }
void host_fp_mode(void) { u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); v |= 3u << 22 | 1u << 24; __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
void host_fp_vector(void) { u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); v = (v & ~(3ull << 22)) | 3u << 24; __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
u64 host_usec(void) { return (u64)(now() * 1e6); }
void gl_blit(int);
static u8 px[SCREEN_W * SCREEN_H * 4];
void gl_present(int n) {
    glBindFramebuffer(GL_FRAMEBUFFER, sfbo);
    gl_blit(n);
    static int from = -1, to, seen; const char *series = getenv("SERIE");        /* SERIE=a-b: tutte le immagini da a a b, una per una */
    if (series) { if (from < 0) sscanf(series, "%d-%d", &from, &to); if (++seen < from || seen > to) return; }
    else if (!shots) return;
    char f[400];
    int id = series ? seen : shots - 1;                                                  /* ogni scambio riscrive la foto: resta l'ultimo prima del vblank chiesto */
    glReadPixels(0, 0, SCREEN_W, SCREEN_H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    snprintf(f, sizeof f, "%s/g%05d.ppm", dir, id);
    FILE *o = fopen(f, "wb");
    fprintf(o, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    for (int y = SCREEN_H - 1; y >= 0; y--) for (int x = 0; x < SCREEN_W; x++) fwrite(&px[(y * SCREEN_W + x) * 4], 1, 3, o);
    fclose(o);
}
void host_gl_open(void) {
    CGLPixelFormatAttribute want[] = { kCGLPFAAccelerated, 0 };
    CGLPixelFormatObj pf; CGLContextObj cx; GLint np;
    GLuint t;
    if (CGLChoosePixelFormat(want, &pf, &np) || !pf || CGLCreateContext(pf, NULL, &cx)) { puts("niente OpenGL"); exit(1); }
    CGLSetCurrentContext(cx);
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SCREEN_W, SCREEN_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &sfbo); glBindFramebuffer(GL_FRAMEBUFFER, sfbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
}
_Atomic u32 g_panel_ver;
const u8 *panel_image(u32 v) { (void)v; return NULL; }
void *mem_ptr(u32 a, u32 n) { (void)a; (void)n; return NULL; }
Moving g_moving[MOVING]; u32 g_moving_n; _Atomic u32 g_cards_seen;
const u8 *hw_chain_piece(const u8 *d, u32 n) { (void)n; return d; }
void hw_chain_read(void) {}
void hw_chain_signal(void) {}
int g_dma_defer = 1, g_frame_limit = 60;
/* CATENA=1: come sulla console, i pezzi di un'immagine si leggono sul posto e quelli grandi stanno sempre allo stesso indirizzo. */
enum { HOME = 160 << 20, PIECES = 1 << 16, HOMES = 1 << 20 };
static u8 *home; static u32 home_at;
static struct { const u8 *d; u32 n; } piece[2][PIECES]; static u32 npiece[2];
static u8 *loose[2]; static u32 nloose[2];
static struct { u64 h; const u8 *d; u32 n; } homes[HOMES];
static const u8 *settle(const u8 *d, u32 n) {
    u64 h = 0xcbf29ce484222325ull ^ n;
    for (u32 k = 0; k + 8 <= n; k += 8) { u64 v; memcpy(&v, d + k, 8); h = (h ^ v) * 0x100000001b3ull; h ^= h >> 29; }
    u32 i = (u32)(h >> 40) % HOMES;
    while (homes[i].d && (homes[i].h != h || homes[i].n != n)) i = (i + 1) % HOMES;
    if (!homes[i].d) {
        static u32 used; if (home_at + n > HOME || used++ > HOMES / 2) return NULL;
        memcpy(home + home_at, d, n);
        homes[i].h = h; homes[i].n = n; homes[i].d = home + home_at; home_at += (n + 15) & ~15u;
    }
    return homes[i].d;
}
/* I lotti in fila come nella memoria del gioco: ognuno dietro la sua etichetta DMA. runs[] dice dove comincia, nel posto fermo, la fila che parte da quel pezzo. */
static const u8 *runs[2][PIECES]; static u16 run_n[2][PIECES];
static int lot_at(u32 a, u32 k, const u8 **d, u32 *n, u32 *used) {
    if (k >= npiece[a]) return 0;
    const u8 *p = piece[a][k].d; u32 w[2], z = piece[a][k].n; if (z < 8) return 0;
    memcpy(w, p, 8); if (w[0] || (w[1] & 0xff00ffff) != 0x6c008000) return 0;
    if (z == 8 && k + 1 < npiece[a]) { *d = piece[a][k + 1].d; *n = piece[a][k + 1].n; *used = 2; } else { *d = p + 8; *n = z - 8; *used = 1; }
    return *n == (w[1] >> 16 & 255) * 16 + 16;
}
static void make_runs(u32 a) {
    static u8 b[1 << 20];
    memset(run_n[a], 0, npiece[a] * sizeof **run_n);
    for (u32 k = 0; k < npiece[a];) {
        const u8 *d; u32 n, used, c = 0, z = 0, q = k;
        while (c < 1000 && z + 8192 < sizeof b && lot_at(a, q, &d, &n, &used)) { const u32 t[4] = { 1u << 28 | n / 16, 0, 0, 0x6c008000u | (n / 16 - 1) << 16 }; memcpy(b + z, t, 16); memcpy(b + z + 16, d, n); z += 16 + n; q += used; c++; }
        if (c > 1) { memset(b + z, 0, 16); z += 16;                  /* un fine: due file vicine nel posto fermo non sono una fila */
            const u8 *const o = settle(b, z); if (o) { runs[a][k] = o; run_n[a][k] = (u16)c; } }
        k = c ? q : k + 1;
    }
}
void vif1_chain(u32 a, const Moving *m, u32 n, void (*f)(void *, const u8 *, u32), int (*pair)(const u8 *, const u8 *, u32), void *u) {
    (void)m; (void)n;
    for (u32 k = 0; k < npiece[a]; k++) {
        if (pair && run_n[a][k]) {
            const u8 *t = runs[a][k]; const u32 c = run_n[a][k];
            for (u32 j = 0; j < c;) { const u32 skip = vif1_run(t); if (skip) { for (const u8 *e = t + skip; t < e; j++) { u32 w; memcpy(&w, t, 4); t += 16 + (w & 0xffff) * 16; } continue; }
                u32 w; memcpy(&w, t, 4); w = (w & 0xffff) * 16; if (!pair(t + 8, t + 16, w)) f(u, t + 8, 8 + w); t += 16 + w; j++; }
            for (u32 j = 0; j < c; j++) { const u8 *d; u32 z, used; lot_at(a, k, &d, &z, &used); k += used; }
            k--; continue;
        }
        if (pair && piece[a][k].n == 8 && k + 1 < npiece[a] && pair(piece[a][k].d, piece[a][k + 1].d, piece[a][k + 1].n)) { k++; continue; }
        f(u, piece[a][k].d, piece[a][k].n);
    }
}
int main(int n, char **a) {
    static u8 buf[16 << 20];
    FILE *f = n > 2 ? fopen(a[1], "rb") : NULL;
    int first = n > 3 ? atoi(a[3]) : 0, step = n > 4 ? atoi(a[4]) : 50, last = n > 5 ? atoi(a[5]) : 1 << 30;
    u32 h[2];
    if (!f) return 1;
    dir = a[2];
    host_fp_mode();
    g_upload_eager = getenv("EAGER") != NULL;
    { extern int g_vu_hand; g_vu_hand = !getenv("VUGEN"); }
    { extern int g_one_pass; extern int g_same; if (getenv("RIPETI")) g_same = 0; if (getenv("PASSATA")) g_one_pass = atoi(getenv("PASSATA")); }
    g_vu_ready = !getenv("PACCHETTI");
    { extern int g_no_rows, g_no_tiles; g_no_rows = getenv("NOFILE") != NULL; g_no_tiles = getenv("NOTESSERE") != NULL; }
    { extern int g_no_black; g_no_black = getenv("COLNERO") != NULL; }
    { extern int g_no_order; g_no_order = getenv("NOORDINE") != NULL; }
    { if (getenv("WIDE")) g_wide = atoi(getenv("WIDE")); }
    g_hw_off = getenv("HWOFF") != NULL; g_probe_log = getenv("SONDA") != NULL;
    { extern int g_no_alias; g_no_alias = getenv("NOALIAS") != NULL; }
    g_mesh_slow = getenv("SLOWMESH") != NULL; if (getenv("DOPPIO")) g_smooth = atoi(getenv("DOPPIO"));
    int lots = getenv("LOTTI") != NULL, chain = !lots && getenv("CATENA") != NULL; g_no_lots = !lots; g_no_banks = getenv("NOBANCHI") != NULL; g_no_quick = getenv("NOBREVE") != NULL; g_lot_check = getenv("LOTCHECK") != NULL; u32 cur = 0;
    { extern int g_quick_wide; if (getenv("LARGA")) { g_quick_wide = atoi(getenv("LARGA")) & 1; g_lot_min = atoi(getenv("LARGA")) & 2 ? LOT_MIN : 256; } }
    g_no_refs = getenv("NOREFS") != NULL; g_no_refs3 = getenv("NOREFS3") != NULL;
    { extern int g_pipe_hashing, g_no_late; g_pipe_hashing = getenv("IMPRONTA") != NULL; g_no_late = getenv("LATE") == NULL; }
    const int sure = getenv("IMPRONTA") != NULL;                          /* un pezzo alla volta: altrimenti quando un modello diventa fermo dipende dai tempi dei thread */
    home = aligned_alloc(64, HOME); loose[0] = malloc(32 << 20); loose[1] = malloc(32 << 20);
    g_stable_lo = home; g_stable_hi = home + HOME;
    pipe_start();
    double t0 = now();
    int from = getenv("FROM") ? atoi(getenv("FROM")) : 0; long back = 0;      /* i giri dopo il primo ripartono da quell'immagine */
    int again = getenv("REPEAT") ? atoi(getenv("REPEAT")) : 1;           /* più giri: per profilare */
const int all_home = getenv("ALLHOME") ? atoi(getenv("ALLHOME")) : 1 << 30;      /* da quel vblank stanno fermi anche i pezzi piccoli: il posto non basta per tutta la partita */
play:
    while (fread(h, 4, 2, f) == 2 && h[1] <= sizeof buf && fread(buf, 1, h[1], f) == h[1] && fr <= last) {
#define SEND() do { if (fr >= all_home) make_runs(cur); pipe_chain(cur); cur ^= 1; pipe_chain_wait(); npiece[cur] = nloose[cur] = 0; } while (0)
        if (chain && npiece[cur] && (h[0] == 2 || npiece[cur] == PIECES || nloose[cur] + h[1] + 16 > 32 << 20)) SEND();      /* le texture del canale 2 restano al loro posto tra le liste */
        if (h[0] == 1 && chain) {
            const u8 *d = h[1] >= (fr >= all_home ? 64 : 2048) ? settle(buf, h[1]) : NULL;
            if (!d) { memcpy(loose[cur] + nloose[cur], buf, h[1]); d = loose[cur] + nloose[cur]; nloose[cur] += (h[1] + 15) & ~15u; }
            piece[cur][npiece[cur]].d = d; piece[cur][npiece[cur]++].n = h[1];
        } else if (h[0] == 1) { const u8 *d = lots && h[1] >= g_lot_min && h[1] <= LOT_MAX ? settle(buf, h[1]) : NULL; pipe_feed(1, d ? d : buf, h[1]); if (d && sure) pipe_drain(); }
        else if (h[0] == 2) { const u8 *d = lots ? settle(buf, h[1] & ~15u) : NULL; pipe_feed(2, d ? d : buf, h[1] & ~15u); }
        else if (h[0] == 100) {
            u64 r[4]; memcpy(r, buf, 32);
            if (chain) SEND();
            { int left = fr <= first ? first - fr : (step - (fr - first) % step) % step;
              if (left == 40 || (left < 40 && !shots)) { pipe_drain(); shots = fr + left + 1; }
              pipe_vblank(r);
              if (!left) { pipe_drain(); shots = 0; } }
            fr++;
            { static int at = -1; extern u32 g_gs_log; extern int g_no_tiles; if (at < 0) at = getenv("GSLOGAT") ? atoi(getenv("GSLOGAT")) : 0;      /* i lotti di due vblank, vertici compresi */
              if (at && (fr == at || fr == at + 2)) { pipe_drain(); g_gs_log = fr == at ? 17 : 0; g_no_tiles = fr == at; } }
            if (from && fr == from && !back) { back = ftell(f); pipe_drain(); vif1_state(1); g_pipe = (struct PipeStats){ 0 }; }
        }
    }
    if (--again > 0) { if (back) { pipe_drain(); vif1_state(0); fseek(f, back, SEEK_SET); fr = from; } else rewind(f); goto play; }
    pipe_drain();
    { extern u32 g_pipe_hash; if (getenv("IMPRONTA")) printf("impronta del flusso %08x\n", g_pipe_hash); }
    printf("%d vblank in %.2f s: VU %.2f s, GS %.2f s, GL %.2f s, immagini %llu\n", fr, now() - t0, (double)g_pipe.vu / 1e6, (double)g_pipe.gs / 1e6, (double)g_pipe.gl / 1e6, (unsigned long long)g_pipe.frames);
    printf("celle nuove %u\n", g_rec.cells); printf("lotti %u, uniti %u, seconde passate %u, texture %u (%u MB), impronte %u, bersagli %u, draw GL %u, scene %u\n", g_rec.draws, g_rec.merged, g_rec.second, g_rec.textures, g_rec.texels >> 18, g_rec.hashes, g_rec.targets, g_gl.draws, g_gl.scenes);
    printf("immagini in attesa %u, blocchi scritti %u, copiate %u MB\n", g_images.taken, g_images.written, g_images.copied >> 20);
    { extern u64 g_vu_changes, g_vu_lookups, g_vu_kernel_runs, g_vu_bails, g_vu_static; printf("VU: programmi caricati %llu, kernel cercati %llu, eseguiti %llu, avvii %llu, ripieghi %llu\n", g_vu_changes, g_vu_lookups, g_vu_kernel_runs, g_vu_static, g_vu_bails); }
    printf("riferimenti %u, copiate %u (%u MB); canale 2: %u, %u (%u MB)\n", g_refs.refs, g_refs.sent, g_refs.bytes >> 20, g_refs3.refs, g_refs3.sent, g_refs3.bytes >> 20);
    printf("pezzi fermi %u, vertici riusati %u volte, lotti convertiti %u (%u vertici), banchi riusati %u, cambiati %u, instabili %u, senza posto %u, dipinti %u, controllati %u di cui sbagliati %u, strada breve %u, riscritti %u\n", g_lots.still, g_lots.hits, g_lots.built, g_lots.verts, g_lots.recycled, g_lots.changed, g_lots.changing, g_lots.full, g_lots.painted, g_lots.checked, g_lots.wrong, g_lots.quick, g_lots.written);
    printf("ZLOTS lotti %u, vertici %u, convertiti %u, cambiati %u, rifiutati %u, senza posto %u, costanti %u, ossa %u, tavolozze %u, file %u, tratti %u, saltate %u, imparate %u\n", g_zlots.hits, g_zlots.verts, g_zlots.built, g_zlots.changed, g_zlots.refused, g_zlots.full, g_zlots.params, g_zlots.bones, g_zlots.palettes, g_zlots.runs, g_zlots.pieces, g_zlots.rows, g_zlots.learnt);
    printf("catene alla GPU %u, vertici %u, costanti nuove %u\n", g_chains.lots, g_chains.verts, g_chains.fresh);
    printf("intermedie %u, stacchi %u, matrici %u trovate %u (girate %u), ossa %u trovate %u, riabbinate %u\n", g_smoothed.images, g_smoothed.cuts, g_smoothed.uni, g_smoothed.uni_found, g_smoothed.spun, g_smoothed.bone, g_smoothed.bone_found, g_smoothed.swapped);
    printf("vertici nativi %u, lenti %u\n", g_gfx.fast, g_gfx.slow);
    return 0;
}
