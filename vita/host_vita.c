/* host_vita.c: la console. Thread sui core, vblank a 60 Hz, comandi, registro, schermo.
 *
 * Core 0: i thread del gioco (ne gira uno alla volta) e l'orologio dei vblank.
 * Core 1: VIF1 e VU1.   Core 2: GL e audio.   Core 3 (CapUnlocker): GIF, GS e texture; senza, sul core 1.
 *
 * Dati in ux0:data/zatch: le due ISO (nomi liberi), save/, log.txt. Se c'è prova.txt valgono le sue righe:
 * Le stesse righe si possono mettere in ur0:data/zatch-prova.txt, che vale per un avvio solo; in più gl=N (g_gl_test) e scatola=N.
 *   tasti=700+60:X    vblank=1200    foto=300,700    passo=1000 (microsecondi a vblank; 0 = 1/hz)    hz=50 (l'originale)    disegno=1 */
#include <stdatomic.h>
#include <psp2/sysmodule.h>
#include <psp2/display.h>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#include <psp2/io/dirent.h>
#include <strings.h>
#include <psp2/touch.h>
#include <psp2/io/devctl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <vitaGL.h>
#include <kubridge.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/sysmem.h>
#include "../gfx/models.h"
#include "../runtime/pipe.h"
#include "../runtime/keys.h"
#include "../runtime/spu.h"
#include "../gfx/gfx.h"
#include "../gfx/packet.h"
#include "../gfx/smooth.h"
#include "../runtime/lang.h"
#include "notice_vita.h"

#define DATA "ux0:data/zatch/"
static int mem_bench;
int _newlib_heap_size_user = 160 << 20;
unsigned int sceUserMainThreadStackSize = 4 << 20;

/* ---- eventi e thread ---- */
struct HostEvent { SceUID s; };
HostEvent *host_event_new(void) { HostEvent *e = calloc(1, sizeof *e); e->s = sceKernelCreateSema("ev", 0, 0, 1, NULL); return e; }
void host_event_set(HostEvent *e) { sceKernelSignalSema(e->s, 1); }        /* già acceso: errore ignorato */
void host_event_wait(HostEvent *e) { sceKernelWaitSema(e->s, 1, NULL); }

static int fourth_core;
typedef struct { const char *name; int mask, fallback, prio; u32 stack; } Role;
static const Role roles[] = {
    { "ee", SCE_KERNEL_CPU_MASK_USER_0, 0, 160, 4 << 20 },
    { "vu", SCE_KERNEL_CPU_MASK_USER_1, 0, 144, 256 << 10 },
    { "gs", SCE_KERNEL_CPU_MASK_SYSTEM, SCE_KERNEL_CPU_MASK_USER_1, 160, 256 << 10 },
    { "gl", SCE_KERNEL_CPU_MASK_USER_2, 0, 128, 1 << 20 },
    { "audio", SCE_KERNEL_CPU_MASK_USER_2, 0, 100, 32 << 10 },          /* accanto a vitaGL, che ha il margine più largo */
    { "vblank", SCE_KERNEL_CPU_MASK_USER_0, 0, 64, 32 << 10 },
};
typedef struct { void (*fn)(void *); void *arg; } Start;
static int trampoline(SceSize n, void *p) { Start s = *(Start *)p; (void)n; s.fn(s.arg); return sceKernelExitDeleteThread(0); }
static int role_mask(const Role *r) { return r->mask == SCE_KERNEL_CPU_MASK_SYSTEM && !fourth_core ? r->fallback : r->mask; }
void host_thread(void (*fn)(void *), void *a, const char *name) {
    const Role *r = &roles[0];
    for (u32 k = 0; k < sizeof roles / sizeof *roles; k++) if (!strcmp(roles[k].name, name)) r = &roles[k];
    int m = role_mask(r);
    /* sul core di sistema deve passare davanti ai thread del sistema */
    int prio = m == SCE_KERNEL_CPU_MASK_SYSTEM ? 72 : r->prio;
    Start s = { fn, a };
    SceUID t = sceKernelCreateThread(name, trampoline, prio, r->stack, 0, m, NULL);
    if (t < 0) rt_fatal(NULL, "thread %s: %08x", name, (unsigned)t);
    int e = sceKernelStartThread(t, sizeof s, &s);
    if (e < 0) rt_fatal(NULL, "thread %s non parte: %08x", name, (unsigned)e);
    rt_log("thread %s: core %x priorità %d", name, (unsigned)m, prio);
}
/* Il quarto core si concede solo con CapUnlocker: si prova a girarci davvero. */
static SceUID probe_done; static int probe_mask;
static int probe(SceSize n, void *p) { (void)n; (void)p; probe_mask = sceKernelGetThreadCpuAffinityMask(sceKernelGetThreadId()); sceKernelSignalSema(probe_done, 1); return sceKernelExitDeleteThread(0); }
static void try_fourth_core(void) {
    SceUInt limit = 500000;
    probe_done = sceKernelCreateSema("core3", 0, 0, 1, NULL);
    SceUID t = sceKernelCreateThread("core3", probe, 72, 16 << 10, 0, SCE_KERNEL_CPU_MASK_SYSTEM, NULL);
    fourth_core = t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0 && sceKernelWaitSema(probe_done, 1, &limit) >= 0 && probe_mask == SCE_KERNEL_CPU_MASK_SYSTEM;
    rt_log("quarto core: %s (%08x, maschera %x)", fourth_core ? "disponibile" : "rifiutato, manca CapUnlocker: GIF e GS vanno sul core 1", (unsigned)t, (unsigned)probe_mask);
}
void host_fp_mode(void) { u32 v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v)); v = (v & ~(3u << 22)) | 3u << 22 | 1u << 24; __asm__ volatile("vmsr fpscr, %0" :: "r"(v)); }
void host_fp_vector(void) { u32 v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v)); v = (v & ~(3u << 22)) | 3u << 24; __asm__ volatile("vmsr fpscr, %0" :: "r"(v)); }
u64 host_usec(void) { return sceKernelGetProcessTimeWide(); }

/* ---- registro ---- */
/* rt_log mette il testo in memoria; lo scrive il thread del vblank. Una riga su scheda costa 12 ms e, se la scheda non
 * risponde, chi scrive resta fermo: non deve essere un thread del gioco o della grafica. */
#define LOG_SIZE (64u << 10)
static char log_buf[LOG_SIZE];
static u32 log_in, log_out, log_lost;                                    /* log_in e log_lost sotto log_lock, log_out sotto log_pen */
static SceUID log_file = -1, log_lock = -1, log_pen = -1;
static _Atomic int log_busy;                                             /* una scrittura è in corso */
static int log_error;
static u32 log_worst, log_told = 500000, stall_at;
void rt_log(const char *fmt, ...) {
    char b[600];
    va_list ap;
    u64 t = host_usec();
    int n = snprintf(b, sizeof b, "[%4u.%03u %5u] ", (u32)(t / 1000000), (u32)(t / 1000 % 1000), (u32)g_vblanks);
    va_start(ap, fmt); n += vsnprintf(b + n, sizeof b - (size_t)n - 2, fmt, ap); va_end(ap);
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n'; b[n] = 0;
    if (log_lock >= 0) sceKernelWaitSema(log_lock, 1, NULL);
    if (LOG_SIZE - (log_in - __atomic_load_n(&log_out, __ATOMIC_ACQUIRE)) < (u32)n) log_lost++;
    else {
        for (int k = 0; k < n; k++) log_buf[(log_in + (u32)k) % LOG_SIZE] = b[k];
        __atomic_store_n(&log_in, log_in + (u32)n, __ATOMIC_RELEASE);
    }
    if (log_lock >= 0) sceKernelSignalSema(log_lock, 1);
    sceClibPrintf("%s", b);
}
/* Nelle prove (prova.txt) una copia del registro va nella memoria interna: dice la verità anche se la scheda è guasta.
 * Il file si riapre a ogni scrittura: così la dimensione vista da fuori è sempre quella vera. */
