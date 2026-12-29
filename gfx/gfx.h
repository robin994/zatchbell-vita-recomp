/* gfx.h: la catena grafica. VIF1 -> VU1 -> GIF -> registri GS -> lotti di disegno -> backend.
 * Il frontend (gioco) produce solo byte; tutto quello che sta qui gira sui thread grafici. */
#pragma once
#include "guest.h"

/* ---- memoria GS: 4 MB con la disposizione vera a pagine e blocchi ---- */
enum { GS_MEM = 4 << 20 };
enum { CT32 = 0, CT24 = 1, CT16 = 2, CT16S = 10, T8 = 19, T4 = 20, T8H = 27, T4HL = 36, T4HH = 44, Z32 = 48, Z24 = 49, Z16 = 50, Z16S = 58 };
extern u8 g_vram[GS_MEM];
extern u32 g_block_ver[GS_MEM / 256];     /* cresce a ogni scrittura nel blocco da 256 byte */
extern u32 g_vram_ver;
void gsmem_init(void);
u32 gsmem_addr32(u32 bp, u32 bw, int psm, int x, int y);   /* in byte */
u32 gsmem_read(u32 bp, u32 bw, int psm, int x, int y);
void gsmem_write(u32 bp, u32 bw, int psm, int x, int y, u32 v);
void gsmem_write_row(u32 bp, u32 bw, int psm, int x, int y, const u8 *s, u32 n);
int gsmem_bpp(int psm);
void gsmem_region(u32 bp, u32 bw, int psm, int x0, int y0, int w, int h, u8 *out);      /* indici di T8 o T4, uno per byte */
u32 gsmem_newest(u32 bp, u32 bw, int psm, int w, int h);        /* versione più recente tra i blocchi di un'immagine */
u64 gsmem_hash(u32 bp, u32 bw, int psm, int w, int h);
void gsmem_decode(u32 bp, u32 bw, int psm, int w, int h, const u32 *pal, u32 *out, u32 ta);   /* RGBA con alfa GS; ta: TA0 | AEM << 8 | TA1 << 16 */
typedef struct { u32 bp, bw, w, h; int psm; u64 hash; const u8 *data; } GsImage;                /* immagine intera non ancora scritta, lineare */
/* Profilo a campione, solo per le prove (-DPARTS): ogni sezione segna il suo numero e un thread lo legge 2000 volte al secondo. Un
 * cronometro sulla Vita costa 0,7 microsecondi: a migliaia per immagine falsavano la misura. t: 0 core del GS, 1 core dei vertici. */
#ifdef PARTS
extern volatile u32 g_section[2];
#define PART(t, k, code) do { u32 o_ = g_section[t]; g_section[t] = (k); code; g_section[t] = o_; } while (0)
#else
#define PART(t, k, code) do { code; } while (0)
#endif
enum { SEC_IDLE = 63, SEC_PROG = 64 };                          /* in attesa; da SEC_PROG in su i microprogrammi */
struct Blob;
int gsmem_image(u32 bp, u32 bw, int psm, u32 w, u32 h, const u8 *d, struct Blob *known);
/* Un'immagine già vista allo stesso indirizzo: il core dei vertici manda al GS un riferimento invece dei dati. */
typedef struct { const u8 *d; u32 n, ticket, turn, sum[16]; struct Blob *blob; u32 serial; _Atomic u32 bound; } ImageSource;
int image_pin(ImageSource *s);                                   /* dal core dei vertici */
void image_begin(void);                                          /* dal GS, prima e dopo i dati di un'immagine nuova */
void image_bind(ImageSource *s, u32 ticket, u32 n);
const u8 *image_data(struct Blob *b, u32 *n);
void image_unpin(struct Blob *b);
void gif_image(int p, struct Blob *b);
const GsImage *gsmem_pending(u32 bp, u32 bw, int psm, u32 w, u32 h);
const GsImage *gsmem_pending_clut(u32 cbp);
void gsmem_decode_linear(const GsImage *m, const u32 *pal, u32 *out, u32 ta);
extern struct ImageStats { u32 taken, written, copied; } g_images;          /* immagini prese, blocchi scritti davvero, byte copiati */
extern int g_upload_eager;
extern int g_unpack_slow, g_upload_slow, g_mesh_slow;
void gsmem_clut(u32 cbp, int cpsm, int four, u32 *out);          /* tavolozza CSM1 */

