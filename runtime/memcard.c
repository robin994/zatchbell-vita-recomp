/* memcard.c: la memory card diventa una cartella (g_save_dir). Risponde al server
 * 0x80000400 di libmc: ogni funzione lascia l'esito nella prima parola. */
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "runtime.h"

const char *g_save_dir = "save";
static FILE *files[8];
static char cwd[64] = "";
static int known;
static u32 g32(const u8 *p, u32 off) { u32 v; memcpy(&v, p + off, 4); return v; }

/* Il nome arriva dal gioco: si tengono solo componenti semplici, mai "..". */
static int host_path(char *out, size_t size, const char *name) {
    char full[256];
    if (*name == '/') snprintf(full, sizeof full, "%s", name + 1);
    else snprintf(full, sizeof full, "%s%s%s", cwd, *cwd ? "/" : "", name);
    if (strstr(full, "..") || strchr(full, ':') || strchr(full, '\\')) return -1;
    snprintf(out, size, "%s/%s", g_save_dir, full);
    size_t n = strlen(out);
    while (n > 1 && out[n - 1] == '/') out[--n] = 0;
    return 0;
}
/* Il gioco riscrive il salvataggio sul posto: se la console si spegne a metà, si perde tutto. Qui ogni file aperto in scrittura
 * è una copia ".nome.new", che prende il posto dell'originale solo quando il gioco lo chiude e se è stata scritta per intero.
 * L'originale passa per ".nome.old": la rename della Vita non sovrascrive. I nomi con il punto davanti il gioco non li vede. */
