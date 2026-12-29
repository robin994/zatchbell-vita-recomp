/* rec.c: il registratore. Riceve i lotti del GS (GsBackend) e scrive pacchetti per il thread GL.
 * Qui si decidono texture, bersagli e scorciatoie; di là si eseguono e basta. */
#include <math.h>
#include <arm_neon.h>
#include "runtime.h"
#include "gfx.h"
#include "packet.h"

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
void rec_finish(void) { if (pk && pk->ncmd) { packet_submit(pk); pk = NULL; pack_no++; } }
static void in_order(u32 n) {                                           /* triangoli sciolti: indici in fila */
    for (u32 k = 0; k < n; k++) pk->index[pk->nindex + k] = (u16)(pk->nvert + k);
    pk->nindex += n; pk->nvert += n;
}
static PkCmd *cmd(int op) { PkCmd *c = &pk->cmd[pk->ncmd++]; memset(c, 0, sizeof *c); c->op = (u8)op; return c; }

/* ---- texture ---- */
typedef struct { u32 key[2], ver, check; u64 hash; } Source;           /* un'immagine in memoria GS e il suo contenuto */
typedef struct { u64 hash, pal; u32 form, last; u16 next, amin, amax, rim; } Tex;    /* rim: alfa più alto sul bordo, su 255 */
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
static void finish_alpha(u32 *p, u32 n, u16 *amin, u16 *amax) {
    u32 lo = 255, hi = 0;
    for (u32 k = 0; k < n; k++) {
        u32 a = p[k] >> 24;
        if (a < lo) lo = a;
        if (a > hi) hi = a;
        a = a >= 128 ? 255 : a * 2;
        p[k] = (p[k] & 0xffffff) | a << 24;
    }
    *amin = (u16)lo; *amax = (u16)hi;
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
static int atlas(const GsState *s, u32 psm, int x0, int y0, int w, int h, Spot *o) {
    static u8 px[64 * 64 + 8];
    const u64 ph = palette(s, psm, 0);
    gsmem_region(s->tex0 & 0x3fff, s->tex0 >> 14 & 63, (int)psm, x0, y0, w, h, px);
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
    cells[k].last = frame_no;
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
static void rec_written(u32 a, u32 b) { PART(0, 15, written(a, b)); }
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
static int prev_ok;                                                     /* l'ultimo comando è un lotto a cui si può aggiungere */
static struct { u32 pack, cmd, uni_pack, uni; int ok; u8 in[2]; u32 lo, hi; float su, sv, move[6]; int moved; u32 bone_pack, bone_ver, bone; } hw_last;                               /* l'ultima messa nel pacchetto */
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
            if (!memcmp(&q, p, sizeof q)) { p->d.count += d->d.count; g_rec.merged++; return; }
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
static struct { const HwMesh *m; const HwParams *p; const HwVertex *v; const u8 *f; const HwRef *r; int paint, skin, move; } hw;       /* quella in arrivo */
static void hw_bones(void) {
    if (!hw.skin || (hw_last.bone_pack == pack_no && hw_last.bone_ver == g_palette.ver)) return;
    memcpy(pk->bone[pk->nbone], g_palette.m, g_palette.n * sizeof *pk->bone);
    hw_last.bone = pk->nbone; pk->nbone += g_palette.n; hw_last.bone_pack = pack_no; hw_last.bone_ver = g_palette.ver;
}
/* I vertici di un riferimento come li avrebbe fatti la CPU: per quando servono qui, o nel pacchetto. */
static void hw_loose(void) {
    static HwVertex o[256];
    const float *t = g_move;
    memcpy(o, hw.v, hw.m->n * sizeof *o);
    for (u32 k = 0; k < hw.m->n; k++) {
        HwVertex *v = &o[k];
        if (hw.skin) {
            const HwSkin *s = &hw.r->skin[k];
            const float (*a)[4] = g_palette.m[s->a], (*b)[4] = g_palette.m[s->b], w = (float)(s->hi << 8 | s->lo) / 65535, x = v->x, y = v->y, z = v->z;
            float q[3]; for (int j = 0; j < 3; j++) q[j] = (a[j][0] * x + a[j][1] * y + a[j][2] * z + a[j][3]) * w + (b[j][0] * x + b[j][1] * y + b[j][2] * z + b[j][3]) * (1 - w);
            v->x = q[0]; v->y = q[1]; v->z = q[2];
            if (hw.m->what & HW_LIT) { float c[3]; for (int j = 0; j < 3; j++) c[j] = (float)v->c[j] - 128; for (int j = 0; j < 3; j++) { float e = a[j][0] * c[0] + a[j][1] * c[1] + a[j][2] * c[2] + 128.5f; v->c[j] = (u8)(e < 0 ? 0 : e > 255 ? 255 : e); } }
        }
        if (hw.move) { const float u = v->u; v->u = t[0] * u + t[1] * v->v + t[2]; v->v = t[3] * u + t[4] * v->v + t[5]; }
    }
    hw.v = o; hw.r = NULL; hw.skin = hw.move = 0;
}
static void hw_uniform(void) {
    if (hw_last.uni_pack == pack_no && !memcmp(&pk->uni[hw_last.uni], hw.p, sizeof *hw.p)) return;
    pk->uni[pk->nuni] = *hw.p; hw_last.uni = pk->nuni++; hw_last.uni_pack = pack_no;
}
/* Copia che legge in anticipo: la memoria della GPU non passa dalla cache, l'attesa è tutta in lettura. */
extern int g_ahead;
static void copy_ahead(void *d, const void *s, size_t n) {
    u8 *o = d; const u8 *p = s;
    for (; n >= 32; n -= 32, o += 32, p += 32) { if (g_ahead) __builtin_prefetch(p + 160); uint8x16_t a = vld1q_u8(p), b = vld1q_u8(p + 16); vst1q_u8(o, a); vst1q_u8(o + 16, b); }
    memcpy(o, p, n);
}
static int hw_inside(float su, float sv, const u8 in[2]) {
    float box[4] = { 9e9f, -9e9f, 9e9f, -9e9f };
    if (!in[0] && !in[1]) return 1;
    if (hw.r) for (int k = 0; k < 4; k++) {
        float u = hw.r->box[k & 1], v = hw.r->box[2 + (k >> 1)];
        if (hw.move) { const float w = u; u = g_move[0] * w + g_move[1] * v + g_move[2]; v = g_move[3] * w + g_move[4] * v + g_move[5]; }
        widen(box, u * su, v * sv);
    }
    else for (u32 k = 0; k < hw.m->n; k++) widen(box, hw.v[k].u * su, hw.v[k].v * sv);
    return box_in(box, in);
}
static u32 hw_lo, hw_hi;                                                 /* la sua alfa */
static u8 hw_kind(void) { return hw.paint >= 0 ? HW_COLOR : (hw.m->what & (HW_LIT | HW_COLOR)) + (hw.skin ? 2 : 0); }          /* paint: il colore del vertice non conta (DECAL, maschere nell'alfa) */
static u8 hw_cull(void) { return hw.m->what & HW_CULL_BACK ? 1 : hw.m->what & HW_CULL_FRONT ? 2 : 0; }
static u8 hw_bank(void) { return hw.r ? (u8)(hw.r->bank + 1) : 0; }
/* Chi è il modello: i vertici fermi stanno sempre allo stesso posto; gli altri si riconoscono da quanti sono e da come portano la texture. */
static void hw_tag(void) {
    if (!g_smooth || pk->ntag >= PK_TAGS) return;
    u32 key; float mid[3] = { 0, 0, 0 };
    if (hw.r) { key = (u32)((uintptr_t)hw.r->v >> 2); memcpy(mid, hw.r->mid, sizeof mid); }
    else { u32 a[6]; const HwVertex *v = hw.v, *w = &hw.v[hw.m->n - 1]; memcpy(a, &v->u, 12); memcpy(a + 3, &w->u, 12); key = hw.m->n | 1u << 31; for (int k = 0; k < 6; k++) key = (key ^ a[k]) * 0x01000193u;
        const u32 step = hw.m->n / 8 + 1; float c = 0; for (u32 k = 0; k < hw.m->n; k += step) { mid[0] += v[k].x; mid[1] += v[k].y; mid[2] += v[k].z; c++; }
        for (int k = 0; k < 3; k++) mid[k] /= c; }
    pk->tag[pk->ntag++] = (PkTag){ key, (u16)hw_last.uni, (u16)(hw.skin ? hw_last.bone : 0xffff), { mid[0], mid[1], mid[2] } };
}
static void hw_append(PkCmd *c) {
    hw_tag();
    if (hw.r) { copy_ahead(&pk->index[pk->nindex], hw.r->index, hw.r->ni * sizeof(u16)); c->d.count += hw.r->ni; pk->nindex += hw.r->ni; return; }
    copy_ahead(&pk->hv[pk->nhv], hw.v, hw.m->n * sizeof *hw.v);
    if (hw.paint >= 0) for (u32 k = 0; k < hw.m->n; k++) memset(pk->hv[pk->nhv + k].c, hw.paint, 4);
    u32 ni = hw_strip(&pk->index[pk->nindex], hw.f, hw.m->n, pk->nhv);
    c->d.count += ni; pk->nindex += ni; pk->nhv += hw.m->n;
}
/* Gli stessi conti dello shader, per i pochi casi in cui i vertici servono qui (composizioni piccole, maschere nell'alfa). */
static u32 hw_soften(PkVertex *o, u16 *index) {
    const float (*u)[4] = hw.p->u;
    u32 n = hw.m->n, ni = 0;
    for (u32 k = 0; k < n; k++) {
        const HwVertex *v = &hw.v[k];
        float h[4], c[4];
        for (int j = 0; j < 4; j++) h[j] = v->x * u[0][j] + v->y * u[1][j] + v->z * u[2][j] + u[3][j];
        float q = h[3] ? 1 / h[3] : 1e30f;
        o[k].x = ((float)(s32)(h[0] * q * 16) - u[8][3]) / 16; o[k].y = ((float)(s32)(h[1] * q * 16) - u[9][3]) / 16; o[k].z = h[2] * q / (Z_MAX + 1.0f); o[k].w = h[3] > 0 ? h[3] : 0;
        o[k].u = v->u; o[k].v = v->v; o[k].f = 1;
        for (int j = 0; j < 4; j++) c[j] = v->c[j];
        if (hw.m->what & HW_LIT) {
            float l[4];
            for (int j = 0; j < 4; j++) { l[j] = (c[0] - 128) * u[5][j] + (c[1] - 128) * u[6][j] + (c[2] - 128) * u[7][j]; if (l[j] < 0) l[j] = 0; }
            for (int j = 0; j < 3; j++) { c[j] = l[0] * u[8][j] + l[1] * u[9][j] + l[2] * u[10][j] + l[3] * u[11][j] + u[4][j]; c[j] = c[j] < 0 ? 0 : c[j] > 255 ? 255 : c[j]; }
            c[3] = u[4][3];
        }
        for (int j = 0; j < 4; j++) o[k].c[j] = (u8)(hw.paint >= 0 ? hw.paint : c[j]);
    }
    static u16 all[768];
    for (u32 k = 0, m = hw_strip(all, hw.f, n, 0); k < m; k += 3) {
        const PkVertex *a = &o[all[k]], *b = &o[all[k + 1]], *c = &o[all[k + 2]];
        if (a->w <= 0 || b->w <= 0 || c->w <= 0) continue;
        float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);           /* y in giù */
        if ((hw.m->what & HW_CULL_BACK && area > 0) || (hw.m->what & HW_CULL_FRONT && area <= 0)) continue;
        memcpy(&index[ni], &all[k], 6); ni += 3;
    }
    return ni;
}
/* I vertici arrivano sciolti dal percorso lento (v) o pronti con gli indici da quello nativo (mv). */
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
    int turned = 0, placed = 0, half = 0;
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
        if (src < 0) { u32 k = texture(s); d.d.tex = (u16)k; tmin = texs[k].amin; tmax = texs[k].amax; }
        if (!(s->tex0 >> 34 & 1)) { tmin = tmax = 128; d.d.flat = !d.d.pm && !d.d.lut; }
    }
    /* Quanto può valere l'alfa che esce */
    if (v) for (u32 k = 0; k < n; k++) { u32 a = v[k].rgba[3]; if (a < lo) lo = a; if (a > hi) hi = a; }
    if (s->tme) { lo = lo * tmin >> 7; hi = hi * tmax >> 7; }
    /* Mescolanza */
    u32 al = (u32)s->alpha & 255, fix = s->alpha >> 32 & 255;
    u32 gain = 128;
    d.d.blend = BL_OFF;
    if (s->abe) switch (al) {
        case 0x44: d.d.blend = lo >= 128 ? BL_OFF : BL_MIX; break;
        case 0x48: d.d.blend = BL_ADD; break;
        case 0x42: d.d.blend = BL_SUB; break;
        case 0x58: d.d.blend = BL_ADD_DST; break;
        case 0x54: d.d.blend = BL_MIX_DST; break;
        case 0xa8: if (fix != 128) once(&w_blend, "FIX", fix); break;
        case 0x68: d.d.blend = BL_ONE; if (fix != 128) gain = fix; break;      /* Cs * FIX + Cd: FIX passa nel colore dei vertici */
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
    if (!d.d.cmask && !d.d.zwrite) return;
    if (s->fge && !small(&rts[rt]) && !d.d.lut) { d.d.fog = 1; d.d.fogcol[0] = (u8)s->fogcol; d.d.fogcol[1] = (u8)(s->fogcol >> 8); d.d.fogcol[2] = (u8)(s->fogcol >> 16); }
    if (hw.m && (small(&rts[rt]) || d.d.lut || (d.d.cmask == 8 && !s->tme && hw.paint < 0))) {
        static PkVertex sv_[256];
        static u16 si[768];
        if (hw.skin || hw.move) hw_loose();
        u32 ni = hw_soften(sv_, si), nv = hw.m->n;
        hw.m = NULL;
        if (ni) batch(s, NULL, nv, sv_, si, ni, lo, hi);
        return;
    }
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
        need(0, 0, 2);
        if (pk->nindex + n * 3 > PK_INDEX) { rec_finish(); need(0, 0, 2); }
        hw_uniform(); hw_bones();
        if (hw.skin) { d.d.bone = (u16)hw_last.bone; d.d.nbone = (u8)g_palette.n; }
        d.d.hw = hw_kind(); d.d.cull = hw_cull(); d.d.uni = (u16)hw_last.uni; d.d.bank = hw_bank();
        d.d.su = su; d.d.sv = sv;
        memset(d.d.tint, 128, 4);
        hw_last.in[0] = turned && dir.in[0]; hw_last.in[1] = turned && dir.in[1]; hw_last.su = su; hw_last.sv = sv;
        if (turned) {
            const float *m = dir.m;
            memcpy(d.d.tint, dir.tint, 4);
            d.d.ou = m[0]; d.d.su = m[1] * su; d.d.tu = m[2] * sv; d.d.ov = m[3]; d.d.tv = m[4] * su; d.d.sv = m[5] * sv;
        }
        hw_last.moved = hw.move;
        if (hw.move) {                                                   /* prima scorre la texture, poi il resto */
            const float *t = g_move, a = d.d.su, b = d.d.tu, e = d.d.tv, f = d.d.sv;
            memcpy(hw_last.move, t, sizeof hw_last.move);
            d.d.su = a * t[0] + b * t[3]; d.d.tu = a * t[1] + b * t[4]; d.d.ou += a * t[2] + b * t[5];
            d.d.tv = e * t[0] + f * t[3]; d.d.sv = e * t[1] + f * t[4]; d.d.ov += e * t[2] + f * t[5];
        }
        d.d.first = pk->nindex;
        PART(0, 10, hw_append(&d));
        hw_last.ok = !two && !date; hw_last.lo = hw_lo; hw_last.hi = hw_hi; hw_last.pack = pack_no; hw_last.cmd = pk->ncmd;
    } else if (v) {
        need(n * 6 + 6, 0, 2);
        d.d.first = pk->nindex;
        d.d.count = vertices(&pk->vert[pk->nvert], s, v, n, su, sv);
        if (turned) turn_all(&pk->vert[pk->nvert], d.d.count, &dir);
        if (g_wide && flat2d && sx0 == 0 && sx1 + 1 >= bw * 64) {        /* le vignette hanno un riquadro loro, che resta dov'è */                             /* il 2D: verso il centro, come la lente; resta largo solo chi va da un lato all'altro */
            const float W = (float)(bw * 64), a = 1 / WIDE, b = W / 2 * (1 - a);
            PkVertex *o = &pk->vert[pk->nvert];
            int wide = 0;                                                /* a gruppi di 6 vertici: le tessere uguali arrivano insieme, e una riga intera non è un velo */
            for (u32 g = 0; g < d.d.count; g += 6) {
                const u32 e = g + 6 < d.d.count ? g + 6 : d.d.count;
                float lo_ = 1e9f, hi_ = -1e9f;
                for (u32 k = g; k < e; k++) { if (o[k].x < lo_) lo_ = o[k].x; if (o[k].x > hi_) hi_ = o[k].x; }
                if (lo_ <= 1 && hi_ >= W - 1) wide = 1; else for (u32 k = g; k < e; k++) o[k].x = o[k].x * a + b;
            }
            if (!wide) { d.d.sc[0] = (u16)((float)d.d.sc[0] * a + b); d.d.sc[2] = (u16)((float)d.d.sc[2] * a + b + .99f); }      /* ciò che il gioco teneva fuori dallo schermo resta fuori */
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
    else if (s->fba && !w_fba && !(hw.m && hw.paint >= 0)) once(&w_fba, "FBA", d.d.cmask);
    if (hw.m) { pk->cmd[pk->ncmd++] = d; g_rec.draws++; } else add_draw(&d);
    prev_ok = !two && !hw.m;
    if (date) {                                                          /* le ombre: due copie dello stesso lotto */
        PkCmd *c = &pk->cmd[pk->ncmd - 1];
        c->d.blend = BL_DATE_A; c->d.cmask = 8; c->d.zwrite = 0;
        c = &pk->cmd[pk->ncmd++]; *c = d;
        c->d.blend = BL_DATE_B; c->d.cmask |= 8;
        prev_ok = 0;
    }
    if (two && ((afail == 1 && cm) || (afail == 2 && zw))) {              /* seconda passata: solo i pixel bocciati */
        d.d.atest = AT_LT;
        if (afail == 1) d.d.zwrite = 0; else d.d.cmask = 0;
        pk->cmd[pk->ncmd++] = d;
        g_rec.second++;
    }
    rts[rt].stamp = g_vram_ver; rts[rt].suspect = 0; rts[rt].drawn = ++draw_clock;
}
static void rec_draw(const GsState *s, const GsVertex *v, u32 n) { batch(s, v, n, NULL, NULL, 0, 255, 0); }
static void rec_mesh(const GsState *s, const PkVertex *v, u32 n, const u16 *index, u32 ni, u32 lo, u32 hi) { batch(s, NULL, n, v, index, ni, lo, hi); }
static void rec_hw(const GsState *s, const HwMesh *m, const HwParams *p, const HwVertex *v, const u8 *f, const HwRef *r, int same, int fresh) {
    u32 lo = m->alpha & 255, hi = m->alpha >> 8;
    hw.m = m; hw.p = p; hw.v = v; hw.f = f; hw.paint = s->tme && (s->tex0 >> 35 & 3) == 1 ? 128 : -1;
    if (hw.paint >= 0) lo = hi = 128;
    /* chi scrive solo l'alfa segna i pixel per DATE, e ne conta solo il bit alto (FBA lo mette sempre): tutto o niente */
    u32 mask = (u32)(s->frame >> 32);
    if (!s->tme && mask & 0xff && mask & 0xff00 && mask & 0xff0000 && !(mask >> 24)) hw.paint = s->fba || lo >= 128 ? 255 : hi < 128 ? 0 : -1;
    hw.r = r;
    hw.skin = r && m->what & HW_SKIN; hw.move = r && m->what & HW_MOVE;
    if (r && hw.paint >= 0) { if (hw.skin || hw.move) hw_loose(); hw.r = NULL; g_lots.painted++; }              /* il colore va cambiato: i vertici passano dal pacchetto */
    if (same && hw_last.ok && pk && hw_last.pack == pack_no && hw_last.cmd + 1 == pk->ncmd && pk->ncmd + 1 < PK_CMDS && pk->nhv + 256 <= PK_HW && pk->nuni < PK_UNI && pk->nbone + BONES <= PK_BONES && hw.move == hw_last.moved && (!hw.move || !memcmp(g_move, hw_last.move, sizeof hw_last.move)) && pk->nindex + m->n * 3 <= PK_INDEX && lo >= hw_last.lo && hi <= hw_last.hi && hw_inside(hw_last.su, hw_last.sv, hw_last.in)) {
        PkCmd *c = &pk->cmd[hw_last.cmd];
        u8 kind = hw_kind(), cull = hw_cull();
        if (fresh) hw_uniform();
        hw_bones();
        if (c->d.uni != hw_last.uni || c->d.hw != kind || c->d.cull != cull || c->d.bank != hw_bank() || (hw.skin && c->d.bone != hw_last.bone)) {
            if (c->d.count) { c[1] = c[0]; c++; hw_last.cmd = pk->ncmd++; g_rec.draws++; }
            c->d.first = pk->nindex; c->d.count = 0; c->d.uni = (u16)hw_last.uni; c->d.hw = kind; c->d.cull = cull; c->d.bank = hw_bank(); if (hw.skin) { c->d.bone = (u16)hw_last.bone; c->d.nbone = (u8)g_palette.n; }
        }
        PART(0, 10, hw_append(c));
    } else { hw_last.ok = 0; hw_lo = lo; hw_hi = hi; PART(0, 11, batch(s, NULL, m->n, NULL, NULL, 0, lo, hi)); }
    hw.m = NULL;
}
static void rec_frame(u64 pmode, u64 dispfb, u64 display, u64 bg) {
    u32 fbp = dispfb & 511, bw = dispfb >> 9 & 63;
    (void)pmode; (void)display; (void)bg;
    if (bw) show(target(fbp, bw, main_bw(bw) ? MAIN_H : 256, 1, (int)(dispfb >> 15 & 31)));
}
/* Il riquadro si ridisegna alla profondità 0 senza scrivere niente: passano solo i pixel dove non c'è nulla davanti al cielo. La GPU li conta. */
static void rec_probe(const GsState *s, u32 bp, u32 bw, u32 psm, u32 x, u32 y, u32 w, u32 h) {
    (void)bp; (void)bw; (void)psm;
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
const GsBackend rec_backend = { rec_draw, rec_written, NULL, rec_frame, rec_mesh, rec_hw, rec_probe };