/* ---- stato e vertici ---- */
enum { Z_MAX = 65535 };                                         /* CNK usa solo profondità a 16 bit: z/65536, così il piano vicino del gioco è quello della scheda */
typedef struct { s32 x, y; u32 z; u8 rgba[4]; float s, t, q; u16 u, v; u8 fog; } GsVertex;   /* x,y: 12.4 già senza offset */
typedef struct { float x, y, z, w, u, v, f; u8 c[4]; } PkVertex;   /* pronto per la GPU: x,y in pixel GS; z 0-1; w = 1/q; u,v già per w; f: nebbia, 1 = niente */
typedef struct {
    u8 kind;                      /* 0 punti, 1 linee, 2 triangoli, 3 sprite */
    u8 iip, tme, fge, abe, aa1, fst;
    u8 pabe, colclamp, dthe, fba, ta0, ta1, aem;
    u32 fogcol;
    u64 tex0, tex1, clamp, alpha, test, frame, zbuf, scissor, miptbp1, miptbp2;
} GsState;

/* ---- strisce che trasforma la GPU ----
 * Le catene di kernel dei modelli fanno ciò che fa uno shader: matrice e luci. La VU passa i vertici com'erano (vu_native.c). */
typedef struct { float x, y, z, u, v; u8 c[4]; } HwVertex;           /* c: colore e alfa, o normale * 127 + 128 */
/* u: 0-3 matrice per colonne, fino ai pixel del GS; 4 colore ambiente e alfa (senza luci: nebbia = w x + y, 0-255); 5-7 direzioni di quattro luci; 8-11 i loro colori (in w di 8 e 9 l'origine dello schermo) */
/* In Zatch (zlots.c): 0-3 matrice per colonne; 4 nebbia (pendenza, minimo, inizio); 5 colore; 6 spessore del contorno, scorrimento della texture, segno di w nella nebbia;
 * 7, 12, 13 direzioni delle luci; 8-10 i loro colori (in w di 8 e 9 l'origine dello schermo); 11 ambiente. */
typedef struct { float u[14][4]; } HwParams;
enum { HW_LIT = 1, HW_COLOR = 2, HW_PARAMS = 8, HW_CULL_BACK = 16, HW_CULL_FRONT = 32, HW_REF = 64, HW_SKIN = 128, HW_BONES = 256, HW_MOVE = 512, HW_TOON = 1024 };      /* HW_TOON: luce a fumetto, e poi la sagoma nera */
/* Come si disegna un riferimento (PkCmd.d.hw): 0 vertici della CPU. */
enum { ZK_LINE = 1, ZK_RIGID, ZK_TOON, ZK_SKIN };
/* 16:9 (runtime/wide.c, vu_native.c): lo schermo della Vita contro il 4:3 del gioco */
#define WIDE (960.f / 544 * 3 / 4)
extern int g_wide;
enum { HV_SKIP = 1, HV_FLIP = 2, HV_FAN = 4 };                       /* per vertice: non chiude un triangolo; triangolo dispari di una striscia; ventaglio */
typedef struct { u32 what, n, prim, alpha; } HwMesh;             /* alpha: minimo | massimo << 8. Poi HwParams se cambiano, n vertici, n byte HV_ */
typedef struct { u8 *(*open)(const HwMesh *m, u32 size); void (*done)(void); } HwSink;
/* HW_REF: al posto di vertici e byte, dove sono già (lots.c). box: minimo e massimo di u, poi di v. */
enum { LOT_BANKS = 8, BANK_VERTS = 65536 };
/* HW_SKIN: i vertici sono a riposo e li muove la GPU (due ossa, il peso della prima su 16 bit). HW_BONES: prima del riferimento arriva la tavolozza nuova,
 * il conto in 16 byte e poi le matrici per righe. HW_MOVE: sei numeri, la texture che scorre: u' = m0 u + m1 v + m2, v' = m3 u + m4 v + m5. */
