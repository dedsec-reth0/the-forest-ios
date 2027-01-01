// Mono's JIT output ahead of time. Mono compiles a method to the same x86 instructions every time; only the 32-bit addresses
// in them differ between runs. So methods seen in a run on the Mac are saved (FOREST_JIT_SAVE), tools/jit2c.py turns them
// into C that reads those addresses from the live machine code, and here a compiled method that matches is run as C.
// The machine code itself stays data; what has no match runs in the interpreter.
#include <dlfcn.h>
#include <mach/mach.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../interp/interp.h"
#include "guest.h"
#include "jit_aot.h"
#include "win.h"

extern "C" {
extern const JitMethod* const g_jit_parts[] __attribute__((weak));
extern const uint32_t* const g_jit_counts[] __attribute__((weak));
extern const uint32_t g_jit_part_count __attribute__((weak));
}

extern "C" void RecompJitFault(Ctx* c, uint32_t pc, uint32_t code, uint32_t address) {
    const uint32_t next = g_interp_host.fault(c, pc, code, address);
    throw InterpNonLocal{*c, next};  // the interpreter below goes on, in the middle of the method
}
extern "C" void RecompJitPoll(Ctx* c, uint32_t pc) { g_interp_host.poll(c, pc); }

namespace native {
namespace {
struct Slot { std::atomic<uint32_t> va; RecompFn fn; };
constexpr uint32_t kSlots = 1u << 19;
Slot g_slots[kSlots];
std::mutex g_mutex;
std::unordered_multimap<uint32_t, const JitMethod*> g_by_size;
struct Seen { uint32_t start, size, info; std::vector<uint8_t> code; };  // code: as it was at the first call
std::vector<Seen> g_seen;
uint32_t g_known = 0, g_methods = 0, g_bound = 0;
uint32_t Hash(uint32_t va) { return (va * 0x9e3779b1u) >> 13; }

Slot* Find(uint32_t va) {
    for (uint32_t i = Hash(va);; i = (i + 1) & (kSlots - 1)) {
        const uint32_t at = g_slots[i].va.load(std::memory_order_acquire);
        if (at == va) return &g_slots[i];
        if (!at) return nullptr;
    }
}
bool Same(const JitMethod& m, uint32_t va) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t* p = Ptr<uint8_t>(va);
    uint32_t k = 0;
    for (uint32_t i = 0; i < m.size;) {
        if (k < m.live_count && (m.live[k] & 0x7fffffffu) == i) {
            // A call is left out whole; that it is one must be checked, or "mov eax, <number>" in its place would match.
            if (m.live[k] >> 31 && p[i] != 0xe8) return false;
            i += m.live[k] >> 31 ? 5 : 4;
            ++k;
            continue;
        }
        h = (h ^ p[i++]) * 0x100000001b3ull;
    }
    return h == m.hash;
}
bool GuestReadable(uint32_t va, char* out) {  // false where nothing is mapped, instead of a crash
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), vm_address_t(Ptr<uint8_t>(va)), 1, vm_address_t(out), &got) == KERN_SUCCESS;
}
std::string MethodName(Ctx* c, uint32_t info) {
    static const uint32_t method_of = MonoExport("mono_jit_info_get_method"), name_of = MonoExport("mono_method_full_name"), gfree = MonoExport("g_free");
    const uint32_t name = GuestCallFrom(c, name_of, {GuestCallFrom(c, method_of, {info}), 1});
    std::string s = name ? Str(name) : "?";
    if (name) GuestCallFrom(c, gfree, {name});
    return s;
}
}  // namespace

