/* keys.c: tasti a copione per le prove. "300:X,360:START" preme per 6 vblank al vblank indicato;
 * "N+M:TASTO" ripete ogni M vblank (non è una durata), "N-M:TASTO" tiene premuto da N a M. "N:CASO7" da N in poi gioca a caso (levette, salti, attacchi) col seme 7.
 * "N:2O" è il secondo pad (keys_now: bit 16-31). "N:L1&R1" sono più tasti insieme, e soltanto quelli. */
#include "runtime.h"
#include "keys.h"
static struct { u64 at, every, hold; u32 mask; } keys[64];
static int nkeys;
static u64 random_at; static u32 random_seed;
extern u8 g_pad_sticks[4];
static u32 key_mask(char *n) {
    static const char *const k[16] = { "SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT", "L2", "R2", "L1", "R1", "TRI", "O", "X", "SQ" };
    u32 m = 0;
    for (char *e; n; n = e) { if ((e = strchr(n, '&'))) *e++ = 0; for (int b = 0; b < 16; b++) if (!strcmp(n + (*n == '2'), k[b])) m |= 1u << (*n == '2' ? b + 16 : b); }
    return m;
}
void keys_parse(char *s) {
    for (char *t = strtok(s, ","); t && nkeys < 64; t = strtok(NULL, ",")) {
        char *c = strchr(t, ':'), *e = strchr(t, '+'), *h = strchr(t, '-');
        if (!c) continue;
        if (!strncmp(c + 1, "CASO", 4)) { random_at = strtoull(t, NULL, 10); random_seed = (u32)atoi(c + 5) + 1; continue; }
        keys[nkeys].at = strtoull(t, NULL, 10);
        keys[nkeys].every = e && e < c ? strtoull(e + 1, NULL, 10) : 0;
        u64 to = h && h < c ? strtoull(h + 1, NULL, 10) : 0;
        keys[nkeys].hold = to > keys[nkeys].at ? to - keys[nkeys].at : 6;
        keys[nkeys++].mask = key_mask(c + 1);
    }
}
static u32 mix(u32 x) { x ^= x >> 16; x *= 0x45d9f3b; x ^= x >> 16; x *= 0x45d9f3b; return x ^ x >> 16; }
static u32 random_keys(void) {
    static const u32 act[8] = { 0x4000, 0x4000, 0x8000, 0x8000, 0x1000, 0x2000, 0x800, 0x400 };
    static const u8 axis[4] = { 0, 0x80, 0xff, 0x80 };
    u32 t = (u32)(g_vblanks - random_at), dir = mix(t / 60 + random_seed * 7919), k = mix(t / 14 + random_seed * 104729);
    u32 a = dir % 5 == 4 ? 3 : dir >> 8 & 3;                              /* un po' più spesso in avanti */
    g_pad_sticks[2] = axis[(a + 1) & 3]; g_pad_sticks[3] = axis[a == 3 ? 0 : a];
    g_pad_sticks[0] = (dir >> 12 & 7) == 0 ? 0 : (dir >> 12 & 7) == 1 ? 0xff : 0x80;
    return t % 14 < 6 ? act[k & 7] : 0;
}
/* Prove, AUTO=N[:seme][-FINE] sul Mac, auto= in prova.txt sulla console: da N a FINE gioca da solo la storia. I quattro puntatori a 0x499720 sono chi combatte,
 * boss compresi. Tiene viva la mia squadra e lascia gli avversari a zero: cadono al primo colpo a segno. Fuori dagli scontri preme O e START; dopo FINE niente. */
static s32 from; static u32 till = ~0u;
void keys_auto(const char *e) {
    const char *seed = strchr(e, ':'), *u = strrchr(e, '-');
    from = atoi(e); random_seed = seed ? (u32)atoi(seed + 1) + 1 : 1; random_at = ~0ull; if (u) till = (u32)atoi(u + 1);
}
static u32 auto_keys(void) {
    static u32 full[8], was; static u64 since;
    if (!from || g_vblanks < (u64)from) return 0;
    if (g_vblanks > till) { if (till) { random_at = ~0ull; g_pad_sticks[0] = g_pad_sticks[1] = g_pad_sticks[2] = g_pad_sticks[3] = 0x80; } return 0; }
    u32 dead = 0, mine = 0, age = 0; char line[200]; int n = 0;
    for (u32 k = 0; k < 4; k++) {                                         /* chi combatte: 0-1 i miei, 2-3 gli avversari; vita a +100, età a +0x34 */
        const u32 p = R32(0x499720 + 4 * k);
        if (p < 0x300000 || p >= 0x600000 || (k == 3 && p == R32(0x499728))) { full[k] = 0; continue; }
        s32 hp = (s32)R32(p + 100); if (k < 2) age = R32(p + 0x34);
        n += snprintf(line + n, sizeof line - (size_t)n, " %u:%d", k + 2, hp);
        if (k < 2) { mine++; if (hp > (s32)full[k]) full[k] = (u32)hp; if (age > 60) W32(p + 100, full[k]); }
        else { if (hp < 0) dead++; else if (age > 500) W32(p + 100, 0); }
    }
    u32 now = !mine ? 0 : dead ? 2 : age > 200 ? 1 : 3;
    if (now != was) { rt_log("AUTO %u: %s%s, dopo %u", (u32)g_vblanks, now == 0 ? "fuori" : now == 1 ? "scontro" : now == 2 ? "vinto" : "ingresso", n ? line : "", (u32)(g_vblanks - since)); was = now; since = g_vblanks; }
    if (now == 1) { random_at = random_at == ~0ull ? g_vblanks : random_at; return 0; }
    random_at = ~0ull; g_pad_sticks[0] = g_pad_sticks[1] = g_pad_sticks[2] = g_pad_sticks[3] = 0x80;
    /* fermo da un pezzo: una barra già piena (GIÙ) o una domanda con "No" già scelto (SINISTRA) */
    const u32 t = (u32)g_vblanks % 120, stuck = (u32)(g_vblanks - since);
    if (stuck > 2000 && t >= 90 && t < 96) return stuck / 1000 % 4 == 3 ? 0x80 : stuck / 120 % 3 ? 0 : 0x40;
    return t < 6 ? 0x2000 : t >= 60 && t < 66 && now != 2 ? 8 : 0;
}
u32 keys_now(void) {
    u32 on = auto_keys();
    on |= random_seed && g_vblanks >= random_at ? random_keys() : 0;
    for (int k = 0; k < nkeys; k++) {
        if (g_vblanks < keys[k].at) continue;
        u64 d = g_vblanks - keys[k].at;
        if (keys[k].every) d %= keys[k].every;
        if (d < keys[k].hold && !(random_seed && g_vblanks >= random_at && keys[k].every)) { if (keys[k].mask & (keys[k].mask - 1)) return keys[k].mask; on |= keys[k].mask; }
    }
    return on;
}
