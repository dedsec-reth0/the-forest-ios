/* Two translations of one image against each other: every function, from the same made-up registers and memory; what it wrote and
 * returned must be the same. recomp_diff OLD.dylib NEW.dylib IMAGE BASE [rounds] [from this function [to this one]]
 * NEW may be the interpreter (interp_side.cpp): then the translation is held against the x86 code itself; floats may differ in the
 * last bits. IMAGE: the memory of an exe or dll at BASE; with BASE 0 a file of FOREST_JIT_SAVE, for Mono's methods. */
#include <dlfcn.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/time.h>
#include "runtime.h"
#ifndef HEAP
#define HEAP 0x30000000u  /* where made-up pointers point; 0xb0000000 finds arithmetic that is wrong above 2 GiB */
#endif
enum { kPage = 16384, kMost = 4096 };
static uint8_t* window;
typedef struct { uint32_t at, size; const uint8_t* bytes; } Piece;
static Piece piece[200000]; static int pieces;
static int ByPlace(const void* a, const void* b) { const uint32_t x = ((const Piece*)a)->at, y = ((const Piece*)b)->at; return x < y ? -1 : x > y; }
static uint64_t seed;
static uint32_t pages[kMost]; static int count;
static uint8_t* kept[kMost]; static uint32_t kept_page[kMost]; static int kept_count;
static sigjmp_buf stop;
static uint64_t Mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; return x ^ x >> 33; }
static uint32_t Word(uint64_t key) {  /* a pointer, a small number, zero, a float */
    const uint64_t r = Mix(key ^ seed);
    const uint32_t v = (uint32_t)(r >> 32);
    float f;
    switch (r & 7) {
        case 0: case 1: return HEAP + (v & 0xffffcu);
        case 2: return 0;
        case 3: case 4: return v & 15;
        case 5: f = (float)(int32_t)v / 65536.0f / 64.0f; break;
        case 6: f = (float)(v & 0xffff) / 65536.0f; break;
        default: return v;
    }
    uint32_t b; memcpy(&b, &f, 4); return b;
}
static void Fill(uint8_t* to, uint32_t page) {
    for (uint32_t k = 0; k < kPage; k += 4) { const uint32_t w = Word((uint64_t)page * kPage + k); memcpy(to + k, &w, 4); }
    const uint64_t a = (uint64_t)page * kPage;
    int lo = 0, hi = pieces;
    while (lo < hi) { const int m = (lo + hi) / 2; if ((uint64_t)piece[m].at + piece[m].size <= a) lo = m + 1; else hi = m; }
    for (; lo < pieces && piece[lo].at < a + kPage; ++lo)
        for (uint64_t k = piece[lo].at > a ? piece[lo].at : a; k < a + kPage && k < (uint64_t)piece[lo].at + piece[lo].size; ++k) to[k - a] = piece[lo].bytes[k - piece[lo].at];
}
static void OnFault(int sig, siginfo_t* info, void* context) {
    const uintptr_t a = (uintptr_t)info->si_addr - (uintptr_t)window;
    if (sig == SIGALRM) siglongjmp(stop, 1);
    if (a >> 32) siglongjmp(stop, 3);
    if (count == kMost) siglongjmp(stop, 4);
    const uint32_t page = (uint32_t)(a / kPage);
    for (int i = count; i-- > 0;) if (pages[i] == page) siglongjmp(stop, 2);  /* not a missing page: an access across 16 bytes */
    uint8_t* p = window + (uint64_t)page * kPage;
    mprotect(p, kPage, PROT_READ | PROT_WRITE);
    Fill(p, page);
    pages[count++] = page;
}
typedef struct { uint32_t (*run)(uint32_t, Ctx*); void (*init)(uintptr_t); uint32_t (*count)(void); uint32_t (*va)(uint32_t); void (*stop)(uint32_t); } Side;
static int against_x86;
static int Near(uint32_t x, uint32_t y) {  /* the same number but for rounding */
    float f, g; memcpy(&f, &x, 4); memcpy(&g, &y, 4);
    if (f != f && g != g) return 1;
    if (!against_x86) return 0;
    int nan = 1;  /* x86 makes negative NaNs, arm64 positive ones; at any address */
    for (int k = 0; k < 32; k += 8) { const uint32_t a = x >> k & 255, b = y >> k & 255; if (a != b && !((a | b) == 255 && (a & b) == 127)) nan = 0; }
    if (nan || (x ^ y) == 0x80000000u && (x & 0x7fffffffu) == 0) return 1;
    const float d = __builtin_fabsf(f - g), m = __builtin_fabsf(f) > __builtin_fabsf(g) ? __builtin_fabsf(f) : __builtin_fabsf(g);
    return m > 1e-30f && m < 1e30f && d <= m * 1e-5f;
}
static Side Open(const char* path, const Side* before) {
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { puts(dlerror()); exit(1); }
    Side s = {dlsym(h, "SideRun"), dlsym(h, "SideInit"), dlsym(h, "SideCount"), dlsym(h, "SideVa"), dlsym(h, "SideStop")};
    s.init((uintptr_t)window);
    void (*known)(uint32_t, uint32_t (*)(uint32_t)) = dlsym(h, "SideKnown");
    if (known) { known(before->count(), before->va); against_x86 = 1; }
    void (*method)(uint32_t, uint32_t, const uint8_t*) = dlsym(h, "SideMethod");
    if (method) {
        for (int i = 0; i < pieces; ++i) method(piece[i].at, piece[i].size, piece[i].bytes);
        ((void (*)(void))dlsym(h, "SideSort"))();
    }
    return s;
}
static void Clear(void) {
    for (int i = 0; i < count; ++i) mprotect(window + (uint64_t)pages[i] * kPage, kPage, PROT_NONE);
    count = 0;
}
static int Run(const Side* s, uint32_t i, uint32_t va, Ctx* c, uint32_t* left) {
    memset(c, 0, sizeof *c);
    uint32_t* r = &c->eax;
    for (int k = 0; k < 8; ++k) r[k] = Word(((uint64_t)va << 8 | (unsigned)k) ^ 0xabcdef0000000000ull);
    c->esp = 0x20100000u; c->ebp = 0x20100100u;
    c->stack_lo = 0x20000000u; c->stack_hi = 0x20200000u; c->fs_base = 0x7ffd0000u; c->fpu_cw = 0x027f; c->mxcsr = 0x1f80;
    for (int k = 0; k < 8; ++k) {
        for (int n = 0; n < 4; ++n) c->xmm[k].u32[n] = Word(((uint64_t)va << 8 | (unsigned)(16 + 4 * k + n)) ^ 0xabcdef0000000000ull);
        const uint32_t w = Word(((uint64_t)va << 8 | (unsigned)(64 + k)) ^ 0xabcdef0000000000ull);
        float f; memcpy(&f, &w, 4);
        c->st[k] = w % 11 ? (double)f : w % 3 ? __builtin_nan("") : -__builtin_inf();
    }
    W32(c->esp, 0xfffffff0u);
    struct itimerval t = {{0, 0}, {0, 20000}}, off = {{0, 0}, {0, 0}};
    const int how = sigsetjmp(stop, 1);
    if (!how) { setitimer(ITIMER_REAL, &t, 0); *left = s->run(i, c); }
    setitimer(ITIMER_REAL, &off, 0);
    return how;
}
int main(int argc, char** argv) {
    window = mmap((void*)RECOMP_GUEST_BASE, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0);
    if (window == MAP_FAILED) return perror("mmap"), 1;
    FILE* f = fopen(argv[3], "rb"); fseek(f, 0, SEEK_END); const size_t size = (size_t)ftell(f); rewind(f);
    uint8_t* im = malloc(size); fread(im, 1, size, f);
    const uint32_t base = (uint32_t)strtoul(argv[4], 0, 0);
    if (base) piece[pieces++] = (Piece){base, (uint32_t)size, im};
    else for (size_t o = 0; o < size;) {
        uint32_t h[3]; memcpy(h, im + o, 12);
        piece[pieces++] = (Piece){h[0], h[1], im + o + 12 + h[2]};
        o += 12 + h[2] + h[1];
        uint32_t tables; memcpy(&tables, im + o, 4); o += 4;
        while (tables--) { uint32_t n; memcpy(&n, im + o + 4, 4); o += 8 + 4 * (size_t)n; }
    }
    qsort(piece, (size_t)pieces, sizeof *piece, ByPlace);
    static uint8_t alt[1 << 17];
    stack_t ss = {alt, sizeof alt, 0}; sigaltstack(&ss, 0);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = OnFault; sigaddset(&sa.sa_mask, SIGALRM); sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
    sigaction(SIGBUS, &sa, 0); sigaction(SIGSEGV, &sa, 0); sigaction(SIGALRM, &sa, 0);
    const Side a = Open(argv[1], 0), b = Open(argv[2], &a);
    const int rounds = argc > 5 ? atoi(argv[5]) : 4;
    const uint32_t only = argc > 6 ? (uint32_t)strtoul(argv[6], 0, 16) : 0, last = argc > 7 ? (uint32_t)strtoul(argv[7], 0, 16) : only;
    long why[7] = {0}; long same = 0, returned = 0, skipped = 0, bad = 0;
    for (int k = 0; k < kMost; ++k) kept[k] = 0;
    uint8_t* blank = malloc(kPage);
    for (uint32_t i = 0; i < a.count(); ++i) {
        const uint32_t va = a.va(i);
        if (only && (va < only || va > last)) continue;
        for (int round = 0; round < rounds; ++round) {
            seed = Mix((uint64_t)round * 977 + 5);
            Ctx ca, cb; uint32_t la = 0, lb = 0;
            const int ha = Run(&a, i, va, &ca, &la);
            kept_count = count;
            for (int k = 0; k < count; ++k) {
                if (!kept[k]) kept[k] = malloc(kPage);
                kept_page[k] = pages[k]; memcpy(kept[k], window + (uint64_t)pages[k] * kPage, kPage);
            }
            Clear();
            if (b.stop) b.stop(la);  /* what the translation leaves to the interpreter is left here too */
            const int hb = ha ? 0 : Run(&b, i, va, &cb, &lb);
            if (ha || hb || (against_x86 && (la == 1 || lb == 1 || lb == 3))) { ++skipped; ++why[ha ? ha - 1 : hb ? 4 : la == 1 || lb == 1 ? 5 : 6]; Clear(); continue; }
            char what[1200] = ""; int n = 0;
            if (la != lb) n += snprintf(what + n, sizeof what - (size_t)n, " left to %x and %x", la, lb);
            const uint32_t *x = &ca.eax, *y = &cb.eax;
            static const char* const name[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
            for (int k = 0; k < 8; ++k) if (x[k] != y[k] && k != 1 && (!la || k == 4) && !(k != 4 && Near(x[k], y[k]))) n += snprintf(what + n, sizeof what - (size_t)n, " %s %x %x", name[k], x[k], y[k]);
            if (!la && ca.st_top != cb.st_top) n += snprintf(what + n, sizeof what - (size_t)n, " top %u %u", ca.st_top, cb.st_top);
            /* the result on the x87 stack, wherever the top is now: a function may take its arguments from there (pow) */
            const uint32_t t = ca.st_top & 7;
            if (!la && t == (cb.st_top & 7) && t && memcmp(&ca.st[t], &cb.st[t], 8) && !(ca.st[t] != ca.st[t] && cb.st[t] != cb.st[t]) && !(against_x86 && __builtin_fabs(ca.st[t] - cb.st[t]) <= 1e-9 * __builtin_fabs(ca.st[t])) && n < 200)
                n += snprintf(what + n, sizeof what - (size_t)n, " st0 (top %u) %g %g", t, ca.st[t], cb.st[t]);
            if (!la && !against_x86 && memcmp(&ca.xmm[0], &cb.xmm[0], 4) && n < 200) n += snprintf(what + n, sizeof what - (size_t)n, " (xmm0 %g %g)", ca.xmm[0].f[0], cb.xmm[0].f[0]);
            for (int k = 0; k < kept_count + count && n < 200; ++k) {
                const uint32_t page = k < kept_count ? kept_page[k] : pages[k - kept_count];
                const uint8_t *p = 0, *q = 0;
                for (int j = 0; j < kept_count; ++j) if (kept_page[j] == page) p = kept[j];
                for (int j = 0; j < count; ++j) if (pages[j] == page) q = window + (uint64_t)page * kPage;
                if (k >= kept_count && p) continue;
                if (!p || !q) { Fill(blank, page); if (!p) p = blank; else q = blank; }
                for (uint32_t o = 0; o < kPage && n < 200; o += 4) if (memcmp(p + o, q + o, 4)) {
                    if (page * kPage + o < (la ? ca.esp : 0x20100000u) && page * kPage + o >= 0x20000000u) continue;  /* left behind on the stack */
                    uint32_t u, v; memcpy(&u, p + o, 4); memcpy(&v, q + o, 4);
                    if (Near(u, v)) continue;
                    n += snprintf(what + n, sizeof what - (size_t)n, " [%x] %x %x", page * kPage + o, u, v);
                }
            }
            Clear();
            ++same; returned += !la;
            if (n) { ++bad; printf("%08x round %d%s:%s\n", va, round, la ? " (left)" : "", what); }
        }
    }
    printf("%ld runs compared (%ld to the end), %ld skipped (%ld too long, %ld locked access off its place, %ld outside, %ld too much memory, %ld second, %ld without end, %ld faults), %ld differ\n", same, returned, skipped, why[0], why[1], why[2], why[3], why[4], why[5], why[6], bad);
    return bad != 0;
}
