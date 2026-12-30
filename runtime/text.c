/* text.c: il testo a caratteri della cassa (0x1e3a78), rifatto per l'inglese.
 *
 * Nel font giapponese le lettere latine sono a larghezza fissa e g, j, p, q, y finiscono tagliate sul bordo della cella. Con i testi
 * inglesi si usano copie delle lettere: quelle con la coda, alzate di tre righe nella cella per completarla e riabbassate sullo schermo.
 * Ogni lettera avanza di quanto è larga.
 * Il pacchetto è identico a quello del gioco. Con i testi giapponesi gira la funzione originale. */
#include "runtime.h"
#include "lang.h"

#define R32A(a) mem_r32(a)
enum { FONT = 0x3d0750, RANGES = 0x27b9f8, GLYPH = 288, CELL = 24, DROP = 3, MADE = 0x90000, LOWER = 0x8281, UPPER = 0x8260 };
void o_001e3a78(Ctx *c);
enum { MARKS = 0x8141, N_MARKS = 0x6c };                                  /* punteggiatura e segni */
static u8 low[64], left[64], wide_[64], m_left[N_MARKS], m_wide[N_MARKS]; static int made;   /* a-z, A-Z, 0-9 */
static u32 glyph(u32 code) {                                               /* posizione nel font, come fa il gioco */
    for (u32 a = RANGES; (s32)R32A(a) > 0; a += 12) if (code >= R32A(a) && code <= R32A(a + 4)) return R32A(R32A(FONT)) + (R32A(a + 8) + code - R32A(a)) * GLYPH;
    return R32A(R32A(FONT));
}
static int letter(u32 code) {
    if (code - LOWER < 26) return (int)(code - LOWER);
    if (code - UPPER < 26) return 26 + (int)(code - UPPER);
    return code - 0x824f < 10 ? 52 + (int)(code - 0x824f) : -1;
}
static int tail(u8 (*p)[CELL], char ch) {                                  /* 1 se la lettera ha la coda: le tre righe sotto la cella */
    static const struct { char ch; u8 at; const char *row[DROP]; } t[] = {
        { 'g', 7, { "BE4    7FFC", "9FFB99CFFE3", " 6CFFFFDA2" } }, { 'j', 7, { "  CFF9", "9BFFE3", "DFEA2" } }, { 'y', 6, { "    CF2", "9A9FA", "CFFB2" } } };
    if (!strchr("gjpqy", ch)) return 0;
    memmove(p, p + DROP, (CELL - DROP) * CELL); memset(p + CELL - DROP, 0, DROP * CELL);
    for (int r = 0; r < DROP; r++) {
        u8 *w = p[CELL - DROP + r];
        if (ch == 'p' || ch == 'q') memcpy(w, p[CELL - DROP - 1], CELL);
        else for (u32 k = 0; k < sizeof t / sizeof *t; k++) if (t[k].ch == ch)
            for (const char *v = t[k].row[r]; *v; v++) w[t[k].at + (v - t[k].row[r])] = (u8)(*v == ' ' ? 0 : *v <= '9' ? *v - '0' : *v - 'A' + 10);
    }
    return 1;
}
static void measure(const u8 *g, u8 *l, u8 *w) {
    int a = CELL, b = 0;
    for (int y = 0; y < CELL; y++) for (int x = 0; x < CELL; x++) if (g[y * 12 + x / 2] >> (x & 1 ? 4 : 0) & 15) { if (x < a) a = x; if (x > b) b = x; }
    *l = (u8)(a == CELL ? 0 : a); *w = (u8)(b >= a ? b - a + 1 : 10);
}
static void make(void) {
    for (u32 k = 0; k < N_MARKS; k++) measure(g_ram + glyph(MARKS + k), &m_left[k], &m_wide[k]);
    for (int k = 0; k < 62; k++) {
        const u32 code = k < 26 ? LOWER + (u32)k : k < 52 ? UPPER + (u32)k - 26 : 0x824f + (u32)k - 52;
        const u8 *s = g_ram + glyph(code);
        u8 p[CELL][CELL] = { { 0 } }, *d = g_ram + MADE + (u32)k * GLYPH;
        for (int y = 0; y < CELL; y++) for (int x = 0; x < CELL; x++) p[y][x] = s[y * 12 + x / 2] >> (x & 1 ? 4 : 0) & 15;
        low[k] = (u8)(k < 26 && tail(p, (char)('a' + k)));
        for (int y = 0; y < CELL; y++) for (int x = 0; x < CELL; x += 2) d[y * 12 + x / 2] = (u8)(p[y][x] | p[y][x + 1] << 4);
        measure(d, &left[k], &wide_[k]);
    }
    made = 1;
}
static u32 put(u32 at, u32 a, u32 b, u32 c, u32 d) { const u32 v[4] = { a, b, c, d }; memcpy(g_ram + at, v, 16); return at + 16; }
void zatch_text(Ctx *c) {
    const u32 t = c->r[4].w[0];
    const u8 *s = g_ram + R32A(t + 20);
    if (!g_lang_ready || !g_lang_text) { o_001e3a78(c); return; }
    if (!made) make();
    const int full = g_ram[0x27590c] != 0;
    const s32 W = (s32)R32A(0x275904), H = (s32)R32A(0x275908), w = (s32)R32A(t + 12), h = (s32)R32A(t + 16);
    s32 x = ((s32)R32A(t) - W / 2 + 2048) * 16;
    const s32 y0 = ((full ? (s32)R32A(t + 4) : (s32)R32A(t + 4) / 2) - H / 2 + 2048) * 16, y1 = y0 + h * (full ? 16 : 8);
    const s32 drop = DROP * h * (full ? 16 : 8) / CELL;
    u32 o = c->r[5].w[0];
    const u32 color = R32A(t + 8);
    const int grid = s[0] == 0x81 && s[1] == 0x40;                         /* righe che cominciano con uno spazio: risposte incolonnate sul riquadro */
    c->r[4].d[0] = 32; c->r[5].d[0] = 32; c->r[6].d[0] = 20; c->r[7].d[0] = R32A(0x3d1f60); c->r[8].d[0] = R32A(0x3d1f5c);
    guest_call(c, 0x1d9c58);
    const u32 tex_lo = c->r[2].w[0], tex_hi = c->r[2].w[1];
    o = put(o, 0x10000005, 0, 0x11000000, 0x50000005);
    o = put(o, 0x8004, 0x10000000, 14, 0);
    o = put(o, 0, 0, 63, 0);
    o = put(o, color, 0, 1, 0);
    o = put(o, 68, 0, 66, 0);
    o = put(o, 0x50000, 0, 71, 0);
    for (; *s; s += 2) {
        const u32 code = (u32)s[0] << 8 | s[1];
        const int k = letter(code);
        s32 step = w * 16, back = 0;
        const s32 dy = k >= 0 && low[k] ? drop : 0;
        if (!grid) {
            const u32 m = code - MARKS;
            if (k >= 0) { back = left[k] * w * 16 / CELL; step = (wide_[k] + 4) * w * 16 / CELL; }
            else if (code == 0x8140) step = w * 16 * 10 / CELL;
            else if (m < N_MARKS) { back = m_left[m] * w * 16 / CELL; step = (m_wide[m] + 4) * w * 16 / CELL; }
        }
        if (code != 0x8140) {
            o = put(o, 0x30000006, 0x3d1f70, 0x11000000, 0x50000006);
            o = put(o, 0x30000012, k >= 0 ? MADE + (u32)k * GLYPH : glyph(code), 0, 0x50000012);
            o = put(o, 0x10000007, 0, 0x11000000, 0x50000007);
            o = put(o, 0x8001, 0x60ab4000, 0x53536e, 0);
            o = put(o, 0, 0, 63, 0);
            o = put(o, tex_lo, tex_hi, 0, 0);
            o = put(o, 8, 8, 0, 0);
            o = put(o, (u32)(x - back), (u32)(y0 + dy), ~0u, 0);
            o = put(o, 376, 376, 0, 0);
            o = put(o, (u32)(x - back + w * 16), (u32)(y1 + dy), ~0u, 0);
        }
        x += step;
    }
    c->r[2].d[0] = o;
}

