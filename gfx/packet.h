/* packet.h: il confine tra frontend e backend. Il registratore (rec.c) traduce i lotti del GS in
 * pacchetti che contengono tutto: comandi, vertici, texture. Chi li riceve ne è l'unico
 * proprietario finché non li restituisce, quindi il thread GL non legge mai memoria del gioco. */
#pragma once
#include "guest.h"

enum { PK_GV = 16384 };
enum { PK_CMDS = 4096, PK_VERTS = 65536, PK_INDEX = 196608, PK_TEXELS = 4 << 20 , TEX_SLOTS = 1024, RT_SLOTS = 8, POOL = 32, PK_HW = 65536, PK_UNI = 512, PK_BONES = 8192, PK_TAGS = 4096 };   /* POOL: composizioni piccole, bersagli da RT_SLOTS in su */
enum { OP_DRAW, OP_TEXTURE, OP_TARGET, OP_FRAME };
enum { TEX_NONE = 0xffff, TEX_RT = 0x8000 };                            /* TEX_RT | n: bersaglio n */
enum { BL_OFF, BL_MIX, BL_ADD, BL_SUB, BL_ADD_DST, BL_MIX_DST, BL_ONE, BL_INV, BL_DATE_A, BL_DATE_B, BL_OVER, BL_SUB_ONE };   /* DATE: due passate, l'alfa di destinazione diventa min(Ad, As), poi si mescola con quella e si azzera */
enum { AT_OFF, AT_GE, AT_LT };
enum { ZT_ALWAYS, ZT_GEQUAL, ZT_GREATER };
typedef struct {
    u8 op, early;                                                       /* early: composizione che non dipende dalla scena, si esegue prima di tutto il pacchetto */
    union {
        struct { u8 rt, blend, atest, aref, ztest, zwrite, cmask, wrap, nearest, lut; u16 tex; u8 hw, cull; u16 uni; u32 first, count; u16 sc[4]; float su, sv, ou, ov, tu, tv; u8 tint[4]; u8 pm, flat, over, probe, fog, fogcol[3], bank, nbone; u16 bone; } d;
        struct { u16 slot, w, h; u32 at; } t;
        struct { u8 rt; u16 w, h, dw, dh; u8 depth; } r;                /* crea (o ricrea) un bersaglio: misura GS e misura vera */
        struct { u8 rt; } f;
    };
} PkCmd;                                                                /* d.hw: 1 luci, 2 colori, 3 e 4 gli stessi con le ossa (d.bone: la prima matrice, d.nbone quante). d.bank: 0 vertici nel pacchetto, altrimenti il banco dei modelli fermi, più uno. d.lut: la texture è una tavolozza da 256 letta con la profondità */
/* d.su..tv: u = su s + tu t + ou, v = tv s + sv t + ov (tu e tv solo per le strisce). d.tint: tinta per 128. d.pm: il colore si moltiplica anche per l'alfa
 * della texture, come se fosse stata sommata su un foglio nero. d.cull: 1 via i triangoli antiorari, 2 gli orari. d.flat: TCC 0, l'alfa della texture non conta.
 * d.probe: non disegna, conta quanti pixel passano la prova di profondità (g_probe).
 * d.fog: il colore sfuma verso fogcol secondo la nebbia del vertice (PkVertex.f, o i coefficienti in HwParams).
 * d.over: l'alfa può superare 1 (sul GS arriva a 255/128): il colore esce già moltiplicato. */
/* Atlante delle immagini piccole del 2D: il gioco compone schermate intere con tessere 8x8 caricate una alla volta. Una pagina per misura; ogni cella ha
 * un bordo di un texel replicato. Il backend scrive le celle nuove prima di disegnare il pacchetto: chi le riusa aspetta CELL_AGE immagini. */
enum { ATLAS = 4, ATLAS_H = 1024, PK_CELLS = 4096, CELL_AGE = 8 };      /* pagine: lati fino a 8, 16, 32, 64 */
#define ATLAS_W(page) ((page) ? 1024 : 2048)                            /* una dissolvenza tra due disegni a tutto schermo sono 15000 tessere */
typedef struct { u16 x, y; u8 page, w, h; u32 at; } PkCell;             /* w x h texel col bordo compreso, a texel + at */
typedef struct { u32 key; u16 uni, bone; float mid[3]; } PkTag;                       /* un modello disegnato: chi è, e con quali matrici (bone 0xffff: senza ossa) */
typedef struct {
    PkCell *cell; u32 ncell;
    PkTag *tag; u32 ntag;                                               /* per abbinarlo a quello dell'immagine prima (smooth.c) */
    HwVertex *hv; HwParams *uni; float (*bone)[3][4]; u32 nhv, nuni, nbone, hv_slot;                          /* d.hw: gli indici sono di hv */
    PkVertex *gv;                                                       /* posto nella memoria della GPU per i primi PK_GV vertici; NULL dove non c'è */
    u32 ncmd, nvert, nindex, ntexel, end, ticks, at;                               /* end: chiude un fotogramma */
    PkCmd *cmd; PkVertex *vert; u16 *index; u8 *texel;                  /* first e count dei disegni contano indici */
} Packet;
enum { SCREEN_W = 960, SCREEN_H = 544 };
enum { MAIN_H = 448 };                                                  /* i fotogrammi del gioco: 512x448 a 16 bit (menu e 3D), 640x448 a 32 (scene della storia) */
static inline int main_bw(unsigned bw) { return bw == 8 || bw == 10; }

extern const GsBackend rec_backend;
Packet *packet_next(void);                                              /* dell'host: aspetta un pacchetto libero */
void packet_submit(Packet *p);
void rec_finish(void);                                                  /* consegna quello che c'è */
extern struct RecStats { u32 draws, merged, second, textures, texels, hashes, targets, cells; } g_rec;

void gl_init(void);
void *gl_alloc(u32 size);                                                /* memoria che la GPU legge senza copie; NULL dove non c'è */
void *gl_alloc_still(u32 size);
void rec_tick(int flip, u32 us);                                        /* un vblank del gioco; flip: scambio dello schermo, all'istante us */
extern int g_smooth, g_smooth_steps;                                                    /* immagini intermedie tra un passo del gioco e il prossimo */
void gl_run(const Packet *const *p, u32 n);                                           /* solo dal thread GL */
void gl_bench(const Packet *p);                                         /* prove: quanto costa alla GPU ogni cosa */
extern u32 g_bench;                                                     /* pacchetto da mettere sul banco: sotto 30000 il primo da quel vblank, sopra il primo con almeno tanti indici; 0 mai */
void gl_present(int rt);
extern struct GlStats { u32 draws, scenes, light; u64 us[4]; } g_gl;           /* us: scambio, inizio scena, lettura della profondità, caricamento */
extern u32 g_gl_test;                                                    /* prove: 1 nessun disegno, 2 senza indici, 4 senza profondità letta, 8 attesa della GPU a ogni immagine, 16 niente texture nuove, 32 niente ritaglio, 64 niente bersagli piccoli */
extern volatile u32 g_at[8];                                             /* scatola nera: 0 pacchetto GL, 1 comando, 2 operazione, 3 comandi, 4 GS, 5 VU, 6 vertici, 7 indici */
