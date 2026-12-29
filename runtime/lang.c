/* lang.c: scambio di testi e voci tra la versione giapponese e quella americana.
 *
 * Il codice è sempre quello giapponese. I file stanno tutti in OUT2.CAR e l'indice è nell'ELF (voci da 28 byte: settore, settori, byte
 * occupati, byte, 0, nome, segno); i nomi sono gli stessi nei due dischi. Per cambiare lingua si riscrivono settore e dimensioni nelle voci:
 * il gioco passa il settore così com'è a chi legge, quindi si può usare un numero inventato (vedi LANG_FIRST).
 * Gli effetti sonori di un gruppo si leggono tutti insieme: le voci inglesi hanno settori virtuali contigui, nell'ordine giapponese.
 *
 * Le scene della storia (.vo) sono un elenco di fotogrammi con immagini e testi, coi tempi dell'audio parlato. Le battute inglesi sono
 * divise in un altro modo, perciò con voce e testo di lingue diverse si tengono le immagini e i tempi della lingua parlata e si prendono i
 * testi dell'altra, riallineati su quando compaiono e spariscono le immagini comuni. */
#include "runtime.h"
#include "lang.h"

int g_lang_text, g_lang_voice, g_lang_ready;
enum { SAME, TEXT, VOICE, SCENE };
typedef struct { u32 at, n, room, size; } Place;                         /* le prime quattro parole di una voce */
typedef struct { u32 guest; int kind; Place p[4]; } Entry;                /* p[testo + 2 * voce] */
typedef struct { u32 at, n; u64 off; int mix; } Extent;                   /* mix: 1 + numero della scena mista, 0 un pezzo di disco */
typedef struct { u64 voice, text; u32 nv, nt; } Mix;
typedef struct { const char *name; Place p; u64 off; } Usa;
static Entry *entries; static u32 n_entries, room_entries;
static Extent *extents; static u32 n_extents, room_extents, next_at = LANG_FIRST;
static Mix *mixes; static u32 n_mixes, room_mixes;
static Usa *usa; static u32 n_usa, room_usa;
static int usa_pack;                                                  /* il file di tools/english.py al posto della ISO americana */
static u8 *usa_elf; static u32 usa_size, usa_elf_lsn, usa_elf_size, usa_car, jap_car;
#define PUSH(a, n, room) ((n) == (room) ? (void)(((a) = realloc(a, sizeof *(a) * ((room) = (room) * 2 + 256))) || (rt_fatal(NULL, "memoria finita"), 0)) : (void)0, &(a)[(n)++])

int lang_open(const char *path) {
    u32 size;
    g_lang_ready = 0;
    if (path && (usa_pack = disc_open_pack(path, &usa_elf_size))) return g_lang_ready = 1;
    if (!path || !disc_open_usa(path, "SLUS_213.63", &usa_elf_lsn, &usa_elf_size) || !disc_open_usa(NULL, "OUT2.CAR", &usa_car, &size)) return 0;
    return g_lang_ready = 1;
}

/* ---- gli indici ---- */
static int place(const u8 *w, Place *p, u32 *name) {
    u32 v[6];
    memcpy(v, w, 24);
    if (v[4] || !v[1] || v[2] != v[1] * 2048 || v[3] > v[2] || v[3] + 2048 <= v[2]) return 0;
    *p = (Place){ v[0], v[1], v[2], v[3] }; *name = v[5];
    return 1;
}
static int by_usa(const void *a, const void *b) { return strcasecmp(((const Usa *)a)->name, ((const Usa *)b)->name); }
static const Usa *usa_find(const char *name) {
    Usa k = { name, { 0 }, 0 };
    return n_usa ? bsearch(&k, usa, n_usa, sizeof *usa, by_usa) : NULL;
}
/* zatch-english.dat: "ZBENG01\0", {file, byte dei nomi, primo settore, settori in tutto, 0, 0}, poi {nome, settore, settori, byte} per ogni
 * file e i nomi. Il bit 31 del settore dice che il file è uguale nel disco giapponese: il resto è il settore dentro il suo OUT2.CAR. */