enum { BONES = 64 };
typedef struct { u8 a, b, hi, lo; } HwSkin;
typedef struct { u32 n, ver; float m[BONES][3][4]; u32 nfresh; u8 fresh[BONES]; } HwPalette;      /* fresh: le ossa arrivate con l'ultimo lotto */
extern HwPalette g_palette; extern float g_move[8];                /* gli ultimi arrivati, dal thread GS */
typedef struct { const HwVertex *v; const HwSkin *skin; const u8 *f; const u16 *index; u32 ni, bank, alpha, bones; float box[4], mid[3]; } HwRef;      /* mid: il centro dei vertici */
void lots_init(void *(*alloc)(u32));
void lots_image(void);
int bank_put(const HwVertex *v, const HwSkin *skin, const u8 *f, u32 n, u32 *bank, u32 *first, u32 *ni, u32 *gen);
const u16 *lots_index(u32 k);
int bank_alive(u32 b, u16 gen);
extern const u8 *g_stable_lo, *g_stable_hi;
/* zlots.c */
/* HW_REF di Zatch: una fila di lotti con lo stesso stato, come tratti { primo indice, quanti } di un banco. HwMesh.n: indici in tutto. */
enum { RUN_MAX = 48, RUN_INDEX = 3072 };
typedef struct { u32 bank, nr, ni, pad, r[RUN_MAX][2]; } HwRun;
struct Vu;
int zlot(const struct Vu *v, const u8 *p, u32 n, int skin, int toon);
int zlot_fast(const struct Vu *v, u32 top, const u8 *p, u32 num);
u32 zlot_run(const struct Vu *v, u32 top, const u8 *t, u32 *size);
u32 vif1_run(const u8 *t);                                 /* vif.c */
void zlot_ahead(const u8 *p);
void zlots_flush(void);
extern u32 g_zlot_const, g_zlot_bone;
void vif1_forget(void);
int vif1_pair(const u8 *code, const u8 *d, u32 n);       /* vif.c: un comando arrivato da solo e il pezzo dopo; 1 se era un lotto conosciuto ed è fatto */
void zlots_image(void); void zlots_forget(void);
extern int g_zlots_off;
extern struct ZlotStats { u32 hits, verts, built, changed, refused, full, params, bones, palettes, runs, pieces, quick, rows, learnt, inrow; } g_zlots;
const HwVertex *lots_bank(u32 k);
const HwSkin *lots_skin(u32 k);
extern _Atomic u32 g_bank_ver[LOT_BANKS];
extern int g_no_quick, g_no_lots, g_no_banks, g_lot_check, g_lot_on;
extern struct LotStats { u32 still, hits, built, verts, recycled, changed, changing, full, painted, checked, wrong, torn, loose, bytes, quick, evicted, written; } g_lots;
u32 hw_strip(u16 *o, const u8 *f, u32 n, u32 base);
extern struct ChainStats { u32 lots, verts, fresh; } g_chains;
extern HwSink g_hw_sink;                                          /* vuoto: i vertici li fa la CPU */
extern int g_hw_off;
void gif_hw(const u8 *d);

/* ---- backend: chi disegna davvero ---- */
typedef struct {
    void (*draw)(const GsState *s, const GsVertex *v, u32 n);
    void (*vram_write)(u32 first_block, u32 last_block);      /* la CPU ha scritto in memoria GS */
    void (*vram_read)(const GsState *cur);                    /* sta per leggerla */
    void (*frame)(u64 pmode, u64 dispfb, u64 display, u64 bgcolor);
    void (*mesh)(const GsState *s, const PkVertex *v, u32 n, const u16 *index, u32 ni, u32 amin, u32 amax);   /* facoltativo: triangoli dal percorso nativo */
    /* facoltativo: una striscia per la GPU; same: niente è cambiato dall'ultima, salvo i parametri se fresh */
    void (*hw)(const GsState *s, const HwMesh *m, const HwParams *p, const HwRun *run, int same);
    void (*probe)(const GsState *s, u32 bp, u32 bw, u32 psm, u32 x, u32 y, u32 w, u32 h);      /* il gioco rilegge un riquadro di profondità: quanta parte è vuota (0)? */
    /* facoltativo: una tessera 8x8 come quella appena disegnata, con altri texel e in un altro posto. 0: non si può, si fa come al solito */
    int (*tile)(const u8 *texel, s32 x0, s32 y0, s32 x1, s32 y1);
} GsBackend;
extern int g_probe_log;                                         /* prove: scrive ogni misura, per confrontare GPU e software */
extern volatile u32 g_probe;                                    /* la risposta, 0-256 */
extern const GsBackend *g_backend;
extern void (*g_gs_event)(u32 reg, u64 v);                      /* SIGNAL (0x60) e FINISH (0x61), dal thread del GS */
extern const GsBackend soft_backend;

