/* sif.c: il lato IOP. I moduli .IRX non girano: si risponde alle loro RPC. */
#include "runtime.h"

/* ---- printf del gioco ---- */
void hle_printf(Ctx *c) {
    char out[1024], spec[32];
    size_t o = 0;
    int n = 1, fn = 0;
    const char *f = mem_ptr(arg(c, 0), 1);
    u32 sp = c->r[29].w[0];
    IMPURE();
    while (f && *f && o < sizeof out - 1) {
        if (*f != '%') { out[o++] = *f++; continue; }
        size_t k = 0;
        do spec[k++] = *f++; while (k < 30 && *f && !strchr("diouxXcsfgeEGp%", *f));
        spec[k++] = *f ? *f++ : 0;
        spec[k] = 0;
        char t = spec[k - 1], clean[32];
        size_t q = 0;
        for (size_t z = 0; z < k; z++) if (spec[z] != 'l' && spec[z] != 'h') clean[q++] = spec[z];
        clean[q] = 0;
        size_t room = sizeof out - o;
        int w = 0;
        if (t == '%') { out[o++] = '%'; continue; }
        if (strchr("fgeEG", t)) { fn++; n++; w = snprintf(out + o, room, "<f>"); }
        else {
            u32 v = n < 8 ? arg(c, n) : R32(sp + 8 * (u32)(n - 8));
            n++;
            if (t == 's') { const char *s = mem_ptr(v, 1); w = snprintf(out + o, room, clean, s ? s : "(null)"); }
            else w = snprintf(out + o, room, clean, v);
        }
        if (w > 0) o += (size_t)w < room ? (size_t)w : room - 1;
    }
    out[o] = 0;
    while (o && out[o - 1] == '\n') out[--o] = 0;
    if (o) rt_log("EE| %s", out);
    ret(c, (u32)o);
}

void hle_zero(Ctx *c) { IMPURE(); ret(c, 0); }
void hle_one(Ctx *c) { IMPURE(); ret(c, 1); }
void hle_load_module(Ctx *c) {
    static int id = 20;
    IMPURE();
    const char *name = mem_ptr(arg(c, 0), 1);
    rt_log("IOP: modulo %s", name);
    ret(c, (u32)++id);
}

/* ---- fileio ---- */
static struct { int used; u32 lsn, size, pos; } fds[16];
void hle_open(Ctx *c) {
    const char *name = mem_ptr(arg(c, 0), 1);
    u32 lsn, size;
    IMPURE();
    if (!name || disc_find(name, &lsn, &size)) { rt_log("open %s: non trovato", name ? name : "?"); ret(c, ~0u); return; }
    for (int k = 3; k < 16; k++)
        if (!fds[k].used) { fds[k].used = 1; fds[k].lsn = lsn; fds[k].size = size; fds[k].pos = 0; rt_log("open %s = %d", name, k); ret(c, (u32)k); return; }
    ret(c, ~0u);
}
void hle_close(Ctx *c) { IMPURE(); fds[arg(c, 0) & 15].used = 0; ret(c, 0); }
void hle_lseek(Ctx *c) {
    int f = arg(c, 0) & 15;
    s32 off = (s32)arg(c, 1);
    IMPURE();
    fds[f].pos = arg(c, 2) == 0 ? (u32)off : arg(c, 2) == 1 ? fds[f].pos + (u32)off : fds[f].size + (u32)off;
    ret(c, fds[f].pos);
}
void hle_read(Ctx *c) {
    gfx_memory_wait();
    gfx_chain_wait();                                    /* sta per riscrivere memoria che la catena potrebbe ancora leggere */
    int f = arg(c, 0) & 15;
    u32 n = arg(c, 2), left = fds[f].size - fds[f].pos;
    void *p = mem_ptr(arg(c, 1), n);
    IMPURE();
    if (n > left) n = left;
    if (!fds[f].used || !p || disc_read((u64)fds[f].lsn * 2048 + fds[f].pos, p, n) != (int)n) { ret(c, ~0u); return; }
    fds[f].pos += n;
    ret(c, n);
}
void hle_write(Ctx *c) {
    IMPURE();
    if (arg(c, 0) <= 2) rt_log("EE| %.*s", (int)arg(c, 2), (char *)mem_ptr(arg(c, 1), arg(c, 2)));
    ret(c, arg(c, 2));
}

/* ---- RPC ----
 * sceSifClientData: +0 pkt, +4 rpc_id, +8 sema, +12 mode, +16 comando, +20 buffer,
 * +24 cbuffer, +28 funzione finale, +32 parametro, +36 server. */
