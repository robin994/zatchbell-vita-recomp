/* gsmem.c: memoria del GS. Le tabelle dicono in che ordine stanno blocchi e pixel. */
#include <stdatomic.h>
#include <arm_neon.h>
#include <stdlib.h>
#include "gfx.h"
u8 g_vram[GS_MEM];
u32 g_block_ver[GS_MEM / 256], g_vram_ver;

static const u8 blk32[4][8] = { { 0, 1, 4, 5, 16, 17, 20, 21 }, { 2, 3, 6, 7, 18, 19, 22, 23 }, { 8, 9, 12, 13, 24, 25, 28, 29 }, { 10, 11, 14, 15, 26, 27, 30, 31 } };
static const u8 blk32z[4][8] = { { 24, 25, 28, 29, 8, 9, 12, 13 }, { 26, 27, 30, 31, 10, 11, 14, 15 }, { 16, 17, 20, 21, 0, 1, 4, 5 }, { 18, 19, 22, 23, 2, 3, 6, 7 } };
static const u8 blk16[8][4] = { { 0, 2, 8, 10 }, { 1, 3, 9, 11 }, { 4, 6, 12, 14 }, { 5, 7, 13, 15 }, { 16, 18, 24, 26 }, { 17, 19, 25, 27 }, { 20, 22, 28, 30 }, { 21, 23, 29, 31 } };
static const u8 blk16s[8][4] = { { 0, 2, 16, 18 }, { 1, 3, 17, 19 }, { 8, 10, 24, 26 }, { 9, 11, 25, 27 }, { 4, 6, 20, 22 }, { 5, 7, 21, 23 }, { 12, 14, 28, 30 }, { 13, 15, 29, 31 } };
static const u8 blk16z[8][4] = { { 24, 26, 16, 18 }, { 25, 27, 17, 19 }, { 28, 30, 20, 22 }, { 29, 31, 21, 23 }, { 8, 10, 0, 2 }, { 9, 11, 1, 3 }, { 12, 14, 4, 6 }, { 13, 15, 5, 7 } };
static const u8 blk16sz[8][4] = { { 24, 26, 8, 10 }, { 25, 27, 9, 11 }, { 16, 18, 0, 2 }, { 17, 19, 1, 3 }, { 28, 30, 12, 14 }, { 29, 31, 13, 15 }, { 20, 22, 4, 6 }, { 21, 23, 5, 7 } };

/* Posizione dei pixel nel blocco da 256 byte: si ricavano da poche regole invece di quattro tabelle a mano. */
static u8 col32[8][8], col16[8][16], col8[16][16];
static u16 col4[16][32];