#define SPARE "ur0:data/zatch-log.txt"
static int spare_on;
static void spare_write(const char *p, u32 n) {
    SceUID f = sceIoOpen(SPARE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (f < 0) { spare_on = 0; rt_log("registro interno: %08x", (unsigned)f); return; }
    sceIoWrite(f, p, n);
    sceIoClose(f);
}
static void log_write(void) {
    u32 in = __atomic_load_n(&log_in, __ATOMIC_ACQUIRE), out = log_out;
    if (in == out || log_file < 0) return;
    u64 t = host_usec();
    atomic_store(&log_busy, 1);
    if (stall_at && g_vblanks >= stall_at) { stall_at = 0; sceKernelDelayThread(8000000); }      /* prova: scheda che non risponde */
    while (out != in) {
        u32 at = out % LOG_SIZE, n = in - out < LOG_SIZE - at ? in - out : LOG_SIZE - at;
        if (spare_on) spare_write(log_buf + at, n);
        int r = sceIoWrite(log_file, log_buf + at, n);
        if (r != (int)n && !log_error) { log_error = 1; rt_log("SCHEDA: scrivendo %u byte nel registro risponde %08x", n, (unsigned)r); }
        out += n;
    }
    __atomic_store_n(&log_out, out, __ATOMIC_RELEASE);
    atomic_store(&log_busy, 0);
    u32 d = (u32)(host_usec() - t);
    if (d > log_worst) log_worst = d;
    if (d > log_told) { log_told = d; rt_log("scheda lenta: %u ms per scrivere il registro, righe perse %u", d / 1000, log_lost); }
}
void host_log_flush(void) {
    SceUInt limit = 2000000;
    if (log_pen >= 0 && sceKernelWaitSema(log_pen, 1, &limit) < 0) return;    /* scheda bloccata: si esce lo stesso */
    log_write();
    if (log_pen >= 0) sceKernelSignalSema(log_pen, 1);
}
void host_alive(void) {}
/* Le prove differenziali restano sull'host. */
void diff_report(void) {}
void diff_abort(void) { rt_fatal(NULL, "prova differenziale sulla console"); }

/* ---- tempo e comandi ---- */
void kernel_request_vblank(void);
static HostEvent *tick;
static u32 tick_us, fast_until;       /* tick_us 0: 1/g_hz */                              /* prove: fino a quel vblank si corre */
static u64 last_vblank = ~0ull;
static u32 hang_at;
static int shots[32], nshots, scripted;
static _Atomic int shot_wanted;
/* Di norma il ritmo lo dà il thread del vblank; se è fermo a scrivere su una scheda che non risponde, il gioco va avanti da sé. */
void host_wake(void) { host_event_set(tick); }
extern u64 g_ee_idle;                                                  /* il gioco fermo ad aspettare */
static u64 idle_why[8], idle_far[4];                                 /* fermo su che cosa (bit: DMA, scambio, SIGNAL) e con quanti scambi in sospeso */
int host_idle(void) {
    SceUInt limit = (tick_us ? tick_us : 1000000 / (u32)g_hz) + 5000;
    pipe_push();
    if (hw_gs_early_ack()) return 0;
    u64 t = host_usec();
    if (sceKernelWaitSema(tick->s, 1, &limit) < 0 && atomic_load(&log_busy)) kernel_request_vblank();
    t = host_usec() - t; g_ee_idle += t;
    return 0;
}
/* Sentinella: se il gioco non dà un'immagine per 5 secondi scrive dov'è. Gira sul thread del vblank, tre volte e basta. */
void kernel_where(void);
extern u32 g_frame_at;
extern volatile u32 g_disc_busy;
const char *pipe_state(void);
static u32 patience = 300;                                           /* aggiornamenti senza immagini prima di parlare; opzione guardia=N */
static void sentinel(void) {
    static u32 steps, still, told;
    if ((u32)g_pipe.frames != steps || !steps) { steps = (u32)g_pipe.frames; still = 0; return; }
    if (++still < patience || still % 60 || told >= (patience < 300 ? 12u : 3u)) return;
    told++;
    rt_log("FERMO da %u s all'immagine %u: parte %08x, disco %s settore %u, anello grafico %s", still / 60, steps, g_frame_at, g_disc_busy ? "in lettura" : "libero,", g_disc_busy ? g_disc_busy - 1 : 0, pipe_room() ? "libero" : "pieno");
    rt_log("  GL: pacchetto %u comando %u/%u op %u; GS %u VU %u; %s", g_at[0], g_at[1], g_at[3], g_at[2], g_at[4], g_at[5], pipe_state());
    kernel_where();
}
/* Scatola nera: dal vblank box_at, a ogni vblank, dov'è ogni thread. Se tutto si congela resta l'ultima riga. */
static u32 box_at;
extern volatile u32 g_last_call;
static void black_box(void) {
    char b[400];
    static u32 k;
    if (!box_at || g_vblanks + k < box_at || k > 600) return;            /* k: va avanti anche se il gioco è fermo */
    k++;
    int n = snprintf(b, sizeof b, "%u.%03u vb %u passo %u | gioco parte %x chiamata %x disco %u | GL pacchetto %u comando %u/%u op %u vert %u ind %u | GS %u VU %u | immagini %u | libera VRAM %u RAM %u contigua %u malloc %u KB\n",
        (u32)(host_usec() / 1000000), (u32)(host_usec() / 1000 % 1000), (u32)g_vblanks, (u32)g_frame.steps, g_frame_at, g_last_call, g_disc_busy, g_at[0], g_at[1], g_at[3], g_at[2], g_at[6], g_at[7], g_at[4], g_at[5], (u32)g_pipe.frames,
        (u32)(vglMemFree(VGL_MEM_VRAM) >> 10), (u32)(vglMemFree(VGL_MEM_RAM) >> 10), (u32)(vglMemFree(VGL_MEM_PHYCONT) >> 10), (u32)(vglMemFree(VGL_MEM_EXTERNAL) >> 10));
    SceUID f = sceIoOpen("ur0:data/zatch-scatola.txt", SCE_O_WRONLY | SCE_O_CREAT | (k == 1 ? SCE_O_TRUNC : SCE_O_APPEND), 0666);
    if (f >= 0) { sceIoWrite(f, b, (SceSize)n); sceIoClose(f); }
}
#ifdef PARTS
static u32 seen_at[2][SEC_PROG + 2048], samples, sample_from, sample_to;
static void sampler(void *u) {
    (void)u;
    for (;;) {
        sceKernelDelayThread(500);
        if (g_vblanks < sample_from || g_vblanks >= sample_to) continue;
        samples++;
        for (int a = 0; a < 2; a++) seen_at[a][g_section[a] < SEC_PROG + 2048 ? g_section[a] : 0]++;
    }
}
static void sampler_report(void) {
    for (int a = 0; a < 2; a++) {
        char b[600]; int z = 0;
        for (int j = 0; j < 34; j++) { u32 m = 0; for (u32 k = 1; k < SEC_PROG + 2048; k++) if (seen_at[a][k] > seen_at[a][m]) m = k; if (!seen_at[a][m] || z > 560) break;
            z += snprintf(b + z, sizeof b - (size_t)z, m >= SEC_PROG ? " k%u:%u.%u" : " %u:%u.%u", m >= SEC_PROG ? m - SEC_PROG : m, seen_at[a][m] * 100 / samples, seen_at[a][m] * 1000 / samples % 10); seen_at[a][m] = 0; }
        rt_log("CAMPIONI %s (%u): %s", a ? "VU" : "GS", samples, b);
    }
}
#endif
static volatile u64 tick_at;               /* l'istante teorico dell'ultimo vblank */
static void vblank_thread(void *u) {
    u64 next = host_usec();
    (void)u;
    for (;;) {
        next += g_vblanks < fast_until ? 8000 : tick_us ? tick_us : (1000000 + g_vblanks % (u32)g_hz) / (u32)g_hz;       /* il resto della divisione non si perde */
        u64 now = host_usec();
        /* A passi che si dimezzano: un'attesa lunga può durare metà in più (Vita3K sul Mac: 25 ms invece di 16,7). Il vblank dopo arrivava allora a 9 ms
         * dal precedente, e il gioco perdeva un'immagine pur essendo in orario. */
        if (now < next) for (u64 left; (left = next - now) && now < next; now = host_usec()) sceKernelDelayThread((SceUInt)(left > 1500 ? left / 2 : left)); else if (now - next > 200000) next = now;   /* dopo una sospensione non si recupera */
        tick_at = next;
        kernel_request_vblank();
        host_event_set(tick);
        if (g_vblanks % 60 == 0) sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);   /* senza, a console non toccata lo schermo si spegne e il sistema congela il gioco */
        sentinel();
        black_box();
        host_log_flush();
    }
}
extern u32 g_pad_buttons, g_pad2_buttons;
extern u8 g_pad_sticks[4], g_pad2_sticks[4];
extern int g_pad2_on;
static u32 pad_bits(const SceCtrlData *c, int full, u8 *sticks) {        /* full: controller esterno, con L1/R1, L2/R2 e L3/R3 separati */
    static const struct { u32 vita, ps2; } map[] = {
        { SCE_CTRL_SELECT, 1 }, { SCE_CTRL_START, 8 }, { SCE_CTRL_UP, 0x10 }, { SCE_CTRL_RIGHT, 0x20 }, { SCE_CTRL_DOWN, 0x40 }, { SCE_CTRL_LEFT, 0x80 },
        { SCE_CTRL_TRIANGLE, 0x1000 }, { SCE_CTRL_CIRCLE, 0x2000 }, { SCE_CTRL_CROSS, 0x4000 }, { SCE_CTRL_SQUARE, 0x8000 } },
      triggers[2][6] = { { { SCE_CTRL_LTRIGGER, 0x400 }, { SCE_CTRL_RTRIGGER, 0x800 } },
        { { SCE_CTRL_L1, 0x400 }, { SCE_CTRL_R1, 0x800 }, { SCE_CTRL_L2, 0x100 }, { SCE_CTRL_R2, 0x200 }, { SCE_CTRL_L3, 2 }, { SCE_CTRL_R3, 4 } } };
    u32 on = 0;
    for (u32 k = 0; k < sizeof map / sizeof *map; k++) if (c->buttons & map[k].vita) on |= map[k].ps2;
    for (u32 k = 0; k < 6; k++) if (c->buttons & triggers[full][k].vita) on |= triggers[full][k].ps2;
    sticks[0] = c->rx; sticks[1] = c->ry; sticks[2] = c->lx; sticks[3] = c->ly;
    return on;
}
/* PlayStation TV: i controller stanno alle porte 1-4, nell'ordine in cui si accendono. Il primo è il giocatore 1, il primo delle porte dopo il giocatore 2; se la porta 1
 * è vuota il giocatore 1 resta alla porta 0, quella di sistema. La connessione si guarda ogni mezzo secondo: accendere o spegnere un pad a partita aperta è un pad che va e viene. */
