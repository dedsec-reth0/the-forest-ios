// Guest execution for the native host: dispatch between imports, recompiled functions and the interpreter, calls from
// the host into the guest, thread suspension (Mono's GC stops the world with SuspendThread) and Win32 exceptions.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../interp/interp.h"
#include "guest.h"
#include "win.h"

extern "C" {
volatile uint32_t RecompRestrictLo = 0, RecompRestrictHi = 0xffffffffu, RecompTestDetours = 0;
uint8_t* RecompMemoryBase = nullptr;
uint8_t RecompMisalignedLocks[256] = {};
volatile int g_recomp_trace = 0;
}

namespace native {

thread_local Ctx* tl_ctx = nullptr;  // state of the guest code that last called out to the host on this thread

// ---- suspension ----
namespace {
std::mutex g_suspend_mutex;
std::condition_variable g_suspend_cv;

// The thread stops touching guest state: it is in host code (or parked) and its registers are in *c.
void EnterHost(GuestThread* t, Ctx* c, uint32_t pc) {
    t->ctx = c;
    t->pc = pc;
    t->in_host.store(1);
    if (t->suspend.load()) {
        std::lock_guard<std::mutex> lock(g_suspend_mutex);
        g_suspend_cv.notify_all();
    }
}
void LeaveHost(GuestThread* t) {
    for (;;) {
        t->in_host.store(0);
        if (!t->suspend.load()) return;
        t->in_host.store(1);
        std::unique_lock<std::mutex> lock(g_suspend_mutex);
        g_suspend_cv.notify_all();
        g_suspend_cv.wait(lock, [t] { return !t->suspend.load(); });
    }
}
struct HostScope {
    GuestThread* t;
    Ctx *saved_tl, *saved_ctx;
    uint32_t saved_pc;
    HostScope(Ctx* c, uint32_t pc) : t(CurrentThread()), saved_tl(tl_ctx), saved_ctx(t->ctx), saved_pc(t->pc) {
        tl_ctx = c;
        EnterHost(t, c, pc);
    }
    ~HostScope() {
        LeaveHost(t);
        tl_ctx = saved_tl;
        t->ctx = saved_ctx;
        t->pc = saved_pc;
    }
};
}  // namespace

uint32_t SuspendGuest(GuestThread* t) {
    std::unique_lock<std::mutex> lock(g_suspend_mutex);
    const uint32_t prev = uint32_t(t->suspend.fetch_add(1));
    if (t != CurrentThread()) {
        // Interpreters poll only until the thread has parked: the collector runs at full speed with the world stopped.
        __atomic_fetch_add(&g_interp_poll, 1, __ATOMIC_SEQ_CST);
        while (!g_suspend_cv.wait_for(lock, std::chrono::milliseconds(1), [t] { return t->in_host.load() != 0; })) {}
        __atomic_fetch_sub(&g_interp_poll, 1, __ATOMIC_SEQ_CST);
    }
    return prev;
}
uint32_t ResumeGuest(GuestThread* t) {
    std::lock_guard<std::mutex> lock(g_suspend_mutex);
    const int prev = t->suspend.load();
    if (prev > 0) {
        t->suspend.fetch_sub(1);
        g_suspend_cv.notify_all();
    }
    return uint32_t(prev);
}

// ---- contexts ----
void WriteContext(const Ctx* c, uint32_t pc, uint32_t x) {
    const uint32_t flags = R32(x) ? R32(x) : 0x1003fu;
    memset(Ptr<uint8_t>(x) + 4, 0, 0xcc - 4);
    W32(x, flags);
    W32(x + 0x1c, 0xffff0000u | c->fpu_cw);
    W32(x + 0x20, 0xffff0000u | ((c->fpu_sw & ~0x3800u) | (c->st_top & 7) << 11));
    W32(x + 0x24, 0xffffffffu);
    W32(x + 0x90, 0x3b); W32(x + 0x94, 0x23); W32(x + 0x98, 0x23);
    W32(x + 0x9c, c->edi); W32(x + 0xa0, c->esi); W32(x + 0xa4, c->ebx); W32(x + 0xa8, c->edx); W32(x + 0xac, c->ecx);
    W32(x + 0xb0, c->eax); W32(x + 0xb4, c->ebp); W32(x + 0xb8, pc); W32(x + 0xbc, 0x1b); W32(x + 0xc0, RecompEflags(c));
    W32(x + 0xc4, c->esp); W32(x + 0xc8, 0x23);
}
void ReadContext(Ctx* c, uint32_t* pc, uint32_t x) {
    c->edi = R32(x + 0x9c); c->esi = R32(x + 0xa0); c->ebx = R32(x + 0xa4); c->edx = R32(x + 0xa8); c->ecx = R32(x + 0xac);
    c->eax = R32(x + 0xb0); c->ebp = R32(x + 0xb4); *pc = R32(x + 0xb8); RecompSetEflags(c, R32(x + 0xc0)); c->esp = R32(x + 0xc4);
}

// ---- exceptions ----
namespace {
std::mutex g_veh_mutex;
std::vector<std::pair<uint32_t, uint32_t>> g_veh;  // handle, function
uint32_t g_unhandled_filter = 0;

// Runs the vectored handlers and the SEH chain. True: a handler asked to go on with the (edited) context.
bool Deliver(Ctx* c, uint32_t* pc, uint32_t code, uint32_t flags, const std::vector<uint32_t>& info) {
    Ctx tmp = *c;
    tmp.esp = (c->esp - 0x40) & ~15u;
    const uint32_t context = tmp.esp -= 0x2d0, record = tmp.esp -= 0x50, pointers = tmp.esp -= 0x10;
    W32(context, 0x1003fu);
    WriteContext(c, *pc, context);
    W32(record, code); W32(record + 4, flags); W32(record + 8, 0); W32(record + 12, *pc); W32(record + 16, uint32_t(info.size()));
    for (size_t i = 0; i < info.size(); ++i) W32(record + 20 + 4 * uint32_t(i), info[i]);
    W32(pointers, record); W32(pointers + 4, context);
    std::vector<std::pair<uint32_t, uint32_t>> veh;
    { std::lock_guard<std::mutex> lock(g_veh_mutex); veh = g_veh; }
    auto resume = [&] { ReadContext(c, pc, context); return true; };
    for (auto& [h, fn] : veh) if (GuestCallFrom(&tmp, fn, {pointers}) == 0xffffffffu) return resume();
    const uint32_t teb = c->fs_base;
    for (uint32_t frame = R32(teb); frame != 0xffffffffu && frame; frame = R32(frame)) {
        const uint32_t handler = R32(frame + 4);
        const uint32_t r = GuestCallFrom(&tmp, handler, {record, frame, context, pointers + 8});
        if (r == 0) return resume();
    }
    if (g_unhandled_filter && GuestCallFrom(&tmp, g_unhandled_filter, {pointers}) == 0xffffffffu) return resume();
    return false;
}

uint32_t OnFault(Ctx* c, uint32_t pc, uint32_t code, uint32_t address) {
    HostScope host(c, pc);
    std::vector<uint32_t> info;
    static const bool trace = getenv("FOREST_TRACE_FAULTS");
    if (trace) Log("fault %08x at %08x, address %08x: eax %08x ecx %08x edx %08x ebx %08x esp %08x ebp %08x esi %08x edi %08x", code, pc, address,
                   c->eax, c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
    if (code == 0xc0000005u) info = {0, address};
    if (Deliver(c, &pc, code, 0, info)) return pc;
    Log("registers: eax %08x ecx %08x edx %08x ebx %08x esp %08x ebp %08x esi %08x edi %08x", c->eax, c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
    Fatal("unhandled guest exception %08x at %08x (address %08x, called from %08x)", code, pc, address, R32(c->esp));
}
}  // namespace

void RaiseGuest(Ctx* c, uint32_t code, uint32_t flags, uint32_t n, uint32_t args) {
    std::vector<uint32_t> info;
    for (uint32_t i = 0; i < n && i < 15 && args; ++i) info.push_back(R32(args + 4 * i));
    uint32_t pc = R32(c->esp);
    Ctx at = *c;            // the state after RaiseException returned to its caller
    at.esp += 4 + 16;
    if (code == 0xe06d7363u && SettingInt("trace_exceptions", 0)) Log("C++ exception from %08x", pc);
    if (!Deliver(&at, &pc, code, flags, info)) Fatal("unhandled RaiseException %08x from %08x", code, pc);
    *c = at;
    c->ret_target = pc;
}

// ---- profile ----
// FOREST_PROFILE=<seconds>: every so many seconds, the guest functions the first thread was in (by call target or return).
constexpr int kProfileBit = 0x10000;  // beside the count of suspended threads
bool g_profiling = false;
std::map<uint32_t, uint32_t> g_pcs;
std::mutex g_pcs_mutex;
void CountPc(GuestThread* t, Ctx* c, uint32_t pc) {
    static GuestThread* const first = t;
    if (t != first) return;
    __atomic_fetch_and(&g_interp_poll, ~kProfileBit, __ATOMIC_SEQ_CST);
    std::lock_guard<std::mutex> l(g_pcs_mutex);
    ++g_pcs[pc];
    uint32_t f = c->ebp;
    for (int i = 0; i < 12 && f > c->esp && f < t->stack_hi - 8 && !(f & 3); ++i, f = R32(f)) ++g_pcs[R32(f + 4) | 0x80000000u];
}
void StartProfile() {
    const char* every = getenv("FOREST_PROFILE");
    if (!every) return;
    g_profiling = true;
    std::thread([n = atoi(every)] {
        for (int i = 1;; ++i) {
            usleep(2000);
            __atomic_fetch_or(&g_interp_poll, kProfileBit, __ATOMIC_SEQ_CST);
            if (i % (n * 400)) continue;
            std::lock_guard<std::mutex> l(g_pcs_mutex);
            std::vector<std::pair<uint32_t, uint32_t>> v;
            for (auto& [a, k] : g_pcs) v.push_back({k, a});
            std::sort(v.rbegin(), v.rend());
            std::string line;
            for (size_t k = 0; k < v.size() && k < 24; ++k) { char b[40]; snprintf(b, sizeof b, " %s%08x:%u", v[k].second >> 31 ? "ret " : "", v[k].second & 0x7fffffffu, v[k].first); line += b; }
            Log("profile:%s", line.c_str());
            g_pcs.clear();
        }
    }).detach();
}

// ---- dispatch ----
void UnityLogV(Ctx* c);  // win32_player.cpp
extern bool g_world_left;  // ui.cpp
uint32_t g_unity_log = 0;  // address of the log function in the loaded player, 0: not replaced

// Ahead-of-time code, linked in when it was generated (build/recomp/<image>); without it the interpreter runs the image.
struct RecompTableEntry { uint32_t va; RecompFn fn; };
extern "C" {
extern const RecompTableEntry g_recomp_table_mono[] __attribute__((weak));
extern const uint32_t g_recomp_count_mono __attribute__((weak));
extern const RecompTableEntry g_recomp_table_player[] __attribute__((weak));
extern const uint32_t g_recomp_count_player __attribute__((weak));
extern const RecompTableEntry g_recomp_table_fmod[] __attribute__((weak));
extern const uint32_t g_recomp_count_fmod __attribute__((weak));
extern const RecompTableEntry g_recomp_table_fmodstudio[] __attribute__((weak));
extern const uint32_t g_recomp_count_fmodstudio __attribute__((weak));
}
namespace {
std::vector<RecompTableEntry> g_functions;  // open addressing, a power of two at most half full
uint32_t g_functions_mask = 0;
uint32_t HashVa(uint32_t va) { return (va * 0x9e3779b1u) >> 8; }
void AddFunctions(const char* name, const RecompTableEntry* table, uint32_t count) {
    std::vector<RecompTableEntry> all;
    for (const RecompTableEntry& e : g_functions) if (e.va) all.push_back(e);
    all.insert(all.end(), table, table + count);
    uint32_t size = 1024;
    while (size < all.size() * 2) size *= 2;
    g_functions.assign(size, {0, nullptr});
    g_functions_mask = size - 1;
    for (const RecompTableEntry& e : all) {
        uint32_t i = HashVa(e.va) & g_functions_mask;
        while (g_functions[i].va) i = (i + 1) & g_functions_mask;
        g_functions[i] = e;
    }
    Log("recompiled code: %u functions of %s", count, name);
}
// The player's search for assets nothing refers to any more (the work of Resources.UnloadUnusedAssets, __thiscall, reached
// through a vtable): twice within three seconds of entering the world, half a second on the Mac and up to a whole one on an
// iPhone each time, with the picture standing still. It waits until memory is needed, or until the player has gone back to the
// menu: there the picture stands still anyway, and without it every world stayed in memory under the next one.
constexpr uint32_t kUnload = 0x0094b600u;
RecompFn Function(uint32_t va) {
    for (uint32_t i = HashVa(va) & g_functions_mask; g_functions[i].va; i = (i + 1) & g_functions_mask)
        if (g_functions[i].va == va) return g_functions[i].fn;
    return nullptr;
}
void UnloadUnused(Ctx* c) {
    const uint64_t left = M2AvailPhysBytes() >> 20, room = ArenaFree() >> 20;
    const bool keep = left > 1536 && room > 1024 && !g_world_left;
    g_world_left = false;
    Log("unload unused assets: %s (%llu MiB of memory left, %llu of addresses)", keep ? "not needed" : "now", (unsigned long long)left, (unsigned long long)room);
    if (!keep) return Function(kUnload)(c);
    const float done = 1;
    memcpy(Ptr<void>(c->ecx + 0x3c), &done, 4);  // the operation's progress
    c->ret_target = Pop32(c);
}
// Culling of the terrains for one camera (the terrain manager's, reached through a vtable). First it throws away what it built for
// cameras that have not drawn for 100 frames. The inventory, the book and the menus switch the player's camera off, so closing
// them built all the grass around anew: 0.8 s on the Mac with the picture standing still. The grass waits 20,000 frames now.
constexpr uint32_t kTerrainCull = 0x009c9e80u;
void TerrainCull(Ctx* c) {
    struct Kept { uint32_t terrain, camera, used; } kept[16];
    int n = 0;
    const uint32_t list = R32(c->ecx + 4), time = R32(0x0143e750u + 7 * 4), now = time ? R32(time + 0xb8) : 0;
    if (time && list && M2AvailPhysBytes() >> 20 > 1024)
        for (uint32_t at = R32(list); at != list && n < 16; at = R32(at)) {
            const uint32_t terrain = R32(at + 8), renderers = R32(terrain + 0xe8);
            for (uint32_t i = 0, all = R32(terrain + 0xf0); i < all && n < 16; ++i) {
                const uint32_t one = renderers + i * 20, age = now - R32(one + 16);
                if (!R32(one) || age <= 100 || age > 20000) continue;
                kept[n++] = {terrain, R32(one), R32(one + 16)};
                W32(one + 16, now - 100);
            }
        }
    Function(kTerrainCull)(c);
    for (int k = 0; k < n; ++k) {
        const uint32_t renderers = R32(kept[k].terrain + 0xe8);
        for (uint32_t i = 0, all = R32(kept[k].terrain + 0xf0); i < all; ++i)
            if (const uint32_t one = renderers + i * 20; R32(one) == kept[k].camera && R32(one + 16) == now - 100) W32(one + 16, kept[k].used);
    }
}
}  // namespace
// How long the render thread looks for new commands before it sleeps, in turns of 1.3 us (tools/recomp/player.py, BEFORE).
// Sleeping early is dear for the main thread, which has to wake it.
extern "C" uint32_t g_reader_turns;
uint32_t g_reader_turns = getenv("FOREST_READER_TURNS") ? uint32_t(atoi(getenv("FOREST_READER_TURNS"))) : 60;
extern "C" RecompFn RecompLookup(uint32_t va) {
    if (va && va == g_unity_log) return UnityLogV;
    if (va == kUnload && g_unity_log) return UnloadUnused;
    if (va == kTerrainCull && g_unity_log) return TerrainCull;
    if (!g_functions_mask || va >= kModulesEnd) return nullptr;
    return Function(va);
}
namespace {
// C for the code at va, null: interpret it. [esp] is the return address. Memory from the arena is Mono's JIT output.
thread_local bool tl_binding = false;
RecompFn FindCode(Ctx* c, uint32_t va) {
    if (va < kModulesEnd) return RecompLookup(va);
    RecompFn fn = nullptr;
    if (JitLookup(va, &fn) || tl_binding) return fn;
    tl_binding = true;  // the lookup calls into Mono itself
    { HostScope host(c, R32(c->esp)); fn = JitBind(c, va); }
    tl_binding = false;
    return fn;
}
}  // namespace
// With a 32-bit Windows the game starts with half-size textures (PlayerPreferences.Awake) and goes to quarter-size ones the
// first time the options are opened: 2,700 textures made anew, 6 seconds on an iPhone. Here they stay as the launcher says
// (0 whole, 1 half, 2 a quarter); until 0.35 this was always half, and the launcher's "whole" changed nothing.
#ifdef FOREST_GRAPHICS
uint32_t Small(uint32_t on);  // ui.cpp
#else
static uint32_t Small(uint32_t) { return 0; }
#endif
static uint32_t TextureSize() {
    static const uint32_t size = [] {
        int shadows, distance, grass, textures;
        const char* v = getenv("FOREST_GFX");
        const bool chosen = v && sscanf(v, "%d,%d,%d,%d", &shadows, &distance, &grass, &textures) == 4 && textures >= 0 && textures <= 2;
        return chosen ? uint32_t(2 - textures) : 1u;
    }();
    return size;
}
// Unity's own switch: PlayerPreferences.Awake turns it to half after the settings are read.
RecompFn TextureLimit(RecompFn theirs) {
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) {
        W32(c->esp + 4, TextureSize());
        Log("textures: size %u of 0 whole, 1 half, 2 a quarter", TextureSize());
        original(c);
    };
}
RecompFn TextureQuality(RecompFn theirs) {
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) {
        uint32_t was = 0;
        { HostScope host(c, R32(c->esp)); was = Small(0); }
        W32(c->esp + 8, TextureSize());
        original(c);
        if (was) { HostScope host(c, R32(c->esp)); Small(was); }
    };
}
#include "lists.inc"
#include "events.inc"
// The launcher owns the graphics. One touch of a preset in the game's options replaced all of it, and Unity's change of quality
// level made every texture anew: 9 s of nothing on an iPhone, then half the frames. What the options screen does to those
// settings is undone here; the rest of it (sound, field of view, controls) works as ever.
#ifdef FOREST_GRAPHICS
std::vector<uint8_t> GraphicsNow();  // ui.cpp
void GraphicsBack(const std::vector<uint8_t>& was);
void HideGraphicsRows(uint32_t options);
void NearerShadows();
#else
static std::vector<uint8_t> GraphicsNow() { return {}; }
static void GraphicsBack(const std::vector<uint8_t>&) {}
static void HideGraphicsRows(uint32_t) {}
static void NearerShadows() {}
#endif
static thread_local int tl_options = 0;  // inside the options screen's own work
template <int kWhich> static RecompFn OptionsScreen(RecompFn theirs) {
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) {
        const uint32_t back = R32(c->esp), self = R32(c->esp + 4);
        std::vector<uint8_t> was;
        if (!tl_options) { HostScope host(c, back); was = GraphicsNow(); }
        struct In { In() { ++tl_options; } ~In() { --tl_options; } };
        { In in; original(c); }
        if (tl_options) return;
        const uint32_t result[2] = {c->eax, c->edx};
        { HostScope host(c, back); GraphicsBack(was); if (!kWhich) HideGraphicsRows(self); }
        c->eax = result[0]; c->edx = result[1];
    };
}
template <int kWhich> static RecompFn NotFromOptions(RecompFn theirs) {
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) { if (tl_options) Return(c, 0, 0); else original(c); };
}
static RecompFn Atmosphere(RecompFn theirs) {  // it sets the sun's shadows anew every frame, 60 m at the least
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) {
        const uint32_t back = R32(c->esp);
        original(c);
        HostScope host(c, back);
        NearerShadows();
    };
}
RecompFn LauncherGraphics(const std::string& name, RecompFn theirs) {
    static const bool on = getenv("FOREST_GFX") != nullptr;
    if (!on || !theirs) return theirs;
    auto is = [&](const char* start) { return name.rfind(start, 0) == 0; };
    if (is("TheForestAtmosphere:Update ")) return Atmosphere(theirs);
    if (is("MenuOptions:OnChangePreset ")) return OptionsScreen<0>(theirs);
    if (is("MenuOptions:CopySettingsFromGUI ")) return OptionsScreen<1>(theirs);
    if (is("TheForestQualitySettings:SetUnityQualityFromShadowLevel ")) return NotFromOptions<0>(theirs);
    if (is("TheForestQualitySettings:SetTextureQuality ")) return NotFromOptions<1>(theirs);
    if (is("TheForestQualitySettings:SetTerrainQuality ")) return NotFromOptions<2>(theirs);
    if (is("TheForestQualitySettings:SetMaterialQuality ")) return NotFromOptions<3>(theirs);
    return theirs;
}
// Work the game does every frame that can wait: the ocean's mirror picture (drawn in the forest too) is made anew every third
// frame, and the thread that goes through the list of things to swap for simpler ones by distance is woken seven times a
// second instead of once per frame.
RecompFn Seldom(const std::string& name, RecompFn theirs) {
    static RecompFn mirror, distances;
    if (!theirs || getenv("FOREST_ALL_WORK")) return theirs;
    if (name.rfind("Ceto.PlanarReflection:RenderReflection ", 0) == 0) {
        mirror = theirs;
        return [](Ctx* c) {
            static uint32_t n = 0;
            if (++n > 30 && n % 3) { Return(c, 0, 0); return; }
            mirror(c);
        };
    }
    if (name.rfind("WorkScheduler:LateUpdate ", 0) == 0) {  // all it does is to set that thread's event
        distances = theirs;
        return [](Ctx* c) {
            static std::chrono::steady_clock::time_point next;
            const auto now = std::chrono::steady_clock::now();
            if (now < next) { Return(c, 0, 0); return; }
            next = now + std::chrono::milliseconds(140);
            distances(c);
        };
    }
    return theirs;
}
extern "C" void RecompPoll(Ctx* c) {
    GuestThread* t = CurrentThread();
    if (t->suspend.load()) HostScope host(c, R32(c->esp));
}

