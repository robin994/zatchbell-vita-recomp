/* frame.c: il ciclo principale. Il gioco disegna a ogni passo, come l'originale; le immagini in più tra un passo e l'altro le fa il renderer (gfx/smooth.c). */
#include "lang.h"
#include "frame.h"

struct FrameStats g_frame;
u64 g_tick_us;
int g_frame_mode, g_frame_lockstep, g_frame_smooth, g_frame_images = 1, g_frame_alpha = -1, g_frame_idle, g_skin_check;
u32 g_frame_keep, g_frame_at, g_moving_n = 5, g_units_max;
UnitTrace *g_units;
FILE *g_frame_trace;
/* Schede dei materiali, materiale di riserva e le piccole liste fisse: quanto le liste di un'immagine leggono nei dati del gioco (il resto è doppio). */
Moving g_moving[MOVING] = { { MATERIALS, 0, NULL }, { 0x3d06a0, 96, NULL }, { 0x3b4180, 0x1880, NULL }, { 0x2774e0, 0x40, NULL }, { 0x27b960, 0x80, NULL } };
int frame_drawing(void) { return 1; }
void frame_call(Ctx *c, u32 addr) { guest_call(c, addr); }
void frame_report(void) {}
void settings_save(void);
/* 0x1d2210: un giro del ciclo di gioco (logica + pacchetti di un fotogramma). */
void o_001d2210(Ctx *c);
void zatch_frame(Ctx *c) {
    lang_sync(); settings_save();
    g_frame.steps++;
    o_001d2210(c);
}
/* 0x2285a0, sceVu0ViewScreenMatrix: la sola lente del gioco (f13 scala orizzontale). In 16:9 si vede di più ai lati, a pixel quadrati. */
extern int g_wide;
void o_002285a0(Ctx *c);
void zatch_lens(Ctx *c) {
    if (g_wide) c->f[13] *= 4 * 544 / (3.0f * 960);
    o_002285a0(c);
}
/* 0x1d94a8, gestore del vblank. La logica va a passi da 1/60 e a ogni giro recupera i vblank passati; qui l'originale sveglia il ciclo ogni 2:
 * svegliandolo a ognuno si hanno 60 immagini al secondo alla stessa velocità di gioco. */
void zatch_vsync(Ctx *c) {
    enum { ELAPSED = 0x3acb40, SINCE = 0x277380, WAITING = 0x277384, SEMA = 0x277388 };
    mem_w32(ELAPSED, mem_r32(ELAPSED) + 1);
    mem_w32(SINCE, mem_r32(SINCE) + 1);
    if (mem_r32(WAITING) && mem_r32(SINCE) >= (g_frame_limit == 30 ? 2u : 1u)) { c->r[4].d[0] = mem_r32(SEMA); guest_call(c, 0x23ab50); }
    ret(c, 0);
}
void hle_syncv(Ctx *c) {
    u64 n = g_vblanks;
    IMPURE();
    while (g_vblanks == n) { g_frame_idle = 1; if (host_idle()) kernel_request_vblank(); if (g_irq) guest_irq(); }
    g_frame_idle = 0;
    ret(c, (u32)hw_gs(0x1000));
}
