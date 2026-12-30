/* rec.c: il registratore. Riceve i lotti del GS (GsBackend) e scrive pacchetti per il thread GL.
 * Qui si decidono texture, bersagli e scorciatoie; di là si eseguono e basta. */
#include <math.h>
#include <arm_neon.h>
#include "runtime.h"
#include "gfx.h"
#include "packet.h"
#include "lots.h"

extern u16 g_clut[512];
extern u32 g_clut_ver;
u32 gs_clut_id(u32 csa, int wide, int four);
void gs_clut_settle(void);
struct RecStats g_rec;
static Packet *pk;
static u32 frame_no = 1, pack_no = 1;

static Packet *need(u32 verts, u32 texels, u32 cmds) {                   /* un indice per vertice, salvo dove si controlla a parte */
    if (pk && (pk->nvert + verts > PK_VERTS || pk->nindex + verts > PK_INDEX || pk->ntexel + texels > PK_TEXELS || pk->nhv + 256 > PK_HW || pk->nuni + 1 > PK_UNI || pk->nbone + BONES > PK_BONES || pk->ncmd + cmds > PK_CMDS)) { packet_submit(pk); pk = NULL; pack_no++; }
    if (!pk) { pk = packet_next(); pk->ntag = pk->nhv = pk->nuni = pk->nbone = pk->ncmd = pk->nvert = pk->nindex = pk->ntexel = pk->ncell = pk->end = 0; }
    return pk;
}
static void hw_close(void);
void rec_finish(void) { hw_close(); if (pk && pk->ncmd) { packet_submit(pk); pk = NULL; pack_no++; } }
static void in_order(u32 n) {                                           /* triangoli sciolti: indici in fila */
    for (u32 k = 0; k < n; k++) pk->index[pk->nindex + k] = (u16)(pk->nvert + k);
    pk->nindex += n; pk->nvert += n;
}
static PkCmd *cmd(int op) { PkCmd *c = &pk->cmd[pk->ncmd++]; memset(c, 0, sizeof *c); c->op = (u8)op; return c; }

/* ---- texture ---- */
typedef struct { u32 key[2], ver, check; u64 hash; } Source;           /* un'immagine in memoria GS e il suo contenuto */
typedef struct { u64 hash, pal; u32 form, last; u16 next, amin, amax, rim; u8 half; } Tex;    /* rim: alfa più alto sul bordo, su 255 */
enum { NSOURCE = 2048, NHASH = 2048 };
static Source sources[NSOURCE];
static Tex texs[TEX_SLOTS];                                              /* lo slot 0 non si usa */
static u16 heads[NHASH];
static u32 tex_count = 1;

static u64 source_hash(u32 bp, u32 bw, int psm, int w, int h) {
    u32 k0 = bp | bw << 14 | (u32)psm << 20, k1 = (u32)w | (u32)h << 16, i = (k0 * 0x9e3779b1u ^ k1 * 0x85ebca77u) >> 21;
    Source *s = &sources[i];
    if (s->key[0] != k0 || s->key[1] != k1 || !s->ver) { s->key[0] = k0; s->key[1] = k1; s->ver = 0; s->check = ~0u; }
    if (s->check == g_vram_ver) return s->hash;
    const GsImage *m = gsmem_pending(bp, bw, psm, (u32)w, (u32)h);
    if (m) { s->hash = m->hash; s->ver = 0; return m->hash; }
    u32 newest = gsmem_newest(bp, bw, psm, w, h);
    if (!s->ver || newest + 1 > s->ver) { s->hash = gsmem_hash(bp, bw, psm, w, h); g_rec.hashes++; }
    s->ver = g_vram_ver + 1;                                             /* tutto ciò che è <= g_vram_ver è già visto */
    s->check = g_vram_ver;
    return s->hash;
}
static u32 pal[256];
static u64 palette(const GsState *s, u32 psm, int fill) {               /* fill: serve anche pal, non solo l'impronta */
    static u32 ver = ~0u, what; static u64 h;
    static struct { u32 id, key; u64 h; } known[1024];
    u32 cpsm = s->tex0 >> 51 & 15, csa = s->tex0 >> 56 & 31, four = psm == T4 || psm == T4HL || psm == T4HH;
    u32 key = cpsm | csa << 4 | four << 12 | (u32)s->ta0 << 16 | (u32)s->ta1 << 24 | (u32)s->aem << 13;
    if (ver == g_clut_ver && what == key) return h;
    u32 id = gs_clut_id(csa, cpsm <= 1, (int)four), at = (id * 7 ^ key ^ key >> 12) & 1023;
    if (!fill && id && known[at].id == id && known[at].key == key) return known[at].h;
    gs_clut_settle();
    ver = g_clut_ver; what = key; h = 0xcbf29ce484222325ull;
    for (u32 k = 0; k < (four ? 16u : 256u); k++) {
        u32 i = (csa * 16 + k) & (cpsm <= 1 ? 255 : 511), v = g_clut[i];
        if (cpsm <= 1) v |= (u32)g_clut[i + 256] << 16;
        else { u32 a = v >> 15 ? s->ta1 : s->aem && !(v & 0x7fff) ? 0 : s->ta0; v = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | a << 24; }
        pal[k] = v;
        h = (h ^ v) * 0x100000001b3ull;
    }
    if (id) { known[at].id = id; known[at].key = key; known[at].h = h; }
    return h;
}
/* L'alfa del GS vale 1 a 128: nelle texture e nei bersagli del backend 1 è 255. */
static u32 half_;                                                       /* dell'ultima passata: pixel semitrasparenti ogni cento visibili */
static void finish_alpha(u32 *p, u32 n, u16 *amin, u16 *amax) {
    u32 lo = 255, hi = 0, mid = 0, some = 0;
    for (u32 k = 0; k < n; k++) {
        u32 a = p[k] >> 24;
        if (a < lo) lo = a;
        if (a > hi) hi = a;
        some += a > 8; mid += a > 8 && a < 120;
        a = a >= 128 ? 255 : a * 2;
        p[k] = (p[k] & 0xffffff) | a << 24;
    }
    *amin = (u16)lo; *amax = (u16)hi; half_ = mid * 100 / (some + 1);
}
static u32 *new_texture(u32 slot, u32 w, u32 h) {
    PkCmd *c;
    need(0, w * h * 4, 2);
    c = cmd(OP_TEXTURE);
    c->t.slot = (u16)slot; c->t.w = (u16)w; c->t.h = (u16)h; c->t.at = pk->ntexel;
    pk->ntexel += w * h * 4;
    g_rec.textures++; g_rec.texels += w * h;
    return (u32 *)(void *)(pk->texel + c->t.at);
}
/* Slot per un contenuto; *fresh se va riempito. */
static u32 slot_for(u64 hash, u64 ph, u32 form, int *fresh) {
    u32 b = (u32)((hash ^ ph ^ hash >> 32 ^ ph >> 29) + form * 7u) % NHASH, k;
    *fresh = 0;
    for (k = heads[b]; k; k = texs[k].next) if (texs[k].hash == hash && texs[k].pal == ph && texs[k].form == form) { texs[k].last = frame_no; return k; }
    if (tex_count < TEX_SLOTS) k = tex_count++;
    else {                                                               /* la meno usata di recente */
        k = 1;
        for (u32 j = 2; j < TEX_SLOTS; j++) if (texs[j].last < texs[k].last) k = j;
        if (texs[k].last == frame_no) rec_finish();                      /* il pacchetto la usa ancora con il contenuto di prima */
        u32 o = (u32)((texs[k].hash ^ texs[k].pal ^ texs[k].hash >> 32 ^ texs[k].pal >> 29) + texs[k].form * 7u) % NHASH;
        u16 *p = &heads[o];
        while (*p != k) p = &texs[*p].next;
        *p = texs[k].next;
    }
    texs[k] = (Tex){ hash, ph, form, frame_no, heads[b], 0, 255, 255 };
    heads[b] = (u16)k;
    *fresh = 1;
    return k;
}
static u32 texture(const GsState *s) {
    u32 bp = s->tex0 & 0x3fff, bw = s->tex0 >> 14 & 63, psm = s->tex0 >> 20 & 63, lw = s->tex0 >> 26 & 15, lh = s->tex0 >> 30 & 15;
    if (lw > 10) lw = 10;
    if (lh > 10) lh = 10;
    int w = 1 << lw, h = 1 << lh, fresh, bpp = gsmem_bpp((int)psm);
    u32 ta = bpp == 24 || bpp == 16 ? s->ta0 | (u32)s->aem << 8 | (u32)s->ta1 << 16 : 0;
    u64 ph = ta; if (bpp <= 8) PART(0, 14, ph = palette(s, psm, 0));
    u64 sh; PART(0, 9, sh = source_hash(bp, bw, (int)psm, w, h));
    u32 k = slot_for(sh, ph, psm | lw << 8 | lh << 12, &fresh);
    if (fresh) PART(0, 13, ({
        if (bpp <= 8) palette(s, psm, 1);
        u32 *o = new_texture(k, (u32)w, (u32)h);
        const GsImage *m = gsmem_pending(bp, bw, (int)psm, (u32)w, (u32)h);
        if (m) gsmem_decode_linear(m, pal, o, ta); else gsmem_decode(bp, bw, (int)psm, w, h, pal, o, ta);
        finish_alpha(o, (u32)(w * h), &texs[k].amin, &texs[k].amax);
        texs[k].half = (u8)half_;
        u32 rim = 0;
        for (int x = 0; x < w; x++) { u32 a = o[x] >> 24, b = o[(h - 1) * w + x] >> 24; rim = a > rim ? a : rim; rim = b > rim ? b : rim; }
        for (int y = 0; y < h; y++) { u32 a = o[y * w] >> 24, b = o[y * w + w - 1] >> 24; rim = a > rim ? a : rim; rim = b > rim ? b : rim; }
        texs[k].rim = (u16)rim;
    }));
    return k;
}

