/* runtime.h: interfacce interne del runtime (kernel, IOP, disco, host). */
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "guest.h"

/* ---- errori e registro ---- */
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rt_fatal(Ctx *c, const char *fmt, ...) __attribute__((format(printf, 2, 3), noreturn));
extern int g_trace;               /* 1 syscall/RPC, 2 anche hardware */

/* ---- chiamate ---- */
extern int g_interpret;
extern int (*g_call_hook)(Ctx *c, u32 addr);   /* solo interprete: 1 = già eseguita */
void interp_call(Ctx *c, u32 addr);
GuestFn hle_find(u32 addr);
int guest_is_entry(u32 addr);
GuestFn guest_find(u32 addr);
/* Prove differenziali: una funzione che tocca kernel, HLE o hardware non è confrontabile;
 * IMPURE() la interrompe prima che lo faccia. Fuori dalle prove non costa nulla. */
extern int g_spec;
void diff_report(void);
void diff_abort(void) __attribute__((noreturn));
#define IMPURE() do { if (UNLIKELY(g_spec)) diff_abort(); } while (0)

INL u32 arg(Ctx *c, int n) { return c->r[4 + n].w[0]; }
INL void ret(Ctx *c, u32 v) { c->r[2].d[0] = SX(v); }

/* ---- kernel ---- */
void kernel_init(void);
void kernel_run(const char *elf);
void kernel_post(u32 fn, u32 a0, u32 a1); /* callback guest a livello di interrupt */
void kernel_raise_intc(int cause);
void kernel_raise_dmac(int channel);
void kernel_vblank(void);
void kernel_request_vblank(void);
void guest_irq(void);
extern u64 g_vblanks;
extern u32 g_watch_strat;            /* --strat IND con --interp: traccia lo script di quell'oggetto */
int kernel_ie(void);
int kernel_in_irq(void);
void kernel_enter_new_thread(void);

/* ---- hardware ---- */
void hw_init(void);
u64 hw_read(u32 a, int size);
void hw_write(u32 a, u64 v, int size);
v128 hw_read128(u32 a);
void hw_write128(u32 a, v128 v);

int hw_dma_masked(int ch);
int hw_dma_done(int ch);
void hw_dma_enable(int ch, int on);
void hw_dma_ack(int ch);
void hw_vsync(int start);
void hw_gs_event(u32 reg, u64 v);                          /* dal thread del GS */
void hw_where(void);
extern u32 g_timer_saved;                                 /* eventi dei timer consegnati appena prima di una scrittura */
extern int g_hz;                                          /* vblank al secondo */
void hw_gs_poll(void);
const u8 *hw_gs_early(const u8 *d, u32 n);                   /* se è la fine di un'immagine la rende senza segnali */
int hw_gs_early_ack(void);                                /* il gioco sta aspettando: 1 se la fine è stata confermata adesso */
extern int g_early_finish;
extern u32 g_early_vblank;
u32 hw_gs_imr(int set, u32 v);
void host_wake(void);                                      /* sveglia chi sta in host_idle */
void hw_timers(void);
u32 hw_timer_wait(u32 most);
u64 hw_gs(u32 off);
extern u64 g_dma_count[10], g_dma_qwords[10];

/* ---- IOP e disco ---- */
void iop_vblank(void);
void sif_init(void);
int disc_open(const char *path);
int disc_open_usa(const char *path, const char *name, u32 *lsn, u32 *size);
int disc_open_pack(const char *path, u32 *head);                 /* zatch-english.dat, fatto da tools/english.py */
int disc_find(const char *name, u32 *lsn, u32 *size);   /* nome senza ";1" */
int disc_check(u64 *have, u64 *want);/* dopo disc_open: 0 a posto, 1 un altro gioco, 2 copia incompleta */
int disc_read(u64 offset, void *dst, u32 size);
extern u32 g_language;               /* quella che la console dichiara al gioco */
void host_fatal(const char *why);
void disc_stream_start(u64 offset, void *dst, u32 size);   /* una lettura alla volta, senza fermare chi la chiede */
int disc_stream_work(u32 max);                             /* la chiama il thread dell'audio */
int disc_stream_poll(void);                                /* 0 in corso, 1 fatta, -1 fallita */

