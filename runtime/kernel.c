/* kernel.c: il kernel della EE rifatto ad alto livello.
 * La EE ha un core solo: ogni thread guest è un thread host, ma ne gira sempre uno
 * (il testimone). Il parallelismo vero sta fuori, tra frontend e backend grafico. */
#include "runtime.h"
#include "lang.h"
#include <setjmp.h>

enum { MAX_THREADS = 64, MAX_SEMAS = 256, MAX_HANDLERS = 32, MAX_POSTS = 64 };
enum { T_FREE, T_DORMANT, T_READY, T_WAIT_SEMA, T_SLEEP, T_SUSPENDED };

typedef struct GThread {
    Ctx ctx;
    int id, state, prio, sema, wakeups, started, suspended;
    u32 entry, stack, stack_size, gp, arg;
    u64 order;
    HostEvent *turn;
    int fresh;                                   /* StartThread su un thread host già vivo: si riparte da capo */
    jmp_buf top;
} GThread;
typedef struct { int used, count, max; } Sema;
typedef struct { int cause; u32 fn, arg; int next; } Handler;
typedef struct { u32 fn, a0, a1; } Post;

static GThread threads[MAX_THREADS];
static Sema semas[MAX_SEMAS];
static GThread *cur;
static u64 order;
static Handler intc[MAX_HANDLERS], dmac[MAX_HANDLERS];
static u32 intc_on, intc_pend, dmac_pend;
static Post posts[MAX_POSTS];
static unsigned post_r, post_w;
static int ie = 1, in_irq;
static volatile int vblank_req;
static u32 heap_end, main_stack;
static u32 vsync_flag[2];
static u32 sif_regs[64];
u64 g_vblanks;
int g_trace, g_interpret, g_spec;
int (*g_call_hook)(Ctx *, u32);

/* ---- tabella delle funzioni ---- */
enum { TEXT_SPAN = 0x148000 };             /* .text finisce a 0x2479f4 */
static GuestFn fn_table[TEXT_SPAN / 4];
static u8 hle_flag[TEXT_SPAN / 4];
extern const GuestEntry hle_entries[];
extern const u32 hle_entry_count;
#define SLOT(a) (((a) - 0x100000u) >> 2)
int guest_is_entry(u32 a) { return a - 0x100000u < TEXT_SPAN && fn_table[SLOT(a)] != NULL; }
GuestFn guest_find(u32 a) { return a - 0x100000u < TEXT_SPAN && !(a & 3) ? fn_table[SLOT(a)] : NULL; }
GuestFn hle_find(u32 a) { return a - 0x100000u < TEXT_SPAN && hle_flag[SLOT(a)] ? fn_table[SLOT(a)] : NULL; }

volatile u32 g_last_call;                 /* ultima funzione chiamata per indirizzo: la legge la sentinella */
/* Un puntatore che la scoperta non ha visto: si va avanti con l'interprete e lo si annota per `roots`. */
static COLD void guest_unknown(Ctx *c, u32 addr) {
    static u32 seen[64], n;
    if (addr - 0x100000u >= TEXT_SPAN || (addr & 3)) rt_fatal(c, "chiamata a %08x, che non è codice", addr);
    u32 k = 0;
    while (k < n && seen[k] != addr) k++;
    if (k == n) { rt_log("RADICE MANCANTE: %08x, chiamata da %08x", addr, c->r[31].w[0]); if (n < 64) seen[n++] = addr; }
    interp_call(c, addr);
}
void guest_call(Ctx *c, u32 addr) {
    g_last_call = addr;
    if (UNLIKELY(g_interpret)) { interp_call(c, addr); return; }
    GuestFn f = guest_find(addr);
    if (UNLIKELY(g_trace & 4)) rt_log("  -> %08x (%08x, %08x, %08x)", addr, arg(c, 0), arg(c, 1), arg(c, 2));
    if (UNLIKELY(!f)) { guest_unknown(c, addr); return; }
    f(c);
}
void guest_bad_jump(Ctx *c, u32 a) { rt_fatal(c, "salto indiretto a %08x fuori tabella", a); }
void guest_stop(Ctx *c, u32 pc) { rt_fatal(c, "codice senza uscita a %08x", pc); }
void guest_break(Ctx *c, u32 pc) { rt_fatal(c, "BREAK a %08x", pc); }