void gsmem_init(void) {
    static const u8 r8[4][16] = {
        { 0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54 }, { 8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62 },
        { 33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23 }, { 41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31 } };
    static const u8 r4[4][8] = { { 0, 8, 32, 40, 64, 72, 96, 104 }, { 16, 24, 48, 56, 80, 88, 112, 120 }, { 65, 73, 97, 105, 1, 9, 33, 41 }, { 81, 89, 113, 121, 17, 25, 49, 57 } };
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) col32[y][x] = (u8)(16 * (y / 2) + 2 * (y & 1) + (x & 1) + 4 * (x >> 1));
        for (int x = 0; x < 16; x++) { static const u8 e[8] = { 0, 2, 8, 10, 16, 18, 24, 26 }; col16[y][x] = (u8)(32 * (y / 2) + 4 * (y & 1) + e[x & 7] + (x >> 3)); }
    }
    for (int y = 0; y < 16; y++) {
        int q = y >> 2, odd = q & 1;
        for (int x = 0; x < 16; x++) {
            /* nelle colonne dispari le metà alte e basse sono scambiate */
            int r = y & 3, v = r8[r][odd ? (x & 8) | ((x + 4) & 7) : x];
            col8[y][x] = (u8)(q * 64 + v);
        }
        for (int x = 0; x < 32; x++) {
            int r = y & 3, k = x & 7, v = r4[r][odd ? (k + 4) & 7 : k] + 2 * (x >> 3);
            col4[y][x] = (u16)(q * 128 + v);
        }
    }
}
int gsmem_bpp(int psm) {
    switch (psm) { case CT32: case Z32: return 32; case CT24: case Z24: return 24; case T8: case T8H: return 8; case T4: case T4HL: case T4HH: return 4; default: return 16; }
}
/* Indirizzo in byte (per T4 in mezzi byte). */
u32 gsmem_addr32(u32 bp, u32 bw, int psm, int x, int y) {
    u32 page, blk, off;
    x &= 2047; y &= 2047;
    switch (psm) {
    case CT16: case CT16S: case Z16: case Z16S:
        page = (u32)(y >> 6) * bw + (u32)(x >> 6);
        { const u8 (*t)[4] = psm == CT16 ? blk16 : psm == CT16S ? blk16s : psm == Z16 ? blk16z : blk16sz; blk = t[y >> 3 & 7][x >> 4 & 3]; }
        off = 2u * col16[y & 7][x & 15];
        break;
    case T8:
        page = (u32)(y >> 6) * (bw >> 1) + (u32)(x >> 7);
        blk = blk32[y >> 4 & 3][x >> 4 & 7];
        off = col8[y & 15][x & 15];
        break;
    case T4:
        page = (u32)(y >> 7) * (bw >> 1) + (u32)(x >> 7);
        blk = blk16[y >> 4 & 7][x >> 5 & 3];
        return ((((bp + page * 32 + blk) & 0x3fff) << 8) << 1) + col4[y & 15][x & 31];
    default:
        page = (u32)(y >> 5) * bw + (u32)(x >> 6);
        blk = (psm == Z32 || psm == Z24 ? blk32z : blk32)[y >> 3 & 3][x >> 3 & 7];
        off = 4u * col32[y & 7][x & 7];
    }
    return (((bp + page * 32 + blk) & 0x3fff) << 8) + off;
}
/* ---- immagini in attesa ----
 * Il gioco ricarica le texture a ogni fotogramma, sempre uguali e una per ogni uso. Comporle nella memoria GS per poi
 * rileggerle da lì costa più del disegno: un'immagine intera resta com'è arrivata, lineare, in un magazzino indicizzato
 * per contenuto, e i blocchi che copre ricordano di chi sono. Chi tocca quei blocchi in altro modo la fa scrivere davvero. */
typedef struct Blob { u64 hash; u32 bytes, refs, last; u8 *data; _Atomic u32 serial, pins; } Blob;    /* serial cambia quando il contenuto se ne va; pins: riferimenti in viaggio */
typedef struct { GsImage i; u32 blocks, owned; Blob *blob; } Image;
enum { NBLOB = 4096, NIMAGE = 2048, BLOB_MAX = 20 << 20 };
static Blob blobs[NBLOB];
static Image images[NIMAGE];                       /* la 0 non si usa */
static u16 owner[GS_MEM / 256], owner_at[GS_MEM / 256];     /* di che immagine è il blocco, e quale blocco ne è */
static const u16 *shape(u32 bw, int psm, u32 w, u32 h, u32 sx, u32 sy);
static u32 blob_bytes, blob_clock;
int g_upload_eager;                                /* prove: niente attesa */
struct ImageStats g_images;