// Addresses called lately and their C, tens of thousands of calls a frame. One word each, so a reader never sees half of
// one: the address, and the function as its distance from this image's code. An address keeps its function for good
// (JitBind leaves out methods whose memory is used again).
namespace {
constexpr uint32_t kRecent = 1u << 15;
std::atomic<uint64_t> g_recent[kRecent];
inline std::atomic<uint64_t>& Recent(uint32_t va) { return g_recent[((va >> 2) ^ (va >> 17) ^ (va << 13)) & (kRecent - 1)]; }
}  // namespace
static void DispatchSlowly(Ctx* c, uint32_t target);

void QuickEnter(Ctx* c) {  // EnterCriticalSection: only a wait lets the collector in (imports.cpp, QuickImport)
    if (!TryCriticalSection(R32(c->esp + 4))) {
        HostScope host(c, R32(c->esp));
        EnterCriticalSection(R32(c->esp + 4));
    }
    Return(c, 0, 1);
}

// The few instructions Mono writes in front of methods: which of a class's methods an interface call means (cmp edx, <method>;
// jne; jmp [<slot>]), a delegate's target, the step over a boxed value's header, the look into a table of generic types or at
// a class's "is initialized". A thousand a frame, so they do not go through the interpreter, which still gets whatever is not known here, at the instruction that is not.
static void RunThunk(Ctx* c) {
    uint32_t at = c->ret_target, a = 0, b = 0;
    bool compared = false;  // a with b, and the flags do not say so yet
    uint32_t* const reg[8] = {&c->eax, &c->ecx, &c->edx, &c->ebx, &c->esp, &c->ebp, &c->esi, &c->edi};
    // [reg + number], [esp + number]: its address and length without the opcode, 0: something else, or no such memory.
    auto memory = [&](uint32_t p, uint32_t* length) -> uint32_t {
        const uint8_t m = R8(p), mode = m >> 6, r = m & 7;
        uint32_t n = 1;
        if (mode == 3) return 0;
        if (mode == 0 && r == 5) { *length = 5; return R32(p + 1); }
        if (r == 4) { if (R8(p + 1) != 0x24) return 0; n = 2; }
        const uint32_t off = mode == 0 ? 0 : mode == 1 ? uint32_t(int32_t(int8_t(R8(p + n)))) : R32(p + n);
        *length = n + (mode == 0 ? 0 : mode == 1 ? 1 : 4);
        return *reg[r] < 0x10000 ? 0 : *reg[r] + off;
    };
    for (int steps = 0; steps < 200; ++steps) {
        const uint8_t op = R8(at), next = R8(at + 1);
        uint32_t n = 0;
        if (op == 0x81 && next >= 0xf8 && next != 0xfc) { compared = true; a = *reg[next & 7]; b = R32(at + 2); at += 6; }
        else if (op == 0x3d) { compared = true; a = c->eax; b = R32(at + 1); at += 5; }
        else if (const bool far = op == 0x0f; compared && ((far ? next : op) & 0xf8) == (far ? 0x80 : 0x70)) {
            const uint8_t cc = (far ? next : op) & 15;
            if (cc < 2 || cc > 7) break;
            const bool yes = (cc >> 1 == 1 ? a < b : cc >> 1 == 2 ? a == b : a <= b) != bool(cc & 1);
            const uint32_t to = far ? R32(at + 2) : uint32_t(int32_t(int8_t(next)));
            at += far ? 6 : 2;
            if (yes) at += to;
        }
        else if (op == 0x85 && next >= 0xc0 && (next >> 3 & 7) == (next & 7)) { compared = true; a = *reg[next & 7]; b = 0; at += 2; }  // test r, r
        else if (op == 0xf7 && next < 0xc0 && (next & 0x38) == 0) {  // test [], number
            const uint32_t p = memory(at + 1, &n);
            if (!p) break;
            compared = true; a = R32(p) & R32(at + 1 + n); b = 0; at += 5 + n;
        }
        else if (op == 0xc3) {
            if (compared) SubFlags(c, a, b, 0, 32);
            c->ret_target = Pop32(c);
            return;
        }
        else if (op == 0xe9) return RecompDispatch(c, at + 5 + R32(at + 1));
        else if (op == 0xeb) at += 2 + uint32_t(int32_t(int8_t(next)));
        else if (op == 0xff && (next & 0x38) == 0x20) {
            const uint32_t p = memory(at + 1, &n);
            if (!p) break;
            return RecompDispatch(c, R32(p));
        }
        else if (op == 0x8b && (next & 0x38) != 0x20) {
            const uint32_t p = memory(at + 1, &n);
            if (!p) break;
            *reg[next >> 3 & 7] = R32(p); at += 1 + n;
        }
        else if (op == 0x89) {
            const uint32_t p = memory(at + 1, &n);
            if (!p) break;
            W32(p, *reg[next >> 3 & 7]); at += 1 + n;
        }
        else if ((op == 0x83 || op == 0x81) && (next & 0x38) == 0 && next < 0xc0) {  // add
            const uint32_t p = memory(at + 1, &n);
            if (!p) break;
            W32(p, AddFlags(c, R32(p), op == 0x83 ? uint32_t(int32_t(int8_t(R8(at + 1 + n)))) : R32(at + 1 + n), 0, 32));
            at += 1 + n + (op == 0x83 ? 1 : 4); compared = false;
        }
        else if (op >= 0xb8 && op < 0xc0 && op != 0xbc) { *reg[op & 7] = R32(at + 1); at += 5; }
        else break;
    }
    if (compared) SubFlags(c, a, b, 0, 32);
    InterpRun(c, at);
}
extern "C" void RecompDispatch(Ctx* c, uint32_t target) {  // the usual way: a dozen instructions and no stack frame
    const uint64_t e = Recent(target).load(std::memory_order_relaxed);
    if (__builtin_expect(uint32_t(e >> 32) != target || !uint32_t(e), 0)) [[clang::musttail]] return DispatchSlowly(c, target);
    c->ret_target = target;
    return reinterpret_cast<RecompFn>(reinterpret_cast<intptr_t>(&RecompDispatch) + int32_t(uint32_t(e)))(c);
}
__attribute__((noinline)) static void DispatchSlowly(Ctx* c, uint32_t target) {
    std::atomic<uint64_t>& recent = Recent(target);
    if (InImportArea(target)) {
        if (const ImportFn quick = QuickImport(target)) {
            const intptr_t off = reinterpret_cast<intptr_t>(quick) - reinterpret_cast<intptr_t>(&RecompDispatch);
            if (off == int32_t(off) && g_unity_log) recent.store(uint64_t(target) << 32 | uint32_t(int32_t(off)), std::memory_order_relaxed);
            return quick(c);
        }
        HostScope host(c, R32(c->esp));
        if (!DispatchImport(c, target)) Fatal("bad import target %08x", target);
        return;
    }
    if (RecompFn fn = FindCode(c, target)) {
        c->ret_target = target;  // a Mono method as C takes its own address from here (jit_aot.h)
        const intptr_t off = reinterpret_cast<intptr_t>(fn) - reinterpret_cast<intptr_t>(&RecompDispatch);
        if (off == int32_t(off) && off && g_unity_log) recent.store(uint64_t(target) << 32 | uint32_t(int32_t(off)), std::memory_order_relaxed);
        return fn(c);
    }
    if (target >= kModulesEnd && g_unity_log) {
        const intptr_t off = reinterpret_cast<intptr_t>(&RunThunk) - reinterpret_cast<intptr_t>(&RecompDispatch);
        if (!tl_binding && off == int32_t(off)) recent.store(uint64_t(target) << 32 | uint32_t(int32_t(off)), std::memory_order_relaxed);
        c->ret_target = target;
        return RunThunk(c);
    }
    InterpRun(c, target);
}