u32 g_language = 0;                                                    /* 0 giapponese, 1 inglese */
__attribute__((weak)) void host_fatal(const char *why) { (void)why; }     /* sulla console: un avviso a schermo */
void rt_fatal(Ctx *c, const char *fmt, ...) {
    va_list ap;
    char buf[512];
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("FATALE: %s", buf);
    if (c) rt_log("  thread %d a0=%08x a1=%08x a2=%08x v0=%08x sp=%08x ra=%08x", cur ? cur->id : -1, arg(c, 0), arg(c, 1),
                  arg(c, 2), c->r[2].w[0], c->r[29].w[0], c->r[31].w[0]);
    diff_report();
    host_log_flush();
    fflush(NULL);
    host_fatal(buf);
    _Exit(1);
}

/* ---- testimone ---- */
static GThread *best(void) {
    GThread *b = NULL;
    for (int k = 1; k < MAX_THREADS; k++) {
        GThread *t = &threads[k];
        if (t->state == T_READY && !t->suspended && (!b || t->prio < b->prio || (t->prio == b->prio && t->order < b->order))) b = t;
    }
    return b;
}
static void thread_main(void *p) {
    GThread *t = p;
    host_fp_mode();
    for (;;) {
        host_event_wait(t->turn);
        setjmp(t->top);                          /* chi era uscito a metà (ExitThread, Terminate) rientra da qui */
        t->fresh = 0;
        memset(&t->ctx, 0, sizeof t->ctx);
        t->ctx.vf[0].f[3] = 1.0f;
        t->ctx.thread = t;
        t->ctx.r[29].d[0] = SX(t->stack + t->stack_size - 0x40);
        t->ctx.r[28].d[0] = SX(t->gp);
        t->ctx.r[4].d[0] = SX(t->arg);
        guest_call(&t->ctx, t->entry);
        t->state = T_DORMANT;                    /* ritorno = ExitThread */
        kernel_enter_new_thread();
    }
}
/* Passa il testimone al migliore. Chi chiama resta fermo finché non torna a lui. */
static void reschedule(int leaving) {
    GThread *me = cur, *t;
    if (in_irq) return;
    for (;;) {
        t = best();
        if (t) break;
        ie = 1;
        hw_timers();
        if (!g_irq && host_idle()) kernel_vblank();        /* nessuno pronto: passa il tempo */
        guest_irq();
    }
    if (t != me) {
        cur = t;
        host_event_set(t->turn);
        if (leaving) return;
        host_event_wait(me->turn);
    } else if (leaving) { host_event_set(me->turn); return; }
    if (me->fresh) longjmp(me->top, 1);
}
void kernel_enter_new_thread(void) { reschedule(1); }
/* Per la sentinella: chi ha il testimone e cosa aspettano gli altri. */
void kernel_where(void) {
    rt_log("  thread %d, interrupt %s%s, segnale %d, vblank in attesa %d, ultima chiamata %08x", cur ? cur->id : -1, ie ? "accesi" : "spenti", in_irq ? " (dentro un gestore)" : "", g_irq, vblank_req, g_last_call);
    hw_where();
    rt_log("  interrupt accesi %04x, in attesa %04x", intc_on, intc_pend);
    for (int k = 0; k < MAX_THREADS; k++)
        if (threads[k].state != T_FREE && threads[k].state != T_DORMANT) rt_log("  thread %d: stato %d, codice %08x, semaforo %d", k, threads[k].state, threads[k].entry, threads[k].sema);
}
static void ready(GThread *t) { t->state = T_READY; t->order = ++order; }
static void preempt(void) {
    GThread *t = best();
    if (!in_irq && t && t != cur && (cur->state != T_READY || t->prio < cur->prio)) reschedule(0);
}

