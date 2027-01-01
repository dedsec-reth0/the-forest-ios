// See fmod_dsp.sh. Each case runs once with the original and once with the replacement, from the same memory.
#include <sys/mman.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "guest.h"

extern "C" {
void f_1029d1f0(Ctx*); void f_102d8460(Ctx*); void f_10242070(Ctx*); void f_10243bb0(Ctx*); void f_10244dd0(Ctx*);
void Native_1005d1f0(Ctx*); void Native_10098460(Ctx*); void Native_10002070(Ctx*); void Native_10003bb0(Ctx*); void Native_10004dd0(Ctx*);
uint8_t RecompMisalignedLocks[256];
void RecompDispatch(Ctx*, uint32_t t) { printf("call of %08x\n", t); exit(1); }
void RecompUnimplemented(Ctx*, uint32_t va, const char* what) { printf("%08x: %s\n", va, what); exit(1); }
}
namespace {
constexpr uint32_t kStack = 0x20000, kData = 0x100000, kSize = 0x80000;
std::mt19937 rng(1);
float Rand(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); }
struct Tally { long runs = 0, bad = 0; double worst = 0, ours = 0, theirs = 0; };
// Same start for both; compares [kData, kData + size) and, if asked, eax. As floats when `real` is set.
template <typename A> void Both(Tally& t, void (*theirs)(Ctx*), void (*ours)(Ctx*), uint32_t ecx, A args, bool result, bool real) {
    static std::vector<uint8_t> start(kSize), want(kSize);
    memcpy(start.data(), G(kData), kSize);
    uint32_t eax[2], esp[2], tiny[2];
    for (int k = 0; k < 2; ++k) {
        if (k) { memcpy(want.data(), G(kData), kSize); memcpy(G(kData), start.data(), kSize); W32(0x10387370, tiny[0]); }
        else tiny[0] = R32(0x10387370);
        Ctx c = {};
        c.fpu_cw = 0x27f; c.stack_lo = 0x10000; c.stack_hi = kStack + 0x1000; c.esp = kStack; c.ecx = ecx;
        W32(c.esp, 0x1234);
        for (size_t i = 0; i < args.size(); ++i) W32(c.esp + 4 + 4 * uint32_t(i), args[i]);
        const auto at = std::chrono::steady_clock::now();
        (k ? ours : theirs)(&c);
        (k ? t.ours : t.theirs) += std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
        eax[k] = c.eax; esp[k] = c.esp;
    }
    bool bad = esp[0] != esp[1] || (result && eax[0] != eax[1]);
    if (real) {
        for (uint32_t i = 0; i < kSize; i += 4) {
            float a, b;
            memcpy(&a, want.data() + i, 4); memcpy(&b, G(kData + i), 4);
            if (memcmp(&a, &b, 4)) { bad = true; const double e = fabs(double(a) - b); if (!(e <= t.worst)) t.worst = e; }
        }
    } else {
        bad |= memcmp(want.data(), G(kData), kSize) != 0;
    }
    ++t.runs; t.bad += bad;
}
void Say(const char* what, const Tally& t) {
    printf("%-28s %6ld runs, %ld differ (at most %g), %.2f times as fast\n", what, t.runs, t.bad, t.worst, t.theirs / t.ours);
}
void Fill(uint32_t at, uint32_t n, float size) { for (uint32_t i = 0; i < n; ++i) WF32(at + 4 * i, Rand(-size, size)); }
}  // namespace

