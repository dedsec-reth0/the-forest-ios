// Shared pieces of the Win32 emulation layer of the native host: kernel object handles, paths, last error.
#pragma once

#include <condition_variable>
#include <dispatch/dispatch.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "guest.h"

namespace native {

// ---- kernel objects ----
enum class KType { Event, Semaphore, Mutex, Thread, File, Find, Module };

// A thread blocked in WaitForSingleObject/WaitForMultipleObjects.
// A thread asleep in a wait. Who makes one of its objects free takes the object for it, under the lock, and wakes it with the
// result: the engine's job system signals tens of thousands of times a second, and threads that woke up only to look for
// themselves spent more time at the lock than at work.
struct KObject;
struct KWaiter {  // one a thread, never freed
    dispatch_semaphore_t sleep = dispatch_semaphore_create(0);
    KObject* objects[64];
    uint32_t count = 0, thread = 0, result = 0;
    bool all = false, alertable = false, waiting = false;
};
// Threads to wake once g_kernel_mutex is free again: declared before the lock.
struct KWake {
    ~KWake() { for (KWaiter* w : list) dispatch_semaphore_signal(w->sleep); }
    std::vector<KWaiter*> list;
};

struct KObject {
    explicit KObject(KType t) : type(t) {}
    virtual ~KObject() = default;
    // Waitable objects: signaled state and the side effect of a successful wait (auto-reset, count, ownership).
    virtual bool Signaled(uint32_t /*thread_id*/) { return false; }
    virtual void Acquire(uint32_t /*thread_id*/) {}
    // Hands this object to the threads waiting for it, as far as it goes; g_kernel_mutex is held.
    void Notify(KWake& wake);
    KType type;
    int refs = 1;
    std::vector<KWaiter*> waiters;  // under g_kernel_mutex, the first has waited longest
};

// All waitable state changes happen under this lock and Notify() the object (g_kernel_cv: thread resumption).
extern std::mutex g_kernel_mutex;
extern std::condition_variable g_kernel_cv;

uint32_t NewHandle(KObject* obj);
KObject* HandleObject(uint32_t handle);  // null for invalid handles
void CloseKernelHandle(uint32_t handle);

constexpr uint32_t kInvalidHandle = 0xffffffffu;
constexpr uint32_t kCurrentProcess = 0xffffffffu;
constexpr uint32_t kCurrentThread = 0xfffffffeu;

// ---- errors ----
void SetLastError(uint32_t code);
uint32_t GetLastError();

// ---- paths ----
// Windows path (relative to the guest current directory, or absolute with a drive) -> host path. Components are
// matched case-insensitively against existing files, as on Windows.
std::string HostPath(const char* win_path);
void ProvideFonts();  // ui.cpp
// The guest current directory, "C:\Game" style; the game directory is C:\Game.
std::string GuestCurrentDir();
void SetGuestCurrentDir(const std::string& dir);
extern const char* const kGuestGameDir;  // "C:\\Game"

// ---- fibers (thread.cpp) ----
uint32_t FiberConvertThread(uint32_t param);
uint32_t FiberCreate(uint32_t stack_size, uint32_t start, uint32_t param);
void FiberSwitch(uint32_t handle);
void FiberDelete(uint32_t handle);
void FiberConvertToThread();
uint32_t TebTlsSlot(int index);

// ---- UTF-16 strings (kernel32.cpp) ----
extern thread_local Ctx* tl_ctx;  // runtime.cpp
uint32_t MonoExport(const char* name);  // kernel32.cpp
// jit_aot.cpp: Mono's methods as C.
bool JitLookup(uint32_t va, RecompFn* fn);
RecompFn JitBind(Ctx* c, uint32_t va);
void HitchStart();  // hitch.cpp
void HitchReport(double ms);
RecompFn TextureQuality(RecompFn theirs);  // runtime.cpp
RecompFn TextureLimit(RecompFn theirs);
RecompFn ListSearch(const std::string& name, RecompFn theirs);
RecompFn EventSearch(const std::string& name, RecompFn theirs);  // events.inc
RecompFn Seldom(const std::string& name, RecompFn theirs);
RecompFn LauncherGraphics(const std::string& name, RecompFn theirs);
void JitSave(Ctx* c);
std::string JitStats();
bool FixedPriority(pthread_t t, int priority);  // kernel32.cpp
void LogGuestStack(Ctx* c, bool name_managed = false);  // win32_unity.cpp
std::string WideToUtf8(uint32_t a, int32_t n = -1);  // guest UTF-16 (n units, or up to the terminator) -> UTF-8
uint32_t PutWideString(uint32_t buf, uint32_t cap, const std::string& s);  // UTF-8 -> guest buffer of cap units
void BeginThreadEx(Ctx* c);
void SignalEventHandle(uint32_t handle);  // SetEvent from host threads
extern const char* const kGuestExeDir;  // "C:\\Game\\pc"
// ---- loaded modules ----
extern LoadedImage g_engine;

}  // namespace native
