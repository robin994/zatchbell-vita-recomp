/* spu.c: SPU2 in C. 48 voci ADPCM con inviluppo e tono, volumi, riverbero.
 *
 * Il motore audio (audio.c, thread del gioco) scrive i registri; un solo thread chiama spu_mix.
 * Accensioni e spegnimenti passano da maschere atomiche, una volta per passo: tutto il resto
 * sono parole singole, che il mixer rilegge a ogni blocco. */
#include "runtime.h"
#include "spu.h"
#include <math.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

SpuReg spu_reg[SPU_HW];
u8 spu_mem[SPU_MEM] __attribute__((aligned(64)));
s16 spu_master[2] = { 0x3fff, 0x3fff }, spu_wet[2];
u32 spu_send[2];
static u32 key_on[2], key_off[2], endx[2];

enum { OFF, ATTACK, DECAY, SUSTAIN, RELEASE };
typedef struct {
    int phase, level, wait;
    u32 at;                      /* prossimo blocco da decodificare */
    u32 now;                     /* blocco in ascolto */
    u32 lsa;
    s32 h1, h2;
    u32 frac;                    /* posizione in pcm, 12 bit di frazione */
    int stop;                    /* fine senza ripetizione: il prossimo blocco non c'è */
    s16 pcm[3 + 28];             /* 3 campioni del blocco prima, 28 del blocco */
} Voice;
static Voice voices[SPU_HW];
static u32 lsa_seen[SPU_HW];

void spu_key(int core, u32 on, u32 off) {
    if (off) __atomic_fetch_or(&key_off[core], off, __ATOMIC_RELEASE);
    if (on) __atomic_fetch_or(&key_on[core], on, __ATOMIC_RELEASE);
}
static int waiting(int v) { return __atomic_load_n(&key_on[v / 24], __ATOMIC_ACQUIRE) >> (v % 24) & 1; }
int spu_env(int v) {
    if (waiting(v)) return 1;
    int l = __atomic_load_n(&voices[v].level, __ATOMIC_RELAXED);
    return __atomic_load_n(&voices[v].phase, __ATOMIC_RELAXED) == OFF ? 0 : l ? l : 1;
}
u32 spu_endx(int c) { return __atomic_load_n(&endx[c], __ATOMIC_ACQUIRE) & ~__atomic_load_n(&key_on[c], __ATOMIC_ACQUIRE); }
u32 spu_nax(int v) { return waiting(v) ? spu_reg[v].ssa : __atomic_load_n(&voices[v].now, __ATOMIC_RELAXED); }

/* ---- ADPCM: 16 byte = 28 campioni ---- */
static void decode(Voice *o, int v) {
    static const s16 F[16][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };
    const u8 *b = spu_mem + (o->at & (SPU_MEM - 16));
    int sh = b[0] & 15, fl = b[1];
    s32 f1 = F[b[0] >> 4][0], f2 = F[b[0] >> 4][1], h1 = o->h1, h2 = o->h2;
    s16 *d = o->pcm + 3;
    memcpy(o->pcm, o->pcm + 28, 6);
    if (sh > 12) sh = 9;
    for (int k = 0; k < 28; k++) {
        s32 s = (s16)((u32)(b[2 + (k >> 1)] >> ((k & 1) * 4)) << 12) >> sh;
        s += (h1 * f1 + h2 * f2 + 32) >> 6;
        s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
        h2 = h1; h1 = s; d[k] = (s16)s;
    }
    o->h1 = h1; o->h2 = h2;
    if (fl & 4) o->lsa = o->at & ~15u;
    __atomic_store_n(&o->now, o->at & (SPU_MEM - 16), __ATOMIC_RELAXED);
    o->at += 16;
    if (fl & 1) { __atomic_fetch_or(&endx[v / 24], 1u << (v % 24), __ATOMIC_RELEASE); o->at = o->lsa; if (!(fl & 2)) o->stop = 1; }
}

/* ---- inviluppo ---- */
static void env_step(Voice *o, const SpuReg *r) {
    int rate, exp, dec, target = -1;
    if (o->wait > 0) { o->wait--; return; }
    switch (o->phase) {
    case ATTACK: rate = r->adsr1 >> 8 & 0x7f; exp = r->adsr1 >> 15; dec = 0; target = 0x7fff; break;
    case DECAY: rate = (r->adsr1 >> 4 & 15) << 2; exp = 1; dec = 1; target = ((r->adsr1 & 15) + 1) << 11; break;
    case SUSTAIN: rate = r->adsr2 >> 6 & 0x7f; exp = r->adsr2 >> 15; dec = r->adsr2 >> 14 & 1; break;
    default: rate = (r->adsr2 & 31) << 2; exp = r->adsr2 >> 5 & 1; dec = 1; break;
    }
    int sh = rate >> 2, st = dec ? -8 + (rate & 3) : 7 - (rate & 3);
    int wait = 1 << (sh > 11 ? sh - 11 : 0);
    st *= 1 << (sh < 11 ? 11 - sh : 0);
    if (rate == 0x7f) { st = 0; wait = 64; }
    if (exp && !dec && o->level > 0x6000) wait *= 4;
    if (exp && dec) st = (st * o->level) >> 15;
    int l = o->level + st;
    l = l < 0 ? 0 : l > 0x7fff ? 0x7fff : l;
    o->wait = wait - 1;
    __atomic_store_n(&o->level, l, __ATOMIC_RELAXED);
    if (o->phase == ATTACK && l >= target) o->phase = DECAY;
    else if (o->phase == DECAY && l <= (target > 0x7fff ? 0x7fff : target)) o->phase = SUSTAIN;
    else if (o->phase == RELEASE && !l) __atomic_store_n(&o->phase, OFF, __ATOMIC_RELAXED);
}
/* L'inviluppo è lineare a tratti: si calcola ogni 8 campioni e si interpola. */
enum { ENV = 8 };