// fn of a method known to run as C, null for the interpreter; false: never seen, JitBind decides.
bool JitLookup(uint32_t va, RecompFn* fn) {
    const Slot* s = Find(va);
    if (!s) return false;
    *fn = s->fn;
    return true;
}
// Called with the thread in the host (HostScope).
RecompFn JitBind(Ctx* c, uint32_t va) {
    static const bool save = getenv("FOREST_JIT_SAVE");
    static const bool ready = [] {
        uint32_t lo = 0, hi = ~0u;  // FOREST_JIT_ONLY="<lo> <hi>": only hashes that start in this range, to find a wrong method
        if (const char* only = getenv("FOREST_JIT_ONLY")) sscanf(only, "%x %x", &lo, &hi);
        if (&g_jit_part_count && !getenv("FOREST_NO_JIT_AOT"))
            for (uint32_t p = 0; p < g_jit_part_count; ++p)
                for (const JitMethod* m = g_jit_parts[p]; m < g_jit_parts[p] + *g_jit_counts[p]; ++m)
                    if (uint32_t(m->hash >> 32) >= lo && uint32_t(m->hash >> 32) <= hi) g_by_size.insert({m->size, m});
        Log("jit: %zu methods translated ahead of time", g_by_size.size());
        return true;
    }();
    (void)ready;
    static uint32_t domain_get = 0, find = 0, start_of = 0, size_of = 0;
    if (!find) {
        domain_get = MonoExport("mono_domain_get"); start_of = MonoExport("mono_jit_info_get_code_start");
        size_of = MonoExport("mono_jit_info_get_code_size"); find = MonoExport("mono_jit_info_table_find");
        if (!find) return nullptr;  // no Mono yet
    }
    uint32_t info = 0, start = 0, size = 0;
    {
        if (const uint32_t domain = GuestCallFrom(c, domain_get, {})) info = GuestCallFrom(c, find, {domain, va});
        if (info) { start = GuestCallFrom(c, start_of, {info}); size = GuestCallFrom(c, size_of, {info}); }
    }
    RecompFn fn = nullptr;
    if (info && start == va) {
        auto [a, b] = g_by_size.equal_range(size);
        for (; a != b && !fn; ++a) if (Same(*a->second, va)) fn = a->second->fn;
        const std::string name = MethodName(c, info);
        // Not translated: it runs, but slowly. A list for the next recording (tools/jit2c.py).
        if (static int told = 0; !fn && name.find("dynamic-method") == std::string::npos && told < 400) { ++told; Log("jit: not in C: %s", name.c_str()); }
        if (name.find("dynamic-method") != std::string::npos) fn = nullptr;  // its memory is freed and used again
        if (name.rfind("TheForestQualitySettings:SetTextureQuality ", 0) == 0) fn = TextureQuality(fn);
        static const bool tell = getenv("FOREST_JIT_NAMES") != nullptr;  // the j_<hash> of a hitch and what it is in the game
        if (Dl_info d; tell && fn && dladdr(reinterpret_cast<void*>(fn), &d) && d.dli_sname) Log("jit: %s = %s", d.dli_sname, name.c_str());
        if (fn && name.find("QualitySettings:set_masterTextureLimit ") != std::string::npos) fn = TextureLimit(fn);
        fn = LauncherGraphics(name, Seldom(name, EventSearch(name, ListSearch(name, fn))));
    }
    std::lock_guard<std::mutex> l(g_mutex);
    if (Slot* s = Find(va)) return s->fn;
    if (info && start == va) {
        if (save) g_seen.push_back({start, size, info, {Ptr<uint8_t>(va), Ptr<uint8_t>(va) + size}});
        ++g_methods;
        g_bound += fn != nullptr;
    }
    if (++g_known > kSlots / 2) Fatal("jit: too many code addresses");
    for (uint32_t i = Hash(va);; i = (i + 1) & (kSlots - 1)) if (!g_slots[i].va.load(std::memory_order_relaxed)) {
        g_slots[i].fn = fn;
        g_slots[i].va.store(va, std::memory_order_release);
        break;
    }
    return fn;
}
std::string JitStats() {
    std::lock_guard<std::mutex> l(g_mutex);
    return "jit: " + std::to_string(g_methods) + " methods ran, " + std::to_string(g_bound) + " of them as C";
}

// FOREST_JIT_SAVE=<file>, on kill -USR1: every method that ran, for tools/jit2c.py. On a guest thread, inside a host call.
void JitSave(Ctx* c) {
    const char* path = getenv("FOREST_JIT_SAVE");
    if (!path) return;
    std::vector<Seen> seen;
    { std::lock_guard<std::mutex> l(g_mutex); seen = g_seen; }
    FILE* f = fopen((std::string(path) + ".tmp").c_str(), "wb");
    if (!f) return;
    auto put = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
    for (const Seen& s : seen) {
        const std::string name = MethodName(c, s.info);
        const uint8_t* p = s.code.data();
        put(s.start); put(s.size); put(uint32_t(name.size()));
        fwrite(name.data(), 1, name.size(), f);
        fwrite(p, 1, s.size, f);
        std::vector<uint32_t> tables;  // mov eax, table; add eax, ecx; mov eax, [eax]; jmp eax: position of the jmp, count, targets
        uint32_t n = 0;
        static const uint8_t jump[] = {0x03, 0xc1, 0x8b, 0x00, 0xff, 0xe0};
        for (uint32_t i = 0; i + 11 <= s.size; ++i) {
            if (p[i] != 0xb8 || memcmp(p + i + 5, jump, sizeof jump)) continue;
            uint32_t t;
            memcpy(&t, p + i + 1, 4);
            char seen_byte;
            if ((t & 3) || GuestReadable(t, &seen_byte) == false) continue;  // these bytes only look like a table
            std::vector<uint32_t> to;
            for (; to.size() < 4096; t += 4) { const uint32_t a = R32(t); if (a < s.start || a >= s.start + s.size) break; to.push_back(a - s.start); }
            ++n;
            tables.push_back(i + 9); tables.push_back(uint32_t(to.size()));
            tables.insert(tables.end(), to.begin(), to.end());
        }
        put(n);
        fwrite(tables.data(), 4, tables.size(), f);
    }
    fclose(f);
    rename((std::string(path) + ".tmp").c_str(), path);
    Log("jit: %zu methods saved to %s; %s", seen.size(), path, JitStats().c_str());
}
}  // namespace native
