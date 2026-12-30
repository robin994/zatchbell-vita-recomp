/* host_posix.c: esecuzione senza video su macOS/Linux, per portare avanti il gioco
 * e per le prove. zatch [opzioni] ELF ISO */
#ifdef GUEST_SEEN
static void seen_save(void);
#define SEEN_SAVE() seen_save()
#else
#define SEEN_SAVE() (void)0
#endif
void model_test_report(void);
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "runtime.h"
#include "lang.h"
#include "../gfx/gfx.h"
#include "keys.h"
#include "frame.h"
#include "../gfx/lots.h"
#ifdef GUEST_EDGES
static void edges_out(void);
#define QUIT(n) do { diff_report(); model_test_report(); SEEN_SAVE(); edges_out(); _exit(n); } while (0)
#else
#define QUIT(n) do { diff_report(); model_test_report(); SEEN_SAVE(); _exit(n); } while (0)
#endif

struct HostEvent { pthread_mutex_t m; pthread_cond_t c; int on; };
HostEvent *host_event_new(void) { HostEvent *e = calloc(1, sizeof *e); pthread_mutex_init(&e->m, NULL); pthread_cond_init(&e->c, NULL); return e; }
void host_event_set(HostEvent *e) { pthread_mutex_lock(&e->m); e->on = 1; pthread_cond_signal(&e->c); pthread_mutex_unlock(&e->m); }
void host_event_wait(HostEvent *e) { pthread_mutex_lock(&e->m); while (!e->on) pthread_cond_wait(&e->c, &e->m); e->on = 0; pthread_mutex_unlock(&e->m); }
typedef struct { void (*fn)(void *); void *arg; } Start;
static void *trampoline(void *p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return NULL; }
void host_thread(void (*fn)(void *), void *a, const char *name) {
    pthread_t t; pthread_attr_t at; Start *s = malloc(sizeof *s);
    (void)name;
    s->fn = fn; s->arg = a;
    pthread_attr_init(&at); pthread_attr_setstacksize(&at, 4 << 20);
    pthread_create(&t, &at, trampoline, s);
}
void host_fp_mode(void) {
#if defined(__aarch64__)
    u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    v |= 3u << 22 | 1u << 24;                       /* verso zero, flush-to-zero */
    __asm__ volatile("msr fpcr, %0" :: "r"(v));
#else
#error "manca host_fp_mode per questa CPU"
#endif
}
void host_fp_vector(void) { u64 v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); v = (v & ~(3ull << 22)) | 3u << 24; __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
u64 host_usec(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000 + (u64)t.tv_nsec / 1000; }
void host_wake(void) {}
static int like_vita;                                 /* prove: conferme e attese come le fa la Vita, --vita */
int host_idle(void) {                               /* senza video il tempo non si aspetta */
    if (!like_vita) return 1;
    if (hw_gs_early_ack()) return 0;
    for (int k = 0; k < 400 && !g_irq; k++) usleep(20);
    return 0;
}

static u64 t0;
static volatile u64 progress;       /* ultimo segno di vita: riga di registro o DMA grafico */
static int stall_s = 3;
void host_alive(void) { progress = host_usec(); }
void host_log_flush(void) {}
void rt_log(const char *fmt, ...) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    va_list ap;
    pthread_mutex_lock(&m);
    progress = host_usec();
    printf("[%7.3f %5llu] ", (double)(host_usec() - t0) / 1e6, (unsigned long long)g_vblanks);
    va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    putchar('\n');
    pthread_mutex_unlock(&m);
}