/* ---- interrupt ---- */
int kernel_ie(void) { return ie; }
int kernel_in_irq(void) { return in_irq; }
void cop0_ie(Ctx *c, int on) { (void)c; IMPURE(); ie = on; if (on && g_irq) guest_irq(); }
/* DiIntr e EIntr del gioco (0x243080, 0x2430d8): stanno attorno a ogni conto con le matrici, migliaia di volte a passo. Rendono se erano accesi. */
void hle_di(Ctx *c) { IMPURE(); c->r[2].w[0] = ie != 0; c->r[2].w[1] = 0; ie = 0; }
void hle_ei(Ctx *c) { IMPURE(); const u32 was = ie != 0; ie = 1; if (UNLIKELY(g_irq)) guest_irq(); c->r[2].w[0] = was; c->r[2].w[1] = 0; }
void kernel_raise_intc(int cause) { intc_pend |= 1u << cause; g_irq = 1; }
void kernel_raise_dmac(int ch) { dmac_pend |= 1u << ch; g_irq = 1; }
void kernel_post(u32 fn, u32 a0, u32 a1) {
    if (post_w - post_r >= MAX_POSTS) rt_fatal(NULL, "troppe callback in coda");
    posts[post_w++ % MAX_POSTS] = (Post){ fn, a0, a1 };
    g_irq = 1;
}
void kernel_request_vblank(void) { vblank_req = 1; g_irq = 1; }

static Ctx irq_ctx;
static void irq_call(u32 fn, u32 a0, u32 a1, u32 a2) {
    Ctx *c = &irq_ctx;
    c->r[29].d[0] = 0x000ff000;
    c->r[28].d[0] = threads[1].ctx.r[28].d[0];
    c->r[4].d[0] = SX(a0);
    c->r[5].d[0] = SX(a1);
    c->r[6].d[0] = SX(a2);
    c->vf[0] = QZ;
    c->vf[0].f[3] = 1.0f;
    c->thread = cur;
    guest_call(c, fn);
}
static void run_handlers(Handler *h, int cause) {
    for (int k = 0; k < MAX_HANDLERS; k++)
        if (h[k].fn && h[k].cause == cause) irq_call(h[k].fn, (u32)cause, h[k].arg, 0);
}
static void irq_body(void);
void guest_irq(void) {
    if (in_irq || !ie || g_spec) return;
    IMPURE();
    MARK(0x50, irq_body());
}
static void irq_body(void) {
    if (vblank_req && g_early_finish > 1) g_early_vblank += (u32)hw_gs_early_ack();       /* prima di in_irq: il gestore del gioco guarda FINISH e poi il vblank, e scambia subito */
    in_irq = 1;
    while (g_irq) {
        g_irq = 0;
        if (vblank_req) { vblank_req = 0; MARK(0x51, kernel_vblank()); }
        hw_gs_poll();
        hw_chain_poll();
        while (post_r != post_w) {
            Post p = posts[post_r++ % MAX_POSTS];
            irq_call(p.fn, p.a0, p.a1, 0);
        }
        for (int k = 0; k < 10; k++)
            if (dmac_pend >> k & 1 && !hw_dma_done(k)) dmac_pend &= ~(1u << k);        /* il gioco ha già azzerato D_STAT: l'interrupt non c'è più */
            else if (dmac_pend >> k & 1 && !hw_dma_masked(k)) { dmac_pend &= ~(1u << k); hw_dma_ack(k); run_handlers(dmac, k); }
        for (int k = 0; k < 16; k++)
            if (intc_pend >> k & 1) { intc_pend &= ~(1u << k); if (intc_on >> k & 1) run_handlers(intc, k); }
    }
    in_irq = 0;
    if (cur) preempt();
}
void kernel_vblank(void) {
    g_vblanks++;
    hw_vsync(1);
    hw_vsync(0);
    hw_timers();
    gfx_vblank();
    iop_vblank();
    if (vsync_flag[0]) { W32(vsync_flag[0], 1); if (vsync_flag[1]) W64(vsync_flag[1], hw_gs(0x1000)); vsync_flag[0] = 0; }
    kernel_raise_intc(2);
    kernel_raise_intc(3);
}