static int pack_index(void) {
    u32 h[6];
    if (usa_elf_size < 32 || !(usa_elf = malloc(usa_elf_size)) || disc_read(DISC_USA, usa_elf, usa_elf_size) != (int)usa_elf_size) return 0;
    memcpy(h, usa_elf + 8, 24);
    if (!h[1] || h[0] > usa_elf_size / 16 || 32 + 16 * (u64)h[0] + h[1] > usa_elf_size) return 0;
    const char *names = (const char *)usa_elf + 32 + 16 * h[0];
    if (names[h[1] - 1]) return 0;
    for (u32 k = 0; k < h[0]; k++) {
        u32 v[4];
        memcpy(v, usa_elf + 32 + 16 * k, 16);
        if (v[0] >= h[1] || !v[2] || v[2] >= LANG_FIRST || v[3] > v[2] * 2048 || (!(v[1] >> 31) && (v[1] < h[2] || v[1] > h[3] || v[2] > h[3] - v[1]))) return 0;
        const u64 off = v[1] >> 31 ? (u64)(jap_car + (v[1] & 0x7fffffff)) * 2048 : DISC_USA | (u64)v[1] * 2048;
        *PUSH(usa, n_usa, room_usa) = (Usa){ names + v[0], { 0, v[2], v[2] * 2048, v[3] }, off };
    }
    qsort(usa, n_usa, sizeof *usa, by_usa);
    return n_usa > 4000;
}
static int usa_index(void) {
    if (usa_pack) return pack_index();
    u32 table; u16 count;
    if (!(usa_elf = malloc(usa_elf_size)) || disc_read(DISC_USA | (u64)usa_elf_lsn * 2048, usa_elf, usa_elf_size) != (int)usa_elf_size) return 0;
    usa_size = usa_elf_size;
    memcpy(&table, usa_elf + 28, 4); memcpy(&count, usa_elf + 44, 2);
    for (u32 k = 0; k < count && table + 32 * k + 32 <= usa_size; k++) {
        u32 ph[8];
        memcpy(ph, usa_elf + table + 32 * k, 32);
        if (ph[0] != 1 || ph[1] > usa_size || ph[4] > usa_size - ph[1]) continue;
        for (u32 o = 0; o + 24 <= ph[4]; o += 4) {
            Place p; u32 name;
            if (!place(usa_elf + ph[1] + o, &p, &name) || name < ph[2] || name - ph[2] + 5 >= ph[4]) continue;
            const char *s = (const char *)usa_elf + ph[1] + (name - ph[2]);
            if (memcmp(s, "datas", 5)) continue;
            *PUSH(usa, n_usa, room_usa) = (Usa){ s, p, DISC_USA | (u64)(usa_car + p.at) * 2048 };
        }
    }
    qsort(usa, n_usa, sizeof *usa, by_usa);
    return n_usa > 5000;
}
static int kind_of(const char *n) {
    const char *e = strrchr(n, '.');
    if (!e) return SAME;
    if (!strcmp(e, ".vag") || !strcmp(e, ".vgs")) return VOICE;
    if (!strcmp(e, ".vo")) return strstr(n, "/title_s") || strstr(n, "seki_title") ? TEXT : SCENE;
    if (!strcmp(e, ".spv") || !strcmp(e, ".spr") || !strcmp(e, ".lpa")) return TEXT;
    return (!strcmp(e, ".man") || !strcmp(e, ".mde")) && strstr(n, "/title/") ? TEXT : SAME;
}
static const Usa *partner(const char *n) {                               /* lo stesso file nel disco americano; pochi hanno cambiato nome */
    const Usa *u = usa_find(n);
    const char *t;
    char b[96];
    if ((t = strstr(n, "psd_title/title_s")) && strcmp(t + 17, "01.spv")) {
        snprintf(b, sizeof b, "%.*s/s%.2s_title.spv", (int)(t + 9 - n), n, t + 17);
        const Usa *v = usa_find(b);
        if (v) return v;
    }
    if (!u && (t = strstr(n, "etc513b"))) { snprintf(b, sizeof b, "%.*s.vag", (int)(t + 6 - n), n); u = usa_find(b); }
    return u;
}
static u32 extent(u64 off, u32 n, int mix) {
    *PUSH(extents, n_extents, room_extents) = (Extent){ next_at, n, off, mix };
    next_at += n;
    if (next_at > LANG_END) rt_fatal(NULL, "troppi settori virtuali");
    return next_at - n;
}
static Place mixed(u64 voice, const Place *v, u64 text, const Place *t) {
    u32 n = v->n + t->n + 32;                                             /* limite largo: la scena vera si costruisce quando il gioco la legge */
    *PUSH(mixes, n_mixes, room_mixes) = (Mix){ voice, text, v->size, t->size };
    return (Place){ extent(0, n, (int)n_mixes), n, n * 2048, n * 2048 };
}
/* Le scene-titolo americane dei capitoli 2-14 chiamano l'immagine "psd_title/sNN_title", che nel gioco giapponese non esiste ("title_sNN"): senza
 * cambiare il nome il gioco si chiude con "does not found". Scena letta intera e corretta in mix_build. */