void iop_call(u32 sid, u32 fno, const u8 *in, u32 in_size, u8 *out, u32 out_size, u32 out_guest);
void hle_sif_bind(Ctx *c) {
    u32 cd = arg(c, 0), sid = arg(c, 1);
    IMPURE();
    rt_log("RPC: bind %08x", sid);
    for (u32 k = 0; k < 40; k += 4) W32(cd + k, 0);
    W32(cd + 16, sid);
    W32(cd + 36, 0x000e0000u | (sid & 0xffff));   /* qualunque valore non nullo */
    ret(c, 0);
}
void hle_sif_call(Ctx *c) {
    u32 cd = arg(c, 0), fno = arg(c, 1), mode = arg(c, 2), send = arg(c, 3), ssize = arg(c, 4), recv = arg(c, 5), rsize = arg(c, 6);
    u32 end = arg(c, 7), param = R32(c->r[29].w[0]), sid = R32(cd + 16);
    u8 *in = ssize ? mem_ptr(send, ssize) : NULL, *out = rsize ? mem_ptr(recv, rsize) : NULL;
    IMPURE();
    if (g_trace & 1) rt_log("RPC %08x fn %x mode %x in %u@%08x out %u@%08x end %08x", sid, fno, mode, ssize, send, rsize, recv, end);
    iop_call(sid, fno, in, ssize, out, out ? rsize : 0, recv);
    if (end) kernel_post(end, param, 0);
    ret(c, 0);
}

/* ---- server ---- */
static u32 g32(const u8 *p, u32 off) { u32 v; memcpy(&v, p + off, 4); return v; }
static void p32(u8 *p, u32 size, u32 off, u32 v) { if (p && off + 4 <= size) memcpy(p + off, &v, 4); }

static void cd_ncmd(u32 fno, const u8 *in, u8 *out, u32 out_size) {
    if (fno == 1 || fno == 2 || fno == 3) {              /* CdRead: lsn, settori, buffer, modo, ... */
        u32 lsn = g32(in, 0), n = g32(in, 4), buf = g32(in, 8);
        void *p = mem_ptr(buf, n * 2048);
        if (g_trace & 1) rt_log("CD: lsn %u x%u -> %08x", lsn, n, buf);
        if (!p || disc_read((u64)lsn * 2048, p, n * 2048) <= 0) rt_log("CD: lettura fallita lsn %u x%u", lsn, n);
        p32(out, out_size, 0, 0);
    } else {
        p32(out, out_size, 0, 1);
        if (g_trace & 1) rt_log("CD: ncmd %x", fno);
    }
}
static void cd_search(const u8 *in, u32 in_size, u8 *out, u32 out_size) {
    /* sceCdlFILE: lsn, size, name[16], date[8] poi il percorso e l'indirizzo di ritorno */
    for (u32 k = 0; k + 4 < in_size; k++) {
        if (in[k] != '\\') continue;
        u32 lsn, size, back = g32(in, in_size == 300 ? 0x124 : in_size - 4);      /* libcdvd 2.5.3: in coda c'è lo strato del disco */
        int ok = !disc_find((const char *)in + k, &lsn, &size);
        rt_log("CD: cerca %s = %s", (const char *)in + k, ok ? "trovato" : "assente");
        if (ok && mem_ptr(back, 36)) { W32(back, lsn); W32(back + 4, size); }
        p32(out, out_size, 0, (u32)ok);
        return;
    }
    p32(out, out_size, 0, 0);
}
static void unknown_call(u32 sid, u32 fno, u32 in_size, u8 *out, u32 out_size) {
    static int n;
    if (n++ < 200) rt_log("RPC: server %08x fn %x (in %u, out %u) senza risposta", sid, fno, in_size, out_size);
    if (out) memset(out, 0, out_size);
}
void mc_call(u32 fno, const u8 *in, u8 *out, u32 out_size);
static void pad_call(const u8 *in, u8 *out, u32 out_size);
void iop_call(u32 sid, u32 fno, const u8 *in, u32 in_size, u8 *out, u32 out_size, u32 out_guest) {
    (void)out_guest;
    switch (sid) {
    case 0x80000592: p32(out, out_size, 0, 1); p32(out, out_size, 4, 0x0202); p32(out, out_size, 8, 0x0202); return;   /* CdInit */
    case 0x80000593: if (out) memset(out, 0, out_size); p32(out, out_size, 0, fno == 0x22 ? 1 : 1); return;            /* S-cmd */
    case 0x80000595: cd_ncmd(fno, in, out, out_size); return;
    case 0x80000100: case 0x80000101: pad_call(in, out, out_size); return;
    case 0x80000400: mc_call(fno, in, out, out_size); return;
    case 0x80000901: case 0x80000902: case 0x80000903: case 0x80000904: case 0x80000905: if (out) memset(out, 0, out_size); return;      /* multitap: assente */
    case 0x12345: audio_call(fno, in, in_size, out, out_size); return;
    case 0x12345679: file_call(fno, in, in_size, out, out_size); return;
    case 0x80000597: cd_search(in, in_size, out, out_size); return;
    case 0x8000059a: case 0x8000059c: p32(out, out_size, 0, 2); return;                                             /* DiskReady */
    }
    unknown_call(sid, fno, in_size, out, out_size);
}

