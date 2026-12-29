/* settings.c: le scelte di questo port, fuori dal salvataggio del gioco. */
#include <stdio.h>
#include "frame.h"
#include "lang.h"
#include "panel.h"

int g_frame_limit = 60;                                                  /* 30, 50, 60, 0 senza limite */
const char *g_settings_file;
void settings_load(void) {
    FILE *f = g_settings_file ? fopen(g_settings_file, "r") : NULL;
    char k[32]; int v;
    if (!f) return;
    while (fscanf(f, "%31[^=]=%d ", k, &v) == 2)
        if (!strcmp(k, "testi")) g_lang_text = v == 1;                    /* 0 giapponese, 1 inglese */
        else if (!strcmp(k, "voci")) g_lang_voice = v == 1;
        else if (!strcmp(k, "immagini") && (v == 0 || v == 30 || v == 50 || v == 60)) g_frame_limit = v;
    fclose(f);
}
static int dirty;
void settings_save(void) {                                               /* dal thread del gioco, tra un fotogramma e l'altro */
    if (!dirty) return;
    dirty = 0;
    FILE *f = g_settings_file ? fopen(g_settings_file, "w") : NULL;
    if (!f) return;
    fprintf(f, "immagini=%d\ntesti=%d\nvoci=%d\n", g_frame_limit, g_lang_text, g_lang_voice);
    fclose(f);
}
/* SELECT + START apre il pannello EXTRA (panel.c). SELECT + triangolo cambia i testi, SELECT + quadrato le voci (0 giapponese, 1 inglese): vale per quello che si carica da lì in poi.
 * Bit a zero = premuto. Con SELECT tenuto premuto i due tasti non arrivano al gioco. */
void settings_pad(u32 *buttons, u8 *sticks) {
    if (panel_pad(buttons, sticks)) dirty = 1;
    enum { SELECT = 1, TRIANGLE = 0x1000, SQUARE = 0x8000 };
    static u32 before = 0xffff;
    const u32 now = *buttons, fell = before & ~now;
    before = now;
    if (!g_lang_ready || now & SELECT) return;
    if (fell & TRIANGLE) { g_lang_text = !g_lang_text; dirty = 1; }
    if (fell & SQUARE) { g_lang_voice = !g_lang_voice; dirty = 1; }
    *buttons |= TRIANGLE | SQUARE;
}
