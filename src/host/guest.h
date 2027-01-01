// Native host (no Wine): runs the recompiled engine in a 64-bit process. Guest memory is a private 4 GiB window of
// the host address space at kGuestBase (RECOMP_FLAT_MEMORY, RECOMP_GUEST_BASE): a guest address is an offset into it.
#pragma once

// Phone builds (Android, iOS): the mobile defaults (render size, 16:9 frame, display modes of the render size).
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define M2_MOBILE 1
#else
#define M2_MOBILE 0
#endif

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "runtime.h"

namespace native {
constexpr uint32_t kUserSpaceEnd = 0xfffe0000u;  // TheForest32.exe is large-address aware: 4 GB on 64-bit Windows, and it needs over 2 GB for the menu
inline std::atomic<uint32_t> g_render_tid{0};  // the thread that calls Present (profiler.cpp)

// ---- logging ----
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// A start that cannot go on: logs, shows `what` to the user and ends the process (main.cpp).
[[noreturn]] void StartupFailure(const char* what);
[[noreturn]] void Fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- guest memory (memory.cpp) ----
// Reserves the guest address space. Must run before anything is mapped.
bool TryCriticalSection(uint32_t cs);  // kernel32.cpp
void EnterCriticalSection(uint32_t cs);
void QuickEnter(Ctx* c);  // runtime.cpp
bool CrossedAccess(void* context);  // SIGBUS: an ordered access across a 16-byte line, done by hand (memory.cpp)
void ReportCrossed();
void InitGuestMemory();
// Page-granular allocation (VirtualAlloc). `at` != 0 requests a fixed address. Returns 0 on failure.
uint32_t PageAlloc(uint32_t size, uint32_t at = 0);
uint64_t ArenaFree();  // guest addresses still to be had, in bytes
void PageFree(uint32_t addr);
int GuestRegionInfo(uint32_t addr, uint32_t* start, uint32_t* end);  // 1 allocated, 0 free, 2 other
// Byte-granular heap (malloc, HeapAlloc, operator new of the host-side shims).
uint32_t HeapAlloc(uint32_t size);
std::string ArenaBlocks();
void HeapFree(uint32_t addr);
void HeapTag(uint32_t addr, const uint32_t* callers, int n);  // FOREST_HEAP_CENSUS: who allocated the block
std::string HeapCensus();  // live bytes and blocks per caller chain
uint32_t HeapSize(uint32_t addr);
uint32_t HeapRealloc(uint32_t addr, uint32_t size);

// Guest address <-> host pointer. The guest's NULL stays nullptr (host code tests optional arguments for null).
#ifdef RECOMP_GUEST_BASE_DYNAMIC
inline const uintptr_t& kGuestBase = RecompGuestBase;  // set by InitGuestMemory (iOS)
#else
constexpr uint64_t kGuestBase = RECOMP_GUEST_BASE;
#endif
template <typename T>
inline T* Ptr(uint32_t a) { return a ? reinterpret_cast<T*>(static_cast<uintptr_t>(kGuestBase + a)) : nullptr; }
inline char* Str(uint32_t a) { return Ptr<char>(a); }
inline uint32_t Addr(const void* p) {
    return p ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p) - kGuestBase) : 0;
}
// Copies a host string into a new guest heap block.
uint32_t GuestStrdup(const char* s);

// ---- threads (thread.cpp) ----
// Per guest thread state: its TEB in guest memory and the Ctx of the code currently running on it.
struct GuestThread {
    uint32_t teb;
    uint32_t stack_lo, stack_hi;
    uint32_t id;
    uint32_t last_error;
    Ctx* ctx = nullptr;                 // guest state while the thread is in the host or parked (runtime.cpp)
    uint32_t pc = 0;                    // guest address it goes on at
    std::atomic<int> suspend{0}, in_host{1}, parked{0};
    uint32_t current_fiber;  // guest fiber handle (0 when the thread is not a fiber)
};
GuestThread* CurrentThread();
// Runs fn(arg) on a fresh host stack of `size` bytes on the calling thread (thread.cpp).
void RunOnLargeStack(size_t size, void (*fn)(void*), void* arg);
// Creates the guest state for the calling host thread (main thread or a thread started by CreateThread).
GuestThread* AttachThread(uint32_t stack_size);
// Hang diagnostics (watchdog.cpp): guest threads register themselves; the watchdog watches the frame counter.
void RegisterGuestThread();