static u64 linear_hash(const u8 *d, u32 n) {
    uint32x4_t a = vdupq_n_u32(0x9e3779b1u ^ n), b = vdupq_n_u32(0x85ebca77u);
    for (; n >= 32; n -= 32, d += 32) {
#ifndef __aarch64__
        __builtin_prefetch(d + 192);
#endif
        a = vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d)), a, 0x01000193u);
        b = vmlaq_n_u32(vreinterpretq_u32_u8(vld1q_u8(d + 16)), b, 0x01000193u);
        a = veorq_u32(a, vshrq_n_u32(b, 15));
    }
    a = veorq_u32(vmulq_n_u32(a, 0xcc9e2d51u), vextq_u32(b, b, 1));
    u32 v[4]; vst1q_u32(v, a);
    return ((u64)(v[0] * 31u + v[2]) << 32) ^ (v[1] * 0x1b873593u + v[3] * 7u + v[0]) ^ 0x4c494e00000000ull;
}
/* Il core dei vertici può star spedendo un riferimento a questo contenuto: prima si cambia il numero, poi si guarda. */
static int blob_drop(Blob *b) {
    atomic_fetch_add(&b->serial, 1);
    if (atomic_load(&b->pins)) { atomic_fetch_sub(&b->serial, 1); return 0; }
    blob_bytes -= b->bytes; free(b->data); b->data = NULL;
    return 1;
}
static Blob *blob_for(const u8 *d, u32 n) {
    u64 h = linear_hash(d, n);
    u32 at = (u32)(h ^ h >> 32) % NBLOB, k;
    Blob *b = NULL;
    blob_clock++;
    for (k = 0; k < 16; k++) {                     /* pochi tentativi vicini; altrimenti si rimpiazza il più vecchio di quelli */
        Blob *q = &blobs[(at + k) % NBLOB];
        if (q->data && q->hash == h && q->bytes == n) { q->last = blob_clock; return q; }
        if (q->refs || atomic_load(&q->pins)) continue;
        if (!b || (b->data && (!q->data || q->last < b->last))) b = q;
    }
    if (!b) return NULL;
    if (b->data && !blob_drop(b)) return NULL;
    while (blob_bytes + n > BLOB_MAX) {
        Blob *o = NULL;
        for (k = 0; k < NBLOB; k++) if (blobs[k].data && !blobs[k].refs && !atomic_load(&blobs[k].pins) && (!o || blobs[k].last < o->last)) o = &blobs[k];
        if (!o) return NULL;
        if (!blob_drop(o)) return NULL;
    }
    b->data = malloc(n);
    if (!b->data) return NULL;
    memcpy(b->data, d, n);
    b->hash = h; b->bytes = n; b->last = blob_clock;
    blob_bytes += n;
    g_images.copied += n;
    return b;
}
static void block_size(int psm, int *bw, int *bh);
static u32 block_at(u32 bp, u32 bw, int psm, int x, int y);
static void leave(u32 id, u32 n) { if ((images[id].owned -= n) == 0) images[id].blob->refs--; }
static void disown(u32 id) { leave(id, 1); }
/* Scrive davvero un blocco solo: spesso chi lo tocca sta coprendo i resti di un'immagine che nessuno leggerà più. */
static void write_block(u32 b) {
    u32 id = owner[b], ver = g_block_ver[b], bpp, pitch;
    const Image *m = &images[id];
    int sx, sy, x, y;
    block_size(m->i.psm, &sx, &sy);
    bpp = (u32)gsmem_bpp(m->i.psm); pitch = m->i.w * bpp / 8;
    x = owner_at[b] % (m->i.w / (u32)sx) * sx; y = owner_at[b] / (m->i.w / (u32)sx) * sy;
    owner[b] = 0;
    for (int j = 0; j < sy; j++) gsmem_write_row(m->i.bp, m->i.bw, m->i.psm, x, y + j, m->i.data + (u32)(y + j) * pitch + (u32)x * bpp / 8, (u32)sx);
    g_block_ver[b] = ver;
    disown(id);
    g_images.written++;
}
static COLD void write_out(u32 id) { for (u32 b = 0; b < GS_MEM / 256; b++) if (owner[b] == id) write_block(b); }
#define TOUCH(b) do { u32 t_ = (b) & (GS_MEM / 256 - 1); if (UNLIKELY(owner[t_] != 0)) write_block(t_); } while (0)
/* 1 se l'immagine è stata presa in attesa; 0 se va scritta subito. */
static Blob *taken;                                 /* l'ultimo contenuto accettato */
int gsmem_image(u32 bp, u32 bw, int psm, u32 w, u32 h, const u8 *d, Blob *b) {        /* b: contenuto già noto, d non serve */
    static u32 at;
    int sx, sy;
    if (g_upload_eager || (psm != T8 && psm != T4 && psm != CT32 && psm != CT16)) return 0;
    u32 bytes = w * h * (u32)gsmem_bpp(psm) / 8, id = 0;
    block_size(psm, &sx, &sy);
    if (bytes < 1024 || w % (u32)sx || h % (u32)sy || w > bw * 64 || bytes > GS_MEM / 2) return 0;       /* piccolissime: si scrivono subito */
    if (!b) b = blob_for(d, bytes);
    if (!b) return 0;
    b->last = ++blob_clock; taken = b;
    u32 o = owner[bp & 0x3fff];
    g_images.taken++;
    if (o && images[o].blob == b && images[o].owned == images[o].blocks && images[o].i.bp == bp && images[o].i.bw == bw && images[o].i.psm == psm && images[o].i.w == w && images[o].i.h == h) return 1;
    for (u32 k = 0; k < NIMAGE && !id; k++) { at = at % (NIMAGE - 1) + 1; if (!images[at].owned) id = at; }
    if (!id) { at = at % (NIMAGE - 1) + 1; write_out(id = at); }
    Image *m = &images[id];
    b->refs++;                                                                       /* prima di lasciare i vecchi: potrebbero essere lo stesso contenuto */
    *m = (Image){ { bp, bw, w, h, psm, b->hash, b->data }, 0, 0, b };
    u32 n = w / (u32)sx * (h / (u32)sy), from = 0, left = 0;                         /* i blocchi vicini sono quasi sempre della stessa immagine: si lasciano insieme */
    const u16 *tab = shape(bw, psm, w, h, (u32)sx, (u32)sy);
    for (u32 k = 0; k < n; k++) {
        u32 q = (bp + tab[k]) & 0x3fff, was = owner[q];
        if (was != from) { if (left) leave(from, left); from = was; left = 0; }
        left += was != 0;
        owner[q] = (u16)id; owner_at[q] = (u16)k;
        g_block_ver[q] = g_vram_ver;
    }
    if (left) leave(from, left);
    m->blocks = m->owned = n;
    return 1;
}
/* ---- riferimenti dal core dei vertici ---- */
int image_pin(ImageSource *s) {                     /* 1: il contenuto c'è ancora e resta finché image_data non lo libera */
    if (atomic_load(&s->bound) != s->ticket) return 0;
    atomic_fetch_add(&s->blob->pins, 1);
    if (atomic_load(&s->blob->serial) == s->serial) return 1;
    atomic_fetch_sub(&s->blob->pins, 1);
    return 0;
}
const u8 *image_data(Blob *b, u32 *n) { *n = b->bytes; return b->data; }
void image_unpin(Blob *b) { atomic_fetch_sub(&b->pins, 1); }
void image_begin(void) { taken = NULL; }
void image_bind(ImageSource *s, u32 ticket, u32 n) {
    if (!taken || taken->bytes != n || !taken->data) return;
    s->blob = taken; s->serial = atomic_load(&taken->serial);
    atomic_store(&s->bound, ticket);
}
const GsImage *gsmem_pending(u32 bp, u32 bw, int psm, u32 w, u32 h) {
    u32 o = owner[bp & 0x3fff];
    const Image *m = &images[o];
    return o && m->owned == m->blocks && m->i.bp == bp && m->i.bw == bw && m->i.psm == psm && m->i.w == w && m->i.h == h ? &m->i : NULL;
}
/* Una tavolozza da 256 colori ancora in attesa a quell'indirizzo. */
const GsImage *gsmem_pending_clut(u32 cbp) {
    u32 o = owner[cbp & 0x3fff];
    const Image *m = &images[o];
    return o && m->owned == m->blocks && m->i.bp == cbp && m->i.psm == CT32 && m->i.w == 16 && m->i.h == 16 ? &m->i : NULL;
}
static u32 expand16(u32 v, u32 ta);
void gsmem_decode_linear(const GsImage *m, const u32 *pal, u32 *o, u32 ta) {
    u32 n = m->w * m->h;
    const u8 *s = m->data;
    switch (m->psm) {
    case T8: for (u32 k = 0; k < n; k++) o[k] = pal[s[k]]; break;
    case T4: for (u32 k = 0; k < n; k += 2) { o[k] = pal[s[k / 2] & 15]; o[k + 1] = pal[s[k / 2] >> 4]; } break;
    case CT32: memcpy(o, s, n * 4); break;
    default: for (u32 k = 0; k < n; k++) { u16 v; memcpy(&v, s + 2 * k, 2); o[k] = expand16(v, ta); }
    }
}
void gsmem_clut(u32 cbp, int cpsm, int four, u32 *out) {
    static u16 tab[3][2][256]; static u8 ready[3][2];                      /* byte dall'inizio della tavolozza */
    int t = cpsm == CT32 ? 0 : cpsm == CT16 ? 1 : 2, n = four ? 16 : 256;
    u16 *o = tab[t][!!four];
    if (!ready[t][!!four]) {                                               /* 16 per riga, gruppi da 8 intrecciati */
        for (int k = 0; k < n; k++) o[k] = (u16)(four ? gsmem_addr32(0, 1, cpsm, k & 7, k >> 3) : gsmem_addr32(0, 1, cpsm, (k & 7) | (k >> 1 & 8), (k >> 4 & 14) | (k >> 3 & 1)));
        ready[t][!!four] = 1;
    }
    for (int k = 0; k < n; k += 8) TOUCH(cbp + (o[k] >> 8));                /* ogni gruppo da 8 sta in un blocco solo */
    for (int k = 0; k < n; k++) {
        u32 a = ((cbp << 8) + o[k]) & (GS_MEM - 1);
        if (t) { u16 h; memcpy(&h, g_vram + a, 2); out[k] = h; } else memcpy(&out[k], g_vram + a, 4);
    }
}
u32 gsmem_read(u32 bp, u32 bw, int psm, int x, int y) {
    u32 a = gsmem_addr32(bp, bw, psm, x, y), v;
    TOUCH((psm == T4 ? a >> 1 : a) >> 8);
    switch (psm) {
    case CT16: case CT16S: case Z16: case Z16S: { u16 h; memcpy(&h, g_vram + a, 2); return h; }
    case T8: return g_vram[a];
    case T4: return g_vram[a >> 1] >> (4 * (a & 1)) & 15;
    case T8H: return g_vram[a + 3];
    case T4HL: return g_vram[a + 3] & 15;
    case T4HH: return g_vram[a + 3] >> 4;
    case CT24: case Z24: memcpy(&v, g_vram + a, 4); return v & 0xffffff;
    default: memcpy(&v, g_vram + a, 4); return v;
    }
}
/* Scrive n pixel consecutivi di una riga presi da un'immagine lineare; per T4, T4HL e T4HH x e n sono pari.
 * T8H, T4HL e T4HH stanno nel byte alto dei blocchi a 32 bit, CT24 negli altri tre. */