/* ---- ingressi ---- */
void vif1_feed(const u8 *d, u32 n);
void vif1_lot(const u8 *p, u32 n, u32 slot);
void vif1_feed_held(const u8 *d, u32 n);                      /* i dati restano dove sono fino a vif1_release */
void vif1_release(void);
void vif1_state(int save);
void vif1_reset(void);
void gif_feed(int path, const u8 *d, u32 qwc);                /* path 1-3 */
void gif_kick(const v128 *mem, u32 addr, u32 mask);           /* XGKICK */
u32 gif_packet_size(const v128 *mem, u32 addr, u32 mask);     /* quadword di un pacchetto XGKICK, fino a EOP */
void gif_packet(const u8 *d, u32 qwc);                        /* un pacchetto XGKICK già copiato */
typedef struct { void (*feed)(int path, const u8 *d, u32 qwc); void (*kick)(const v128 *mem, u32 addr, u32 mask);
    u8 *(*open)(u32 qwc); void (*done)(void);
    u8 *(*ready)(u32 bytes); } GifLink;                              /* lotti già pronti per la GPU: vedi ReadyMesh; finisce con done */
/* Una striscia di vertici pronti (posizioni ancora col centro del GS), da vu_zatch.c a gif_ready: questa testa e n PkVertex. */
typedef struct { u32 prim, n; u64 skip; u32 lo, hi, rest[2]; } ReadyMesh;      /* skip: bit k, il vertice k non chiude un triangolo; lo, hi: l'alfa */
void gif_ready(const u8 *d, u32 n);
extern int g_vu_ready;                                           /* 0: la VU scrive i pacchetti GIF di prima */
/* open, done: facoltativi, più pacchetti già in fila, scritti dove li legge il GS */
/* Una tessera 2D da 8x8 a 8 bit: intestazione del trasferimento (96 byte), pixel (64) e sprite (112), in un messaggio solo. */
/* Confronto di pochi byte: la memcmp della libreria va a parole di quattro, e qui se ne fanno migliaia a immagine. */
#include <arm_neon.h>
INL int same_mem(const void *a, const void *b, u32 n) {
    const u8 *p = (const u8 *)a, *q = (const u8 *)b;
    uint8x16_t d = vdupq_n_u8(0);
    for (; n >= 16; n -= 16, p += 16, q += 16) d = vorrq_u8(d, veorq_u8(vld1q_u8(p), vld1q_u8(q)));
    u32 e = 0;
    for (; n >= 4; n -= 4, p += 4, q += 4) { u32 x, y; memcpy(&x, p, 4); memcpy(&y, q, 4); e |= x ^ y; }
    for (; n; n--, p++, q++) e |= (u32)(*p ^ *q);
    const uint32x2_t h = vreinterpret_u32_u8(vorr_u8(vget_low_u8(d), vget_high_u8(d)));
    return !(e | vget_lane_u32(h, 0) | vget_lane_u32(h, 1));
}
enum { TILE = 272, TILE_MORE = 80 };                             /* TILE_MORE: ogni tessera dopo la prima di una fila: 64 texel e i due angoli */
extern void (*g_tiles_sink)(const u8 *first, const u8 *more, u32 n);
void gif_tiles(const u8 *d, u32 n);
int vif1_tiles_ok(void);
int vif1_tile(const u8 *head, const u8 *texel, const u8 *place);
int gif_tile(const u8 *d, u32 qwc);
extern const u8 *g_tile; extern u32 g_tile_bp;              /* i pixel della tessera che si sta disegnando: non ancora nella memoria grafica */
void gs_tile_out(void);                                      /* ce li mette: chi legge la memoria grafica per altre strade la chiama prima */
extern GifLink g_gif_link;                                    /* dove il VIF1 e la VU1 mandano i dati GIF */
void gs_reset(void);
void gs_flush(void);                                          /* chiude il lotto aperto */
void gs_frame(u64 pmode, u64 dispfb, u64 display, u64 bg);
int soft_dump(const char *path, u64 dispfb, u64 display);
extern struct GfxStats { u32 prims, batches, kicks, mscal, uploads, upload_bytes, fast, slow; } g_gfx;   /* fast, slow: vertici per i due percorsi */
