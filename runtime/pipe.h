/* pipe.h: la catena grafica su più thread. Gioco -> [anello] -> VIF1/VU1 -> [anello] -> GIF/GS e
 * texture -> [pacchetti] -> GL. Ogni passaggio ha un solo produttore e un solo consumatore. */
#pragma once
#include "frame.h"
#include "runtime.h"
void pipe_start(void);
void pipe_feed(int channel, const u8 *d, u32 n);     /* dal thread del gioco */
int pipe_chain(u32 tadr);                            /* la lista di un'immagine, letta sul posto */
void pipe_chain_wait(void);
void pipe_lots_wait(void);
void pipe_vblank(const u64 regs[4]);
void pipe_drain(void);                               /* aspetta che sia tutto disegnato (prove) */
/* dell'host, chiamate dal thread GL */
void host_gl_open(void);
/* tempo passato a lavorare, in microsecondi, per thread: gioco fermo ad aspettare, VU, GS, GL */
extern struct PipeStats { u64 vu, gs, gl, game_wait, frames, vu_wait_out, gs_wait_out; } g_pipe;
extern struct RefStats { u32 refs, sent, bytes; } g_refs, g_refs3;                 /* immagini passate per riferimento, copiate, byte copiati */
/* Traccia delle prove, una riga a immagine: tempo di lavoro di ogni core in microsecondi. Spenta costa un confronto. */
typedef struct { u32 at, vblank, vu, gs, gl, swap, ready, ee, cmds, index; } ImageTrace;
extern ImageTrace *g_trace_images; extern u32 g_trace_max;
void pipe_push(void);                                                  /* prima di ogni attesa del gioco */
extern const u8 *g_stable_lo, *g_stable_hi;
extern int g_no_refs, g_no_refs3;
