/* panel.c: il pannello EXTRA. SELECT + START lo apre in qualunque momento: testi e voci, inglesi o giapponesi, ognuno per conto suo.
 *
 * Si disegna in una texture con il carattere del gioco (24x24, 4 bit, codici Shift-JIS a due byte: ha già sia le lettere sia i kanji) e gl.c
 * la mette sopra l'immagine finita. Finché è aperto i tasti non arrivano al gioco. La scelta vale da ciò che si carica dopo (lang_sync). */
#include <stdatomic.h>
#include "runtime.h"
#include "lang.h"
#include "panel.h"

enum { FONT = 0x3d0750, RANGES = 0x27b9f8, GLYPH = 288, CELL = 24 };
static u8 image[2][PANEL_W * PANEL_H * 4];                                /* uno si mostra, l'altro si scrive */
_Atomic u32 g_panel_ver;                                                  /* 0 chiuso; altrimenti cambia a ogni disegno, il bit basso dice quale immagine */
static int row, open_, dirty_;
const u8 *panel_image(u32 ver) { return image[ver & 1]; }

/* In combattimento il gioco riusa la memoria del carattere, e il puntatore può restare a indicare altro: i pochi segni del pannello si copiano
 * la prima volta che sono in memoria tutti interi (l'impronta di undici segni lo dice), poi quella memoria non si legge più. */