/* ---- atlante ---- */
enum { CELLS = 20808 + 3136 + 900 + 225, CELL_HASH = 16384 };
typedef struct { u64 key; u32 last; u16 next, alpha; u16 bucket; } Cell;    /* alpha: massimo, scala del GS */
static Cell cells[CELLS + 1];                                            /* lo 0 non si usa */
static u16 cell_heads[CELL_HASH];
static const struct { u16 size, per, rows; u32 base; } pages[ATLAS] = { { 10, 204, 102, 1 }, { 18, 56, 56, 20809 }, { 34, 30, 30, 23945 }, { 66, 15, 15, 24845 } };
static u32 cell_hand[ATLAS];
typedef struct { u32 page; float ou, ov; u32 amax; } Spot;
/* Mette nell'atlante la zona x0,y0 w x h della texture. 0 se non c'è posto. */
static u64 atlas_ph; static u32 atlas_cell;                              /* tavolozza e cella dell'ultima */
static int atlas(const GsState *s, u32 psm, int x0, int y0, int w, int h, Spot *o) {
    static u8 px[64 * 64 + 8];
    const u64 ph = palette(s, psm, 0);
    if (g_tile && psm == T8 && (s->tex0 & 0x3fff) == g_tile_bp && x0 >= 0 && y0 >= 0 && x0 + w <= 8 && y0 + h <= 8) for (int y = 0; y < h; y++) memcpy(px + y * w, g_tile + (y0 + y) * 8 + x0, (size_t)w);
    else { gs_tile_out(); gsmem_region(s->tex0 & 0x3fff, s->tex0 >> 14 & 63, (int)psm, x0, y0, w, h, px); }
    u64 key = ph ^ (u64)(w | h << 8 | psm << 16) * 0x9e3779b97f4a7c15ull;
    const u32 n = (u32)(w * h);
    for (u32 k = n; k & 7; k++) px[k] = 0;
    for (u32 k = 0; k < n; k += 8) { u64 q; memcpy(&q, px + k, 8); key = (key ^ q) * 0x100000001b3ull; key ^= key >> 29; }
    const int big = w > h ? w : h;
    const u32 page = big <= 8 ? 0 : big <= 16 ? 1 : big <= 32 ? 2 : 3, b = (u32)(key ^ key >> 32) & (CELL_HASH - 1), many = (u32)pages[page].per * pages[page].rows;
    u32 k;
    for (k = cell_heads[b]; k; k = cells[k].next) if (cells[k].key == key) break;
    const int fresh = !k;
    if (fresh) {
        for (u32 j = 0; j < 256 && !k; j++) {
            const u32 at = pages[page].base + cell_hand[page];
            if (++cell_hand[page] == many) cell_hand[page] = 0;
            if (!cells[at].key || cells[at].last + CELL_AGE < frame_no) k = at;
        }
        if (!k) return 0;
        if (cells[k].key) { u16 *p = &cell_heads[cells[k].bucket]; while (*p != k) p = &cells[*p].next; *p = cells[k].next; }
        cells[k] = (Cell){ key, frame_no, cell_heads[b], 0, (u16)b };
        cell_heads[b] = (u16)k;
    }
    const u32 i = k - pages[page].base, cx = i % pages[page].per * pages[page].size, cy = i / pages[page].per * pages[page].size;
    if (fresh) {
        const int W = w + 2, H = h + 2;
        need(0, (u32)(W * H * 4), 2);
        if (pk->ncell == PK_CELLS) { rec_finish(); need(0, (u32)(W * H * 4), 2); }
        pk->cell[pk->ncell++] = (PkCell){ (u16)cx, (u16)cy, (u8)page, (u8)W, (u8)H, pk->ntexel };
        u32 *t = (u32 *)(void *)(pk->texel + pk->ntexel);
        pk->ntexel += (u32)(W * H * 4);
        palette(s, psm, 1);
        u32 hi = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const int sx = x < 1 ? 0 : x > w ? w - 1 : x - 1, sy = y < 1 ? 0 : y > h ? h - 1 : y - 1;
            const u32 c = pal[px[sy * w + sx]], a = c >> 24;
            if (a > hi) hi = a;
            *t++ = (c & 0xffffff) | (a >= 128 ? 255 : a * 2) << 24;
        }
        cells[k].alpha = (u16)hi; g_rec.cells++;
    }
    cells[k].last = frame_no; atlas_ph = ph; atlas_cell = k;
    *o = (Spot){ page, (float)(cx + 1) - (float)x0, (float)(cy + 1) - (float)y0, cells[k].alpha };
    return 1;
}

/* ---- bersagli ---- */
typedef struct { u32 used, fbp, bw, w, h, stamp, last; int deep, suspect; u32 drawn; int psm; } Target;   /* deep: l'alfa contiene la profondità */
static Target rts[RT_SLOTS];
static u32 draw_clock;                                                   /* rts[].drawn: ultimo disegno che ha cambiato il bersaglio */

/* ---- composizioni piccole ----
 * Il gioco usa un bersaglio 128x128 come foglio di brutta: vi compone una texture, la usa una volta nella scena e ricomincia,
 * fino a venti volte per immagine. Qui un bersaglio piccolo è una ricetta (i disegni che lo compongono): quando la scena lo legge
 * si cerca un foglio già fatto con la stessa ricetta, altrimenti se ne disegna uno nuovo prima della scena. */
enum { RECIPE = 12, RVERT = 96 };
typedef struct { PkCmd c; u64 tex, pal; u32 form; } Step;
typedef struct { u32 n, nv; int direct; Step step[RECIPE]; PkVertex v[RVERT]; } Recipe;    /* direct: foglio (+1) su cui si disegna in ordine, senza ricetta */
static Recipe recipes[RT_SLOTS];
static struct { u64 key; u32 w, h, used, pack; } pool[POOL];             /* pack: ultimo pacchetto che lo usa */
static u32 pool_clock;
int g_no_alias;                                                          /* prove: compone sempre tutti i fogli */
static int small(const Target *t) { return t->bw < 5 && t->h <= 256; }
static u64 mix(u64 h, const void *p, u32 n) { const u8 *b = p; for (u32 k = 0; k + 4 <= n; k += 4) { u32 w; memcpy(&w, b + k, 4); h = (h ^ w) * 0x100000001b3ull; h ^= h >> 32; } return h; }
/* Un trasferimento ha toccato questi blocchi: i bersagli che ci stanno sotto vanno riguardati. Farlo a ogni caricamento
 * per tutti costerebbe 2560 blocchi alla volta. */
