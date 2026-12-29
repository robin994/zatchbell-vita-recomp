/* vu.h: lo stato di una VU e l'interprete dei microprogrammi (oracolo della ricompilazione). */
#pragma once
#include "guest.h"

typedef struct Vu {
    v128 vf[32];
    v128 acc;
    float q, p, i;
    u32 mac, clip, status;
    u16 vi[16];
    v128 *mem;
    u32 mem_mask;                 /* in quadword */
    u32 *code;                    /* due parole per istruzione: lower, upper */
    u32 code_mask;                /* in istruzioni */
    u16 top, itop;
    u32 pc;                       /* dove si è fermata, per MSCNT */
    void (*kick)(struct Vu *, u32 addr);
    u32 r;                        /* registro R (casuale), solo la mantissa */
} Vu;

struct VuImage;
/* Posizioni, UV e colori restano nel pacchetto finché si può: la catena a mano le legge da lì, e la memoria VU si scrive solo se serve ad altri.
 * Pezzi in sospeso: due buffer, posizioni da 12 byte, UV da 8, quartine di byte da 4 (colori, indici, pesi). Un pezzo sparisce senza essere scritto solo se qualcuno lo copre:
 * supporre che un lotto disegnato non serva più è sbagliato, certi effetti lo rileggono. */
enum { LATE = 16 };
typedef struct { const u8 *src; v128 *mem; u32 at, n, size; s32 w; u32 cmd; } VuLate;       /* w: per le posizioni il valore di w, per i byte 1 se senza segno */
extern VuLate g_vu_late[LATE];
extern int g_ahead;                                          /* chiedere in anticipo le righe di cache */
extern int g_no_late, g_vu_late_n;                           /* quanti in sospeso */
extern u32 g_vu_late_lo, g_vu_late_hi;                       /* tutti qui dentro: quasi sempre basta questo confronto */
void vu_settle_in(u32 at, u32 n);                           /* qualcuno sta per leggere qui */
void vu_late_cover(u32 at, u32 n, int uv);                   /* qualcuno sta per scrivere qui; uv: solo x e y */
/* I lotti rifatti senza passare dalla memoria VU (vif.c): chi tocca il loro posto ce li fa scrivere prima. */
extern u32 g_held_n, g_held_lo, g_held_hi;
void vu_held_hit(u32 at, u32 n);
INL void vu_held(u32 at, u32 n) { if (g_held_n && at < g_held_hi && at + n > g_held_lo) vu_held_hit(at, n); }
INL void vu_settle_hit(u32 at, u32 n) { vu_held(at, n); if (g_vu_late_n && at < g_vu_late_hi && at + n > g_vu_late_lo) vu_settle_in(at, n); }
INL void vu_late_write(u32 at, u32 n, int uv) { vu_held(at, n); if (g_vu_late_n && at < g_vu_late_hi && at + n > g_vu_late_lo) vu_late_cover(at, n, uv); }
INL void vu_late_drop(u32 at, u32 n) { if (g_vu_late_n && at < g_vu_late_hi && at + n > g_vu_late_lo) vu_late_cover(at, n, 0); }
INL void vu_settle_all(void) { if (g_vu_late_n | g_held_n) vu_settle_hit(0, 1024); }
INL const u8 *vu_late_at(u32 at, u32 n, u32 size) { for (int k = 0; k < LATE; k++) { const VuLate *l = &g_vu_late[k]; if (l->src && l->size == size && l->at == at && l->n >= n) return l->src; } return NULL; }
/* Che cosa ha fatto l'ultima catena partita con un riferimento: finché il contesto non cambia, un altro lotto fa lo stesso (lots.c). */
typedef struct { u32 what, color, prim, tags, mesh, alpha, bones; int hud, mt; float move[8]; } ChainLast;
extern ChainLast g_chain_last;
void vu_interp(Vu *v, u32 pc);
void vu_run(Vu *v, u32 pc, const struct VuImage **image);
/* vu_native.c: i kernel che possono aprire o formare una catena da mandare alla GPU */
enum { VR_NONE, VR_BLEND1N, VR_BLEND2N, VR_BLEND2, VR_LIGHT4, VR_COLOR, VR_MV, VR_MT, VR_MVP, VR_MP, VR_HEADS = VR_MP, VR_CLIP, VR_CLIP_CULL, VR_CULL_BACK, VR_CULL_FRONT, VR_KICK, VR_KICK_RAW, VR_FOG };
u8 vu_role(const char *name);
typedef int VuHand(Vu *v, u32 base, u32 off);
VuHand *vu_hand(const char *name);
int vu_zatch(Vu *v, u32 pc, const u8 *lent, u32 n);           /* vu_zatch.c; lent: il lotto è ancora nel pacchetto (n quadword) invece che da top in poi */
const struct VuImage *vu_image(const Vu *v);
int vu_ready(const Vu *v, const struct VuImage *m);           /* le versioni a mano valgono per il microcodice caricato */
int vu_chain(Vu *v, u32 role, u8 (*role_at)(Vu *v, u32 pc));
extern int g_vu_check, g_vu_slow, g_vu_hand;
extern u64 g_vu_static, g_vu_interp, g_vu_bails, g_vu_checked, g_vu_diffs;
extern u64 g_vu_cycles;
