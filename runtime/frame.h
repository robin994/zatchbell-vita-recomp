/* frame.h: il passo del gioco, separato dai fotogrammi disegnati. */
#pragma once
#include "runtime.h"
enum { FR_UPDATE, FR_DRAW, FR_SEND, FR_IDLE, FR_KINDS };
struct FrameStats { u64 steps, drawn, late, us[FR_KINDS]; };
extern struct FrameStats g_frame;
extern int g_frame_mode;         /* 0: come l'originale, un disegno a ogni passo; 1: disegno saltato quando si è in ritardo; N > 1: un disegno ogni N passi (prove) */
extern int g_frame_smooth;       /* immagini a un istante qualsiasi tra due passi (vedi frame.c); 0: solo sui passi */
extern int g_frame_images, g_frame_alpha;
extern u64 g_tick_us;            /* quando è arrivato l'ultimo vblank */
void gfx_image(void);            /* un'immagine è completa: allo schermo senza aspettare il vblank */
void host_nap(void);
extern int g_frame_lockstep;     /* prove: il vblank arriva quando il gioco lo aspetta, non dall'orologio */
extern int g_frame_limit;        /* immagini al secondo al massimo: 30, 50, 60, 0 senza limite (settings.c) */
extern const char *g_settings_file;
void settings_load(void);
int pipe_room(void);             /* la catena grafica può prendere un altro fotogramma */
void frame_report(void);         /* costo di ogni chiamata del ciclo principale */
extern u32 g_frame_keep;
/* Prove: ogni passo e ogni immagine del core 0, con la chiamata più lenta. */
typedef struct { u32 at, us, vblank, image, slow, slow_us, wait; } UnitTrace;
extern UnitTrace *g_units; extern u32 g_units_max;
extern FILE *g_frame_trace;         /* prove: traccia dello stato a ogni passo */
int frame_drawing(void);
extern int g_frame_idle;                   /* il gioco aspetta il prossimo passo o la prossima immagine */                  /* il passo in corso finirà sullo schermo */
extern int g_skin_check;                  /* prove: confronta la deformazione riscritta con l'originale */
