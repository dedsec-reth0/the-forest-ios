/* One translation of an image as a library for recomp_diff.c: whatever leaves the translated code ends the run there. */
#include <setjmp.h>
#include <string.h>
#include "runtime.h"
#ifndef HEAP
#define HEAP 0x30000000u  /* where made-up pointers point; 0xb0000000 finds arithmetic that is wrong above 2 GiB */
#endif

uintptr_t RecompGuestBase_ __asm__("_RecompGuestBase");
volatile int g_interp_poll = 0;
uint32_t g_reader_turns = 60;
typedef struct { uint32_t va; RecompFn fn; } Entry;
#ifdef JIT  /* Mono's methods: matched with the recorded machine code as src/host/jit_aot.cpp does it */
#include "../src/host/jit_aot.h"
#include <stdlib.h>
extern const JitMethod* const g_jit_parts[];
extern const uint32_t* const g_jit_counts[];
extern const uint32_t g_jit_part_count;
static Entry TABLE[200000];
static uint32_t COUNT;
static int Same(const JitMethod* m, const uint8_t* p) {
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t k = 0;
    for (uint32_t i = 0; i < m->size;) {
        if (k < m->live_count && (m->live[k] & 0x7fffffffu) == i) {
            if (m->live[k] >> 31 && p[i] != 0xe8) return 0;
            i += m->live[k++] >> 31 ? 5 : 4;
            continue;
        }
        h = (h ^ p[i++]) * 0x100000001b3ull;
    }
    return h == m->hash;
}
static int ByStart(const void* a, const void* b) { const uint32_t x = ((const Entry*)a)->va, y = ((const Entry*)b)->va; return x < y ? -1 : x > y; }
__attribute__((visibility("default"))) void SideMethod(uint32_t start, uint32_t size, const uint8_t* code) {
    for (uint32_t p = 0; p < g_jit_part_count; ++p)
        for (const JitMethod* m = g_jit_parts[p]; m < g_jit_parts[p] + *g_jit_counts[p]; ++m)
            if (m->size == size && Same(m, code)) { TABLE[COUNT++] = (Entry){start, m->fn}; return; }
}
__attribute__((visibility("default"))) void SideSort(void) { qsort(TABLE, COUNT, sizeof *TABLE, ByStart); }
#else
#define JOIN_(a, b) a##b
#define JOIN(a, b) JOIN_(a, b)
#ifdef IMAGE  /* player, mono, fmod... */
#define TABLE JOIN(g_recomp_table_, IMAGE)
#define COUNT JOIN(g_recomp_count_, IMAGE)
#endif
extern const Entry TABLE[];
extern const uint32_t COUNT;
#endif
static jmp_buf out;
static uint32_t left_to, calls;
static Ctx* at;
__attribute__((noreturn)) static void Leave(Ctx* c, uint32_t why) { at = c; left_to = why ? why : 2; longjmp(out, 1); }
void RecompDispatch(Ctx* c, uint32_t t) {
    uint32_t lo = 0, hi = COUNT;
    if (++calls > 20000) Leave(c, 1);
    while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (TABLE[m].va < t) lo = m + 1; else hi = m; }
    if (lo == COUNT || TABLE[lo].va != t) {
#ifdef JIT  /* most of what a method calls is not in the file: made-up results, so that what follows the call is tested too */
        const uint32_t from = R32(c->esp), r = (from ^ calls * 0x9e3779b1u) * 0x85ebca6bu;
        c->esp += 4;
        c->eax = r % 5 ? HEAP + (r >> 12 & 0xffffc) : r % 3;
        c->edx = r >> 28; c->ecx = ~r;
        for (uint32_t k = 0; k < 8; ++k) c->st[k] = (double)(int32_t)(r * (2 * k + 1)) / 65536;  /* a float comes back there */
        return;
#endif
        Leave(c, t);
    }
    c->ret_target = t;
    TABLE[lo].fn(c);
}
void RecompPoll(Ctx* c) {}
void RecompJitPoll(Ctx* c, uint32_t pc) {}
void RecompJitFault(Ctx* c, uint32_t pc, uint32_t code, uint32_t address) { Leave(c, 1); }  /* what *c holds then is not complete */
void RecompUnimplemented(Ctx* c, uint32_t va, const char* what) { Leave(c, va); }
void RecompCpuid(Ctx* c) { c->eax = c->ebx = c->ecx = c->edx = 0; }
void RecompSinglePrecision(void) {}
uint8_t RecompMisalignedLocks[256];
void Native_00808740(Ctx* c) { Leave(c, 0x808740); }
void Native_007a8b40(Ctx* c) { Leave(c, 0x7a8b40); }
void Native_0084ade0(Ctx* c) { Leave(c, 0x84ade0); }
void Native_00580670(Ctx* c) { Leave(c, 0x580670); }
void Native_00580be0(Ctx* c) { Leave(c, 0x580be0); }
void Native_009c19e0(Ctx* c) { Leave(c, 0x9c19e0); }
void Native_009ad8f0(Ctx* c) { Leave(c, 0x9ad8f0); }
uint32_t ForestTextureLimit(uint32_t id, uint32_t v) { return v; }
void ForestTextureNamed(uint32_t id) {}
void ForestGrassMarked(uint32_t piece) {}
#ifndef FMOD_AT
#define FMOD_AT 0x10000000u
#endif
#define FMOD_NATIVE(va) void Native_##va(Ctx* c) { Leave(c, 0x##va##u - 0x10000000u + FMOD_AT); }
FMOD_NATIVE(1009d8b0) FMOD_NATIVE(1005d1f0) FMOD_NATIVE(10098460) FMOD_NATIVE(10002070) FMOD_NATIVE(10003bb0) FMOD_NATIVE(10004dd0)
__attribute__((visibility("default"))) uint32_t SideCount(void) { return COUNT; }
__attribute__((visibility("default"))) uint32_t SideVa(uint32_t i) { return TABLE[i].va; }
__attribute__((visibility("default"))) void SideInit(uintptr_t base) { RecompGuestBase_ = base; }
/* 0: returned; otherwise where to it left. *c is the state at that point. */
__attribute__((visibility("default"))) uint32_t SideRun(uint32_t i, Ctx* c) {
    calls = 0;
    if (!setjmp(out)) { c->ret_target = TABLE[i].va; TABLE[i].fn(c); return 0; }
    if (at != c) *c = *at;
    return left_to;
}