void gsmem_write_row(u32 bp, u32 bw, int psm, int x, int y, const u8 *s, u32 n) {
    int w = psm == T8 ? 16 : psm == T4 ? 32 : gsmem_bpp(psm) == 16 ? 16 : 8;
    while (n) {
        u32 k = (u32)(w - (x & (w - 1))), a = gsmem_addr32(bp, bw, psm, x, y), b;
        if (k > n) k = n;
        b = (psm == T4 ? a >> 1 : a) & ~255u;
        u8 *d = g_vram + b;
        TOUCH(b >> 8);
        switch (psm) {
        case T8: { const u8 *c = col8[y & 15] + (x & 15); for (u32 i = 0; i < k; i++) d[c[i]] = s[i]; s += k; break; }
        case T4: { const u16 *c = col4[y & 15] + (x & 31);
            for (u32 i = 0; i < k; i += 2) {
                u32 v = *s++, p = c[i], q = c[i + 1];
                d[p >> 1] = (u8)((d[p >> 1] & (0xf0 >> (4 * (p & 1)))) | (v & 15) << (4 * (p & 1)));
                d[q >> 1] = (u8)((d[q >> 1] & (0xf0 >> (4 * (q & 1)))) | (v >> 4) << (4 * (q & 1)));
            } break; }
        case T8H: { const u8 *c = col32[y & 7] + (x & 7); for (u32 i = 0; i < k; i++) d[4 * c[i] + 3] = s[i]; s += k; break; }
        case T4HL: { const u8 *c = col32[y & 7] + (x & 7); for (u32 i = 0; i < k; i += 2) { const u32 v = *s++; u8 *p = d + 4 * c[i] + 3, *q = d + 4 * c[i + 1] + 3; *p = (u8)((*p & 0xf0) | (v & 15)); *q = (u8)((*q & 0xf0) | v >> 4); } break; }
        case T4HH: { const u8 *c = col32[y & 7] + (x & 7); for (u32 i = 0; i < k; i += 2) { const u32 v = *s++; u8 *p = d + 4 * c[i] + 3, *q = d + 4 * c[i + 1] + 3; *p = (u8)((*p & 15) | (v & 15) << 4); *q = (u8)((*q & 15) | (v & 0xf0)); } break; }
        case CT24: case Z24: { const u8 *c = col32[y & 7] + (x & 7); for (u32 i = 0; i < k; i++) { u8 *p = d + 4 * c[i]; p[0] = s[0]; p[1] = s[1]; p[2] = s[2]; s += 3; } break; }
        case CT32: case Z32: { const u8 *c = col32[y & 7] + (x & 7); for (u32 i = 0; i < k; i++) memcpy(d + 4 * c[i], s + 4 * i, 4); s += 4 * k; break; }
        default: { const u8 *c = col16[y & 7] + (x & 15); for (u32 i = 0; i < k; i++) memcpy(d + 2 * c[i], s + 2 * i, 2); s += 2 * k; break; }
        }
        g_block_ver[b >> 8] = g_vram_ver;
        x += (int)k; n -= k;
    }
}
void gsmem_write(u32 bp, u32 bw, int psm, int x, int y, u32 v) {
    u32 a = gsmem_addr32(bp, bw, psm, x, y);
    TOUCH((psm == T4 ? a >> 1 : a) >> 8);
    switch (psm) {
    case CT16: case CT16S: case Z16: case Z16S: { u16 h = (u16)v; memcpy(g_vram + a, &h, 2); break; }
    case T8: g_vram[a] = (u8)v; break;
    case T4: a >>= 1; { u32 n = gsmem_addr32(bp, bw, psm, x, y) & 1; g_vram[a] = (u8)((g_vram[a] & (0xf0 >> (4 * n))) | (v & 15) << (4 * n)); } break;
    case T8H: g_vram[a + 3] = (u8)v; break;
    case T4HL: g_vram[a + 3] = (u8)((g_vram[a + 3] & 0xf0) | (v & 15)); break;
    case T4HH: g_vram[a + 3] = (u8)((g_vram[a + 3] & 15) | v << 4); break;
    case CT24: case Z24: memcpy(g_vram + a, &v, 3); break;
    default: memcpy(g_vram + a, &v, 4);
    }
    g_block_ver[(a & (GS_MEM - 1)) >> 8] = g_vram_ver;
}

