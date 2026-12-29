/* disc.c: lettura dell'immagine ISO9660 del disco originale (con le sottocartelle). */
#include "runtime.h"
#include "lang.h"

/* Un file unico, oppure una cartella (nome che finisce con /) con la ISO a pezzi da 32 MB: 000, 001, ...
 * I pezzi mancanti si possono copiare dopo: il gioco si ferma con un messaggio solo se li legge. */
#define PART_BITS 25
#ifdef __vita__                                   /* la ISO supera i 2 GB: si passa dalle chiamate del sistema */
#include <psp2/io/fcntl.h>
static int file_open(const char *p) { return sceIoOpen(p, SCE_O_RDONLY, 0); }
static void file_close(int f) { sceIoClose(f); }
static int file_read(int f, u64 off, void *dst, u32 size) { return sceIoPread(f, dst, size, (SceOff)off); }
#else
#include <fcntl.h>
#include <unistd.h>
static int file_open(const char *p) { return open(p, O_RDONLY); }
static void file_close(int f) { close(f); }
static int file_read(int f, u64 off, void *dst, u32 size) { return (int)pread(f, dst, size, (off_t)off); }
#endif
static int iso = -1, usa = -1;                    /* il disco americano: solo per testi e voci, un file unico */
static char parts[200], whole[200], usa_path[200];
static struct { int f, n; u32 used; } cache[4] = { { -1, -1, 0 }, { -1, -1, 0 }, { -1, -1, 0 }, { -1, -1, 0 } };
static int part_file(int n) {
    static u32 clock;
    int k, old = 0;
    char p[216];
    for (k = 0; k < 4; k++) {
        if (cache[k].n == n) { cache[k].used = ++clock; return cache[k].f; }
        if (cache[k].used < cache[old].used) old = k;
    }
    snprintf(p, sizeof p, "%s%03d", parts, n);
    int f = file_open(p);
    if (f < 0) return -1;
    if (cache[old].f >= 0) file_close(cache[old].f);
    cache[old].f = f; cache[old].n = n; cache[old].used = ++clock;
    return f;
}
static int iso_open(const char *p) {
    size_t n = strlen(p);
    if (n && p[n - 1] == '/') { snprintf(parts, sizeof parts, "%s", p); return part_file(0) >= 0; }
    parts[0] = 0;
    snprintf(whole, sizeof whole, "%s", p);
    return (iso = file_open(p)) >= 0;
}
volatile u32 g_disc_busy;                 /* settore che si sta leggendo + 1, 0 se nessuno: lo guarda la sentinella */
static int read_at(u64 off, void *dst, u32 size) {
    u32 done = 0;
    if (off & DISC_VIRT) {
        while (done < size) {
            u64 real; const u8 *mem;
            u32 k = lang_map(off + done, &real, &mem, size - done);
            if (!k) break;
            if (mem) memcpy((u8 *)dst + done, mem, k);
            else if (read_at(real, (u8 *)dst + done, k) != (int)k) return -1;
            done += k;
        }
        return (int)done;
    }
    if (off & DISC_USA) {
        for (int r; usa >= 0 && done < size && (r = file_read(usa, (off & ~DISC_USA) + done, (u8 *)dst + done, size - done)) > 0; ) done += (u32)r;
        return (int)done;
    }
    if (!parts[0]) {
        while (iso >= 0 && done < size) {                                 /* una lettura può tornare a metà: il gioco non lo saprebbe e userebbe dati vecchi */
            int r = file_read(iso, off + done, (u8 *)dst + done, size - done);
            if (r < 0) return -1;
            if (!r) break;                                                /* fine del disco */
            if ((u32)r < size - done) rt_log("disco: lette %d di %u byte al settore %u", r, size - done, (u32)((off + done) / 2048));
            done += (u32)r;
        }
        return iso < 0 ? -1 : (int)done;
    }
    while (done < size) {
        u64 at = off + done;
        u32 in = (u32)at & ((1u << PART_BITS) - 1), k = (1u << PART_BITS) - in;
        int n = (int)(at >> PART_BITS), f = part_file(n), r;
        if (f < 0) rt_fatal(NULL, "manca il pezzo %03d del disco in %s", n, parts);
        if (k > size - done) k = size - done;
        r = file_read(f, in, (u8 *)dst + done, k);
        if (r != (int)k) rt_fatal(NULL, "pezzo %03d del disco incompleto (%d di %u byte a %u)", n, r, k, in);
        done += k;
    }
    return (int)done;
}
int disc_read(u64 off, void *dst, u32 size) {
    g_disc_busy = (u32)(off / 2048) + 1;
    int r = read_at(off, dst, size);
    g_disc_busy = 0;
    return r;
}
/* ---- letture dei flussi audio ----
 * Con file loro, per non toccare quelli del gioco. Le fa il thread dell'audio, una fetta tra un blocco e l'altro;
 * senza quel thread (prove) si legge subito. */