/* ---- syscall ---- */
static int add_handler(Handler *h, int cause, u32 fn, int next, u32 a) {
    for (int k = 0; k < MAX_HANDLERS; k++)
        if (!h[k].fn) { h[k] = (Handler){ cause, fn, a, next }; return k + 1; }
    return -1;
}
static int sema_signal(int id) {
    if (id <= 0 || id >= MAX_SEMAS || !semas[id].used) return -1;
    GThread *w = NULL;
    for (int k = 1; k < MAX_THREADS; k++)
        if (threads[k].state == T_WAIT_SEMA && threads[k].sema == id && (!w || threads[k].order < w->order)) w = &threads[k];
    if (w) { ready(w); w->ctx.r[2].d[0] = SX((u32)id); }
    else if (semas[id].count < semas[id].max) semas[id].count++;
    return id;
}
static int wakeup(int id) {
    if (id <= 0 || id >= MAX_THREADS || threads[id].state == T_FREE) return -1;
    if (threads[id].state == T_SLEEP) ready(&threads[id]);
    else threads[id].wakeups++;
    return id;
}
static const char *const names[128] = {
    [2] = "GsSetCrt", [4] = "Exit", [16] = "AddIntcHandler", [17] = "RemoveIntcHandler", [18] = "AddDmacHandler",
    [20] = "EnableIntc", [22] = "EnableDmac", [32] = "CreateThread", [34] = "StartThread", [41] = "ChangeThreadPriority",
    [60] = "SetupThread", [61] = "SetupHeap", [64] = "CreateSema", [65] = "DeleteSema", [116] = "SetSyscall",
};