static Place renamed(u64 text, const Place *t) {
    *PUSH(mixes, n_mixes, room_mixes) = (Mix){ text, 0, t->size, 0 };
    return (Place){ extent(0, t->n, (int)n_mixes), t->n, t->room, t->size };
}
static void title_names(u8 *b, u32 size) {
    for (u32 k = 0; size > 19 && k < size - 19; k++) if (!memcmp(b + k, "psd_title/s", 11) && !memcmp(b + k + 13, "_title", 6)) {
        const u8 x = b[k + 11], y = b[k + 12];
        memcpy(b + k + 10, "title_s", 7); b[k + 17] = x; b[k + 18] = y;
    }
}
void lang_index(void) {
    if (!g_lang_ready) return;
    u32 car, size, kinds[4] = { 0 }, alone = 0;
    if (disc_find("OUT2.CAR", &car, &size)) rt_fatal(NULL, "nel disco manca OUT2.CAR");
    jap_car = car;
    if (!usa_index()) { rt_log("lingua: il disco americano non è quello atteso"); g_lang_ready = 0; return; }
    for (u32 a = 0x247a80; a < 0x396500 - 24; a += 4) {                    /* .data e .rodata */
        Place p; u32 name;
        if (!place(g_ram + a, &p, &name) || name < 0x311600 || name >= 0x396500 || memcmp(g_ram + name, "datas", 5)) continue;
        const char *s = (const char *)g_ram + name;
        const int kind = kind_of(s);
        const Usa *u = kind ? partner(s) : NULL;
        const u64 jo = (u64)(jap_car + p.at) * 2048, uo = u ? u->off : 0;
        const int group = kind == VOICE && strstr(s, "/SE/");              /* nei gruppi anche i file senza corrispondente vanno in fila */
        if (!kind || (!u && !group)) continue;
        Entry *e = PUSH(entries, n_entries, room_entries);
        e->guest = a; e->kind = kind; kinds[kind]++; alone += !u;
        for (int k = 0; k < 4; k++) e->p[k] = p;
        Place q = u ? u->p : p;
        const char *title = u && kind == TEXT ? strstr(s, "/title_s") : NULL;
        if (title && !strcmp(title + 10, ".vo")) q = renamed(uo, &u->p);
        else q.at = extent(u ? uo : jo, q.n, 0);
        if (kind == TEXT) e->p[1] = e->p[3] = q;
        else if (kind == VOICE) e->p[2] = e->p[3] = q;
        else { e->p[3] = q; e->p[1] = mixed(jo, &p, uo, &u->p); e->p[2] = mixed(uo, &u->p, jo, &p); }
    }
    rt_log("lingua: %u testi, %u voci, %u scene; %u solo giapponesi", kinds[TEXT], kinds[VOICE], kinds[SCENE], alone);
    free(usa); usa = NULL; n_usa = room_usa = 0; free(usa_elf); usa_elf = NULL;
}

