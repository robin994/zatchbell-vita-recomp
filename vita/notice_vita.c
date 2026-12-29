/* notice_vita.c: un avviso a tutto schermo, prima di vitaGL o quando il gioco si ferma.
 * Scrive da sé nel framebuffer con il carattere di sistema: funziona anche se manca libshacccg. */
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/pgf.h>
#include <psp2/sysmodule.h>
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "notice_vita.h"

enum { W = 960, H = 544, BYTES = 2 << 20, LEFT = 70, RIGHT = 890 };
const char *g_notice_shot, *g_notice_step;
unsigned g_notice_error;
static uint32_t *fb;
static SceUID block = -1;
static SceFontLibHandle lib;
static SceFontHandle font;
static uint8_t glyph[96 * 96];

static void *get(void *u, unsigned n) { (void)u; return memalign(8, n); }
static void put(void *u, void *p) { (void)u; free(p); }
static int pitch = W;
static int fail(const char *what, unsigned e) { sceClibPrintf("avviso: %s %08x\n", what, e); g_notice_error = e; g_notice_step = what; return 0; }
static int start(void) {
    unsigned e = 0;
    if (block < 0) block = sceKernelAllocMemBlock("avviso", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, BYTES, NULL);
    if (block < 0) block = sceKernelAllocMemBlock("avviso", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, BYTES, NULL);
    if (block >= 0) sceKernelGetMemBlockBase(block, (void **)&fb);
    else {                                                                /* a gioco avviato la memoria è tutta di vitaGL: si scrive sull'immagine già a schermo */
        SceDisplayFrameBuf d = { .size = sizeof d };
        if (sceDisplayGetFrameBuf(&d, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0 || !d.base || d.width != W || d.height != H || d.pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8) return fail("schermo", d.width);
        fb = d.base; pitch = d.pitch;
    }
    if (font) return 1;
    int m = sceSysmoduleLoadModule(SCE_SYSMODULE_PGF);
    if (m < 0) return fail("modulo", (unsigned)m);
    SceFontNewLibParams p = { .numFonts = 1, .allocFunc = get, .freeFunc = put };
    if (!(lib = sceFontNewLib(&p, &e)) || e) return fail("libreria", e);
    sceFontSetResolution(lib, 128, 128);
    SceFontStyle s;
    memset(&s, 0, sizeof s);
    s.fontH = s.fontV = 10;
    s.fontFamily = SCE_FONT_FAMILY_SANS_SERIF;
    s.fontLanguage = SCE_FONT_LANGUAGE_LATIN;
    int k = sceFontFindOptimumFont(lib, &s, &e);
    font = e ? NULL : sceFontOpen(lib, k, 0, &e);
    return font && !e ? 1 : fail("carattere", e);
}
static unsigned next(const char **s) {                                    /* UTF-8, fino a due byte: basta per le lingue europee */
    unsigned c = (uint8_t)*(*s)++;
    if (c >= 0xc0 && c < 0xe0 && **s) c = (c & 31) << 6 | ((uint8_t)*(*s)++ & 63);
    return c;
}
/* Disegna (o solo misura) un carattere, ingrandito di `big`/2. Restituisce quanto avanza. */
static int letter(unsigned c, int x, int y, int big, uint32_t color, int draw) {
    SceFontCharInfo i;
    if (sceFontGetCharInfo(font, c, &i) < 0) return 0;
    int w = (int)i.bitmapWidth, h = (int)i.bitmapHeight;
    if (draw && w && h && w <= 96 && h <= 96) {
        memset(glyph, 0, sizeof glyph);
        SceFontGlyphImage g = { SCE_FONT_PIXELFORMAT_8, 0, 0, 96, 96, 96, 0, (unsigned)(uintptr_t)glyph };
        if (sceFontGetCharGlyphImage(font, c, &g) >= 0)
            for (int v = 0; v < h * big / 2; v++) for (int u = 0; u < w * big / 2; u++) {
                int px = x + ((int)i.bitmapLeft * big + 2 * u) / 2, py = y - (int)i.bitmapTop * big / 2 + v;
                unsigned a = glyph[(v * 2 / big) * 96 + u * 2 / big];
                if (!a || px < 0 || px >= W || py < 0 || py >= H) continue;
                uint32_t o = 0xff000000u, *at = &fb[py * pitch + px];
                for (int s = 0; s < 24; s += 8) { unsigned b = *at >> s & 255, f = color >> s & 255; o |= (uint32_t)(((int)b * (255 - (int)a) + (int)f * (int)a) / 255) << s; }
                *at = o;
            }
    }
    return i.sfp26AdvanceH * big / 128;
}
static int text(const char *s, int y, int big, int line, uint32_t color) {     /* va a capo tra le parole */
    int x = LEFT;
    while (*s) {
        if (*s == '\n') { s++; x = LEFT; y += line; continue; }
        const char *e = s;
        int n = 0;
        while (*e && *e != ' ' && *e != '\n') n += letter(next(&e), 0, 0, big, 0, 0);
        if (x > LEFT && x + n > RIGHT) { x = LEFT; y += line; }
        while (s < e) x += letter(next(&s), x, y, big, color, 1);
        if (*s == ' ') { s++; x += letter(' ', 0, 0, big, 0, 0); }
    }
    return y + line;
}
void notice(const char *title, const char *body, const char *foot) {
    if (!start()) return;                                                 /* resta il registro */
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) fb[y * pitch + x] = y < 6 ? 0xff1e4bffu : 0xff20160fu;
    text(body, text(title, 100, 3, 48, 0xffffffffu) + 24, 2, 32, 0xffe0e0e0u);
    text(foot, H - 40, 2, 32, 0xff6a8cffu);
    SceDisplayFrameBuf d = { sizeof d, fb, (unsigned)pitch, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, W, H };
    SceCtrlData c;
    if (g_notice_shot) {                                                  /* prove: una foto, tre secondi, e si va avanti da soli */
        SceUID f = sceIoOpen(g_notice_shot, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (f >= 0) { for (int y = 0; y < H; y++) sceIoWrite(f, fb + y * pitch, W * 4); sceIoClose(f); }
    }
    int was = 1, left = g_notice_shot ? 180 : -1;                                                          /* X già premuta non vale */
    for (;;) {
        sceDisplaySetFrameBuf(&d, SCE_DISPLAY_SETBUF_NEXTFRAME);          /* a ogni giro: vitaGL potrebbe averne messo un altro */
        sceDisplayWaitVblankStart();
        if (sceCtrlPeekBufferPositive(0, &c, 1) < 0) c.buttons = 0;
        int now = (c.buttons & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE)) != 0;
        if ((now && !was) || (left > 0 && !--left)) break;
        was = now;
    }
}
/* Dopo un avviso all'avvio la memoria torna libera: serve al gioco. */
void notice_end(void) {
    if (font) { sceFontClose(font); sceFontDoneLib(lib); sceSysmoduleUnloadModule(SCE_SYSMODULE_PGF); font = NULL; }
    if (block < 0) return;
    sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart(); sceDisplayWaitVblankStart();
    sceKernelFreeMemBlock(block);
    block = -1;
}
