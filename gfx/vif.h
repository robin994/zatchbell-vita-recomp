/* vif.h: registri di un VIF e UNPACK. */
#pragma once
#include "guest.h"
#include "gfx.h"
typedef struct { v128 data[4], keep[4], fill[4]; } Masks;            /* per ciclo: dal pacchetto, com'era, da ROW o COL */
typedef struct { u32 cl, wl, mode, mask, row[4], col[4], base, ofst, tops, itops, dbf; u32 ready[11]; Masks masks; int late; } Vif;       /* masks vale per ready */
extern int g_vif_slow;                                         /* 1: la lettura di prima, un comando alla volta (prove) */
void vif_unpack(Vif *f, v128 *mem, u32 mem_mask, u32 cmd, u32 imm, u32 num, const u8 *p);
int vu_late_add(const Vif *f, v128 *mem, const u8 *p, u32 at, u32 n, u32 size, s32 w);      /* 1 se resta in sospeso */
u32 vif_unpack_size(const Vif *f, u32 cmd, u32 num);          /* byte dopo il comando */
