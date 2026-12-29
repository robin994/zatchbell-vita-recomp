/* smooth.h: le immagini tra un passo del gioco e il prossimo. */
#pragma once
#include "gfx.h"
#include "packet.h"
typedef struct { const HwParams *uni; const float (*bone)[3][4]; } SmoothPose;
typedef struct { u32 uni, bone; } SmoothBase;                  /* dove cominciano le matrici di un pacchetto in quelle della scena */
void smooth_begin(void);
void smooth_add(const Packet *p, SmoothBase *o);               /* un pezzo della scena nuova */
int smooth_pose(float t, SmoothPose *o);                       /* le matrici a t (0-1) tra la scena prima e questa; 0 se non si può (stacco, scena nuova) */
void smooth_end(void);                                         /* questa diventa quella di prima */
void smooth_cut(void);                                         /* quella di prima non vale più */
extern struct SmoothStats { u32 images, cuts, uni, uni_found, bone, bone_found, spun, swapped; float moved; } g_smoothed;                  /* moved: strada della telecamera, solo con passi=N */
typedef struct { u32 at, flip, ticks, steps; float moved; } StepTrace;      /* prove: passi=N, una riga a scena */
extern StepTrace *g_steps; extern u32 g_steps_max, g_steps_n;
