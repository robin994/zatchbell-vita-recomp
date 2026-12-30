/* soft.c: rasterizzatore di riferimento. Disegna nella memoria GS vera, lento ma
 * fedele: serve a sapere come deve venire il fotogramma. */
#include <stdio.h>
#include <stdlib.h>
#include "runtime.h"
#include "gfx.h"
extern u16 g_clut[512];
void gs_clut_settle(void);

static u32 c16to32(const GsState *s, u32 v) {
    u32 a = v >> 15 ? s->ta1 : (s->aem && !(v & 0x7fff)) ? 0 : s->ta0;
    return (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | a << 24;
}
static u32 texel(const GsState *s, int u, int v) {
    u64 t = s->tex0;
    u32 bp = t & 0x3fff, bw = t >> 14 & 63, psm = t >> 20 & 63, cpsm = t >> 51 & 15, csa = t >> 56 & 31, i;
    int w = 1 << (t >> 26 & 15), h = 1 << (t >> 30 & 15);
    u32 wms = s->clamp & 3, wmt = s->clamp >> 2 & 3;
    int minu = s->clamp >> 4 & 1023, maxu = s->clamp >> 14 & 1023, minv = s->clamp >> 24 & 1023, maxv = s->clamp >> 34 & 1023;
    if (wms == 0) u &= w - 1; else if (wms == 1) u = u < 0 ? 0 : u >= w ? w - 1 : u; else if (wms == 2) u = u < minu ? minu : u > maxu ? maxu : u; else u = (u & minu) | maxu;
    if (wmt == 0) v &= h - 1; else if (wmt == 1) v = v < 0 ? 0 : v >= h ? h - 1 : v; else if (wmt == 2) v = v < minv ? minv : v > maxv ? maxv : v; else v = (v & minv) | maxv;
    i = gsmem_read(bp, bw, (int)psm, u, v);
    switch (psm) {
    case CT32: case Z32: return i;
    case CT24: case Z24: return i | (u32)((s->aem && !i) ? 0 : s->ta0) << 24;
    case T8: case T8H: case T4: case T4HL: case T4HH:
        i = (csa * 16 + i) & (cpsm <= 1 ? 255 : 511);
        return cpsm <= 1 ? g_clut[i] | (u32)g_clut[i + 256] << 16 : c16to32(s, g_clut[i]);
    default: return c16to32(s, i);
    }
}
static u32 sample(const GsState *s, float u, float v) {           /* u,v in texel */
    int mag = s->tex1 >> 5 & 1;
    if (!mag) return texel(s, (int)floorf(u), (int)floorf(v));
    u -= 0.5f; v -= 0.5f;
    int x = (int)floorf(u), y = (int)floorf(v), fx = (int)((u - floorf(u)) * 16), fy = (int)((v - floorf(v)) * 16);
    u32 a = texel(s, x, y), b = texel(s, x + 1, y), c = texel(s, x, y + 1), d = texel(s, x + 1, y + 1), r = 0;
    for (int k = 0; k < 32; k += 8)
        r |= (((a >> k & 255) * (u32)((16 - fx) * (16 - fy)) + (b >> k & 255) * (u32)(fx * (16 - fy)) + (c >> k & 255) * (u32)((16 - fx) * fy) + (d >> k & 255) * (u32)(fx * fy)) >> 8) << k;
    return r;
}
static int clampi(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static void pixel(const GsState *s, int x, int y, u32 z, const float col[4], float u, float v, float fog) {
    int sx0 = s->scissor & 0x7ff, sx1 = s->scissor >> 16 & 0x7ff, sy0 = s->scissor >> 32 & 0x7ff, sy1 = s->scissor >> 48 & 0x7ff;
    if (x < sx0 || x > sx1 || y < sy0 || y > sy1) return;
    u32 fbp = (s->frame & 511) * 32, fbw = s->frame >> 16 & 63, fpsm = s->frame >> 24 & 63, fbmsk = (u32)(s->frame >> 32);
    u32 zbp = (s->zbuf & 511) * 32, zpsm = 48 | (s->zbuf >> 24 & 15), zmsk = s->zbuf >> 32 & 1;
    int c[4];
    for (int k = 0; k < 4; k++) c[k] = (int)col[k];
    if (s->tme) {
        u32 t = sample(s, u, v);
        int tfx = s->tex0 >> 35 & 3, tcc = s->tex0 >> 34 & 1, ta = (int)(t >> 24), af = c[3];
        for (int k = 0; k < 3; k++) {
            int tk = (int)(t >> (8 * k) & 255);
            c[k] = tfx == 1 ? tk : clampi((tk * c[k] >> 7) + (tfx >= 2 ? af : 0));
        }
        if (tcc) c[3] = tfx == 1 || tfx == 3 ? ta : tfx == 2 ? clampi(ta + af) : clampi(ta * af >> 7);
    }
    if (s->fge) for (int k = 0; k < 3; k++) c[k] = clampi((int)((float)c[k] * fog / 255.0f + (float)(s->fogcol >> (8 * k) & 255) * (255.0f - fog) / 255.0f));
    /* prove */
    int wr = 1, wz = !zmsk, wa = 1;
    u32 t = (u32)s->test;
    if (t & 1) {
        int ref = t >> 4 & 255, a = c[3], ok;
        switch (t >> 1 & 7) { case 0: ok = 0; break; case 1: ok = 1; break; case 2: ok = a < ref; break; case 3: ok = a <= ref; break;
            case 4: ok = a == ref; break; case 5: ok = a >= ref; break; case 6: ok = a > ref; break; default: ok = a != ref; }
        if (!ok) switch (t >> 12 & 3) { case 0: return; case 1: wz = 0; break; case 2: wr = 0; break; default: wz = 0; wa = 0; }
    }
    u32 d = gsmem_read(fbp, fbw, (int)fpsm, x, y);
    int half = gsmem_bpp((int)fpsm) == 16;
    u32 d32 = half ? (d & 31) << 3 | (d >> 5 & 31) << 11 | (d >> 10 & 31) << 19 | (d >> 15) << 31 : fpsm == CT24 ? d | 0x80000000u : d;
    if ((t >> 14 & 1) && (d32 >> 31) != (t >> 15 & 1)) return;
    if (t >> 16 & 1) {
        int zt = t >> 17 & 3;
        u32 zm = gsmem_bpp((int)zpsm) == 32 ? ~0u : gsmem_bpp((int)zpsm) == 24 ? 0xffffff : 0xffff;
        if (z > zm) z = zm;
        if (zt == 0) return;
        if (zt >= 2) { u32 zd = gsmem_read(zbp, fbw, (int)zpsm, x, y); if (zt == 2 ? z < zd : z <= zd) return; }
    } else wz = 0;
    if (wr) {
        int o[4] = { c[0], c[1], c[2], c[3] };
        if (s->abe && !(s->pabe && !(c[3] >> 7))) {
            u32 al = (u32)s->alpha; int fix = s->alpha >> 32 & 255, dA = (int)(d32 >> 24);
            for (int k = 0; k < 3; k++) {
                int cd = (int)(d32 >> (8 * k) & 255), p[4] = { c[k], cd, 0, 0 };
                int C = (al >> 4 & 3) == 0 ? c[3] : (al >> 4 & 3) == 1 ? dA : fix;
                o[k] = ((p[al & 3] - p[al >> 2 & 3]) * C >> 7) + p[al >> 6 & 3];
            }
        }
        u32 r = 0;
        for (int k = 0; k < 3; k++) r |= (u32)(s->colclamp ? clampi(o[k]) : o[k] & 255) << (8 * k);
        r |= (u32)(o[3] | (s->fba ? 128 : 0)) << 24;
        u32 mask = fbmsk | (wa ? 0 : 0xff000000u);
        r = (r & ~mask) | (d32 & mask);
        if (half) r = (r >> 3 & 31) | (r >> 11 & 31) << 5 | (r >> 19 & 31) << 10 | (r >> 31) << 15;
        gsmem_write(fbp, fbw, (int)fpsm, x, y, r);
    }
    if (wz) gsmem_write(zbp, fbw, (int)zpsm, x, y, z);
}

static void texcoord(const GsState *s, const GsVertex *v, float w, float *u, float *t) {
    if (s->fst) { *u = v->u / 16.0f; *t = v->v / 16.0f; (void)w; }
    else { *u = v->s; *t = v->t; }
}
static void tri(const GsState *s, const GsVertex *a, const GsVertex *b, const GsVertex *c) {
    s64 area = (s64)(b->x - a->x) * (c->y - a->y) - (s64)(b->y - a->y) * (c->x - a->x);
    if (!area) return;
    if (area < 0) { const GsVertex *t = b; b = c; c = t; area = -area; }
    int x0 = a->x < b->x ? a->x : b->x, x1 = a->x > b->x ? a->x : b->x, y0 = a->y < b->y ? a->y : b->y, y1 = a->y > b->y ? a->y : b->y;
    if (c->x < x0) x0 = c->x;
    if (c->x > x1) x1 = c->x;
    if (c->y < y0) y0 = c->y;
    if (c->y > y1) y1 = c->y;
    int sx0 = s->scissor & 0x7ff, sx1 = s->scissor >> 16 & 0x7ff, sy0 = s->scissor >> 32 & 0x7ff, sy1 = s->scissor >> 48 & 0x7ff;
    x0 = (x0 + 15) >> 4; y0 = (y0 + 15) >> 4; x1 >>= 4; y1 >>= 4;
    if (x0 < sx0) x0 = sx0;
    if (y0 < sy0) y0 = sy0;
    if (x1 > sx1) x1 = sx1;
    if (y1 > sy1) y1 = sy1;
    const GsVertex *v[3] = { a, b, c };
    float tw = (float)(1 << (s->tex0 >> 26 & 15)), th = (float)(1 << (s->tex0 >> 30 & 15));
    float tu[3], tv[3];
    for (int k = 0; k < 3; k++) texcoord(s, v[k], 1, &tu[k], &tv[k]);
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        s64 px = x * 16, py = y * 16, e[3];
        int in = 1;
        for (int k = 0; k < 3 && in; k++) {
            const GsVertex *p = v[(k + 1) % 3], *q = v[(k + 2) % 3];
            s64 dx = q->x - p->x, dy = q->y - p->y;
            e[k] = dx * (py - p->y) - dy * (px - p->x);
            if (e[k] < 0 || (e[k] == 0 && !(dy < 0 || (dy == 0 && dx > 0)))) in = 0;
        }
        if (!in) continue;
        double w[3] = { (double)e[0] / (double)area, (double)e[1] / (double)area, (double)e[2] / (double)area };
        float col[4], u, t, fog = 0;
        for (int k = 0; k < 4; k++) col[k] = (float)(w[0] * a->rgba[k] + w[1] * b->rgba[k] + w[2] * c->rgba[k]) + 0.001f;
        for (int k = 0; k < 3; k++) fog += (float)w[k] * v[k]->fog;
        u = (float)(w[0] * tu[0] + w[1] * tu[1] + w[2] * tu[2]); t = (float)(w[0] * tv[0] + w[1] * tv[1] + w[2] * tv[2]);
        if (!s->fst) { float q = (float)(w[0] * a->q + w[1] * b->q + w[2] * c->q); u = u / q * tw; t = t / q * th; }
        double z = w[0] * a->z + w[1] * b->z + w[2] * c->z;
        pixel(s, x, y, z >= 4294967295.0 ? ~0u : (u32)z, col, u, t, fog);
    }
}
static void sprite(const GsState *s, const GsVertex *a, const GsVertex *b) {
    float tw = (float)(1 << (s->tex0 >> 26 & 15)), th = (float)(1 << (s->tex0 >> 30 & 15));
    float u0, v0, u1, v1, col[4] = { b->rgba[0], b->rgba[1], b->rgba[2], b->rgba[3] };
    texcoord(s, a, 1, &u0, &v0); texcoord(s, b, 1, &u1, &v1);
    if (!s->fst) { u0 = u0 / a->q * tw; v0 = v0 / a->q * th; u1 = u1 / b->q * tw; v1 = v1 / b->q * th; }
    int x0 = a->x, x1 = b->x, y0 = a->y, y1 = b->y;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; float f = u0; u0 = u1; u1 = f; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; float f = v0; v0 = v1; v1 = f; }
    if (x0 == x1 || y0 == y1) return;
    for (int y = (y0 + 15) >> 4; y * 16 < y1; y++) for (int x = (x0 + 15) >> 4; x * 16 < x1; x++)
        pixel(s, x, y, b->z, col, u0 + (u1 - u0) * (float)(x * 16 - x0) / (float)(x1 - x0), v0 + (v1 - v0) * (float)(y * 16 - y0) / (float)(y1 - y0), b->fog);
}
static void line(const GsState *s, const GsVertex *a, const GsVertex *b) {
    int dx = (b->x - a->x) >> 4, dy = (b->y - a->y) >> 4, n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    for (int k = 0; k <= n; k++) {
        float f = n ? (float)k / (float)n : 0, col[4];
        for (int j = 0; j < 4; j++) col[j] = a->rgba[j] + ((float)b->rgba[j] - a->rgba[j]) * f;
        pixel(s, (int)((float)a->x / 16 + (float)dx * f), (int)((float)a->y / 16 + (float)dy * f), (u32)((double)a->z + ((double)b->z - a->z) * f), col, a->s, a->t, a->fog);
    }
}
static void soft_draw(const GsState *s, const GsVertex *v, u32 n) {
    gs_clut_settle();
    g_vram_ver++;
    static GsVertex back[1024];
    const int side = n ? hud_side((float)v[0].x / 16, 512) : 0;
    if (n <= 1024 && side) {                                             /* i posti segnati (HUD_FAR): qui, in 4:3, tutto torna dov'era */
        for (u32 k = 0; k < n; k++) { back[k] = v[k]; back[k].x -= (side == 2 ? VEIL_FAR : HUD_FAR) * 16; }
        v = back;
    }
    switch (s->kind) {
    case 0: for (u32 k = 0; k < n; k++) { float c[4] = { v[k].rgba[0], v[k].rgba[1], v[k].rgba[2], v[k].rgba[3] }; pixel(s, (v[k].x + 8) >> 4, (v[k].y + 8) >> 4, v[k].z, c, 0, 0, v[k].fog); } break;
    case 1: for (u32 k = 0; k + 1 < n; k += 2) line(s, &v[k], &v[k + 1]); break;
    case 2: for (u32 k = 0; k + 2 < n; k += 3) tri(s, &v[k], &v[k + 1], &v[k + 2]); break;
    default: for (u32 k = 0; k + 1 < n; k += 2) sprite(s, &v[k], &v[k + 1]);
    }
}
int soft_dump(const char *file, u64 fb, u64 disp) {
    u32 fbp = (fb & 511) * 32, fbw = fb >> 9 & 63, psm = fb >> 15 & 31, dbx = fb >> 32 & 0x7ff, dby = fb >> 43 & 0x7ff;
    int w = (int)((disp >> 32 & 0xfff) + 1) / (int)((disp >> 23 & 15) + 1), h = (int)(disp >> 44 & 0x7ff) + 1;
    if (w < 16 || h < 16 || w > 1024 || h > 1024) return -1;
    FILE *f = fopen(file, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        u32 v = gsmem_read(fbp, fbw, (int)psm, x + (int)dbx, y + (int)dby);
        if (gsmem_bpp((int)psm) == 16) v = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19;
        fwrite(&v, 1, 3, f);
    }
    fclose(f);
    return 0;
}
/* Texture di un lotto, com'è vista dal campionatore: per i controlli a occhio. */
void soft_texture(const GsState *s0, const char *file) {
    gs_clut_settle();
    GsState s = *s0;
    int w = 1 << (s.tex0 >> 26 & 15), h = 1 << (s.tex0 >> 30 & 15);
    FILE *f = fopen(file, "wb");
    if (!f) return;
    s.clamp = 0;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { u32 v = texel(&s, x, y); fwrite(&v, 1, 3, f); }
    fclose(f);
}
static void soft_probe(const GsState *s, u32 bp, u32 bw, u32 psm, u32 x, u32 y, u32 w, u32 h) {
    u32 n = 0; (void)s;
    for (u32 j = 0; j < h; j++) for (u32 i = 0; i < w; i++) n += !gsmem_read(bp, bw, (int)psm, (int)(x + i), (int)(y + j));
    g_probe = w * h ? n * 256 / (w * h) : 0;
    static u32 seq; seq++; if (g_probe_log) rt_log("sonda %u a %u,%u: %u", seq, x, y, g_probe);
}
const GsBackend soft_backend = { .draw = soft_draw, .probe = soft_probe };
