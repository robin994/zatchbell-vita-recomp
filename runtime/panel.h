/* panel.h: il pannello EXTRA (lingua di testi e voci). */
#pragma once
#include <stdatomic.h>
#include "guest.h"
enum { PANEL_W = 540, PANEL_H = 228 };
extern _Atomic u32 g_panel_ver;                                           /* 0: chiuso */
const u8 *panel_image(u32 ver);                                           /* RGBA, PANEL_W x PANEL_H */
int panel_pad(u32 *buttons, u8 *sticks);
