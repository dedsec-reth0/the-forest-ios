// Diagnosis (FOREST_HEAPCHECK=seconds, and when the program crashes): walks every pool of Unity's own allocators (TLSF) and names
// the first block whose header or list links make no sense: something wrote past its end or into memory it had given back.
#include <cstdlib>
#include <ctime>
#include <set>
#include "guest.h"
namespace native {
void Log(const char* fmt, ...);
namespace {
bool Ours(uint32_t p) { return p > 0x10000 && p < 0xfff00000; }
void Show(const char* what, uint32_t at, uint32_t low, uint32_t high) {
    char line[400];
    int n = 0;
    for (uint32_t i = 0; i < 24; ++i) { const uint32_t a = at + i * 4; if (a >= low && a + 4 <= high) n += snprintf(line + n, sizeof line - size_t(n), " %08x", R32(a)); }
    Log("heap:   %s at %08x:%s", what, at, line);
}
// The first bad block of a pool, 0 when all is well. before: the block in front of it.
uint32_t Bad(uint32_t control, uint32_t end, uint32_t& before, const char*& why, uint32_t& blocks) {
    uint32_t b = control + 0xc70;
    before = 0;
    bool was_free = false;
    for (blocks = 0;; ++blocks) {
        const uint32_t head = R32(b + 4), size = head & ~3u;
        const bool free = head & 1;
        if (bool(head & 2) != was_free) { why = "forgets its neighbour"; return b; }
        if (was_free && R32(b) != before) { why = "wrong way back"; return b; }
        if (!size) return 0;
        if (size < 12 || size >= end - b) { why = "size"; return b; }
        if (free) {
            const uint32_t next = R32(b + 8), prev = R32(b + 12);
            auto in = [&](uint32_t p) { return p == control || (p >= control + 0xc70 && p < end - 8 && !(p & 3)); };
            if (!in(next) || !in(prev)) { why = "links of a free block"; return b; }
            if ((next != control && R32(next + 12) != b) || (prev != control && R32(prev + 8) != b)) { why = "neighbours in the list"; return b; }
        }
        before = b; was_free = free;
        b += size + 4;
    }
}
}  // namespace
void HeapCheck(const char* when) {
    const uint32_t manager = R32(0x149b3ac);
    if (!manager) return;
    static std::set<uint32_t> told;
    std::set<uint32_t> seen;
    uint32_t pools = 0, all = 0;
    for (uint32_t i = 0; i < 0x1360; i += 4) {
        const uint32_t a = R32(manager + i);
        if (!Ours(a) || (a & 3) || seen.count(a) || a < manager) continue;
        // An allocator is known by its functions: one of them is DynamicHeapAllocator::Deallocate.
        const uint32_t table = (a >= 0x401000 && a < 0x14a0000) || a >= 0x1500000 ? R32(a) : 0;
        if (table < 0x1241000 || table > 0x1400000) continue;
        bool heap = false;
        for (uint32_t k = 0; k < 14; ++k) heap |= R32(table + 4 * k) == 0x4d90b0;
        if (!heap) continue;
        seen.insert(a);
        for (const uint32_t list : {a + 0x28, a + 0x30})
            for (uint32_t n = R32(list + 4), turns = 0; n != list && turns < 4000; n = R32(n + 4), ++turns) {
                const uint32_t control = R32(n + 8), end = R32(n + 12) + R32(n + 16);
                uint32_t before = 0, blocks = 0, bad = 0;
                const char* why = "";
                for (int tries = 0; tries < 6; ++tries) {  // other threads take and give while this one looks
                    if (!(bad = Bad(control, end, before, why, blocks))) break;
                    timespec t{0, 2000000}; nanosleep(&t, nullptr);
                }
                ++pools; all += blocks;
                if (!bad || told.count(bad)) continue;
                told.insert(bad);
                Log("heap: BAD %s: allocator %08x (at +%x), pool %08x..%08x, block %08x: %s", when, a, i, control, end, bad, why);
                Show("before it", before, control, end);
                if (before) Show("its end", bad - 64, control, end);
                Show("the block", bad, control, end);
                const uint32_t next = R32(bad + 8);
                if (R32(bad + 4) & 1 && next >= control && next < end) Show("its next", next, control, end);
            }
    }
    Log("heap: %s: %zu allocators, %u pools, %u blocks looked at", when, seen.size(), pools, all);
}
void HeapTick() {  // main thread
    static const int every = getenv("FOREST_HEAPCHECK") ? atoi(getenv("FOREST_HEAPCHECK")) : 0;
    static time_t last = 0;
    if (!every || time(nullptr) - last < every) return;
    last = time(nullptr);
    HeapCheck("now");
}
}  // namespace native