/* ---- le scene miste ---- */
typedef struct { const u8 *b; u32 size, images, texts, ni, nt, nf; const u8 **frame; } Scene;
static u32 r32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u32 r16(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static int scene_open(Scene *s, const u8 *b, u32 size) {
    if (size < 44 || memcmp(b, "vsdt", 4)) return 0;
    *s = (Scene){ b, size, r32(b + 8), r32(b + 12), r16(b + 20), r16(b + 22), r32(b + 24), NULL };
    u32 o = r32(b + 16);
    if (s->images + 32 * s->ni > size || s->texts + 128 * s->nt > size || s->nf > size || !s->nf || !(s->frame = malloc(sizeof *s->frame * s->nf))) return 0;
    for (u32 k = 0; k < s->nf; k++) {
        if (o + 4 > size || o + 4 + 24 * r16(b + o + 2) > size) return 0;
        s->frame[k] = b + o; o += 4 + 24 * r16(b + o + 2);
    }
    return 1;
}
typedef struct { u32 v, t; } Pair;
/* I tratti [da, a) in cui si vede l'immagine `name`. */
static u32 runs(const Scene *s, const u8 *name, Pair *out, u32 max) {
    u32 n = 0; int on = 0;
    for (u32 f = 0; f <= s->nf; f++) {
        int seen = 0;
        if (f < s->nf) {
            const u8 *p = s->frame[f];
            for (u32 k = r16(p + 2), i = 0; i < k && !seen; i++) { const u8 *e = p + 4 + 24 * i; seen = !e[0] && e[1] < s->ni && !strncmp((const char *)s->b + s->images + 32 * e[1], (const char *)name, 32); }
        }
        if (seen && !on) { if (n == max) return n; out[n].v = f; }
        if (!seen && on) out[n++].t = f;
        on = seen;
    }
    return n;
}
static int by_pair(const void *a, const void *b) { const Pair *x = a, *y = b; return x->v != y->v ? (x->v < y->v ? -1 : 1) : (x->t > y->t) - (x->t < y->t); }
static int fits(Pair a, Pair b) {                                         /* tra due ancore il passo cambia, ma non di molto */
    if (b.v <= a.v || b.t <= a.t) return 0;
    const u32 v = b.v - a.v, t = b.t - a.t;
    return (5 * t >= 3 * v && 3 * t <= 5 * v) || (v > t ? v - t : t - v) <= 24;
}
static u32 scene_mix(const Scene *v, const Scene *t, u8 *out, u32 room) {
    enum { RUNS = 64, MAX = 2048 };
    static Pair a[RUNS], b[RUNS], pair[MAX], good[MAX + 2]; static u16 len[MAX], prev[MAX];
    u32 n = 0, best = 0, m = 0;
    for (u32 i = 0; i < v->ni; i++) {
        const u8 *name = v->b + v->images + 32 * i;
        u32 x = runs(v, name, a, RUNS), y = runs(t, name, b, RUNS);
        if (!x || !y || n + 2 * x > MAX) continue;
        if (x == y) for (u32 k = 0; k < x; k++) { pair[n++] = (Pair){ a[k].v, b[k].v }; pair[n++] = (Pair){ a[k].t, b[k].t }; }
        else { pair[n++] = (Pair){ a[0].v, b[0].v }; pair[n++] = (Pair){ a[x - 1].t, b[y - 1].t }; }
    }
    qsort(pair, n, sizeof *pair, by_pair);
    const Pair end = { v->nf, t->nf };
    for (u32 i = 0; i < n; i++) {                                          /* la catena più lunga di ancore che vanno d'accordo, dall'inizio alla fine */
        len[i] = fits((Pair){ 0, 0 }, pair[i]); prev[i] = 0xffff;
        for (u32 j = 0; j < i; j++) if (len[j] && fits(pair[j], pair[i]) && len[j] >= len[i]) { len[i] = (u16)(len[j] + 1); prev[i] = (u16)j; }
        if (len[i] && (!m || len[i] > len[best]) && fits(pair[i], end)) { best = i; m = 1; }
    }
    if (m) { m = len[best]; for (u32 i = best, k = m; k; i = prev[i]) good[k--] = pair[i]; }
    good[0] = (Pair){ 0, 0 }; good[++m] = end;
    const u32 head = v->texts;
    u32 o = head + 128 * t->nt, seg = 0;
    if (o > room) return 0;
    memset(out, 0, room);
    memcpy(out, v->b, head);
    memcpy(out + head, t->b + t->texts, 128 * t->nt);
    memcpy(out + 16, &o, 4); { u16 nt = (u16)t->nt; memcpy(out + 22, &nt, 2); }
    for (u32 f = 0; f < v->nf; f++) {
        while (seg + 1 < m && good[seg + 1].v <= f) seg++;
        const Pair p = good[seg], q = good[seg + 1];
        u32 g = q.v > p.v ? p.t + (u32)((u64)(f - p.v) * (q.t - p.t) / (q.v - p.v)) : p.t;
        if (g >= t->nf) g = t->nf - 1;
        const u8 *x = v->frame[f], *y = t->frame[g];
        u8 *w = out + o; u16 c = 0;
        if (o + 4 + 24 * (r16(x + 2) + r16(y + 2)) > room) return 0;
        memcpy(w, x, 2); o += 4;
        for (u32 k = 0; k < r16(x + 2); k++) if (!x[4 + 24 * k]) { memcpy(out + o, x + 4 + 24 * k, 24); o += 24; c++; }
        for (u32 k = 0; k < r16(y + 2); k++) if (y[4 + 24 * k]) { memcpy(out + o, y + 4 + 24 * k, 24); o += 24; c++; }
        memcpy(w + 2, &c, 2);
    }
    return o;
}
static const u8 *mix_build(u32 k, u32 room) {
    static u8 *done; static u32 which = ~0u;
    if (which == k && done) return done;
    const Mix *m = &mixes[k];
    Scene v = { 0 }, t = { 0 };
    free(done); which = k;
    if (!(done = calloc(1, room))) return NULL;
    u8 *a = malloc(m->nv), *b = malloc(m->nt);
    if (a && disc_read(m->voice, a, m->nv) == (int)m->nv) {
        u32 n = 0;
        if (!m->nt) { memcpy(done, a, m->nv); title_names(done, m->nv); n = m->nv; }
        else if (b && disc_read(m->text, b, m->nt) == (int)m->nt && scene_open(&v, a, m->nv) && scene_open(&t, b, m->nt)) n = scene_mix(&v, &t, done, room);
        if (!n) { rt_log("lingua: scena %u non mista", k); memset(done, 0, room); memcpy(done, a, m->nv); }
    }
    free(v.frame); free(t.frame); free(a); free(b);
    return done;
}

/* ---- dai settori virtuali a quelli veri ---- */
u32 lang_map(u64 off, u64 *real, const u8 **mem, u32 n) {
    const u32 s = (u32)((off & ~DISC_VIRT) / 2048);
    u32 lo = 0, hi = n_extents;
    *mem = NULL;
    while (hi - lo > 1) { u32 m = (lo + hi) / 2; if (extents[m].at <= s) lo = m; else hi = m; }
    if (!n_extents || s < extents[lo].at || s - extents[lo].at >= extents[lo].n) return 0;
    const Extent *e = &extents[lo];
    const u32 in = (u32)((off & ~DISC_VIRT) - (u64)e->at * 2048), left = e->n * 2048 - in;
    if (e->mix) { const u8 *p = mix_build((u32)e->mix - 1, e->n * 2048); if (!p) return 0; *mem = p + in; }
    else *real = e->off + in;
    return n < left ? n : left;
}

/* ---- la memory card: i soli testi dentro l'eseguibile ----
 * 0x2cff48 le due fessure, 0x2cff58 le parole dei pulsanti, da 0x2cff90 i messaggi: {6 righe, quante, tipo di risposta}. Le righe usano i
 * caratteri larghi del gioco, 24 al massimo. Le stringhe stanno sotto 1 MB, dove sulla PS2 c'è il kernel. */
static const char *const card[] = {
    "This memory card (PS2)|is not formatted.|Format it and save?", "This memory card (PS2)|is not formatted.|Start the game anyway?",
    "This memory card (PS2)|is not formatted.|There is no game data.", "Game data already exists.|Overwrite it?",
    "Saving the game data.|Is this OK?", "Saving the game data.", "Loading the game data.", "Loading the game data.|Is this OK?",
    "Continuing without|saving. Is this OK?", "Checking memory card.|Do not remove it, reset|or turn off the power.",
    "Formatting|memory card (PS2).|Do not remove it, reset|or turn off the power.", "Saving the game data.|Do not remove the card,|reset or power off.",
    "Saving the icon data.|Do not remove the card,|reset or power off.", "Saving the game data.|Do not remove the card,|reset or power off.",
    "Loading the game data.|Do not remove the card,|reset or power off.", "Loading the game data.|Do not remove the card,|reset or power off.",
    "No memory card inserted.|250 KB of free space|are needed to save.|Start the game anyway?", "No memory card inserted.|Please insert a|memory card (PS2).|Continue without saving?",
    "No memory card inserted.", "The memory card|has been changed.|Save to this one?",
    "Not enough free space.|250 KB of free space|are needed to save.|Start the game anyway?", "Not enough free space.|250 KB of free space|are needed to save.|Continue without saving?",
    "No more characters can|be saved to this card.|Continue without saving?", "This card is damaged.", "Save failed.", "Save completed.", "Save completed.", "Save completed.",
    "Load failed.", "There is no game data.|Start the game anyway?", "There is no game data.", "The game data is corrupt.|Start the game anyway?",
    "The game data is corrupt.", "Format failed.", "Load completed.", "There is no|main story data.", "Load completed.", "Unknown message." };
enum { CARDS = sizeof card / sizeof *card, SLOTS = 0x2cff48, WORDS = 0x2cff60, TABLE = 0x2cff90, STRINGS = 0x80000 };
static u32 card_words[2][6], card_rows[2][CARDS][7];
static u32 wide(u32 at, const char *s, size_t n) {                         /* ASCII -> caratteri larghi Shift-JIS */
    for (; n--; s++) {
        const u8 c = (u8)*s;
        u32 w = c == ' ' ? 0x8140 : c >= '0' && c <= '9' ? 0x824f + c - '0' : c >= 'A' && c <= 'Z' ? 0x8260 + c - 'A' : c >= 'a' && c <= 'z' ? 0x8281 + c - 'a' :
                c == '.' ? 0x8144 : c == ',' ? 0x8143 : c == '?' ? 0x8148 : c == '(' ? 0x8169 : c == ')' ? 0x816a : c == ':' ? 0x8146 : 0x8149;
        g_ram[at++] = (u8)(w >> 8); g_ram[at++] = (u8)w;
    }
    g_ram[at++] = 0;
    return (at + 7) & ~7u;
}
static u32 *guest_word(u32 a) { return (u32 *)(void *)(g_ram + a); }
static const u32 word_at[6] = { SLOTS, SLOTS + 4, WORDS, WORDS + 4, WORDS + 8, WORDS + 12 };
static void card_setup(void) {
    static const char *const words[6] = { "MEMORY CARD slot 1", "MEMORY CARD slot 2", "        OK: button", "        Yes   No", "     Retry     Cancel", "     Retry     Cancel" };
    u32 at = STRINGS;
    for (int k = 0; k < 6; k++) {
        card_words[0][k] = card_words[1][k] = *guest_word(word_at[k]);
        if (words[k]) { card_words[1][k] = at; at = wide(at, words[k], strlen(words[k])); }
    }
    for (u32 k = 0; k < CARDS; k++) {
        u32 *const row = guest_word(TABLE + 32 * k); u32 n = 0;
        card_rows[0][k][0] = row[6];
        for (int j = 0; j < 6; j++) card_rows[0][k][1 + j] = row[j];
        for (const char *s = card[k]; s && n < 6; ) {
            const char *e = strchr(s, '|');
            card_rows[1][k][1 + n++] = at; at = wide(at, s, e ? (size_t)(e - s) : strlen(s));
            s = e ? e + 1 : NULL;
        }
        card_rows[1][k][0] = n;
    }
}
void lang_sync(void) {
    static int now = -1, cards;
    const int want = g_lang_ready ? (g_lang_text != 0) + 2 * (g_lang_voice != 0) : 0;
    if (want == now || !n_entries) return;
    if (!cards) { cards = 1; card_setup(); }
    now = want;
    for (u32 k = 0; k < n_entries; k++) memcpy(g_ram + entries[k].guest, &entries[k].p[want], sizeof(Place));
    for (int k = 0; k < 6; k++) *guest_word(word_at[k]) = card_words[want & 1][k];
    for (u32 k = 0; k < CARDS; k++) {
        u32 *const row = guest_word(TABLE + 32 * k);
        row[6] = card_rows[want & 1][k][0];
        for (int j = 0; j < 6; j++) row[j] = card_rows[want & 1][k][1 + j];
    }
    rt_log("lingua: testi %s, voci %s", want & 1 ? "inglesi" : "giapponesi", want & 2 ? "inglesi" : "giapponesi");
}
/* Per le prove: costruisce tutte le scene miste e le scrive in una cartella (nomi: numero d'ordine). */
void lang_dump(const char *dir) {
    char list[300]; snprintf(list, sizeof list, "%s/impronte.txt", dir);
    FILE *l = fopen(list, "w");                                          /* ogni voce in ogni lingua: dimensioni e impronta dei dati letti come li legge il gioco */
    const u32 part = getenv("PARTE") ? (u32)atoi(getenv("PARTE")) : 0, parts = getenv("PARTI") ? (u32)atoi(getenv("PARTI")) : 1;
    for (u32 k = part; l && k < n_entries; k += parts) for (int j = 0; j < 4; j++) {
        int seen = 0;
        for (int i = 0; i < j; i++) seen |= entries[k].p[i].at == entries[k].p[j].at;      /* lo stesso posto: già letto */
        if (seen) continue;
        const Place *p = &entries[k].p[j];
        u8 *b = malloc(p->n * 2048); u64 h = 14695981039346656037ull;
        const int r = disc_read(p->at >= LANG_FIRST ? DISC_VIRT | (u64)p->at * 2048 : (u64)(jap_car + p->at) * 2048, b, p->n * 2048);
        for (int o = 0; o + 8 <= r; o += 8) { u64 w; memcpy(&w, b + o, 8); h = (h ^ w) * 1099511628211ull; h ^= h >> 29; }
        fprintf(l, "%x %d %d: %u %u %u %u %d %016llx\n", entries[k].guest, entries[k].kind, j, p->at, p->n, p->room, p->size, r, (unsigned long long)h);
        free(b);
    }
    if (l) { fprintf(l, "fine\n"); fclose(l); }
    if (part) return;
    for (u32 k = 0; k < n_extents; k++) if (extents[k].mix) {
        char p[300]; snprintf(p, sizeof p, "%s/%03d.vo", dir, extents[k].mix - 1);
        const u8 *b = mix_build((u32)extents[k].mix - 1, extents[k].n * 2048);
        FILE *f = fopen(p, "wb");
        if (f && b) fwrite(b, 1, extents[k].n * 2048, f);
        if (f) fclose(f);
    }
}
