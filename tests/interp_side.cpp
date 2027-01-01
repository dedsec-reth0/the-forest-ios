// The interpreter (checked against a real x86 by tests/run.sh) as a side for recomp_diff.c: translated functions against the x86
// code they were made from. Leaves where a translation leaves: whatever is not in its table.
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include "../src/interp/interp.h"
#ifndef HEAP
#define HEAP 0x30000000u  /* where made-up pointers point; 0xb0000000 finds arithmetic that is wrong above 2 GiB */
#endif

extern "C" {
uintptr_t RecompGuestBase_ __asm__("_RecompGuestBase");
uint8_t RecompMisalignedLocks[256];
void RecompCpuid(Ctx* c) { c->eax = c->ebx = c->ecx = c->edx = 0; }
typedef struct { uint32_t va; RecompFn fn; } Entry;
static uint32_t* g_va; static uint32_t g_n;
__attribute__((visibility("default"))) void SideKnown(uint32_t n, uint32_t (*va)(uint32_t)) {
    g_va = (uint32_t*)malloc(4 * n); g_n = n;
    for (uint32_t i = 0; i < n; ++i) g_va[i] = va(i);
}
__attribute__((visibility("default"))) uint32_t SideCount(void) { return g_n; }
__attribute__((visibility("default"))) uint32_t SideVa(uint32_t i) { return g_va[i]; }
__attribute__((visibility("default"))) void SideInit(uintptr_t base) { RecompGuestBase_ = base; }
}
// The image: where its code lies, the functions written by hand (NATIVE_OVERRIDES), and the helpers the translator writes in
// place (INLINE_HELPERS): nothing of those stays behind on the stack.
#ifndef SIDE_IMAGE
#define SIDE_IMAGE 0x401000, 0x1244000
#define SIDE_NATIVE 0x00808740, 0x007a8b40, 0x0084ade0
#define SIDE_INLINED 0x00c86a30, 0x00c86a50, 0x00c86a70, 0x00c88ee0, 0x00c88ef6, 0x00c89880
#endif
static const uint32_t text[] = {SIDE_IMAGE}, native[] = {SIDE_NATIVE}, inlined[] = {SIDE_INLINED};
static uint32_t g_stop;
extern "C" __attribute__((visibility("default"))) void SideStop(uint32_t pc) { g_stop = pc; }
static bool Known(uint32_t t) {
    uint32_t lo = 0, hi = g_n;
    while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (g_va[m] < t) lo = m + 1; else hi = m; }
    return lo < g_n && g_va[lo] == t;
}
// 0: returned; 1: too long; 3: a fault or an instruction it does not know; otherwise where to it left.
#ifdef JIT
#include <map>
static std::map<uint32_t, uint32_t> g_methods;  // end: start
extern "C" __attribute__((visibility("default"))) void SideMethod(uint32_t start, uint32_t size, const uint8_t*) { g_methods[start + size] = start; }
static uint32_t Method(uint32_t pc) { auto m = g_methods.upper_bound(pc); return m != g_methods.end() && m->second <= pc ? m->second : 0; }
extern "C" __attribute__((visibility("default"))) void SideSort(void) {}
#endif
extern "C" __attribute__((visibility("default"))) uint32_t SideRun(uint32_t i, Ctx* c) {
    const uint32_t entry = c->esp;
    uint32_t calls = 0;
    uint32_t pc = g_va[i], back = 0, at = 0, under[4];
    for (uint32_t n = 0; n < 3000000; ++n) {
        if (pc == g_stop && pc) return pc;
        if (pc == back) { memcpy(G(at), under, 16); back = 0; }
        const uint8_t* p = G(pc);
        const uint8_t op = p[0];
        const bool call = op == 0xe8 || (op == 0xff && ((p[1] >> 3 & 7) == 2)), jump = op == 0xe9 || (op == 0xff && ((p[1] >> 3 & 7) == 4)), ret = op == 0xc3 || op == 0xc2;
        uint32_t next;
        const uint32_t below = c->esp - 16;
        uint32_t before[4];
        if (call) memcpy(before, G(below), 16);
        try { next = InterpStep(c, pc); } catch (...) { return 3; }
        if (ret && c->esp > entry) return next == 0xfffffff0u ? 0 : 3;
        if (call) for (uint32_t k : inlined) if (next == k) { back = pc + 5; at = below; memcpy(under, before, 16); }
        if (call || (op == 0xff && jump && !(next >= text[0] && next < text[1]))) {
#ifdef JIT  // most of what a method calls is not in the file: the same made-up results as recomp_side.c
            if (call && (!Known(next) || next == Method(pc)) && Method(next) && Method(next) == Method(pc)) { pc = next; continue; }  // a `finally` of its own, or itself
            if (++calls > 20000) return 1;
            if (!Known(next)) {
                const uint32_t from = R32(c->esp), r = (from ^ calls * 0x9e3779b1u) * 0x85ebca6bu;
                c->esp += 4;
                c->eax = r % 5 ? HEAP + (r >> 12 & 0xffffc) : r % 3;
                c->edx = r >> 28; c->ecx = ~r;
                for (uint32_t k = 0; k < 8; ++k) c->st[k] = (double)(int32_t)(r * (2 * k + 1)) / 65536;
                if (from == 0xfffffff0u) return 0;
                if (g_methods.count(from) && !Method(from)) return 3;  // a call that throws comes last
                next = from;
            }
#else
            if (op == 0xe8 && next == pc + 5) { pc = next; continue; }  // `call next; next: pop reg` asks where it is
            for (uint32_t k : native) if (next == k) return next;
            if (!Known(next)) return next ? next : 2;
#endif
        }
        pc = next;
    }
    return 1;
}
