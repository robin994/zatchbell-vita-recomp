/* audio.c: il modulo dell'IOP IOPMAIN.IRX («Compo»), riscritto dal suo codice. Due server RPC:
 *
 * 0x12345679, i file. 4 {destinazione, settore, byte} -> numero; 3 {numero} -> 1 quando è arrivato. I settori sono relativi a OUT2.CAR.
 * 0x12345, il suono: {a, b, c} -> una parola.
 *   5300 carica effetti {settore, byte} -> numero del primo     5200 un effetto dopo l'altro {byte}      5500 li butta tutti
 *   8400 suona {gruppo, effetto, voce o 100}   8800 ferma l'ultimo   8600/8700 volume degli effetti
 *   50b0 prepara la musica {settore, byte}     8050 la fa partire {ripeti}   5060 la ferma   70/80c0 volume   8080 stato
 *   8b00 suona dalla memoria {settore, byte}   8c00 stereo {sì, leggi}
 * I comandi che aspettano il disco stanno in una coda, eseguita in ordine come sull'originale.
 *
 * La musica è ADPCM a 44100 Hz, sinistra e destra alternate ogni 16 KB. Due voci percorrono due metà da 16 KB ciascuna:
 * quando passano dall'una all'altra si riempie quella lasciata. Effetti a 16 kHz. Il mixer è spu.c. */
#include "runtime.h"
#include "spu.h"
#include "lang.h"

enum { HALF = 0x4000, PAIR = 2 * HALF, BGM = 0x5200, SE_FROM = 0x85200, SE_MAX = 512, QUEUE = 256, ORDERS = 32, PITCH_BGM = 3763, PITCH_SE = 1365 };
static u32 g32(const u8 *p, u32 n, u32 o) { u32 v = 0; if (p && o + 4 <= n) memcpy(&v, p + o, 4); return v; }
static void p32(u8 *p, u32 n, u32 v) { if (p && n >= 4) memcpy(p, &v, 4); }
static u32 car;                                                          /* primo settore di OUT2.CAR */
static u64 sector(u32 s) { return s >= LANG_FIRST ? DISC_VIRT | (u64)s * 2048 : (u64)(car + s) * 2048; }

/* ---- i file per la EE ---- */
typedef struct { u32 dst, at, left, done; } Order;
static Order orders[ORDERS];
static u32 or_r, or_w;
u32 g_file_loads; u64 g_file_bytes;
static void orders_step(u32 budget) {
    while (or_r != or_w && budget) {
        Order *o = &orders[or_r % ORDERS];
        u32 n = o->left < budget ? o->left : budget;
        void *p = mem_ptr(o->dst, n);
        if (n && (!p || disc_read(sector(o->at / 2048) + o->at % 2048, p, n) != (int)n)) { rt_log("FILE: %u byte dal settore %u a %08x non letti", n, o->at / 2048, o->dst); o->left = n; }
        o->dst += n; o->at += n; o->left -= n; budget -= n;
        if (!o->left) { o->done = 1; or_r++; }
    }
}
void file_call(u32 fno, const u8 *in, u32 in_size, u8 *out, u32 out_size) {
    u32 r = 0;
    if (fno == 4) {
        if (or_w - or_r == ORDERS) orders_step(~0u);
        r = or_w++ % ORDERS;
        orders[r] = (Order){ g32(in, in_size, 0), g32(in, in_size, 4) * 2048, g32(in, in_size, 8), 0 };
        g_file_loads++; g_file_bytes += orders[r].left;
        if (g_trace & 1) rt_log("FILE: settore %u, %u byte -> %08x", g32(in, in_size, 4), orders[r].left, orders[r].dst);
    } else if (fno == 3) r = orders[g32(in, in_size, 0) % ORDERS].done;
    p32(out, out_size, r);
}

/* ---- voci ---- */
static u32 vol_bgm = 0x3fff, vol_se = 0x3fff; static int stereo = 1;
static void voice(u32 core, u32 ch, u32 at, u32 pitch, u32 l, u32 r) {
    SpuReg *v = &spu_reg[core * 24 + ch];
    v->ssa = v->lsa = at; v->pitch = (u16)pitch; v->vol[0] = (s16)l; v->vol[1] = (s16)r; v->adsr1 = 15; v->adsr2 = 8128;
}
static void bgm_volume(void) {
    const u32 h = vol_bgm / 2;
    spu_reg[0].vol[0] = (s16)(stereo ? vol_bgm : h); spu_reg[0].vol[1] = (s16)(stereo ? 0 : h);
    spu_reg[1].vol[0] = (s16)(stereo ? 0 : h); spu_reg[1].vol[1] = (s16)(stereo ? vol_bgm : h);
}