void InitRuntime() {
    if (!getenv("FOREST_INTERPRET")) {  // set: everything in the interpreter, to compare
        if (&g_recomp_count_mono) AddFunctions("mono.dll", g_recomp_table_mono, g_recomp_count_mono);
        if (&g_recomp_count_player) AddFunctions("TheForest32.exe", g_recomp_table_player, g_recomp_count_player);
        const bool sound = !getenv("FOREST_INTERPRET_SOUND");
        if (sound && &g_recomp_count_fmod) AddFunctions("fmod.dll", g_recomp_table_fmod, g_recomp_count_fmod);
        if (sound && &g_recomp_count_fmodstudio) AddFunctions("fmodstudio.dll", g_recomp_table_fmodstudio, g_recomp_count_fmodstudio);
    }
    g_interp_host.external = [](Ctx* c, uint32_t t) { return InImportArea(t) || FindCode(c, t) != nullptr; };
    g_interp_host.entry = [](Ctx* c, uint32_t t) { return t >= kModulesEnd && t < 0xf0000000u && FindCode(c, t) != nullptr; };
    g_interp_host.call = [](Ctx* c, uint32_t t) { RecompDispatch(c, t); };
    StartProfile();
    g_interp_host.fault = OnFault;
    g_interp_host.poll = [](Ctx* c, uint32_t pc) {
        GuestThread* t = CurrentThread();
        if (g_profiling) CountPc(t, c, pc);
        if (!t->suspend.load()) return;
        HostScope host(c, pc);
    };
    g_interp_host.unsupported = [](Ctx* c, uint32_t pc) {
        std::string b;
        for (int i = 0; i < 12; ++i) { char h[4]; snprintf(h, sizeof h, "%02x ", R8(pc + uint32_t(i))); b += h; }
        Fatal("unsupported instruction at %08x: %s(esp %08x)", pc, b.c_str(), c->esp);
    };
}

