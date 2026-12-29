/* lots.h: vedi lots.c */
#pragma once
#include <stdatomic.h>
#include "gfx.h"
/* LOT_MIN: 256 byte esatti sono i 16 GIFtag che precedono un modello da 16 strisce: presi per un lotto gli toglievano la strada breve. */
enum { LOT_MIN = 272, LOT_MAX = 4080, LOT_SLOTS = 32768, LOT_STILL = 1u << 30, LOT_CHANGES = 2u << 30 };
extern u32 g_lot_min;                                      /* LOT_MIN, 256 nelle prove */
extern _Atomic u32 g_lot_ready[LOT_SLOTS];
extern const u8 *g_stable_lo, *g_stable_hi;
typedef struct { u32 what, n, prim, tags, pos, uv, extra, idx, wgt, color; } LotSign;    /* tags: impronta dei GIFtag; pos, uv, extra (colori o normali), idx e wgt (ossa): dove, dall'inizio del pezzo */
INL u32 lot_key(const u8 *p, u32 n) { return (u32)(p - g_stable_lo) >> 4 << 8 | n >> 4; }          /* memoria del gioco: 32 MB; i due bit alti restano per lo stato */
INL u32 lot_slot(const u8 *p) { return ((u32)(p - g_stable_lo) >> 4) * 0x9e3779b1u >> 17 & ~3u; }
/* Dalla logica: LOT_STILL, LOT_CHANGES o 0 se non si sa ancora. */
INL u32 lot_state(const u8 *p, u32 n, u32 *slot) {
    const u32 key = lot_key(p, n), at = lot_slot(p);
    for (u32 k = 0; k < 4; k++) { const u32 v = atomic_load_explicit(&g_lot_ready[at + k], memory_order_relaxed); if ((v & 0x3fffffffu) == key && v) { *slot = at + k; return v & 0xc0000000u; } }
    return 0;
}
void lot_learn(const u8 *p, const u8 *d, u32 n);
int lot_open(const u8 *p, u32 n, u32 slot);
typedef struct { u32 mask, pc, top; } LotQuick;                /* come lascia il VIF: maschera, avvio, quadword scritte */
int lot_quick(u32 ver, u32 pro, LotQuick *o);
void lot_done(u32 ver, u32 pro, u32 npro, u32 ran, int simple, u32 mask, u32 pc, u32 top);
u32 lot_top(void);
void lot_close(void);
int lot_holds(const u8 *a, u32 n);
const HwRef *lot_find(const LotSign *s);
int lot_wants(u32 n);
const HwRef *lot_keep(const LotSign *s, const HwVertex *v, const HwSkin *skin, u32 bones, const u8 *f, u32 n, u32 alpha);