/* ---- la musica ---- */
enum { STOP, LOADING = 2, READY = 3, PLAYING = 5 };
static struct { u32 at, size, pos; int state, loop, half, fill, last; } bgm;    /* fill: metà che si sta leggendo, -1 nessuna */
static u8 pair[PAIR] __attribute__((aligned(64)));
static int busy;                                                         /* di chi è la lettura in corso: 0 nessuno, 1 musica, 2 effetti, 3 da buttare */
static u32 half_at(int c, int h) { return BGM + (u32)(c * 2 + h) * HALF; }
static void bgm_read(int half) {
    u32 n = bgm.size - bgm.pos;
    if (n > PAIR) n = PAIR;
    memset(pair, 0, PAIR);
    bgm.fill = half; busy = 1;
    disc_stream_start(sector(bgm.at) + bgm.pos, pair, n);
    bgm.pos += n;
}
static u32 tail_block[2];                                                /* ultimo blocco di ogni metà, per cambiargli il segno alla partenza */
static void bgm_got(int half) {
    u32 end = HALF;
    if (bgm.pos >= bgm.size) while (end && !pair[end - 16]) end -= 16;     /* in fondo c'è silenzio: non fa parte del giro */
    if (end != HALF) end = end > 32 ? end - 32 : 16;
    bgm.last = bgm.pos >= bgm.size;
    for (u32 k = 1; k < PAIR; k += 16) pair[k] = 0;
    tail_block[half] = end - 16;
    for (int c = 0; c < 2; c++) {
        pair[(u32)c * HALF + end - 15] = bgm.last && !bgm.loop && bgm.state == PLAYING ? 1 : 3;
        memcpy(spu_mem + half_at(c, half), pair + c * HALF, HALF);
    }
    bgm.fill = -1;
}
static void bgm_stop(void) { spu_key(0, 0, 3); bgm.state = STOP; bgm.fill = -1; if (busy == 1) busy = 3; }
static void bgm_start(int loop) {
    bgm.loop = loop; bgm.half = 0; bgm.state = PLAYING;
    if (bgm.last && !loop) for (int c = 0; c < 2; c++) spu_mem[half_at(c, bgm.size > PAIR) + tail_block[bgm.size > PAIR] + 1] = 1;
    for (int c = 0; c < 2; c++) { voice(0, (u32)c, half_at(c, 0), PITCH_BGM, 0, 0); spu_reg[c].lsa = half_at(c, 1); }
    bgm_volume();
    spu_key(0, 3, 0);
}
static int want = -1;                                                    /* metà da riempire appena il disco è libero */
static void bgm_step(void) {
    if (bgm.state == LOADING && !busy) {
        if (bgm.pos == 0) bgm_read(0);
        else if (bgm.pos == PAIR && bgm.size > PAIR) bgm_read(1);
        else { bgm.state = READY; if (bgm.size <= PAIR) want = 1; }
    }
    if (bgm.state != PLAYING) return;
    if (!spu_env(0)) { bgm_stop(); return; }
    int h = spu_nax(0) >= half_at(0, 1);
    if (h != bgm.half) { bgm.half = h; for (int c = 0; c < 2; c++) spu_reg[c].lsa = half_at(c, h ^ 1); want = h ^ 1; }
    if (want >= 0 && !busy) {
        if (bgm.pos >= bgm.size && bgm.loop) bgm.pos = 0;
        if (bgm.pos < bgm.size) bgm_read(want);
        want = -1;
    }
}

