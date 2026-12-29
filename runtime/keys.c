/* keys.c: tasti a copione per le prove. "300:X,360:START" preme per 6 vblank al vblank indicato;
 * "N+M:TASTO" ripete ogni M vblank (non è una durata), "N-M:TASTO" tiene premuto da N a M. "N:CASO7" da N in poi gioca a caso (levette, salti, attacchi) col seme 7. */
#include "runtime.h"
#include "keys.h"
static struct { u64 at, every, hold; u32 mask; } keys[64];
static int nkeys;
static u64 random_at; static u32 random_seed;
extern u8 g_pad_sticks[4];
static u32 key_mask(const char *n) {
    static const char *const k[16] = { "SELECT", "L3", "R3", "START", "UP", "RIGHT", "DOWN", "LEFT", "L2", "R2", "L1", "R1", "TRI", "O", "X", "SQ" };
    for (int b = 0; b < 16; b++) if (!strcmp(n, k[b])) return 1u << b;
    return 0;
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
u32 keys_now(void) {
    u32 on = random_seed && g_vblanks >= random_at ? random_keys() : 0;
    for (int k = 0; k < nkeys; k++) {
        if (g_vblanks < keys[k].at) continue;
        u64 d = g_vblanks - keys[k].at;
        if (keys[k].every) d %= keys[k].every;
        if (d < keys[k].hold && !(random_seed && g_vblanks >= random_at && keys[k].every)) on |= keys[k].mask;
    }
    return on;
}
