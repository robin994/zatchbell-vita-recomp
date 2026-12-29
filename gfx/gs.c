/* gs.c: GIF e registri del GS. Raccoglie i vertici in lotti con lo stesso stato e li
 * passa al backend; le immagini vanno nella memoria GS. */
#include "runtime.h"
#include "gfx.h"
#include <arm_neon.h>

volatile u32 g_probe;
int g_probe_log;
#ifdef __vita__
const GsBackend *g_backend;             /* lo sceglie pipe.c */
#else
const GsBackend *g_backend = &soft_backend;
#endif
u16 g_clut[512];                  /* memoria CLUT: 16 bit bassi a 0, alti a +256 */
u32 g_clut_ver;

static struct { u32 nloop, nreg, reg, flg, eop; u64 regs; u32 left; float q; } path[4];
static u64 R[128];                /* registri così come scritti */
static u32 prim;                  /* PRIM effettivo, con PRMODE */
static u64 rgbaq = 0x3f80000000000000ull;
static float cs, ct, cq = 1;
static u32 cuv;
static u8 cfog;
static GsVertex vq[3];
static u32 vn;
static GsState st;
static int st_dirty = 1;
enum { MAX_V = 6144 };
static GsVertex vb[MAX_V];
static u32 vbn;
/* Il percorso nativo: vertici unici già nel formato della GPU, più gli indici dei triangoli. */
enum { MAX_M = 4096 };
static PkVertex mv[MAX_M];
static u16 mi[MAX_M * 3];
static u32 mvn, min_, mlo = 255, mhi;
int g_mesh_slow;
static int hw_open;                     /* l'ultimo lotto è una striscia per la GPU e da allora lo stato non è cambiato */
static struct { u32 x, y, w, h, on; u32 acc, nacc; u8 rest[16]; u32 nrest; int whole; } trx;

static u32 ctx(void) { return prim >> 9 & 1; }
static u32 attr(void) { return (R[0x1a] & 1) ? (u32)R[0] : ((u32)R[0x1b] & ~7u) | ((u32)R[0] & 7); }
static void build(void) {
    static const u8 kinds[8] = { 0, 1, 1, 2, 2, 2, 3, 0 };
    u32 c = ctx();
    st.kind = kinds[prim & 7];
    st.iip = prim >> 3 & 1; st.tme = prim >> 4 & 1; st.fge = prim >> 5 & 1; st.abe = prim >> 6 & 1; st.aa1 = prim >> 7 & 1; st.fst = prim >> 8 & 1;
    st.pabe = R[0x49] & 1; st.colclamp = R[0x46] & 1; st.dthe = R[0x45] & 1; st.fba = R[0x4a + c] & 1;
    st.ta0 = (u8)R[0x3b]; st.aem = R[0x3b] >> 15 & 1; st.ta1 = (u8)(R[0x3b] >> 32);
    st.fogcol = R[0x3d] & 0xffffff;
    st.tex0 = R[0x06 + c]; st.tex1 = R[0x14 + c]; st.clamp = R[0x08 + c]; st.alpha = R[0x42 + c]; st.test = R[0x47 + c];
    st.frame = R[0x4c + c]; st.zbuf = R[0x4e + c]; st.scissor = R[0x40 + c]; st.miptbp1 = R[0x34 + c]; st.miptbp2 = R[0x36 + c];
    st_dirty = 0;
}
u32 g_gs_log;                     /* replay --log: stampa ogni lotto e trasferimento */
static void mesh_flush(void) {
    if (min_) { g_gfx.batches++; PART(0, 8, g_backend->mesh(&st, mv, mvn, mi, min_, mlo, mhi)); }
    mvn = min_ = mhi = 0; mlo = 255;
}
#ifdef __vita__
void gs_flush(void) { hw_open = 0; if (mvn) mesh_flush(); if (vbn) { g_gfx.batches++; PART(0, 7, g_backend->draw(&st, vb, vbn)); vbn = 0; } }
#else
void gs_flush(void) {
    hw_open = 0;
    if (mvn) mesh_flush();
    if (vbn && (g_gs_log & 1)) rt_log("lotto tipo %u n %u tme %u tex0 bp %x bw %u psm %u %ux%u cld %u cbp %x cpsm %u csm %u csa %u tfx %u tcc %u | clamp %llx tex1 %llx alpha %llx test %llx abe %u fb %llx z %llx", st.kind, vbn, st.tme,
        (u32)(st.tex0 & 0x3fff), (u32)(st.tex0 >> 14 & 63), (u32)(st.tex0 >> 20 & 63), 1u << (st.tex0 >> 26 & 15), 1u << (st.tex0 >> 30 & 15), (u32)(st.tex0 >> 61), (u32)(st.tex0 >> 37 & 0x3fff), (u32)(st.tex0 >> 51 & 15),
        (u32)(st.tex0 >> 55 & 1), (u32)(st.tex0 >> 56 & 31), (u32)(st.tex0 >> 35 & 3), (u32)(st.tex0 >> 34 & 1), (unsigned long long)st.clamp, (unsigned long long)st.tex1, (unsigned long long)st.alpha, (unsigned long long)st.test, st.abe, (unsigned long long)st.frame, (unsigned long long)st.zbuf);
    if (vbn && (g_gs_log & 4) && st.tme) { char p[300]; void soft_texture(const GsState *, const char *); snprintf(p, sizeof p, "%s/t%03u_%x_%u.ppm", getenv("TEXDIR"), g_gfx.batches, (u32)(st.tex0 & 0x3fff), (u32)(st.tex0 >> 20 & 63)); soft_texture(&st, p); }
    if (vbn && (g_gs_log & 16)) for (u32 k = 0; k < vbn && k < 12; k++) rt_log("  %u v%u x %.2f y %.2f z %x rgba %u %u %u %u uv %.2f %.2f st %g %g q %g", g_gfx.batches, k, vb[k].x / 16.0, vb[k].y / 16.0, vb[k].z, vb[k].rgba[0], vb[k].rgba[1], vb[k].rgba[2], vb[k].rgba[3], vb[k].u / 16.0, vb[k].v / 16.0, vb[k].s, vb[k].t, vb[k].q);
    if (vbn) { g_gfx.batches++; g_backend->draw(&st, vb, vbn); vbn = 0;
        if ((g_gs_log & 8) && (g_gfx.batches >= 38 && g_gfx.batches < 54)) { char p[300]; snprintf(p, sizeof p, "%s/b%03u.ppm", getenv("TEXDIR"), g_gfx.batches);
            soft_dump(p, (st.frame & 511) | (st.frame >> 16 & 63) << 9 | (st.frame >> 24 & 31) << 15, 2559ull << 32 | 3ull << 23 | 255ull << 44); }
    }
}
#endif
static void emit(int n) {
    if (st_dirty) build();
    if (mvn) mesh_flush();
    hw_open = 0;
    if (vbn + (u32)n > MAX_V) gs_flush();
    memcpy(&vb[vbn], vq, sizeof *vq * (size_t)n);
    if (!st.iip) for (int k = 0; k < n - 1; k++) memcpy(vb[vbn + (u32)k].rgba, vq[n - 1].rgba, 4);
    vbn += (u32)n;
    g_gfx.prims++;
}
static void vertex_(u32 x, u32 y, u32 z, int draw);
static void vertex(u32 x, u32 y, u32 z, int draw) { PART(0, 19, vertex_(x, y, z, draw)); }
static void vertex_(u32 x, u32 y, u32 z, int draw) {
    GsVertex v;
    u64 off = R[0x18 + ctx()];
    static const u8 need[8] = { 1, 2, 2, 3, 3, 3, 2, 9 };
    u32 p = prim & 7;
    /* OFY alterna 1920,0 e 1920,5: è il mezzo rigo dell'interlacciato, e a immagine intera fa tremare tutto */
    v.x = (s32)x - (s32)(off & 0xffff); v.y = (s32)y - (s32)(off >> 32 & 0xfff0); v.z = z;
    memcpy(v.rgba, &rgbaq, 4);
    v.s = cs; v.t = ct; v.q = cq; v.u = cuv & 0x3fff; v.v = cuv >> 16 & 0x3fff; v.fog = cfog;
    if (p == 7) return;
    g_gfx.slow++;
    vq[vn++] = v;
    if (vn < need[p]) return;
    if (draw) emit((int)need[p]);
    switch (p) {
    case 2: vq[0] = vq[1]; vn = 1; break;
    case 4: vq[0] = vq[1]; vq[1] = vq[2]; vn = 2; break;
    case 5: vq[1] = vq[2]; vn = 2; break;
    default: vn = 0;
    }
}
/* Tavolozze già lette: valgono finché nessuno scrive nei loro blocchi. Ogni contenuto ha un numero (gen) e ogni sedicesimo di
 * g_clut ricorda da quale viene: ricaricare la stessa, che il gioco fa di continuo, costa un confronto. */
