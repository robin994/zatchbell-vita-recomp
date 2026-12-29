/* vu0.c: i microprogrammi della VU0, che il gioco usa per le collisioni. Restano nel
 * thread del gioco: il risultato serve subito alla EE (VCALLMS e poi QMFC2/CFC2). */
#include "runtime.h"
#include "../gfx/vu.h"
#include "../gfx/vif.h"

extern v128 g_vu0_mem[256];
static Vu vu;
static Vif vif = { .cl = 1, .wl = 1 };
u64 g_vu0_calls;
const struct VuImage *vu_image(const Vu *v);                    /* vu_run.c */
int vu0_native(v128 *vf, u16 *vi, v128 *mem, const struct VuImage *m);   /* vu0_native.c */

/* Il gioco ricarica gli stessi tre programmi più volte a passo: si riconoscono dal contenuto, senza ricopiarli. */
static struct Code { u32 words, code[512 * 2]; const struct VuImage *image; } seen[4];
static struct Code *active = &seen[0];
static void load_code(u32 at, const u8 *d, u32 words) {
    if (at == 0) for (u32 k = 0; k < 4; k++)
        if (seen[k].words == words && !memcmp(seen[k].code, d, words * 4)) { active = &seen[k]; return; }
    struct Code *n = &seen[3];                                    /* l'ultimo posto si ricicla */
    for (u32 k = 0; k < 3; k++) if (!seen[k].words) { n = &seen[k]; break; }
    if (n != active) memcpy(n->code, active->code, sizeof n->code);
    for (u32 k = 0; k < words; k++) memcpy(&n->code[(at + k) & 1023], d + 4 * k, 4);
    n->words = at == 0 ? words : 1;                               /* a pezzi: non si riconosce al prossimo caricamento */
    active = n;
    vu.code = n->code; vu.code_mask = 511;
    n->image = vu_image(&vu);
}
static void run(u32 pc) {
    vu.mem = g_vu0_mem; vu.mem_mask = 255; vu.code = active->code; vu.code_mask = 511;
    vu_run(&vu, pc, &active->image);
}
static void load(const Ctx *c) {
    memcpy(vu.vf, c->vf, sizeof vu.vf); memcpy(vu.vi, c->vi, sizeof vu.vi);
    vu.acc = c->vacc; vu.q = c->q; vu.i = c->i;
}
/* Prova: la versione a mano contro l'interprete, su tutto ciò che il gioco può leggere. Gli altri registri si
 * riempiono di valori assurdi: se qualcuno li leggesse, la partita prenderebbe un'altra strada. */
static int checked(Ctx *c) {
    static v128 mem[256];
    static u32 bad;
    memcpy(mem, g_vu0_mem, sizeof mem);
    load(c);
    if (!vu0_native(c->vf, c->vi, g_vu0_mem, active->image)) return 0;
    vu.mem = mem; vu.mem_mask = 255; vu.code = active->code; vu.code_mask = 511;
    vu_interp(&vu, 0);
    int d = memcmp(mem, g_vu0_mem, sizeof mem) != 0, r = c->vi[7] != vu.vi[7];
    if (!r && vu.vi[7] && active->words < 400) r = memcmp(&c->vf[30], &vu.vf[30], 32) != 0;
    g_vu_checked++;
    if ((d || r) && ++g_vu_diffs && bad++ < 20) rt_log("VU0 a mano: diversa (memoria %d, registri %d), contatti %u / %u", d, r, vu.vi[7], c->vi[7]);
    static u64 hits; hits += vu.vi[7] != 0;
    if (g_vu_checked % 20000 == 0) rt_log("VU0 a mano: %llu confrontate, %llu con contatti, %llu diverse", (unsigned long long)g_vu_checked, (unsigned long long)hits, (unsigned long long)g_vu_diffs);
    for (int k = 10; k < 30; k++) if (k != 27) for (int j = 0; j < 4; j++) c->vf[k].w[j] = 0x7f000001u + (u32)k;
    return 1;
}
void vu0_callms(Ctx *c, u32 addr) {
    IMPURE();
    g_vu0_calls++;
    if (addr == 0 && active->image && g_vu_hand) {
        if (UNLIKELY(g_vu_check) ? checked(c) : vu0_native(c->vf, c->vi, g_vu0_mem, active->image)) return;
    }
    load(c);
    run(addr / 8);
    memcpy(c->vf, vu.vf, sizeof vu.vf); memcpy(c->vi, vu.vi, sizeof vu.vi);
    c->vacc = vu.acc; c->q = vu.q; c->i = vu.i;
}
/* VIF0: microcodice e dati per la memoria della VU0. */
void vif0_feed(const u8 *d, u32 n) {
    static u8 buf[8192];
    static u32 len;
    const u8 *in = d;                                             /* senza un resto in sospeso si legge dove sta */
    if (len) {
        if (len + n > sizeof buf) rt_fatal(NULL, "VIF0: pacchetto troppo lungo");
        memcpy(buf + len, d, n); in = buf;
    }
    len += n;
    u32 at = 0;
    while (len - at >= 4) {
        u32 w; memcpy(&w, in + at, 4);
        u32 imm = w & 0xffff, num = w >> 16 & 255, cmd = w >> 24 & 127, need = 4;
        if (cmd == 0x4a) {
            need += (num ? num : 256) * 8;
            if (len - at < need) break;
            load_code(imm * 2, in + at + 4, need / 4 - 1);
        } else if (cmd >= 0x60) {
            need += vif_unpack_size(&vif, cmd, num);
            if (len - at < need) break;
            vif_unpack(&vif, g_vu0_mem, 255, cmd, imm, num, in + at + 4);
        } else if (cmd == 0x20 || cmd == 0x30 || cmd == 0x31) {
            need = cmd == 0x20 ? 8 : 20;
            if (len - at < need) break;
            memcpy(cmd == 0x20 ? (void *)&vif.mask : cmd == 0x30 ? (void *)vif.row : (void *)vif.col, in + at + 4, need - 4);
        } else if (cmd == 1) { vif.cl = imm & 255; vif.wl = imm >> 8; }
        else if (cmd == 5) vif.mode = imm & 3;
        else if (cmd == 0x14 || cmd == 0x15) run(imm);
        else if (cmd && cmd != 0x10 && cmd != 4 && cmd != 7) rt_log("VIF0: comando ignoto %08x", w);
        at += need;
    }
    len -= at;
    if (len > sizeof buf) rt_fatal(NULL, "VIF0: pacchetto troppo lungo");
    memmove(buf, in + at, len);
}