/* Le frasi fatte di tre immagini (inizio, nome, fine), che l'inglese mette in un altro ordine: di quanto si sposta ciascuna, come nell'eseguibile americano. */
void o_0021e650(Ctx *c); void o_0021e778(Ctx *c); void o_00220e48(Ctx *c); void o_00221310(Ctx *c);
static u32 unlock;                                                       /* le immagini del messaggio 7 dell'arcade mentre lo si disegna */
static s32 piece[3]; static int pieces = 3;                              /* il pezzo in arrivo del messaggio della storia; 3 = nessuno */
static void unlock_draw(Ctx *c, void (*f)(Ctx *)) {
    const u32 m = R32A(c->r[4].w[0] + 68);
    if (LANG_DX(1) && R32A(m + 44) == 7) unlock = R32A(m + 24);
    f(c);
    unlock = 0;
}
void zatch_unlock_a(Ctx *c) { unlock_draw(c, o_0021e650); }
void zatch_unlock_b(Ctx *c) { unlock_draw(c, o_0021e778); }
void zatch_message(Ctx *c) {                                             /* immagini, messaggio, x, y, tempo */
    const u32 id = c->r[5].w[0];
    s32 a = 0, b = 0, z = 0;
    if (id == 14) a = -40;
    else if (id - 18 < 20) { const s32 w = (s32)R32A(0x2d0000 - 432 + 4 * R32A(0x2d0000 - 584 + 4 * id)); a = 176 + 2 * w; b = 30; z = -a; }
    else if (id - 38 < 20) { const s32 w = (s32)R32A(0x2d0000 - 432 + 4 * R32A(0x2d0000 - 664 + 4 * id)); a = 177 + 2 * w; b = 8; z = -198 - 2 * w; }      /* rovesciato anche nell'americano */
    else if (id - 58 < 40) b = z = 8;
    else if (id - 98 < 59) { b = -120; z = -100; }
    if (LANG_DX(1)) { piece[0] = a; piece[1] = b; piece[2] = z; pieces = 0; }
    o_00220e48(c);
    pieces = 3;
}
void zatch_sprite(Ctx *c) {                                              /* immagini, quale, x, y, colore */
    s32 dx = 0;
    if (pieces < 3) dx = piece[pieces++];
    else if (unlock && c->r[4].w[0] == unlock) dx = c->r[5].w[0] == 2 ? 80 : c->r[5].w[0] == 10 ? -80 : 0;
    if (dx) c->r[6].d[0] = (u64)(s64)((s32)c->r[6].w[0] + dx);
    o_00221310(c);
}