enum { CLUTS = 128 };
static struct { u32 key, ver, gen; u32 v[256]; } cluts[CLUTS];
static u32 clut_gen, clut_tag[32];
/* Quelle da 256 colori arrivate come immagini intere si riconoscono dall'impronta: ognuna si decifra una volta e tiene il suo numero, anche se cambia posto. */
enum { SEEN = 512 };
static struct { u64 hash; u32 gen; u32 v[256]; } seen[SEEN];
static u32 clut_part(u32 gen, u32 group, u32 half) { return gen << 6 | group << 1 | half; }
/* Una tavolozza intera appena caricata si copia solo se qualcuno la legge davvero: di solito basta il suo numero. */
static const u32 *late; static u32 late_gen;
void gs_clut_settle(void) {
    if (!late) return;
    for (u32 g = 0; g < 16; g++) { clut_tag[g] = clut_part(late_gen, g, 0); clut_tag[g + 16] = clut_part(late_gen, g, 1); }
    for (u32 k = 0; k < 256; k += 8) { uint16x8x2_t x = vld2q_u16((const u16 *)(const void *)(late + k)); vst1q_u16(g_clut + k, x.val[0]); vst1q_u16(g_clut + 256 + k, x.val[1]); }
    late = NULL;
}
static int clut_there(u32 gen, u32 csa, u32 wide, u32 groups) {
    for (u32 g = 0; g < groups; g++) {
        u32 s = (csa + g) & (wide ? 15 : 31);
        if (clut_tag[s] != clut_part(gen, g, 0) || (wide && clut_tag[s + 16] != clut_part(gen, g, 1))) return 0;
    }
    return 1;
}
/* Il numero del contenuto letto da una texture, 0 se è un misto. */
u32 gs_clut_id(u32 csa, int wide, int four) {
    if (late && !csa && wide && !four) return late_gen;
    gs_clut_settle();
    u32 gen = clut_tag[csa & (wide ? 15 : 31)] >> 6;
    return gen && clut_there(gen, csa, (u32)wide, four ? 1 : 16) ? gen : 0;
}
static void clut_load(u64 t) {
    u32 cbp = t >> 37 & 0x3fff, cpsm = t >> 51 & 15, csm = t >> 55 & 1, csa = t >> 56 & 31, cld = t >> 61 & 7, psm = t >> 20 & 63;
    static u32 cbp0, cbp1;
    int four = psm == T4 || psm == T4HL || psm == T4HH, n = four ? 16 : 256;
    if (psm != T8 && psm != T8H && !four) return;
    if (cld == 0 || cld > 5) return;
    if (cld == 2) cbp0 = cbp;
    if (cld == 3) cbp1 = cbp;
    if (cld == 4) { if (cbp0 == cbp) return; cbp0 = cbp; }
    if (cld == 5) { if (cbp1 == cbp) return; cbp1 = cbp; }
    if (!csm && (cpsm == CT32 || cpsm == CT16 || cpsm == CT16S)) {       /* il gioco ricarica la stessa tavolozza di continuo: se non cambia, il lotto resta aperto */
        u32 m = cpsm <= 1 ? 255 : 511, diff = 0, key = cbp | cpsm << 14 | (u32)four << 18 | 1u << 19, e = (cbp ^ cbp >> 5 ^ cpsm << 3 ^ (u32)four << 2) % CLUTS, newest = 0;
        for (u32 b = 0; b < (four ? 1u : 4u); b++) { u32 v = g_block_ver[(cbp + b) & (GS_MEM / 256 - 1)]; if (v > newest) newest = v; }
        u32 *t_ = cluts[e].v;
        const GsImage *im = !four && !cpsm ? gsmem_pending_clut(cbp) : NULL;
        if (im) {
            u32 at = (u32)(im->hash ^ im->hash >> 32) % SEEN;
            if (seen[at].hash != im->hash || !seen[at].gen) {
                if (late == seen[at].v) gs_clut_settle();
                const u32 *p = (const u32 *)(const void *)im->data;
                for (u32 k = 0; k < 256; k++) seen[at].v[k] = p[(k & ~0x18u) | (k & 8) << 1 | (k >> 1 & 8)];      /* gruppi da 8 intrecciati */
                seen[at].hash = im->hash; seen[at].gen = ++clut_gen;
            }
            u32 gen = seen[at].gen;
            if (csa == 0) {
                if (late ? late_gen == gen : clut_there(gen, 0, 1, 16)) return;
                gs_flush();
                late = seen[at].v; late_gen = gen;
                g_clut_ver++;
                return;
            }
        }
        if (cluts[e].key != key || newest > cluts[e].ver) {
            u32 now[256];
            gsmem_clut(cbp, (int)cpsm, four, now);
            if (cluts[e].key != key || memcmp(now, t_, (size_t)n * 4)) { memcpy(t_, now, (size_t)n * 4); cluts[e].gen = ++clut_gen; }
            cluts[e].key = key;
            cluts[e].ver = trx.on ? g_vram_ver - 1 : g_vram_ver;            /* a trasferimento aperto altri dati arrivano con lo stesso numero */
        }
        u32 gen = cluts[e].gen, wide = cpsm <= 1, groups = (u32)n / 16;
        gs_clut_settle();
        if (clut_there(gen, csa, wide, groups)) return;
        for (int k = 0; k < n; k++) { u32 i = (csa * 16 + (u32)k) & m; diff |= g_clut[i] ^ (t_[k] & 0xffff); if (cpsm <= 1) diff |= g_clut[i + 256] ^ t_[k] >> 16; }
        if (diff) gs_flush();
        for (u32 g = 0; g < groups; g++) { u32 s = (csa + g) & (wide ? 15 : 31); clut_tag[s] = clut_part(gen, g, 0); if (wide) clut_tag[s + 16] = clut_part(gen, g, 1); }
        if (!diff) return;
        for (int k = 0; k < n; k++) { u32 i = (csa * 16 + (u32)k) & m; g_clut[i] = (u16)t_[k]; if (cpsm <= 1) g_clut[i + 256] = (u16)(t_[k] >> 16); }
        g_clut_ver++;
        return;
    }
    gs_flush();
    gs_clut_settle();
    memset(clut_tag, 0, sizeof clut_tag);
    u32 tc = (u32)R[0x1c], cbw = tc & 63, cou = (tc >> 6 & 63) * 16, cov = tc >> 12 & 1023;
    for (int k = 0; k < n; k++) {
        int x, y;
        u32 v;
        if (csm) { x = (int)cou + k; y = (int)cov; v = gsmem_read(cbp, cbw, (int)cpsm, x, y); }
        else {
            if (four) { x = k & 7; y = k >> 3; }
            else { x = (k & 7) | (k >> 1 & 8); y = (k >> 4 & 14) | (k >> 3 & 1); }     /* CSM1: 16 per riga, gruppi da 8 intrecciati */
            v = gsmem_read(cbp, 1, (int)cpsm, x, y);
        }
        u32 i = (csa * 16 + (u32)k) & (cpsm <= 1 ? 255 : 511);
        g_clut[i] = (u16)v;
        if (cpsm <= 1) g_clut[i + 256] = (u16)(v >> 16);
    }
    g_clut_ver++;
}
static void stage_out(void);
static void trx_start(void) {
    stage_out();
    u32 dir = R[0x53] & 3;
    trx.on = 0;
    if (dir == 3) return;
    gs_flush();
    u64 b = R[0x50];
    if (g_gs_log & 2) rt_log("trasf dir %u bp %x bw %u psm %u a %u,%u %ux%u", dir, (u32)(b >> 32 & 0x3fff), (u32)(b >> 48 & 63), (u32)(b >> 56 & 63), (u32)(R[0x51] >> 32 & 0x7ff), (u32)(R[0x51] >> 48 & 0x7ff), (u32)(R[0x52] & 0xfff), (u32)(R[0x52] >> 32 & 0xfff));
    u32 sx = R[0x51] & 0x7ff, sy = R[0x51] >> 16 & 0x7ff, dx = R[0x51] >> 32 & 0x7ff, dy = R[0x51] >> 48 & 0x7ff;
    trx.w = R[0x52] & 0xfff; trx.h = R[0x52] >> 32 & 0xfff; trx.x = trx.y = trx.nrest = 0;
    if (dir == 0) { trx.on = trx.w && trx.h; g_vram_ver++; g_gfx.uploads++; return; }
    if (dir == 1) {                                        /* il riflesso del sole guarda se è coperto; le altre letture non hanno chi le usi */
        u32 psm = (u32)(b >> 24 & 63); static int k;
        if ((psm >> 4) == 3 && g_backend->probe) g_backend->probe(&st, (u32)(b & 0x3fff), (u32)(b >> 16 & 63), psm, sx, sy, trx.w, trx.h);
        else if (!k++) rt_log("GS: lettura dalla memoria grafica non gestita (formato %x)", psm);
        return;
    }
    if (g_backend->vram_read) g_backend->vram_read(&st);
    g_vram_ver++;
    int spsm = b >> 24 & 63, dpsm = b >> 56 & 63, d = (int)(R[0x51] >> 59 & 3);
    for (u32 y = 0; y < trx.h; y++) for (u32 x = 0; x < trx.w; x++) {
        u32 yy = d & 1 ? trx.h - 1 - y : y, xx = d & 2 ? trx.w - 1 - x : x;
        gsmem_write(b >> 32 & 0x3fff, b >> 48 & 63, dpsm, (int)(dx + xx), (int)(dy + yy), gsmem_read(b & 0x3fff, b >> 16 & 63, spsm, (int)(sx + xx), (int)(sy + yy)));
    }
    if (g_backend->vram_write) g_backend->vram_write(0, GS_MEM / 256 - 1);
}
int g_upload_slow;
/* Un'immagine può arrivare in più parti (il gioco o l'anello la spezzano): si ricompone, perché solo intera può restare in attesa invece
 * di essere scritta blocco per blocco e riletta. */