/* ---- interpolazione: 4 campioni, 256 fasi; la stessa morbidezza del filtro gaussiano dell'originale ---- */
static float fir[256][4] __attribute__((aligned(16)));
static void fir_init(void) {
    for (int k = 0; k < 256; k++) {
        float t = (float)k / 256, t2 = t * t, t3 = t2 * t, a = 0.9f;
        float b[4] = { (1 - 3 * t + 3 * t2 - t3) / 6, (4 - 6 * t2 + 3 * t3) / 6, (1 + 3 * t + 3 * t2 - 3 * t3) / 6, t3 / 6 };
        float c[4] = { (-t + 2 * t2 - t3) / 2, (2 - 5 * t2 + 3 * t3) / 2, (t + 4 * t2 - 3 * t3) / 2, (-t2 + t3) / 2 };
        for (int j = 0; j < 4; j++) fir[k][j] = a * b[j] + (1 - a) * c[j];
    }
}

/* ---- riverbero: rete dell'SPU a 24 kHz, un quadro ogni due ---- */
typedef struct { u16 r[32]; } Preset;
enum { dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL, vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2,
    dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN };
static const Preset hall = { { 0x01a5, 0x0139, 0x6000, 0x5000, 0x4c00, 0xb800, 0xbc00, 0xc000, 0x6000, 0x5c00, 0x15ba, 0x11bb, 0x14c2, 0x10bd, 0x11bc, 0x0dc1,
    0x11c0, 0x0dc3, 0x0dc0, 0x09c1, 0x0bc4, 0x07c1, 0x0a00, 0x06cd, 0x09c2, 0x05c1, 0x05c0, 0x041a, 0x0274, 0x013a, 0x8000, 0x8000 } };
enum { REV = 0x15bc * 4 };       /* campioni usati da HALL */
static float rev[REV], rv[32];
static int ra[32], rev_at, rev_mode;
static float send[2][SPU_BLOCK];
static float rev_prev[2], rev_down[2][3];
void spu_reverb(int mode) { __atomic_store_n(&rev_mode, mode, __ATOMIC_RELAXED); }
static void rev_init(void) {
    for (int k = 0; k < 32; k++) { rv[k] = (float)(s16)hall.r[k] / 32768; ra[k] = hall.r[k] * 4; }
}
INL float *cell(int off) { int k = rev_at + off; k = k >= REV ? k - REV : k < 0 ? k + REV : k; return rev + k; }
static float rev_side(float in, int same, int dsame, int diff, int ddiff, const int *comb, int apf1, int apf2) {
    float s = *cell(ra[same] - 1), d = *cell(ra[diff] - 1), o;
    s += (in + *cell(ra[dsame]) * rv[vWALL] - s) * rv[vIIR];
    d += (in + *cell(ra[ddiff]) * rv[vWALL] - d) * rv[vIIR];
    *cell(ra[same]) = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
    *cell(ra[diff]) = d > 32767 ? 32767 : d < -32768 ? -32768 : d;
    o = rv[vCOMB1] * *cell(ra[comb[0]]) + rv[vCOMB2] * *cell(ra[comb[1]]) + rv[vCOMB3] * *cell(ra[comb[2]]) + rv[vCOMB4] * *cell(ra[comb[3]]);
    float a = *cell(ra[apf1] - ra[dAPF1]);
    o -= rv[vAPF1] * a; *cell(ra[apf1]) = o; o = o * rv[vAPF1] + a;
    a = *cell(ra[apf2] - ra[dAPF2]);
    o -= rv[vAPF2] * a; *cell(ra[apf2]) = o; o = o * rv[vAPF2] + a;
    return o;
}
static void reverb(float *l, float *r, u32 n) {
    static const int CL[4] = { mLCOMB1, mLCOMB2, mLCOMB3, mLCOMB4 }, CR[4] = { mRCOMB1, mRCOMB2, mRCOMB3, mRCOMB4 };
    float wl = (float)spu_wet[0] / 32768, wr = (float)spu_wet[1] / 32768;
    for (u32 k = 0; k + 1 < n; k += 2) {
        float il = (rev_down[0][0] + 2 * send[0][k] + send[0][k + 1]) * 0.25f, ir = (rev_down[1][0] + 2 * send[1][k] + send[1][k + 1]) * 0.25f;
        rev_down[0][0] = send[0][k + 1]; rev_down[1][0] = send[1][k + 1];
        float ol = rev_side(il, mLSAME, dLSAME, mLDIFF, dRDIFF, CL, mLAPF1, mLAPF2);
        float or = rev_side(ir, mRSAME, dRSAME, mRDIFF, dLDIFF, CR, mRAPF1, mRAPF2);
        if (++rev_at >= REV) rev_at = 0;
        l[k] += (ol + rev_prev[0]) * 0.5f * wl; l[k + 1] += ol * wl;
        r[k] += (or + rev_prev[1]) * 0.5f * wr; r[k + 1] += or * wr;
        rev_prev[0] = ol; rev_prev[1] = or;
    }
}