/* Grafica: per ora si contano e si possono salvare i pacchetti */
static FILE *dump; static u64 dump_from;                              /* --dal N: il dump comincia lì (per guardare i pacchetti: replay vuole tutto) */
static u64 feed_bytes[3];
/* --texture: il confronto a campione delle texture del canale 2 (runtime/pipe.c), rifatto qui contro il contenuto intero. */
static int tex_test; static u32 tx_sent, tx_ref, tx_miss, tx_new, tx_size[8];
static void tex_check(const u8 *d, u32 n) {
    static struct { const u8 *d; u32 n, turn, late; u8 *was; } t[4096]; static u32 logged;
    if (n < 1024 || d < g_ram || d >= g_ram + RAM_SIZE) return;
    u32 i = (u32)((uintptr_t)d >> 4) * 0x9e3779b1u >> 20; while (t[i].d && (t[i].d != d || t[i].n != n)) i = (i + 1) & 4095;
    tx_sent++;
    if (!t[i].d) { t[i].d = d; t[i].n = n; t[i].was = malloc(n); memcpy(t[i].was, d, n); return; }
    const u32 p = 1 + t[i].turn++ % 15; int same = 1;
    for (u32 k = 0; k + 32 <= n; k += 32) if ((k / 32 % 16 == 0 || k / 32 % 16 == p) && memcmp(d + k, t[i].was + k, 32)) same = 0;
    if (!same) { tx_new++; memcpy(t[i].was, d, n); t[i].turn = 0; t[i].late = 0; return; }
    tx_ref++;
    u32 df = 0; for (u32 k = 0; k < n; k += 16) df += memcmp(d + k, t[i].was + k, 16) != 0;
    if (df) { tx_miss++; tx_size[n >= 65536 ? 7 : n >= 16384 ? 4 : n >= 8192 ? 3 : n >= 4096 ? 2 : n >= 2048 ? 1 : 0]++; if (!t[i].late++ && logged++ < 24) rt_log("TEXTURE %08x di %u byte: %u diversi e non visti", (u32)(d - g_ram), n, df * 16); }
}
static u32 slow_us, slow_n, slow_x = 1;
void __attribute__((weak)) gfx_feed(int ch, const u8 *d, u32 n) {
    static int first[3];
    if (!first[ch]++) rt_log("grafica: primo pacchetto sul canale %d (%u byte)", ch, n);
    feed_bytes[ch] += n;
    progress = host_usec();
    if (slow_us && ch == 1 && !(++slow_n & 63)) { slow_x = slow_x * 1103515245u + 12345u; usleep(slow_x >> 8 & 1 ? 0 : (slow_x >> 9) % slow_us); }      /* --lento: la logica ci mette di più, a caso */
    if (tex_test && ch == 2) tex_check(d, n);
    if (like_vita && ch == 1) d = hw_gs_early(d, n);
    if (dump && g_vblanks >= dump_from) { u32 h[2] = { (u32)ch, n }; fwrite(h, 4, 2, dump); fwrite(d, 1, n, dump); }
    if (ch == 1) vif1_feed(d, n); else if (ch == 2) gif_feed(3, d, n / 16);      /* senza disegnare: servono i segnali del GS */
}
static void no_draw(const GsState *s, const GsVertex *v, u32 n) { (void)s; (void)v; (void)n; }
static const GsBackend no_backend = { .draw = no_draw };
void __attribute__((weak)) gfx_dma_end(int ch, u32 q) { (void)ch; (void)q; }
/* Prova di --catena: le ultime 64 liste spedite si rileggono 1, 2, 4, 8, 12, 16, 24 e 32 liste dopo; se un byte è cambiato, un altro thread rimasto indietro
 * di tanto avrebbe letto quello sbagliato. */
