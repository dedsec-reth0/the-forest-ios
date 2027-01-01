// See skin.sh. Every case runs with the original and with the replacement, from the same memory.
#include <sys/mman.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
#include "guest.h"
extern "C" {
void f_007a8b40(Ctx*); void Native_007a8b40(Ctx*);
uint8_t RecompMisalignedLocks[256];
void RecompDispatch(Ctx*, uint32_t t) { printf("call of %08x\n", t); exit(1); }
void RecompUnimplemented(Ctx*, uint32_t va, const char* what) { printf("%08x: %s\n", va, what); exit(1); }
}
int main(int argc, char** argv) {
    if (mmap(reinterpret_cast<void*>(0x8000000000ull), 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) return perror("mmap"), 1;
    FILE* f = argc > 1 ? fopen(argv[1], "rb") : nullptr;  // which numbers of a vertex stay as they are
    if (!f || fread(G(0x1281670), 1, 16, f) != 16) return puts("no mask"), 1;
    std::mt19937 rng(1);
    auto rand = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); };
    const uint32_t in = 0x100000, out = 0x200000, bones = 0x300000, weights = 0x400000, size = 0x80000;
    double worst = 0, took[2] = {};
    long bad = 0, runs = 0;
    for (; runs < 400; ++runs) {
        const uint32_t n = runs % 9 ? 1 + rng() % 3000 : runs % 2, step = runs % 3 ? 40 : 56, to = runs % 5 ? step : 48;
        for (uint32_t i = 0; i < n * step / 4 + 16; ++i) WF32(in + 4 * i, rand(-2, 2));
        for (uint32_t i = 0; i < 64 * 16; ++i) WF32(bones + 4 * i, rand(-3, 3));
        for (uint32_t i = 0; i < n; ++i) {
            float w[4], sum = 0;
            for (float& x : w) sum += x = rand(0, 1);
            for (int k = 0; k < 4; ++k) { WF32(weights + 32 * i + 4 * k, w[k] / sum); W32(weights + 32 * i + 16 + 4 * k, rng() % 64); }
        }
        std::vector<uint8_t> want(size);
        uint32_t esp[2];
        for (int k = 0; k < 2; ++k) {
            memset(G(out), 0xcc, size);
            Ctx c = {};
            c.fpu_cw = 0x27f; c.stack_lo = 0x10000; c.stack_hi = 0x21000; c.esp = 0x20000;
            const uint32_t args[] = {0x1234, in, n, 12, 24, step, out, to, bones, weights};
            for (int i = 0; i < 10; ++i) W32(c.esp + 4 * i, args[i]);
            const auto at = std::chrono::steady_clock::now();
            (k ? Native_007a8b40 : f_007a8b40)(&c);
            took[k] += std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
            esp[k] = c.esp;
            if (!k) memcpy(want.data(), G(out), size);
        }
        bool wrong = esp[0] != esp[1];
        for (uint32_t i = 0; i < size; i += 4) {
            float a, b;
            memcpy(&a, want.data() + i, 4); memcpy(&b, G(out + i), 4);
            if (!memcmp(&a, &b, 4)) continue;
            const double e = fabs(double(a) - b);  // rounded once where the original rounds twice
            if (!(e <= worst)) worst = e;
            wrong |= !(e < 2e-5);
        }
        bad += wrong;
    }
    printf("skinning: %ld runs, %ld wrong (differs by at most %g), %.2f times as fast\n", runs, bad, worst, took[0] / took[1]);
    return bad != 0;
}