/* ---- immagini intere, un blocco alla volta ---- */
static void block_size(int psm, int *bw, int *bh) {
    int b = gsmem_bpp(psm);
    if (psm == T8) { *bw = 16; *bh = 16; } else if (psm == T4) { *bw = 32; *bh = 16; } else if (b == 16) { *bw = 16; *bh = 8; } else { *bw = 8; *bh = 8; }
}
static u32 block_at(u32 bp, u32 bw, int psm, int x, int y) { u32 a = gsmem_addr32(bp, bw, psm, x, y); return (psm == T4 ? a >> 1 : a) >> 8; }
/* I blocchi di un'immagine di questa forma, a partire da 0: il gioco ne usa poche. */
static const u16 *shape(u32 bw, int psm, u32 w, u32 h, u32 sx, u32 sy) {
    static struct { u32 a, b; u16 *tab; } known[64];
    u32 a = bw | (u32)psm << 8, b = w | h << 16, k = (a * 31 ^ b * 0x9e3779b1u) >> 26, n = 0;
    if (known[k].tab && known[k].a == a && known[k].b == b) return known[k].tab;
    free(known[k].tab);
    u16 *t = known[k].tab = malloc(w / sx * (h / sy) * sizeof *t);
    if (!t) abort();
    known[k].a = a; known[k].b = b;
    for (u32 y = 0; y < h; y += sy) for (u32 x = 0; x < w; x += sx) t[n++] = (u16)block_at(0, bw, psm, (int)x, (int)y);
    return t;
}
u32 gsmem_newest(u32 bp, u32 bw, int psm, int w, int h) {
    int sx, sy; u32 m = 0;
    block_size(psm, &sx, &sy);
    for (int y = 0; y < h; y += sy) for (int x = 0; x < w; x += sx) { u32 v = g_block_ver[block_at(bp, bw, psm, x, y)]; if (v > m) m = v; }
    return m;
}
/* I bit di un blocco che la texture mostra davvero, se non sono tutti: a 24 bit il byte alto non si vede, e un'immagine più piccola del blocco ne
 * lascia fuori un pezzo. Lì restano avanzi di altre immagini: messi nell'impronta facevano di una texture sola centinaia di copie (Wumpa Meccanica
 * ne caricava 5 a immagine, fino a riempire la VRAM). NULL se contano tutti. */