enum { KEEP = 64, LAGS = 8 };
extern u32 g_last_call; static u32 cur_ra(void) { return g_last_call; }
static int chain_test; static u32 chain_n, chain_bad, chain_rot[LAGS], chain_seen[LAGS]; static const u32 chain_lag[LAGS] = { 1, 2, 4, 8, 12, 16, 24, 32 };
static struct Sent { u32 n, room, vb, flip; struct Piece { const u8 *d; u32 n, h; } *p; } sent[KEEP];
static u32 sum(const u8 *d, u32 n) { u32 h = 0x811c9dc5u; for (u32 k = 0; k + 4 <= n; k += 4) { u32 w; memcpy(&w, d + k, 4); h = (h ^ w) * 0x01000193u; h ^= h >> 15; } return h; }
static void chain_note(void *u, const u8 *d, u32 n) {
    struct Sent *s = u;
    if (s->n == s->room) s->p = realloc(s->p, (s->room = s->room * 2 + 64) * sizeof *s->p);
    s->p[s->n++] = (struct Piece){ d, n, sum(d, n) };
}
static void chain_verify(void) {
    for (int l = 0; l < LAGS; l++) if (chain_n >= chain_lag[l]) {
        const struct Sent *s = &sent[(chain_n - chain_lag[l]) % KEEP]; u32 bad = 0, at = 0;
        for (u32 k = 0; k < s->n; k++) if (sum(s->p[k].d, s->p[k].n) != s->p[k].h) { if (!bad++) at = k;
            if (l == 0 && getenv("ROTTI")) fprintf(stderr, "ROTTO %u %x %u\n", (u32)g_vblanks, (u32)(s->p[k].d - g_ram), s->p[k].n); }      /* ROTTI=1: ogni pezzo che il gioco cambia prima della lista dopo */
        chain_seen[l]++; chain_rot[l] += bad != 0;
        if (bad && chain_lag[l] <= 8 && chain_bad++ < 12) rt_log("CATENA %u, %u dopo: %u pezzi cambiati su %u, il primo a %x (%u byte)", chain_n - chain_lag[l], chain_lag[l], bad, s->n, (u32)(s->p[at].d - g_ram), s->p[at].n);
    }
}
int __attribute__((weak)) gfx_chain(u32 tadr) {
    if (!chain_test) return 0;
    if (g_vblanks > (getenv("ROTTI") ? 0 : 3700)) {
        chain_verify();
        struct Sent *s = &sent[chain_n++ % KEEP]; s->n = 0;
        static Moving mv[KEEP][MOVING]; Moving *m = mv[(chain_n - 1) % KEEP]; const u32 nm = getenv("SENZACOPIE") ? 0 : g_moving_n;      /* come pipe_chain */
        g_moving[0].size = g_cards_seen;
        for (u32 k = 0; k < nm; k++) { u8 *c = realloc((void *)(uintptr_t)m[k].copy, g_moving[k].size + 16); m[k] = (Moving){ g_moving[k].at, g_moving[k].size, c }; memcpy(c, mem_ptr(m[k].at, m[k].size), m[k].size); }
        vif1_chain(tadr, m, nm, chain_note, NULL, s);
        if (getenv("FERMEZZA") && g_vblanks > 4700) {            /* quanta geometria resta uguale: stesso posto, stesso contenuto, contenuto altrove */
            static struct Known { u32 at, h, list; } known[1 << 18]; static u32 bulk[1 << 20]; static u32 tot[6], lists, hist[8]; static u64 by[6];
            lists++;
            for (u32 k = 0; k < s->n; k++) { const struct Piece *p = &s->p[k];
                if (p->n < 256) { tot[3]++; by[3] += p->n; continue; }
                const u32 at = (u32)(p->d - g_ram), slot = (at >> 2) * 2654435761u >> 14; struct Known *w = &known[slot];
                u32 *b = &bulk[(p->h * 2654435761u) >> 12]; const int seen = *b == p->h; *b = p->h;
                const int c = w->at == at && w->h == p->h ? 0 : seen ? 1 : 2;
                *w = (struct Known){ at, p->h, lists }; tot[c]++; by[c] += p->n; }
            if (lists % 100 == 0) { rt_log("FERMEZZA: a lista, stesso posto e contenuto %u pezzi %llu KB, contenuto già visto altrove %u, %llu KB, nuovi %u, %llu KB, piccoli %u, %llu KB", tot[0] / 100, by[0] / 102400, tot[1] / 100, by[1] / 102400, tot[2] / 100, by[2] / 102400, tot[3] / 100, by[3] / 102400); memset(tot, 0, sizeof tot); memset(by, 0, sizeof by); }
        }
        if (getenv("ROTTI")) fprintf(stderr, "LISTA %u %x %u ra %x\n", (u32)g_vblanks, tadr, s->n, cur_ra());
    }
    return 0;                                         /* e poi come sempre, a pezzi */
}
int __attribute__((weak)) gfx_chain_done(void) { return 1; }
void __attribute__((weak)) gfx_memory_wait(void) {}
void model_test_report(void) { if (tex_test) rt_log("texture del canale 2: %u, per riferimento %u di cui cambiate %u (1K %u, 2K %u, 4K %u, 8K %u, 16K %u, 64K %u), nuove %u", tx_sent, tx_ref, tx_miss, tx_size[0], tx_size[1], tx_size[2], tx_size[3], tx_size[4], tx_size[7], tx_new); }
void __attribute__((weak)) gfx_chain_wait(void) {}
static u64 max_vblank = ~0ull;
extern u32 g_pad_buttons, g_pad2_buttons; extern int g_pad2_on;
static const char *peek_way[8];                       /* IND>SPOST>...:BYTE: a ogni '>' segue il puntatore */
static u32 peek[16], npeek;                       /* --peek IND:BYTE, scritto alla fine */
static void show_peek(void) {
    for (u32 k = 0; k < npeek; k += 2) {
        char *q;
        u32 a = (u32)strtoul(peek_way[k / 2], &q, 16);
        while (*q == '>') { u32 *w = mem_ptr(a, 4); a = (w ? *w : 0) + (u32)strtoul(q + 1, &q, 16); }
        peek[k] = a; peek[k + 1] = *q == ':' ? (u32)strtoul(q + 1, NULL, 16) : 16;
    }
    for (u32 k = 0; k < npeek; k += 2)
        for (u32 o = 0; o < peek[k + 1]; o += 16) printf("%08x: %08x %08x %08x %08x\n", peek[k] + o, R32(peek[k] + o), R32(peek[k] + o + 4), R32(peek[k] + o + 8), R32(peek[k] + o + 12));
}
static const char *ram_file;                      /* --ram FILE: la memoria alla fine, per confrontare due corse */
int __attribute__((weak)) pipe_room(void) { return 1; }
extern u64 g_interp_count;
void host_nap(void) { usleep(500); }
static void dump_screen(void) {
    if (dump) {                                     /* due circuiti: vale quello acceso in PMODE */
        u64 pm = hw_gs(0), r[4] = { pm, hw_gs((pm & 2) ? 0x90 : 0x70), hw_gs((pm & 2) ? 0xa0 : 0x80), hw_gs(0xe0) };
        u32 h[2] = { 100, 32 };
        fwrite(h, 4, 2, dump); fwrite(r, 1, 32, dump);
    }
}
void __attribute__((weak)) gfx_image(void) { dump_screen(); }
/* Prove. ISTANTI=CARTELLA:v,v,...: la RAM a quei vblank. SCRIVI=ind:byte:valore:da-a[:se],...: tiene un valore in memoria (hex) tra due vblank; con "se" solo dove ora non è zero. */
static void test_hooks(void) {
    static int set; static char dir[300]; static u32 at[64], nat; static struct { u32 a, n, v, from, to, cond; } pk[32]; static u32 npk;
    if (!set++) {
        char *e = getenv("ISTANTI"); if (e) { char *b = strdup(e), *c = strchr(b, ':'); if (c) { *c = 0; snprintf(dir, sizeof dir, "%s", b); for (char *t = strtok(c + 1, ","); t && nat < 64; t = strtok(NULL, ",")) at[nat++] = (u32)atoi(t); } }
        e = getenv("SCRIVI"); if (e) for (char *t = strtok(strdup(e), ","); t && npk < 32; t = strtok(NULL, ",")) { u32 c = 0; if (sscanf(t, "%x:%u:%x:%u-%u:%u", &pk[npk].a, &pk[npk].n, &pk[npk].v, &pk[npk].from, &pk[npk].to, &c) >= 5) pk[npk++].cond = c; }
    }
    for (u32 k = 0; k < npk; k++) if (g_vblanks >= pk[k].from && g_vblanks <= pk[k].to) { u8 *m = g_ram + (pk[k].a & (RAM_SIZE - 1)); u32 now = 0; memcpy(&now, m, pk[k].n); if (!pk[k].cond || now) memcpy(m, &pk[k].v, pk[k].n); }
    for (u32 k = 0; k < nat; k++) if (g_vblanks == at[k]) { char f[400]; snprintf(f, sizeof f, "%s/ram.%05u", dir, at[k]); FILE *o = fopen(f, "wb"); if (o) { fwrite(g_ram, 1, RAM_SIZE, o); fclose(o); } }
}
void __attribute__((weak)) gfx_vblank(void) {
    const u32 on = keys_now();
    g_pad_buttons = 0xffff & ~on; g_pad2_buttons = 0xffff & ~(on >> 16);
    static int two = -1; if (two < 0) two = getenv("PAD2") != NULL; g_pad2_on = two;
    test_hooks();
    g_tick_us = host_usec();
    if (!g_frame_smooth || g_vblanks < 200) dump_screen();
    if (g_vblanks >= max_vblank) {
        if (chain_test) for (int l = 0; l < LAGS; l++) rt_log("catene rilette %u dopo: %u, cambiate %u", chain_lag[l], chain_seen[l], chain_rot[l]);
        rt_log("fine: %llu vblank, VIF1 %llu DMA %llu qw, GIF %llu DMA %llu qw", (unsigned long long)g_vblanks,
               (unsigned long long)g_dma_count[1], (unsigned long long)g_dma_qwords[1], (unsigned long long)g_dma_count[2], (unsigned long long)g_dma_qwords[2]);
        rt_log("eventi dei timer salvati: %u", g_timer_saved);
        { extern void kernel_where(void); kernel_where(); }
        rt_log("passi %llu, disegnati %llu, persi %llu", (unsigned long long)g_frame.steps, (unsigned long long)g_frame.drawn, (unsigned long long)g_frame.late);
        frame_report();
        show_peek();
        if (g_frame_trace) fflush(g_frame_trace);
        if (ram_file) { FILE *f = fopen(ram_file, "wb"); if (f) { fwrite(g_ram, 1, RAM_SIZE, f); fclose(f); } }
        fflush(NULL);
        QUIT(0);
    }
}
void kernel_request_vblank(void);
static int tick_us = 2000;
static u64 real_from = ~0ull;            /* --reale N: da quel vblank in poi 50 Hz veri, per misurare la cadenza */
/* Prove, --ritardo US: i segnali del GS arrivano da un altro thread e in ritardo, come sulla Vita. */
static u32 lag_us; static struct { u32 r; u64 v, at; } late_ev[4096]; static u32 le_in, le_out;
static void late_event(u32 r, u64 v) {
    u32 k = le_in;
    while (k - __atomic_load_n(&le_out, __ATOMIC_ACQUIRE) >= 4096) usleep(50);
    late_ev[k % 4096].r = r; late_ev[k % 4096].v = v; late_ev[k % 4096].at = host_usec() + (u32)arc4random_uniform(lag_us);
    __atomic_store_n(&le_in, k + 1, __ATOMIC_RELEASE);
}
static void *late_thread(void *p) {
    (void)p;
    for (;;) {
        u32 k = le_out;
        if (k == __atomic_load_n(&le_in, __ATOMIC_ACQUIRE) || host_usec() < late_ev[k % 4096].at) { usleep(20); continue; }
        hw_gs_event(late_ev[k % 4096].r, late_ev[k % 4096].v);
        __atomic_store_n(&le_out, k + 1, __ATOMIC_RELEASE);
    }
    return NULL;
}
static void *ticker(void *p) { (void)p; for (;;) { u64 n = g_vblanks; usleep(g_frame_lockstep ? 200000 : (useconds_t)(g_vblanks >= real_from ? 1000000 / g_hz : tick_us));
        if (!g_frame_lockstep) kernel_request_vblank();
        else if (n == g_vblanks) { rt_log("prova a passo fisso: nessuno aspetta il vblank, lo mando io"); kernel_request_vblank(); }
        if ((s64)(host_usec() - progress) > (s64)stall_s * 1000000) { rt_log("nessun progresso da %d s: chiudo", stall_s); { extern void kernel_where(void); kernel_where(); } fflush(NULL); exit(4); } } return NULL; }