static int tv, port1, port2;
static void find_pads(void) {
    static u32 at; SceCtrlPortInfo i;
    if (!tv || at++ % 30) return;
    memset(&i, 0, sizeof i);
    if (sceCtrlGetControllerPortInfo(&i) < 0) return;
    int two = 0;
    for (int k = 2; k < 5 && !two; k++) if (i.port[k] != SCE_CTRL_TYPE_UNPAIRED) two = k;
    const int one = i.port[1] != SCE_CTRL_TYPE_UNPAIRED;
    if (one != port1 || two != port2) rt_log("controller: porte %u %u %u %u %u, giocatore 1 alla %d, giocatore 2 %s %d", i.port[0], i.port[1], i.port[2], i.port[3], i.port[4], one, two ? "alla" : "assente", two);
    port1 = one; port2 = two;
}
static void read_pad(void) {
    SceCtrlData c;
    SceTouchData t;
    u32 on = 0, on2 = 0;
    find_pads();
    if ((port1 ? sceCtrlPeekBufferPositive2(port1, &c, 1) : sceCtrlPeekBufferPositive(0, &c, 1)) > 0) on = pad_bits(&c, port1 != 0, g_pad_sticks);
    const int two = port2 && sceCtrlPeekBufferPositive2(port2, &c, 1) > 0;
    if (two) on2 = pad_bits(&c, 1, g_pad2_sticks);
    /* touch posteriore: metà sinistra L2, metà destra R2 (la TV non ce l'ha) */
    if (!tv && sceTouchPeek(SCE_TOUCH_PORT_BACK, &t, 1) > 0) for (u32 k = 0; k < t.reportNum && k < SCE_TOUCH_MAX_REPORT; k++) on |= t.report[k].x < 960 ? 0x100 : 0x200;
    if (scripted) { const u32 s = keys_now(); on |= s & 0xffff; on2 |= s >> 16; }
    g_pad_buttons = 0xffff & ~on;
    g_pad2_buttons = 0xffff & ~on2;
    g_pad2_on = two;
}

