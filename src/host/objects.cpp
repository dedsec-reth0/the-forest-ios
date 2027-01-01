// "Every object of a class": Unity walks its table of all objects (instance id -> object, an open hash table) and looks into each one.
// When a place far away is unloaded it does so once for each shader in it, to tell the materials: 0.3 to 0.6 s with the picture
// standing still on the iPhone. The time goes into waiting for memory, one object after another; here many are fetched at once.
// Native_<address>: tools/recomp/player.py.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>
#include "guest.h"
#include "win.h"
extern "C" void f_0066a690(Ctx* c);  // dynamic_array::reserve, __thiscall
extern "C" void f_004fbed0(Ctx* c);  // PPtr<TerrainData>::operator->
extern "C" void f_009c0c00(Ctx* c);  // std::map<int, piece>::operator[]
extern "C" void f_009b5da0(Ctx* c);  // the mesh of a piece of grass
namespace native {
extern "C" void Native_00580670(Ctx* c) {  // table, class, dynamic_array of objects
    const uint32_t table = Arg(c, 0), klass = Arg(c, 1), out = Arg(c, 2);
    if (!klass) return Return(c, 0, 0);
    const auto start = std::chrono::steady_clock::now();
    const bool erased = R8(table + 8) && R32(table + 4);
    const uint32_t gone = R32(table + 0xc), empty = R32(table + 0x14), n = R32(table + 0x20), first = R32(klass + 0x18), kinds = R32(klass + 0x1c);
    const uint32_t* at = Ptr<uint32_t>(R32(table + 0x1c));
    static thread_local std::vector<uint32_t> found;
    found.clear();
    constexpr uint32_t kBatch = 64;
    uint32_t some[kBatch], have = 0;
    auto look = [&] {
        for (uint32_t i = 0; i < have; ++i)
            if ((*Ptr<uint32_t>(some[i] + 8) >> 21) - first < kinds) found.push_back(some[i]);
        have = 0;
    };
    for (const uint32_t* end = at + 2 * size_t(n); at != end; at += 2) {
        if (at[0] == empty || (erased && at[0] == gone)) continue;
        __builtin_prefetch(Ptr<void>(at[1] + 8));
        some[have++] = at[1];
        if (have == kBatch) look();
    }
    look();
    const uint32_t size = R32(out + 8), want = size + uint32_t(found.size());
    if (want > (R32(out + 0xc) & 0x7fffffffu)) {
        const uint32_t esp = c->esp;
        c->ecx = out;
        W32(esp - 4, want);
        W32(esp - 8, 0x00580727u);
        c->esp = esp - 8;
        f_0066a690(c);
        c->esp = esp;
    }
    if (!found.empty()) memcpy(Ptr<void>(R32(out) + 4 * size), found.data(), 4 * found.size());
    W32(out + 8, want);
    // The log tells when a second of play spends more than a frame here.
    static thread_local uint32_t walks = 0;
    static thread_local double ms = 0;
    static thread_local auto since = start;
    const auto now = std::chrono::steady_clock::now();
    if (now - since > std::chrono::seconds(1)) { walks = 0; ms = 0; since = start; }
    const double before = ms;
    ++walks; ms += std::chrono::duration<double, std::milli>(now - start).count();
    if (before <= 16 && ms > 16) Log("objects: %u walks over %u places took %.0f ms of a second", walks, n, ms);
    Return(c, 0, 0);
}
// What was found, in the order of the instance ids. Unity's std::sort looks into two objects for every comparison, all over the
// memory; here each id is read once. Ids are unique, so the order is the same.
extern "C" void Native_00580be0(Ctx* c) {  // first, last, depth left, predicate
    uint32_t* const first = Ptr<uint32_t>(Arg(c, 0));
    const size_t n = (Arg(c, 1) - Arg(c, 0)) / 4;
    static thread_local std::vector<uint64_t> order;
    order.resize(n);
    for (size_t i = 0; i < n; ++i) {
        if (i + 32 < n) __builtin_prefetch(Ptr<void>(first[i + 32] + 4));
        order[i] = uint64_t(R32(first[i] + 4) ^ 0x80000000u) << 32 | first[i];  // compared as signed numbers
    }
    std::sort(order.begin(), order.end());
    for (size_t i = 0; i < n; ++i) first[i] = uint32_t(order[i]);
    Return(c, 0, 0);
}
// TerrainData.SetDetailLayer marks the pieces of grass it changed, tells the renderer, and takes the marks off again: off every piece of
// the island, for a change in one. When the plane has crashed the game clears the grass under it cell by cell and kind by kind,
// thousands of times in one frame: 0.2 to 0.4 s on the iPhone. The marks set are noted (0x009cb896, player.py) and only they are
// taken off; a mark set by anything else would at worst have that piece made once more.
static thread_local std::vector<uint32_t> tl_marked;
extern "C" void ForestGrassMarked(uint32_t piece) { if (tl_marked.empty() || tl_marked.back() != piece) tl_marked.push_back(piece); }
extern "C" void Native_009ad8f0(Ctx* c) {  // __thiscall; a vector of 60-byte pieces at +4, the mark at +0x18
    static thread_local uint32_t last_from = 0, last_n = 0;
    const uint32_t from = R32(c->ecx + 4), n = uint32_t(int32_t(R32(c->ecx + 8) - from) / 60);
    if (from == last_from && n == last_n) for (uint32_t piece : tl_marked) W8(piece + 0x18, 0);
    else for (uint32_t i = 0; i < n; ++i) W8(from + 60 * i + 0x18, 0);
    last_from = from; last_n = n;
    tl_marked.clear();
    Return(c, n, 0);
}
// The terrain asks for a piece of grass (a square, one kind of detail) for a camera, and the piece is built if it is not there yet.
// Where nothing is there, after the crash or a jump to another place, that was all the grass around in one frame: 0.1 s on the Mac.
// Now a frame spends 3 ms on it, nearest first; what is left counts as empty for this frame and is asked for again in the next.
static uint32_t Call(Ctx* c, void (*f)(Ctx*), uint32_t ecx, std::initializer_list<uint32_t> args) {  // __thiscall, from C that replaces C
    const uint32_t esp = c->esp;
    for (const uint32_t* a = args.end(); a != args.begin();) Push32(c, *--a);
    Push32(c, 0x009c1a5bu);
    c->ecx = ecx;
    f(c);
    c->esp = esp;
    return c->eax;
}
extern "C" void Native_009c19e0(Ctx* c) {  // __thiscall on the renderer of one camera; column, row, kind, density
    static const double limit = getenv("FOREST_GRASS_MS") ? atof(getenv("FOREST_GRASS_MS")) : 3;
    static uint32_t frame = 0;
    static double spent = 0;
    static float reach = INFINITY, left = INFINITY;  // how far this frame builds; the nearest piece it has left out
    const uint32_t self = c->ecx, camera = c->ebp, x = Arg(c, 0), y = Arg(c, 1), kind = Arg(c, 2), density = Arg(c, 3);
    const uint32_t data = Call(c, f_004fbed0, self + 0xc, {}), across = R32(data + 0xc0);
    Push32(c, across * y + x);
    const uint32_t piece = Call(c, f_009c0c00, self + (kind + 4) * 16, {c->esp});
    c->esp += 4;
    if (!R8(piece + 6)) {
        const uint32_t time = R32(0x0143e750u + 7 * 4), now = time ? R32(time + 0xb8) : 0;
        if (now != frame) { frame = now; spent = 0; reach = left; left = INFINITY; }
        auto number = [](uint32_t at) { float f; memcpy(&f, Ptr<void>(at), 4); return f; };
        const float dx = (x + .5f) * number(self + 0x10) / across - number(camera - 0x6c), dz = (y + .5f) * number(self + 0x18) / across - number(camera - 0x64);
        const float far = std::sqrt(dx * dx + dz * dz);
        if (limit > 0 && (spent >= limit || far > reach + number(self + 0x10) / across)) {
            left = std::min(left, far);
            W32(piece, 0);
            W8(piece + 5, 1);
        } else {
            const auto at = std::chrono::steady_clock::now();
            const uint32_t mesh = Call(c, f_009b5da0, data + 0x94, {x, y, R32(self + 0x10), R32(self + 0x14), R32(self + 0x18), kind, density});
            spent += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - at).count();
            W32(piece, mesh);
            W8(piece + 5, !mesh);
            W32(piece + 0xc, x);
            W32(piece + 0x10, y);
            W8(piece + 6, 1);
        }
    }
    W32(piece + 8, R32(self + 0x7c));
    Return(c, piece, 4);
}
}
