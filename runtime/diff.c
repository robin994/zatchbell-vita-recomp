/* diff.c: prova differenziale. Mentre l'interprete porta avanti il gioco, le prime N
 * chiamate a ogni funzione vengono eseguite due volte dallo stesso stato, interpretate
 * e ricompilate, e si confrontano memoria e risultati. Dati veri, non casuali.
 * Ogni scrittura annota il valore vecchio, così si torna indietro senza copiare la RAM. */
#include <setjmp.h>
#include "runtime.h"

extern const u32 guest_out_masks[];       /* per funzione: bit 0 v0 L, 1 v0 U, 2 v1 L, 3 v1 U, 4 f0 */
extern u64 g_interp_count;
enum { MAX_NOTES = 1 << 21 };
typedef struct { u32 a; v128 old, now, want; } Note;
static Note *log_[2];
static u32 count[2];
static int side, limit;
static u16 *seen;
static jmp_buf out;
static unsigned tested, equal, impure, covered;
static u32 current;

void diff_abort(void) { longjmp(out, 1); }
void mem_note(u32 a, u32 size) {
    for (u32 q = a & ~15u; q < a + size; q += 16) {
        u8 *p = mem_ptr(q, 16);
        if (!p || count[side] >= MAX_NOTES) { if (p) diff_abort(); return; }
        Note *n = &log_[side][count[side]++];
        n->a = q;
        memcpy(&n->old, p, 16);
    }
}
static void undo(int s) {
    for (u32 k = 0; k < count[s]; k++) memcpy(&log_[s][k].now, mem_ptr(log_[s][k].a, 16), 16);
    for (u32 k = count[s]; k--;) memcpy(mem_ptr(log_[s][k].a, 16), &log_[s][k].old, 16);
}
static void redo(int s) { for (u32 k = 0; k < count[s]; k++) memcpy(mem_ptr(log_[s][k].a, 16), &log_[s][k].now, 16); }

static int index_of(u32 a) {
    u32 lo = 0, hi = guest_entry_count;
    while (lo < hi) { u32 m = (lo + hi) / 2; if (guest_entries[m].addr < a) lo = m + 1; else hi = m; }
    return lo < guest_entry_count && guest_entries[lo].addr == a ? (int)lo : -1;
}
void diff_report(void) { if (g_spec) rt_log("diff: interrotto dentro %08x, lato %s", current, side ? "ricompilato" : "interprete"); if (limit && getenv("DIFF_VISTE")) { FILE *f = fopen(getenv("DIFF_VISTE"), "w"); for (u32 k = 0; f && k < guest_entry_count; k++) if (seen[k]) fprintf(f, "%08x %u\n", guest_entries[k].addr, seen[k]); if (f) fclose(f); }
    if (limit) rt_log("diff: %u funzioni, %u chiamate provate, %u uguali, %u non confrontabili", covered, tested, equal, impure); }

static int run(int s, int n, Ctx *c) {
    side = s;
    count[s] = 0;
    g_interp_count = 0;
    g_spec = 1;
    if (setjmp(out)) { g_spec = 0; g_interpret = 1; undo(s); return 0; }
    if (s == 0) interp_call(c, guest_entries[n].addr);
    else { g_interpret = 0; guest_entries[n].fn(c); g_interpret = 1; }
    g_spec = 0;
    return 1;
}
static int hook(Ctx *c, u32 pc) {
    static Ctx c0, ci, cr;
    int n = index_of(pc);
    u32 bad = 0;
    if (g_spec || n < 0 || seen[n] >= limit) return 0;
    seen[n]++;
    current = pc;
    c0 = ci = cr = *c;
    if (!run(0, n, &ci)) { impure++; return 0; }
    undo(0);
    tested++;
    covered += seen[n] == 1;
    host_alive();
    if (!run(1, n, &cr)) { rt_log("diff %08x: il ricompilato tocca l'hardware o non finisce", pc); return 0; }
    /* Memoria, in tempo lineare: per ogni punto toccato da uno dei due si segna il valore
     * finale dell'interprete e lo si confronta con quello del ricompilato. */
    u32 sp = c0.r[29].w[0] & (RAM_SIZE - 1);
    undo(1);
    redo(0);
    for (int s = 0; s < 2; s++) for (u32 k = 0; k < count[s]; k++) memcpy(&log_[s][k].want, mem_ptr(log_[s][k].a, 16), 16);
    undo(0);
    redo(1);
    for (int s = 0; s < 2 && bad < 6; s++)
        for (u32 k = 0; k < count[s] && bad < 6; k++) {
            u32 a = log_[s][k].a;
            v128 want = log_[s][k].want, got;
            if (a < sp && a + 0x80000 > sp) continue;       /* sotto sp lo stack non conta */
            memcpy(&got, mem_ptr(a, 16), 16);
            for (int w = 0; w < 4; w++)
                if (want.w[w] != got.w[w]) { rt_log("diff %08x: [%08x] interprete %08x ricompilato %08x", pc, a + 4 * (u32)w, want.w[w], got.w[w]); bad++; }
        }
    undo(1);
    u32 m = guest_out_masks[n];
    for (int k = 0; k < 4; k++)
        if ((m >> k & 1) && ci.r[2 + k / 2].w[k & 1] != cr.r[2 + k / 2].w[k & 1]) {
            rt_log("diff %08x: v%d.%c interprete %08x ricompilato %08x", pc, k / 2, "LU"[k & 1], ci.r[2 + k / 2].w[k & 1], cr.r[2 + k / 2].w[k & 1]);
            bad++;
        }
    if ((m >> 4 & 1) && F2I(ci.f[0]) != F2I(cr.f[0])) { rt_log("diff %08x: f0 interprete %08x ricompilato %08x", pc, F2I(ci.f[0]), F2I(cr.f[0])); bad++; }
    if (!bad) equal++;
    return 0;      /* si rifà interpretando dallo stato di partenza: così si provano anche le chiamate interne */
}
void diff_setup(int calls) {
    limit = calls;
    seen = calloc(guest_entry_count, sizeof *seen);
    log_[0] = malloc(sizeof(Note) * MAX_NOTES);
    log_[1] = malloc(sizeof(Note) * MAX_NOTES);
    g_interpret = 1;
    g_call_hook = hook;
    atexit(diff_report);
}