RecompFn RecompOverride(uint32_t va, RecompFn fn);  // runtime.cpp: a host function in place of an indirectly called one
void InstallModCut();                               // m2_mod_cut.cpp: optional mod, setting mod_cut_content
void ModCutTick(Ctx* c, uint32_t L);                // m2_mod_cut.cpp: from the game tick (m2_script.cpp)
void ModCutAutostart();                             // m2_mod_cut.cpp: the launcher's Free Ride button
void LuaHoldForGameStart();                         // m2_script.cpp: a game (re)starts, its Lua states are torn down
void InstallMapWatch();                             // m2_script.cpp: the map screen is open (state bit)
void ApplyAutoAim();                                // m2_feel.cpp: the game's AutoAim option (setting auto_aim)
void InstallWideView();                              // m2_script.cpp: setting wide_view
int LockpickBits();
int LoadLevel();                                      // d3d9.cpp: load governor level (0 = the player's settings)

// ---- calls into guest code ----
// Calls the recompiled function at `va` with stdcall/cdecl arguments on the current guest thread's stack; returns
// eax (edx in *edx_out when given). ecx is passed for thiscall.
uint32_t GuestCallFrom(Ctx* c, uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx = 0);
uint32_t GuestCall(uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx = 0, uint32_t* edx_out = nullptr);

// ---- imports (imports.cpp) ----
// An import handler runs with the guest return address at [esp] and the arguments above it.
using ImportFn = void (*)(Ctx*);
struct ImportDef {
    const char* dll;    // lower case, e.g. "kernel32.dll"
    const char* name;   // export name, or "#<ordinal>"
    ImportFn fn;
};
// Guest address that dispatches to the handler for dll!name (unimplemented ones log and abort when called).
uint32_t ImportThunk(const char* dll, const char* name);
// True and runs the handler when `target` is an import thunk.
bool DispatchImport(Ctx* ctx, uint32_t target);
bool InImportArea(uint32_t target);  // an import thunk: no recompiled function lives there
ImportFn QuickImport(uint32_t target);  // null: goes through DispatchImport
// True when the host implements dll!name (GetProcAddress: NULL for everything else, as on Windows).
bool HasImport(const char* dll, const char* name);
void RegisterImports(const ImportDef* defs, size_t count);

// Argument i (0-based) of an import call: [esp + 4 + 4*i].
inline uint32_t Arg(Ctx* c, int i) { return R32(c->esp + 4 + 4 * i); }
inline float ArgF(Ctx* c, int i) { return RF32(c->esp + 4 + 4 * i); }
inline double ArgD(Ctx* c, int i) { return RF64(c->esp + 4 + 4 * i); }
// Return from a stdcall import (callee pops `args` dwords) or a cdecl one (args = 0).
inline void Return(Ctx* c, uint32_t eax, int args = 0) {
    c->eax = eax;
    c->ret_target = Pop32(c);
    c->esp += 4 * args;
}
// x87 return value (st0) for CRT math functions.
inline void ReturnF(Ctx* c, double v) {
    c->st_top = (c->st_top - 1) & 7;
    c->st[c->st_top] = v;
    c->ret_target = Pop32(c);
}

// Each shim module registers its table from a static initializer.
struct ImportRegistrar {
    template <size_t N>
    explicit ImportRegistrar(const ImportDef (&defs)[N]) { RegisterImports(defs, N); }
};