/* ---- audio ---- */
void audio_call(u32 fno, const u8 *in, u32 in_size, u8 *out, u32 out_size);
void file_call(u32 fno, const u8 *in, u32 in_size, u8 *out, u32 out_size);
void audio_vblank(void);
void audio_wav(const char *path);
extern int g_audio_live, g_audio_off;

/* ---- host (posix o vita) ---- */
typedef struct HostEvent HostEvent;
void host_log_flush(void);           /* prima di uscire: scrive ciò che resta del registro */
HostEvent *host_event_new(void);
void host_event_set(HostEvent *e);
void host_event_wait(HostEvent *e);
extern struct ListStats { u64 us, bytes, us2, bytes2; u32 runs, nodes, runs2; } g_list;              /* 2: il canale delle texture */
extern u32 g_ring_kb; extern int g_pace;
void host_thread(void (*fn)(void *), void *arg, const char *name);
void host_fp_mode(void);
/* Thread grafici: il modo in cui il NEON lavora comunque (al più vicino, denormali a zero, NaN fissi). Sulla console cambia solo i conti scalari;
 * negli emulatori con dynarmic evita due cambi di modo attorno a ogni istruzione NEON. */
void host_fp_vector(void);
u64 host_usec(void);
void vif0_feed(const u8 *d, u32 n);
void host_alive(void);            /* segno di vita per il guardiano */
int host_idle(void);              /* nessun thread guest pronto: aspetta il prossimo vblank */

/* ---- uscita grafica: il confine tra frontend e backend ---- */
void gfx_feed(int channel, const u8 *data, u32 bytes);   /* 0 VIF0, 1 VIF1, 2 GIF */
void gfx_dma_end(int channel, u32 qwords);
extern int g_dma_defer;
typedef struct { u32 at, size; const u8 *copy; } Moving;  /* pezzo di lista che il gioco riscriverà: se ne legge la copia */
enum { MOVING = 8, MATERIALS = 0x4cbf00, MATERIALS_SIZE = 1023 * 176 + 96, MOVING_LO = 0x2774e0, MOVING_GAP = 0x3d0700, MOVING_HI = MATERIALS + MATERIALS_SIZE };      /* MATERIALS: 1024 schede di materiale da 176 byte, 96 per la lista (0x1dbee0) */
extern _Atomic u32 g_cards_seen;
extern Moving g_moving[]; extern u32 g_moving_n;
int gfx_chain_done(void);                                /* la VU ha letto tutte le liste */
void hw_chain_poll(void);
const u8 *hw_chain_piece(const u8 *d, u32 n);            /* dal thread della VU */
void hw_chain_read(void);
void hw_chain_signal(void);
int gfx_chain(u32 tadr);                                 /* 1 se la catena del VIF1 la legge un altro thread */
/* Nel profilo delle funzioni (CNK_FUNCS) il codice nostro finiva sul conto della funzione del gioco che lo chiama: qui dichiara un numero suo. */
#ifdef GUEST_PROF
#define MARK(k, code) do { extern volatile u32 g_prof; const u32 mk_ = g_prof; g_prof = (k); code; g_prof = mk_; } while (0)
#else
#define MARK(k, code) do { code; } while (0)
#endif
void gfx_memory_wait(void);                              /* prima di riscrivere la memoria dal disco */
void gfx_chain_wait(void);                               /* finché non ha finito */
void vif1_chain(u32 tadr, const Moving *mv, u32 nmv, void (*feed)(void *u, const u8 *d, u32 n), int (*pair)(const u8 *code, const u8 *d, u32 n), void *u);      /* pair: può prendersi un'etichetta e i suoi dati in un colpo solo */
int vif1_tiles_ok(void); int vif1_tile(const u8 *head, const u8 *texel, const u8 *place);      /* gfx/vif.c: una tessera 2D dalle sue tre etichette */
u32 vif1_run(const u8 *t);                              /* gfx/vif.c: una fila di lotti conosciuti in un colpo; quanti byte di lista saltare */
void zrow_ahead(const u8 *t);
void zlot_ahead(const u8 *p);                            /* gfx/zlots.c */
void gfx_vblank(void);
