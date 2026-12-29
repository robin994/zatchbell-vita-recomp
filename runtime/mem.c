/* mem.c: la strada lenta degli accessi: specchi della RAM, scratchpad, registri. */
#include "runtime.h"

u8 g_mem[RAM_LEAD + RAM_SIZE + 64] __attribute__((aligned(4096)));
u8 g_spr[SPR_SIZE + 64] __attribute__((aligned(64)));
v128 g_vu0_mem[256];

void *mem_ptr(u32 a, u32 size) {
    u32 top = a >> 28;
    if (top == 7) return g_spr + (a & (SPR_SIZE - 1));
    if (top <= 3 || (top >= 8 && top <= 11)) {
        u32 p = a & (top == 3 ? 0x0fffffffu : 0x1fffffffu);       /* 0x30000000: specchio "accelerato" */
        if (p + size <= RAM_SIZE) return g_ram + p;
    }
    return NULL;
}

static COLD void lost(u32 a, const char *what) {
    static int n;
    IMPURE();
    if (n++ < 40) rt_log("memoria: %s a %08x", what, a);
}
#define HW(a) (((a) >> 28) == 1)
#define RD_(name, T, bits)                                        \
    T name(u32 a) {                                               \
        void *p = mem_ptr(a, sizeof(T));                          \
        T v = 0;                                                  \
        if (p) { memcpy(&v, p, sizeof v); return v; }             \
        if (HW(a)) { IMPURE(); return (T)hw_read(a, bits); }  \
        lost(a, "lettura");                                       \
        return 0;                                                 \
    }
#define WR_(name, T, bits)                                        \
    void name(u32 a, T v) {                                       \
        void *p = mem_ptr(a, sizeof(T));                          \
        if (p) { memcpy(p, &v, sizeof v); return; }               \
        if (HW(a)) { IMPURE(); hw_write(a, v, bits); return; } \
        lost(a, "scrittura");                                     \
    }
RD_(mem_r8, u8, 8)
RD_(mem_r16, u16, 16)
RD_(mem_r32, u32, 32)
RD_(mem_r64, u64, 64)
WR_(mem_w8, u8, 8)
WR_(mem_w16, u16, 16)
WR_(mem_w32, u32, 32)
WR_(mem_w64, u64, 64)
v128 mem_r128(u32 a) {
    void *p = mem_ptr(a, 16);
    v128 v = QZ;
    if (p) memcpy(&v, p, 16);
    else if (HW(a)) { IMPURE(); v = hw_read128(a); }
    else lost(a, "lettura");
    return v;
}
void mem_w128(u32 a, v128 v) {
    void *p = mem_ptr(a, 16);
    if (p) memcpy(p, &v, 16);
    else if (HW(a)) { IMPURE(); hw_write128(a, v); }
    else lost(a, "scrittura");
}
#ifdef STACK_CHECK
u32 stack_at(u32 a) { if (a >= RAM_SIZE) rt_fatal(NULL, "stack fuori dalla RAM: %08x", a); return a; }
#endif