void diff_setup(int calls);
static void on_alarm(int s) { (void)s; rt_log("tempo scaduto a %llu vblank", (unsigned long long)g_vblanks); fflush(NULL); QUIT(3); }

#ifdef GUEST_EDGES
/* Prove: chiamate tra funzioni del gioco dal vblank EDGES_FROM, scritte alla fine in EDGES (chi, chi viene chiamato, quante volte). */
u32 g_prof;
static struct { u32 a, b; u64 n; } edge[1 << 20];
void prof_edge(u32 a, u32 b) {
    static u32 from = ~0u;
    if (from == ~0u) from = getenv("EDGES_FROM") ? (u32)atoi(getenv("EDGES_FROM")) : 0;
    if ((u32)g_vblanks < from) return;
    u32 i = (a * 0x9e3779b1u ^ b * 0x85ebca77u) >> 12;
    while (edge[i].n && (edge[i].a != a || edge[i].b != b)) i = (i + 1) & 0xfffff;
    edge[i].a = a; edge[i].b = b; edge[i].n++;
}
static void edges_out(void) {
    FILE *f = getenv("EDGES") ? fopen(getenv("EDGES"), "w") : NULL;
    for (u32 k = 0; f && k < 1 << 20; k++) if (edge[k].n) fprintf(f, "%08x %08x %llu\n", edge[k].a, edge[k].b, (unsigned long long)edge[k].n);
    if (f) fclose(f);
}
#endif
int main(int argc, char **argv) {
    if (getenv("AUTO")) keys_auto(getenv("AUTO"));
#ifdef GUEST_EDGES
    atexit(edges_out);
#endif
    int k, secs = 50;
    t0 = progress = host_usec();
    for (k = 1; k < argc && argv[k][0] == '-'; k++) {
        if (!strcmp(argv[k], "--interp")) g_interpret = 1;
        else if (!strcmp(argv[k], "--save")) { extern const char *g_save_dir; g_save_dir = argv[++k]; }
        else if (!strcmp(argv[k], "--peek")) { if (npeek < 16) { peek_way[npeek / 2] = argv[++k]; npeek += 2; } }
        else if (!strcmp(argv[k], "--mute")) g_audio_off = 1;
        else if (!strcmp(argv[k], "--wav")) audio_wav(argv[++k]);
        else if (!strcmp(argv[k], "--keys")) keys_parse(argv[++k]);
        else if (!strcmp(argv[k], "--trace")) g_trace = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--vblanks")) max_vblank = strtoull(argv[++k], NULL, 10);
        else if (!strcmp(argv[k], "--seconds")) secs = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--stall")) stall_s = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--hz")) g_hz = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--tick")) tick_us = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--reale")) real_from = strtoull(argv[++k], NULL, 10);
        else if (!strcmp(argv[k], "--frame")) g_frame_mode = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--settings")) { g_settings_file = argv[++k]; settings_load(); }
        else if (!strcmp(argv[k], "--images")) { g_frame_images = atoi(argv[++k]); if (!g_frame_images) g_frame_smooth = 0; }
        else if (!strcmp(argv[k], "--lento")) { slow_us = (u32)atoi(argv[++k]); slow_x = (u32)getpid(); }
        else if (!strcmp(argv[k], "--vita")) like_vita = 1;
        else if (!strcmp(argv[k], "--ritardo")) lag_us = (u32)atoi(argv[++k]);
        else if (!strcmp(argv[k], "--texture")) tex_test = 1;
        else if (!strcmp(argv[k], "--catena")) { chain_test = 1; g_dma_defer = 1; }
        else if (!strcmp(argv[k], "--alpha")) g_frame_alpha = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--keep")) g_frame_keep = (u32)strtoul(argv[++k], NULL, 16);
        else if (!strcmp(argv[k], "--skin")) g_skin_check = 1;
        else if (!strcmp(argv[k], "--vucheck")) { extern int g_vu_check; g_vu_check = 1; }
        else if (!strcmp(argv[k], "--vugen")) { extern int g_vu_hand; g_vu_hand = 0; }
        else if (!strcmp(argv[k], "--lockstep")) g_frame_lockstep = 1;
        else if (!strcmp(argv[k], "--track")) g_frame_trace = fopen(argv[++k], "w");
        else if (!strcmp(argv[k], "--ram")) ram_file = argv[++k];
        else if (!strcmp(argv[k], "--dump")) dump = fopen(argv[++k], "wb");
        else if (!strcmp(argv[k], "--dal")) dump_from = strtoull(argv[++k], NULL, 10);
        else if (!strcmp(argv[k], "--usa")) { if (!lang_open(argv[++k])) { fprintf(stderr, "ISO americana non valida\n"); return 2; } }
        else if (!strcmp(argv[k], "--testi")) g_lang_text = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--voci")) g_lang_voice = atoi(argv[++k]);
        else if (!strcmp(argv[k], "--diff")) diff_setup(atoi(argv[++k]));
        else { fprintf(stderr, "opzione ignota %s\n", argv[k]); return 2; }
    }
    if (argc - k < 2) { fprintf(stderr, "uso: %s [--interp|--diff N] [--trace N] [--vblanks N] [--seconds N] ELF ISO\n", argv[0]); return 2; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_backend = &no_backend; gs_reset(); vif1_reset(); g_gs_event = hw_gs_event;
    signal(SIGALRM, on_alarm);
    alarm((unsigned)secs);
    if (disc_open(argv[k + 1]) < 0) { fprintf(stderr, "ISO non valida\n"); return 2; }
    kernel_init();
    if (lag_us) { pthread_t l; g_gs_event = late_event; pthread_create(&l, NULL, late_thread, NULL); }
    pthread_t t;
    pthread_create(&t, NULL, ticker, NULL);
    kernel_run(argv[k]);
    return 0;
}