/* ---- frontend verso la catena grafica ---- */
void gfx_feed(int ch, const u8 *d, u32 n) { if (ch == 1) d = hw_gs_early(d, n); MARK(0x41, pipe_feed(ch, d, n)); }
void gfx_dma_end(int ch, u32 q) { (void)ch; (void)q; }
int gfx_chain(u32 tadr) { return pipe_chain(tadr); }
void gfx_memory_wait(void) { pipe_lots_wait(); }
void gfx_chain_wait(void) { pipe_chain_wait(); }
int pipe_chain_done(void);
int gfx_chain_done(void) { return pipe_chain_done(); }
static void audio_report(void);
static u32 report_us = 5000000;                                         /* ogni=MS nelle prove */
static u32 g_shown, shown0;
static void report(void) {                                              /* ogni 5 secondi: dove va il tempo */
    static u64 at; static struct PipeStats o; static struct FrameStats fo; static u64 vb;
    u64 now = host_usec(), dt = now - at;
    if (dt < report_us) return;
    struct PipeStats s = g_pipe;
    audio_report();
    u32 f = (u32)(s.frames - o.frames);
    rt_log("memoria libera, KB: VRAM %u RAM %u contigua %u", (u32)(vglMemFree(VGL_MEM_VRAM) >> 10), (u32)(vglMemFree(VGL_MEM_RAM) >> 10), (u32)(vglMemFree(VGL_MEM_PHYCONT) >> 10)); rt_log("modelli fermi: letti sul posto %u, vertici riusati %u volte, convertiti %u (%u vertici), banchi riusati %u, cambiati %u, instabili %u, senza posto %u, dipinti %u, controllati %u, sbagliati %u, rotti %u; in copia %u pezzi, %u KB; strada breve %u, riscritti %u, sfrattati %u", g_lots.still, g_lots.hits, g_lots.built, g_lots.verts, g_lots.recycled, g_lots.changed, g_lots.changing, g_lots.full, g_lots.painted, g_lots.checked, g_lots.wrong, g_lots.torn, g_lots.loose, g_lots.bytes >> 10, g_lots.quick, g_lots.written, g_lots.evicted);
    rt_log("catene alla GPU %u, vertici %u | texture per riferimento %u, copiate %u", g_chains.lots, g_chains.verts, g_refs.refs, g_refs.sent);
    static u64 idle0; u32 ee = (u32)((dt - (g_ee_idle - idle0) - (s.game_wait - o.game_wait)) / (f ? f : 1) / 100); idle0 = g_ee_idle;      /* decimi di millisecondo di lavoro a immagine */
    if (at) rt_log("%u immagini in %u ms (%u,%u FPS), vblank %u | ms a immagine: VU %u,%u GS %u,%u GL %u,%u EE %u,%u, ferma per la grafica %u,%u | texture %u, draw %u", f, (u32)(dt / 1000), (u32)(f * 1000000ull / dt), (u32)(f * 10000000ull / dt % 10), (u32)(g_vblanks - vb),
#define MS(x) (u32)((s.x - o.x) / (f ? f : 1) / 1000), (u32)((s.x - o.x) / (f ? f : 1) / 100 % 10)
        MS(vu), MS(gs), MS(gl), ee / 10, ee % 10, MS(game_wait), g_rec.textures, g_gl.draws);
    static struct GlStats gg;
#define GLMS(k) (u32)((g_gl.us[k] - gg.us[k]) / (f ? f : 1) / 1000), (u32)((g_gl.us[k] - gg.us[k]) / (f ? f : 1) / 100 % 10)
    if (at && f) { static struct ZlotStats z0; const struct ZlotStats *const z = &g_zlots;
        rt_log("lotti alla GPU a immagine %u (%u vertici), convertiti %u, cambiati %u, rifiutati %u, senza posto %u | costanti %u, ossa %u, tavolozze %u a immagine, file %u, tratti %u, brevi %u, file saltate %u con %u lotti (imparate %u); disegni %u", (z->hits - z0.hits) / f, (z->verts - z0.verts) / f, z->built - z0.built, z->changed - z0.changed, z->refused - z0.refused, z->full - z0.full, (z->params - z0.params) / f, (z->bones - z0.bones) / f, (z->palettes - z0.palettes) / f, (z->runs - z0.runs) / f, (z->pieces - z0.pieces) / f, (z->quick - z0.quick) / f, (z->rows - z0.rows) / f, (z->inrow - z0.inrow) / f, z->learnt - z0.learnt, g_rec.draws); z0 = *z; }
    if (at) rt_log("mostrate %u immagini (%u,%u al secondo), %d a passo, stacchi %u", g_shown - shown0, (u32)((u64)(g_shown - shown0) * 10000000 / dt / 10), (u32)((u64)(g_shown - shown0) * 10000000 / dt % 10), g_smooth_steps, g_smoothed.cuts); shown0 = g_shown;
    if (at) rt_log("modelli interi: spediti %u (%u nodi), percorsi %u, elenchi %u, vecchi %u, letti dal vero %u, dal disco %u, rifiutati %u, azzerati %u", g_models.sent, g_models.nodes, g_models.walked, g_models.built, g_models.stale, g_models.live, g_models.forgot, g_models.refused, g_models.resets);
    { static struct ListStats l0; const u32 d = f ? f : 1; if (at) rt_log("liste a immagine: %u, nodi %u, KB %u, %u us", (g_list.runs - l0.runs) / d, (g_list.nodes - l0.nodes) / d, (u32)((g_list.bytes - l0.bytes) / d >> 10), (u32)((g_list.us - l0.us) / d)); if (at) rt_log("canale 2 a immagine: %u, KB %u, %u us (in tutto riferimenti %u, copiate %u)", (g_list.runs2 - l0.runs2) / d, (u32)((g_list.bytes2 - l0.bytes2) / d >> 10), (u32)((g_list.us2 - l0.us2) / d), g_refs3.refs, g_refs3.sent); l0 = g_list; }
    { static u64 w0[8], f0[4]; const u32 d = f ? f : 1; char b[200]; int z = 0;
      for (int k = 0; k < 8; k++) { if (idle_why[k] != w0[k]) z += snprintf(b + z, sizeof b - (size_t)z, " %d:%u", k * 2, (u32)((idle_why[k] - w0[k]) / d)); w0[k] = idle_why[k]; }
      z += snprintf(b + z, sizeof b - (size_t)z, " | scambi in sospeso"); for (int k = 0; k < 4; k++) { z += snprintf(b + z, sizeof b - (size_t)z, " %d:%u", k, (u32)((idle_far[k] - f0[k]) / d)); f0[k] = idle_far[k]; }
      if (at) rt_log("logica ferma, us a immagine:%s", b); }
#ifdef SCOPES
    { void scopes_report(u32 steps); scopes_report(f); }
#endif
    if (at) rt_log("GL a immagine: %u disegni, %u scene | ms: scambio %u,%u inizio scena %u,%u profondità %u,%u caricamento %u,%u", (g_gl.draws - gg.draws) / (f ? f : 1), (g_gl.scenes - gg.scenes) / (f ? f : 1), GLMS(0), GLMS(1), GLMS(2), GLMS(3));
    gg = g_gl;
    struct FrameStats g = g_frame;
    u32 st = (u32)(g.steps - fo.steps), dr = (u32)(g.drawn - fo.drawn);
#define PER(k, n) (u32)((g.us[k] - fo.us[k]) / ((n) ? (n) : 1) / 1000), (u32)((g.us[k] - fo.us[k]) / ((n) ? (n) : 1) / 100 % 10)
    if (at && st) {                                                     /* velocità 100% = un passo per vblank */
        rt_log("gioco al %u%%: %u passi, %u disegnati, %u persi | ms EE: aggiornamento %u,%u a passo, disegno %u,%u e invio %u,%u a immagine, libero %u,%u a passo", (u32)(st * 2000000ull / dt), st, dr, (u32)(g.late - fo.late),
            PER(FR_UPDATE, st), PER(FR_DRAW, dr), PER(FR_SEND, dr), PER(FR_IDLE, st));
        frame_report();
    }
    at = now; o = s; fo = g; vb = g_vblanks;
}
#ifdef GUEST_PROF
/* Profilo delle funzioni del gioco: un campione al millisecondo, passi e immagini a parte. Solo in questa compilazione c'è un thread in più. */
volatile u32 g_prof;
static u32 prof_n[2][0x20000], prof_from = 500, prof_to = 1400;
static struct { u32 us, vblank, fn, call; } prof_log[1 << 16]; static u32 prof_ln;      /* i campioni uno per uno: si vede che cosa gira nelle immagini lente */
static int prof_run(SceSize n, void *u) {
    u32 all[2] = { 0, 0 };
    for (;;) {
        sceKernelDelayThread(prof_to - prof_from < 400 ? 200 : 1000);
        if (g_vblanks < prof_from) continue;
        if (prof_ln < 1 << 16) { prof_log[prof_ln].us = (u32)host_usec(); prof_log[prof_ln].vblank = (u32)g_vblanks; prof_log[prof_ln].fn = g_frame_idle ? 0 : g_prof; prof_log[prof_ln++].call = g_last_call; }
        u32 a = g_prof, k = frame_drawing() != 0;
        if (g_frame_idle) a = 0;
        if (a) all[k]++;
        prof_n[k][(a - 0x100000) >> 3 & 0x1ffff] += a != 0;
        if (g_vblanks < prof_to) continue;
        { SceUID f = sceIoOpen("ur0:data/zatch-profilo.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666); if (f >= 0) { sceIoWrite(f, prof_log, prof_ln * sizeof *prof_log); sceIoClose(f); } }
        for (k = 0; k < 2; k++) {
            rt_log("profilo %s: %u campioni", k ? "immagini" : "passi", all[k]);
            for (int line = 0; line < 12; line++) {
                char b[400]; int m = 0;
                for (int e = 0; e < 8; e++) {
                    u32 best = 0;
                    for (u32 j = 1; j < 0x20000; j++) if (prof_n[k][j] > prof_n[k][best]) best = j;
                    m += snprintf(b + m, sizeof b - (size_t)m, " %x:%u,%u", 0x100000 + best * 8, prof_n[k][best] * 100 / (all[k] + 1), prof_n[k][best] * 1000 / (all[k] + 1) % 10);
                    prof_n[k][best] = 0;
                }
                rt_log("profilo%s", b);
            }
        }
        return 0;
    }
}
static void prof_start(void) { sceKernelStartThread(sceKernelCreateThread("profilo", prof_run, 64, 16 << 10, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL), 0, NULL); }
#endif
/* ---- audio ----
 * Un thread solo: 768 quadri alla volta (16 ms) e una fetta di disco per i flussi, poi aspetta che il
 * blocco precedente sia uscito. */
enum { GRAIN = 768 };
static u32 disc_us, disc_max;
static u32 audio_us, audio_max, audio_n, audio_late;
static u32 rec_from, rec_to, rec_n, rec_max; static s16 *rec_buf;         /* prove: suono=DA-A, vblank, tiene ciò che è uscito */
static void audio_thread(void *p) {
    static s16 pcm[2][GRAIN * 2] __attribute__((aligned(64)));
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, GRAIN, SPU_RATE, SCE_AUDIO_OUT_MODE_STEREO), k = 0;
    (void)p;
    if (port < 0) { rt_log("audio: porta non aperta, %08x", (unsigned)port); g_audio_live = 0; return; }
    int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    for (u64 last = 0;; k ^= 1) {
        u64 a = host_usec();
        spu_mix(pcm[k], GRAIN);
        u64 b = host_usec();
        u32 d = (u32)(b - a);
        if (last && b - last > 16000) audio_late++;                      /* il blocco prima è finito e questo non era pronto */
        audio_us += d; audio_n++; if (d > audio_max) audio_max = d;
        if (rec_buf && g_vblanks >= rec_from && g_vblanks < rec_to && rec_n + GRAIN <= rec_max) { memcpy(rec_buf + 2 * rec_n, pcm[k], sizeof pcm[k]); rec_n += GRAIN; }
        sceAudioOutOutput(port, pcm[k]);
        last = host_usec();
        if (disc_stream_work(8192)) { d = (u32)(host_usec() - last); disc_us += d; if (d > disc_max) disc_max = d; }
    }
}
static void audio_report(void) {
    u32 n = audio_n;
    if (n) rt_log("audio: %u us a blocco di 16 ms, massimo %u; disco %u us, massimo %u; blocchi in ritardo %u su %u", audio_us / n, audio_max, disc_us / n, disc_max, audio_late, n);
    audio_us = audio_n = audio_max = audio_late = disc_us = disc_max = 0;
}
static void audio_save(void) {
    if (!rec_n) return;
    SceUID f = sceIoOpen("ur0:data/zatch-suono.raw", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (f >= 0) { sceIoWrite(f, rec_buf, rec_n * 4); sceIoClose(f); }
}
void host_nap(void) { sceKernelDelayThread(500); }
static void screen_regs(u64 r[4]) { u64 pm = hw_gs(0); r[0] = pm; r[1] = hw_gs((pm & 2) ? 0x90 : 0x70); r[2] = hw_gs((pm & 2) ? 0xa0 : 0x80); r[3] = hw_gs(0xe0); }
void gfx_image(void) { u64 r[4]; screen_regs(r); pipe_vblank(r); }
void gfx_vblank(void) {
    g_tick_us = tick_at;
    u64 pm = hw_gs(0), r[4] = { pm, hw_gs((pm & 2) ? 0x90 : 0x70), hw_gs((pm & 2) ? 0xa0 : 0x80), hw_gs(0xe0) };
    read_pad();
    for (int k = 0; k < nshots; k++) if (g_vblanks == (u64)shots[k]) atomic_store(&shot_wanted, shots[k]);
    pipe_vblank(r);
    report();
    if (hang_at && g_vblanks == hang_at) { rt_log("prova: gioco fermato apposta"); for (;;) sceKernelDelayThread(1000000); }
    if (g_vblanks >= last_vblank) { pipe_drain();
#ifdef PARTS
        sampler_report();
#endif
        if (g_trace_images) { SceUID f = sceIoOpen("ur0:data/zatch-traccia.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666); if (f >= 0) { sceIoWrite(f, g_trace_images, g_trace_max * sizeof(ImageTrace)); sceIoClose(f); } }
        if (g_steps) { SceUID f = sceIoOpen("ur0:data/zatch-core0.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666); if (f >= 0) { sceIoWrite(f, g_steps, g_steps_n * sizeof *g_steps); sceIoClose(f); } }
        if (g_units) { SceUID f = sceIoOpen("ur0:data/zatch-core0.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666); if (f >= 0) { sceIoWrite(f, g_units, g_units_max * sizeof(UnitTrace)); sceIoClose(f); } }
        audio_save();
        rt_log("fine: %u vblank, %u immagini, eventi dei timer salvati %u, registro: scrittura più lunga %u ms, righe perse %u", (u32)g_vblanks, (u32)g_pipe.frames, g_timer_saved, log_worst / 1000, log_lost); host_log_flush(); sceKernelExitProcess(0); }
}

/* ---- schermo ---- */
void gl_blit(int); void gl_film(unsigned tex);
/* Quando la GPU ha finito un'immagine e tocca a lei andare a schermo. */
static void on_display(void *fb) { static u32 n; (void)fb; if (n < g_trace_max) g_trace_images[n].ready = (u32)host_usec(); n++; }
void host_gl_open(void) {
    vglSetShaderCachePath(DATA "shader");
    vglSetupGarbageCollector(0x10000100, fourth_core ? SCE_KERNEL_CPU_MASK_SYSTEM : SCE_KERNEL_CPU_MASK_USER_2);
    vglSetupRenderTargetScenesNum(4, 8);                               /* scene a fotogramma: le texture dinamiche tornano più volte */
    /* vitaGL si prende la RAM che resta meno questa: i thread del gioco e il driver ne vogliono ancora, e con 16 MB non bastava. 16 MB di VRAM restano per i filmati: SceAvPlayer ne chiede 12 in un blocco */
    int e = vglInitWithCustomThreshold(0, SCREEN_W, SCREEN_H, 48 << 20, 16 << 20, 0, 0, SCE_GXM_MULTISAMPLE_NONE);
    vglWaitVblankStart(GL_TRUE);
    if (g_trace_images) vglSetDisplayCallback(on_display);
    rt_log("vitaGL: %s (%d)", (const char *)glGetString(GL_RENDERER), e);
}
static void photo(int id) {
    char p[80];
    u8 *px = malloc(SCREEN_W * SCREEN_H * 4), *o = px;
    if (!px) return;
    glFinish();
    glReadPixels(0, 0, SCREEN_W, SCREEN_H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    snprintf(p, sizeof p, "ur0:data/zatch-foto%05d.ppm", id);
    SceUID f = sceIoOpen(p, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (f >= 0) {
        char h[40];
        sceIoWrite(f, h, (SceSize)snprintf(h, sizeof h, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H));
        for (int y = 0; y < SCREEN_H; y++) {                             /* glReadPixels parte dal basso */
            u8 row[SCREEN_W * 3], *s = px + (SCREEN_H - 1 - y) * SCREEN_W * 4;
            for (int x = 0; x < SCREEN_W; x++) { row[x * 3] = s[x * 4]; row[x * 3 + 1] = s[x * 4 + 1]; row[x * 3 + 2] = s[x * 4 + 2]; }
            sceIoWrite(f, row, sizeof row);
        }
        sceIoClose(f);
    }
    free(o);
}
void gl_present(int n);
void gl_present(int n) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl_blit(n);
    int id = atomic_exchange(&shot_wanted, 0);
    if (id) photo(id);
    if (g_gl_test & 8) glFinish();
    static int sync = 1; static unsigned shown;
    if (sync != (g_frame_limit > 0)) vglWaitVblankStart((sync = g_frame_limit > 0) ? GL_TRUE : GL_FALSE);
    if (g_frame_limit == 30) while ((unsigned)sceDisplayGetVcount() - shown < 2) sceDisplayWaitVblankStart();      /* sempre due vblank a immagine: accorciare l'attesa quando la coda è piena portava a 40 al secondo */
    if (g_frame_limit == 50) {                                          /* cinque immagini ogni sei vblank: la prossima al primo vblank dopo 20 ms esatti dalla scorsa scadenza */
        static u64 due;
        u64 now = host_usec();
        if (now > due + 60000) due = now;
        while (host_usec() + 8000 < due) sceDisplayWaitVblankStart();
        due += 20000;
    }
    if (!g_frame_limit && g_smooth == 2 && g_smooth_steps > 1) {        /* senza limite: nessuna attesa del monitor, ma le immagini di una scena vanno distribuite nel tempo */
        static u64 due;
        const u64 now = host_usec();
        if (now < due && due - now < 20000) sceKernelDelayThread((u32)(due - now));
        due = (now > due + 16683 ? now : due) + 16683;
    }
    shown = (unsigned)sceDisplayGetVcount();
    static int turn;                                                    /* limite=-N, per le prove: se ne mostra una ogni N, le altre si finiscono e basta. Toglie dalla misura il monitor del computer */
    if (g_frame_limit < 0 && ++turn % -g_frame_limit) { glFinish(); return; }
    g_shown++;
    vglSwapBuffers(GL_FALSE);
}

/* ---- errori della CPU ----
 * Con kubridge un accesso sbagliato arriva qui: si scrive dove è successo e si esce. Senza, il processo resta congelato e muto.
 * Gli indirizzi sono riportati a quelli di build-vita/zatch (0x81000000), pronti per addr2line. */
static int test_save;
static u32 main_base;
static void on_fault(KuKernelExceptionContext *x) {
    static _Atomic int once;
    static char b[900];
    if (atomic_exchange(&once, 1)) for (;;) sceKernelDelayThread(1000000);
    SceKernelThreadInfo ti; ti.size = sizeof ti; ti.name[0] = 0;
    sceKernelGetThreadInfo(sceKernelGetThreadId(), &ti);
    const SceUInt32 *r = &x->r0;
    u32 base = (u32)main_base;
    int n = snprintf(b, sizeof b, "[%5u] ERRORE CPU tipo %u, thread %s: pc %08x (file %08x) lr %08x (file %08x) FAR %08x FSR %08x SPSR %08x\nbase %08x istruzione %08x\n",
        (u32)g_vblanks, (unsigned)x->exceptionType, ti.name, (unsigned)x->pc, (unsigned)(x->pc - base + 0x81000000u), (unsigned)x->lr, (unsigned)(x->lr - base + 0x81000000u),
        (unsigned)x->FAR, (unsigned)x->FSR, (unsigned)x->SPSR, base, x->exceptionType == 1 ? 0 : *(unsigned *)(x->pc & ~3u));
    for (int k = 0; k < 14; k++) n += snprintf(b + n, sizeof b - (size_t)n, "r%d=%08x%s", k, (unsigned)r[k], k % 7 == 6 ? "\n" : " ");
    sceClibPrintf("%s", b);
    static const char *const out[] = { "ur0:data/zatch-errore.txt", DATA "errore.txt" };
    for (int k = 0; k < 2; k++) {
        SceUID f = sceIoOpen(out[k], SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (f >= 0) { sceIoWrite(f, b, (SceSize)n); sceIoClose(f); }
    }
    sceKernelExitProcess(1);
}
static void catch_faults(void) {
    SceKernelModuleInfo m; m.size = sizeof m;
    SceUID id = sceKernelGetModuleIdByAddr((void *)catch_faults);
    if (id >= 0 && sceKernelGetModuleInfo(id, &m) >= 0) main_base = (u32)m.segments[0].vaddr;
    sceIoRemove("ur0:data/zatch-errore.txt"); sceIoRemove(DATA "errore.txt");
    int e[3];
    for (u32 k = 0; k < 3; k++) e[k] = kuKernelRegisterExceptionHandler(k, on_fault, NULL, NULL);
    rt_log("errori della CPU: kubridge %08x %08x %08x, base %08x", (unsigned)e[0], (unsigned)e[1], (unsigned)e[2], main_base);
}

/* ---- avvio ---- */
static void read_script(const char *path) {
    static char b[2048];
    SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (f < 0) return;
    int n = sceIoRead(f, b, sizeof b - 1);
    sceIoClose(f);
    if (n <= 0) return;
    char *line[16]; int nl = 0;
    for (char *t = strtok(b, "\r\n"); t && nl < 16; t = strtok(NULL, "\r\n")) line[nl++] = t;
    for (int k = 0; k < nl; k++) {
        char *v = strchr(line[k], '=');
        if (!v) continue;
        *v++ = 0;
        rt_log("prova: %s = %s", line[k], v);
        if (!strcmp(line[k], "avviso")) g_notice_shot = "ur0:data/zatch-avviso.raw";      /* mostra l'avviso d'avvio, lo fotografa e va avanti */
        else if (!strcmp(line[k], "tasti")) { keys_parse(v); scripted = 1; }
        else if (!strcmp(line[k], "auto")) { keys_auto(v); scripted = 1; }
        else if (!strcmp(line[k], "lotti")) { int j = atoi(v); g_no_lots = !j; g_no_banks = j == 1; g_no_quick = j == 2; }      /* modelli fermi: 0 tutto in copia, 1 letti sul posto, 2 anche i vertici già convertiti, 3 (predefinito) anche la strada breve */
        else if (!strcmp(line[k], "arm")) { scePowerSetArmClockFrequency(atoi(v)); rt_log("ARM %d MHz", scePowerGetArmClockFrequency()); }      /* a frequenza più bassa: chi rallenta in proporzione calcola, chi no aspetta la memoria */
        else if (!strcmp(line[k], "ritmo")) g_pace = atoi(v);              /* immagini a passo: 0 fisse, 1 come i vblank del passo prima, 2 di questo */
        else if (!strcmp(line[k], "passi")) { g_steps_max = (u32)atoi(v); g_steps = calloc(g_steps_max, sizeof *g_steps); if (!g_steps) g_steps_max = 0; }
        else if (!strcmp(line[k], "doppio")) g_smooth = atoi(v);      /* 0 spento, 1 due volte la stessa, 2 intermedie */
        else if (!strcmp(line[k], "anello")) g_ring_kb = (u32)atoi(v);
        else if (!strcmp(line[k], "memoria")) mem_bench = atoi(v);
        else if (!strcmp(line[k], "lotcheck")) g_lot_check = atoi(v);
        else if (!strcmp(line[k], "lista")) g_dma_defer = atoi(v);          /* 0: la lista la copia il gioco, com'era prima */
        else if (!strcmp(line[k], "anticipo")) { extern int g_ahead; g_ahead = atoi(v); }          /* 0 su Vita3K, dove il prefetch è solo un costo */
        else if (!strcmp(line[k], "modelli")) g_no_models = !atoi(v);              /* 0: ogni nodo della lista per conto suo, com'era */
        else if (!strcmp(line[k], "larga")) { extern int g_quick_wide; extern u32 g_lot_min; g_quick_wide = atoi(v) & 1; g_lot_min = atoi(v) & 2 ? 272 : 256; }      /* strada breve dei lotti fermi: vedi lots.c */
#ifdef SCOPES
        else if (!strcmp(line[k], "salta")) { extern int g_skip_roots; g_skip_roots = atoi(v); }
#endif
        else if (!strcmp(line[k], "sospesi")) { extern int g_no_late; g_no_late = !atoi(v); }          /* vertici letti dal pacchetto invece che dalla memoria VU */
        else if (!strcmp(line[k], "vumano")) { extern int g_vu_hand; g_vu_hand = atoi(v); }          /* 0: la VU1 ricompilata invece di vu_zatch.c, per confronto */
        else if (!strcmp(line[k], "gpu")) g_zlots_off = !atoi(v);            /* 0: anche i lotti fermi li trasforma la CPU (zlots.c) */
        else if (!strcmp(line[k], "pronti")) g_vu_ready = atoi(v);          /* 0: i vertici passano dal pacchetto GIF, com'era */
        else if (!strcmp(line[k], "vifnuovo")) { extern int g_vif_slow; const int j = atoi(v); g_vif_slow = !j; g_no_lots = j != 0; }      /* 0: la lettura VIF1 di prima, con le strade dei modelli fermi */
        else if (!strcmp(line[k], "disegno")) g_frame_mode = atoi(v);      /* 0 come l'originale, 1 automatico, N un disegno ogni N passi */
        else if (!strcmp(line[k], "blocco")) hang_at = (u32)atoi(v);         /* prove della sentinella e del registro */
        else if (!strcmp(line[k], "limite")) { g_frame_limit = atoi(v); g_settings_file = NULL; }      /* 30, 50, 60, 0: solo per questa prova */
        else if (!strcmp(line[k], "scheda")) stall_at = (u32)atoi(v);
        else if (!strcmp(line[k], "gl")) g_gl_test = (u32)atoi(v);
        else if (!strcmp(line[k], "file")) { extern int g_no_rows; g_no_rows = !atoi(v); }          /* 0: un lotto alla volta, com'era */
        else if (!strcmp(line[k], "ordine")) { extern int g_no_order; g_no_order = !atoi(v); }      /* 0: i disegni come li manda il gioco */
        else if (!strcmp(line[k], "banco")) g_bench = (u32)atoi(v);
        else if (!strcmp(line[k], "scatola")) box_at = (u32)atoi(v);
        else if (!strcmp(line[k], "ogni")) report_us = (u32)atoi(v) * 1000;
        else if (!strcmp(line[k], "vblank")) last_vblank = strtoull(v, NULL, 10);
        else if (!strcmp(line[k], "passo")) tick_us = (u32)atoi(v);
        else if (!strcmp(line[k], "hz")) { g_hz = atoi(v); if (g_hz != 50) g_hz = 60; }
#ifdef GUEST_PROF
        else if (!strcmp(line[k], "funzioni")) { prof_from = (u32)atoi(v); prof_to = strchr(v, '-') ? (u32)atoi(strchr(v, '-') + 1) : ~0u; }
#endif
#ifdef PARTS
        else if (!strcmp(line[k], "campioni")) { sample_from = (u32)atoi(v); sample_to = strchr(v, '-') ? (u32)atoi(strchr(v, '-') + 1) : ~0u; }
#endif
        else if (!strcmp(line[k], "traccia")) { g_trace_images = calloc((size_t)atoi(v), sizeof(ImageTrace)); g_trace_max = g_trace_images ? (u32)atoi(v) : 0; g_units = calloc((size_t)atoi(v) * 2, sizeof(UnitTrace)); g_units_max = g_units ? (u32)atoi(v) * 2 : 0; }
        else if (!strcmp(line[k], "audio")) g_audio_off = !atoi(v);          /* 0: il gioco non riceve risposte, come senza audio */
        else if (!strcmp(line[k], "suono")) {
            rec_from = (u32)atoi(v); rec_to = strchr(v, '-') ? (u32)atoi(strchr(v, '-') + 1) : rec_from + 500;
            rec_max = (rec_to - rec_from) * 960; rec_buf = malloc(rec_max * 4);
        }
        else if (!strcmp(line[k], "guardia")) patience = (u32)atoi(v);
        else if (!strcmp(line[k], "sonda")) { extern int g_probe_log; g_probe_log = atoi(v); }     /* prove: ogni misura del sole */
        else if (!strcmp(line[k], "testi")) { g_lang_text = atoi(v); g_settings_file = NULL; }     /* 0 giapponese, 1 inglese */
        else if (!strcmp(line[k], "voci")) { g_lang_voice = atoi(v); g_settings_file = NULL; }
        else if (!strcmp(line[k], "veloce")) fast_until = (u32)atoi(v);
        else if (!strcmp(line[k], "rif3")) g_no_refs3 = !atoi(v);            /* 0: le sole texture del canale 2 */
        else if (!strcmp(line[k], "rif")) g_no_refs = !atoi(v);              /* 0: ogni texture passa intera, come prima */
        else if (!strcmp(line[k], "largo")) g_wide = atoi(v);      /* 0: il 4:3 del gioco, stirato */
        else if (!strcmp(line[k], "finish")) g_early_finish = atoi(v);      /* 0: il gioco aspetta il GS vero, come sulla PS2 */
        else if (!strcmp(line[k], "catene")) g_hw_off = !atoi(v);           /* 0: la geometria la fa la VU ricompilata */
        else if (!strcmp(line[k], "salva")) test_save = atoi(v);           /* prove: salvataggi a parte, mai quelli della scheda */
        else if (!strcmp(line[k], "foto")) for (char *t = strtok(v, ","); t && nshots < 32; t = strtok(NULL, ",")) shots[nshots++] = atoi(t);
    }
}
extern const char *g_save_dir;
/* memoria=1: quanto costa inseguire puntatori a caso, nella memoria del gioco e in un blocco contiguo. Dice se contano le pagine. */
static u32 chase(u8 *m, u32 span, u32 line) {
    u32 n = span / line, x = 1;
    for (u32 k = 0; k < n; k++) *(u32 *)(void *)(m + k * line) = k;
    for (u32 k = n - 1; k; k--) { x = x * 1664525u + 1013904223u; u32 j = (x >> 8) % k; u32 *a = (u32 *)(void *)(m + k * line), *b = (u32 *)(void *)(m + j * line), t = *a; *a = *b; *b = t; }      /* un giro solo che le tocca tutte */
    u32 at = 0; u64 t0 = host_usec();
    for (u32 k = 0; k < 400000; k++) at = *(volatile u32 *)(void *)(m + at * line);
    u32 us = (u32)(host_usec() - t0);
    return (us + 200 + (at & 0)) / 400;                                 /* nanosecondi l'uno */
}
static void banco_mem(void) {
    static const u32 span[] = { 16 << 10, 256 << 10, 1 << 20, 4 << 20, 16 << 20 };
    SceUID id = sceKernelAllocMemBlock("banco", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, 16 << 20, NULL);
    SceUID id2 = sceKernelAllocMemBlock("banco2", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 4 << 20, NULL);
    void *p = NULL, *p2 = NULL;
    if (id >= 0) sceKernelGetMemBlockBase(id, &p);
    if (id2 >= 0) sceKernelGetMemBlockBase(id2, &p2);
    rt_log("BANCO memoria: gioco %p, contiguo %p (%08x), blocco %p (%08x)", (void *)g_ram, p, id, p2, id2);
    for (u32 k = 0; k < 5; k++) rt_log("BANCO %5u KB: gioco %u ns, contiguo %u ns, blocco %u ns", span[k] >> 10, chase(g_ram, span[k], 64), p ? chase(p, span[k], 64) : 0, p2 && span[k] <= 4 << 20 ? chase(p2, span[k], 64) : 0);
    memset(g_ram, 0, 16 << 20);
    if (id >= 0) sceKernelFreeMemBlock(id);
    if (id2 >= 0) sceKernelFreeMemBlock(id2);
}
/* ---- prima di partire: c'è tutto? ---- (testi in inglese: la versione è pubblica) */
#define CLOSE "Press X to close"
static void leave(const char *title, const char *body) {
    rt_log("AVVIO: %s | %s", title, body);
    host_log_flush();
    notice(title, body, CLOSE);
    sceKernelExitProcess(0);
}
void host_fatal(const char *why) {
    static _Atomic int stopped; char b[900];
    if (scripted) return;                                                 /* prove: si chiude da solo, com'era */
    if (atomic_exchange(&stopped, 1)) for (;;) sceKernelDelayThread(1000000);     /* un avviso alla volta */
    sceKernelDelayThread(300000);                                         /* la GPU finisce l'immagine in corso */
    snprintf(b, sizeof b, "%s\n\nYour saves are kept. Before opening the game again, copy the file\n" DATA "log.txt\nand attach it to your report.", why);
    notice("The game has stopped", b, CLOSE);
}
static int exists(const char *p) { SceIoStat s; return sceIoGetstat(p, &s) >= 0; }
/* Qualunque nome, si riconoscono dal contenuto. La ISO giapponese è il gioco; il .dat di tools/english.py, o la ISO americana intera, dà testi e voci inglesi. */
static void ready(void) {
    char game[320] = "", b[700], p[320];
    int incomplete = 0, isos = 0; u64 have = 0, want = 0;
    if (!exists("ur0:data/libshacccg.suprx") && !exists("ur0:data/external/libshacccg.suprx"))
        leave("libshacccg.suprx is missing", "The game needs it to draw. You install it once and it works for every game ported to Vita.\n\nInstall and run ShaRKBR33D on this console, wait until it is done, then open the game again.");
    SceUID d = sceIoDopen(DATA);
    SceIoDirent e;
    memset(&e, 0, sizeof e);
    while (d >= 0 && sceIoDread(d, &e) > 0) {
        size_t n = strlen(e.d_name);
        const int dat = n > 4 && !strcasecmp(e.d_name + n - 4, ".dat");
        if (n <= 4 || (!dat && strcasecmp(e.d_name + n - 4, ".iso"))) continue;
        snprintf(p, sizeof p, DATA "%s", e.d_name); isos += !dat;
        if (!g_lang_ready && lang_open(p)) { rt_log("testi e voci inglesi: %s", p); continue; }
        if (dat) continue;
        if (*game || disc_open(p) < 0) continue;
        const int bad = disc_check(&have, &want);
        if (bad == 2) incomplete = 1;
        if (!bad) snprintf(game, sizeof game, "%s", p);
    }
    if (d >= 0) sceIoDclose(d);
    if (!*game && incomplete) { snprintf(b, sizeof b, "The Japanese ISO is %u MB, but it should be %u.\n\nDelete it and copy it again, waiting for the copy to finish.", (u32)(have >> 20), (u32)(want >> 20)); leave("The copy of the ISO is incomplete", b); }
    if (!*game) leave(isos ? "The Japanese disc is missing" : "The game disc is missing",
        "Copy your own ISO of Konjiki no Gashbell!! Gekitou! Saikyou no Mamono-tachi (PS2, Japan, SLPS-25440) to the folder\n" DATA
        "\n\nFor English text and voices also copy zatch-english.dat, made on a PC by english.py from your ISO of Zatch Bell! Mamodo Fury (PS2, USA, SLUS-21363).");
    rt_log("disco: %s", game);
    /* Si gioca lo stesso, ma è bene saperlo: si dice una volta sola. */
    if (g_notice_shot || (!scripted && (!fourth_core || !g_lang_ready) && !exists("ur0:data/zatch-avviso.txt"))) {
        snprintf(b, sizeof b, "%s%s%s", fourth_core ? "" : "CapUnlocker is missing: the game uses three CPU cores instead of four and will be slower.", fourth_core || g_lang_ready ? "" : "\n\n",
                 g_lang_ready ? "" : "Text and voices are Japanese only. To add English, make zatch-english.dat on a PC with english.py and copy it to " DATA);
        notice("You can play, but something is missing", b, "Press X to play. This message will not appear again.");
        notice_end();
        SceUID f = g_notice_shot ? -1 : sceIoOpen("ur0:data/zatch-avviso.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (f >= 0) sceIoClose(f);
    }
}
/* Alla prima partita: giapponese se lo è la console, se no inglese. Poi decide chi gioca (SELECT + triangolo o quadrato). */
static void system_language(void) {
    SceAppUtilInitParam i; SceAppUtilBootParam p; int v = 1;
    memset(&i, 0, sizeof i); memset(&p, 0, sizeof p);
    sceAppUtilInit(&i, &p);
    int e = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &v);
    g_lang_text = g_lang_voice = !(e >= 0 && v == 0);
    rt_log("lingua del sistema: %d (%08x)", v, (unsigned)e);
}
int main(void) {
    sceIoMkdir("ux0:data", 0777); sceIoMkdir(DATA, 0777); sceIoMkdir(DATA "shader", 0777);
    sceIoRemove(DATA "log-prima.txt"); sceIoRename(DATA "log.txt", DATA "log-prima.txt");      /* quello della partita prima: serve se si era chiusa male */
    log_file = sceIoOpen(DATA "log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    log_lock = sceKernelCreateSema("log", 0, 1, 1, NULL);
    log_pen = sceKernelCreateSema("penna", 0, 1, 1, NULL);
    scePowerSetArmClockFrequency(444); scePowerSetBusClockFrequency(222); scePowerSetGpuClockFrequency(222); scePowerSetGpuXbarClockFrequency(166);
    rt_log("Zatch Bell / Gashbell per Vita: ARM %d MHz, GPU %d MHz", scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency());
    static const char *const devs[] = { "ur0:", "ux0:" };
    for (int k = 0; k < 2; k++) {
        struct { s64 all, left; u32 cluster; void *p; } d = { 0, 0, 0, NULL };
        int e = sceIoDevctl(devs[k], 0x3001, NULL, 0, &d, sizeof d);     /* spazio del volume */
        rt_log("%s %u MB liberi su %u, blocchi da %u (%08x)", devs[k], (u32)(d.left >> 20), (u32)(d.all >> 20), d.cluster, (unsigned)e);
    }
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    tv = sceKernelGetModel() == SCE_KERNEL_MODEL_VITATV;
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    system_language();
    try_fourth_core();
    catch_faults();
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    sceKernelChangeThreadPriority(0, 160);
    g_settings_file = "ur0:data/zatch-opzioni.txt";                   /* nella memoria interna */
    g_smooth = 0;                                                    /* la logica va già a 60 passi: niente immagini intermedie */
    read_script(DATA "prova.txt");
    read_script("ur0:data/zatch-prova.txt");                         /* in più, senza toccare la scheda */
    sceIoRemove("ur0:data/zatch-prova.txt");                         /* vale per un avvio solo: una prova dimenticata non deve cambiare il gioco a chi lo usa */
    if (scripted) { sceIoRemove(SPARE); spare_on = 1; }
    if (g_settings_file) settings_load();
    g_save_dir = test_save ? "ur0:data/zatch-prova-save" : DATA "save";
    ready();
    kernel_init();
    tick = host_event_new();
    g_stable_lo = g_ram; g_stable_hi = g_ram + RAM_SIZE;
    if (mem_bench) banco_mem();
    g_gs_event = hw_gs_event;
    pipe_start();
    g_audio_live = 1;
    if (!g_audio_off) host_thread(audio_thread, NULL, "audio");
    host_thread(vblank_thread, NULL, "vblank");
#ifdef PARTS
    if (sample_to) host_thread(sampler, NULL, "vblank");
#endif
#ifdef GUEST_PROF
    prof_start();
#endif
    kernel_run(NULL);
    host_log_flush();
    sceKernelExitProcess(0);
    return 0;
}