static struct { u64 off; u8 *dst; u32 left; int f, n, usa, state; } str = { .f = -1, .n = -1, .usa = -1, .state = 1 };   /* state: 0 in corso, 1 fatta, -1 fallita */
int disc_stream_work(u32 max) {                          /* 1 se ha letto qualcosa */
    if (__atomic_load_n(&str.state, __ATOMIC_ACQUIRE)) return 0;
    u32 k = str.left < max ? str.left : max;
    u64 at = str.off;
    int f = -1;
    if (at & DISC_VIRT) {
        const u8 *mem;
        k = lang_map(str.off, &at, &mem, k);
        if (!k || mem) { __atomic_store_n(&str.state, -1, __ATOMIC_RELEASE); return 1; }   /* le scene miste non sono flussi */
    }
    if (at & DISC_USA) {
        at &= ~DISC_USA;
        if (str.usa < 0) str.usa = file_open(usa_path);
        f = str.usa;
    } else if (parts[0]) {
        int n = (int)(at >> PART_BITS);
        at &= (1u << PART_BITS) - 1;
        if (n != str.n) {
            char p[216];
            if (str.f >= 0) file_close(str.f);
            snprintf(p, sizeof p, "%s%03d", parts, n);
            str.f = file_open(p); str.n = n;
        }
        if (k > (1u << PART_BITS) - (u32)at) k = (1u << PART_BITS) - (u32)at;
        f = str.f;
    } else { if (str.f < 0) str.f = file_open(whole); f = str.f; }
    int bad = f < 0 || file_read(f, at, str.dst, k) != (int)k;
    str.off += k; str.dst += k; str.left -= k;
    if (bad || !str.left) __atomic_store_n(&str.state, bad ? -1 : 1, __ATOMIC_RELEASE);
    return 1;
}
void disc_stream_start(u64 off, void *dst, u32 size) {
    str.off = off; str.dst = dst; str.left = size;
    __atomic_store_n(&str.state, 0, __ATOMIC_RELEASE);
    if (!g_audio_live) while (disc_stream_work(size)) { }
}
int disc_stream_poll(void) { return __atomic_load_n(&str.state, __ATOMIC_ACQUIRE); }
typedef struct { char name[64]; u32 lsn, size; } File;
static File *files;                                             /* percorso intero, con \ tra le cartelle */
static int file_count, file_room;
static int by_name(const void *a, const void *b) { return strcmp(((const File *)a)->name, ((const File *)b)->name); }