static void written(u32 a, u32 b);
static void rec_written(u32 a, u32 b) { hw_close(); PART(0, 15, written(a, b)); }
static void written(u32 a, u32 b) {
    for (int n = 0; n < RT_SLOTS; n++) {
        u32 lo = rts[n].fbp * 32, hi = lo + (rts[n].psm == CT16 ? (rts[n].h + 63) / 64 : (rts[n].h + 31) / 32) * rts[n].bw * 32;
        if (rts[n].used && ((a < hi && b >= lo) || (a < (hi + 0x4000) && b >= lo + 0x4000) || (hi > 0x4000 && a < hi - 0x4000))) rts[n].suspect = 1;
    }
}
static int target_fresh(Target *t) {                                    /* 0 se la CPU ci ha scritto sopra dopo l'ultimo disegno */
    if (!t->suspect) return 1;
    if (gsmem_newest(t->fbp * 32, t->bw, t->psm, (int)t->w, (int)t->h) > t->stamp) return 0;
    t->suspect = 0;
    return 1;
}
static void quad(PkVertex *v, float x0, float y0, float x1, float y1, float u1, float v1) {
    static const u8 o[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    for (int k = 0; k < 6; k++) v[k] = (PkVertex){ o[k][0] ? x1 : x0, o[k][1] ? y1 : y0, 0, 1, o[k][0] ? u1 : 0, o[k][1] ? v1 : 0, 1, { 128, 128, 128, 128 } };
}
/* Un foglio libero di questa misura, mai uno che il pacchetto in corso sta già usando. */
static int sheet(u32 w, u32 h, int early) {
    int n = -1;
    while (n < 0) {
        for (int k = 0; k < POOL; k++) {
            int busy = pool[k].pack == pack_no;
            for (int j = 0; j < RT_SLOTS; j++) if (rts[j].used && recipes[j].direct == k + 1) busy = 1;
            if (!busy && (n < 0 || pool[k].used < pool[n].used)) n = k;
        }
        if (n < 0) rec_finish();
    }
    need(0, 0, 1);
    if (pool[n].w != w || pool[n].h != h) {
        PkCmd *c = cmd(OP_TARGET);
        c->early = (u8)early;
        c->r.rt = (u8)(RT_SLOTS + n); c->r.w = (u16)w; c->r.h = (u16)h; c->r.dw = (u16)(w * 2); c->r.dh = (u16)(h * 2);
        pool[n].w = w; pool[n].h = h;
        g_rec.targets++;
    }
    pool[n].key = 0; pool[n].pack = pack_no; pool[n].used = ++pool_clock;
    return n;
}
static void cook(const Recipe *r, int n, int early) {
    static u32 lost;
    const PkVertex *v = r->v;
    for (u32 k = 0; k < r->n; k++) {
        const Step *s = &r->step[k];
        PkCmd c = s->c;
        if (c.d.tex != TEX_NONE && (texs[c.d.tex].hash != s->tex || texs[c.d.tex].pal != s->pal || texs[c.d.tex].form != s->form)) {
            if (!lost++) rt_log("backend: texture di una composizione già sostituita");
        } else {
            if (c.d.tex != TEX_NONE) texs[c.d.tex].last = frame_no;
            c.early = (u8)early; c.d.rt = (u8)(RT_SLOTS + n); c.d.first = pk->nindex;
            memcpy(&pk->vert[pk->nvert], v, c.d.count * sizeof *v);
            in_order(c.d.count);
            pk->cmd[pk->ncmd++] = c;
            g_rec.draws++;
        }
        v += s->c.d.count;
    }
}
/* La scena legge il bersaglio piccolo t: quale foglio? */
static int resolve(int t) {
    Recipe *r = &recipes[t];
    if (r->direct) { pool[r->direct - 1].pack = pack_no; return r->direct - 1; }
    u64 key = mix(0xcbf29ce484222325ull, r->v, r->nv * (u32)sizeof *r->v);
    key = mix(key, r->step, r->n * (u32)sizeof *r->step) ^ rts[t].w << 16 ^ rts[t].h;
    if (!key) key = 1;
    for (int k = 0; k < POOL; k++) if (pool[k].key == key) { pool[k].pack = pack_no; pool[k].used = ++pool_clock; return k; }
    need(RVERT, 0, RECIPE + 1);
    int n = sheet(rts[t].w, rts[t].h, 1);
    need(RVERT, 0, RECIPE);
    pool[n].pack = pack_no;
    cook(r, n, 1);
    pool[n].key = key;
    return n;
}
/* Due triangoli che insieme coprono tutto il loro rettangolo? */
static int is_quad(const PkVertex *v) {
    float x0 = v[0].x, y0 = v[0].y, x1 = x0, y1 = y0;
    u32 miss[2];
    for (int k = 1; k < 6; k++) { if (v[k].x < x0) x0 = v[k].x; if (v[k].x > x1) x1 = v[k].x; if (v[k].y < y0) y0 = v[k].y; if (v[k].y > y1) y1 = v[k].y; }
    for (int t = 0; t < 2; t++) {
        u32 seen = 0;
        for (int k = t * 3; k < t * 3 + 3; k++) {
            if ((v[k].x != x0 && v[k].x != x1) || (v[k].y != y0 && v[k].y != y1)) return 0;
            seen |= 1u << ((v[k].x == x1) | (v[k].y == y1) << 1);
        }
        for (miss[t] = 0; miss[t] < 4 && seen != (15u & ~(1u << miss[t])); miss[t]++) {}
        if (miss[t] == 4) return 0;
    }
    return (miss[0] ^ miss[1]) == 3;                                     /* gli angoli mancanti sono opposti */
}
/* Un disegno sul bersaglio piccolo t; v: i suoi vertici, già sciolti. */
/* Quasi tutti i fogli sono una sola texture, copiata per intero o appoggiata su un fondo nero (i riflessi), girata, spostata e tinta. Per una GPU a
 * tasselli ogni foglio è una scena a sé, e venti per immagine costavano 10 ms: la scena legge invece la texture, con la stessa trasformazione.
 * m: u = m0 + m1 U + m2 V, v = m3 + m4 U + m5 V. */
typedef struct { float m[6]; u32 tex; u8 tint[4], wrap, pm, in[2]; } Direct;                  /* in: su quell'asse vale solo dentro il foglio */
static int flat(const PkVertex *v) { for (int k = 1; k < 6; k++) if (memcmp(v[k].c, v[0].c, 4)) return 0; return 1; }
static int covers(const PkVertex *v, float w, float h) {
    u32 seen = 0;
    for (int k = 0; k < 6; k++) { if ((v[k].x != 0 && v[k].x != w) || (v[k].y != 0 && v[k].y != h)) return 0; seen |= 1u << ((v[k].x != 0) + 2 * (v[k].y != 0)); }
    return seen == 15;
}
static int direct(int t, Direct *o) {
    const Recipe *r = &recipes[t];
    const Step *s = &r->step[r->n - 1];
    const PkVertex *v = r->v;
    float w = (float)rts[t].w, h = (float)rts[t].h;
    if (g_no_alias || r->direct || r->n < 1 || r->n > 2 || r->nv != r->n * 6) return 0;
    for (u32 k = 0; k < r->n; k++) {
        const PkCmd *c = &r->step[k].c;
        if (c->d.count != 6 || c->d.lut || c->d.nearest || c->d.atest || c->d.cmask != 15 || c->d.sc[0] || c->d.sc[1] || c->d.sc[2] < rts[t].w || c->d.sc[3] < rts[t].h || !flat(&v[k * 6])) return 0;
        for (u32 j = 0; j < 6; j++) if (v[k * 6 + j].w != 1) return 0;
    }
    if (s->c.d.tex == TEX_NONE || (s->c.d.tex & TEX_RT)) return 0;
    Tex *x = &texs[s->c.d.tex];
    if (x->hash != s->tex || x->pal != s->pal || x->form != s->form) return 0;          /* nel frattempo lo slot è passato a un'altra */
    if (!covers(v, w, h)) return 0;
    o->pm = r->n == 2;
    if (o->pm) {                                                         /* fuori dalla texture resta il nero: il bordo dev'essere trasparente */
        const Step *b = &r->step[0];
        if (b->c.d.tex != TEX_NONE || b->c.d.blend || v[0].c[0] || v[0].c[1] || v[0].c[2] || v[0].c[3] || s->c.d.blend != BL_ADD || x->rim > 2) return 0;
        v += 6;
    } else if (s->c.d.blend) return 0;
    /* la trasformazione, da tre vertici; gli altri tre devono starci */
    float ax = (v[1].x - v[0].x) / w, ay = (v[1].y - v[0].y) / h, bx = (v[2].x - v[0].x) / w, by = (v[2].y - v[0].y) / h, det = ax * by - ay * bx;
    if (fabsf(det) < 1e-4f) return 0;
    for (int k = 0; k < 2; k++) {
        const float a0 = k ? v[0].v : v[0].u, a = (k ? v[1].v : v[1].u) - a0, b = (k ? v[2].v : v[2].u) - a0;
        float *m = &o->m[k * 3];
        m[1] = (a * by - b * ay) / det; m[2] = (b * ax - a * bx) / det; m[0] = a0 - m[1] * v[0].x / w - m[2] * v[0].y / h;
        for (int j = 3; j < 6; j++) if (fabsf(m[0] + m[1] * v[j].x / w + m[2] * v[j].y / h - (k ? v[j].v : v[j].u)) > 2e-3f) return 0;
    }
    for (int k = 0; k < 4; k++) if ((o->tint[k] = v[0].c[k]) > 128) return 0;
    if (o->pm && o->tint[3] != 128) return 0;
    o->wrap = o->pm ? 3 : s->c.d.wrap;
    o->tex = s->c.d.tex; x->last = frame_no;
    int whole = !o->pm && fabsf(o->m[1] - 1) < 1e-3f && fabsf(o->m[5] - 1) < 1e-3f && fabsf(o->m[2]) < 1e-3f && fabsf(o->m[4]) < 1e-3f;   /* scorre soltanto: si ripete come il foglio */
    o->in[0] = !whole || (o->wrap & 1); o->in[1] = !whole || (o->wrap & 2);
    if (!(o->wrap & 1)) o->m[0] -= floorf(o->m[0]);
    if (!(o->wrap & 2)) o->m[3] -= floorf(o->m[3]);
    return 1;
}
static void turn_all(PkVertex *v, u32 n, const Direct *o) {
    const float *m = o->m;
    for (u32 k = 0; k < n; k++) {
        float a = v[k].u, b = v[k].v;
        v[k].u = m[0] + m[1] * a + m[2] * b; v[k].v = m[3] + m[4] * a + m[5] * b;
        for (int j = 0; j < 4; j++) v[k].c[j] = (u8)(v[k].c[j] * o->tint[j] >> 7);
    }
}
static int box_in(const float b[4], const u8 in[2]) { return !(in[0] && (b[0] < -0.01f || b[1] > 1.01f)) && !(in[1] && (b[2] < -0.01f || b[3] > 1.01f)); }
static void widen(float b[4], float u, float v) { if (u < b[0]) b[0] = u; if (u > b[1]) b[1] = u; if (v < b[2]) b[2] = v; if (v > b[3]) b[3] = v; }
static int inside(const GsState *s, const GsVertex *v, u32 n, const PkVertex *mv, float su, float sv, const u8 in[2]) {
    float tu = s->fst ? su / 16 / (float)(1 << (s->tex0 >> 26 & 15)) : su, tv = s->fst ? sv / 16 / (float)(1 << (s->tex0 >> 30 & 15)) : sv, box[4] = { 9e9f, -9e9f, 9e9f, -9e9f };
    if (!in[0] && !in[1]) return 1;
    for (u32 k = 0; k < n; k++) {
        if (mv) { widen(box, mv[k].u * su, mv[k].v * sv); continue; }
        float w = s->fst || v[k].q == 0 ? 1 : 1 / v[k].q;
        widen(box, (s->fst ? (float)v[k].u : v[k].s) * w * tu, (s->fst ? (float)v[k].v : v[k].t) * w * tv);
    }
    return box_in(box, in);
}
static void small_draw(int t, const PkCmd *d, const PkVertex *v, int whole) {
    Recipe *r = &recipes[t];
    if (whole) { r->n = r->nv = 0; r->direct = 0; }
    int live = d->d.tex != TEX_NONE && (d->d.tex & TEX_RT);              /* legge un altro bersaglio: va disegnato adesso */
    if (!r->direct && (live || r->n == RECIPE || r->nv + d->d.count > RVERT)) {
        need(RVERT + d->d.count, 0, RECIPE + 2);
        int n = sheet(rts[t].w, rts[t].h, 0);
        need(RVERT + d->d.count, 0, RECIPE + 1);
        cook(r, n, 0);
        r->direct = n + 1; r->n = r->nv = 0;
    }
    if (r->direct) {
        need(d->d.count, 0, 1);
        PkCmd c = *d;
        c.d.rt = (u8)(RT_SLOTS + r->direct - 1); c.d.first = pk->nindex;
        memcpy(&pk->vert[pk->nvert], v, c.d.count * sizeof *v);
        in_order(c.d.count);
        pk->cmd[pk->ncmd++] = c;
        pool[r->direct - 1].pack = pack_no;
        g_rec.draws++;
        return;
    }
    Step *s = &r->step[r->n++];
    memset(s, 0, sizeof *s);
    s->c = *d; s->c.d.first = 0; s->c.d.rt = 0;
    if (d->d.tex != TEX_NONE) { s->tex = texs[d->d.tex].hash; s->pal = texs[d->d.tex].pal; s->form = texs[d->d.tex].form; }
    memcpy(&r->v[r->nv], v, d->d.count * sizeof *v);
    r->nv += d->d.count;
}
/* Il contenuto della memoria GS diventa quello del bersaglio (immagini e filmati scritti dalla CPU). */
static void target_load(int n) {
    Target *t = &rts[n];
    int fresh;
    u32 pw = 64, ph = 64;
    while (pw < t->w) pw *= 2;
    while (ph < t->h) ph *= 2;
    u32 k = slot_for(gsmem_hash(t->fbp * 32, t->bw, t->psm, (int)t->w, (int)t->h), 1, 0x100000u | (u32)t->psm << 24 | t->w | t->h << 10, &fresh);
    if (fresh) {
        u32 *o = new_texture(k, pw, ph), *tmp = malloc(t->w * t->h * 4);
        gsmem_decode(t->fbp * 32, t->bw, t->psm, (int)t->w, (int)t->h, NULL, tmp, 0);
        for (u32 y = 0; y < ph; y++) for (u32 x = 0; x < pw; x++) o[y * pw + x] = tmp[(y < t->h ? y : t->h - 1) * t->w + (x < t->w ? x : t->w - 1)];
        free(tmp);
        finish_alpha(o, pw * ph, &texs[k].amin, &texs[k].amax);
    }
    t->stamp = g_vram_ver; t->suspect = 0; t->drawn = ++draw_clock;
    t->deep = 0;
    if (small(t)) {
        PkCmd d;
        PkVertex q[6];
        memset(&d, 0, sizeof d);
        d.op = OP_DRAW; d.d.tex = (u16)k; d.d.cmask = 15; d.d.wrap = 3; d.d.count = 6; d.d.su = d.d.sv = 1; d.d.sc[2] = (u16)t->w; d.d.sc[3] = (u16)t->h;
        quad(q, 0, 0, (float)t->w, (float)t->h, (float)t->w / (float)pw, (float)t->h / (float)ph);
        small_draw(n, &d, q, 1);
        return;
    }
    need(6, 0, 1);
    PkCmd *c = cmd(OP_DRAW);
    c->d.rt = (u8)n; c->d.tex = (u16)k; c->d.cmask = 15; c->d.wrap = 3; c->d.first = pk->nindex; c->d.count = 6; c->d.su = c->d.sv = 1;
    c->d.sc[2] = (u16)t->w; c->d.sc[3] = (u16)t->h;
    quad(&pk->vert[pk->nvert], 0, 0, (float)t->w, (float)t->h, (float)t->w / (float)pw, (float)t->h / (float)ph);
    in_order(6);
}
static int target(u32 fbp, u32 bw, u32 h, int draw, int psm) {
    int n, old = 0;
    for (n = 0; n < RT_SLOTS; n++) if (rts[n].used && rts[n].fbp == fbp && rts[n].bw == bw && rts[n].h >= h && (rts[n].psm == CT16) == (psm == CT16)) goto found;
    if (!draw) return -1;
    if (bw == 5) for (n = 0; n < RT_SLOTS; n++) if (rts[n].used && rts[n].bw == bw && rts[n].h >= h) {   /* la copia ridotta cambia indirizzo a ogni livello: il bersaglio resta */
        rts[n].fbp = fbp; rts[n].stamp = g_vram_ver; rts[n].suspect = 0; goto found;
    }
    for (n = 0; n < RT_SLOTS; n++) if (!rts[n].used || (rts[n].fbp == fbp && rts[n].bw == bw)) goto make;
    for (n = 1; n < RT_SLOTS; n++) if (rts[n].last < rts[old].last) old = n;
    n = old;
make:
    rts[n] = (Target){ 1, fbp, bw, bw * 64, h, 0, frame_no, 0, 1, 0, psm };
    if (small(&rts[n])) {                                                /* parte vuoto; il foglio vero nasce quando serve */
        PkCmd d;
        PkVertex q[6];
        memset(&d, 0, sizeof d);
        d.op = OP_DRAW; d.d.tex = TEX_NONE; d.d.cmask = 15; d.d.count = 6; d.d.su = d.d.sv = 1; d.d.sc[2] = (u16)rts[n].w; d.d.sc[3] = (u16)h;
        quad(q, 0, 0, (float)rts[n].w, (float)h, 0, 0);
        for (int k = 0; k < 6; k++) memset(q[k].c, 0, 4);
        small_draw(n, &d, q, 1);
        goto found;
    }
    need(0, 0, 1);
    { PkCmd *c = cmd(OP_TARGET);
      int big = main_bw(bw);
      c->r.rt = (u8)n; c->r.w = (u16)(bw * 64); c->r.h = (u16)h; c->r.depth = (u8)big;
      c->r.dw = (u16)(big ? SCREEN_W : bw >= 5 ? bw * 64 : bw * 128); c->r.dh = (u16)(big ? SCREEN_H : bw >= 5 ? h : h * 2); }
    g_rec.targets++;
found:
    if (!target_fresh(&rts[n])) { if (!draw) return -1; target_load(n); }
    rts[n].last = frame_no;
    return n;
}

/* ---- lotti ---- */
enum { VEIL = 20, SHAPE = 85 };                                         /* pixel sfumati ogni cento visibili: fin qui è un ritaglio, fin qui una sagoma col bordo morbido; oltre è fumo, ombra, nuvola */
int g_one_pass = 56;                                                   /* alfa minima, su 128; 0: due passate come il gioco */
static int prev_ok;                                                     /* l'ultimo comando è un lotto a cui si può aggiungere */
static struct { u32 pack, cmd, uni_pack, uni; int ok; u8 in[2]; u32 lo, hi; float su, sv, move[6]; int moved; u32 bone_pack, bone_ver, bone; int calm; } hw_last;                               /* l'ultima messa nel pacchetto */
static struct { int rt; u32 drawn; } shown = { -1, 0 };
static int scene = -1;                                                  /* lo schermo su cui si sta disegnando */
static u32 ticks, flip_at;
void rec_tick(int flip, u32 us) { ticks++; if (flip) flip_at = us; }
static void show(int n) {
    if (n == shown.rt && rts[n].drawn == shown.drawn) return;           /* niente di nuovo su quello mostrato (magari sull'altro sì): resta l'immagine di prima */
    shown.rt = n; shown.drawn = rts[n].drawn;
    need(0, 0, 1);
    /* Se il gioco ha già cominciato l'immagine dopo sull'altro buffer, lo scambio va subito dopo l'ultimo disegno su questo: la scena nuova non si spezza. */
    u32 at = pk->ncmd;
    while (at && !(pk->cmd[at - 1].op == OP_TARGET || (pk->cmd[at - 1].op == OP_DRAW && !pk->cmd[at - 1].early && pk->cmd[at - 1].d.rt == n))) at--;
    memmove(&pk->cmd[at + 1], &pk->cmd[at], (pk->ncmd - at) * sizeof *pk->cmd); pk->ncmd++;
    memset(&pk->cmd[at], 0, sizeof *pk->cmd); pk->cmd[at].op = OP_FRAME; pk->cmd[at].f.rt = (u8)n;
    prev_ok = 0; hw_last.ok = 0;
    pk->end = 1; pk->ticks = ticks; pk->at = flip_at; ticks = 0;
    frame_no++;
    packet_submit(pk);
    pk = NULL;
    pack_no++;
}
/* Il gioco comincia a disegnare sul buffer che è a schermo: quello di prima è finito, e lo scambio sta per arrivare. Si mostra adesso, così un pacchetto
 * è una scena intera, che si può ridisegnare a un istante intermedio (gl.c). */
static void scene_starts(u32 fbp) {
    if (scene >= 0 && rts[scene].fbp == fbp && rts[scene].used) return;
    if (scene >= 0 && shown.rt >= 0 && shown.rt != scene && rts[shown.rt].fbp == fbp && main_bw(rts[shown.rt].bw) && main_bw(rts[scene].bw)) show(scene);
    scene = -1;
    for (int n = 0; n < RT_SLOTS; n++) if (rts[n].used && rts[n].fbp == fbp && main_bw(rts[n].bw)) scene = n;
}
static void add_draw(const PkCmd *d) {
    if (prev_ok && pk->ncmd) {
        PkCmd *p = &pk->cmd[pk->ncmd - 1];
        if (p->op == OP_DRAW && p->d.first + p->d.count == d->d.first) {
            PkCmd q = *d;
            q.d.first = p->d.first; q.d.count = p->d.count;
            if (same_mem(&q, p, sizeof q)) { p->d.count += d->d.count; g_rec.merged++; return; }
        }
    }
    pk->cmd[pk->ncmd++] = *d;
    g_rec.draws++;
}
static u32 vertices(PkVertex *o, const GsState *s, const GsVertex *v, u32 n, float su, float sv) {
    float tu = s->fst ? su / 16 / (float)(1 << (s->tex0 >> 26 & 15)) : su, tv = s->fst ? sv / 16 / (float)(1 << (s->tex0 >> 30 & 15)) : sv;
    const float zs = 1 / (Z_MAX + 1.0f);
    u32 m = 0;
    int decal = s->tme && (s->tex0 >> 35 & 3) == 1;                      /* DECAL: il colore del vertice non conta */
#define PUT(p, X, Y, S, T, C) do { const GsVertex *p_ = (p); PkVertex *q_ = &o[m++]; float w_ = s->fst || !s->tme || p_->q == 0 ? 1.0f : 1.0f / p_->q;   /* Zatch ha S, T e Q negativi: conta il rapporto */ \
        q_->x = (X) * (1 / 16.0f); q_->y = (Y) * (1 / 16.0f); q_->z = (float)(p_->z > Z_MAX ? Z_MAX : p_->z) * zs; q_->w = fabsf(w_); \
        q_->u = (S) * w_ * tu; q_->v = (T) * w_ * tv; q_->f = (float)p_->fog * (1 / 255.0f); if (decal) memset(q_->c, 128, 4); else memcpy(q_->c, (C)->rgba, 4); } while (0)
#define US(p) (s->fst ? (float)(p)->u : (p)->s)
#define VS(p) (s->fst ? (float)(p)->v : (p)->t)
    if (s->kind == 2) for (u32 k = 0; k < n; k++) PUT(&v[k], (float)v[k].x, (float)v[k].y, US(&v[k]), VS(&v[k]), &v[k]);
    else if (s->kind == 3) for (u32 k = 0; k + 1 < n; k += 2) {
        const GsVertex *a = &v[k], *b = &v[k + 1];
        GsVertex a2 = *a; a2.z = b->z;
#define COR(ix, iy) PUT(ix && iy ? b : (const GsVertex *)&a2, (float)(ix ? b : a)->x, (float)(iy ? b : a)->y, US(ix ? b : a), VS(iy ? b : a), b)
        COR(0, 0); COR(1, 0); COR(0, 1); COR(1, 0); COR(1, 1); COR(0, 1);
    } else if (s->kind == 0) for (u32 k = 0; k < n; k++) for (int j = 0; j < 6; j++) {
        static const u8 c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        PUT(&v[k], (float)(v[k].x + 16 * c[j][0]), (float)(v[k].y + 16 * c[j][1]), US(&v[k]), VS(&v[k]), &v[k]);
    } else for (u32 k = 0; k + 1 < n; k += 2) {                          /* linee: larghe un pixel */
        const GsVertex *a = &v[k], *b = &v[k + 1];
        int steep = abs(b->y - a->y) > abs(b->x - a->x), dx = steep ? 16 : 0, dy = steep ? 0 : 16;
        PUT(a, (float)a->x, (float)a->y, US(a), VS(a), a); PUT(b, (float)b->x, (float)b->y, US(b), VS(b), b); PUT(a, (float)(a->x + dx), (float)(a->y + dy), US(a), VS(a), a);
        PUT(b, (float)b->x, (float)b->y, US(b), VS(b), b); PUT(b, (float)(b->x + dx), (float)(b->y + dy), US(b), VS(b), b); PUT(a, (float)(a->x + dx), (float)(a->y + dy), US(a), VS(a), a);
    }
    return m;
}
static void once(u32 *seen, const char *what, u32 v) { if (!*seen) { *seen = 1; rt_log("backend: %s non gestito (%x)", what, v); } }