uint32_t GuestCall(uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx, uint32_t* edx_out) {
    GuestThread* t = CurrentThread();
    Ctx c;
    memset(&c, 0, sizeof c);
    c.esp = (tl_ctx ? tl_ctx->esp - 256 : t->stack_hi - 64) & ~15u;
    c.fs_base = t->teb;
    c.stack_lo = t->stack_lo;
    c.stack_hi = t->stack_hi;
    c.fpu_cw = 0x027f;
    c.mxcsr = 0x1f80;
    c.ecx = ecx;
    for (const uint32_t* a = args.end(); a != args.begin();) Push32(&c, *--a);
    Push32(&c, 0xfffffff0u);  // never jumped to
    struct Scope {
        GuestThread* t;
        Ctx* saved = tl_ctx;
        Ctx* ctx = t->ctx;
        uint32_t pc = t->pc;
        explicit Scope(GuestThread* g) : t(g) { tl_ctx = nullptr; LeaveHost(t); }
        ~Scope() { tl_ctx = saved; EnterHost(t, ctx, pc); }
    } scope(t);
    InterpEnter(&c, va, g_interp_host.external(&c, va));
    if (edx_out) *edx_out = c.edx;
    return c.eax;
}

uint32_t GuestCallFrom(Ctx* c, uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx) {
    struct Scope { Ctx* saved = tl_ctx; ~Scope() { tl_ctx = saved; } } scope;
    tl_ctx = c;
    return GuestCall(va, args, ecx);
}