static const u32 *seen_bits(int psm, int nx, int ny) {
    static u8 m[256] __attribute__((aligned(16))); static int at[3] = { -1, -1, -1 }, all;
    if (nx * ny * gsmem_bpp(psm) == 2048 && psm != T8H && psm != T4HL && psm != T4HH) return NULL;      /* blocco intero, tutti i bit */
    if (at[0] == psm && at[1] == nx && at[2] == ny) return all ? NULL : (const u32 *)(void *)m;
    at[0] = psm; at[1] = nx; at[2] = ny; all = 1;
    memset(m, 0, sizeof m);
    for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) switch (psm) {
        case T8: m[col8[y][x]] = 255; break;
        case T4: m[col4[y][x] >> 1] |= (u8)(15 << 4 * (col4[y][x] & 1)); break;
        case CT32: case Z32: memset(m + 4 * col32[y][x], 255, 4); break;
        case CT24: case Z24: memset(m + 4 * col32[y][x], 255, 3); break;
        case T8H: m[4 * col32[y][x] + 3] = 255; break;
        case T4HL: m[4 * col32[y][x] + 3] |= 15; break;
        case T4HH: m[4 * col32[y][x] + 3] |= 240; break;
        default: memset(m + 2 * col16[y][x], 255, 2);
    }
    for (int k = 0; k < 256; k++) if (m[k] != 255) all = 0;
    return all ? NULL : (const u32 *)(void *)m;
}
u64 gsmem_hash(u32 bp, u32 bw, int psm, int w, int h) {
    int sx, sy;
    uint32x4_t a = vdupq_n_u32(0x9e3779b1u), b = vdupq_n_u32(0x85ebca77u);
    block_size(psm, &sx, &sy);
    const u32 *m = seen_bits(psm, w < sx ? w : sx, h < sy ? h : sy);        /* i lati sono potenze di due: un blocco o è intero o è l'unico */
    for (int y = 0; y < h; y += sy) for (int x = 0; x < w; x += sx) {
        u32 b_ = block_at(bp, bw, psm, x, y);
        TOUCH(b_);
        const u32 *p = (const u32 *)(void *)(g_vram + (b_ << 8));
        for (int k = 0; k < 64; k += 8) {
            uint32x4_t p0 = vld1q_u32(p + k), p1 = vld1q_u32(p + k + 4);
            if (m) { p0 = vandq_u32(p0, vld1q_u32(m + k)); p1 = vandq_u32(p1, vld1q_u32(m + k + 4)); }
            a = vmlaq_n_u32(p0, a, 0x01000193u);
            b = vmlaq_n_u32(p1, b, 0x01000193u);
            a = veorq_u32(a, vshrq_n_u32(b, 15));
        }
    }
    a = veorq_u32(vmulq_n_u32(a, 0xcc9e2d51u), vextq_u32(b, b, 1));
    u32 v[4]; vst1q_u32(v, a);
    return ((u64)(v[0] * 31u + v[2]) << 32) ^ (v[1] * 0x1b873593u + v[3] * 7u + v[0]);
}
static u32 expand16(u32 v, u32 ta) {
    u32 a = v >> 15 ? ta >> 16 & 255 : (ta >> 8 & 1) && !(v & 0x7fff) ? 0 : ta & 255;
    return (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | a << 24;
}
void gsmem_region(u32 bp, u32 bw, int psm, int x0, int y0, int w, int h, u8 *out) {
    int sx, sy;
    block_size(psm, &sx, &sy);
    for (int y = y0 & -sy; y < y0 + h; y += sy) for (int x = x0 & -sx; x < x0 + w; x += sx) {
        const u32 b_ = block_at(bp, bw, psm, x, y);
        TOUCH(b_);
        const u8 *s = g_vram + (b_ << 8);
        const int i0 = x < x0 ? x0 - x : 0, i1 = x0 + w - x < sx ? x0 + w - x : sx, j0 = y < y0 ? y0 - y : 0, j1 = y0 + h - y < sy ? y0 + h - y : sy;
        for (int j = j0; j < j1; j++) {
            u8 *o = out + (y + j - y0) * w + x - x0;
            if (psm == T8) for (int i = i0; i < i1; i++) o[i] = s[col8[j][i]];
            else for (int i = i0; i < i1; i++) { u32 p = col4[j][i]; o[i] = s[p >> 1] >> (4 * (p & 1)) & 15; }
        }
    }
}
void gsmem_decode(u32 bp, u32 bw, int psm, int w, int h, const u32 *pal, u32 *out, u32 ta) {
    int sx, sy;
    block_size(psm, &sx, &sy);
    for (int y = 0; y < h; y += sy) for (int x = 0; x < w; x += sx) {
        u32 b_ = block_at(bp, bw, psm, x, y);
        TOUCH(b_);
        const u8 *s = g_vram + (b_ << 8);
        int nx = w - x < sx ? w - x : sx, ny = h - y < sy ? h - y : sy;
        for (int j = 0; j < ny; j++) {
            u32 *o = out + (y + j) * w + x;
            switch (psm) {
            case T8: for (int i = 0; i < nx; i++) o[i] = pal[s[col8[j][i]]]; break;
            case T4: for (int i = 0; i < nx; i++) { u32 p = col4[j][i]; o[i] = pal[s[p >> 1] >> (4 * (p & 1)) & 15]; } break;
            case CT32: case Z32: for (int i = 0; i < nx; i++) memcpy(&o[i], s + 4 * col32[j][i], 4); break;
            case CT24: case Z24: for (int i = 0; i < nx; i++) { u32 v; memcpy(&v, s + 4 * col32[j][i], 4); v &= 0xffffff; o[i] = v | ((ta >> 8 & 1) && !v ? 0 : (ta & 255) << 24); } break;
            case T8H: for (int i = 0; i < nx; i++) o[i] = pal[s[4 * col32[j][i] + 3]]; break;
            case T4HL: for (int i = 0; i < nx; i++) o[i] = pal[s[4 * col32[j][i] + 3] & 15]; break;
            case T4HH: for (int i = 0; i < nx; i++) o[i] = pal[s[4 * col32[j][i] + 3] >> 4]; break;
            default: for (int i = 0; i < nx; i++) { u16 v; memcpy(&v, s + 2 * col16[j][i], 2); o[i] = expand16(v, ta); }
            }
        }
    }
}
