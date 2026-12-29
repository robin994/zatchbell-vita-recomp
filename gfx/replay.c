/* replay.c: rifà la grafica da un dump (cnk --dump). replay DUMP CARTELLA [primo [passo [ultimo]]]
 * I canali 100 e 101 del dump segnano i vblank con PMODE, DISPFB, DISPLAY. */
#include "runtime.h"
#include "gfx.h"
#include "vu.h"
#include <time.h>
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); }
void rt_fatal(Ctx *c, const char *f, ...) { va_list a; (void)c; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); exit(1); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void fp(void) { u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); v |= 3u << 22 | 1u << 24; __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
static int WARM = 40;                 /* vblank disegnati prima di quello scelto: due immagini intere */
static u32 vhash = 0x811c9dc5u;
static int hashing;
static void skip(const GsState *s, const GsVertex *v, u32 n) {      /* non disegna; se serve, impronta dei vertici (senza i -0) */
    (void)s;
    static FILE *vd; static int vi; if (!vi++ && getenv("VDUMP")) vd = fopen(getenv("VDUMP"), "wb"); if (vd) fwrite(v, sizeof *v, n, vd);
    if (hashing) for (u32 k = 0; k < n; k++) { u32 w[8]; memcpy(w, &v[k], 32); for (int j = 0; j < 8; j++) if (w[j] != 0x80000000u) vhash = (vhash ^ w[j]) * 0x01000193u; }
}
static const GsBackend none = { .draw = skip };
int main(int n, char **a) {
    static u8 buf[16 << 20];
    FILE *f = n > 2 ? fopen(a[1], "rb") : NULL;
    int first = n > 3 ? atoi(a[3]) : 0, stepn = n > 4 ? atoi(a[4]) : 50, last = n > 5 ? atoi(a[5]) : 1 << 30, fr = 0;
    u32 h[2];
    u64 hprims = 0;
    double t0 = now(), busy = 0;
    extern u32 g_gs_log;
    u32 log = getenv("GSLOG") ? (u32)atoi(getenv("GSLOG")) : 0;       /* 1 lotti del fotogramma `first`, 2 trasferimenti */
    g_gs_log = log & 2;
    int chk = getenv("VUCHECK") ? atoi(getenv("VUCHECK")) : -1; g_vu_slow = getenv("VUSLOW") != NULL; g_vu_hand = !getenv("VUGEN");
    if (!f) return 1;
    hashing = getenv("HASH") != NULL; g_probe_log = getenv("SONDA") != NULL;
    g_upload_eager = getenv("EAGER") != NULL;
    g_unpack_slow = g_upload_slow = getenv("SLOWPATH") != NULL;
    fp(); if (getenv("WARM")) WARM = atoi(getenv("WARM")); if (first > WARM) g_backend = &none; gs_reset(); vif1_reset();
    while (fread(h, 4, 2, f) == 2 && h[1] <= sizeof buf && fread(buf, 1, h[1], f) == h[1] && fr <= last) {
        if (h[0] == 1) { double t = now(); vif1_feed(buf, h[1]); busy += now() - t; }
        else if (h[0] == 2) gif_feed(3, buf, h[1] / 16);
        else if (h[0] == 100) {
            u64 r[4]; char p[512];
            memcpy(r, buf, 32);
            gs_frame(r[0], r[1], r[2], r[3]);
            if (fr >= first && (fr - first) % stepn == 0) {
                snprintf(p, sizeof p, "%s/f%05d.ppm", a[2], fr);
                int e = soft_dump(p, r[1], r[2]);
                printf("vblank %d: prim %u lotti %u kick %u mscal %u trasf %u (%u KB) %s fb %llx disp %llx pmode %llx\n", fr, g_gfx.prims, g_gfx.batches, g_gfx.kicks, g_gfx.mscal,
                       g_gfx.uploads, g_gfx.upload_bytes >> 10, e ? "-" : p, (unsigned long long)r[1], (unsigned long long)r[2], (unsigned long long)r[0]);
            }
            if (getenv("HASH") && fr % 50 == 0) {               /* impronta della memoria GS: due percorsi devono dare la stessa */
                u32 x = 0x811c9dc5u, w;
                for (u32 k = 0; k < GS_MEM; k += 4) { memcpy(&w, g_vram + k, 4); x = (x ^ w) * 0x01000193u; }
                printf("impronta %d %08x vertici %08x\n", fr, x, vhash);
            }
            hprims += g_gfx.prims; memset(&g_gfx, 0, sizeof g_gfx);
            fr++;
            if (chk >= 0 && fr >= chk) g_vu_check = 1;         /* confronto da quel fotogramma in poi */
            g_gs_log = (log & 2) | (fr >= first && fr < first + 4 ? log & 29 : 0);
            /* si disegnano solo i fotogrammi chiesti e i WARM prima */
            g_backend = fr + WARM >= first && (fr + WARM - first) % stepn <= WARM ? &soft_backend : &none;
        }
    }
    printf("%d vblank in %.2f s, grafica %.2f s, cicli VU %llu\n", fr, now() - t0, busy, (unsigned long long)g_vu_cycles);
    printf("primitive %llu\n", (unsigned long long)hprims);
    printf("VU: ricompilate %llu, interpretate %llu, ripieghi %llu, confrontate %llu, diverse %llu\n", (unsigned long long)g_vu_static, (unsigned long long)g_vu_interp, (unsigned long long)g_vu_bails, (unsigned long long)g_vu_checked, (unsigned long long)g_vu_diffs);
    return 0;
}
