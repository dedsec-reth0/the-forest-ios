// See objects.sh. Every case runs with the original and with the replacement, from the same memory.
#include <sys/mman.h>
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
#include "guest.h"
namespace native { void Log(const char*, ...) {} }
static const uint32_t kTable = 0x1000, kClass = 0x2000, kOut = 0x3000, kNodes = 0x1000000, kObjects = 0x10000000, kList = 0x90000000, kGrown = 0xa0000000;
extern "C" {
void f_00580670(Ctx*); void Native_00580670(Ctx*);
void f_00580be0(Ctx*); void Native_00580be0(Ctx*); void f_009ad8f0(Ctx*); void Native_009ad8f0(Ctx*); void ForestGrassMarked(uint32_t);
uint8_t RecompMisalignedLocks[256];
void f_0066a690(Ctx* c) {  // dynamic_array::reserve: the numbers move to a new place
    const uint32_t want = R32(c->esp + 4), size = R32(c->ecx + 8), room = R32(c->ecx + 0xc);
    if ((room & 0x7fffffff) < want) {
        const uint32_t to = R32(c->ecx) == kGrown ? kGrown + 0x4000000 : kGrown;
        memmove(G(to), G(R32(c->ecx)), 4 * size);
        W32(c->ecx, to); W32(c->ecx + 0xc, want);
    }
    c->eax = c->edx = 0xdddddddd; c->ecx = 0xcccccccc;
    c->ret_target = R32(c->esp); c->esp += 8;
}
// The pieces of grass need the whole player; they are tried in the game.
void f_004fbed0(Ctx*) { abort(); }
void f_009c0c00(Ctx*) { abort(); }
void f_009b5da0(Ctx*) { abort(); }
void f_00c87070(Ctx* c) {  // memmove
    c->eax = R32(c->esp + 4);
    if (const uint32_t n = R32(c->esp + 12)) memmove(G(c->eax), G(R32(c->esp + 8)), n);
    c->ecx = c->edx = 0xcccccccc;
    c->ret_target = R32(c->esp); c->esp += 4;
}
void RecompDispatch(Ctx* c, uint32_t t) { printf("call of %08x\n", t); exit(1); }
void RecompUnimplemented(Ctx*, uint32_t va, const char* what) { printf("%08x: %s\n", va, what); exit(1); }
}
int main() {
    if (mmap(reinterpret_cast<void*>(0x8000000000ull), 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) return perror("mmap"), 1;
    std::mt19937 rng(1);
    double took[2] = {};
    long bad = 0, runs = 0, all = 0;
    for (; runs < 300; ++runs) {
        const bool large = runs >= 280;  // as in the game: 260,000 places, objects all over the memory
        const uint32_t n = large ? 1u << 18 : runs % 11 ? 1u << rng() % 12 : 0, empty = 0x80000000u, gone = 0x80000001u;
        const uint32_t first = rng() % 2000, kinds = runs % 7 ? 1 + rng() % (large ? 60 : 1500) : 0, step = large ? 4096 : 32;
        uint32_t erased = 0;
        W8(kTable + 8, runs % 3 != 0);
        W32(kTable + 0xc, gone); W32(kTable + 0x14, empty); W32(kTable + 0x1c, kNodes); W32(kTable + 0x20, n);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t kind = rng() % 4, object = kObjects + step * (rng() % (large ? 1u << 18 : 1u << 12));
            const bool erase = kind == 1 && runs % 3;
            W32(kNodes + 8 * i, kind == 0 ? empty : erase ? gone : 2 * i);
            erased += erase;
            W32(kNodes + 8 * i + 4, object);
            W32(object + 8, rng());
        }
        W32(kTable + 4, erased);
        W32(kClass + 0x18, first); W32(kClass + 0x1c, kinds);
        const uint32_t had = runs % 5 ? 0 : rng() % 50, room = had + rng() % 40;
        for (uint32_t i = 0; i < had; ++i) W32(kList + 4 * i, rng());
        std::vector<uint32_t> got[2];
        uint32_t esp[2];
        for (int k = 0; k < 2; ++k) {
            W32(kOut, kList); W32(kOut + 4, 1); W32(kOut + 8, had); W32(kOut + 0xc, room);
            Ctx c = {};
            c.fpu_cw = 0x27f; c.stack_lo = 0x10000; c.stack_hi = 0x21000; c.esp = 0x20000;
            c.ebx = 1; c.esi = 2; c.edi = 3; c.ebp = 4;
            const uint32_t args[] = {0x1234, kTable, runs == 5 ? 0 : kClass, kOut};
            for (int i = 0; i < 4; ++i) W32(c.esp + 4 * i, args[i]);
            const auto at = std::chrono::steady_clock::now();
            (k ? Native_00580670 : f_00580670)(&c);
            if (large) took[k] += std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
            esp[k] = c.esp;
            if (c.ebx != 1 || c.esi != 2 || c.edi != 3 || c.ebp != 4 || c.ret_target != 0x1234) ++bad;
            const uint32_t size = R32(kOut + 8);
            if ((R32(kOut + 0xc) & 0x7fffffff) < size) ++bad;
            for (uint32_t i = 0; i < size; ++i) got[k].push_back(R32(R32(kOut) + 4 * i));
        }
        bad += esp[0] != esp[1] || got[0] != got[1];
        all += got[0].size();
    }
    printf("objects of a class: %ld runs, %ld objects, %ld wrong, %.2f times as fast on a large table\n", runs, all, bad, took[0] / took[1]);
    double sorted[2] = {};
    long off = 0;
    for (int run = 0; run < 600; ++run) {
        const bool large = run >= 560;
        const uint32_t n = large ? 5000 + rng() % 20000 : rng() % 200;
        std::vector<uint32_t> objects(n), got[2];
        const uint32_t odd = rng() | 1, low = rng();  // unique ids, both signs; some lists are in order already, as in the game
        for (uint32_t i = 0; i < n; ++i) { objects[i] = kObjects + 4096 * i; W32(objects[i] + 4, run % 4 ? low + i * odd : i * 2 - n); }
        if (run % 3) std::shuffle(objects.begin(), objects.end(), rng);
        for (int k = 0; k < 2; ++k) {
            memcpy(G(kList), objects.data(), 4 * n);
            Ctx c = {};
            c.stack_lo = 0x10000; c.stack_hi = 0x21000; c.esp = 0x20000; c.ebx = 1; c.esi = 2; c.edi = 3; c.ebp = 4;
            const uint32_t args[] = {0x1234, kList, kList + 4 * n, n, 0};
            for (int i = 0; i < 5; ++i) W32(c.esp + 4 * i, args[i]);
            const auto at = std::chrono::steady_clock::now();
            (k ? Native_00580be0 : f_00580be0)(&c);
            if (large) sorted[k] += std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
            off += c.esp != 0x20004 || c.ebx != 1 || c.esi != 2 || c.edi != 3 || c.ebp != 4 || c.ret_target != 0x1234;
            got[k].assign(native::Ptr<uint32_t>(kList), native::Ptr<uint32_t>(kList) + n);
        }
        off += got[0] != got[1];
    }
    printf("their order: 600 runs, %ld wrong, %.1f times as fast on long lists\n", off, sorted[0] / sorted[1]);
    double grass[2] = {};
    long wrong = 0;
    for (int run = 0; run < 2000; ++run) {
        const bool few = run % 2;  // the vector of the run before, now with marks on some pieces only; else a new one, marks anywhere
        static uint32_t n = 0;
        if (!few) n = run % 9 ? rng() % 5000 : run % 4 / 2;
        const uint32_t size = 60 * n + 60, at0 = kNodes + 64 * (run / 2 % 2);
        std::vector<uint8_t> was(size), got[2];
        std::vector<uint32_t> marked;
        for (auto& b : was) b = uint8_t(rng());
        if (few) {
            for (uint32_t i = 0; i < n; ++i) was[60 * i + 0x18] = 0;
            for (int i = 0; n && i < 5; ++i) { marked.push_back(rng() % n); was[60 * marked.back() + 0x18] = 1; }
        }
        uint32_t esp[2];
        for (int k = 0; k < 2; ++k) {
            memcpy(G(at0), was.data(), size);
            if (k) for (uint32_t i : marked) ForestGrassMarked(at0 + 60 * i);
            W32(kTable + 4, at0); W32(kTable + 8, at0 + 60 * n);
            Ctx c = {};
            c.stack_lo = 0x10000; c.stack_hi = 0x21000; c.esp = 0x20000; c.ecx = kTable; c.ebx = 1; c.esi = 2; c.edi = 3; c.ebp = 4;
            W32(c.esp, 0x1234);
            const auto at = std::chrono::steady_clock::now();
            (k ? Native_009ad8f0 : f_009ad8f0)(&c);
            if (few) grass[k] += std::chrono::duration<double>(std::chrono::steady_clock::now() - at).count();
            esp[k] = c.esp;
            wrong += c.ebx != 1 || c.esi != 2 || c.edi != 3 || c.ebp != 4 || c.ret_target != 0x1234 || c.eax != n;
            got[k].assign(G(at0), G(at0) + size);
        }
        wrong += esp[0] != esp[1] || got[0] != got[1];
    }
    printf("marks on grass: 2000 runs, %ld wrong, %.0f times as fast when few are set\n", wrong, grass[0] / grass[1]);
    return bad != 0 || off != 0 || wrong != 0;
}