static u8 stage[1 << 20];
static u32 staged;
static void trx_data(const u8 *d, u32 n);
static void stage_out(void) { u32 n = staged; staged = 0; if (n) { trx.whole = 1; trx_data(stage, n); trx.whole = 0; } }
static struct Blob *trx_known;               /* contenuto già riconosciuto dal core dei vertici */
static int image_taken(u32 bp, u32 bw, int psm, const u8 *d, struct Blob *b) { int r; PART(0, 16, r = gsmem_image(bp, bw, psm, trx.w, trx.h, d, b)); return r; }
static void trx_data(const u8 *d, u32 n) {
    if (!trx.on) return;
    if (!trx.whole && !(trx.x | trx.y | trx.nrest)) {
        u32 total = trx.w * trx.h * (u32)gsmem_bpp(R[0x50] >> 56 & 63) / 8;
        if (staged || (n < total && total <= sizeof stage && total >= 1024)) {
            u32 k = total - staged < n ? total - staged : n;
            memcpy(stage + staged, d, k); staged += k;
            if (staged == total) stage_out();
            return;                                                     /* quello che avanza oltre l'immagine non conta */
        }
    }
    u64 b = R[0x50];
    u32 dx = R[0x51] >> 32 & 0x7ff, dy = R[0x51] >> 48 & 0x7ff, bp = b >> 32 & 0x3fff, bw = b >> 48 & 63;
    int psm = b >> 56 & 63, bpp = gsmem_bpp(psm);
    g_gfx.upload_bytes += n;
    if (!(trx.x | trx.y | trx.nrest | dx | dy) && n >= trx.w * trx.h * (u32)bpp / 8 && image_taken(bp, bw, psm, d, trx_known && n == trx.w * trx.h * (u32)bpp / 8 ? trx_known : NULL)) { trx.on = 0; goto done; }
    if (!g_upload_slow && (bpp == 8 || bpp == 4 || bpp == 32 || bpp == 16)) {
        u32 per = 32 / (u32)bpp;                /* pixel ogni 4 byte */
        while (n >= 4 && !(bpp == 4 && ((trx.w | trx.x | dx) & 1))) {
            u32 k = trx.w - trx.x, have = n / 4 * per;
            if (k > have) k = have;
            gsmem_write_row(bp, bw, psm, (int)(dx + trx.x), (int)(dy + trx.y), d, k);
            d += k * (u32)bpp / 8; n -= k * (u32)bpp / 8;
            trx.x += k;
            if (trx.x == trx.w) { trx.x = 0; if (++trx.y == trx.h) { trx.on = 0; goto done; } }
        }
    }
#define PUT(v) do { gsmem_write(bp, bw, psm, (int)(dx + trx.x), (int)(dy + trx.y), (v)); if (++trx.x == trx.w) { trx.x = 0; if (++trx.y == trx.h) { trx.on = 0; goto done; } } } while (0)
    if (bpp == 24) {
        while (!g_upload_slow && !trx.nrest && n >= 3) {
            u32 k = trx.w - trx.x;
            if (k > n / 3) k = n / 3;
            gsmem_write_row(bp, bw, psm, (int)(dx + trx.x), (int)(dy + trx.y), d, k);
            d += k * 3; n -= k * 3; trx.x += k;
            if (trx.x == trx.w) { trx.x = 0; if (++trx.y == trx.h) { trx.on = 0; goto done; } }
        }
        while (n) {
            trx.rest[trx.nrest++] = *d++; n--;
            if (trx.nrest == 3) { trx.nrest = 0; PUT((u32)trx.rest[0] | (u32)trx.rest[1] << 8 | (u32)trx.rest[2] << 16); }
        }
    } else if (bpp == 32) for (; n >= 4; n -= 4, d += 4) { u32 v; memcpy(&v, d, 4); PUT(v); }
    else if (bpp == 16) for (; n >= 2; n -= 2, d += 2) { u16 v; memcpy(&v, d, 2); PUT(v); }
    else if (bpp == 8) for (; n; n--, d++) PUT(*d);
    else for (; n; n--, d++) { PUT(*d & 15u); PUT(*d >> 4); }
    return;
done:
    if (g_backend->vram_write) {                    /* pagine toccate, per eccesso */
        u32 ph = bpp == 4 ? 128 : bpp >= 24 || psm == T8H || psm == T4HL || psm == T4HH ? 32 : 64, row = ph == 32 || bpp == 16 ? bw : (bw + 1) / 2;
        g_backend->vram_write(bp, bp + ((dy + trx.h + ph - 1) / ph) * (row ? row : 1) * 32 + 31);
    }
}
void (*g_gs_event)(u32 reg, u64 v);
static void reg_set(u32 r, u64 v);
static void reg_write(u32 r, u64 v) {
    if (r == 0x54) { trx_data((const u8 *)&v, 8); return; }
    if (r > 0x62) return;
    PART(0, 17, reg_set(r, v));
}
static void reg_set(u32 r, u64 v) {
    switch (r) {
    case 0x00: {
        R[0] = v; vn = 0;
        u32 n = attr();
        static const u8 kinds[8] = { 0, 1, 1, 2, 2, 2, 3, 0 };
        if (((n ^ prim) & ~7u) || kinds[n & 7] != kinds[prim & 7]) { gs_flush(); st_dirty = 1; }
        prim = n;
        return; }
    case 0x01: rgbaq = v; cq = I2F((u32)(v >> 32)); return;
    case 0x02: cs = I2F((u32)v); ct = I2F((u32)(v >> 32)); return;
    case 0x03: cuv = (u32)v; return;
    case 0x04: case 0x0c: cfog = (u8)(v >> 56); vertex(v & 0xffff, v >> 16 & 0xffff, v >> 32 & 0xffffff, r == 4); return;
    case 0x05: case 0x0d: vertex(v & 0xffff, v >> 16 & 0xffff, (u32)(v >> 32), r == 5); return;
    case 0x0a: cfog = (u8)(v >> 56); return;
    case 0x16: case 0x17: {                                      /* TEX2: solo formato e CLUT */
        const u64 m = 0x3full << 20 | ~0ull << 37;
        r -= 0x10; v = (R[r] & ~m) | (v & m); }
        /* fallthrough */
    case 0x06: case 0x07:
        if (R[r] != v) { gs_flush(); R[r] = v; st_dirty = 1; }
        PART(0, 5, clut_load(v));
        return;
    case 0x53: R[r] = v; PART(0, 6, trx_start()); return;
    case 0x18: case 0x19: R[r] = v; return;                      /* l'offset è già nei vertici */
    case 0x0f: return;                                           /* NOP */
    case 0x3f: return;                                           /* svuota la cache delle texture: chi cambia la memoria chiude già il lotto */
    case 0x50: case 0x51: case 0x52: case 0x1c: R[r] = v; return;
    case 0x60: case 0x61: case 0x62: if (g_gs_event) g_gs_event(r, v); return;
    }
    if (R[r] == v) return;
    gs_flush();
    R[r] = v;
    st_dirty = 1;
    if (r == 0x1a || r == 0x1b) prim = attr();
}
static void packed(u32 p, u32 r, const u8 *d) {
    u32 w[4];
    u64 v;
    memcpy(w, d, 16);
    memcpy(&v, d, 8);
    switch (r) {
    case 0: reg_write(0, w[0] & 0x7ff); break;
    case 1: rgbaq = (w[0] & 255) | (w[1] & 255) << 8 | (w[2] & 255) << 16 | (u64)(w[3] & 255) << 24; cq = path[p].q; break;
    case 2: cs = I2F(w[0]); ct = I2F(w[1]); path[p].q = I2F(w[2]); break;
    case 3: cuv = (w[0] & 0x3fff) | (w[1] & 0x3fff) << 16; break;
    case 4: case 12: cfog = (u8)(w[3] >> 4); vertex(w[0] & 0xffff, w[1] & 0xffff, w[2] >> 4 & 0xffffff, r == 4 && !(w[3] >> 15 & 1)); break;
    case 5: case 13: vertex(w[0] & 0xffff, w[1] & 0xffff, w[2], r == 5 && !(w[3] >> 15 & 1)); break;
    case 10: cfog = (u8)(w[3] >> 4); break;
    case 14: reg_write(w[2] & 255, v); break;
    case 15: break;
    default: reg_write(r, v);
    }
}
/* ---- percorso nativo per ST, RGBAQ, XYZF2: 19 vertici su 20 del gioco ---- */
static void raw(GsVertex *v, const u8 *d) {              /* lo stesso vertice nel formato lento, per chi continua la striscia */
    u32 w[12];
    u64 off = R[0x18 + ctx()];
    memcpy(w, d, 48);
    v->x = (s32)(w[8] & 0xffff) - (s32)(off & 0xffff); v->y = (s32)(w[9] & 0xffff) - (s32)(off >> 32 & 0xfff0); v->z = w[10] >> 4 & 0xffffff;
    for (int k = 0; k < 4; k++) v->rgba[k] = (u8)w[4 + k];
    v->s = I2F(w[0]); v->t = I2F(w[1]); v->q = I2F(w[2]); v->u = cuv & 0x3fff; v->v = cuv >> 16 & 0x3fff; v->fog = (u8)(w[11] >> 4);
}
static inline float32x4_t inverse(float32x4_t q) {
#ifdef __aarch64__
    return vdivq_f32(vdupq_n_f32(1), q);
#else
    float32x4_t r = vrecpeq_f32(q);                      /* w moltiplica posizione e texture: il suo ultimo bit si elide */
    r = vmulq_f32(r, vrecpsq_f32(q, r));
    return vmulq_f32(r, vrecpsq_f32(q, r));
#endif
}
static void mesh_vertices(PkVertex *o, const u8 *d, u32 n, int tme, int fge, uint8x8_t *lo, uint8x8_t *hi) {
    u64 off = R[0x18 + ctx()];
    const int32x4_t org = { (s32)(off & 0xffff), (s32)(off >> 32 & 0xfff0), 0, 0 }, sh = { 0, 0, -4, 0 };
    const uint32x4_t m = { 0xffff, 0xffff, 0xffffff, 0 }, top = { 0xffff, 0xffff, Z_MAX, 0 };
    const float32x4_t k = { 1 / 16.0f, 1 / 16.0f, 1 / (Z_MAX + 1.0f), 0 }, one = vdupq_n_f32(1);
    for (u32 i = 0; i < n; i += 4) {
        float32x4_t st[4], w = one;
        uint32x4_t col[4], pos[4];
        u32 c = n - i < 4 ? n - i : 4;
        __builtin_prefetch(d + 256);
        for (u32 j = 0; j < 4; j++) {
            const u8 *e = d + 48 * (j < c ? j : c - 1);
            st[j] = vreinterpretq_f32_u8(vld1q_u8(e)); col[j] = vreinterpretq_u32_u8(vld1q_u8(e + 16)); pos[j] = vreinterpretq_u32_u8(vld1q_u8(e + 32));
        }
        if (tme) {
            float32x4_t q = vcombine_f32(vtrn_f32(vget_high_f32(st[0]), vget_high_f32(st[1])).val[0], vtrn_f32(vget_high_f32(st[2]), vget_high_f32(st[3])).val[0]);
            w = vbslq_f32(vceqq_f32(q, vdupq_n_f32(0)), one, inverse(q));       /* Zatch ha S, T e Q negativi: conta il rapporto, e w resta positiva */
        }
        uint8x8_t c01 = vmovn_u16(vcombine_u16(vmovn_u32(col[0]), vmovn_u32(col[1]))), c23 = vmovn_u16(vcombine_u16(vmovn_u32(col[2]), vmovn_u32(col[3])));
        *lo = vmin_u8(*lo, vmin_u8(c01, c23)); *hi = vmax_u8(*hi, vmax_u8(c01, c23));
        const float32x2_t wl[4] = { vdup_lane_f32(vget_low_f32(w), 0), vdup_lane_f32(vget_low_f32(w), 1), vdup_lane_f32(vget_high_f32(w), 0), vdup_lane_f32(vget_high_f32(w), 1) };
        const float32x4_t wp = vabsq_f32(w);
        const float32x2_t wa[4] = { vdup_lane_f32(vget_low_f32(wp), 0), vdup_lane_f32(vget_low_f32(wp), 1), vdup_lane_f32(vget_high_f32(wp), 0), vdup_lane_f32(vget_high_f32(wp), 1) };
        const uint32x2_t cc[4] = { vreinterpret_u32_u8(c01), vdup_lane_u32(vreinterpret_u32_u8(c01), 1), vreinterpret_u32_u8(c23), vdup_lane_u32(vreinterpret_u32_u8(c23), 1) };
        for (u32 j = 0; j < c; j++) {
            float32x4_t p = vmulq_f32(vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vminq_u32(vandq_u32(vshlq_u32(pos[j], sh), m), top)), org)), k);
            p = vcombine_f32(vget_low_f32(p), vset_lane_f32(0, vtrn_f32(vget_high_f32(p), wa[j]).val[0], 1));
            p = vcombine_f32(vget_low_f32(p), vtrn_f32(vget_high_f32(p), wa[j]).val[0]);
            vst1q_f32(&o->x, p);
            vst1_f32(&o->u, vmul_f32(vget_low_f32(st[j]), wl[j]));
            o->f = fge ? (float)(d[48 * j + 44] >> 4 | (d[48 * j + 45] & 15) << 4) * (1 / 255.0f) : 1;
            memcpy(o->c, &(u32){ vget_lane_u32(cc[j], 0) }, 4);
            o++;
        }
        d += 192;
    }
}
/* Ritorna i giri del tag consumati, 0 se tocca al percorso lento. */
static u32 mesh(u32 p, const u8 *d, u32 loops) {
    u32 kind = prim & 7, n = loops, k;
    if (vn || !(prim & 8) || (prim & 0x100) || kind < 3 || kind > 5 || n < 3 || n > 1024 || !g_backend->mesh || g_mesh_slow) return 0;
    if (kind == 3) n -= n % 3;
    if (st_dirty) build();
    if (vbn || mvn + n > MAX_M) gs_flush();
    hw_open = 0;
    uint8x8_t lo = vdup_n_u8(255), hi = vdup_n_u8(0);
    u16 *o = mi + min_;
    u32 b = mvn;
    mesh_vertices(mv + mvn, d, n, st.tme, st.fge, &lo, &hi);
#define ADC(i) (d[48 * (i) + 45] & 0x80)                 /* bit 111 della terza quadword: il vertice non disegna */
    if (kind == 4) for (k = 2; k < n; k++) { o[0] = (u16)(b + k - 2); o[1] = (u16)(b + k - 1); o[2] = (u16)(b + k); o += ADC(k) ? 0 : 3; }
    else if (kind == 5) for (k = 2; k < n; k++) { o[0] = (u16)b; o[1] = (u16)(b + k - 1); o[2] = (u16)(b + k); o += ADC(k) ? 0 : 3; }
    else for (k = 2; k < n; k += 3) { o[0] = (u16)(b + k - 2); o[1] = (u16)(b + k - 1); o[2] = (u16)(b + k); o += ADC(k) ? 0 : 3; }
#undef ADC
    u32 made = (u32)(o - mi) - min_;
    const u8 *e = d + 48 * (n - 1);
    if (made) {
        u8 l[8], h[8];
        vst1_u8(l, lo); vst1_u8(h, hi);
        l[3] = l[3] < l[7] ? l[3] : l[7]; h[3] = h[3] > h[7] ? h[3] : h[7];
        if (l[3] < mlo) mlo = l[3];
        if (h[3] > mhi) mhi = h[3];
        min_ += made; mvn += n;
        g_gfx.prims += made / 3;
    }
    if (kind != 3) { raw(&vq[0], kind == 5 ? d : e - 48); raw(&vq[1], e); vn = 2; }
    { GsVertex v; raw(&v, e); u32 c; memcpy(&c, v.rgba, 4); rgbaq = c; cs = v.s; ct = v.t; cq = path[p].q = v.q; cfog = v.fog; }
    g_gfx.fast += n;
    return n;
}
static int tile_owed;                                         /* gif_tile: l'ultima tessera manca dalla memoria grafica */
/* I lotti pronti di vu_zatch.c: gli stessi passi di mesh(), ma i vertici si copiano soltanto, tolto il centro. */
static void ready_loose(GsVertex *v, const PkVertex *p, u64 off) {
    const float q = p->w ? 1 / p->w : 1;
    v->x = (s32)(p->x * 16) - (s32)(off & 0xffff); v->y = (s32)(p->y * 16) - (s32)(off >> 32 & 0xfff0); v->z = (u32)(p->z * (Z_MAX + 1.0f));
    memcpy(v->rgba, p->c, 4);
    v->s = p->u * q; v->t = p->v * q; v->q = q; v->u = cuv & 0x3fff; v->v = cuv >> 16 & 0x3fff; v->fog = (u8)(p->f * 255 + 0.5f);
}
static void ready_one(const ReadyMesh *m, const PkVertex *v) {
    const u32 n = m->n;
    reg_write(0, m->prim);
    const u64 off = R[0x18 + ctx()];
    if ((prim & 0x10f) != 0xc || !g_backend->mesh || g_mesh_slow) {      /* gli attributi veri sono in PRMODE, o si prova il percorso lento */
        for (u32 k = 0; k < n; k++) {
            GsVertex g; ready_loose(&g, &v[k], 0);
            u32 c; memcpy(&c, g.rgba, 4); rgbaq = c; cs = g.s; ct = g.t; cq = g.q; cfog = g.fog;
            vertex((u32)g.x, (u32)g.y, g.z, !(m->skip >> k & 1));
        }
        return;
    }
    if (st_dirty) build();
    if (vbn || mvn + n > MAX_M) gs_flush();
    hw_open = 0;
    u16 *o = mi + min_; const u16 b = (u16)mvn;
    for (u32 k = 2; k < n; k++) { o[0] = (u16)(b + k - 2); o[1] = (u16)(b + k - 1); o[2] = (u16)(b + k); o += m->skip >> k & 1 ? 0 : 3; }
    const u32 made = (u32)(o - mi) - min_;
    if (made) {
        const float32x4_t org = { (float)(off & 0xffff) / 16, (float)(off >> 32 & 0xfff0) / 16, 0, 0 };
        const u8 *s = (const u8 *)v; PkVertex *t = mv + mvn;
        if (st.tme && st.fge) for (u32 k = 0; k < n; k++, s += 32, t++) {
            const float32x4_t p = vreinterpretq_f32_u8(vld1q_u8(s)), q = vreinterpretq_f32_u8(vld1q_u8(s + 16));
            vst1q_f32(&t->x, vsubq_f32(p, org)); vst1q_f32(&t->u, q);
        } else for (u32 k = 0; k < n; k++) { t[k] = v[k]; t[k].x -= vgetq_lane_f32(org, 0); t[k].y -= vgetq_lane_f32(org, 1); if (!st.tme) t[k].w = 1; if (!st.fge) t[k].f = 1; }
        if (m->lo < mlo) mlo = m->lo;
        if (m->hi > mhi) mhi = m->hi;
        min_ += made; mvn += n;
        g_gfx.prims += made / 3;
    }
    ready_loose(&vq[0], &v[n - 2], off); ready_loose(&vq[1], &v[n - 1], off); vn = 2;      /* per chi continua la striscia */
    { u32 c; memcpy(&c, vq[1].rgba, 4); rgbaq = c; cs = vq[1].s; ct = vq[1].t; cq = path[1].q = vq[1].q; cfog = vq[1].fog; }
    g_gfx.fast += n;
}
void gif_ready(const u8 *d, u32 n) {
    if (UNLIKELY(tile_owed)) gs_tile_out();
    path[1].nloop = 0;
    for (u32 at = 0; at < n;) { ReadyMesh m; memcpy(&m, d + at, sizeof m); ready_one(&m, (const PkVertex *)(const void *)(d + at + sizeof m)); at += (u32)sizeof m + m.n * (u32)sizeof(PkVertex); }
}
HwPalette g_palette; float g_move[8];
void gif_hw(const u8 *d) {
    if (UNLIKELY(tile_owed)) gs_tile_out();
    static HwParams par;
    static u64 off0;
    HwMesh m;
    memcpy(&m, d, sizeof m); d += sizeof m;
    int fresh = (m.what & HW_PARAMS) != 0;
    if (fresh) { memcpy(&par, d, sizeof par); d += sizeof par; }
    g_palette.nfresh = 0;
    if (m.what & HW_BONES) {                                             /* quante, se comincia una tavolozza nuova; poi per ognuna il posto e le righe */
        u32 h[4]; memcpy(h, d, 16); d += 16;
        if (h[1]) { g_palette.ver++; g_palette.n = 0; }
        for (u32 k = 0; k < h[0]; k++, d += 64) { const u32 b = d[0]; memcpy(g_palette.m[b], d + 16, 48); g_palette.fresh[g_palette.nfresh++] = (u8)b; if (b >= g_palette.n) g_palette.n = b + 1; }
    }
    if (m.what & HW_MOVE) { memcpy(g_move, d, sizeof g_move); d += sizeof g_move; }
    reg_write(0, m.prim);
    if ((prim & 0x108) != 8) { static int said; if (!said++) rt_log("GS: striscia per la GPU con PRIM %x: solo sfumate e con ST", prim); }      /* gli attributi veri sono in PRMODE: la VU non li sa */
    if (st_dirty) build();
    u64 off = R[0x18 + ctx()];
    if (off != off0 || fresh) { off0 = off; fresh = 1; par.u[8][3] = (float)(off & 0xffff); par.u[9][3] = (float)(off >> 32 & 0xfff0); }
    if (mvn || vbn) gs_flush();
    g_backend->hw(&st, &m, &par, (const HwRun *)(const void *)d, hw_open);
    hw_open = 1;
    g_gfx.batches++; g_gfx.fast += m.n;
}
/* Coppie indirizzo e dato: metà delle parole che arrivano, un terzo ripete il valore di prima. */
static void pairs(const u8 *d, u32 n) {
    enum { FIRST = 1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7 | 1u << 0xa | 1u << 0xc | 1u << 0xd | 1u << 0x16 | 1u << 0x17 | 1u << 0x18 | 1u << 0x19 | 1u << 0x1c };
    static const u32 special[3] = { FIRST, 1u << 31, ~0xffffu };              /* quelli che non sono semplice stato */
    for (; n; n--, d += 16) {
        u32 r = d[8]; u64 v;
        __builtin_prefetch(d + 160);
        memcpy(&v, d, 8);
        if (r < 0x60 && !(special[r >> 5] >> (r & 31) & 1)) {
            if (R[r] == v) continue;
            gs_flush();
            R[r] = v; st_dirty = 1;
            if (r == 0x1a || r == 0x1b) prim = attr();
        } else reg_write(r, v);
    }
}
/* Un quadretto (particelle, riflessi): colore, poi quattro volte ST e XYZ2 in una striscia. 0 se tocca al percorso lento. */
static int quad(u32 p, const u8 *d, int list) {
    if (vn || (prim & 0x11f) != 0x1c || !g_backend->mesh || g_mesh_slow) return 0;
    u32 xy[4], z[4], a = 0;
    float s[4], t[4], q = path[p].q;
    if (list) {
        u64 v; memcpy(&v, d, 8);
        rgbaq = v; q = I2F((u32)(v >> 32));
        for (int k = 0; k < 4; k++) { u32 w[4]; memcpy(w, d + 8 + 16 * k, 16); s[k] = I2F(w[0]); t[k] = I2F(w[1]); xy[k] = w[2]; z[k] = w[3]; }
    } else {
        u32 w[8]; memcpy(w, d, 16);
        rgbaq = (w[0] & 255) | (w[1] & 255) << 8 | (w[2] & 255) << 16 | (u64)(w[3] & 255) << 24;
        for (int k = 0; k < 4; k++) { memcpy(w, d + 16 + 32 * k, 32); s[k] = I2F(w[0]); t[k] = I2F(w[1]); path[p].q = I2F(w[2]); xy[k] = (w[4] & 0xffff) | w[5] << 16; z[k] = w[6]; a |= (w[7] >> 15 & 1) << k; }
    }
    cq = q; cs = s[3]; ct = t[3];
    if (st_dirty) build();
    if (vbn || mvn + 4 > MAX_M) gs_flush();
    hw_open = 0;
    u64 off = R[0x18 + ctx()];
    s32 ox = (s32)(off & 0xffff), oy = (s32)(off >> 32 & 0xfff0);
    const float w = st.tme && q != 0 ? 1.0f / q : 1.0f;
    for (int k = 0; k < 4; k++) {
        PkVertex *o = &mv[mvn + (u32)k];
        o->x = (float)((s32)(xy[k] & 0xffff) - ox) * (1 / 16.0f); o->y = (float)((s32)(xy[k] >> 16) - oy) * (1 / 16.0f);
        o->z = (float)(z[k] > Z_MAX ? Z_MAX : z[k]) * (1 / (Z_MAX + 1.0f)); o->w = fabsf(w); o->u = s[k] * w; o->v = t[k] * w; o->f = (float)cfog * (1 / 255.0f);
        memcpy(o->c, &rgbaq, 4);
    }
    u32 al = (u32)(rgbaq >> 24 & 255);
    for (u32 k = 2; k < 4; k++) if (!(a >> k & 1)) { u16 *o = mi + min_; o[0] = (u16)(mvn + k - 2); o[1] = (u16)(mvn + k - 1); o[2] = (u16)(mvn + k); min_ += 3; g_gfx.prims++; if (al < mlo) mlo = al; if (al > mhi) mhi = al; }
    mvn += 4;
    for (int k = 0; k < 2; k++) {                                        /* per chi continua la striscia */
        GsVertex *v = &vq[k];
        v->x = (s32)(xy[k + 2] & 0xffff) - ox; v->y = (s32)(xy[k + 2] >> 16) - oy; v->z = z[k + 2]; memcpy(v->rgba, &rgbaq, 4);
        v->s = s[k + 2]; v->t = t[k + 2]; v->q = q; v->u = cuv & 0x3fff; v->v = cuv >> 16 & 0x3fff; v->fog = cfog;
    }
    vn = 2;
    g_gfx.fast += 4;
    return 1;
}
/* Consuma una quadword (o un tratto di immagine); ritorna quante ne ha usate. */
static u32 step(u32 p, const u8 *d, u32 qwc);
/* Testi, nomi e cifre sono centinaia di tessere a immagine, caricate una dopo l'altra nello stesso posto: nella memoria grafica serve solo l'ultima. */
const u8 *g_tile; u32 g_tile_bp;
static u8 tile_now[TILE] __attribute__((aligned(16)));
void gs_tile_out(void) {
    if (!tile_owed) return;
    tile_owed = 0; g_tile = NULL;
    const u32 bw = tile_now[16 + 6] & 63;
    gsmem_write_row(g_tile_bp, bw, T8, 0, 0, tile_now + 96, 8);
    for (int y = 1; y < 8; y++) gsmem_write_row(g_tile_bp, bw, T8, 0, y, tile_now + 96 + y * 8, 8);
    if (g_backend->vram_write) g_backend->vram_write(g_tile_bp, g_tile_bp + 31);
}
/* Le tessere sono in fila e differiscono solo nei texel e nel posto: dalla seconda in poi non si rilegge lo stato. */
static int tile_again(const u8 *d) {
    if (vbn || mvn || !same_mem(tile_now, d, 96) || !same_mem(tile_now + 160, d + 160, 64) || !same_mem(tile_now + 240, d + 240, 16)) return 0;
    u32 a[8], b[8]; memcpy(a, tile_now + 224, 16); memcpy(a + 4, tile_now + 256, 16); memcpy(b, d + 224, 16); memcpy(b + 4, d + 256, 16);
    if ((a[2] ^ b[2]) | (a[3] ^ b[3]) | (a[6] ^ b[6]) | (a[7] ^ b[7]) | ((b[0] | b[1] | b[4] | b[5]) >> 16)) return 0;
    const u64 off = R[0x18 + ctx()]; const s32 ox = (s32)(off & 0xffff), oy = (s32)(off >> 32 & 0xfff0);
    if (!g_backend->tile(d + 96, (s32)b[0] - ox, (s32)b[1] - oy, (s32)b[4] - ox, (s32)b[5] - oy)) return 0;
    memcpy(tile_now + 96, d + 96, 64);
    g_gfx.uploads++;
    return 1;
}
int gif_tile(const u8 *d, u32 qwc) {
    static u8 head[96]; static int good;
    if (qwc != TILE / 16 || !g_backend->hw || path[2].nloop) return 0;
    if (LIKELY(tile_owed) && g_backend->tile && tile_again(d)) return 1;
    if (!same_mem(head, d, 96)) {
        u64 b, pos, reg, dir; memcpy(&b, d + 16, 8); memcpy(&pos, d + 32, 8); memcpy(&reg, d + 48, 8); memcpy(&dir, d + 64, 8);
        const u32 w[3] = { d[24], d[40], d[56] };
        memcpy(head, d, 96);
        good = w[0] == 0x50 && w[1] == 0x51 && w[2] == 0x52 && d[72] == 0x53 && (b >> 56 & 63) == T8 && !(pos >> 32) && reg == (8ull << 32 | 8) && !(dir & 3);
    }
    if (!good) return 0;
    gs_flush();
    u64 b; memcpy(&b, d + 16, 8);
    if (tile_owed && g_tile_bp != (u32)(b >> 32 & 0x3fff)) gs_tile_out();
    memcpy(tile_now, d, TILE);
    memcpy(&R[0x50], d + 16, 8); memcpy(&R[0x51], d + 32, 8); memcpy(&R[0x52], d + 48, 8); memcpy(&R[0x53], d + 64, 8);
    g_tile_bp = (u32)(b >> 32 & 0x3fff); tile_owed = 1; g_vram_ver++; g_gfx.uploads++;
    g_tile = tile_now + 96;
    for (u32 q = 0; q < 7;) q += step(2, d + 160 + q * 16, 7 - q);
    gs_flush();
    g_tile = NULL;
    return 1;
}
/* Una fila di tessere (vif1_tile): la prima intera, le altre solo texel e angoli. */
static int tile_like(const u8 *f) { return tile_owed && g_backend->tile && !memcmp(tile_now, f, 96) && !memcmp(tile_now + 160, f + 160, 64) && !memcmp(tile_now + 232, f + 232, 24) && !memcmp(tile_now + 264, f + 264, 8); }
void gif_tiles(const u8 *d, u32 n) {
    u8 f[TILE] __attribute__((aligned(16))); const u8 *last = NULL;
    memcpy(f, d, TILE); gif_feed(2, f, TILE / 16);
    int like = tile_like(f);
    const u64 off = R[0x18 + ctx()]; const s32 ox = (s32)(off & 0xffff), oy = (s32)(off >> 32 & 0xfff0);
    for (const u8 *p = d + TILE, *const e = d + n; p + TILE_MORE <= e; p += TILE_MORE) {
        u32 a[4]; memcpy(a, p + 64, 16);
        if (like && !vbn && !mvn && g_backend->tile(p, (s32)a[0] - ox, (s32)a[1] - oy, (s32)a[2] - ox, (s32)a[3] - oy)) { last = p; g_gfx.uploads++; continue; }
        if (last) { memcpy(tile_now + 96, last, 64); last = NULL; }
        memcpy(f + 96, p, 64); memcpy(f + 224, a, 8); memcpy(f + 256, a + 2, 8);
        gif_feed(2, f, TILE / 16); like = tile_like(f);
    }
    if (last) memcpy(tile_now + 96, last, 64);
}
static u32 step(u32 p, const u8 *d, u32 qwc) {
    if (!path[p].nloop) {
        u64 t, regs;
        memcpy(&t, d, 8); memcpy(&regs, d + 8, 8);
        path[p].nloop = t & 0x7fff; path[p].eop = t >> 15 & 1; path[p].flg = t >> 58 & 3;
        path[p].nreg = (t >> 60) ? (u32)(t >> 60) : 16; path[p].regs = path[p].nreg < 16 ? regs & ((1ull << 4 * path[p].nreg) - 1) : regs; path[p].reg = 0; path[p].q = 1.0f;
        if ((t >> 46 & 1) && path[p].flg == 0 && path[p].nloop) reg_write(0, t >> 47 & 0x7ff);
        return 1;
    }
    switch (path[p].flg) {
    case 0: {
        u32 used = 0;
        if (path[p].regs == 0x412 && path[p].nreg == 3 && !path[p].reg) {
            u32 l; PART(0, 18, l = mesh(p, d, path[p].nloop < qwc / 3 ? path[p].nloop : qwc / 3));
            if (l) { path[p].nloop -= l; return l * 3; }
        }
        if (path[p].regs == 0xe && path[p].nreg == 1) {
            used = path[p].nloop < qwc ? path[p].nloop : qwc;
            pairs(d, used); path[p].nloop -= used;
            return used;
        }
        if (path[p].regs == 0x525252521 && path[p].nreg == 9 && !path[p].reg && qwc >= 9 && quad(p, d, 0)) { path[p].nloop--; return 9; }
        while (used < qwc && path[p].nloop) {
            packed(p, path[p].regs >> (4 * path[p].reg) & 15, d + 16 * used);
            used++;
            if (++path[p].reg == path[p].nreg) { path[p].reg = 0; path[p].nloop--; }
        }
        return used; }
    case 1:
        if (path[p].regs == 0x5252d2d21 && path[p].nreg == 9 && !path[p].reg && path[p].nloop == 1 && qwc >= 5 && quad(p, d, 1)) { path[p].nloop = 0; return 5; }
        for (int k = 0; k < 2 && path[p].nloop; k++) {
            u64 v; memcpy(&v, d + 8 * k, 8);
            u32 r = path[p].regs >> (4 * path[p].reg) & 15;
            if (r != 14 && r != 15) reg_write(r, v);
            if (++path[p].reg == path[p].nreg) { path[p].reg = 0; path[p].nloop--; }
        }
        return 1;
    default: {
        u32 n = path[p].nloop < qwc ? path[p].nloop : qwc;
        PART(0, 20, trx_data(d, n * 16));
        path[p].nloop -= n;
        return n; }
    }
}
void gif_feed(int p, const u8 *d, u32 qwc) {
    if (qwc == TILE / 16 && gif_tile(d, qwc)) return;
    if (UNLIKELY(tile_owed)) { gs_flush(); gs_tile_out(); }
    while (qwc) { u32 n = step((u32)p, d, qwc); d += 16 * n; qwc -= n; }
}
/* Un'immagine intera arrivata per riferimento. */
void gif_image(int p, struct Blob *b) {
    if (UNLIKELY(tile_owed)) gs_tile_out();
    u32 n; const u8 *d = image_data(b, &n);
    if (path[p].nloop >= n / 16) {
        trx_known = b; trx_data(d, n); trx_known = NULL;
        path[p].nloop -= n / 16;
    }
    image_unpin(b);
}
void gif_kick(const v128 *mem, u32 a, u32 mask) {
    path[1].nloop = 0;
    for (u32 guard = 0; guard <= mask; ) {
        u32 n = step(1, (const u8 *)&mem[a & mask], mask + 1 - (a & mask));
        a += n; guard += n;
        if (!path[1].nloop && path[1].eop) break;
    }
    path[1].nloop = 0;
}
u32 gif_packet_size(const v128 *mem, u32 a, u32 mask) {
    u32 n = 0;
    while (n <= mask) {
        const v128 *t = &mem[(a + n) & mask];
        u32 loops = t->w[0] & 0x7fff, regs = t->w[1] >> 28, flg = t->w[1] >> 26 & 3;
        if (!regs) regs = 16;
        n += 1 + (flg == 0 ? loops * regs : flg == 1 ? (loops * regs + 1) / 2 : loops);
        if (t->w[0] >> 15 & 1) break;
    }
    return n > mask + 1 ? mask + 1 : n;
}
void gif_packet(const u8 *d, u32 qwc) {
    if (UNLIKELY(tile_owed)) gs_tile_out();
    path[1].nloop = 0;
    while (qwc) { u32 n = step(1, d, qwc); d += 16 * n; qwc -= n; }
    path[1].nloop = 0;
}
void gs_reset(void) { gsmem_init(); R[0x1a] = 1; R[0x46] = 1; st_dirty = 1; }
void gs_frame(u64 pmode, u64 dispfb, u64 display, u64 bg) {
    gs_flush(); gs_tile_out();
    if (g_backend->frame) g_backend->frame(pmode, dispfb, display, bg);
}