#ifdef GUEST_SEEN
/* cmake -DCMAKE_C_FLAGS=-DGUEST_SEEN. VISTE=FILE: indirizzo, prima volta (vblank) e volte di ogni funzione. GUARDA=ind,ind: ogni chiamata nel registro. */
struct SeenFn { u32 n, first; }; static struct SeenFn seen_[1 << 21]; static u32 watch_[64], nwatch_; static int depth_;
static void seen_save(void) { if (!getenv("VISTE")) return; FILE *f = fopen(getenv("VISTE"), "w"); for (u32 k = 0; f && k < 1u << 21; k++) if (seen_[k].n) fprintf(f, "%08x %u %u\n", k * 4, seen_[k].first, seen_[k].n); if (f) fclose(f); }
static const char *seen_text(u32 a, char *o) {
    o[0] = 0; if (a < 0x100000 || a >= 0x2000000) return o;
    const char *t = (const char *)g_ram + a; u32 k = 0; while (k < 60 && t[k] >= 32 && t[k] < 127) k++;
    if (k > 2 && !t[k]) sprintf(o, "\"%s\"", t); return o;
}
int guest_seen(Ctx *c, u32 at) {
    static int set; if (!set++) { for (char *t = getenv("GUARDA") ? strtok(strdup(getenv("GUARDA")), ",") : NULL; t && nwatch_ < 64; t = strtok(NULL, ",")) watch_[nwatch_++] = (u32)strtoul(t, NULL, 16); }
    if (at / 4 < 1u << 21 && !seen_[at / 4].n++) seen_[at / 4].first = (u32)g_vblanks;
    for (u32 k = 0; k < nwatch_; k++) if (watch_[k] == at) { char s[4][72]; rt_log("%*s> %08x(%x%s, %x%s, %x%s, %x%s) da %08x", 2 * depth_++, "", at, c->r[4].w[0], seen_text(c->r[4].w[0], s[0]), c->r[5].w[0], seen_text(c->r[5].w[0], s[1]), c->r[6].w[0], seen_text(c->r[6].w[0], s[2]), c->r[7].w[0], seen_text(c->r[7].w[0], s[3]), c->r[31].w[0]); return 1; }
    return 0;
}
void guest_left(GuestSeen *s) { if (s->at) { depth_--; rt_log("%*s< %08x = %x", 2 * depth_, "", s->at, s->c->r[2].w[0]); } }
#endif