extern "C" void RecompSinglePrecision() {  // runtime_fp.h: player and mono are translated as if this never happened
    static std::atomic<int> told{0};
    if (told.fetch_add(1) < 3) Log("x87: 24-bit precision was asked for; results keep 53 bits");
}
extern "C" void RecompCpuid(Ctx* c) {
    switch (c->eax) {
        case 0: c->eax = 1; c->ebx = 0x756e6547; c->edx = 0x49656e69; c->ecx = 0x6c65746e; break;  // GenuineIntel
        case 1: c->eax = 0x00000f29; c->ebx = 0x00010800; c->ecx = 0x00000001; c->edx = 0x078bfbffu; break;  // SSE3
        default: c->eax = c->ebx = c->ecx = c->edx = 0;
    }
}
// Instructions the recompiler has no C for run in the interpreter (INTERPRET_UNSUPPORTED); control flow it lost is fatal.
extern "C" void RecompUnimplemented(Ctx* c, uint32_t va, const char* what) {
    const uint32_t next = InterpStep(c, va);
    if (next <= va || next > va + 15) Fatal("trap at %08x (%s), esp=%08x", va, what, c->esp);
}

// ---- the imports that belong to exceptions ----
namespace {
#define K(name) void k_##name(Ctx* c)
K(AddVectoredExceptionHandler) {
    std::lock_guard<std::mutex> lock(g_veh_mutex);
    static uint32_t next = 0x00ef0000u;
    next += 4;
    if (Arg(c, 0)) g_veh.insert(g_veh.begin(), {next, Arg(c, 1)}); else g_veh.push_back({next, Arg(c, 1)});
    Return(c, next, 2);
}
K(RemoveVectoredExceptionHandler) {
    std::lock_guard<std::mutex> lock(g_veh_mutex);
    for (size_t i = 0; i < g_veh.size(); ++i) if (g_veh[i].first == Arg(c, 0)) { g_veh.erase(g_veh.begin() + long(i)); break; }
    Return(c, 1, 1);
}
K(SetUnhandledExceptionFilter) { uint32_t old = g_unhandled_filter; g_unhandled_filter = Arg(c, 0); Return(c, old, 1); }
K(RtlUnwind) {
    const uint32_t target = Arg(c, 0), ret = Arg(c, 3), teb = c->fs_base;
    uint32_t record = Arg(c, 2);
    Ctx tmp = *c;
    tmp.esp = (c->esp - 0x40) & ~15u;
    const uint32_t context = tmp.esp -= 0x2d0, own = tmp.esp -= 0x50, disp = tmp.esp -= 0x10;
    W32(context, 0x1003fu);
    WriteContext(c, R32(c->esp), context);
    if (!record) { record = own; memset(Ptr<void>(own), 0, 0x50); W32(own, 0xc0000027u); W32(own + 12, R32(c->esp)); }
    W32(record + 4, R32(record + 4) | (target ? 2u : 6u));  // EXCEPTION_UNWINDING, EXIT_UNWIND
    for (uint32_t frame = R32(teb); frame != 0xffffffffu && frame != target;) {
        const uint32_t next = R32(frame);
        GuestCallFrom(&tmp, R32(frame + 4), {record, frame, context, disp});
        W32(teb, next);
        frame = next;
    }
    Return(c, ret, 4);
}
#undef K
const ImportDef kDefs[] = {
    {"kernel32.dll", "AddVectoredExceptionHandler", k_AddVectoredExceptionHandler},
    {"kernel32.dll", "RemoveVectoredExceptionHandler", k_RemoveVectoredExceptionHandler},
    {"kernel32.dll", "SetUnhandledExceptionFilter", k_SetUnhandledExceptionFilter},
    {"kernel32.dll", "RtlUnwind", k_RtlUnwind},
};
ImportRegistrar g_reg(kDefs);
}  // namespace

}  // namespace native