/* ---- strisce per la GPU ---- */
static struct { const HwMesh *m; const HwParams *p; const HwRun *r; int kind; } hw;       /* il lotto fermo in arrivo (zlots.c) */
static void hw_bones(void) {
    if (hw.kind == ZK_RIGID || (hw_last.bone_pack == pack_no && hw_last.bone_ver == g_palette.ver)) return;
    memcpy(pk->bone[pk->nbone], g_palette.m, g_palette.n * sizeof *pk->bone);
    hw_last.bone = pk->nbone; pk->nbone += BONES; hw_last.bone_pack = pack_no; hw_last.bone_ver = g_palette.ver;      /* posto per tutte: le altre arrivano dopo */
}
static void hw_uniform(void) {
    if (hw_last.uni_pack == pack_no && same_mem(&pk->uni[hw_last.uni], hw.p, sizeof *hw.p)) return;
    pk->uni[pk->nuni] = *hw.p; hw_last.uni = pk->nuni++; hw_last.uni_pack = pack_no;
}
/* Copia che legge in anticipo: la memoria della GPU non passa dalla cache, l'attesa è tutta in lettura. */
extern int g_ahead;
static void copy_ahead(void *d, const void *s, size_t n) {
    u8 *o = d; const u8 *p = s;
    for (; n >= 32; n -= 32, o += 32, p += 32) { if (g_ahead) __builtin_prefetch(p + 160); uint8x16_t a = vld1q_u8(p), b = vld1q_u8(p + 16); vst1q_u8(o, a); vst1q_u8(o + 16, b); }
    memcpy(o, p, n);
}
/* Le texture prese da un bersaglio piccolo vogliono UV dentro il riquadro: di un lotto fermo non si sanno, e si passa dalla copia. */
static int hw_inside(float su, float sv, const u8 in[2]) { (void)su; (void)sv; return !in[0] && !in[1]; }
static u32 hw_lo, hw_hi;                                                 /* la sua alfa */
static u8 hw_cull(void) { return hw.kind == ZK_LINE ? 1 : hw.m->what & HW_CULL_BACK ? 1 : hw.m->what & HW_CULL_FRONT ? 2 : 0; }
static void hw_copy(PkCmd *c, const u32 (*r)[2], u32 nr, u32 bank) {
    const u16 *const x = lots_index(bank);
    for (u32 k = 0; k < nr; k++) { copy_ahead(&pk->index[pk->nindex], x + r[k][0], r[k][1] * sizeof(u16)); pk->nindex += r[k][1]; c->d.count += r[k][1]; }
}
static void hw_append(PkCmd *c) { hw_copy(c, hw.r->r, hw.r->nr, hw.r->bank); }
/* Le sagome nere aspettano la fine del personaggio: una per lotto, in mezzo ai lotti, erano due disegni ciascuna. Copiano il comando dei lotti accesi. */
enum { LATER = 1024 };
static struct { u32 n, ni; PkCmd c; struct { u32 r[1][2], bank; } r[LATER]; } later;
static int hw_ran;                                                       /* l'ultimo lotto è andato nel pacchetto come riferimento */
static void hw_lines(void) {
    const u32 n = later.n;
    if (!n) return;
    later.n = later.ni = 0;
    for (u32 b = 0; b < LOT_BANKS; b++) {
        PkCmd *c = NULL;
        for (u32 k = 0; k < n; k++) if (later.r[k].bank == b) {
            if (!c) { c = &pk->cmd[pk->ncmd++]; *c = later.c; c->d.hw = ZK_LINE; c->d.cull = 1; c->d.first = pk->nindex; c->d.count = 0; c->d.bank = (u8)(b + 1); g_rec.draws++; }
            hw_copy(c, later.r[k].r, 1, b);
        }
    }
    hw_last.ok = 0; prev_ok = 0;
}
/* Fine di una fila di lotti con lo stesso stato del GS: le sagome rimaste, poi la seconda passata (solo i pixel bocciati) di tutta la fila. */
static struct { u32 first; int on; u8 zwrite, cmask, atest, blend; } twice;
static void hw_close(void) {
    hw_lines();
    if (!twice.on) return;
    twice.on = 0; hw_last.ok = 0; prev_ok = 0;
    for (u32 k = twice.first, e = pk->ncmd; k < e; k++) {
        if (!pk->cmd[k].d.count) continue;
        PkCmd *c = &pk->cmd[pk->ncmd++];
        *c = pk->cmd[k]; c->d.atest = twice.atest; c->d.zwrite = twice.zwrite; c->d.cmask = twice.cmask; if (twice.blend) c->d.blend = twice.blend; g_rec.second++;
    }
}
/* Gli stessi conti dello shader, per i pochi casi in cui i vertici servono qui (composizioni piccole, maschere nell'alfa). paint: il colore non conta. */
static u32 hw_soften(PkVertex *o, u16 *index, int kind, int cull, int paint) {
    const float (*u)[4] = hw.p->u;
    const HwVertex *const bv = lots_bank(hw.r->bank); const HwSkin *const bs = lots_skin(hw.r->bank); const u16 *const bi = lots_index(hw.r->bank);
    u32 n = 0, ni = 0;
    for (u32 g = 0; g < hw.r->nr; g++) for (u32 q_ = 0; q_ < hw.r->r[g][1]; q_++, n++) {
        const u32 k = n, i_ = bi[hw.r->r[g][0] + q_]; const HwVertex *v = &bv[i_];
        float p[3] = { v->x, v->y, v->z }, e[3], h[4], c[4]; const float ou = kind == ZK_LINE ? 0 : u[6][1], ov = kind == ZK_LINE ? 0 : u[6][2];
        for (int j = 0; j < 3; j++) e[j] = ((float)v->c[j] - 128) / 127;
        if (kind != ZK_RIGID) {
            const HwSkin *s = &bs[i_]; const float (*a)[4] = g_palette.m[s->a], (*b)[4] = g_palette.m[s->b], w = (float)(s->hi << 8 | s->lo) / 65535;
            float q[3], r[3];
            for (int j = 0; j < 3; j++) { float x[4]; for (int i = 0; i < 4; i++) x[i] = b[j][i] + (a[j][i] - b[j][i]) * w; q[j] = x[0] * p[0] + x[1] * p[1] + x[2] * p[2] + x[3]; r[j] = x[0] * e[0] + x[1] * e[1] + x[2] * e[2]; }
            for (int j = 0; j < 3; j++) { e[j] = r[j]; p[j] = q[j] + (kind == ZK_LINE ? r[j] * u[6][0] : 0); }
        }
        for (int j = 0; j < 4; j++) h[j] = p[0] * u[0][j] + p[1] * u[1][j] + p[2] * u[2][j] + u[3][j];
        const float q = h[3] ? 1 / h[3] : 1e30f, z = h[2] * q;
        o[k].x = (floorf(h[0] * q * 16) - u[8][3]) / 16; o[k].y = (floorf(h[1] * q * 16) - u[9][3]) / 16; o[k].z = (z > Z_MAX ? Z_MAX : floorf(z)) / (Z_MAX + 1.0f); o[k].w = h[3] > 0 ? h[3] : 0;
        o[k].u = v->u + ou; o[k].v = v->v + ov;
        { float f = (h[3] * u[6][3] + u[4][2]) * u[4][0] + 255; f = f > 255 ? 255 : f; f = f < u[4][1] ? u[4][1] : f; o[k].f = floorf(f) / 255; }
        if (kind == ZK_TOON) {
            float l[3]; for (int j = 0; j < 3; j++) l[j] = e[0] * u[7][j] + e[1] * u[12][j] + e[2] * u[13][j];
            for (int j = 0; j < 3; j++) { float x = l[0] * u[8][j] + l[1] * u[9][j] + l[2] * u[10][j]; x = x < 0 ? 0 : x > 128 ? 128 : x; x = (x + u[11][j]) * 128; c[j] = x < 0 ? 0 : x > 128 ? 128 : x; }
            c[3] = 128;
        } else for (int j = 0; j < 4; j++) c[j] = kind == ZK_LINE && j < 3 ? 0 : (float)v->c[j] * u[5][j];
        for (int j = 0; j < 4; j++) o[k].c[j] = (u8)(paint >= 0 ? (float)paint : c[j] > 255 ? 255 : c[j]);
    }
    for (u32 k = 0; k + 2 < n; k += 3) {
        const PkVertex *a = &o[k], *b = &o[k + 1], *c = &o[k + 2];
        if (a->w <= 0 || b->w <= 0 || c->w <= 0) continue;
        const float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);           /* y in giù */
        if ((cull == 1 && area > 0) || (cull == 2 && area <= 0)) continue;
        for (u32 j = 0; j < 3; j++) index[ni++] = (u16)(k + j);
    }
    return ni;
}
/* L'HUD di combattimento arriva spostato di HUD_FAR (runtime/text.c): da che parte sta, e quanto aggiungere a x * a. */
static inline int hud_side(float x) { return x < -HUD_FAR * 2 / 3 ? -1 : x > HUD_FAR * 2 / 3 ? 1 : 0; }
static inline float hud_shift(int side, float W, float a) { return side < 0 ? HUD_FAR * a : side ? W - (W + HUD_FAR) * a : W / 2 * (1 - a); }
static void batch(const GsState *s, const GsVertex *v, u32 n, const PkVertex *mv, const u16 *index, u32 ni, u32 lo, u32 hi);
static void hw_by_cpu(const GsState *s, int paint, u32 lo, u32 hi) {
    static PkVertex sv_[RUN_INDEX]; static u16 si[RUN_INDEX];
    const HwMesh *const m = hw.m; const int toon = hw.kind == ZK_TOON, cull = hw_cull(); u32 ni;
    ni = hw_soften(sv_, si, hw.kind, cull, paint); hw.m = NULL;
    if (ni) batch(s, NULL, m->n, sv_, si, ni, lo, hi);
    hw.m = m;
    if (toon) { ni = hw_soften(sv_, si, ZK_LINE, 1, paint); hw.m = NULL; if (ni) batch(s, NULL, m->n, sv_, si, ni, lo, hi); }
    hw.m = NULL;
}
/* I vertici arrivano sciolti dal percorso lento (v) o pronti con gli indici da quello nativo (mv). */
static struct { int ok, rt, over, side; u32 pack, cmd, verts; u64 key; float a, b; PkVertex v; } tiled;      /* l'ultima tessera 8x8 */
static void batch(const GsState *s, const GsVertex *v, u32 n, const PkVertex *mv, const u16 *index, u32 ni, u32 lo, u32 hi) {
    static u32 w_clamp, w_blend, w_psm, w_date, w_fba;
    u32 fbp = s->frame & 511, bw = s->frame >> 16 & 63, fpsm = s->frame >> 24 & 63, mask = (u32)(s->frame >> 32), t = (u32)s->test;
    u32 sx0 = s->scissor & 0x7ff, sx1 = s->scissor >> 16 & 0x7ff, sy0 = s->scissor >> 32 & 0x7ff, sy1 = s->scissor >> 48 & 0x7ff;
    u32 zfbp = (s->zbuf & 511) * 32, bp = s->tex0 & 0x3fff, psm = s->tex0 >> 20 & 63;
    int zmsk = s->zbuf >> 32 & 1, atst = (t & 1) ? (int)(t >> 1 & 7) : 1, aref = t >> 4 & 255, afail = t >> 12 & 3, ztst = (t >> 16 & 1) ? (int)(t >> 17 & 3) : 1;
    if (!bw || sx1 < sx0 || sy1 < sy0 || (ztst == 0)) return;
    int date = (t >> 14 & 3) == 3;
    if ((t >> 14 & 3) == 1) once(&w_date, "DATE", t);
    int main_rt = main_bw(bw);
    /* La copia della profondità nell'alfa: il lotto che poi la legge usa la profondità vera. */
    if (fpsm == CT16 && s->tme && (psm == Z16 || psm == Z16S) && bp >= zfbp) {
        if (main_rt) scene_starts(fbp);
        int r = target(fbp, bw, main_rt ? MAIN_H : sy1 + 1, 1, CT16);
        rts[r].deep = 1;
        return;
    }
    if (fpsm > CT16) { once(&w_psm, "formato del bersaglio", fpsm); return; }
    PkCmd d;
    memset(&d, 0, sizeof d);
    d.op = OP_DRAW;
    if (main_rt) scene_starts(fbp);
    int rt; PART(0, 12, rt = target(fbp, bw, main_rt ? MAIN_H : (sy1 + 32) & ~31u, 1, (int)fpsm));
    d.d.rt = (u8)rt; d.d.tex = TEX_NONE; d.d.su = d.d.sv = 1;
    float su = 1, sv = 1;
    Direct dir;
    const int flat2d = v && main_rt && (ztst == 1 || (s->fst && s->kind == 3));      /* i caratteri passano la prova della profondità, ma sono sprite */
    int turned = 0, placed = 0, half = 0, veil = 100;                    /* veil: quanto è fatta di sfumature la texture */
    Spot spot = { 0, 0, 0, 0 };
    u32 tmin = 128, tmax = 128;
    if (s->tme) {
        u32 cl = (u32)s->clamp;
        d.d.wrap = (u8)(((cl & 3) ? 1 : 0) | ((cl >> 2 & 3) ? 2 : 0));
        if ((cl & 3) > 1 || (cl >> 2 & 3) > 1) once(&w_clamp, "ritaglio di regione", cl);
        d.d.nearest = !(s->tex1 >> 5 & 1);
        int src = -1;
        if (psm == T8H && (bp & 31) == 0) {
            src = target(bp / 32, s->tex0 >> 14 & 63, 1, 0, CT32);
            if (src >= 0 && rts[src].deep) {
                int fresh;
                u64 ph = palette(s, psm, 1);
                u32 k = slot_for(0x4c5554, ph, 0x200000, &fresh);
                if (fresh) { u32 *o = new_texture(k, 256, 1); memcpy(o, pal, 1024); finish_alpha(o, 256, &texs[k].amin, &texs[k].amax); }
                d.d.lut = 1; d.d.tex = (u16)k; tmin = texs[k].amin; tmax = texs[k].amax;
            } else src = -1;
        } else if ((psm == CT32 || psm == CT24) && (bp & 31) == 0) {
            src = target(bp / 32, s->tex0 >> 14 & 63, 1, 0, CT32);
            if (src >= 0) {
                su = (float)(1 << (s->tex0 >> 26 & 15)) / (float)rts[src].w; sv = (float)(1 << (s->tex0 >> 30 & 15)) / (float)rts[src].h;
                if (small(&rts[src]) && !d.d.nearest && direct(src, &dir)) {
                    if (d.d.wrap) dir.in[0] = dir.in[1] = 1;
                    turned = hw.m ? hw_inside(su, sv, dir.in) : inside(s, v, n, mv, su, sv, dir.in);
                }
                if (turned) { d.d.tex = (u16)dir.tex; d.d.wrap = dir.wrap; d.d.pm = dir.pm; }
                else d.d.tex = (u16)(TEX_RT | (small(&rts[src]) ? RT_SLOTS + resolve(src) : src));
                tmin = 0; tmax = 128;
            }
        }
        if (src < 0 && flat2d && s->fst && (psm == T8 || psm == T4)) {
            int u0 = 1 << 20, u1 = 0, v0 = 1 << 20, v1 = 0;
            half = s->kind == 3;                                         /* sprite 1:1 col mezzo texel del GS: il pixel si campiona nel suo angolo */
            for (u32 k = 0; k < n; k++) {
                if (v[k].u < u0) u0 = v[k].u;
                if (v[k].u > u1) u1 = v[k].u;
                if (v[k].v < v0) v0 = v[k].v;
                if (v[k].v > v1) v1 = v[k].v;
                if (half && !(k & 1) && !((v[k].u & 15) == 8 && (v[k].v & 15) == 8 && v[k + 1].u - v[k].u == v[k + 1].x - v[k].x && v[k + 1].v - v[k].v == v[k + 1].y - v[k].y)) half = 0;
            }
            if (half) { u0 -= 8; u1 -= 8; v0 -= 8; v1 -= 8; }
            const int x0 = u0 >> 4, y0 = v0 >> 4, w = ((u1 + 15) >> 4) - x0, h = ((v1 + 15) >> 4) - y0, tw = 1 << (s->tex0 >> 26 & 15), th = 1 << (s->tex0 >> 30 & 15);
            if (w > 0 && h > 0 && w <= 64 && h <= 64 && x0 + w <= tw && y0 + h <= th && atlas(s, psm, x0, y0, w, h, &spot)) {
                placed = 1; d.d.tex = (u16)(TEX_SLOTS + spot.page); d.d.wrap = 3; tmin = 0; tmax = spot.amax > 128 ? 255 : 128; src = 0;
            }
        }
        if (src < 0) { gs_tile_out(); u32 k = texture(s); d.d.tex = (u16)k; tmin = texs[k].amin; tmax = texs[k].amax; veil = texs[k].half; }
        if (!(s->tex0 >> 34 & 1)) { tmin = tmax = 128; d.d.flat = !d.d.pm && !d.d.lut; }
    }
    /* Quanto può valere l'alfa che esce */
    if (v) for (u32 k = 0; k < n; k++) { u32 a = v[k].rgba[3]; if (a < lo) lo = a; if (a > hi) hi = a; }
    const u32 solid = lo;
    if (s->tme) { lo = lo * tmin >> 7; hi = hi * tmax >> 7; }
    /* Mescolanza */
    u32 al = (u32)s->alpha & 255, fix = s->alpha >> 32 & 255;
    u32 gain = 128;
    d.d.blend = BL_OFF;
    if (s->abe) switch (al) {
        case 0x44: d.d.blend = lo >= 127 ? BL_OFF : BL_MIX; break;           /* quasi tutto il mondo ha alfa 127: un centesimo di sfondo che non si vede, ma mescolando la GPU non può scartare i pixel coperti */
        case 0x48: d.d.blend = BL_ADD; break;
        case 0x42: d.d.blend = BL_SUB; break;
        case 0x58: d.d.blend = BL_ADD_DST; break;
        case 0x54: d.d.blend = BL_MIX_DST; break;
        case 0xa8: if (fix != 128) once(&w_blend, "FIX", fix); break;
        case 0x68: d.d.blend = BL_ONE; if (fix != 128) gain = fix; break;      /* Cs * FIX + Cd: FIX passa nel colore dei vertici */
        case 0x62: d.d.blend = BL_SUB_ONE; if (fix != 128) gain = fix; break;  /* Cd - Cs * FIX: il fumo dei livelli 5 e 6 */
        case 0x01: d.d.blend = BL_INV; break;
        case 0x2a: break;                                                /* copia */
        default: once(&w_blend, "ALPHA", al);
    }
    if (hi > 128 && (d.d.blend == BL_MIX || d.d.blend == BL_ADD) && d.d.tex != TEX_NONE && !d.d.pm && !d.d.lut && !d.d.flat && !date) { d.d.over = 1; d.d.blend = d.d.blend == BL_MIX ? BL_OVER : BL_ONE; }
    if (date && d.d.blend > BL_MIX) { once(&w_date, "DATE con ALPHA", al); date = 0; }
    d.d.cmask = (u8)((mask & 0xff ? 0 : 1) | (mask >> 8 & 0xff ? 0 : 2) | (mask >> 16 & 0xff ? 0 : 4) | (mask >> 24 || fpsm == CT24 ? 0 : 8));
    if ((s->tme && psm == T8H && d.d.lut && (d.d.cmask & 8))) rts[rt].deep = 0;
    d.d.ztest = ztst == 2 ? ZT_GEQUAL : ztst == 3 ? ZT_GREATER : ZT_ALWAYS;
    d.d.zwrite = (u8)(main_rt && !zmsk && (t >> 16 & 1));
    if (sx1 >= bw * 64) sx1 = bw * 64 - 1;
    if (sy1 >= rts[rt].h) sy1 = rts[rt].h - 1;
    d.d.sc[0] = (u16)sx0; d.d.sc[1] = (u16)sy0; d.d.sc[2] = (u16)(sx1 + 1); d.d.sc[3] = (u16)(sy1 + 1);
    /* Prova dell'alfa: quasi sempre l'esito è noto prima di disegnare */
    int pass = atst == 1 || (atst == 5 && lo >= (u32)aref) || (atst == 6 && lo > (u32)aref), fail = atst == 0 || (atst == 5 && hi < (u32)aref) || (atst == 6 && hi <= (u32)aref);
    int two = 0;
    u8 zw = d.d.zwrite, cm = d.d.cmask;
    /* Chi è bocciato scrive comunque gli stessi colori: se la profondità non si scrive, la prova non cambia nulla (la nebbia a schermo intero) */
    if (!zw && !fail && (afail == 1 || (afail == 3 && !(cm & 8)))) pass = 1;
    if (!pass) {
        if (!fail) { d.d.atest = AT_GE; d.d.aref = (u8)(atst == 6 ? aref + 1 : aref); two = afail != 0; if (atst < 5) { static u32 q; once(&q, "ATST", (u32)atst); } }
        if (afail == 1) { if (fail) d.d.zwrite = 0; } else if (afail == 2) { if (fail) d.d.cmask = 0; } else if (afail == 3) { if (fail) { d.d.zwrite = 0; d.d.cmask &= 7; } } else if (fail) return;
    }
    /* Erba, chiome e capelli: il gioco disegna i pixel quasi pieni con la profondità e poi, in una seconda passata, le sfumature del bordo senza. Se
     * il modello è pieno (trasparente è solo la texture) basta una passata ritagliata a mezza alfa: metà dei disegni e dei pixel, e niente mescolanza. */
    if (two && g_one_pass && afail == 1 && d.d.blend == BL_MIX && d.d.zwrite && !date && solid >= 127 && tmax >= 126 && veil <= VEIL) { two = 0; d.d.blend = BL_OFF; d.d.aref = (u8)(aref < g_one_pass ? aref : g_one_pass); }
    /* Le stesse, ma con larghe sfumature (il piede dei ciuffi, le reti): mescolare, scartare e scrivere la profondità nello stesso disegno è ciò che alla GPU
     * costa di più (metà dell'immagine). Prima il pieno, ritagliato e senza mescolanza; poi tutto mescolato, senza scarto e senza profondità. */
    int soft = 0;
    if (two && g_one_pass && afail == 1 && d.d.blend == BL_MIX && d.d.zwrite && !date && solid >= 127 && tmax >= 126 && veil <= SHAPE) { soft = 1; d.d.blend = BL_OFF; }
    if (!d.d.cmask && !d.d.zwrite) return;
    if (s->fge && !small(&rts[rt]) && !d.d.lut) { d.d.fog = 1; d.d.fogcol[0] = (u8)s->fogcol; d.d.fogcol[1] = (u8)(s->fogcol >> 8); d.d.fogcol[2] = (u8)(s->fogcol >> 16); }
    if (hw.m && (small(&rts[rt]) || d.d.lut || (d.d.cmask == 8 && !s->tme))) { hw_by_cpu(s, -1, lo, hi); return; }
    if (small(&rts[rt])) {                                               /* non va nel pacchetto: diventa un passo della ricetta */
        static PkVertex loose[65536];
        u32 m = ni;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        if (v) m = vertices(loose, s, v, n, su, sv);
        else for (u32 k = 0; k < ni; k++) { loose[k] = mv[index[k]]; loose[k].u *= su; loose[k].v *= sv; }
        if (turned) turn_all(loose, m, &dir);
        for (u32 k = 0; k < m; k++) {
            if (loose[k].x < x0) x0 = loose[k].x;
            if (loose[k].x > x1) x1 = loose[k].x;
            if (loose[k].y < y0) y0 = loose[k].y;
            if (loose[k].y > y1) y1 = loose[k].y;
        }
        d.d.count = m;
        int whole = m == 6 && is_quad(loose) && !d.d.blend && !d.d.atest && d.d.cmask == 15 && !d.d.lut && x0 <= 0 && y0 <= 0 && x1 >= (float)rts[rt].w && y1 >= (float)rts[rt].h
            && !d.d.sc[0] && !d.d.sc[1] && d.d.sc[2] >= rts[rt].w && d.d.sc[3] >= rts[rt].h;
        if (m) small_draw(rt, &d, loose, whole);
        if (m && two && ((afail == 1 && cm) || (afail == 2 && zw))) { d.d.atest = AT_LT; if (afail == 1) d.d.zwrite = 0; else d.d.cmask = 0; small_draw(rt, &d, loose, 0); g_rec.second++; }
        prev_ok = 0;
        rts[rt].stamp = g_vram_ver; rts[rt].suspect = 0; rts[rt].drawn = ++draw_clock;
        return;
    }
    if (hw.m) {
        need(0, 0, 64);
        if (pk->nindex + n * 2 > PK_INDEX) { rec_finish(); need(0, 0, 64); }
        hw_uniform(); hw_bones();
        if (hw.kind != ZK_RIGID) { d.d.bone = (u16)hw_last.bone; d.d.nbone = (u8)g_palette.n; }
        d.d.hw = (u8)hw.kind; d.d.cull = hw_cull(); d.d.uni = (u16)hw_last.uni; d.d.bank = (u8)(hw.r->bank + 1);
        d.d.su = su; d.d.sv = sv;
        memset(d.d.tint, 128, 4);
        hw_last.in[0] = turned && dir.in[0]; hw_last.in[1] = turned && dir.in[1]; hw_last.su = su; hw_last.sv = sv;
        if (turned) {
            const float *m = dir.m;
            memcpy(d.d.tint, dir.tint, 4);
            d.d.ou = m[0]; d.d.su = m[1] * su; d.d.tu = m[2] * sv; d.d.ov = m[3]; d.d.tv = m[4] * su; d.d.sv = m[5] * sv;
        }
        if (gain != 128) for (int j = 0; j < 3; j++) { const u32 x = d.d.tint[j] * gain >> 7; d.d.tint[j] = (u8)(x > 255 ? 255 : x); }      /* FIX passa nella tinta */
        d.d.first = pk->nindex;
        PART(0, 10, hw_append(&d));
        hw_last.ok = !date; hw_last.calm = d.d.zwrite && d.d.ztest != ZT_ALWAYS && (hw.m->alpha & 255) >= 128; hw_last.lo = hw_lo; hw_last.hi = hw_hi; hw_ran = 1; hw_last.pack = pack_no; hw_last.cmd = pk->ncmd;
    } else if (v) {
        need(n * 6 + 6, 0, 2);
        d.d.first = pk->nindex;
        d.d.count = vertices(&pk->vert[pk->nvert], s, v, n, su, sv);
        if (turned) turn_all(&pk->vert[pk->nvert], d.d.count, &dir);
        if (flat2d && sx0 == 0 && sx1 + 1 >= bw * 64) {                  /* il 2D: verso il centro, come la lente; resta largo solo chi va da un lato all'altro. Le vignette hanno un riquadro loro, che resta dov'è */
            const float W = (float)(bw * 64), a = g_wide ? 1 / WIDE : 1;
            PkVertex *o = &pk->vert[pk->nvert];
            int wide = !g_wide;                                          /* a gruppi di 6 vertici: le tessere uguali arrivano insieme, e una riga intera non è un velo */
            for (u32 g = 0; g < d.d.count; g += 6) {
                const u32 e = g + 6 < d.d.count ? g + 6 : d.d.count;
                float lo_ = 1e9f, hi_ = -1e9f;
                for (u32 k = g; k < e; k++) { if (o[k].x < lo_) lo_ = o[k].x; if (o[k].x > hi_) hi_ = o[k].x; }
                const int side = hud_side(lo_);
                if (side) wide = 1;                                      /* l'HUD arriva ai bordi: il riquadro resta intero */
                else if (lo_ <= 1 && hi_ >= W - 1) { wide = 1; continue; }
                for (u32 k = g; k < e; k++) o[k].x = o[k].x * a + hud_shift(side, W, a);
            }
            if (!wide) { const float b = hud_shift(0, W, a); d.d.sc[0] = (u16)((float)d.d.sc[0] * a + b); d.d.sc[2] = (u16)((float)d.d.sc[2] * a + b + .99f); }      /* ciò che il gioco teneva fuori dallo schermo resta fuori */
        }
        if (placed) {
            const float tw = (float)(1 << (s->tex0 >> 26 & 15)), th = (float)(1 << (s->tex0 >> 30 & 15)), e = half ? 0.5f : 0, a = 1.0f / ATLAS_W(spot.page), b = 1.0f / ATLAS_H;
            PkVertex *o = &pk->vert[pk->nvert];
            for (u32 k = 0; k < d.d.count; k++) { o[k].u = (o[k].u * tw - e + spot.ou) * a; o[k].v = (o[k].v * th - e + spot.ov) * b; }
        }
        in_order(d.d.count);
    } else {
        if (pk && pk->nindex + ni > PK_INDEX) rec_finish();
        need(n, 0, 2);
        PkVertex *o = pk->vert + pk->nvert;
        u16 *oi = pk->index + pk->nindex, base = (u16)pk->nvert;
        memcpy(o, mv, n * sizeof *o);
        if (s->tme && (s->tex0 >> 35 & 3) == 1) for (u32 k = 0; k < n; k++) memset(o[k].c, 128, 4);
        if (su != 1 || sv != 1) for (u32 k = 0; k < n; k++) { o[k].u *= su; o[k].v *= sv; }
        if (turned) turn_all(o, n, &dir);
        for (u32 k = 0; k < ni; k++) oi[k] = (u16)(index[k] + base);
        d.d.first = pk->nindex; d.d.count = ni;
        pk->nvert += n; pk->nindex += ni;
    }
    if (gain != 128 && !hw.m) {
        PkVertex *o = pk->vert + pk->nvert - (v ? d.d.count : n);
        for (u32 k = v ? d.d.count : n; k--; o++) for (int j = 0; j < 3; j++) { u32 x = o->c[j] * gain >> 7; o->c[j] = (u8)(x > 255 ? 255 : x); }
    }
    if (date) prev_ok = 0;
    /* Chi scrive solo l'alfa segna i pixel per DATE, e ne conta solo il bit alto (FBA lo mette sempre): 1 o 0. */
    if (!hw.m && d.d.cmask == 8 && !s->tme) { PkVertex *o = pk->vert + pk->nvert - (v ? d.d.count : n); for (u32 k = v ? d.d.count : n; k--; o++) o->c[3] = s->fba || o->c[3] >= 128 ? 255 : 0; }
    else if (s->fba && !w_fba && !hw.m) once(&w_fba, "FBA", d.d.cmask);
    if (hw.m) { pk->cmd[pk->ncmd++] = d; g_rec.draws++; } else add_draw(&d);
    prev_ok = !two && !hw.m;
    if (placed && half && g_tile && prev_ok && !date && spot.page == 0 && n == 2 && d.d.count == 6 && gain == 128 && v[0].u == 8 && v[0].v == 8 && v[1].u == 136 && v[1].v == 136) {      /* la prossima può essere uguale: rec_tile */
        const float W = (float)(bw * 64); const int narrow = g_wide && sx0 == 0 && (int)sx1 + 1 >= (int)(bw * 64);
        tiled.side = hud_side((float)v[0].x / 16); tiled.a = narrow ? 1 / WIDE : 1; tiled.b = narrow || tiled.side ? hud_shift(tiled.side, W, tiled.a) : 0;
        tiled.ok = !narrow || tiled.side || (v[0].x > 16 && v[1].x < (s32)(bw * 64 - 1) * 16); tiled.pack = pack_no; tiled.cmd = pk->ncmd - 1; tiled.verts = pk->nvert; tiled.rt = rt; tiled.over = cells[atlas_cell].alpha > 128;
        tiled.key = atlas_ph ^ (u64)(8 | 8 << 8 | T8 << 16) * 0x9e3779b97f4a7c15ull; tiled.v = pk->vert[pk->nvert - 1];
    }
    if (date) {                                                          /* le ombre: due copie dello stesso lotto */
        PkCmd *c = &pk->cmd[pk->ncmd - 1];
        c->d.blend = BL_DATE_A; c->d.cmask = 8; c->d.zwrite = 0;
        c = &pk->cmd[pk->ncmd++]; *c = d;
        c->d.blend = BL_DATE_B; c->d.cmask |= 8;
        prev_ok = 0;
    }
    if (two && hw.m && !date) { if ((afail == 1 && cm) || (afail == 2 && zw)) { twice.on = 1; twice.first = pk->ncmd - 1; twice.zwrite = afail == 1 ? 0 : d.d.zwrite; twice.cmask = afail == 1 ? d.d.cmask : 0; twice.atest = soft ? 0 : AT_LT; twice.blend = soft ? BL_MIX : 0; } }
    else if (two && ((afail == 1 && cm) || (afail == 2 && zw))) {         /* seconda passata: solo i pixel bocciati */
        d.d.atest = AT_LT; if (soft) { d.d.atest = 0; d.d.blend = BL_MIX; }
        if (afail == 1) d.d.zwrite = 0; else d.d.cmask = 0;
        pk->cmd[pk->ncmd++] = d;
        g_rec.second++;
    }
    rts[rt].stamp = g_vram_ver; rts[rt].suspect = 0; rts[rt].drawn = ++draw_clock;
}
/* Tessera uguale all'ultima salvo texel e posto: si cerca la cella e si aggiungono sei vertici allo stesso disegno. */
static int rec_tile(const u8 *texel, s32 x0, s32 y0, s32 x1, s32 y1) {
    if (!pk || !tiled.ok || tiled.pack != pack_no || tiled.cmd + 1 != pk->ncmd || !prev_ok || tiled.verts != pk->nvert || hud_side((float)x0 / 16) != tiled.side || pk->nvert + 6 > PK_VERTS || pk->nindex + 6 > PK_INDEX) return 0;
    u64 key = tiled.key;
    for (u32 k = 0; k < 64; k += 8) { u64 q; memcpy(&q, texel + k, 8); key = (key ^ q) * 0x100000001b3ull; key ^= key >> 29; }
    u32 k = cell_heads[(u32)(key ^ key >> 32) & (CELL_HASH - 1)];
    while (k && cells[k].key != key) k = cells[k].next;
    if (!k || (cells[k].alpha > 128) != tiled.over) return 0;
    cells[k].last = frame_no;
    const u32 i = k - pages[0].base;
    const float a = tiled.a, b = tiled.b, ua = 1.0f / ATLAS_W(0), va = 1.0f / ATLAS_H, ou = (float)(i % pages[0].per * pages[0].size + 1), ov = (float)(i / pages[0].per * pages[0].size + 1);
    const float X[2] = { (float)x0 * (1 / 16.0f) * a + b, (float)x1 * (1 / 16.0f) * a + b }, Y[2] = { (float)y0 * (1 / 16.0f), (float)y1 * (1 / 16.0f) }, U[2] = { ou * ua, (8 + ou) * ua }, V[2] = { ov * va, (8 + ov) * va };
    PkVertex *o = &pk->vert[pk->nvert], q = tiled.v;
#define TCOR(ix, iy) q.x = X[ix]; q.y = Y[iy]; q.u = U[ix]; q.v = V[iy]; *o++ = q;
    TCOR(0, 0) TCOR(1, 0) TCOR(0, 1) TCOR(1, 0) TCOR(1, 1) TCOR(0, 1)
#undef TCOR
    in_order(6);
    tiled.verts = pk->nvert; pk->cmd[tiled.cmd].d.count += 6; g_rec.merged++;
    rts[tiled.rt].drawn = ++draw_clock;
    return 1;
}
static void rec_draw(const GsState *s, const GsVertex *v, u32 n) { hw_close(); tiled.ok = 0; batch(s, v, n, NULL, NULL, 0, 255, 0); }
static void rec_mesh(const GsState *s, const PkVertex *v, u32 n, const u16 *index, u32 ni, u32 lo, u32 hi) { hw_close(); batch(s, NULL, n, v, index, ni, lo, hi); }
/* Un lotto fermo. same: lo stato del GS è quello del lotto prima, e tra i due non è passato altro. */
static void hw_put(const GsState *s, int kind, int same, u32 lo, u32 hi) {
    const HwMesh *const m = hw.m;
    hw.kind = kind; hw_ran = 0;
    if (same && hw_last.ok && pk && hw_last.pack == pack_no && hw_last.cmd + 1 == pk->ncmd && pk->ncmd + 32 + (twice.on ? pk->ncmd + 32 - twice.first : 0) < PK_CMDS && pk->nuni < PK_UNI && pk->nbone + BONES <= PK_BONES
        && pk->nindex + later.ni + m->n * 2 <= PK_INDEX && lo >= hw_last.lo && hi <= hw_last.hi && hw_inside(hw_last.su, hw_last.sv, hw_last.in)) {
        PkCmd *c = &pk->cmd[hw_last.cmd];
        const u8 cull = hw_cull(), bank = (u8)(hw.r->bank + 1);
        hw_uniform(); hw_bones();
        if (later.n && (later.n + RUN_MAX > LATER || later.c.d.uni != hw_last.uni || (kind != ZK_RIGID && later.c.d.bone != hw_last.bone))) {      /* le sagome in attesa vogliono le costanti di prima */
            const PkCmd keep = *c;
            hw_lines();
            hw_last.ok = 1; hw_last.cmd = pk->ncmd++; g_rec.draws++;
            c = &pk->cmd[hw_last.cmd]; *c = keep; c->d.first = pk->nindex; c->d.count = 0;
        }
        if (c->d.uni != hw_last.uni || c->d.hw != kind || c->d.cull != cull || c->d.bank != bank || (kind != ZK_RIGID && c->d.bone != hw_last.bone)) {
            if (c->d.count) { c[1] = c[0]; c++; hw_last.cmd = pk->ncmd++; g_rec.draws++; }
            c->d.first = pk->nindex; c->d.count = 0; c->d.uni = (u16)hw_last.uni; c->d.hw = (u8)kind; c->d.cull = cull; c->d.bank = bank;
        }
        if (kind != ZK_RIGID) { c->d.bone = (u16)hw_last.bone; c->d.nbone = (u8)g_palette.n; }
        PART(0, 10, hw_append(c));
        hw_ran = 1;
    } else { hw_close(); hw_last.ok = 0; hw_lo = lo; hw_hi = hi; PART(0, 11, batch(s, NULL, m->n, NULL, NULL, 0, lo, hi)); }
}
static void rec_hw(const GsState *s, const HwMesh *m, const HwParams *p, const HwRun *r, int same) {
    const int toon = (m->what & HW_TOON) != 0;
    u32 lo = m->alpha & 255, hi = m->alpha >> 8;
    if (toon) { if (lo > 128) lo = 128; if (hi < 128) hi = 128; }       /* la luce ha alfa 128, la sagoma la sua: vale per tutte e due */
    hw.m = m; hw.p = p; hw.r = r; hw.kind = toon ? ZK_TOON : m->what & HW_SKIN ? ZK_SKIN : ZK_RIGID;
    if (g_palette.nfresh && pk && hw_last.bone_pack == pack_no && hw_last.bone_ver == g_palette.ver)      /* le ossa in più entrano nella tavolozza già nel pacchetto */
        for (u32 k = 0; k < g_palette.nfresh; k++) memcpy(pk->bone[hw_last.bone + g_palette.fresh[k]], g_palette.m[g_palette.fresh[k]], sizeof *pk->bone);
    int paint = s->tme && (s->tex0 >> 35 & 3) == 1 ? 128 : -1;          /* DECAL */
    if (paint >= 0) lo = hi = 128;
    /* chi scrive solo l'alfa segna i pixel per DATE, e ne conta solo il bit alto (FBA lo mette sempre): tutto o niente */
    const u32 mask = (u32)(s->frame >> 32);
    if (!s->tme && mask & 0xff && mask & 0xff00 && mask & 0xff0000 && !(mask >> 24)) paint = s->fba || lo >= 128 ? 255 : hi < 128 ? 0 : -1;
    if (paint >= 0) { hw_close(); hw_last.ok = 0; g_lots.painted++; hw_by_cpu(s, paint, lo, hi); return; }
    hw_put(s, hw.kind, same, lo, hi);
    if (toon && hw_ran) {
        if (hw_last.ok && hw_last.calm && later.n + r->nr <= LATER) {
            if (!later.n) later.c = pk->cmd[hw_last.cmd];
            later.c.d.nbone = (u8)g_palette.n;
            for (u32 k = 0; k < r->nr; k++) { later.r[later.n].r[0][0] = r->r[k][0]; later.r[later.n].r[0][1] = r->r[k][1]; later.r[later.n++].bank = r->bank; }
            later.ni += r->ni;
        } else hw_put(s, ZK_LINE, 1, lo, hi);
    }
    hw.m = NULL;
}
static void rec_frame(u64 pmode, u64 dispfb, u64 display, u64 bg) {
    u32 fbp = dispfb & 511, bw = dispfb >> 9 & 63;
    hw_close();
    (void)pmode; (void)display; (void)bg;
    if (bw) show(target(fbp, bw, main_bw(bw) ? MAIN_H : 256, 1, (int)(dispfb >> 15 & 31)));
}
/* Il riquadro si ridisegna alla profondità 0 senza scrivere niente: passano solo i pixel dove non c'è nulla davanti al cielo. La GPU li conta. */
static void rec_probe(const GsState *s, u32 bp, u32 bw, u32 psm, u32 x, u32 y, u32 w, u32 h) {
    (void)bp; (void)bw; (void)psm;
    hw_close();
    int n = target(s->frame & 511, s->frame >> 16 & 63, MAIN_H, 0, (int)(s->frame >> 24 & 63));
    if (n < 0 || !main_bw(rts[n].bw) || !w || !h) return;
    need(6, 0, 1);
    PkCmd *c = cmd(OP_DRAW);
    c->d.rt = (u8)n; c->d.tex = TEX_NONE; c->d.ztest = ZT_GEQUAL; c->d.su = c->d.sv = 1; c->d.probe = 1;
    c->d.sc[0] = (u16)x; c->d.sc[1] = (u16)y; c->d.sc[2] = (u16)(x + w); c->d.sc[3] = (u16)(y + h);
    c->d.first = pk->nindex; c->d.count = 6;
    quad(&pk->vert[pk->nvert], (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0);
    in_order(6);
    prev_ok = 0; hw_last.ok = 0;
}
const GsBackend rec_backend = { rec_draw, rec_written, NULL, rec_frame, rec_mesh, rec_hw, rec_probe, rec_tile };