/* ---- mixer ---- */
static float bus[2][SPU_BLOCK];
static void keys(void) {
    for (int c = 0; c < 2; c++) {
        u32 on = __atomic_exchange_n(&key_on[c], 0, __ATOMIC_ACQ_REL), off = __atomic_exchange_n(&key_off[c], 0, __ATOMIC_ACQ_REL);
        for (; off; off &= off - 1) {
            Voice *o = &voices[c * 24 + __builtin_ctz(off)];
            if (o->phase != OFF) { o->phase = RELEASE; o->wait = 0; }
        }
        if (on) __atomic_fetch_and(&endx[c], ~on, __ATOMIC_RELEASE);
        for (; on; on &= on - 1) {
            int v = c * 24 + __builtin_ctz(on);
            Voice *o = &voices[v];
            memset(o, 0, sizeof *o);
            o->at = o->now = spu_reg[v].ssa & (SPU_MEM - 16);
            o->lsa = lsa_seen[v] = spu_reg[v].lsa;
            o->frac = 28 << 12;              /* il primo blocco si decodifica subito */
            o->phase = ATTACK;
        }
    }
}
static void voice_mix(int v, u32 n, int wet) {
    Voice *o = &voices[v];
    const SpuReg *r = &spu_reg[v];
    u32 step = r->pitch > 0x3fff ? 0x3fff : r->pitch;
    if (r->lsa != lsa_seen[v]) o->lsa = lsa_seen[v] = r->lsa;
    if (!step) {                         /* in pausa: niente suono, l'inviluppo va avanti */
        for (u32 k = 0; k < n; k++) env_step(o, r);
        return;
    }
    float gl = (float)r->vol[0] * (2.0f / 32768 / 32768), gr = (float)r->vol[1] * (2.0f / 32768 / 32768);
    for (u32 k = 0; k < n; k += ENV) {
        float e0 = (float)o->level;
        for (int j = 0; j < ENV; j++) env_step(o, r);
        float e1 = (float)o->level, de = (e1 - e0) * (1.0f / ENV);
        if (o->phase == OFF) return;
        for (int j = 0; j < ENV; j++, e0 += de) {
            while (o->frac >= 28 << 12) {
                if (o->stop) { __atomic_store_n(&o->phase, OFF, __ATOMIC_RELAXED); __atomic_store_n(&o->level, 0, __ATOMIC_RELAXED); return; }
                decode(o, v);
                o->frac -= 28 << 12;
            }
            const s16 *p = o->pcm + (o->frac >> 12);
            const float *f = fir[o->frac >> 4 & 255];
#ifdef __ARM_NEON
            float32x4_t q = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vld1_s16(p))), vld1q_f32(f));
            float32x2_t h = vadd_f32(vget_low_f32(q), vget_high_f32(q));
            float s = vget_lane_f32(vpadd_f32(h, h), 0) * e0;
#else
            float s = (p[0] * f[0] + p[1] * f[1] + p[2] * f[2] + p[3] * f[3]) * e0;
#endif
            o->frac += step;
            bus[0][k + j] += s * gl; bus[1][k + j] += s * gr;
            if (wet) { send[0][k + j] += s * gl; send[1][k + j] += s * gr; }
        }
    }
}
void spu_mix(s16 *out, u32 n) {
    static int ready;
    if (!ready) { fir_init(); rev_init(); ready = 1; }
    for (; n; ) {
        u32 b = n > SPU_BLOCK ? SPU_BLOCK : n;
        int wet = __atomic_load_n(&rev_mode, __ATOMIC_RELAXED) != 0;
        keys();
        memset(bus, 0, sizeof bus);
        if (wet) memset(send, 0, sizeof send);
        for (int v = 0; v < SPU_HW; v++)
            if (voices[v].phase != OFF) voice_mix(v, b, wet && (spu_send[v / 24] >> (v % 24) & 1));
        if (wet) reverb(bus[0], bus[1], b);
        float ml = (float)spu_master[0] / 16384, mr = (float)spu_master[1] / 16384;
        for (u32 k = 0; k < b; k++) {
            float l = bus[0][k] * ml, r = bus[1][k] * mr;
            out[2 * k] = (s16)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            out[2 * k + 1] = (s16)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
        }
        out += 2 * b; n -= b;
    }
}