int main(int argc, char** argv) {
    if (mmap(reinterpret_cast<void*>(0x8000000000ull), 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) return perror("mmap"), 1;
    FILE* f = argc > 1 ? fopen(argv[1], "rb") : nullptr;  // the DLL as loaded: constants and jump tables
    if (!f || !fread(G(0x10240000), 1, 0x200000, f)) return puts("no image"), 1;
    const uint32_t in = kData + 0x1000, out = kData + 0x10000, obj = kData + 0x20000;
    int failed = 0;
    for (uint32_t channels : {1u, 2u, 4u, 5u, 6u, 8u}) {
        Tally t;
        for (int run = 0; run < 400; ++run) {
            const uint32_t n = run % 7 ? 1024 : 1 + rng() % 300;
            Fill(in, n * channels, run % 5 ? 1 : 1e-6f);
            if (run % 40 == 0) {  // a real filter's numbers: two resonant low passes
                Fill(obj + 0x14c, 32, 0.1f);
                const double w = 3.14159 * Rand(0.002f, 0.9f), q = Rand(0.7f, 5), al = sin(w) / (2 * q), a0 = 1 + al;
                const float b0 = float((1 - cos(w)) / 2 / a0), a1 = float(-2 * cos(w) / a0), a2 = float((1 - al) / a0);
                const float k[9] = {b0 * b0, a1, a2, 2, 1, a1, a2, 2, 1};
                for (int i = 0; i < 9; ++i) WF32(obj + 0x34c + 4 * i, k[i]);
            }
            Both(t, f_1029d1f0, Native_1005d1f0, obj, std::vector<uint32_t>{in, out, n, channels}, false, true);
        }
        char name[40]; snprintf(name, sizeof name, "low pass, %u channels", channels);
        Say(name, t);
        failed += t.bad != 0;
    }
    {
        Tally t;
        const uint32_t st = obj + 0x1000, hist = obj + 0x2000, ka = obj + 0x3000;
        for (int run = 0; run < 600; ++run) {
            if (run % 60 == 0) {
                W32(obj + 0x7c, st); W32(st, run % 180 != 0); WF32(st + 4, Rand(0.3f, 1));
                W32(st + 8, hist); W32(st + 0x70, ka); W32(st + 0x74, ka + 0x20); W32(st + 0x78, ka + 0x40);
                for (uint32_t k : {ka, ka + 0x20}) {
                    const float v[5] = {Rand(0.1f, 1), Rand(-0.9f, 0.9f), Rand(-1, 1), Rand(-0.5f, -0.1f), Rand(-0.5f, 0.5f)};
                    for (int i = 0; i < 5; ++i) WF32(k + 4 * i, v[i]);
                }
                const float follow = Rand(0.9f, 0.9999f);
                WF32(ka + 0x40, follow); WF32(ka + 0x44, 1 - follow);
                Fill(hist, 64, 0.1f); Fill(st + 0x80, 2, 0);
                uint32_t list = obj + 0x4000;
                for (uint32_t c : {st + 0x18, st + 0x44}) {
                    const uint32_t h = hist + (c == st + 0x18 ? 0x100 : 0x120);
                    Fill(h, 6, 0.1f);
                    W32(c, h); W32(c + 4, list); W32(c + 8, 0); W32(c + 0xc, 6);
                    for (uint32_t i = 0; i < 6; ++i) {
                        W32(list + 4 * i, h + 4 * i); W32(c + 0x10 + 4 * i, ka + 0x60 + 8 * i);
                        const float a = Rand(-0.99f, 0.99f);
                        WF32(ka + 0x60 + 8 * i, a); WF32(ka + 0x64 + 8 * i, -a);
                    }
                    list += 0x40;
                }
                W32(st + 0xc, list); W32(st + 0x10, 0); W32(st + 0x14, 14);
                for (uint32_t i = 0; i < 14; ++i) W32(list + 4 * i, hist + 0x60 + 4 * i);
            }
            const uint32_t n = run % 7 ? 1024 : 1 + rng() % 300;
            Fill(in, 6 * n, run % 9 ? 1 : 1e-4f);
            if (run % 4 == 1) for (uint32_t i = 0; i < n; ++i) for (uint32_t k : {1u, 2u, 3u, 5u}) WF32(in + 4 * (6 * i + k), 0);  // one side only
            if (run % 20 == 19) memset(G(in), 0, 24 * n);  // silence
            Both(t, f_102d8460, Native_10098460, obj, std::vector<uint32_t>{in, out, n}, false, true);
        }
        Say("5.1 to stereo", t);
        failed += t.worst > 1e-12;
    }
    {
        Tally skip, read, code;
        const uint32_t b = obj, book = obj + 0x100, list = obj + 0x1000, lengths = obj + 0x8000, first = obj + 0xa000;
        for (int run = 0; run < 200000; ++run) {
            if (run % 4000 == 0) {  // a book of codewords, sorted
                const uint32_t used = 40 + rng() % 400, wide = run % 8000 ? 4 : 2;
                std::vector<uint32_t> v(used);
                for (uint32_t& x : v) x = rng();
                std::sort(v.begin(), v.end());
                for (uint32_t i = 0; i < used + 16; ++i) {
                    const uint32_t x = i < used ? v[i] & 0xfffffffcu : ~0u;
                    if (wide == 2) W16(list + 2 * i, uint16_t(x >> 16)); else W32(list + 4 * i, x);
                    W8(lengths + i, uint8_t(1 + rng() % 24));
                }
                if (wide == 4) W32(list, 0);
                W32(book + 8, list); W32(book + 0xc, lengths); W32(book + 0x10, first); W16(book + 0x1e, uint16_t(used));
                W8(book + 0x21, uint8_t(8 + rng() % 25)); W8(book + 0x24, uint8_t(wide)); W8(book + 0x26, 6);
                for (uint32_t i = 0; i < 64; ++i) W16(first + 2 * i, uint16_t(rng() % 2 ? 1 + rng() % used : 0x8000 | rng() % 32));
            }
            if (run % 50 == 0) {
                for (uint32_t i = 0; i < 0x400; i += 4) W32(in + i, rng());
                for (uint32_t i = 0; i < 16; i += 4) W32(b + i, rng());
                W32(b + 0x10, 64 + rng() % 64); W32(b + 0x20, in + 16 * (rng() % 4)); W32(b + 0x30, rng() % 2); W32(b + 0x40, rng() % 300);
            }
            const uint32_t n = rng() % 33;
            if (run % 3 == 0) Both(skip, f_10242070, Native_10002070, 0, std::vector<uint32_t>{b, run % 30 ? n : rng() % 140}, false, false);
            else if (run % 3 == 1) Both(read, f_10243bb0, Native_10003bb0, 0, std::vector<uint32_t>{b, n}, true, false);
            else if (int32_t(R32(b + 0x10)) > 0)  // with no bits left the original may search for ever
                Both(code, f_10244dd0, Native_10004dd0, 0, std::vector<uint32_t>{book, b}, true, false);
        }
        Say("bits: skip", skip); Say("bits: read", read); Say("codeword", code);
        failed += (skip.bad || read.bad || code.bad);
    }
    puts(failed ? "FAILED" : "ok");
    return failed;
}