static int dir_read(u32 lsn, u32 len, const char *path, int depth) {
    u8 s[2048];
    for (u32 b = 0; b < (len + 2047) / 2048; b++) {
        if (disc_read((u64)(lsn + b) * 2048, s, 2048) != 2048) return -1;
        for (u32 p = 0; p < 2048 && s[p]; p += s[p]) {
            u32 n = s[p + 32], at, size;
            char name[64];
            if (s[p + 33] < 2 && n == 1) continue;                   /* . e .. */
            memcpy(&at, s + p + 2, 4); memcpy(&size, s + p + 10, 4);
            if ((size_t)snprintf(name, sizeof name, "%s%.*s", path, (int)n, (const char *)s + p + 33) >= sizeof name) continue;
            if (s[p + 25] & 2) {
                size_t k = strlen(name);
                if (depth < 4 && k + 1 < sizeof name) { name[k] = '\\'; name[k + 1] = 0; if (dir_read(at, size, name, depth + 1)) return -1; }
                continue;
            }
            if (file_count == file_room && !(files = realloc(files, sizeof *files * (size_t)(file_room += 512)))) return -1;
            char *v = strchr(name, ';');
            if (v) *v = 0;
            memcpy(files[file_count].name, name, sizeof name);
            files[file_count].lsn = at; files[file_count++].size = size;
        }
    }
    return 0;
}
int disc_open(const char *path) {
    static u8 s[2048];
    if (!iso_open(path) || disc_read(16 * 2048, s, 2048) != 2048 || memcmp(s + 1, "CD001", 5)) return -1;
    u32 lsn, len;
    memcpy(&lsn, s + 156 + 2, 4);
    memcpy(&len, s + 156 + 10, 4);
    if (dir_read(lsn, len, "", 0) || !file_count) return -1;
    qsort(files, (size_t)file_count, sizeof *files, by_name);
    rt_log("disco: %d file", file_count);
    return file_count;
}
/* Il file fatto da tools/english.py al posto del disco americano: 1 se c'è tutto. In *head i byte prima dei dati. */
int disc_open_pack(const char *path, u32 *head) {
    u32 h[8]; u8 s[2048];
    const int f = file_open(path);
    if (f < 0) return 0;
    if (file_read(f, 0, h, 32) != 32 || memcmp(h, "ZBENG01", 8) || h[4] > 4096 || h[5] <= h[4] || file_read(f, (u64)(h[5] - 1) * 2048, s, 2048) != 2048) { file_close(f); return 0; }
    if (usa >= 0) file_close(usa);
    usa = f; *head = h[4] * 2048;
    snprintf(usa_path, sizeof usa_path, "%s", path);
    return 1;
}
/* Il disco americano (percorso NULL: quello già aperto): 1 se nella cartella principale c'è `name`. */
int disc_open_usa(const char *path, const char *name, u32 *lsn, u32 *size) {
    static u8 s[2048], root[34];
    if (path) {
        if (usa >= 0) file_close(usa);
        snprintf(usa_path, sizeof usa_path, "%s", path);
        if ((usa = file_open(path)) < 0) return 0;
        if (disc_read(DISC_USA | 16 * 2048, s, 2048) != 2048 || memcmp(s + 1, "CD001", 5)) { file_close(usa); usa = -1; return 0; }
        memcpy(root, s + 156, 34);
    }
    u32 at, len, n = (u32)strlen(name);
    memcpy(&at, root + 2, 4); memcpy(&len, root + 10, 4);
    for (u32 b = 0; b < (len + 2047) / 2048 && usa >= 0; b++) {
        if (disc_read(DISC_USA | (u64)(at + b) * 2048, s, 2048) != 2048) return 0;
        for (u32 p = 0; p < 2048 && s[p]; p += s[p])
            if (s[p + 32] >= n && !memcmp(s + p + 33, name, n) && (s[p + 32] == n || s[p + 33 + n] == ';')) { memcpy(lsn, s + p + 2, 4); memcpy(size, s + p + 10, 4); return 1; }
    }
    return 0;
}
int disc_find(const char *name, u32 *lsn, u32 *size);
/* Il disco giusto, e tutto intero? */
int disc_check(u64 *have, u64 *want) {
    u32 lsn, size, blocks = 0;
    u8 s[4];
    *have = *want = 0;
    if (disc_find("SLPS_254.40", &lsn, &size)) { file_count = 0; return 1; }
    if (parts[0] || disc_read(16 * 2048 + 80, s, 4) != 4) return 0;      /* a pezzi: si vede quando si leggono */
    memcpy(&blocks, s, 4);
    *want = (u64)blocks * 2048;
#ifdef __vita__
    *have = (u64)sceIoLseek(iso, 0, SCE_SEEK_END);
#else
    *have = (u64)lseek(iso, 0, SEEK_END);
#endif
    if (*have >= *want) return 0;
    file_count = 0;
    return 2;
}
int disc_find(const char *name, u32 *lsn, u32 *size) {
    File key, *f;
    char *n = key.name;
    size_t k = 0;
    const char *p = strrchr(name, ':');
    p = p ? p + 1 : name;
    while (*p == '\\' || *p == '/') p++;
    for (; *p && *p != ';' && k < sizeof key.name - 1; p++) n[k++] = (char)(*p == '/' ? '\\' : *p >= 'a' && *p <= 'z' ? *p - 32 : *p);
    n[k] = 0;
    f = bsearch(&key, files, (size_t)file_count, sizeof *files, by_name);
    if (f) { *lsn = f->lsn; *size = f->size; return 0; }
    return -1;
}