enum { SIGNS = 64 };
static struct { u32 code; u8 d[GLYPH]; } sign[SIGNS];
static int nsign, known;
static const u8 *in_game(u32 code) {
    const u32 list = mem_r32(FONT), base = list && list < 0x2000000 - 4 ? mem_r32(list) : 0;
    if (base) for (u32 a = RANGES; (s32)mem_r32(a) > 0; a += 12) if (code >= mem_r32(a) && code <= mem_r32(a + 4)) {
        const u32 at = base + (mem_r32(a + 8) + code - mem_r32(a)) * GLYPH;
        return base < 0x2000000 && at <= 0x2000000 - GLYPH ? mem_ptr(at, GLYPH) : NULL;
    }
    return NULL;
}
static const u8 *glyph(u32 code) {
    for (int k = 0; k < nsign; k++) if (sign[k].code == code) return sign[k].d;
    const u8 *const g = known || nsign == SIGNS ? NULL : in_game(code);
    if (!g) return NULL;
    sign[nsign].code = code; memcpy(sign[nsign].d, g, GLYPH);
    return sign[nsign++].d;
}
static void dot(u8 *o, int x, int y, u32 rgb, u32 a) {
    if (x < 0 || y < 0 || x >= PANEL_W || y >= PANEL_H) return;
    u8 *p = o + (y * PANEL_W + x) * 4;
    for (int k = 0; k < 3; k++) p[k] = (u8)((p[k] * (255 - a) + (rgb >> (16 - 8 * k) & 255) * a) / 255);
    if (a > p[3]) p[3] = (u8)a;
}
static void box(u8 *o, int x0, int y0, int x1, int y1, u32 rgb, u32 a) { for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) dot(o, x, y, rgb, a); }
/* Ogni carattere avanza di quanto è largo. Restituisce dove finisce; con o nullo misura soltanto. */
static int text(u8 *o, int x, int y, const char *t, u32 rgb) {
    for (const u8 *s = (const u8 *)t; *s; s += 2) {
        const u32 code = (u32)s[0] << 8 | s[1]; const u8 *const g = code == 0x8140 ? NULL : glyph(code);
        if (!g) { x += 10; continue; }
        int a = CELL, b = -1;
#define AT(i, j) (g[(j) * 12 + (i) / 2] >> ((i) & 1 ? 4 : 0) & 15)
        for (int j = 0; j < CELL; j++) for (int i = 0; i < CELL; i++) if (AT(i, j)) { if (i < a) a = i; if (i > b) b = i; }
        if (b < 0) { x += 10; continue; }
        if (o) for (int j = 0; j < CELL; j++) for (int i = a; i <= b; i++) if (AT(i, j)) dot(o, x + i - a, y + j, rgb, (u32)AT(i, j) * 17);
#undef AT
        x += b - a + 4;
    }
    return x;
}
static void paint(u8 *o) {
    memset(o, 0, sizeof image[0]);
    box(o, 0, 0, PANEL_W, PANEL_H, 0xe8b020, 255); box(o, 3, 3, PANEL_W - 3, PANEL_H - 3, 0x101a38, 255); box(o, 3, 3, PANEL_W - 3, 44, 0x8c1c1c, 255);
    text(o, 24, 12, "\x82\x64\x82\x77\x82\x73\x82\x71\x82\x60", 0xffffff);
    static const char *const name[2][2] = { { "\x82\x73\x82\x85\x82\x98\x82\x94", "\x83\x65\x83\x4c\x83\x58\x83\x67" }, { "\x82\x75\x82\x8f\x82\x89\x82\x83\x82\x85\x82\x93", "\x83\x7b\x83\x43\x83\x58" } };
    for (int k = 0; k < 2; k++) {
        const int y = 66 + k * 46, on = k ? g_lang_voice : g_lang_text;
        if (k == row) { box(o, 14, y - 9, PANEL_W - 14, y + 33, 0x2c4688, 255); text(o, 20, y, "\x81\xa8", 0xffe060); }
        text(o, 54, y, name[k][0], 0xffffff); text(o, 160, y, name[k][1], 0xb8c4e0);
        for (int e = 0; e < 2; e++) {
            const int chosen = g_lang_ready ? on == e : !e, x = e ? 416 : 302; const char *const t = e ? "\x82\x64\x82\x8e\x82\x87\x82\x8c\x82\x89\x82\x93\x82\x88" : "\x93\xfa\x96\x7b\x8c\xea";
            if (chosen) box(o, x - 10, y - 4, text(NULL, x, y, t, 0) + 8, y + 28, 0xe8b020, 255);
            text(o, x, y, t, chosen ? 0x101a38 : 0x7080a8);
        }
    }
    text(o, 24, 162, g_lang_ready ? "\x82\x60\x82\x90\x82\x90\x82\x8c\x82\x89\x82\x85\x82\x93\x81\x40\x82\x86\x82\x92\x82\x8f\x82\x8d\x81\x40\x82\x94\x82\x88\x82\x85\x81\x40\x82\x8e\x82\x85\x82\x98\x82\x94\x81\x40\x82\x8c\x82\x8f\x82\x81\x82\x84\x82\x89\x82\x8e\x82\x87" : "\x82\x9a\x82\x81\x82\x94\x82\x83\x82\x88\x81\x7c\x82\x85\x82\x8e\x82\x87\x82\x8c\x82\x89\x82\x93\x82\x88\x81\x44\x82\x84\x82\x81\x82\x94\x81\x40\x82\x8e\x82\x8f\x82\x94\x81\x40\x82\x86\x82\x8f\x82\x95\x82\x8e\x82\x84", 0xb8c4e0); text(o, 24, 192, "\x82\x6e\x81\x46\x82\x62\x82\x88\x82\x81\x82\x8e\x82\x87\x82\x85\x81\x40\x81\x40\x81\x40\x82\x77\x81\x46\x82\x62\x82\x8c\x82\x8f\x82\x93\x82\x85", 0xffe060);
}
static void draw_(void) {
    const u32 ver = atomic_load(&g_panel_ver), next = ver ? ver + 1 : 2;
    u8 *const o = image[next & 1];
    paint(o);
    atomic_store(&g_panel_ver, next);
#ifndef __vita__
    if (getenv("PANNELLO")) { FILE *f = fopen(getenv("PANNELLO"), "wb"); fprintf(f, "P6\n%d %d\n255\n", PANEL_W, PANEL_H); for (u32 k = 0; k < PANEL_W * PANEL_H; k++) fwrite(o + k * 4, 1, 3, f); fclose(f); }
#endif
}
static void learn(void) {
    static const u16 test[] = { 0x8264, 0x8277, 0x8273, 0x8285, 0x8298, 0x8294, 0x93fa, 0x967b, 0x8cea, 0x8365, 0x81a8 };
    u64 h = 14695981039346656037ull;
    for (u32 k = 0; k < sizeof test / sizeof *test; k++) {
        const u8 *const g = in_game(test[k]);
        if (!g) return;
        for (int i = 0; i < GLYPH; i++) h = (h ^ g[i]) * 1099511628211ull;
    }
    if (h != 0x4377a283c9f16a3cull) return;
    paint(image[0]); known = 1;                                          /* disegnarlo una volta li copia tutti */
    rt_log("pannello: %d segni copiati", nsign);
}
/* Un vblank di tasti (bit a zero = premuto). 1 se la scelta è cambiata. */
int panel_pad(u32 *buttons, u8 *sticks) {
    enum { SELECT = 1, START = 8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80, O = 0x2000, X = 0x4000 };
    static u32 before = 0xffff; static int hold;
    const u32 now = *buttons, fell = before & ~now;
    int changed = 0;
    before = now;
    if (!known) { learn(); return 0; }
    if (!open_) {
        if (hold) { if ((now & 0xffff) == 0xffff) hold = 0; else *buttons = 0xffff; return 0; }      /* chiuso adesso: i tasti ancora premuti non passano */
        if (now & (SELECT | START) || !(fell & (SELECT | START))) return 0;
        open_ = 1; row = 0; draw_();
    } else if (fell & (X | START | SELECT)) { open_ = 0; hold = 1; atomic_store(&g_panel_ver, 0); }
    else {
        if (fell & (UP | DOWN)) { row ^= 1; dirty_ = 1; }
        if (fell & (LEFT | RIGHT | O) && g_lang_ready) { int *const v = row ? &g_lang_voice : &g_lang_text; *v = !*v; changed = dirty_ = 1; }
        if (dirty_) { dirty_ = 0; draw_(); }
    }
    *buttons = 0xffff; memset(sticks, 0x80, 4);
    return changed;
}