static struct { char path[320]; int bad; } wr[8];            /* percorso vero dei file aperti in scrittura */
static void side_path(char *out, size_t size, const char *path, const char *ext) {
    const char *cut = strrchr(path, '/');
    int n = cut ? (int)(cut + 1 - path) : 0;
    snprintf(out, size, "%.*s.%s.%s", n, path, path + n, ext);
}
static int exists(const char *path) { struct stat st; return !stat(path, &st); }
static int file_copy(const char *from, const char *to) {
    static u8 b[16384];
    FILE *a = fopen(from, "rb"), *o = a ? fopen(to, "wb") : NULL;
    size_t n;
    int ok = o != NULL;
    while (ok && (n = fread(b, 1, sizeof b, a)) > 0) ok = fwrite(b, 1, n, o) == n;
    if (a) { ok = ok && !ferror(a); fclose(a); }
    if (o && fclose(o)) ok = 0;
    return ok;
}
static FILE *write_open(int k, const char *path, u32 mode) {
    char tmp[340];
    int old = exists(path);
    if (!old && !(mode & 0x200)) return NULL;
    side_path(tmp, sizeof tmp, path, "new");
    if (old && !file_copy(path, tmp)) { remove(tmp); return NULL; }
    FILE *f = fopen(tmp, old ? "r+b" : "w+b");
    if (f) { snprintf(wr[k].path, sizeof wr[k].path, "%s", path); wr[k].bad = 0; }
    return f;
}
/* 0 se il file è a posto; altrimenti resta l'originale. */
static int write_close(int k) {
    char tmp[340], old[340], *path = wr[k].path;
    int ok = !wr[k].bad && !fflush(files[k]) && !fsync(fileno(files[k])), had;
    if (fclose(files[k])) ok = 0;
    files[k] = NULL;
    side_path(tmp, sizeof tmp, path, "new"); side_path(old, sizeof old, path, "old");
    if (ok) {
        had = exists(path);
        remove(old);
        ok = (!had || !rename(path, old)) && !rename(tmp, path);
        if (!ok && had && !exists(path)) rename(old, path);
        if (ok) remove(old);
    }
    if (!ok) { remove(tmp); rt_log("salvataggio: %s non scritto, resta quello di prima", path); }
    *path = 0;
    return ok ? 0 : -1;
}
/* All'avvio: rimette i file rimasti a metà dello scambio e butta le copie incomplete. */
static void recover(void) {
    DIR *d = opendir(g_save_dir), *e;
    struct dirent *a, *b;
    char dir[320], p[640], q[640];
    while (d && (a = readdir(d))) {
        if (a->d_name[0] == '.') continue;
        snprintf(dir, sizeof dir, "%s/%.*s", g_save_dir, 64, a->d_name);
        if (!(e = opendir(dir))) continue;
        while ((b = readdir(e))) {
            size_t n = strlen(b->d_name);
            if (n < 6 || b->d_name[0] != '.') continue;
            snprintf(p, sizeof p, "%s/%s", dir, b->d_name);
            snprintf(q, sizeof q, "%s/%.*s", dir, (int)n - 5, b->d_name + 1);
            if (!strcmp(b->d_name + n - 4, ".new")) remove(p);
            else if (!strcmp(b->d_name + n - 4, ".old")) {
                if (exists(q)) remove(p);
                else rt_log("salvataggio interrotto: %s %s", q, rename(p, q) ? "NON recuperato" : "recuperato");
            }
        }
        closedir(e);
    }
    if (d) closedir(d);
}
static void put_date(u8 *p, time_t t) {
    struct tm *m = localtime(&t);
    if (!m) return;
    p[1] = (u8)m->tm_sec; p[2] = (u8)m->tm_min; p[3] = (u8)m->tm_hour; p[4] = (u8)m->tm_mday; p[5] = (u8)(m->tm_mon + 1);
    u16 y = (u16)(m->tm_year + 1900);
    memcpy(p + 6, &y, 2);
}
static int get_dir(const char *pattern, int max, u8 *out) {
    static DIR *d;
    static char dir[320], mask[64];
    char tmp[256], *cut;
    int n = 0;
    struct dirent *e;
    snprintf(tmp, sizeof tmp, "%s", pattern);
    cut = strrchr(tmp, '/');
    snprintf(mask, sizeof mask, "%s", cut ? cut + 1 : tmp);
    if (cut) *cut = 0;
    if (host_path(dir, sizeof dir, cut ? (*tmp ? tmp : "/") : "")) return -4;
    if (d) closedir(d);
    if (!(d = opendir(dir))) return -4;
    size_t keep = strcspn(mask, "*?");
    /* come sulla scheda vera, una cartella elenca prima "." e ".." */
    int dots = !strcmp(mask, "*") && strcmp(dir, g_save_dir) ? 2 : 0;
    for (int k = 0; (k < dots || (e = readdir(d))) && (max < 0 || n < max); k++) {
        const char *name = k < dots ? (k ? ".." : ".") : e->d_name;
        char p[640];
        struct stat st;
        if (k >= dots && name[0] == '.') continue;
        if (mask[keep] ? strncmp(name, mask, keep) != 0 : strcmp(name, mask) != 0) continue;
        snprintf(p, sizeof p, "%s/%s", dir, k < dots ? "" : name);
        if (stat(p, &st)) continue;
        if (!out) { n++; continue; }                         /* solo il conto */
        u8 *o = out + 64 * n++;
        u32 size = S_ISDIR(st.st_mode) ? 0 : (u32)st.st_size;
        u16 attr = S_ISDIR(st.st_mode) ? 0x8427 : 0x8497;
        memset(o, 0, 64);
        put_date(o, st.st_mtime); put_date(o + 8, st.st_mtime);
        memcpy(o + 16, &size, 4); memcpy(o + 20, &attr, 2);
        snprintf((char *)o + 32, 32, "%.31s", name);
    }
    closedir(d); d = NULL;
    return n;
}
void mc_call(u32 fno, const u8 *in, u8 *out, u32 out_size) {
    s32 res = 0;
    char path[320];
    const char *name = (const char *)in + 0x14;
    if (g_trace & 1) rt_log("scheda: fn %x '%s' %x %x %x %x %x", fno, (fno == 2 || fno >= 0xc) && fno != 0xfe ? name : "", g32(in, 0), g32(in, 4), g32(in, 8), g32(in, 12), g32(in, 16));
    switch (fno) {
    case 0xfe: {
        u32 v[3] = { 0, 0x20a, 0x20e };
        mkdir(g_save_dir, 0777);
        static int done;                                     /* il gioco lo richiede più volte: la pulizia solo all'avvio */
        if (!done) { done = 1; recover(); }
        memcpy(out, v, out_size < 12 ? out_size : 12);
        return; }
    case 0x01: {                                             /* GetInfo: tipo, KB liberi, formattata */
        u8 *p = mem_ptr(g32(in, 0x1c), 0xc0);
        u32 slot0 = g32(in, 4) == 0, type = slot0 ? 2 : 0, spare = slot0 ? 8000 : 0, fmt = slot0;
        if (p) { memcpy(p, &type, 4); memcpy(p + 4, &spare, 4); memcpy(p + 0x90, &fmt, 4); }
        res = !slot0 ? -2 : known ? 0 : -1;                  /* -1: scheda cambiata dall'ultima volta */
        if (slot0) known = 1;
        break; }
    case 0x02: {
        u32 mode = g32(in, 8);
        int k;
        if (host_path(path, sizeof path, name)) { res = -4; break; }
        if (mode & 0x40) { res = mkdir(path, 0777) ? -4 : 0; break; }
        for (k = 0; k < 8 && files[k]; k++) {}
        if (k == 8) { res = -7; break; }
        /* Zatch crea i file col solo 0x200 (creazione), senza il 2 della scrittura */
        if (exists(path) && !(mode & 0x202)) { files[k] = fopen(path, "rb"); wr[k].path[0] = 0; }
        else if (mode & 0x202) files[k] = write_open(k, path, mode);
        res = files[k] ? k : -4;
        break; }
    case 0x03: {
        u32 f = g32(in, 0) & 7;
        if (!files[f]) { res = -4; break; }
        if (wr[f].path[0]) res = write_close((int)f) ? -8 : 0;
        else { fclose(files[f]); files[f] = NULL; }
        break; }
    case 0x04: {                                             /* Seek: rende la nuova posizione */
        static const int from[3] = { SEEK_SET, SEEK_CUR, SEEK_END };
        u32 f = g32(in, 0) & 7, m = g32(in, 0x14);
        res = files[f] && m < 3 && !fseek(files[f], (s32)g32(in, 0x10), from[m]) ? (s32)ftell(files[f]) : -4;
        break; }
    case 0x05: {
        u32 f = g32(in, 0) & 7, n = g32(in, 0xc);
        u8 *p = mem_ptr(g32(in, 0x18), n), *q = mem_ptr(g32(in, 0x1c), 16);
        if (q) memset(q, 0, 8);                              /* niente code non allineate da ricopiare */
        res = files[f] && p ? (s32)fread(p, 1, n, files[f]) : -4;
        break; }
    case 0x06: {
        u32 f = g32(in, 0) & 7, n = g32(in, 0xc), head = g32(in, 0x14);
        u8 *p = n ? mem_ptr(g32(in, 0x18), n) : NULL;
        if (!files[f] || head > 16 || (n && !p)) { res = -4; break; }
        res = (s32)fwrite(in + 0x20, 1, head, files[f]);
        if (n) res += (s32)fwrite(p, 1, n, files[f]);
        if (res != (s32)(head + n) || fflush(files[f])) { wr[f].bad = 1; res = -8; }
        break; }
    case 0x0c: {                                             /* Chdir */
        struct stat st;
        u8 *old = mem_ptr(g32(in, 0x10), 64);
        if (old) snprintf((char *)old, 64, "/%s", cwd);
        if (host_path(path, sizeof path, name) || stat(path, &st) || !S_ISDIR(st.st_mode)) { res = -4; break; }
        snprintf(cwd, sizeof cwd, "%s", strlen(path) > strlen(g_save_dir) ? path + strlen(g_save_dir) + 1 : "");
        break; }
    case 0x0d: {
        s32 max = (s32)g32(in, 0xc);
        u8 *p = max > 0 ? mem_ptr(g32(in, 0x10), (u32)max * 64) : NULL;   /* massimo -1 e nessuna tabella: quanti sono */
        res = p ? get_dir(name, max, p) : max < 0 ? get_dir(name, -1, NULL) : -4;
        break; }
    case 0x0f: {
        struct stat st;
        res = -4;
        if (host_path(path, sizeof path, name) || !strcmp(path, g_save_dir) || stat(path, &st)) break;
        res = remove(path) ? -4 : 0;
        break; }
    default: rt_log("scheda: funzione %x non gestita", fno);
    }
    if (g_trace & 1) rt_log("scheda: esito %d", res);
    if (out_size >= 4) memcpy(out, &res, 4);
}