/* ---- controller (libpad 2.4) ----
 * Ogni porta ha due aree da 128 byte; il gioco legge quella con il frame più alto.
 * +0 32 byte di dati grezzi del pad, +0x58 frame, +0x60 lunghezza, +0x70 stato, +0x71 richiesta. */
static struct { u32 area; int open; } pads[8];      /* porta * 4 + slot del multitap: c'è solo il primo */
static u32 pad_frame;
void settings_pad(u32 *buttons, u8 *sticks);
u32 g_pad_buttons = 0xffff;                         /* bit a zero = premuto */
u8 g_pad_sticks[4] = { 0x80, 0x80, 0x80, 0x80 };    /* destro x,y, sinistro x,y */
int g_pad2_on;                                      /* il secondo giocatore: porta 2 */
u32 g_pad2_buttons = 0xffff;
u8 g_pad2_sticks[4] = { 0x80, 0x80, 0x80, 0x80 };
static void pad_call(const u8 *in, u8 *out, u32 out_size) {
    u32 cmd = g32(in, 0), port = (g32(in, 4) & 1) * 4 + (g32(in, 8) & 3);
    if (g_trace & 1) rt_log("PAD: comando %x porta %u.%u, %x %x %x", cmd, port >> 2, port & 3, g32(in, 12), g32(in, 16), g32(in, 20));
    switch (cmd) {
    case 0x10: p32(out, out_size, 12, 0x040a); return;                                   /* init: versione */
    case 0x01: pads[port].area = g32(in, 16); pads[port].open = 1; p32(out, out_size, 12, 1); p32(out, out_size, 20, 0); return;
    case 0x0e: pads[port].open = 0; p32(out, out_size, 12, 1); return;                  /* chiude */
    case 0x0c: p32(out, out_size, 12, 2); return;                                      /* porte */
    case 0x0d: p32(out, out_size, 12, 1); return;                                      /* slot */
    default: p32(out, out_size, 12, 1); p32(out, out_size, 20, 1); return;   /* modo, motori: esito in +20 */
    }
}
void iop_vblank(void) {
    audio_vblank();
    pad_frame++;
    settings_pad(&g_pad_buttons, g_pad_sticks);
    for (int k = 0; k < 8; k++) {
        const int here = k == 0 || (k == 4 && g_pad2_on);
        if (!pads[k].open) continue;
        u8 *p = mem_ptr(pads[k].area + (pad_frame & 1) * 0x80, 0x80);
        if (!p) continue;
        memset(p, 0, 32);
        if (here) {
            p[1] = 0x73;                              /* analogico, 3 mezze parole */
            const u32 buttons = k ? g_pad2_buttons : g_pad_buttons;
            p[2] = (u8)buttons;
            p[3] = (u8)(buttons >> 8);
            memcpy(p + 4, k ? g_pad2_sticks : g_pad_sticks, 4);
        } else p[0] = 0xff;
        p32(p, 0x80, 0x58, pad_frame);
        p32(p, 0x80, 0x60, 32);
        p[0x70] = here ? 6 : 0;                     /* stabile / assente */
        p[0x71] = 0;                                  /* nessuna richiesta in corso */
        if (here) {                                   /* DualShock 2: digitale (4) e analogico (7), due motori */
            static const u16 modes[4] = { 4, 7 };
            static const u8 motors[8] = { 1, 2, 0, 10, 1, 1, 1, 20 };
            memcpy(p + 0x30, motors, 8);
            memcpy(p + 0x50, modes, 8);
            p[0x64] = 3; p[0x65] = 0x73; p[0x68] = 2; p[0x69] = 1; p[0x6a] = 2; p[0x72] = 1;
        }
    }
}
void sif_init(void) {}