void guest_syscall(Ctx *c, u32 pc) {
    s32 n = (s32)c->r[3].w[0];
    u32 a0 = arg(c, 0), a1 = arg(c, 1), a2 = arg(c, 2), a3 = arg(c, 3);
    int inirq = n < 0;
    GThread *me = c->thread;
    IMPURE();
    if (n < 0) n = -n;
    if ((g_trace & 1) && n < 128 && names[n]) rt_log("sys %s(%x,%x,%x,%x)", names[n], a0, a1, a2, a3);
    switch (n) {
    case 2: ret(c, 0); return;
    case 4: rt_log("Exit(%d) dopo %llu vblank", (int)a0, (unsigned long long)g_vblanks); fflush(NULL); exit(0);
    case 16: ret(c, (u32)add_handler(intc, (int)a0, a1, (int)a2, a3)); return;
    case 17: if (a1 - 1 < MAX_HANDLERS) intc[a1 - 1].fn = 0; ret(c, 0); return;
    case 18: ret(c, (u32)add_handler(dmac, (int)a0, a1, (int)a2, a3)); return;
    case 19: if (a1 - 1 < MAX_HANDLERS) dmac[a1 - 1].fn = 0; ret(c, 0); return;
    case 20: case 26: ret(c, !(intc_on >> a0 & 1)); intc_on |= 1u << a0; return;
    case 21: case 27: ret(c, intc_on >> a0 & 1); intc_on &= ~(1u << a0); return;
    case 22: case 28: ret(c, 1); hw_dma_enable((int)a0, 1); return;
    case 23: case 29: ret(c, 1); hw_dma_enable((int)a0, 0); return;
    case 252: case 254: ret(c, 0x40); return;                     /* SetAlarm: usata solo dai timeout */
    case 253: case 255: ret(c, 0); return;
    case 32: {
        for (int k = 1; k < MAX_THREADS; k++)
            if (threads[k].state == T_FREE) {
                GThread *t = &threads[k];
                t->id = k;
                t->state = T_DORMANT;
                t->entry = R32(a0 + 4);
                t->stack = R32(a0 + 8);
                t->stack_size = R32(a0 + 12);
                t->gp = R32(a0 + 16);
                t->prio = (int)R32(a0 + 20);
                t->wakeups = t->suspended = 0;
                if (!t->turn) t->turn = host_event_new();
                rt_log("thread %d: codice %08x stack %08x+%x priorità %d", k, t->entry, t->stack, t->stack_size, t->prio);
                ret(c, (u32)k);
                return;
            }
        ret(c, ~0u); return; }
    case 33: if (a0 < MAX_THREADS) threads[a0].state = T_FREE; ret(c, a0); return;
    case 34: {
        GThread *t = &threads[a0 & 63];
        if (t->state != T_DORMANT) { ret(c, ~0u); return; }
        t->arg = a1;
        if (!t->started) { t->started = 1; host_thread(thread_main, t, "ee"); } else t->fresh = 1;
        ready(t);
        ret(c, a0);
        preempt();
        return; }
    case 35: case 36:
        me->state = n == 36 ? T_FREE : T_DORMANT;
        reschedule(0);
        return;
    case 37: case 38: if (a0 < MAX_THREADS && threads[a0].state != T_FREE) threads[a0].state = T_DORMANT; ret(c, a0); return;
    case 41: case 42: { GThread *t = &threads[a0 & 63]; ret(c, (u32)t->prio); t->prio = (int)a1; if (!inirq) preempt(); return; }
    case 43: case 44:
        ret(c, a0);
        if (cur && cur->state == T_READY && cur->prio == (int)a0) cur->order = ++order;
        if (!inirq) reschedule(0);
        return;
    case 47: ret(c, (u32)(cur ? cur->id : 1)); return;
    case 48: case 49: {
        GThread *t = &threads[(a0 ? a0 : (u32)cur->id) & 63];
        static const u32 st[] = { 0, 0x10, 2, 4, 4, 8 };
        if (a1) {
            W32(a1, t == cur ? 1 : st[t->state]); W32(a1 + 4, t->entry); W32(a1 + 8, t->stack); W32(a1 + 12, t->stack_size);
            W32(a1 + 16, t->gp); W32(a1 + 20, (u32)t->prio); W32(a1 + 24, (u32)t->prio);
        }
        ret(c, t == cur ? 1 : st[t->state]);
        return; }
    case 50:
        ret(c, (u32)me->id);
        if (me->wakeups > 0) { me->wakeups--; return; }
        me->state = T_SLEEP;
        reschedule(0);
        return;
    case 51: case 52: ret(c, (u32)wakeup((int)a0)); if (!inirq) preempt(); return;
    case 53: case 54: { GThread *t = &threads[a0 & 63]; ret(c, (u32)t->wakeups); t->wakeups = 0; return; }
    case 55: case 56: threads[a0 & 63].suspended = 1; ret(c, a0); if (!inirq) reschedule(0); return;
    case 57: case 58: threads[a0 & 63].suspended = 0; ret(c, a0); if (!inirq) preempt(); return;
    case 60: {                                                   /* SetupThread(gp, stack, size, args, root) */
        u32 size = a2, top = a1 == ~0u ? RAM_SIZE : a1 + size;
        main_stack = top - size; rt_log("stack %08x-%08x", main_stack, top);
        me->gp = a0; me->stack = main_stack; me->stack_size = size;
        c->r[28].d[0] = SX(a0);
        W32(a3, 1);                                              /* argc, argv[0] */
        W32(a3 + 4, a3 + 0x48);
        W32(a3 + 8, 0);
        strcpy((char *)g_ram + a3 + 0x48, "cdrom0:\\SLPS_254.40;1");
        ret(c, top - 0x2a0);
        return; }
    case 61: heap_end = a1 == ~0u ? main_stack : a0 + a1; rt_log("heap %08x-%08x", a0, heap_end); ret(c, heap_end); return;
    case 62: ret(c, heap_end); return;
    case 64:
        for (int k = 1; k < MAX_SEMAS; k++)
            if (!semas[k].used) { semas[k] = (Sema){ 1, (int)R32(a0 + 8), (int)R32(a0 + 4) }; if (semas[k].max <= 0) semas[k].max = 1; ret(c, (u32)k); return; }
        ret(c, ~0u); return;
    case 65: if (a0 < MAX_SEMAS) semas[a0].used = 0; ret(c, a0); return;
    case 66: case 67: ret(c, (u32)sema_signal((int)a0)); if (!inirq) preempt(); return;
    case 68:
        if (a0 >= MAX_SEMAS || !semas[a0].used) { ret(c, ~0u); return; }
        ret(c, a0);
        if (semas[a0].count > 0) { semas[a0].count--; return; }
        if (in_irq) rt_fatal(c, "WaitSema(%d) dentro un interrupt, da %08x", (int)a0, pc);
        me->state = T_WAIT_SEMA; me->sema = (int)a0; me->order = ++order;
        reschedule(0);
        return;
    case 69: case 70:
        if (a0 < MAX_SEMAS && semas[a0].used && semas[a0].count > 0) { semas[a0].count--; ret(c, a0); } else ret(c, ~0u);
        return;
    case 71: case 72: W32(a1, (u32)semas[a0 & 255].count); W32(a1 + 4, (u32)semas[a0 & 255].max); ret(c, a0); return;
    case 74: ret(c, 0); return;
    case 75: W32(a0, 0x2u << 16 | 1u << 13 | g_language << 16); ret(c, 0); return;
    case 96: case 97: case 98: ret(c, 0); return;                /* KSeg0, Enable/DisableCache */
    case 100: case 104: ret(c, 0); return;                       /* FlushCache */
    case 107: ret(c, 0); return;                                 /* SifStopDma */
    case 110: case 111: ret(c, 0); return;
    case 112: ret(c, hw_gs_imr(0, 0)); return;                   /* GsGetIMR, GsPutIMR */
    case 113: ret(c, hw_gs_imr(1, a0)); return;
    case 115: vsync_flag[0] = a0; vsync_flag[1] = a1; ret(c, 0); return;
    case 116: ret(c, 0); return;
    case 118: ret(c, ~0u); return;                               /* SifDmaStat: finito */
    case 119:                                                    /* SifSetDma: {da, a, byte, modo} */
        for (u32 k = 0; k < a1; k++) {
            u32 e = a0 + 16 * k, n = R32(e + 8);
            if (g_trace & 1) rt_log("SIF: %08x -> %08x, %u byte", R32(e), R32(e + 4), n);
        }
        ret(c, 1); return;
    case 120: ret(c, 0); return;
    case 121: sif_regs[a0 & 63] = a1; ret(c, 0); return;
    case 122: ret(c, a0 == 4 ? 0x70000u : sif_regs[a0 & 63]); return;
    case 124: ret(c, ~0u); return;                               /* Deci2: nessun debugger */
    case 127: ret(c, RAM_SIZE); return;
    default: rt_fatal(c, "syscall %d non implementata, da %08x", n, pc);
    }
}

