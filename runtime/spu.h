/* spu.h: il chip sonoro (SPU2) visto dal motore audio. */
#pragma once
#include "guest.h"
enum { SPU_MEM = 2 << 20, SPU_HW = 48, SPU_RATE = 48000, SPU_BLOCK = 512 };
typedef struct {
    s16 vol[2];                 /* sinistra, destra: 0x3fff = pieno */
    u16 pitch, adsr1, adsr2;    /* 0x1000 = 48 kHz */
    u32 ssa, lsa;
} SpuReg;
extern SpuReg spu_reg[SPU_HW];
extern u8 spu_mem[SPU_MEM];
extern s16 spu_master[2];
extern s16 spu_wet[2];          /* ritorno del riverbero */
extern u32 spu_send[2];         /* voci mandate al riverbero, una maschera per core */
void spu_key(int core, u32 on, u32 off);
int spu_env(int v);             /* 0 = voce finita */
u32 spu_nax(int v);             /* blocco che si sta leggendo */
u32 spu_endx(int core);         /* voci arrivate a un blocco di fine da quando sono accese */
void spu_reverb(int mode);
void spu_mix(s16 *out, u32 n);  /* n quadri stereo; la chiama un solo thread */