// ---- suspension and exceptions (runtime.cpp) ----
uint32_t SuspendGuest(GuestThread* t);  // returns the previous suspend count; the thread is stopped when it returns
uint32_t ResumeGuest(GuestThread* t);
void WriteContext(const Ctx* c, uint32_t pc, uint32_t context);  // Win32 CONTEXT
void ReadContext(Ctx* c, uint32_t* pc, uint32_t context);
// RaiseException called by guest code (c: at the import's entry). Comes back only when a handler continues.
void RaiseGuest(Ctx* c, uint32_t code, uint32_t flags, uint32_t n, uint32_t args);
extern std::string g_exe_name, g_command_line;

// ---- PE loading (loader.cpp) ----
struct LoadedImage {
    uint32_t base, size, entry;
};
// Maps a PE32 image at `load_base` (0: its preferred base; otherwise base relocations are applied), resolving
// imports to thunks. Returns false when the file is unusable.
bool LoadImage(const char* path, LoadedImage* out, uint32_t load_base = 0);
// Guest layout: the exe at its preferred base, guest DLLs, then the arena (memory.cpp).
constexpr uint32_t kEngineBase = 0x00400000u;
constexpr uint32_t kModulesBase = 0x10000000u;
constexpr uint32_t kModulesEnd = 0x20000000u;
uint32_t FindExport(const LoadedImage& image, const char* name);
// Static TLS of the image (IMAGE_TLS_DIRECTORY, absolute addresses): every guest thread gets a copy of the template
// at TEB.ThreadLocalStoragePointer[0] (AttachThread; main.cpp for the main thread, attached before the load).
struct StaticTls {
    uint32_t start, end, index_addr, callbacks, zero_fill;
};
extern std::vector<StaticTls> g_static_tls;  // one per module with TLS; the position is the module's TLS index
void SetupStaticTls(GuestThread* t);          // every module's block for a thread
void AddStaticTls(const StaticTls& tls);      // a module loaded later: also for the threads that already run
void ForEachThread(void (*fn)(GuestThread*, void*), void* arg);  // thread.cpp

// Address range of the engine image (thunk following in the dispatcher).
extern uint32_t g_engine_lo, g_engine_hi;

void RunSelfTest();  // runtime.cpp (debug)
uint32_t ExtraDllExport(const char* dll, const char* name);
uint32_t ExtraDllImport(const char* dll, const char* name);  // loader: bind an import to a recompiled image's export  // kernel32.cpp: export of a recompiled extra image

// Directory with the game files (cwd for the engine's relative paths).
extern const char* g_game_dir;
extern const char* g_data_dir;  // Android: the app's external files folder; nullptr elsewhere

// ---- settings (config.cpp): mafia2re.ini, overridden by MAFIA2RE_<KEY> environment variables ----
std::string Setting(const char* key, const char* def);
int SettingInt(const char* key, int def);

// Android performance hints (perf_hint.cpp): frame budget and per-frame work for the system's CPU clocking.
void PerfHintStart(int fps_target);
void PerfHintAddThread(int tid);
void PerfHintFrame(int64_t work_ns);
std::string TakeIoStats();   // kernel32.cpp: file reads since the last call
extern std::atomic<uint64_t> g_io_total_bytes;  // kernel32.cpp: bytes read by the game, never reset
void VulkanDriverConfirm();  // vulkan_driver.cpp: the chosen Vulkan driver ran the game
void AutoplayFrame(double ms);  // autoplay.cpp: a presented frame's time, for bench steps
void DebugAfterDraw(void* dev);  // d3d9.cpp
extern std::atomic<uint64_t> g_trace_until_ns;
void TraceAdd(uint32_t va, bool lua = false);
std::string DebugLuaArgs();  // debug.cpp: arguments of the running Lua C function  // runtime.cpp: call tracing of recompiled functions (debug console `fn`)
void TraceClear();
void TraceWatch(uint32_t va, uint32_t addr);
void TraceLog(uint32_t va);
void DebugMouse(int x, int y, bool click);
uint32_t MapVirtualKeyHost(uint32_t code, uint32_t type);
std::string TraceDump(bool reset);  // kernel32.cpp (MAFIA2RE_DUMP_PATCHES)

}  // namespace native