/* ---- la coda ---- */
typedef struct { u32 op, a, b, c, d; } Cmd;                              /* d: 1 lettura partita */
static Cmd queue[QUEUE];
static u32 q_r, q_w, se_at = SE_FROM, se_n, se_id, se_head[SE_MAX], last_core, last_ch;
static void post(u32 op, u32 a, u32 b, u32 c) {
    if (q_w - q_r == QUEUE) { rt_log("AUDIO: coda piena, comando %x perso", op); return; }
    queue[q_w++ % QUEUE] = (Cmd){ op, a, b, c, 0 };
}
static int load(Cmd *q, u32 to) {                                        /* 1 quando è arrivato tutto */
    if (q->d) return !busy;
    if (to + q->b > SPU_MEM) { rt_log("AUDIO: %u byte non ci stanno a %x", q->b, to); return 1; }
    if (busy) return 0;
    q->d = 1; busy = 2;
    disc_stream_start(sector(q->a), spu_mem + to, q->b);
    return 0;
}
static int run(Cmd *q) {                                                 /* 0: aspetta */
    switch (q->op) {
    case 0x5300: if (!load(q, se_at)) return 0; break;
    case 0x5200: if (se_n < SE_MAX) se_head[se_n++] = se_at; se_at += q->a; break;
    case 0x50b0:
        bgm_stop(); want = -1;
        bgm.at = q->a; bgm.size = q->b; bgm.pos = 0; bgm.last = 0; bgm.loop = 1;
        if (q->b) bgm.state = LOADING;
        break;
    case 0x8050: {
        const u32 next = q_r + 1 != q_w ? queue[(q_r + 1) % QUEUE].op : 0;
        if (next == 0x50b0 || bgm.state == STOP || bgm.state == PLAYING) break;
        if (bgm.state != READY) return 0;
        bgm_start(q->a != 0);
        break; }
    case 0x8400:
        if (!q->a || q->c > 23) break;
        voice(q->b, q->c, q->a, PITCH_SE, vol_se, vol_se);
        spu_key((int)q->b, 1u << q->c, 0);
        break;
    case 0x8800: if (q->c < 24) spu_key((int)q->b, 0, 1u << q->c); break;
    case 0x8b00:
        if (!q->d) { bgm_stop(); spu_key(0, 0, 0xffffff); spu_key(1, 0, 0xffffff); }
        if (!load(q, BGM)) return 0;
        if (q->b >= 16) { spu_mem[BGM + 1] = 4; spu_mem[BGM + q->b - 15] = 3; }
        voice(0, 0, BGM, PITCH_BGM, vol_bgm / 2, 0); voice(0, 1, BGM, PITCH_BGM, 0, vol_bgm / 2);
        spu_key(0, 3, 0);
        break;
    }
    return 1;
}
static void step(void) {
    for (int turn = 0; turn < 8; turn++) {
        const u32 was = q_r; const int b0 = busy;
        if (busy) {
            const int r = disc_stream_poll();
            if (r) {
                if (r < 0) rt_log("AUDIO: lettura fallita");
                if (busy == 1) bgm_got(bgm.fill);
                busy = 0;
            }
        }
        bgm_step();
        while (q_r != q_w && run(&queue[q_r % QUEUE])) q_r++;
        if (q_r == was && busy == b0) break;
    }
}
int g_audio_off;                   /* prove: il gioco parla con un motore muto */
void audio_call(u32 fno, const u8 *in, u32 in_size, u8 *out, u32 out_size) {
    const u32 a = g32(in, in_size, 0), b = g32(in, in_size, 4), c = g32(in, in_size, 8);
    u32 r = 0;
    if ((g_trace & 1) && fno != 0x8080) rt_log("AUDIO: %x %x %x %x", fno, a, b, c);
    switch (fno & 0xfff0) {
    case 0x5060: bgm_stop(); break;
    case 0x50b0: post(0x50b0, a, b, 0); break;
    case 0x8050: post(0x8050, a, 0, 0); break;
    case 0x70: vol_bgm = a & 0x3fff; bgm_volume(); break;
    case 0x80c0: r = vol_bgm; break;
    case 0x8080: r = (u32)bgm.state; break;
    case 0x5100: spu_master[0] = spu_master[1] = 0x3fff; break;
    case 0x5200: post(0x5200, a, 0, 0); se_id++; break;
    case 0x5300: post(0x5300, a, b, 0); r = se_id; break;
    case 0x5500: q_r = q_w; se_at = SE_FROM; se_n = se_id = 0; spu_key(0, 0, 0xffffff); spu_key(1, 0, 0xffffff); break;
    case 0x8400: {                                                      /* gruppi 0-4 sul core 0, voci 4-23; gli altri e quelli senza voce sul core 1 */
        static u32 turn;
        if (c & 0x100) { last_core = a >= 5; last_ch = a * 4 + (c & 0xff) + (a < 5 ? 4 : 0); }
        else { last_core = 1; last_ch = (turn++ & 15) + 8; }
        post(0x8400, b < SE_MAX ? se_head[b] : 0, last_core, last_ch);
        break; }
    case 0x8800: post(0x8800, 0, last_core, last_ch); break;
    case 0x8600: vol_se = a; break;
    case 0x8700: r = vol_se; break;
    case 0x8b00: post(0x8b00, a, b, 0); break;
    case 0x8c00: if (!b) { stereo = a & 1; bgm_volume(); } r = (u32)stereo; break;
    }
    step();
    p32(out, out_size, r);
}

/* ---- passo, dal vblank ---- */
int g_audio_live;                  /* 1: il mixer lo chiama il thread dell'uscita audio */
static FILE *wav;
static u32 wav_frames;
static void wav_head(void) {
    u32 b = wav_frames * 4;
    u32 h[11] = { 0x46464952, b + 36, 0x45564157, 0x20746d66, 16, 0x00020001, SPU_RATE, SPU_RATE * 4, 0x00100004, 0x61746164, b };
    fseek(wav, 0, SEEK_SET); fwrite(h, 1, sizeof h, wav); fseek(wav, 0, SEEK_END);
}
void audio_wav(const char *path) { wav = fopen(path, "wb"); if (wav) wav_head(); }
void audio_vblank(void) {
    if (!car) { u32 size; if (disc_find("OUT2.CAR", &car, &size)) rt_fatal(NULL, "nel disco manca OUT2.CAR"); }
    orders_step(2 << 20);
    step();
    if (g_audio_live) return;
    static s16 pcm[960 * 2];
    u32 n = 48000 / (u32)g_hz;
    spu_mix(pcm, n);
    if (!wav) return;
    fwrite(pcm, 4, n, wav);
    wav_frames += n;
    if (wav_frames % 48000 == 0) { wav_head(); fflush(wav); }
}