/* ---- avvio ---- */
void kernel_init(void) {
    for (u32 k = 0; k < guest_entry_count; k++) fn_table[SLOT(guest_entries[k].addr)] = guest_entries[k].fn;
    for (u32 k = 0; k < hle_entry_count; k++) { fn_table[SLOT(hle_entries[k].addr)] = hle_entries[k].fn; hle_flag[SLOT(hle_entries[k].addr)] = 1; }
    hw_init();
    sif_init();
}
/* L'eseguibile: da un file, o (elf NULL) direttamente dal disco. */
static int elf_read(FILE *f, u64 disc, u32 off, void *dst, u32 n) {
    if (!f) return disc_read(disc + off, dst, n) == (int)n;
    return !fseek(f, (long)off, SEEK_SET) && fread(dst, 1, n, f) == n;
}
void kernel_run(const char *elf) {
    FILE *f = elf ? fopen(elf, "rb") : NULL;
    u8 h[0x54];
    u32 ph[8], lsn = 0, size;
    if (elf ? !f : disc_find("SLPS_254.40", &lsn, &size)) rt_fatal(NULL, "non trovo l'eseguibile %s", elf ? elf : "SLPS_254.40 nel disco");
    u64 at = (u64)lsn * 2048;
    if (!elf_read(f, at, 0, h, sizeof h)) rt_fatal(NULL, "non leggo l'eseguibile");
    u32 table; u16 count;
    memcpy(&table, h + 28, 4); memcpy(&count, h + 44, 2);
    for (u32 k = 0; k < count; k++) {
        if (!elf_read(f, at, table + 32 * k, ph, 32)) rt_fatal(NULL, "ELF troncato");
        if (ph[0] != 1 || !ph[4]) continue;
        if (ph[2] >= RAM_SIZE || ph[4] > RAM_SIZE - ph[2] || !elf_read(f, at, ph[1], g_ram + ph[2], ph[4])) rt_fatal(NULL, "ELF troncato");
    }
    if (f) fclose(f);
    lang_index(); lang_sync();
#ifndef __vita__
    if (getenv("SCENE")) { lang_dump(getenv("SCENE")); return; }
#endif
    GThread *t = &threads[1];
    t->id = 1; t->state = T_READY; t->prio = 1; t->turn = host_event_new(); t->started = 1;
    cur = t;
    t->ctx.vf[0].f[3] = 1.0f;
    t->ctx.thread = t;
    t->ctx.r[29].d[0] = 0x01fff000;
    host_fp_mode();
    guest_call(&t->ctx, guest_entry_point);
    rt_log("il gioco è uscito da main");
}