/* Barra, ritratto e libro di un combattente. Finiscono nella coda delle immagini (32 byte l'una, da 0x3be680): si spostano di HUD_FAR (guest.h)
 * e il renderer (gfx/rec.c) li mette contro il bordo del 16:9: il primo a sinistra, il secondo a destra. */
extern int g_wide;
static u32 spells;                                                       /* da dove comincia nella coda la barra degli incantesimi: è l'ultima cosa disegnata, e sta al centro */
void o_00202d08(Ctx *c);
void zatch_spells(Ctx *c) { spells = R32A(0x3c6680); o_00202d08(c); }
void o_002031c8(Ctx *c);
void zatch_gauge(Ctx *c) {
    u32 k = R32A(0x3c6680);
    spells = ~0u;
    o_002031c8(c);
    const u32 all = R32A(0x3c6680);
    if (g_wide) for (const u32 e = spells < all ? spells : all, goal = R32A(0x396404); k < e; k++) {
        u8 *q = g_ram + 0x3be680 + 32 * k; s16 x; u32 im;
        memcpy(&im, q + 28, 4);
        if (im == goal) continue;                                        /* «Clear Conditions» passa di qui, ma sta al centro */
        memcpy(&x, q, 2); x = (s16)(x + HUD_FAR); memcpy(q, &x, 2);
    }
}
/* Le immagini a tutto schermo sopra il gioco (le linee di velocità del colpo finale, 528x462): spostate di VEIL_FAR, rec.c le lascia larghe quanto lo schermo. */
void o_00117290(Ctx *c);
void zatch_veil(Ctx *c) {
    u32 k = R32A(0x3c6680);
    o_00117290(c);
    if (g_wide) for (const u32 e = R32A(0x3c6680); k < e; k++) {
        u8 *q = g_ram + 0x3be680 + 32 * k; s16 id, x; u32 im;
        memcpy(&im, q + 28, 4); memcpy(&id, q + 4, 2);
        const u32 size = R32A(R32A(R32A(im) + 20 + 4 * (u32)id));        /* larghezza, altezza */
        if ((size & 0xffff) < 512 || size >> 16 < 448) continue;
        memcpy(&x, q, 2); x = (s16)(x + VEIL_FAR); memcpy(q, &x, 2);
    }
}
