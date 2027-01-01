// KERNEL32 for the native host: the subset mafia2.exe imports.
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

#include <pthread.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef __APPLE__
#include <TargetConditionals.h>
#include <pthread.h>
#include <pthread/qos.h>
#endif
#include "win.h"

namespace native {
// Out of the quality-of-service classes: a class's thread that works without a break sinks in priority, and an iPhone
// then moves it to its slow cores (seen in the log of 0.12: a minute into the game, 1.5 of 5 GHz were on the fast ones).
bool FixedPriority(pthread_t t, int priority) {
    static const bool off = getenv("FOREST_QOS_ONLY") != nullptr;
    sched_param p = {};
    p.sched_priority = priority;
    const int r = off ? -1 : pthread_setschedparam(t, SCHED_RR, &p);
    Log("thread: fixed priority %d: %s", priority, r == 0 ? "ok" : off ? "off" : strerror(r));
    return r == 0;
}
void (*g_main_idle)() = nullptr;  // graphics.cpp: what the system wants from the main thread while the player waits
#if defined(__APPLE__) && TARGET_OS_IPHONE
bool AppleAppInactive();      // apple_bridge.cpp: presents are held (the app is not on screen)
void ApplePumpMainRunLoop();  // apple_bridge.cpp: one short turn of the main run loop
#endif
std::string ArenaUsage();

std::mutex g_kernel_mutex;
std::condition_variable g_kernel_cv;
LoadedImage g_engine;
std::string g_exe_name = "TheForest32.exe";  // main.cpp
const char* const kGuestGameDir = "C:\\Game";
const char* const kGuestExeDir = "C:\\Game";  // the exe finds its install root one level up (sds is root\\pc\\sds, edit is root\\edit)

namespace {

// ---- handles ----
// handle = 0x100 + 4 * index. Lookups (every wait and signal) read the table without a lock; slots are assigned
// and cleared under g_handles_mutex.
constexpr uint32_t kMaxHandles = 1u << 16;
std::mutex g_handles_mutex;
std::atomic<KObject*> g_handles[kMaxHandles];
uint32_t g_handles_used = 0;  // slots below this have been handed out at least once

thread_local uint32_t tl_last_error = 0;

}  // namespace

uint32_t NewHandle(KObject* obj) {
    std::lock_guard<std::mutex> lock(g_handles_mutex);
    uint32_t i = 0;
    while (i < g_handles_used && g_handles[i].load(std::memory_order_relaxed)) ++i;
    if (i == kMaxHandles) Fatal("out of kernel handles");
    if (i == g_handles_used) ++g_handles_used;
    g_handles[i].store(obj, std::memory_order_release);
    return 0x100 + 4 * i;
}

KObject* HandleObject(uint32_t handle) {
    if (handle < 0x100 || (handle & 3)) return nullptr;
    uint32_t i = (handle - 0x100) / 4;
    return i < kMaxHandles ? g_handles[i].load(std::memory_order_acquire) : nullptr;
}

bool IsStdHandle(uint32_t h) { return h == 3 || h == 7 || h == 11; }  // below every kernel handle
void CloseKernelHandle(uint32_t handle) {
    KObject* obj = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_handles_mutex);
        if (handle < 0x100 || (handle & 3)) return;
        uint32_t i = (handle - 0x100) / 4;
        if (i >= kMaxHandles) return;
        obj = g_handles[i].exchange(nullptr);
    }
    if (obj && --obj->refs == 0 && obj->type != KType::Thread) delete obj;
}

void SetLastError(uint32_t code) { tl_last_error = code; }
uint32_t GetLastError() { return tl_last_error; }

// ---- paths ----
namespace {

std::mutex g_cwd_mutex;
std::string g_cwd = kGuestExeDir;  // the GOG shortcut starts the game in its bin folder

std::string HostRootFor(char drive) {
    // C:\Game is the game directory; everything else on C: lives under native_c (saves, settings): in the app's
    // data folder on Android (the game folder may be shared storage), next to the game folder elsewhere.
    (void)drive;
    return g_data_dir ? std::string(g_data_dir) + "/native_c" : std::string(g_game_dir) + "/../native_c";
}

// Finds `name` in `dir` ignoring case; returns the real name or `name` itself when nothing matches.
std::string MatchCase(const std::string& dir, const std::string& name) {
    struct stat st;
    if (stat((dir + "/" + name).c_str(), &st) == 0) return name;
    DIR* d = opendir(dir.c_str());
    if (!d) return name;
    std::string found = name;
    while (dirent* e = readdir(d)) {
        if (strcasecmp(e->d_name, name.c_str()) == 0) {
            found = e->d_name;
            break;
        }
    }
    closedir(d);
    return found;
}

std::string Normalize(const std::string& path) {
    // Absolute Windows path with "." and ".." resolved, backslashes.
    std::vector<std::string> parts;
    std::string drive = path.substr(0, 2);
    size_t i = 2;
    while (i <= path.size()) {
        size_t j = path.find_first_of("\\/", i);
        if (j == std::string::npos) j = path.size();
        std::string p = path.substr(i, j - i);
        if (p == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!p.empty() && p != ".") {
            parts.push_back(p);
        }
        i = j + 1;
    }
    std::string r = drive;
    for (auto& p : parts) r += "\\" + p;
    if (parts.empty()) r += "\\";
    return r;
}

}  // namespace

std::string GuestCurrentDir() {
    std::lock_guard<std::mutex> lock(g_cwd_mutex);
    return g_cwd;
}

void SetGuestCurrentDir(const std::string& dir) {
    std::lock_guard<std::mutex> lock(g_cwd_mutex);
    g_cwd = dir;
}

std::string FullGuestPath(const char* win_path) {
    std::string p(win_path);
    if (p.size() >= 2 && p[1] == ':') return Normalize(p);
    if (!p.empty() && (p[0] == '\\' || p[0] == '/')) return Normalize(GuestCurrentDir().substr(0, 2) + p);
    return Normalize(GuestCurrentDir() + "\\" + p);
}

std::string HostPath(const char* win_path) {
    std::string full = FullGuestPath(win_path);
    std::string rest;
    std::string host;
    std::string game = kGuestGameDir;
    if (strncasecmp(full.c_str(), game.c_str(), game.size()) == 0 &&
        (full.size() == game.size() || full[game.size()] == '\\')) {
        host = g_game_dir;
        rest = full.substr(game.size());
    } else {
        host = HostRootFor(full[0]);
        rest = full.substr(2);
    }
    size_t i = 0;
    while (i < rest.size()) {
        if (rest[i] == '\\') {
            ++i;
            continue;
        }
        size_t j = rest.find('\\', i);
        if (j == std::string::npos) j = rest.size();
        host += "/" + MatchCase(host, rest.substr(i, j - i));
        i = j;
    }
    return host;
}

// Read statistics for the perf line: the engine streams music and speech from the archives with synchronous reads
// on its I/O thread, so slow storage (shared storage goes through FUSE) shows up as audio dropouts.
struct IoStats {
    std::atomic<uint64_t> reads{0}, bytes{0}, slow{0}, max_us{0};
} g_io;

// "N reads, M MiB, S over 50 ms, longest X ms" since the last call.
std::atomic<uint64_t> g_io_total_bytes{0};  // never reset: the hitch report takes differences

std::string TakeIoStats() {
    char line[128];
    snprintf(line, sizeof(line), "%llu reads, %llu MiB, %llu over 50 ms, longest %.1f ms",
             (unsigned long long)g_io.reads.exchange(0), (unsigned long long)(g_io.bytes.exchange(0) >> 20),
             (unsigned long long)g_io.slow.exchange(0), double(g_io.max_us.exchange(0)) / 1000.0);
    return line;
}

namespace {

// ---- waitable objects ----
struct Event : KObject {
    Event(bool manual, bool state) : KObject(KType::Event), manual(manual), state(state) {}
    bool Signaled(uint32_t) override { return state; }
    void Acquire(uint32_t) override {
        if (!manual) state = false;
    }
    bool manual, state;
};

struct Semaphore : KObject {
    Semaphore(int32_t count, int32_t max) : KObject(KType::Semaphore), count(count), max(max) {}
    bool Signaled(uint32_t) override { return count > 0; }
    void Acquire(uint32_t) override { --count; }
    int32_t count, max;
};

struct Mutex : KObject {
    Mutex() : KObject(KType::Mutex) {}
    bool Signaled(uint32_t tid) override { return owner == 0 || owner == tid; }
    void Acquire(uint32_t tid) override {
        owner = tid;
        ++recursion;
    }
    uint32_t owner = 0;
    int recursion = 0;
};

struct Thread : KObject {
    Thread() : KObject(KType::Thread) {}
    bool Signaled(uint32_t) override { return done; }
    bool done = false;
    bool suspended = false;
    uint32_t exit_code = 259;  // STILL_ACTIVE
    uint32_t id = 0;
    int host_tid = 0;
    GuestThread* guest = nullptr;
#ifdef __APPLE__
    pthread_t host_thread = nullptr;  // for SetThreadPriority (Darwin has no per-thread nice)
#endif
};

uint32_t CurrentTid() { return CurrentThread()->id; }

// g_kernel_mutex for the busy handlers: held for some ten instructions at a time, so a short spin saves the way through the kernel.
struct KernelLock {
    KernelLock() {
        for (int i = 0; i < 64; ++i) {
            if (g_kernel_mutex.try_lock()) return;
#if defined(__aarch64__)
            __asm__ volatile("isb");
#endif
        }
        g_kernel_mutex.lock();
    }
    ~KernelLock() { g_kernel_mutex.unlock(); }
};
constexpr uint32_t kWaitTimeout = 0x102, kWaitIoCompletion = 0xc0;
struct Apcs {  // of one thread (QueueUserAPC); g_kernel_mutex
    std::vector<std::pair<uint32_t, uint32_t>> list;  // (fn, data)
    KWaiter* waiter = nullptr;  // the thread's
};
std::map<uint32_t, Apcs> g_apcs;  // guest thread id ->

// FOREST_TRACE_WAKES=1: how often each thread went to sleep, every 10 s: a wake costs a phone energy even when it finds no work.
struct WakeCount { uint32_t tid = 0; char name[16] = {}; std::atomic<uint32_t> waits{0}, sleeps{0}, ms{0}; };
WakeCount* Wakes() {
    static const bool on = getenv("FOREST_TRACE_WAKES") != nullptr;
    if (!on) return nullptr;
    static std::mutex m;
    static std::vector<WakeCount*> all;
    static auto last = std::chrono::steady_clock::now();
    thread_local WakeCount* mine = nullptr;
    std::lock_guard<std::mutex> lock(m);
    if (!mine) {
        all.push_back(mine = new WakeCount);
        mine->tid = CurrentTid();
        pthread_getname_np(pthread_self(), mine->name, sizeof mine->name);
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(10)) return mine;
    const double s = std::chrono::duration<double>(now - last).count();
    last = now;
    std::string out;
    for (WakeCount* w : all) {
        const uint32_t waits = w->waits.exchange(0), sleeps = w->sleeps.exchange(0), ms = w->ms.exchange(0);
        char b[96];
        snprintf(b, sizeof b, " %s/%u %.0f+%.0f(%.1f ms)", w->name[0] ? w->name : "main", w->tid, waits / s, sleeps / s, sleeps ? double(ms) / sleeps : 0.0);
        if (waits + sleeps > s) out += b;
    }
    Log("wakes a second (waits + sleeps):%s", out.c_str());
    return mine;
}

// Takes what the thread waits for, if it is there: the result of the wait, or kWaitTimeout. g_kernel_mutex is held.
uint32_t TryWait(KWaiter& w) {
    if (w.alertable) if (auto a = g_apcs.find(w.thread); a != g_apcs.end() && !a->second.list.empty()) return kWaitIoCompletion;
    if (w.all) {
        for (uint32_t i = 0; i < w.count; ++i) if (!w.objects[i] || !w.objects[i]->Signaled(w.thread)) return kWaitTimeout;
        for (uint32_t i = 0; i < w.count; ++i) w.objects[i]->Acquire(w.thread);
        return w.count ? 0 : kWaitTimeout;
    }
    for (uint32_t i = 0; i < w.count; ++i) {
        if (!w.objects[i] || !w.objects[i]->Signaled(w.thread)) continue;
        w.objects[i]->Acquire(w.thread);
        return i;
    }
    return kWaitTimeout;
}
void EndWait(KWaiter& w) {  // off its objects' lists
    w.waiting = false;
    for (uint32_t i = 0; i < w.count; ++i) if (w.objects[i]) std::erase(w.objects[i]->waiters, &w);
}
bool HandOver(KWaiter& w, KWake& wake) {
    const uint32_t r = TryWait(w);
    if (r == kWaitTimeout) return false;
    w.result = r;
    EndWait(w);
    wake.list.push_back(&w);
    return true;
}
// Waits for the objects (null ones never come), at most ms milliseconds (0xffffffff: for ever).
uint32_t WaitObjects(KObject* const* objects, uint32_t n, bool all, uint32_t ms, bool alertable) {
    thread_local KWaiter* self = new KWaiter;
    KWaiter& w = *self;
    {
        KernelLock lock;
        w.count = n; w.thread = CurrentTid(); w.all = all; w.alertable = alertable;
        for (uint32_t i = 0; i < n; ++i) w.objects[i] = objects[i];
        if (const uint32_t r = TryWait(w); r != kWaitTimeout || ms == 0) return r;
        for (uint32_t i = 0; i < n; ++i) if (objects[i]) objects[i]->waiters.push_back(&w);
        if (alertable) g_apcs[w.thread].waiter = &w;
        w.waiting = true;
    }
    if (WakeCount* n = Wakes()) ++n->waits;
    const dispatch_time_t end = ms == 0xffffffffu ? DISPATCH_TIME_FOREVER : dispatch_time(DISPATCH_TIME_NOW, int64_t(ms) * 1000000);
#if defined(__APPLE__) && TARGET_OS_IPHONE
    // iOS: the game's main thread is the app's main thread, and UIKit only reaches the app through it. While the app
    // is not active the render thread is held (d3d9.cpp GuardedPresent), so a main-thread wait for it would never end
    // and iOS would never get to say the app is back (killed after 10 s: 0x8BADF00D). Such a wait turns the run
    // loop between short slices.
    if (pthread_main_np()) {
        const auto start = std::chrono::steady_clock::now();
        while (AppleAppInactive() && (ms == 0xffffffffu || std::chrono::steady_clock::now() - start < std::chrono::milliseconds(ms))) {
            if (!dispatch_semaphore_wait(w.sleep, dispatch_time(DISPATCH_TIME_NOW, 20000000))) return w.result;
            ApplePumpMainRunLoop();
        }
    }
#endif
    if (!dispatch_semaphore_wait(w.sleep, end)) return w.result;
    {
        KernelLock lock;
        if (w.waiting) { EndWait(w); return kWaitTimeout; }
    }
    dispatch_semaphore_wait(w.sleep, DISPATCH_TIME_FOREVER);  // it came in the last moment
    return w.result;
}

// ---- files ----
struct File : KObject {
    File() : KObject(KType::File) {}
    ~File() override {
        static const bool trace = getenv("MAFIA2RE_TRACE_FILES") != nullptr;
        if (trace && fd >= 0) Log("CloseFile fd %d %s", fd, win_path.c_str());
        if (fd >= 0) close(fd);
    }
    int fd = -1;
    std::string win_path;  // the full Windows path it was opened with (GetFinalPathNameByHandle)
};

struct Find : KObject {
    Find() : KObject(KType::Find) {}
    std::string dir, pattern;
    std::vector<std::string> names;
    size_t next = 0;
};

constexpr uint32_t ERROR_NOT_SUPPORTED = 50, ERROR_ENVVAR_NOT_FOUND = 203, ERROR_RESOURCE_TYPE_NOT_FOUND = 1813;
constexpr uint32_t ERROR_FILE_NOT_FOUND = 2, ERROR_PATH_NOT_FOUND = 3, ERROR_ACCESS_DENIED = 5,
                   ERROR_INVALID_HANDLE = 6, ERROR_NO_MORE_FILES = 18, ERROR_ALREADY_EXISTS = 183,
                   ERROR_FILE_EXISTS = 80;

uint32_t ErrnoToWin(int e) {
    switch (e) {
        case ENOENT: return ERROR_FILE_NOT_FOUND;
        case ENOTDIR: return ERROR_PATH_NOT_FOUND;
        case EACCES: case EPERM: return ERROR_ACCESS_DENIED;
        case EEXIST: return ERROR_ALREADY_EXISTS;
        default: return 31;  // ERROR_GEN_FAILURE
    }
}

// 100 ns intervals since 1601-01-01.
uint64_t ToFileTime(const struct timespec& ts) {
    return (uint64_t(ts.tv_sec) + 11644473600ull) * 10000000ull + uint64_t(ts.tv_nsec) / 100;
}

uint32_t Attributes(const struct stat& st) {
    uint32_t a = S_ISDIR(st.st_mode) ? 0x10 : 0x80;  // DIRECTORY : NORMAL
    if (!(st.st_mode & S_IWUSR)) a |= 0x01;           // READONLY
    return a;
}

void FillFindData(uint32_t out, const std::string& dir, const std::string& name) {
    memset(Ptr<void>(out), 0, 320);
    struct stat st;
    if (stat((dir + "/" + name).c_str(), &st) == 0) {
        W32(out, Attributes(st));
        uint64_t ft = ToFileTime(st.st_mtim);
        W64(out + 4, ft);
        W64(out + 12, ft);
        W64(out + 20, ft);
        W32(out + 28, uint32_t(uint64_t(st.st_size) >> 32));
        W32(out + 32, uint32_t(st.st_size));
    }
    strncpy(Str(out + 44), name.c_str(), 259);
}

bool FindNextMatch(Find* f, uint32_t out) {
    while (f->next < f->names.size()) {
        const std::string& n = f->names[f->next++];
        if (fnmatch(f->pattern.c_str(), n.c_str(), FNM_CASEFOLD) == 0) {
            FillFindData(out, f->dir, n);
            return true;
        }
    }
    return false;
}

// ---- modules ----
std::mutex g_modules_mutex;
std::vector<std::string> g_module_names;  // fake module handle = 0x0e000000 + 0x10000 * index
constexpr uint32_t kModuleBase = 0x0e000000u;
constexpr uint32_t kExeBase = 0x00400000u;

std::string LowerName(const char* s) {
    std::string r(s);
    for (char& ch : r) ch = char(tolower((unsigned char)ch));
    size_t slash = r.find_last_of("\\/");
    if (slash != std::string::npos) r = r.substr(slash + 1);
    if (r.find('.') == std::string::npos) r += ".dll";
    return r;
}

uint32_t ModuleHandle(const std::string& name) {
    if (strcasecmp(name.c_str(), g_exe_name.c_str()) == 0) return g_engine.base;
    std::lock_guard<std::mutex> lock(g_modules_mutex);
    for (size_t i = 0; i < g_module_names.size(); ++i) {
        if (g_module_names[i] == name) return kModuleBase + 0x10000 * uint32_t(i);
    }
    g_module_names.push_back(name);
    return kModuleBase + 0x10000 * uint32_t(g_module_names.size() - 1);
}

// Libraries the host provides (LoadLibrary succeeds for these only).
bool KnownLibrary(const std::string& name) {
    static const char* known[] = {"kernel32.dll", "user32.dll", "advapi32.dll", "msvcr90.dll", "d3d9.dll",
                                  "d3dx9_27.dll", "dsound.dll", "dinput8.dll", "winmm.dll", "ws2_32.dll",
                                  "wsock32.dll", "shell32.dll", "ole32.dll", "gdi32.dll", "imm32.dll", "usp10.dll",
                                  "version.dll", "psapi.dll", "dbghelp.dll", "oleaut32.dll", "bcrypt.dll", "ntdll.dll",
                                  "csteamworks.dll", "ovrplugin.dll", "msacm32.dll"};
    for (const char* k : known)
        if (name == k) return true;
    return false;
}

auto g_start = std::chrono::steady_clock::now();

uint64_t NowFileTime() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ToFileTime(ts);
}

void WriteSystemTime(uint32_t out, const struct tm& t, int ms) {
    W16(out + 0, uint16_t(t.tm_year + 1900));
    W16(out + 2, uint16_t(t.tm_mon + 1));
    W16(out + 4, uint16_t(t.tm_wday));
    W16(out + 6, uint16_t(t.tm_mday));
    W16(out + 8, uint16_t(t.tm_hour));
    W16(out + 10, uint16_t(t.tm_min));
    W16(out + 12, uint16_t(t.tm_sec));
    W16(out + 14, uint16_t(ms));
}

// ---- critical sections: host recursive mutexes keyed by the guest CRITICAL_SECTION address ----
std::mutex g_cs_mutex;
std::unordered_map<uint32_t, std::recursive_mutex*> g_cs;

// Fast path: a slot number (1-based) in the guest struct's LockSemaphore field (+0x10, a handle only Windows itself
// uses), checked against the slot's address, so a struct that was cleared or moved just takes the slow path again.
// The per-thread unordered_map this replaces took ~2% of the game's main thread (thousands of calls a frame).
struct CsSlot {
    uint32_t va;
    std::recursive_mutex* m;
};
constexpr uint32_t kCsSlots = 1u << 16;
CsSlot g_cs_slots[kCsSlots];
uint32_t g_cs_used = 0;  // under g_cs_mutex

std::recursive_mutex* CriticalSectionSlow(uint32_t cs) {
    std::lock_guard<std::mutex> lock(g_cs_mutex);
    auto& m = g_cs[cs];
    if (!m) m = new std::recursive_mutex();
    if (cs & 3) return m;  // some structs are not 4-byte aligned: arm64 atomics fault on those (SIGBUS); no slot
    uint32_t* field = Ptr<uint32_t>(cs + 16);
    const uint32_t have = __atomic_load_n(field, __ATOMIC_RELAXED);
    if (!(have && have <= g_cs_used && g_cs_slots[have - 1].va == cs) && g_cs_used < kCsSlots) {
        g_cs_slots[g_cs_used] = {cs, m};
        __atomic_store_n(field, ++g_cs_used, __ATOMIC_RELEASE);  // the slot is written before its number is seen
    }
    return m;
}

std::recursive_mutex* CriticalSection(uint32_t cs) {
    if (__builtin_expect(cs & 3, 0)) return CriticalSectionSlow(cs);
    const uint32_t slot = __atomic_load_n(Ptr<uint32_t>(cs + 16), __ATOMIC_ACQUIRE);
    if (__builtin_expect(slot - 1 < kCsSlots, 1) && g_cs_slots[slot - 1].va == cs) return g_cs_slots[slot - 1].m;
    return CriticalSectionSlow(cs);
}

}  // namespace
bool TryCriticalSection(uint32_t cs) { return CriticalSection(cs)->try_lock(); }
void EnterCriticalSection(uint32_t cs) { CriticalSection(cs)->lock(); }
namespace {

// ---- TLS ----
std::mutex g_tls_mutex;
bool g_tls_used[64];

#define K(name) void k_##name(Ctx* c)

// ---------------- handlers ----------------
K(GetCurrentProcessId) { Return(c, 0x1000); }
K(GetCurrentThreadId) { Return(c, CurrentTid()); }
K(GetCurrentProcess) { Return(c, kCurrentProcess); }
K(GetCurrentThread) { Return(c, kCurrentThread); }
double TimeScale() {
    static const double s = SettingInt("time_scale", 1) > 1 ? double(SettingInt("time_scale", 1)) : 1.0;  // debugging: game time runs faster
    return s;
}
K(GetTickCount) {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_start);
    Return(c, uint32_t(double(ms.count()) * TimeScale()));
}
K(QueryPerformanceCounter) {
#ifdef __aarch64__
    // The ARM generic timer, read from user space: clock_gettime took 3-4% of the game's busiest threads.
    {
        static const uint64_t base = [] { uint64_t v; asm volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }();
        static const double to_100ns = [] { uint64_t f; asm volatile("mrs %0, cntfrq_el0" : "=r"(f)); return 1e7 / double(f); }();
        uint64_t now;
        asm volatile("mrs %0, cntvct_el0" : "=r"(now));
        W64(Arg(c, 0), uint64_t(double(now - base) * to_100ns * TimeScale()));
        Return(c, 1, 1);
        return;
    }
#endif
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_start);
    W64(Arg(c, 0), uint64_t(double(ns.count()) * TimeScale() / 100.0));
    Return(c, 1, 1);
}
K(QueryPerformanceFrequency) {
    W64(Arg(c, 0), 10000000ull);
    Return(c, 1, 1);
}
K(GetSystemTimeAsFileTime) {
    W64(Arg(c, 0), NowFileTime());
    Return(c, 0, 1);
}
K(GetLocalTime) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    struct tm t;
    localtime_r(&tv.tv_sec, &t);
    WriteSystemTime(Arg(c, 0), t, int(tv.tv_usec / 1000));
    Return(c, 0, 1);
}
K(GetTimeZoneInformation) {
    // Today's difference from Greenwich as a fixed one, no changes over the year: the menu shows when a game was saved.
    const time_t now = time(nullptr);
    struct tm t {};
    localtime_r(&now, &t);
    memset(Ptr<void>(Arg(c, 0)), 0, 172);
    W32(Arg(c, 0), uint32_t(int32_t(-t.tm_gmtoff / 60)));
    Return(c, 0, 1);  // TIME_ZONE_ID_UNKNOWN
}
// Interlocked* on a guest address: x86 allows unaligned operands, ARM atomics fault on them (SIGBUS), so those go
// through the runtime's address-hashed spinlocks (the same ones the generated code uses for misaligned `lock` ops).
extern "C" uint8_t RecompMisalignedLocks[256];
static uint32_t GuestAtomic(uint32_t a, int op, uint32_t v, uint32_t cmp = 0) {  // op: 0 add (returns old), 1 xchg, 2 cmpxchg
    uint32_t* p = Ptr<uint32_t>(a);
    if ((a & 3) == 0) {
        switch (op) {
            case 0: return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
            case 1: return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
            default: { uint32_t e = cmp; __atomic_compare_exchange_n(p, &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return e; }
        }
    }
    uint8_t* l = &RecompMisalignedLocks[(a >> 3) & 255u];
    while (__atomic_test_and_set(l, __ATOMIC_ACQUIRE)) {}
    uint32_t old;
    memcpy(&old, p, 4);
    uint32_t nv = op == 0 ? old + v : op == 1 ? v : (old == cmp ? v : old);
    memcpy(p, &nv, 4);
    __atomic_clear(l, __ATOMIC_RELEASE);
    return old;
}
K(InterlockedCompareExchange) { Return(c, GuestAtomic(Arg(c, 0), 2, Arg(c, 1), Arg(c, 2)), 3); }
K(InterlockedExchange) { Return(c, GuestAtomic(Arg(c, 0), 1, Arg(c, 1)), 2); }
K(InterlockedDecrement) { Return(c, GuestAtomic(Arg(c, 0), 0, 0xffffffffu) - 1, 1); }

std::vector<std::pair<uint32_t, uint32_t>> g_exec_regions;  // VirtualAlloc'd with execute rights (Detours trampolines)
K(VirtualAlloc) {
    uint32_t addr = Arg(c, 0), size = Arg(c, 1);
    if (addr) {  // MEM_COMMIT inside a region that is already allocated (reserve-then-commit pools): same pages, same address
        uint32_t s, e;
        if (GuestRegionInfo(addr, &s, &e) == 1 && uint64_t(addr) + size <= e) {
            Return(c, addr & ~0xfffu, 4);
            return;
        }
    }
    uint32_t r = PageAlloc(size, addr);
    if (size >= (64u << 10)) Log("VirtualAlloc(%08x, %x KiB, type %x) -> %08x", addr, size >> 10, Arg(c, 2), r);
    if (r && (Arg(c, 3) & 0xf0)) {
        g_exec_regions.push_back({r, size});
        Log("VirtualAlloc(%08x, %x, prot %x) -> %08x  (executable)", addr, size, Arg(c, 3), r);
    }
    if (!r) {
        SetLastError(8);  // ERROR_NOT_ENOUGH_MEMORY
        Log("VirtualAlloc(%08x, %x, type %x) FAILED (arena %s)", addr, size, Arg(c, 2), ArenaUsage().c_str());
    }
    Return(c, r, 4);
}
K(VirtualFree) {
    if ((Arg(c, 2) & 0x4000) && Arg(c, 1)) memset(Ptr<void>(Arg(c, 0)), 0, Arg(c, 1));  // MEM_DECOMMIT: committing again gives zeroed pages
    if (Arg(c, 2) & 0x8000) PageFree(Arg(c, 0));  // MEM_RELEASE
    Return(c, 1, 3);
}
K(GetProcessHeap) { Return(c, 0x00ee0000u); }
K(HeapFree) {
    native::HeapFree(Arg(c, 2));
    Return(c, 1, 3);
}
K(GlobalMemoryStatus) {
    uint32_t m = Arg(c, 0);
    W32(m + 0, 32);
    W32(m + 4, 30);
    W32(m + 8, 0x7fffffffu);   // total physical
    W32(m + 12, 0x60000000u);  // available physical
    W32(m + 16, 0x7fffffffu);
    W32(m + 20, 0x60000000u);
    W32(m + 24, 0x7ffe0000u);  // total virtual
    W32(m + 28, 0x60000000u);
    Return(c, 0, 1);
}

K(GetModuleHandleA) {
    uint32_t name = Arg(c, 0);
    Return(c, name ? ModuleHandle(LowerName(Str(name))) : kExeBase, 1);
}
// Guest DLLs: PE images from the game folder, loaded into 0x10000000..kModulesEnd (guest.h).
struct ExtraDll {
    std::string name, guest_path;
    LoadedImage img;
};
std::recursive_mutex g_extra_mutex;
std::vector<ExtraDll*> g_extra;
uint32_t g_next_module = kModulesBase;
ExtraDll* ExtraByName(const std::string& n) {
    std::lock_guard<std::recursive_mutex> lock(g_extra_mutex);
    for (ExtraDll* e : g_extra) if (n == e->name) return e;
    return nullptr;
}
ExtraDll* ExtraByModule(uint32_t m) {
    std::lock_guard<std::recursive_mutex> lock(g_extra_mutex);
    for (ExtraDll* e : g_extra) if (e->img.base == m) return e;
    return nullptr;
}
const LoadedImage* ExtraImageAt(uint32_t addr) {
    std::lock_guard<std::recursive_mutex> lock(g_extra_mutex);
    for (ExtraDll* e : g_extra) if (addr >= e->img.base && addr < e->img.base + e->img.size) return &e->img;
    return nullptr;
}
std::string ModulePath(uint32_t module) {
    if (ExtraDll* e = module ? ExtraByModule(module) : nullptr) return e->guest_path;
    return std::string(kGuestExeDir) + "\\" + g_exe_name;
}
// Loads (once) a DLL given by a Windows path or bare name; 0 when the game folder has no such file.
uint32_t LoadExtraDll(const std::string& path) {
    const std::string name = LowerName(path.c_str());
    std::lock_guard<std::recursive_mutex> lock(g_extra_mutex);
    if (ExtraDll* e = ExtraByName(name)) return e->img.base;
    if (name == "csteamworks.dll" || name == "ovrplugin.dll") return 0;  // the host answers for Steam (win32_player.cpp); no Oculus headset
    std::string guest = path;
    if (guest.find_last_of('.') == std::string::npos || guest.find_last_of('.') < guest.find_last_of("\\/") + 1) guest += ".dll";
    struct stat st;
    if (stat(HostPath(guest.c_str()).c_str(), &st) != 0) {
        if (guest.find_first_of("\\/") != std::string::npos) return 0;
        const std::string bare = guest;
        guest = std::string(kGuestExeDir) + "\\" + bare;
        if (stat(HostPath(guest.c_str()).c_str(), &st) != 0) {
            guest = std::string(kGuestExeDir) + "\\TheForest32_Data\\Plugins\\" + bare;  // Unity adds it with SetDllDirectory
            if (stat(HostPath(guest.c_str()).c_str(), &st) != 0) return 0;
        }
    }
    auto* e = new ExtraDll{name, FullGuestPath(guest.c_str()), {}};
    // The FMOD libraries are compiled for these addresses (tools/regen.sh).
    const uint32_t fixed = name == "fmod.dll" ? 0x10240000u : name == "fmodstudio.dll" ? 0x103e0000u : 0;
    if (fixed && g_next_module > fixed) Fatal("the place of an FMOD library is taken");
    if (fixed) g_next_module = fixed;
    if (!LoadImage(HostPath(guest.c_str()).c_str(), &e->img, g_next_module)) { delete e; return 0; }
    g_next_module = (e->img.base + e->img.size + 0xffff) & ~0xffffu;
    if (g_next_module > kModulesEnd) Fatal("no room left for guest DLLs");
    g_extra.push_back(e);
    Log("%s loaded at %08x, entry %08x", e->name.c_str(), e->img.base, e->img.entry);
    if (name == "fmod.dll") {
        // FMOD's automatic choice of an output, void(FMOD_OUTPUTTYPE*), would take DirectSound: WinMM (7) instead, which audio.cpp provides.
        static const uint8_t was[] = {0x55, 0x8b, 0xec}, call[] = {0x8d, 0x45, 0x08, 0x50, 0xe8};
        static const uint8_t now[] = {0x8b, 0x44, 0x24, 0x04, 0xc7, 0x00, 7, 0, 0, 0, 0x31, 0xc0, 0xc3};  // mov eax, [esp+4]; mov [eax], 7; xor eax, eax; ret
        uint8_t* f = Ptr<uint8_t>(e->img.base + 0x9d8b0);
        if (!memcmp(f, was, sizeof was) && !memcmp(Ptr<uint8_t>(e->img.base + 0xd3bba), call, sizeof call)) memcpy(f, now, sizeof now);
        else Log("sound: another fmod.dll than the known one, there may be no sound");
    }
    if (e->img.entry && !GuestCall(e->img.entry, {e->img.base, 1, 0})) Log("%s: DllMain failed", e->name.c_str());
    return e->img.base;
}
// DllMain(DLL_THREAD_ATTACH / DLL_THREAD_DETACH) of every guest DLL on the calling thread.
void NotifyThread(uint32_t reason) {
    std::vector<ExtraDll*> list;
    { std::lock_guard<std::recursive_mutex> lock(g_extra_mutex); list = g_extra; }
    for (ExtraDll* e : list) if (e->img.entry) GuestCall(e->img.entry, {e->img.base, reason, 0});
}
// Export of an extra image (loading it first); 0 when missing.
uint32_t ExtraDllExportImpl(const char* dll, const char* name) {
    return LoadExtraDll(dll) ? FindExport(ExtraByName(LowerName(dll))->img, name) : 0;
}
K(LoadLibraryA) {
    std::string n = LowerName(Str(Arg(c, 0)));
    if (uint32_t m = LoadExtraDll(Str(Arg(c, 0)))) {
        Return(c, m, 1);
        return;
    }
    if (!KnownLibrary(n)) {
        Log("LoadLibraryA(%s): not provided", Str(Arg(c, 0)));
        SetLastError(126);  // ERROR_MOD_NOT_FOUND
        Return(c, 0, 1);
        return;
    }
    Return(c, ModuleHandle(n), 1);
}
K(FreeLibrary) { Return(c, 1, 1); }
// The game sets the number of sounds before it starts FMOD: the moment for a longer buffer, 8 blocks of 1024 samples (170 ms)
// instead of 4, so that a long frame or a hot phone does not cut the sound.
uint32_t g_fmod_channels = 0, g_fmod_buffer = 0;
K(SetSoftwareChannels) {
    if (g_fmod_buffer) Log("sound: %u sounds at a time, buffer set: %u", Arg(c, 1), GuestCall(g_fmod_buffer, {Arg(c, 0), 1024, 8}));
    Return(c, GuestCall(g_fmod_channels, {Arg(c, 0), Arg(c, 1)}), 2);
}
// FMOD Studio goes through all its events every 20 ms, rounded to a block of 1024 samples. FOREST_STUDIO_PERIOD=40 halves
// that thread's work, a small part of all, but sounds start up to 21 ms later. Set before it starts, as FMOD asks.
uint32_t g_studio_init = 0, g_studio_get = 0, g_studio_set = 0;
K(StudioInitialize) {
    static const int period = getenv("FOREST_STUDIO_PERIOD") ? atoi(getenv("FOREST_STUDIO_PERIOD")) : 20;
    if (const uint32_t s = period > 20 && g_studio_get && g_studio_set ? PageAlloc(4096) : 0) {
        W32(s, 16);  // FMOD_STUDIO_ADVANCEDSETTINGS: size, command queue, handles, period (ms)
        uint32_t r = GuestCall(g_studio_get, {Arg(c, 0), s});
        const uint32_t was = R32(s + 12);
        if (!r) { W32(s + 12, uint32_t(period)); r = GuestCall(g_studio_set, {Arg(c, 0), s}); }
        Log("sound: events every %d ms instead of %u: %u", period, was, r);
    }
    Return(c, GuestCall(g_studio_init, {Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3), Arg(c, 4)}), 5);
}
K(GetProcAddress) {
    uint32_t module = Arg(c, 0), name = Arg(c, 1);
    std::string proc = name < 0x10000 ? "#" + std::to_string(name) : std::string(Str(name));
    uint32_t r = 0;
    if (module == g_engine.base) {
        r = FindExport(g_engine, proc.c_str());
    } else if (ExtraDll* e = ExtraByModule(module)) {
        r = FindExport(e->img, proc.c_str());
        if (r && e->name == "fmod.dll" && (proc == "_FMOD5_System_SetSoftwareChannels@8" || proc == "FMOD5_System_SetSoftwareChannels")) {
            g_fmod_channels = r;
            g_fmod_buffer = FindExport(e->img, "_FMOD5_System_SetDSPBufferSize@12");
            r = ImportThunk("fmod.dll", "SetSoftwareChannels");
        }
        if (r && e->name == "fmodstudio.dll" && proc == "FMOD_Studio_System_Initialize") {
            g_studio_init = r;
            g_studio_get = FindExport(e->img, "FMOD_Studio_System_GetAdvancedSettings");
            g_studio_set = FindExport(e->img, "FMOD_Studio_System_SetAdvancedSettings");
            r = ImportThunk("fmod.dll", "StudioInitialize");
        }
    } else if (module >= kModuleBase && module < kModuleBase + 0x1000000) {
        std::string dll;
        {
            std::lock_guard<std::mutex> lock(g_modules_mutex);
            dll = g_module_names[(module - kModuleBase) / 0x10000];
        }
        r = HasImport(dll.c_str(), proc.c_str()) ? ImportThunk(dll.c_str(), proc.c_str()) : 0;
        if (!r) {
            static std::map<std::string, int> asked;  // Steam's and the headset's plugins ask for a thousand
            static std::mutex m;
            std::lock_guard<std::mutex> lock(m);
            if (const int n = ++asked[dll]; n <= 5) Log("GetProcAddress(%s, %s): not provided%s", dll.c_str(), proc.c_str(), n == 5 ? "; no more of these from this file" : "");
        }
    }
    Return(c, r, 2);
}
K(GetModuleFileNameA) {
    uint32_t buf = Arg(c, 1), size = Arg(c, 2);  // any module: the exe's path (the PhysX and APEX DLLs sit beside it)
    std::string p = ModulePath(Arg(c, 0));
    uint32_t n = uint32_t(p.size()) < size ? uint32_t(p.size()) : size - 1;
    memcpy(Str(buf), p.c_str(), n);
    Str(buf)[n] = 0;
    Return(c, n, 3);
}

K(GetVersionExA) {
    uint32_t v = Arg(c, 0);
    W32(v + 4, 6);      // Windows 7
    W32(v + 8, 1);
    W32(v + 12, 7601);
    W32(v + 16, 2);     // VER_PLATFORM_WIN32_NT
    strcpy(Str(v + 20), "Service Pack 1");
    Return(c, 1, 1);
}
K(IsDebuggerPresent) { Return(c, 0); }
K(SetErrorMode) { Return(c, 0, 1); }

K(UnhandledExceptionFilter) { Return(c, 0, 1); }
K(OutputDebugStringA) {
    Log("debug: %s", Str(Arg(c, 0)));
    Return(c, 0, 1);
}
K(RaiseException) {
    uint32_t code = Arg(c, 0);
    if (code == 0x406d1388u) {  // MSVC SetThreadName convention: ignored
        Return(c, 0, 4);
        return;
    }
    RaiseGuest(c, code, Arg(c, 1), Arg(c, 2), Arg(c, 3));
}
K(TerminateProcess) {
    Log("TerminateProcess(%u)", Arg(c, 1));
    _exit(int(Arg(c, 1)));
}
K(GetLastError) { Return(c, GetLastError()); }
K(FormatMessageA) {
    uint32_t buf = Arg(c, 4), size = Arg(c, 5);
    const char* msg = "error";
    if (Arg(c, 0) & 0x100) {  // FORMAT_MESSAGE_ALLOCATE_BUFFER
        W32(buf, GuestStrdup(msg));
    } else if (size) {
        strncpy(Str(buf), msg, size);
    }
    Return(c, uint32_t(strlen(msg)), 7);
}

// ---- threads ----
// A detached host thread for a guest thread. Darwin gives secondary threads 512 KiB of stack (bionic/glibc: 1-8 MiB),
// too little for the recompiled engine's deep call chains (Lua, PhysX, the loader), so Apple builds ask for 16 MiB.
template <typename F>
void SpawnGuestHostThread(F&& fn) {
#ifdef __APPLE__
    auto* heap_fn = new std::function<void()>(std::forward<F>(fn));
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(SettingInt("thread_stack_mib", 16)) << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int r = pthread_create(&th, &attr, [](void* p) -> void* {
        std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()>*>(p));
        (*f)();
        return nullptr;
    }, heap_fn);
    pthread_attr_destroy(&attr);
    if (r != 0) Fatal("pthread_create: %s", strerror(r));
#else
    std::thread(std::forward<F>(fn)).detach();
#endif
}
thread_local Thread* tl_thread = nullptr;
}  // namespace
void AdoptMainThread() {
    auto* t = new Thread();
    t->guest = CurrentThread();
    t->id = t->guest->id;
    tl_thread = t;
}
namespace {
//  // the Thread object of the CreateThread'd host thread
K(CreateThread) {
    uint32_t stack = Arg(c, 1), start = Arg(c, 2), param = Arg(c, 3), flags = Arg(c, 4), tid_out = Arg(c, 5);
    auto* t = new Thread();
    t->refs = 2;
    t->suspended = (flags & 4) != 0;  // CREATE_SUSPENDED
    uint32_t handle = NewHandle(t);
    std::atomic<uint32_t> id{0};
    SpawnGuestHostThread([t, stack, start, param, &id]() {
        GuestThread* g = AttachThread(stack);
        tl_thread = t;
        t->guest = g;
        t->host_tid = int(gettid());
#ifdef __APPLE__
        t->host_thread = pthread_self();
        {
            char nm[16];
            snprintf(nm, sizeof nm, "g%08x", start);  // perf: cpu by thread
            pthread_setname_np(nm);
        }
#endif
        t->id = g->id;
        id.store(g->id);
        {
            std::unique_lock<std::mutex> lock(g_kernel_mutex);
            g_kernel_cv.wait(lock, [t] { return !t->suspended; });
        }
        NotifyThread(2);
        uint32_t code = GuestCall(start, {param});
        NotifyThread(3);
        KWake wake;
        std::lock_guard<std::mutex> lock(g_kernel_mutex);
        t->guest = nullptr;
        t->exit_code = code;
        t->done = true;
        t->Notify(wake);
    });
    while (!id.load()) std::this_thread::yield();
    if (tid_out) W32(tid_out, id.load());
    Return(c, handle, 6);
}
K(ResumeThread) {
    auto* t = static_cast<Thread*>(HandleObject(Arg(c, 0)));
    uint32_t prev = 0;
    if (t && t->type == KType::Thread) {
        std::unique_lock<std::mutex> lock(g_kernel_mutex);
        if (t->suspended) {  // created suspended
            prev = 1;
            t->suspended = false;
            g_kernel_cv.notify_all();
        } else if (t->guest) {
            lock.unlock();
            prev = ResumeGuest(t->guest);
        }
    }
    Return(c, prev, 1);
}
K(SuspendThread) {
    auto* t = static_cast<Thread*>(HandleObject(Arg(c, 0)));
    if (!t || t->type != KType::Thread || !t->guest || t->done) { SetLastError(6); Return(c, 0xffffffffu, 1); return; }
    Return(c, SuspendGuest(t->guest), 1);
}
K(GetThreadContext) {
    auto* t = static_cast<Thread*>(HandleObject(Arg(c, 0)));
    if (!t || t->type != KType::Thread || !t->guest || !t->guest->ctx) { SetLastError(6); Return(c, 0, 2); return; }
    WriteContext(t->guest->ctx, t->guest->pc, Arg(c, 1));
    Return(c, 1, 2);
}
// Windows priorities -> nice values: the engine raises its audio mixer and render threads; on a phone they compete
// with half a dozen busy workers, so the hint matters.
// Threads the engine raises above normal (its render, streaming and audio feeder threads) are kept off the slowest
// cores (by cpu_capacity): left to the scheduler, and with power hints lowering clocks, Snapdragon phones park them
// on the little cores, where the audio feeder falls behind (choppy sound). Not with battery_saver.
static void AvoidLittleCores(int tid) {
#ifdef __ANDROID__
    static const cpu_set_t* fast = []() -> const cpu_set_t* {
        if (SettingInt("battery_saver", 0)) return nullptr;
        int caps[64], min_cap = -1, n = 0;
        for (; n < 64; ++n) {
            char path[96];
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", n);
            FILE* f = fopen(path, "r");
            if (!f) break;
            if (fscanf(f, "%d", &caps[n]) != 1) caps[n] = 0;
            fclose(f);
            if (min_cap < 0 || caps[n] < min_cap) min_cap = caps[n];
        }
        static cpu_set_t set;
        CPU_ZERO(&set);
        int count = 0;
        for (int i = 0; i < n; ++i) {
            if (caps[i] > min_cap) {
                CPU_SET(i, &set);
                ++count;
            }
        }
        return count ? &set : nullptr;
    }();
    if (fast) sched_setaffinity(pid_t(tid), sizeof(*fast), fast);
#else
    (void)tid;
#endif
}

K(SetThreadPriority) {
    uint32_t h = Arg(c, 0);
    int prio = int32_t(Arg(c, 1));
    int tid = 0;
    if (h == kCurrentThread) {
        tid = int(gettid());
    } else {
        std::lock_guard<std::mutex> lock(g_kernel_mutex);
        KObject* o = HandleObject(h);
        if (o && o->type == KType::Thread) tid = static_cast<Thread*>(o)->host_tid;
    }
#ifdef __APPLE__
    // Darwin: setpriority() takes a process, not a thread, and an app may not raise priorities anyway ("not
    // permitted" for every call on the iPhone), so the engine's audio feeder (TIME_CRITICAL) and render thread
    // (HIGHEST) ran like any worker and the sound crackled under load. Quality-of-service classes are open to apps:
    // above normal -> user-interactive, normal -> user-initiated, below -> utility.
    {
        pthread_t pt = nullptr;
        if (h == kCurrentThread) {
            pt = pthread_self();
        } else {
            std::lock_guard<std::mutex> lock(g_kernel_mutex);
            KObject* o = HandleObject(h);
            if (o && o->type == KType::Thread) pt = static_cast<Thread*>(o)->host_thread;
        }
        // The job workers (ABOVE_NORMAL, 1) stay interactive like the render thread: the render thread waits on their
        // results, and with them user-initiated the city fell from 47-60 to 24-60 fps on the iPhone (render frame
        // 25 ms, 0.4 of it the GPU). Normal threads are user-initiated.
        const qos_class_t qos = prio >= 15 && getenv("FOREST_CALM_SOUND") ? QOS_CLASS_UTILITY : prio >= 1 ? QOS_CLASS_USER_INTERACTIVE : prio == 0 ? QOS_CLASS_USER_INITIATED
                                                                                 : QOS_CLASS_UTILITY;
        int r = -1;
        if (pt && pthread_equal(pt, pthread_self())) r = pthread_set_qos_class_self_np(qos, 0);
        else if (pt) r = pthread_override_qos_class_start_np(pt, qos, 0) ? 0 : -1;
        // The render thread and the audio feeder: a fixed priority, which does not sink while they work as a class's does.
        // FOREST_CALM_SOUND: FMOD's threads stay in their class instead, for the system to put them on slow cores.
        static const bool calm = getenv("FOREST_CALM_SOUND") != nullptr;
        if (pt && (prio == 2 || (prio >= 15 && !calm)) && FixedPriority(pt, 45)) r = 0;
        Log("SetThreadPriority(%d) -> QoS %s on tid %d%s", prio,
            prio >= 1 ? "user-interactive" : prio == 0 ? "user-initiated" : "utility", tid,
            r == 0 ? "" : " (failed)");
        if (tid && (prio == 2 || prio >= 15)) PerfHintAddThread(tid);
        Return(c, 1, 2);
        return;
    }
#endif
    int nice = prio >= 15 ? -10 : prio <= -15 ? 10 : -2 * prio;  // TIME_CRITICAL / IDLE / -2..2
    if (tid) {
        int r = setpriority(PRIO_PROCESS, id_t(tid), nice);
        Log("SetThreadPriority(%d) -> nice %d on tid %d%s", prio, nice, tid, r == 0 ? "" : " (not permitted)");
        // THREAD_PRIORITY_HIGHEST: the engine's render thread; TIME_CRITICAL: its audio feeder
        if (prio == 2 || prio >= 15) PerfHintAddThread(tid);
        if (prio > 0) AvoidLittleCores(tid);
    }
    Return(c, 1, 2);
}
K(SetThreadAffinityMask) { Return(c, 1, 2); }
K(GetProcessAffinityMask) {
    W32(Arg(c, 1), 0xf);
    W32(Arg(c, 2), 0xf);
    Return(c, 1, 3);
}
K(GetExitCodeThread) {
    auto* t = static_cast<Thread*>(HandleObject(Arg(c, 0)));
    std::lock_guard<std::mutex> lock(g_kernel_mutex);
    W32(Arg(c, 1), t && t->type == KType::Thread ? t->exit_code : 0);
    Return(c, 1, 2);
}
K(TerminateThread) {
    Log("TerminateThread(%08x) ignored", Arg(c, 0));
    Return(c, 1, 2);
}
K(ExitThread) {
    if (!tl_thread) Fatal("ExitThread(%u) on the main thread", Arg(c, 0));
    NotifyThread(3);
    {
        KWake wake;
        std::lock_guard<std::mutex> lock(g_kernel_mutex);
        tl_thread->exit_code = Arg(c, 0);
        tl_thread->done = true;
        tl_thread->guest = nullptr;
        tl_thread->Notify(wake);
    }
    pthread_exit(nullptr);
}
K(Sleep) {
    uint32_t ms = Arg(c, 0);
    // The engine's own FMOD (the game's sound is another one) plays nothing, yet its two threads look for work 1000 and 100
    // times a second: seldom is enough, and lets the processor sleep.
    if (ms && ms <= 10 && R32(c->esp) - 0x1017330u < 0x40u) ms = ms == 1 ? 16 : 50;
    if (WakeCount* n = ms ? Wakes() : nullptr) ++n->sleeps, n->ms += ms;
    if (ms == 0) std::this_thread::yield();
    else std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    Return(c, 0, 1);
}

// ---- fibers ----
K(ConvertThreadToFiber) { Return(c, FiberConvertThread(Arg(c, 0)), 1); }
K(CreateFiber) { Return(c, FiberCreate(Arg(c, 0), Arg(c, 1), Arg(c, 2)), 3); }
K(SwitchToFiber) {
    uint32_t target = Arg(c, 0);
    // Pop the call frame first: the resumed fiber continues from its own frame, and this one resumes here later.
    Return(c, 0, 1);
    FiberSwitch(target);
}
K(DeleteFiber) {
    FiberDelete(Arg(c, 0));
    Return(c, 0, 1);
}
K(ConvertFiberToThread) {
    FiberConvertToThread();
    Return(c, 1);
}

// ---- TLS ----
K(TlsAlloc) {
    std::lock_guard<std::mutex> lock(g_tls_mutex);
    for (int i = 0; i < 64; ++i) {
        if (!g_tls_used[i]) {
            g_tls_used[i] = true;
            Return(c, uint32_t(i));
            return;
        }
    }
    Return(c, 0xffffffffu);
}
K(TlsFree) {
    std::lock_guard<std::mutex> lock(g_tls_mutex);
    if (Arg(c, 0) < 64) g_tls_used[Arg(c, 0)] = false;
    Return(c, 1, 1);
}
K(TlsGetValue) {
    SetLastError(0);
    Return(c, R32(TebTlsSlot(int(Arg(c, 0)))), 1);
}
K(TlsSetValue) {
    W32(TebTlsSlot(int(Arg(c, 0))), Arg(c, 1));
    Return(c, 1, 2);
}

// ---- synchronization ----
K(InitializeCriticalSection) {
    CriticalSection(Arg(c, 0));
    Return(c, 0, 1);
}
K(DeleteCriticalSection) { Return(c, 0, 1); }
K(EnterCriticalSection) {
    CriticalSection(Arg(c, 0))->lock();
    Return(c, 0, 1);
}
K(LeaveCriticalSection) {
    CriticalSection(Arg(c, 0))->unlock();
    Return(c, 0, 1);
}
K(TryEnterCriticalSection) { Return(c, CriticalSection(Arg(c, 0))->try_lock() ? 1 : 0, 1); }

std::atomic<uint32_t> g_watched_handle{0};  // set by a long INFINITE wait (WaitForSingleObject)
void WatchedSignal(Ctx* c, const char* what) {
    static std::atomic<int> lines{0};
    if (Arg(c, 0) == g_watched_handle.load() && lines.fetch_add(1) < 60)
        Log("wait: %s(%08x, %u) by thread %u at guest %08x", what, Arg(c, 0), Arg(c, 1), CurrentTid(), R32(c->esp));
}
K(CreateEventA) { Return(c, NewHandle(new Event(Arg(c, 1) != 0, Arg(c, 2) != 0)), 4); }
K(SetEvent) {
    WatchedSignal(c, "SetEvent");
    auto* e = static_cast<Event*>(HandleObject(Arg(c, 0)));
    KWake wake;  // before the lock: wakes after it is gone
    KernelLock lock;
    if (e && e->type == KType::Event) {
        e->state = true;
        e->Notify(wake);
    }
    Return(c, e ? 1 : 0, 1);
}
K(CreateEventW) {  // the name is ignored (no named events across processes)
    W32(c->esp + 4 + 4 * 3, 0);
    k_CreateEventA(c);
}
K(ResetEvent) {
    auto* e = static_cast<Event*>(HandleObject(Arg(c, 0)));
    std::lock_guard<std::mutex> lock(g_kernel_mutex);
    if (e && e->type == KType::Event) e->state = false;
    Return(c, e ? 1 : 0, 1);
}
K(CreateSemaphoreA) { Return(c, NewHandle(new Semaphore(int32_t(Arg(c, 1)), int32_t(Arg(c, 2)))), 4); }
K(ReleaseSemaphore) {
    WatchedSignal(c, "ReleaseSemaphore");
    auto* s = static_cast<Semaphore*>(HandleObject(Arg(c, 0)));
    KWake wake;
    KernelLock lock;
    if (!s || s->type != KType::Semaphore) {
        Return(c, 0, 3);
        return;
    }
    int32_t add = int32_t(Arg(c, 1));
    if (add <= 0 || s->count > s->max - add) {  // would exceed the maximum count: FALSE, ERROR_TOO_MANY_POSTS, nothing changes
        SetLastError(298);
        Return(c, 0, 3);
        return;
    }
    if (Arg(c, 2)) W32(Arg(c, 2), uint32_t(s->count));
    s->count += add;
    s->Notify(wake);
    Return(c, 1, 3);
}
K(CreateMutexA) {
    auto* m = new Mutex();
    if (Arg(c, 1)) m->Acquire(CurrentTid());
    Return(c, NewHandle(m), 3);
}
// Diagnosis for the rare ~1-2 s frame stalls: a wait that blocked over 700 ms is logged with the guest return address.
struct SlowWaitLog {
    SlowWaitLog(Ctx* c, uint32_t ms) : c_(c), ms_(ms), t0_(std::chrono::steady_clock::now()), ret_(R32(c->esp)) {}
    void Done(uint32_t result) {
        static std::atomic<uint32_t> lines{0};
        long took = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0_).count());
        // Not INFINITE waits: idle worker threads block that way all the time and would use up the 40 lines.
        if (ms_ != 0xffffffffu && took > 700 && lines.fetch_add(1) < 40)
            Log("wait: blocked %ld ms (timeout %u ms) at guest %08x, result %#x, thread %u", took, ms_, ret_, result, CurrentTid());
    }
    Ctx* c_; uint32_t ms_; std::chrono::steady_clock::time_point t0_; uint32_t ret_;
};
K(WaitForSingleObject) {
    SlowWaitLog slow(c, Arg(c, 1));
    KObject* o = HandleObject(Arg(c, 0));
    if (!o) {
        SetLastError(ERROR_INVALID_HANDLE);
        Return(c, 0xffffffffu, 2);
        return;
    }
    // Hang diagnosis: an INFINITE wait still blocked after 5 s is logged with what it waits for, and from then on every
    // signal of that object is logged with its caller (WatchedSignal), to see who should have woken it.
    // MAFIA2RE_WATCH_WAIT=<guest return address in hex>: only that wait (idle workers block INFINITE all the time).
    static const uint32_t watch_ret = getenv("MAFIA2RE_WATCH_WAIT") ? uint32_t(strtoul(getenv("MAFIA2RE_WATCH_WAIT"), nullptr, 16)) : 0;
    static std::atomic<int> logged{0};
    const bool watch = Arg(c, 1) == 0xffffffffu && (!watch_ret || R32(c->esp) == watch_ret) && logged.load(std::memory_order_relaxed) < 10;
    uint32_t r = WaitObjects(&o, 1, false, watch ? 5000 : Arg(c, 1), false);
    if (watch && r == kWaitTimeout) {
        if (logged.fetch_add(1) < 10) {
            int value = o->type == KType::Semaphore ? static_cast<Semaphore*>(o)->count
                        : o->type == KType::Event   ? int(static_cast<Event*>(o)->state) : -1;
            Log("wait: thread %u blocked 5 s on handle %08x (type %d, count/state %d) at guest %08x, caller %08x", CurrentTid(),
                Arg(c, 0), int(o->type), value, R32(c->esp), R32(c->ebp + 4));
            g_watched_handle.store(Arg(c, 0));
        }
        r = WaitObjects(&o, 1, false, Arg(c, 1), false);
    }
    slow.Done(r);
    Return(c, r, 2);
}
uint32_t WaitMultiple(uint32_t n, uint32_t handles, bool all, uint32_t ms, bool alertable = false) {
    n = std::min(n, 64u);  // MAXIMUM_WAIT_OBJECTS
    KObject* objs[64];
    for (uint32_t i = 0; i < n; ++i) objs[i] = HandleObject(R32(handles + 4 * i));
    return WaitObjects(objs, n, all, ms, alertable);
}
K(WaitForMultipleObjects) {
    SlowWaitLog slow(c, Arg(c, 3));
    uint32_t r = WaitMultiple(Arg(c, 0), Arg(c, 1), Arg(c, 2) != 0, Arg(c, 3));
    slow.Done(r);
    Return(c, r, 4);
}

// ---- APCs (QueueUserAPC): run by the target thread in its next alertable wait (SleepEx, WaitFor*Ex) ----
bool RunApcs() {
    std::vector<std::pair<uint32_t, uint32_t>> todo;
    {
        std::lock_guard<std::mutex> lock(g_kernel_mutex);
        auto it = g_apcs.find(CurrentTid());
        if (it == g_apcs.end() || it->second.list.empty()) return false;
        todo.swap(it->second.list);
    }
    for (auto& [fn, data] : todo) GuestCall(fn, {data});
    return true;
}
// kill -USR1: the main thread prints its guest stack at its next wait.
volatile sig_atomic_t g_stack_request = 0;
uint32_t g_stack_thread = 0;
uint32_t AlertableWait(uint32_t ms, const std::function<uint32_t(uint32_t)>& wait_slice) {
    if (g_stack_request && tl_ctx && CurrentTid() == g_stack_thread) {
        g_stack_request = 0;
        Log("stack of thread %u, waiting %u ms on %08x:", CurrentTid(), ms, Arg(tl_ctx, 0));
        LogGuestStack(tl_ctx, true);
        JitSave(tl_ctx);
    }
    const auto start = std::chrono::steady_clock::now();
    auto end = start + std::chrono::milliseconds(ms);
    static const bool trace_waits = getenv("FOREST_TRACE_WAITS");
    for (bool told = false;;) {
        if (trace_waits && !told && ms == 0xffffffffu && std::chrono::steady_clock::now() - start > std::chrono::seconds(5)) {
            told = true;
            Log("wait: thread %u in an alertable wait for 5 s, handle %08x", CurrentTid(), tl_ctx ? Arg(tl_ctx, 0) : 0);
            if (tl_ctx) LogGuestStack(tl_ctx);
        }
        if (RunApcs()) return kWaitIoCompletion;
        const bool idle = g_main_idle && pthread_main_np();  // the main thread keeps the app alive while it waits
        uint32_t slice = idle ? 10 : trace_waits ? 5000 : 0xffffffffu;
        if (ms != 0xffffffffu) {
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
            slice = left.count() <= 0 ? 0 : std::min(slice, uint32_t(left.count()) + 1);
        }
        uint32_t r = wait_slice(slice);
        if (r == kWaitIoCompletion) continue;
        if (r == 0x102 && idle) g_main_idle();
        if (r != 0x102 || (ms != 0xffffffffu && std::chrono::steady_clock::now() >= end)) return r;
    }
}

K(CloseHandle) {
    CloseKernelHandle(Arg(c, 0));
    Return(c, 1, 1);
}

// ---- files ----
// Damaged game archives. A copy of the game taken from an unfinished Steam depot download had whole MiB of an .sds
// zeroed (ground_sicily.sds at 2 MiB, ground_zima.sds at 7 MiB, joeneup.sds from the start). The engine reads such an
// archive up to the hole, gives up on the rest without a word, and every texture after that point is missing: the
// material falls back to the renderer's black 4x4 default ([renderer+0x171b8], bound in 016a2d80 when the texture
// lookup 017c1660 finds nothing), so stone planters, crates and the distant town-hall backdrops of mission 1 rendered
// pure black. Nothing in the host can bring the data back; this check finds such files on first open and says so in
// the log, so a bad copy is noticed instead of being debugged as a rendering bug. It walks the archive's chain of
// compressed blocks (SDS v19: "UEzl", then per block u32 size, u8 compressed, 32-byte header, zlib data) and wants
// the end marker right before the XML that closes the file. Archives that start with a stored block (tables, scripts,
// gui: encrypted further on) are not judged.
// Setting sds_check = 0: off.
static void CheckSdsArchive(int fd, const std::string& host) {
    static const bool on = SettingInt("sds_check", 1) != 0;
    if (!on) return;
    {
        static std::mutex m;
        static std::set<std::string> seen;
        std::lock_guard<std::mutex> lock(m);
        if (!seen.insert(host).second) return;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 64) return;
    const off_t size = st.st_size;
    auto rd = [&](off_t at, void* out, size_t n) { return at >= 0 && at + off_t(n) <= size && pread(fd, out, n, at) == ssize_t(n); };
    auto bad = [&](const char* why, off_t at) {
        Log("GAME DATA DAMAGED: %s: %s at offset %lld of %lld. The game skips the rest of this archive (textures and "
            "models from it go missing, objects draw black). Copy this file again from the original install.",
            host.c_str(), why, (long long)at, (long long)size);
    };
    uint8_t h[0x30];
    if (!rd(0, h, sizeof h)) return;
    if (memcmp(h, "SDS", 4) != 0) {
        bad("no SDS header (zeroed?)", 0);
        return;
    }
    uint32_t version, block_table;
    memcpy(&version, h + 4, 4);
    memcpy(&block_table, h + 0x14, 4);
    if (version != 19) return;
    uint8_t magic[4];
    if (!rd(block_table, magic, 4) || memcmp(magic, "UEzl", 4) != 0) return;  // encrypted or another layout
    off_t pos = off_t(block_table) + 9;
    for (int n = 0;; ++n) {
        uint8_t b[5 + 33];
        if (!rd(pos, b, 5)) return bad("block chain runs past the end", pos);
        uint32_t bsize;
        memcpy(&bsize, b, 4);
        if (bsize == 0) {
            char xml[6] = {0};
            if (!rd(pos + 5, xml, 5) || memcmp(xml, "<?xml", 5) != 0) bad("block chain ends early", pos);
            return;
        }
        if (n == 0 && b[4] != 1) return;  // starts with a stored block: scripts and tables, encrypted further on
        if (b[4] > 1 || pos + 5 + off_t(bsize) > size) return n ? bad("broken block header", pos) : void();
        if (b[4] == 1) {
            if (!rd(pos + 5, b + 5, 33)) return bad("block runs past the end", pos);
            uint32_t hsz;
            memcpy(&hsz, b + 9, 4);
            if (hsz != 0x20 || b[5 + 32] != 0x78) return n ? bad("broken compressed block", pos) : void();
        }
        pos += 5 + off_t(bsize);
    }
}
K(CreateFileA) {
    const char* name = Str(Arg(c, 0));
    uint32_t access = Arg(c, 1), disposition = Arg(c, 4);
    std::string host = HostPath(name);
    int flags = 0;
    bool write = (access & 0x40000000u) || (access & 0x10000000u);  // GENERIC_WRITE / GENERIC_ALL
    bool read = (access & 0x80000000u) || (access & 0x10000000u) || !write;
    flags = read && write ? O_RDWR : write ? O_WRONLY : O_RDONLY;
    switch (disposition) {
        case 1: flags |= O_CREAT | O_EXCL; break;   // CREATE_NEW
        case 2: flags |= O_CREAT | O_TRUNC; break;  // CREATE_ALWAYS
        case 3: break;                              // OPEN_EXISTING
        case 4: flags |= O_CREAT; break;            // OPEN_ALWAYS
        case 5: flags |= O_TRUNC; break;            // TRUNCATE_EXISTING
    }
    struct stat st;
    bool existed = stat(host.c_str(), &st) == 0;
    if (existed && S_ISDIR(st.st_mode)) {
        SetLastError(ERROR_ACCESS_DENIED);
        Return(c, kInvalidHandle, 7);
        return;
    }
    if (flags & O_CREAT) {
        // Create missing parent directories under native_c (saves) lazily.
        std::string dir = host.substr(0, host.find_last_of('/'));
        for (size_t at = 1; (at = dir.find('/', at + 1)) != std::string::npos;) mkdir(dir.substr(0, at).c_str(), 0755);
        mkdir(dir.c_str(), 0755);
    }
    int fd = open(host.c_str(), flags | O_CLOEXEC, 0644);
    // Game archives: ask the kernel to read them into the page cache in the background right away. The engine streams
    // the city from .sds files with synchronous reads, and on Android's shared storage (FUSE) a cold read stalls a frame
    // for 0.2-1 s (issues #26, #28). Archives above 64 MiB are left alone (memory on 6 GB phones). sds_readahead = 0: off.
    static const bool readahead = SettingInt("sds_readahead", 1) != 0;
    if (readahead && fd >= 0 && flags == O_RDONLY && host.size() > 4 &&
        strcasecmp(host.c_str() + host.size() - 4, ".sds") == 0) {
        struct stat st{};
        if (fstat(fd, &st) == 0 && st.st_size <= (64 << 20)) posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED);
    }
    if (fd >= 0 && flags == O_RDONLY && host.size() > 4 && strcasecmp(host.c_str() + host.size() - 4, ".sds") == 0)
        CheckSdsArchive(fd, host);
    static const bool trace = getenv("MAFIA2RE_TRACE_FILES") != nullptr || SettingInt("trace_files", 0) != 0;
    if (trace) {
        Log("CreateFileA(%s, %x, disp %u) -> %s fd %d", name, access, disposition, fd < 0 ? strerror(errno) : "ok", fd);
        // Likely callers: words of the guest stack that point into the exe's code.
        std::string frames;
        for (uint32_t i = 0, found = 0; i < 400 && found < 10; ++i) {
            uint32_t v = R32(c->esp + 4 * i);
            if (v >= 0x401000 && v < 0x78c000 && (R8(v - 5) == 0xe8 || R8(v - 6) == 0xff)) {
                char b[16];
                snprintf(b, sizeof b, " %08x", v);
                frames += b;
                ++found;
            }
        }
        Log("  callers:%s", frames.c_str());
    }
    if (fd < 0) {
        SetLastError(ErrnoToWin(errno));
        Return(c, kInvalidHandle, 7);
        return;
    }
    auto* f = new File();
    f->fd = fd;
    {
        std::string p = name;
        for (char& ch : p) if (ch == '/') ch = '\\';
        if (p.size() < 2 || p[1] != ':') {
            if (p.rfind(".\\", 0) == 0) p.erase(0, 2);
            p = GuestCurrentDir() + "\\" + p;
        }
        f->win_path = p;
    }
    SetLastError((disposition == 2 || disposition == 4) && existed ? ERROR_ALREADY_EXISTS : 0);
    Return(c, NewHandle(f), 7);
}
File* FileOf(uint32_t h) {
    KObject* o = HandleObject(h);
    return o && o->type == KType::File ? static_cast<File*>(o) : nullptr;
}
// OVERLAPPED: [8] Offset, [12] OffsetHigh, [16] hEvent. I/O completes synchronously.
void CompleteOverlapped(uint32_t ov, uint32_t bytes) {
    W32(ov, 0);
    W32(ov + 4, bytes);
    if (uint32_t ev = R32(ov + 16)) {
        auto* e = static_cast<Event*>(HandleObject(ev & ~1u));
        KWake wake;
        std::lock_guard<std::mutex> lock(g_kernel_mutex);
        if (e && e->type == KType::Event) {
            e->state = true;
            e->Notify(wake);
        }
    }
}
K(ReadFile) {
    File* f = FileOf(Arg(c, 0));
    uint32_t buf = Arg(c, 1), n = Arg(c, 2), out = Arg(c, 3), ov = Arg(c, 4);
    if (IsStdHandle(Arg(c, 0))) {  // the std handles
        fwrite(Ptr<void>(buf), 1, n, stdout);
        fflush(stdout);
        if (out) W32(out, n);
        Return(c, 1, 5);
        return;
    }
    if (!f) {
        static const bool trace_bad = getenv("MAFIA2RE_TRACE_READS") != nullptr;
        if (trace_bad) Log("ReadFile(handle %08x, %u bytes) -> INVALID HANDLE (ret %08x)", Arg(c, 0), n, R32(c->esp));
        SetLastError(ERROR_INVALID_HANDLE);
        Return(c, 0, 5);
        return;
    }
    auto t0 = std::chrono::steady_clock::now();
    ssize_t r = ov ? pread(f->fd, Ptr<void>(buf), n, off_t(R32(ov + 8)) | (off_t(R32(ov + 12)) << 32))
                   : read(f->fd, Ptr<void>(buf), n);
    uint64_t us = uint64_t(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    g_io.reads.fetch_add(1, std::memory_order_relaxed);
    if (r > 0) g_io.bytes.fetch_add(uint64_t(r), std::memory_order_relaxed);
    if (r > 0) g_io_total_bytes.fetch_add(uint64_t(r), std::memory_order_relaxed);
    if (us > 50000) g_io.slow.fetch_add(1, std::memory_order_relaxed);
    for (uint64_t m = g_io.max_us.load(); us > m && !g_io.max_us.compare_exchange_weak(m, us);) {
    }
    static const bool trace_reads = getenv("MAFIA2RE_TRACE_READS") != nullptr;
    {  // MAFIA2RE_WATCH=lo,hi (hex guest addresses): report reads that land in the range
        static uint32_t wlo = 0, whi = 0;
        static bool wparsed = false;
        if (!wparsed) {
            wparsed = true;
            if (const char* w = getenv("MAFIA2RE_WATCH")) sscanf(w, "%x,%x", &wlo, &whi);
        }
        if (whi && r > 0 && buf < whi && buf + uint32_t(r) > wlo)
            Log("WATCH ReadFile(fd %d, buf %08x, %u bytes -> %zd, offset %lld) overlaps %08x-%08x (ret %08x)", f->fd, buf, n, r,
                (long long)(ov ? off_t(R32(ov + 8)) : lseek(f->fd, 0, SEEK_CUR) - r), wlo, whi, R32(c->esp));
    }
    if (trace_reads) Log("ReadFile(fd %d, %u bytes%s) -> %zd (ret %08x)", f->fd, n, ov ? ", overlapped" : "", r, R32(c->esp));
    if (r < 0) {
        SetLastError(ErrnoToWin(errno));
        Return(c, 0, 5);
        return;
    }
    if (out) W32(out, uint32_t(r));
    if (ov) CompleteOverlapped(ov, uint32_t(r));
    Return(c, 1, 5);
}
K(WriteFile) {
    File* f = FileOf(Arg(c, 0));
    uint32_t buf = Arg(c, 1), n = Arg(c, 2), out = Arg(c, 3), ov = Arg(c, 4);
    if (!f) {
        SetLastError(ERROR_INVALID_HANDLE);
        Return(c, 0, 5);
        return;
    }
    ssize_t r = ov ? pwrite(f->fd, Ptr<void>(buf), n, off_t(R32(ov + 8)) | (off_t(R32(ov + 12)) << 32))
                   : write(f->fd, Ptr<void>(buf), n);
    if (r < 0) {
        SetLastError(ErrnoToWin(errno));
        Return(c, 0, 5);
        return;
    }
    if (out) W32(out, uint32_t(r));
    if (ov) CompleteOverlapped(ov, uint32_t(r));
    Return(c, 1, 5);
}
K(SetFilePointer) {
    File* f = FileOf(Arg(c, 0));
    int64_t dist = int32_t(Arg(c, 1));
    uint32_t high = Arg(c, 2);
    if (high) dist = int64_t((uint64_t(R32(high)) << 32) | Arg(c, 1));
    off_t r = f ? lseek(f->fd, off_t(dist), int(Arg(c, 3))) : -1;  // FILE_BEGIN/CURRENT/END = SEEK_*
    if (r < 0) {
        SetLastError(f ? 131 : ERROR_INVALID_HANDLE);  // ERROR_NEGATIVE_SEEK
        Return(c, 0xffffffffu, 4);
        return;
    }
    if (high) W32(high, uint32_t(uint64_t(r) >> 32));
    SetLastError(0);
    Return(c, uint32_t(r), 4);
}
K(GetFileSize) {
    File* f = FileOf(Arg(c, 0));
    struct stat st;
    if (!f || fstat(f->fd, &st) != 0) {
        Return(c, 0xffffffffu, 2);
        return;
    }
    if (Arg(c, 1)) W32(Arg(c, 1), uint32_t(uint64_t(st.st_size) >> 32));
    Return(c, uint32_t(st.st_size), 2);
}
K(SetEndOfFile) {
    File* f = FileOf(Arg(c, 0));
    Return(c, f && ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR)) == 0 ? 1 : 0, 1);
}
K(FlushFileBuffers) { Return(c, 1, 1); }
K(GetFileInformationByHandle) {
    File* f = FileOf(Arg(c, 0));
    struct stat st;
    if (!f || fstat(f->fd, &st) != 0) {
        Return(c, 0, 2);
        return;
    }
    uint32_t o = Arg(c, 1);
    W32(o, S_ISDIR(st.st_mode) ? 0x10u : 0x80u);
    uint64_t t = ToFileTime(st.st_mtim);
    W64(o + 4, t);
    W64(o + 12, t);
    W64(o + 20, t);
    W32(o + 28, 1);
    W32(o + 32, uint32_t(uint64_t(st.st_size) >> 32));
    W32(o + 36, uint32_t(st.st_size));
    W32(o + 40, 1);
    W32(o + 44, uint32_t(uint64_t(st.st_ino) >> 32));
    W32(o + 48, uint32_t(st.st_ino));
    Return(c, 1, 2);
}
K(GetFileTime) {
    File* f = FileOf(Arg(c, 0));
    struct stat st;
    if (!f || fstat(f->fd, &st) != 0) {
        Return(c, 0, 4);
        return;
    }
    uint64_t t = ToFileTime(st.st_mtim);
    for (int i = 1; i <= 3; ++i)
        if (Arg(c, i)) W64(Arg(c, i), t);
    Return(c, 1, 4);
}
K(CompareFileTime) {
    uint64_t a = R64(Arg(c, 0)), b = R64(Arg(c, 1));
    Return(c, a < b ? 0xffffffffu : a > b ? 1 : 0, 2);
}
K(DeleteFileA) {
    int r = unlink(HostPath(Str(Arg(c, 0))).c_str());
    if (r) SetLastError(ErrnoToWin(errno));
    Return(c, r == 0, 1);
}
K(MoveFileA) {
    int r = rename(HostPath(Str(Arg(c, 0))).c_str(), HostPath(Str(Arg(c, 1))).c_str());
    if (r) SetLastError(ErrnoToWin(errno));
    Return(c, r == 0, 2);
}
K(CopyFileA) {
    std::string from = HostPath(Str(Arg(c, 0))), to = HostPath(Str(Arg(c, 1)));
    struct stat st;
    if (Arg(c, 2) && stat(to.c_str(), &st) == 0) {
        SetLastError(ERROR_FILE_EXISTS);
        Return(c, 0, 3);
        return;
    }
    FILE* in = fopen(from.c_str(), "rb");
    FILE* out = in ? fopen(to.c_str(), "wb") : nullptr;
    bool ok = in && out;
    char buf[65536];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) ok = fwrite(buf, 1, n, out) == n;
    if (in) fclose(in);
    if (out) fclose(out);
    if (!ok) SetLastError(ERROR_FILE_NOT_FOUND);
    Return(c, ok, 3);
}
K(GetFileAttributesA) {
    struct stat st;
    if (stat(HostPath(Str(Arg(c, 0))).c_str(), &st) != 0) {
        SetLastError(ErrnoToWin(errno));
        Return(c, 0xffffffffu, 1);
        return;
    }
    Return(c, Attributes(st), 1);
}
K(SetFileAttributesA) { Return(c, 1, 2); }
K(CreateDirectoryA) {
    std::string host = HostPath(Str(Arg(c, 0)));
    int r = mkdir(host.c_str(), 0755);
    if (r) SetLastError(errno == EEXIST ? ERROR_ALREADY_EXISTS : ErrnoToWin(errno));
    Return(c, r == 0, 2);
}
K(RemoveDirectoryA) { Return(c, rmdir(HostPath(Str(Arg(c, 0))).c_str()) == 0, 1); }
K(FindFirstFileA) {
    std::string full = FullGuestPath(Str(Arg(c, 0)));
    static const bool trace_find = getenv("MAFIA2RE_TRACE_FILES") != nullptr;
    if (trace_find) Log("FindFirstFile(%s)", full.c_str());
    size_t slash = full.find_last_of('\\');
    auto* f = new Find();
    f->dir = HostPath(full.substr(0, slash).c_str());
    f->pattern = full.substr(slash + 1);
    if (f->pattern == "*.*") f->pattern = "*";
    if (DIR* d = opendir(f->dir.c_str())) {
        while (dirent* e = readdir(d)) f->names.push_back(e->d_name);
        closedir(d);
    }
    // The language packs next to pc/sds_ru (sds_ru_en, sds_en: see HostPath) are not separate languages for the game:
    // with sds_ru there, the other sds_* folders of pc are hidden.
    if (f->dir == std::string(g_game_dir) + "/pc" &&
        std::any_of(f->names.begin(), f->names.end(), [](const std::string& n) { return strcasecmp(n.c_str(), "sds_ru") == 0; }))
        f->names.erase(std::remove_if(f->names.begin(), f->names.end(), [](const std::string& n) {
            return strncasecmp(n.c_str(), "sds_", 4) == 0 && strcasecmp(n.c_str(), "sds_ru") != 0;
        }), f->names.end());
    if (!FindNextMatch(f, Arg(c, 1))) {
        if (trace_find) Log("  not found: dir %s (%zu entries) pattern %s errno %d", f->dir.c_str(), f->names.size(), f->pattern.c_str(), errno);
        delete f;
        SetLastError(ERROR_FILE_NOT_FOUND);
        Return(c, kInvalidHandle, 2);
        return;
    }
    Return(c, NewHandle(f), 2);
}
K(FindNextFileA) {
    KObject* o = HandleObject(Arg(c, 0));
    if (!o || o->type != KType::Find || !FindNextMatch(static_cast<Find*>(o), Arg(c, 1))) {
        SetLastError(ERROR_NO_MORE_FILES);
        Return(c, 0, 2);
        return;
    }
    Return(c, 1, 2);
}
K(FindClose) {
    CloseKernelHandle(Arg(c, 0));
    Return(c, 1, 1);
}
K(GetFullPathNameA) {
    std::string full = FullGuestPath(Str(Arg(c, 0)));
    uint32_t size = Arg(c, 1), buf = Arg(c, 2), part = Arg(c, 3);
    if (full.size() + 1 > size) {
        Return(c, uint32_t(full.size() + 1), 4);
        return;
    }
    strcpy(Str(buf), full.c_str());
    if (part) W32(part, buf + uint32_t(full.find_last_of('\\') + 1));
    Return(c, uint32_t(full.size()), 4);
}
K(GetCurrentDirectoryA) {
    std::string d = GuestCurrentDir();
    uint32_t size = Arg(c, 0), buf = Arg(c, 1);
    if (d.size() + 1 > size) {
        Return(c, uint32_t(d.size() + 1), 2);
        return;
    }
    strcpy(Str(buf), d.c_str());
    Return(c, uint32_t(d.size()), 2);
}
K(SetCurrentDirectoryA) {
    SetGuestCurrentDir(FullGuestPath(Str(Arg(c, 0))));
    Return(c, 1, 1);
}
K(GetDriveTypeA) { Return(c, 3, 1); }  // DRIVE_FIXED
K(GetLogicalDrives) { Return(c, 1u << 2); }
K(GetVolumeInformationA) {
    if (Arg(c, 1)) strncpy(Str(Arg(c, 1)), "PROTO", Arg(c, 2));
    if (Arg(c, 3)) W32(Arg(c, 3), 0x12345678u);
    if (Arg(c, 4)) W32(Arg(c, 4), 255);
    if (Arg(c, 5)) W32(Arg(c, 5), 0x3);
    if (Arg(c, 6)) strncpy(Str(Arg(c, 6)), "NTFS", Arg(c, 7));
    Return(c, 1, 8);
}
K(GetDiskFreeSpaceExA) {
    struct statvfs s;
    uint64_t free_bytes = statvfs(g_game_dir, &s) == 0 ? uint64_t(s.f_bavail) * s.f_frsize : (1ull << 34);
    for (int i = 1; i <= 3; ++i)
        if (Arg(c, i)) W64(Arg(c, i), free_bytes);
    Return(c, 1, 4);
}
K(GetDiskFreeSpaceExW) { k_GetDiskFreeSpaceExA(c); }  // the folder's name is not looked at
K(GetModuleHandleExW) {
    if (Arg(c, 2)) W32(Arg(c, 2), 0);
    SetLastError(126);  // ERROR_MOD_NOT_FOUND
    Return(c, 0, 3);
}
K(DeviceIoControl) {
    SetLastError(1);  // ERROR_INVALID_FUNCTION
    Return(c, 0, 8);
}
K(OpenFile) {
    // OFSTRUCT-based open; the engine only probes for existence (OF_EXIST).
    struct stat st;
    bool exists = stat(HostPath(Str(Arg(c, 0))).c_str(), &st) == 0;
    Return(c, exists ? 1 : 0xffffffffu, 3);
}

// ---- locale / strings ----
K(MultiByteToWideChar) {
    uint32_t src = Arg(c, 2), out = Arg(c, 4), out_size = Arg(c, 5);
    int32_t n = int32_t(Arg(c, 3));
    if (n < 0) n = int32_t(strlen(Str(src))) + 1;
    if (out_size == 0) {
        Return(c, uint32_t(n), 6);
        return;
    }
    int32_t m = n < int32_t(out_size) ? n : int32_t(out_size);
    for (int32_t i = 0; i < m; ++i) W16(out + 2 * i, R8(src + i));  // Latin-1 code page subset
    Return(c, uint32_t(m), 6);
}
K(lstrlenW) {
    uint32_t s = Arg(c, 0), n = 0;
    if (s)
        while (R16(s + 2 * n)) ++n;
    Return(c, n, 1);
}
K(GetACP) { Return(c, 1252); }
K(GetThreadLocale) { Return(c, 1033); }
K(GetSystemDefaultLangID) { Return(c, 1033); }
K(GetLocaleInfoA) {
    uint32_t type = Arg(c, 1), buf = Arg(c, 2), size = Arg(c, 3);
    const char* v = "";
    switch (type & 0xffff) {
        case 0x0003: v = "ENU"; break;            // LOCALE_SABBREVLANGNAME
        case 0x0059: v = "en"; break;             // LOCALE_SISO639LANGNAME
        case 0x005a: v = "US"; break;             // LOCALE_SISO3166CTRYNAME
        case 0x000e: v = "."; break;              // LOCALE_SDECIMAL
        case 0x000f: v = ","; break;              // LOCALE_STHOUSAND
        case 0x1004: v = "1252"; break;           // LOCALE_IDEFAULTANSICODEPAGE
        default: v = "";
    }
    uint32_t n = uint32_t(strlen(v)) + 1;
    if (size) strncpy(Str(buf), v, size);
    Return(c, n, 4);
}


// FindFirstFileExA(name, info level, data, search op, filter, flags) = FindFirstFileA(name, data) with 4 more args.
K(FindFirstFileExA) {
    W32(c->esp + 8, Arg(c, 2));
    k_FindFirstFileA(c);
    c->esp += 16;
}
// GetFinalPathNameByHandleW(file, buf, cch, flags): "\\?\C:\Game\..." of a file the guest opened.
K(GetFinalPathNameByHandleW) {
    File* f = FileOf(Arg(c, 0));
    if (!f) {
        SetLastError(ERROR_INVALID_HANDLE);
        Return(c, 0, 4);
        return;
    }
    std::string p = (Arg(c, 3) & 0xf) == 0 ? "\\\\?\\" + f->win_path : f->win_path;  // VOLUME_NAME_DOS = 0
    uint32_t n = uint32_t(p.size());
    if (Arg(c, 2) <= n) {
        Return(c, n + 1, 4);
        return;
    }
    for (uint32_t i = 0; i <= n; ++i) W16(Arg(c, 1) + 2 * i, uint16_t(uint8_t(p[i])));
    Return(c, n, 4);
}

const ImportDef kKernel32Bf2[] = {{"kernel32.dll", "GetFileInformationByHandle", k_GetFileInformationByHandle},
                                  {"kernel32.dll", "FindFirstFileExA", k_FindFirstFileExA},
                                  {"kernel32.dll", "GetFinalPathNameByHandleW", k_GetFinalPathNameByHandleW}};
ImportRegistrar g_kernel32_bf2(kKernel32Bf2);

#define E(name) {"kernel32.dll", #name, k_##name}

// ---- mafia2.exe: the wide (UTF-16) variants and the rest of what its CRT and engine import ----
// Wide strings are converted to UTF-8 (the host's file names) and handed to the ANSI implementations above, which
// treat them as opaque bytes; results go back as UTF-16.
std::string Wide(uint32_t a, int32_t n = -1) {
    std::string out;
    if (!a) return out;
    for (int32_t i = 0; n < 0 || i < n; ++i) {
        uint32_t ch = R16(a + 2 * uint32_t(i));
        if (n < 0 && !ch) break;
        if (ch >= 0xd800 && ch < 0xdc00 && (n < 0 || i + 1 < n)) {
            uint32_t lo = R16(a + 2 * uint32_t(i + 1));
            if (lo >= 0xdc00 && lo < 0xe000) {
                ch = 0x10000 + ((ch - 0xd800) << 10) + (lo - 0xdc00);
                ++i;
            }
        }
        if (ch < 0x80) {
            out += char(ch);
        } else if (ch < 0x800) {
            out += char(0xc0 | ch >> 6);
            out += char(0x80 | (ch & 0x3f));
        } else if (ch < 0x10000) {
            out += char(0xe0 | ch >> 12);
            out += char(0x80 | ((ch >> 6) & 0x3f));
            out += char(0x80 | (ch & 0x3f));
        } else {
            out += char(0xf0 | ch >> 18);
            out += char(0x80 | ((ch >> 12) & 0x3f));
            out += char(0x80 | ((ch >> 6) & 0x3f));
            out += char(0x80 | (ch & 0x3f));
        }
    }
    return out;
}
std::u16string ToUtf16(const std::string& s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = uint8_t(s[i++]);
        int extra = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : cp >= 0xc0 ? 1 : 0;
        cp &= extra == 3 ? 0x07 : extra == 2 ? 0x0f : extra == 1 ? 0x1f : 0x7f;
        for (; extra && i < s.size(); --extra) cp = cp << 6 | (uint8_t(s[i++]) & 0x3f);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += char16_t(0xd800 + (cp >> 10));
            out += char16_t(0xdc00 + (cp & 0x3ff));
        } else {
            out += char16_t(cp);
        }
    }
    return out;
}
// Writes s (with its terminator) into a guest buffer of `cap` UTF-16 units; returns the length without the
// terminator, or the size needed (with it) when it does not fit.
uint32_t PutWide(uint32_t buf, uint32_t cap, const std::string& s, bool* fits = nullptr) {
    std::u16string w = ToUtf16(s);
    bool ok = buf && cap > w.size();
    if (fits) *fits = ok;
    if (!ok) return uint32_t(w.size() + 1);
    for (size_t i = 0; i < w.size(); ++i) W16(buf + 2 * uint32_t(i), uint16_t(w[i]));
    W16(buf + 2 * uint32_t(w.size()), 0);
    return uint32_t(w.size());
}

// Calls an ANSI handler with the wide string arguments at `which` replaced by UTF-8 copies; `extra` dwords of the
// wide variant's arguments that the ANSI one does not have are popped afterwards.
void CallAnsi(Ctx* c, void (*ansi)(Ctx*), std::initializer_list<int> which, int extra = 0) {
    std::vector<std::pair<int, uint32_t>> saved;
    for (int i : which) {
        uint32_t w = Arg(c, i);
        if (!w) continue;
        uint32_t a = GuestStrdup(Wide(w).c_str());
        saved.push_back({i, w});
        W32(c->esp + 4 + 4 * uint32_t(i), a);
    }
    std::vector<uint32_t> temps;
    for (auto& [i, w] : saved) temps.push_back(Arg(c, i));
    uint32_t esp = c->esp;
    ansi(c);
    // The arguments are still in place below the popped return address: restore them for the caller's view.
    for (size_t k = 0; k < saved.size(); ++k) {
        W32(esp + 4 + 4 * uint32_t(saved[k].first), saved[k].second);
        HeapFree(temps[k]);
    }
    c->esp += 4 * uint32_t(extra);
}

K(GetStartupInfoA) {
    uint32_t si = Arg(c, 0);
    memset(Ptr<void>(si), 0, 68);
    W32(si, 68);
    Return(c, 0, 1);
}
K(GetCommandLineA) {
    static uint32_t line = GuestStrdup(g_command_line.c_str());
    Return(c, line);
}
K(GetStdHandle) { Return(c, IsStdHandle(4 * (0xfffffff6u - Arg(c, 0)) + 3) ? 4 * (0xfffffff6u - Arg(c, 0)) + 3 : 0, 1); }  // -10/-11/-12 -> 3/7/11
K(GetFileType) {
    uint32_t h = Arg(c, 0);
    Return(c, IsStdHandle(h) ? 2u : 1u, 1);  // FILE_TYPE_CHAR for the std handles, DISK otherwise
}
K(FlushConsoleInputBuffer) { Return(c, 1, 1); }
K(GetVersion) { Return(c, 7601u << 16 | 1u << 8 | 6u); }  // Windows 7 SP1
K(GetVersionExW) {
    uint32_t v = Arg(c, 0), size = R32(v);
    memset(Ptr<uint8_t>(v) + 4, 0, size > 4 ? size - 4 : 0);
    W32(v + 4, 6);
    W32(v + 8, 1);
    W32(v + 12, 7601);
    W32(v + 16, 2);  // VER_PLATFORM_WIN32_NT
    PutWide(v + 20, 128, "Service Pack 1");
    if (size >= 284) W16(v + 276, 1);
    Return(c, 1, 1);
}
K(SetLastError) {
    SetLastError(Arg(c, 0));
    Return(c, 0, 1);
}
K(InterlockedIncrement) { Return(c, GuestAtomic(Arg(c, 0), 0, 1u) + 1, 1); }
K(InterlockedExchangeAdd) { Return(c, GuestAtomic(Arg(c, 0), 0, Arg(c, 1)), 2); }
const bool g_zero_heap = SettingInt("zero_heap", 0) != 0;
uint32_t ZeroedAlloc(uint32_t size, bool zero) {
    uint32_t p = HeapAlloc(size ? size : 1);
    if (p && (zero || g_zero_heap)) memset(Ptr<void>(p), 0, size);  // zero_heap = 1: every allocation is zeroed (debug)
    return p;
}
void TagCallers(Ctx* c, uint32_t block) {  // return addresses found on the guest stack: what follows a call in the exe's code
    uint32_t callers[12];
    int n = 0;
    for (uint32_t a = c->esp; n < 12 && a < c->esp + 0x600 && a < c->stack_hi; a += 4) {
        const uint32_t r = R32(a);
        if (r < 0x401010 || r >= 0x1240000) continue;
        if (R8(r - 5) == 0xe8 || (R8(r - 6) == 0xff && R8(r - 5) == 0x15) || (R8(r - 2) == 0xff && (R8(r - 1) & 0x38) == 0x10) ||
            (R8(r - 3) == 0xff && (R8(r - 2) & 0x38) == 0x10)) callers[n++] = r;
    }
    HeapTag(block, callers, n);
}
K(HeapAlloc) {
    static const bool census = getenv("FOREST_HEAP_CENSUS") != nullptr;
    const uint32_t p = ZeroedAlloc(Arg(c, 2), Arg(c, 1) & 0x8u);  // HEAP_ZERO_MEMORY
    if (census && p) TagCallers(c, p);
    Return(c, p, 3);
}
K(LocalAlloc) { Return(c, ZeroedAlloc(Arg(c, 1), Arg(c, 0) & 0x40u), 2); }  // LMEM_ZEROINIT
K(LocalFree) {
    if (Arg(c, 0)) HeapFree(Arg(c, 0));
    Return(c, 0, 1);
}
K(GlobalAlloc) { Return(c, ZeroedAlloc(Arg(c, 1), Arg(c, 0) & 0x40u), 2); }  // GMEM_ZEROINIT; never moveable
K(GlobalLock) { Return(c, Arg(c, 0), 1); }
K(GlobalUnlock) { Return(c, 1, 1); }
K(GlobalFree) {
    if (Arg(c, 0)) HeapFree(Arg(c, 0));
    Return(c, 0, 1);
}
K(GlobalSize) { Return(c, Arg(c, 0) ? HeapSize(Arg(c, 0)) : 0, 1); }
K(GlobalMemoryStatusEx) {
    uint32_t m = Arg(c, 0);
    uint64_t phys = uint64_t(sysconf(_SC_PHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE));
#ifdef __APPLE__
    uint64_t avail = M2AvailPhysBytes();
#else
    uint64_t avail = uint64_t(sysconf(_SC_AVPHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE));
#endif
    W32(m + 4, phys ? uint32_t(100 - avail * 100 / phys) : 0);
    auto w64 = [&](uint32_t off, uint64_t v) { W32(m + off, uint32_t(v)); W32(m + off + 4, uint32_t(v >> 32)); };
    w64(8, phys);
    w64(16, avail);
    w64(24, phys);
    w64(32, avail);
    w64(40, kUserSpaceEnd);
    w64(48, 0xc0000000ull);
    w64(56, 0);
    Return(c, 1, 1);
}
K(GetSystemInfo) {
    uint32_t si = Arg(c, 0);
    memset(Ptr<void>(si), 0, 36);
    static const unsigned cores = getenv("FOREST_CPUS") ? unsigned(atoi(getenv("FOREST_CPUS"))) : std::min(3u, std::thread::hardware_concurrency());  // two job workers: more of them cost more to wake than they bring
    unsigned n = cores;
    if (n == 0 || n > 32) n = n ? 32 : 4;
    W32(si + 4, 4096);
    W32(si + 8, 0x00010000u);
    W32(si + 12, kUserSpaceEnd - 1);
    W32(si + 16, n == 32 ? 0xffffffffu : (1u << n) - 1);
    W32(si + 20, n);
    W32(si + 24, 586);  // PROCESSOR_INTEL_PENTIUM
    W32(si + 28, 0x10000);
    W16(si + 32, 6);
    Return(c, 0, 1);
}
K(SetPriorityClass) { Return(c, 1, 2); }
K(GetPriorityClass) { Return(c, 0x20, 1); }  // NORMAL_PRIORITY_CLASS
K(GetThreadPriority) { Return(c, 0, 1); }
K(SetProcessAffinityMask) { Return(c, 1, 2); }
K(SetThreadIdealProcessor) { Return(c, 0, 2); }
K(SetThreadExecutionState) { Return(c, 0x80000000u, 1); }
void PutComputerName(uint32_t buf, uint32_t size_ptr) {
    const char* name = "SPORE";
    uint32_t cap = R32(size_ptr);
    if (cap > strlen(name)) strcpy(Str(buf), name);
    W32(size_ptr, uint32_t(strlen(name)));
}
K(GetComputerNameA) {
    PutComputerName(Arg(c, 0), Arg(c, 1));
    Return(c, 1, 2);
}
K(GetComputerNameExA) {
    PutComputerName(Arg(c, 1), Arg(c, 2));
    Return(c, 1, 3);
}
K(OpenProcess) { Return(c, kCurrentProcess, 3); }  // the game only ever opens itself
K(GetProcessTimes) {
    uint64_t now = NowFileTime();
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    uint64_t user = uint64_t(ts.tv_sec) * 10000000u + uint64_t(ts.tv_nsec) / 100u;
    uint64_t vals[4] = {now, 0, 0, user};
    for (int i = 0; i < 4; ++i) {
        if (!Arg(c, 1 + i)) continue;
        W32(Arg(c, 1 + i), uint32_t(vals[i]));
        W32(Arg(c, 1 + i) + 4, uint32_t(vals[i] >> 32));
    }
    Return(c, 1, 5);
}
K(DuplicateHandle) {
    // Pseudo handles (GetCurrentThread/Process) stay what they are; real ones are shared, not copied.
    uint32_t src = Arg(c, 1), dst = Arg(c, 3);
    KObject* o = src == kCurrentThread ? static_cast<KObject*>(tl_thread) : HandleObject(src);
    if (o) {  // a handle of its own: closing one leaves the other valid
        {
            std::lock_guard<std::mutex> lock(g_kernel_mutex);
            ++o->refs;
        }
        const bool close = (Arg(c, 6) & 1) && src != kCurrentThread;  // DUPLICATE_CLOSE_SOURCE
        src = NewHandle(o);
        if (close) CloseKernelHandle(Arg(c, 1));
    }
    if (dst) W32(dst, src);
    Return(c, 1, 7);
}
K(SleepEx) {
    uint32_t ms = Arg(c, 0);
    if (!Arg(c, 1)) {
        CallAnsi(c, k_Sleep, {}, 1);
        c->eax = 0;
        return;
    }
    uint32_t r = AlertableWait(ms, [](uint32_t slice) {
        if (!slice) { std::this_thread::yield(); return 0x102u; }
        return WaitMultiple(0, 0, false, slice, true);
    });
    Return(c, r == kWaitIoCompletion ? r : 0, 2);
}
K(QueueUserAPC) {
    uint32_t fn = Arg(c, 0), h = Arg(c, 1), data = Arg(c, 2);
    uint32_t tid = 0;
    if (h == kCurrentThread) tid = CurrentTid();
    else if (KObject* o = HandleObject(h); o && o->type == KType::Thread) tid = static_cast<Thread*>(o)->id;
    if (!tid) {
        Return(c, 0, 3);
        return;
    }
    KWake wake;
    KernelLock lock;
    Apcs& a = g_apcs[tid];
    a.list.push_back({fn, data});
    if (a.waiter && a.waiter->waiting && a.waiter->alertable) HandOver(*a.waiter, wake);
    Return(c, 1, 3);
}
K(WaitForMultipleObjectsEx) {
    uint32_t n = Arg(c, 0), handles = Arg(c, 1), ms = Arg(c, 3);
    bool all = Arg(c, 2) != 0;
    if (!Arg(c, 4)) {
        Return(c, WaitMultiple(n, handles, all, ms), 5);
        return;
    }
    Return(c, AlertableWait(ms, [&](uint32_t slice) { return WaitMultiple(n, handles, all, slice, true); }), 5);
}
K(ReleaseMutex) {
    KObject* o = HandleObject(Arg(c, 0));
    if (!o || o->type != KType::Mutex) {
        Return(c, 0, 1);
        return;
    }
    auto* m = static_cast<Mutex*>(o);
    KWake wake;
    std::lock_guard<std::mutex> lock(g_kernel_mutex);
    if (m->owner != CurrentTid()) {
        Return(c, 0, 1);
        return;
    }
    if (--m->recursion == 0) {
        m->owner = 0;
        m->Notify(wake);
        g_kernel_cv.notify_all();
    }
    Return(c, 1, 1);
}
K(InitializeCriticalSectionAndSpinCount) {
    CallAnsi(c, k_InitializeCriticalSection, {}, 1);
    c->eax = 1;
}
K(VirtualQuery) {
    uint32_t addr = Arg(c, 0), mbi = Arg(c, 1);
    if (addr >= kUserSpaceEnd) {  // above the user address space
        SetLastError(87);        // ERROR_INVALID_PARAMETER
        Return(c, 0, 3);
        return;
    }
    uint32_t page = addr & ~0xfffu;
    GuestThread* t = CurrentThread();
    uint32_t alloc = page, region = 0x1000, protect = 0x04, state = 0x1000, type = 0x20000;  // RW, COMMIT, PRIVATE
    auto in_image = [&](const LoadedImage& im) { return im.base && addr >= im.base && addr < im.base + im.size; };
    if (t && addr >= t->stack_lo && addr < t->stack_hi) {
        alloc = t->stack_lo;  // the CRT and engines find their stack size from AllocationBase
        region = t->stack_hi - page;
    } else if (in_image(g_engine) || ExtraImageAt(addr)) {
        const LoadedImage& im = in_image(g_engine) ? g_engine : *ExtraImageAt(addr);
        alloc = im.base;
        // One region per section: Mono's collector finds its static roots by their protection.
        const uint32_t nt = im.base + R32(im.base + 0x3c), count = R16(nt + 6), first = nt + 24 + R16(nt + 20);
        protect = 0x02;  // PAGE_READONLY: the headers
        uint32_t end = count ? im.base + R32(first + 12) : im.base + im.size;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t h = first + 40 * i, start = im.base + R32(h + 12), flags = R32(h + 36);
            if (page < start) break;
            end = i + 1 < count ? im.base + R32(h + 40 + 12) : im.base + im.size;
            protect = flags & 0x20000000 ? (flags & 0x80000000 ? 0x40 : 0x20) : (flags & 0x80000000 ? 0x04 : 0x02);
        }
        region = end - page;
        type = 0x1000000;  // MEM_IMAGE
    } else {
        uint32_t s, e;
        int kind = GuestRegionInfo(addr, &s, &e);
        if (kind == 1) {
            alloc = s;
            page = page < s ? s : page;
            region = e - page;
        } else if (kind == 0) {  // free arena memory (Detours looks for it for its trampolines)
            alloc = 0;
            page = page < s ? s : page;
            region = e - page;
            state = 0x10000;  // MEM_FREE
            protect = 0x01;   // PAGE_NOACCESS
            type = 0;
        } else {
            alloc = 0;
            region = e - page;
            state = 0x2000;  // MEM_RESERVE: never handed out
            protect = 0x01;
            type = 0x20000;
        }
    }
    W32(mbi, page);
    W32(mbi + 4, alloc);
    W32(mbi + 8, state == 0x10000 ? 0 : protect);
    W32(mbi + 12, region);
    W32(mbi + 16, state);
    W32(mbi + 20, state == 0x1000 ? protect : 0);
    W32(mbi + 24, type);
    Return(c, 28, 3);
}
K(GetSystemTime) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    struct tm t;
    gmtime_r(&tv.tv_sec, &t);
    WriteSystemTime(Arg(c, 0), t, int(tv.tv_usec / 1000));
    Return(c, 0, 1);
}
K(SystemTimeToFileTime) {
    uint32_t st = Arg(c, 0);
    struct tm t {};
    t.tm_year = int(R16(st)) - 1900;
    t.tm_mon = int(R16(st + 2)) - 1;
    t.tm_mday = int(R16(st + 6));
    t.tm_hour = int(R16(st + 8));
    t.tm_min = int(R16(st + 10));
    t.tm_sec = int(R16(st + 12));
    int64_t secs = int64_t(timegm(&t));
    uint64_t ft = uint64_t(secs + 11644473600ll) * 10000000u + uint64_t(R16(st + 14)) * 10000u;
    W32(Arg(c, 1), uint32_t(ft));
    W32(Arg(c, 1) + 4, uint32_t(ft >> 32));
    Return(c, 1, 2);
}
K(GetSystemDefaultLCID) { Return(c, 1033); }
K(GetLocaleInfoW) {
    uint32_t buf = Arg(c, 2), size = Arg(c, 3);
    uint32_t tmp = HeapAlloc(256);
    uint32_t orig = buf;
    W32(c->esp + 12, tmp);
    W32(c->esp + 16, 256);
    uint32_t esp = c->esp;
    k_GetLocaleInfoA(c);
    W32(esp + 12, orig);
    W32(esp + 16, size);
    uint32_t n = c->eax;
    if (n) {
        std::string v(Str(tmp));
        bool fits;
        uint32_t r = PutWide(buf, size, v, &fits);
        c->eax = size == 0 ? r : fits ? r + 1 : 0;
    }
    HeapFree(tmp);
}
K(CompareStringW) {
    uint32_t flags = Arg(c, 1);
    int32_t n1 = int32_t(Arg(c, 3)), n2 = int32_t(Arg(c, 5));
    std::u16string a = ToUtf16(Wide(Arg(c, 2), n1)), b = ToUtf16(Wide(Arg(c, 4), n2));
    if (n1 < 0 && !a.empty() && a.back() == 0) a.pop_back();
    if (n2 < 0 && !b.empty() && b.back() == 0) b.pop_back();
    if (flags & 1) {  // NORM_IGNORECASE
        for (auto& ch : a) ch = char16_t(towlower(ch));
        for (auto& ch : b) ch = char16_t(towlower(ch));
    }
    int r = a.compare(b);
    Return(c, r < 0 ? 1u : r == 0 ? 2u : 3u, 6);  // CSTR_LESS_THAN / EQUAL / GREATER_THAN
}
K(LCMapStringW) {
    uint32_t flags = Arg(c, 1), src = Arg(c, 2), dst = Arg(c, 4), cap = Arg(c, 5);
    int32_t n = int32_t(Arg(c, 3));
    if (n < 0) {
        n = 0;
        while (R16(src + 2 * uint32_t(n))) ++n;
        ++n;
    }
    if (cap == 0) {
        Return(c, uint32_t(n), 6);
        return;
    }
    int32_t m = n < int32_t(cap) ? n : int32_t(cap);
    for (int32_t i = 0; i < m; ++i) {
        uint16_t ch = R16(src + 2 * uint32_t(i));
        if (flags & 0x100) ch = uint16_t(towlower(ch));  // LCMAP_LOWERCASE
        if (flags & 0x200) ch = uint16_t(towupper(ch));  // LCMAP_UPPERCASE
        W16(dst + 2 * uint32_t(i), ch);
    }
    Return(c, uint32_t(m), 6);
}
K(WideCharToMultiByte) {
    uint32_t cp = Arg(c, 0), src = Arg(c, 2), out = Arg(c, 4), cap = Arg(c, 5);
    int32_t n = int32_t(Arg(c, 3));
    std::string s;
    if (cp == 65001) {
        s = Wide(src, n);
        if (n < 0) s += '\0';
    } else {  // CP_ACP: Latin-1, the subset MultiByteToWideChar maps back
        for (int32_t i = 0;; ++i) {
            if (n >= 0 && i >= n) break;
            uint16_t ch = R16(src + 2 * uint32_t(i));
            s += ch < 0x100 ? char(ch) : '?';
            if (n < 0 && !ch) break;
        }
    }
    if (cap == 0) {
        Return(c, uint32_t(s.size()), 8);
        return;
    }
    uint32_t m = uint32_t(s.size()) < cap ? uint32_t(s.size()) : cap;
    memcpy(Str(out), s.data(), m);
    Return(c, m, 8);
}
K(CreateFileW) { CallAnsi(c, k_CreateFileA, {0}); }
K(GetFileAttributesW) {
    // Windows rejects wildcard characters with ERROR_INVALID_NAME; the CRT's startup probes GetFileAttributesW(L"?") for that
    // error to learn whether the wide API really exists (otherwise it falls back to ANSI-only unicows wrappers).
    std::string name = WideToUtf8(Arg(c, 0));
    if (name.find_first_of("?*") != std::string::npos && name.rfind("\\\\?\\", 0) != 0) {
        SetLastError(123);  // ERROR_INVALID_NAME
        Return(c, 0xffffffffu, 1);
        return;
    }
    CallAnsi(c, k_GetFileAttributesA, {0});
}
K(SetFileAttributesW) { CallAnsi(c, k_SetFileAttributesA, {0}); }
K(DeleteFileW) { CallAnsi(c, k_DeleteFileA, {0}); }
K(CreateDirectoryW) { CallAnsi(c, k_CreateDirectoryA, {0}); }
K(RemoveDirectoryW) { CallAnsi(c, k_RemoveDirectoryA, {0}); }
K(CopyFileW) { CallAnsi(c, k_CopyFileA, {0, 1}); }
K(MoveFileW) {  // Mono's File.Move: a save over an older one, by way of a second file
    if (struct stat st; stat(HostPath(WideToUtf8(Arg(c, 1)).c_str()).c_str(), &st) == 0) { SetLastError(183); Return(c, 0, 2); return; }  // ERROR_ALREADY_EXISTS
    CallAnsi(c, k_MoveFileA, {0, 1});
}
K(MoveFileExW) {
    // MOVEFILE_REPLACE_EXISTING: rename() replaces anyway.
    CallAnsi(c, k_MoveFileA, {0, 1}, 1);
}
K(LoadLibraryW) { CallAnsi(c, k_LoadLibraryA, {0}); }
K(GetModuleHandleW) { CallAnsi(c, k_GetModuleHandleA, {0}); }
K(GetModuleFileNameW) {
    std::string p = ModulePath(Arg(c, 0));
    uint32_t buf = Arg(c, 1), size = Arg(c, 2);
    bool fits;
    uint32_t n = PutWide(buf, size, p, &fits);
    Return(c, fits ? n : size, 3);
}
// WIN32_FIND_DATAA (320 bytes) -> WIN32_FIND_DATAW (592): the header is the same, the names widen.
void WidenFindData(uint32_t a, uint32_t w) {
    memcpy(Ptr<void>(w), Ptr<void>(a), 44);
    PutWide(w + 44, 260, Str(a + 44));
    PutWide(w + 564, 14, Str(a + 304));
}
K(FindFirstFileW) {
    uint32_t out = Arg(c, 1), tmp = HeapAlloc(320);
    W32(c->esp + 8, tmp);
    uint32_t esp = c->esp;
    CallAnsi(c, k_FindFirstFileA, {0});
    W32(esp + 8, out);
    if (c->eax != kInvalidHandle) WidenFindData(tmp, out);
    HeapFree(tmp);
}
K(FindFirstFileExW) {  // (name, level, data, op, filter, flags): the level and filter only narrow the answer
    const uint32_t out = Arg(c, 2);
    W32(c->esp + 8, out);
    k_FindFirstFileW(c);
    c->esp += 16;
}
K(FindNextFileW) {
    uint32_t out = Arg(c, 1), tmp = HeapAlloc(320);
    W32(c->esp + 8, tmp);
    uint32_t esp = c->esp;
    k_FindNextFileA(c);
    W32(esp + 8, out);
    if (c->eax) WidenFindData(tmp, out);
    HeapFree(tmp);
}
K(GetFullPathNameW) {
    std::string full = FullGuestPath(Wide(Arg(c, 0)).c_str());
    uint32_t size = Arg(c, 1), buf = Arg(c, 2), part = Arg(c, 3);
    bool fits;
    uint32_t n = PutWide(buf, size, full, &fits);
    if (fits && part) {
        std::u16string w = ToUtf16(full.substr(0, full.find_last_of('\\') + 1));
        W32(part, buf + 2 * uint32_t(w.size()));
    }
    Return(c, n, 4);
}
K(GetLongPathNameW) {
    std::string p = Wide(Arg(c, 0));
    bool fits;
    uint32_t n = PutWide(Arg(c, 1), Arg(c, 2), p, &fits);
    Return(c, n, 3);
}
K(GetVolumePathNameW) {
    bool fits;
    PutWide(Arg(c, 1), Arg(c, 2), "C:\\", &fits);
    Return(c, fits ? 1 : 0, 3);
}
K(GetSystemDirectoryW) { Return(c, PutWide(Arg(c, 0), Arg(c, 1), "C:\\Windows\\System32"), 2); }
K(GetWindowsDirectoryW) { Return(c, PutWide(Arg(c, 0), Arg(c, 1), "C:\\Windows"), 2); }
K(GetTempPathW) {
    mkdir(HostPath("C:\\Temp").c_str(), 0755);
    Return(c, PutWide(Arg(c, 1), Arg(c, 0), "C:\\Temp\\"), 2);
}
K(GetVolumeInformationW) {
    uint32_t name = Arg(c, 1), name_size = Arg(c, 2), fs = Arg(c, 6), fs_size = Arg(c, 7);
    uint32_t tname = name ? HeapAlloc(256) : 0, tfs = fs ? HeapAlloc(256) : 0;
    W32(c->esp + 8, tname);
    W32(c->esp + 12, tname ? 256 : 0);
    W32(c->esp + 28, tfs);
    W32(c->esp + 32, tfs ? 256 : 0);
    uint32_t esp = c->esp;
    CallAnsi(c, k_GetVolumeInformationA, {0});
    W32(esp + 8, name);
    W32(esp + 12, name_size);
    W32(esp + 28, fs);
    W32(esp + 32, fs_size);
    if (c->eax) {
        if (name) PutWide(name, name_size, Str(tname));
        if (fs) PutWide(fs, fs_size, Str(tfs));
    }
    if (tname) HeapFree(tname);
    if (tfs) HeapFree(tfs);
}
K(CancelIo) { Return(c, 1, 1); }
// Directory change notifications: not available (the game then rescans on its own schedule).
K(FindFirstChangeNotificationW) {
    SetLastError(ERROR_NOT_SUPPORTED);
    Return(c, kInvalidHandle, 3);
}
K(FindNextChangeNotification) { Return(c, 0, 1); }
K(FindCloseChangeNotification) { Return(c, 1, 1); }
K(EnumResourceNamesA) {
    Log("EnumResourceNamesA(type %08x): no resources", Arg(c, 1));
    SetLastError(ERROR_RESOURCE_TYPE_NOT_FOUND);
    Return(c, 0, 4);
}
std::map<std::string, std::string> g_env;  // SetEnvironmentVariableA; under g_env_mutex
std::mutex g_env_mutex;
K(SetEnvironmentVariableA) {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    if (Arg(c, 1)) g_env[Str(Arg(c, 0))] = Str(Arg(c, 1));
    else g_env.erase(Str(Arg(c, 0)));
    Return(c, 1, 2);
}
K(GetEnvironmentVariableA) {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    auto it = g_env.find(Str(Arg(c, 0)));
    if (it == g_env.end()) {
        SetLastError(ERROR_ENVVAR_NOT_FOUND);
        Return(c, 0, 3);
        return;
    }
    uint32_t buf = Arg(c, 1), size = Arg(c, 2);
    if (it->second.size() + 1 > size) {
        Return(c, uint32_t(it->second.size() + 1), 3);
        return;
    }
    strcpy(Str(buf), it->second.c_str());
    Return(c, uint32_t(it->second.size()), 3);
}

K(CreateSemaphoreW) { k_CreateSemaphoreA(c); }  // names are ignored: one process
K(CreateMutexW) { k_CreateMutexA(c); }
K(WaitForSingleObjectEx) {
    const uint32_t h = Arg(c, 0), ms = Arg(c, 1), alertable = Arg(c, 2);
    const uint32_t slot = c->esp + 4;
    if (!alertable) { k_WaitForSingleObject(c); c->esp += 4; return; }
    W32(slot + 8, h);  // a one-element handle array in the argument area
    const uint32_t r = AlertableWait(ms, [&](uint32_t slice) { return WaitMultiple(1, slot + 8, false, slice, true); });
    Return(c, r, 3);
}
K(OpenThread) {
    Return(c, tl_thread && Arg(c, 2) == tl_thread->id ? (++tl_thread->refs, NewHandle(tl_thread)) : 0, 3);
}
// Views are private copies of the file: enough for the read-only mappings of assemblies.
struct Mapping : KObject {
    Mapping() : KObject(KType::Module) {}
    ~Mapping() override { if (fd >= 0) close(fd); }
    int fd = -1;
    uint64_t size = 0;
};
K(CreateFileMappingW) {
    auto* m = new Mapping();
    m->size = (uint64_t(Arg(c, 3)) << 32) | Arg(c, 4);
    if (File* f = Arg(c, 0) == kInvalidHandle ? nullptr : FileOf(Arg(c, 0))) {
        struct stat st{};
        m->fd = dup(f->fd);
        if (!m->size && fstat(m->fd, &st) == 0) m->size = uint64_t(st.st_size);
        if (!m->size) { delete m; SetLastError(1006); Return(c, 0, 6); return; }  // ERROR_FILE_INVALID
    }
    Return(c, NewHandle(m), 6);
}
K(CreateFileMappingA) { k_CreateFileMappingW(c); }
K(MapViewOfFile) {
    auto* m = dynamic_cast<Mapping*>(HandleObject(Arg(c, 0)));
    if (!m) { SetLastError(ERROR_INVALID_HANDLE); Return(c, 0, 5); return; }
    const uint64_t at = (uint64_t(Arg(c, 2)) << 32) | Arg(c, 3);
    const uint32_t n = Arg(c, 4) ? Arg(c, 4) : uint32_t(m->size - at);
    const uint32_t a = PageAlloc(n);
    for (uint64_t k = 0; a && m->fd >= 0 && k < n;) {
        const ssize_t r = pread(m->fd, Ptr<uint8_t>(a) + k, n - k, off_t(at + k));
        if (r <= 0) break;
        k += uint64_t(r);
    }
    Return(c, a, 5);
}
K(UnmapViewOfFile) { PageFree(Arg(c, 0)); Return(c, 1, 1); }
K(GetFileAttributesExW) {
    struct stat st;
    if (stat(HostPath(Wide(Arg(c, 0)).c_str()).c_str(), &st) != 0) { SetLastError(ERROR_FILE_NOT_FOUND); Return(c, 0, 3); return; }
    const uint32_t d = Arg(c, 2);
    const uint64_t ft = ToFileTime(st.st_mtim);
    W32(d, Attributes(st)); W64(d + 4, ft); W64(d + 12, ft); W64(d + 20, ft);
    W32(d + 28, uint32_t(uint64_t(st.st_size) >> 32)); W32(d + 32, uint32_t(st.st_size));
    Return(c, 1, 3);
}
K(GetCurrentDirectoryW) { Return(c, PutWide(Arg(c, 1), Arg(c, 0), GuestCurrentDir()), 2); }
K(SetCurrentDirectoryW) { SetGuestCurrentDir(FullGuestPath(Wide(Arg(c, 0)).c_str())); Return(c, 1, 1); }
K(GetEnvironmentVariableW) {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    auto it = g_env.find(Wide(Arg(c, 0)));
    if (it == g_env.end()) { SetLastError(ERROR_ENVVAR_NOT_FOUND); Return(c, 0, 3); return; }
    const uint32_t need = uint32_t(ToUtf16(it->second).size()) + 1;
    if (need > Arg(c, 2)) { Return(c, need, 3); return; }
    PutWide(Arg(c, 1), Arg(c, 2), it->second);
    Return(c, need - 1, 3);
}
K(SetEnvironmentVariableW) {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    if (Arg(c, 1)) g_env[Wide(Arg(c, 0))] = Wide(Arg(c, 1)); else g_env.erase(Wide(Arg(c, 0)));
    Return(c, 1, 2);
}
K(GetEnvironmentStringsW) {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    std::u16string all;
    for (auto& [k, v] : g_env) { all += ToUtf16(k + "=" + v); all += char16_t(0); }
    all += char16_t(0); all += char16_t(0);
    const uint32_t a = native::HeapAlloc(uint32_t(all.size() * 2));
    memcpy(Ptr<void>(a), all.data(), all.size() * 2);
    Return(c, a);
}
K(LoadLibraryExW) { k_LoadLibraryW(c); c->esp += 8; }
K(SetFilePointerEx) {
    File* f = FileOf(Arg(c, 0));
    if (!f) { SetLastError(ERROR_INVALID_HANDLE); Return(c, 0, 5); return; }
    const off_t at = lseek(f->fd, off_t((uint64_t(Arg(c, 2)) << 32) | Arg(c, 1)), int(Arg(c, 4)));
    if (at >= 0 && Arg(c, 3)) W64(Arg(c, 3), uint64_t(at));
    Return(c, at >= 0, 5);
}
K(ReplaceFileW) {
    Return(c, rename(HostPath(Wide(Arg(c, 1)).c_str()).c_str(), HostPath(Wide(Arg(c, 0)).c_str()).c_str()) == 0, 6);
}
K(PathFileExistsW) { struct stat st; Return(c, stat(HostPath(Wide(Arg(c, 0)).c_str()).c_str(), &st) == 0, 1); }
K(GetCommandLineW) {
    static uint32_t line = [] {
        const std::u16string w = ToUtf16(g_command_line);
        const uint32_t a = native::HeapAlloc(uint32_t(w.size() + 1) * 2);
        memcpy(Ptr<void>(a), w.c_str(), (w.size() + 1) * 2);
        return a;
    }();
    Return(c, line);
}
#undef K

const ImportDef kKernel32[] = {
    E(GetStartupInfoA), E(GetCommandLineA), E(GetStdHandle), E(GetFileType), E(FlushConsoleInputBuffer), E(GetVersion), E(GetVersionExW), E(SetLastError), E(InterlockedIncrement), E(InterlockedExchangeAdd), E(HeapAlloc), E(LocalAlloc), E(LocalFree), E(GlobalAlloc), E(GlobalLock), E(GlobalUnlock), E(GlobalFree), E(GlobalSize), E(GlobalMemoryStatusEx), E(GetSystemInfo), E(SetPriorityClass), E(GetPriorityClass), E(GetThreadPriority), E(SetProcessAffinityMask), E(SetThreadIdealProcessor), E(SetThreadExecutionState), E(GetComputerNameA), E(GetComputerNameExA), E(OpenProcess), E(GetProcessTimes), E(DuplicateHandle), E(SleepEx), E(QueueUserAPC), E(WaitForMultipleObjectsEx), E(ReleaseMutex), E(InitializeCriticalSectionAndSpinCount), E(VirtualQuery), E(GetSystemTime), E(SystemTimeToFileTime), E(GetSystemDefaultLCID), E(GetLocaleInfoW), E(CompareStringW), E(LCMapStringW), E(WideCharToMultiByte), E(CreateFileW), E(GetFileAttributesW), E(SetFileAttributesW), E(DeleteFileW), E(CreateDirectoryW), E(RemoveDirectoryW), E(CopyFileW), E(MoveFileW), E(MoveFileExW), E(LoadLibraryW), E(GetModuleHandleW), E(GetModuleFileNameW), E(FindFirstFileW), E(FindFirstFileExW), E(FindNextFileW), E(GetFullPathNameW), E(GetLongPathNameW), E(GetVolumePathNameW), E(GetSystemDirectoryW), E(GetWindowsDirectoryW), E(GetTempPathW), E(GetVolumeInformationW), E(CancelIo), E(FindFirstChangeNotificationW), E(FindNextChangeNotification), E(FindCloseChangeNotification), E(EnumResourceNamesA), E(SetEnvironmentVariableA), E(GetEnvironmentVariableA),
    {"fmod.dll", "SetSoftwareChannels", k_SetSoftwareChannels},
    {"fmod.dll", "StudioInitialize", k_StudioInitialize},
    E(GetCurrentProcessId), E(GetCurrentThreadId), E(GetCurrentProcess), E(GetCurrentThread), E(GetTickCount),
    E(QueryPerformanceCounter), E(QueryPerformanceFrequency), E(GetSystemTimeAsFileTime), E(GetLocalTime),
    E(GetTimeZoneInformation), E(InterlockedCompareExchange), E(InterlockedExchange), E(InterlockedDecrement),
    E(VirtualAlloc), E(VirtualFree), E(GetProcessHeap), E(HeapFree), E(GlobalMemoryStatus), E(GetModuleHandleA),
    E(LoadLibraryA), E(FreeLibrary), E(GetProcAddress), E(GetModuleFileNameA), E(GetVersionExA),
    E(IsDebuggerPresent), E(SetErrorMode), E(UnhandledExceptionFilter),
    E(OutputDebugStringA), E(RaiseException), E(TerminateProcess), E(GetLastError), E(FormatMessageA),
    E(CreateThread), E(ResumeThread), E(SuspendThread), E(GetThreadContext), E(SetThreadPriority), E(SetThreadAffinityMask),
    E(GetProcessAffinityMask), E(GetExitCodeThread), E(TerminateThread), E(ExitThread), E(Sleep),
    E(ConvertThreadToFiber), E(CreateFiber), E(SwitchToFiber), E(DeleteFiber), E(ConvertFiberToThread),
    E(TlsAlloc), E(TlsFree), E(TlsGetValue), E(TlsSetValue), E(InitializeCriticalSection),
    E(DeleteCriticalSection), E(EnterCriticalSection), E(LeaveCriticalSection), E(TryEnterCriticalSection),
    E(CreateEventA), E(CreateEventW), E(SetEvent), E(ResetEvent), E(CreateSemaphoreA), E(ReleaseSemaphore), E(CreateMutexA),
    E(WaitForSingleObject), E(WaitForMultipleObjects), E(CloseHandle), E(CreateFileA), E(ReadFile), E(WriteFile),
    E(SetFilePointer), E(GetFileSize), E(SetEndOfFile), E(FlushFileBuffers), E(GetFileTime), E(CompareFileTime),
    E(DeleteFileA), E(MoveFileA), E(CopyFileA), E(GetFileAttributesA), E(SetFileAttributesA), E(CreateDirectoryA),
    E(RemoveDirectoryA), E(FindFirstFileA), E(FindNextFileA), E(FindClose), E(GetFullPathNameA),
    E(GetCurrentDirectoryA), E(SetCurrentDirectoryA), E(GetDriveTypeA), E(GetLogicalDrives),
    E(GetVolumeInformationA), E(GetDiskFreeSpaceExA), E(GetDiskFreeSpaceExW), E(GetModuleHandleExW), E(DeviceIoControl), E(OpenFile), E(MultiByteToWideChar),
    E(lstrlenW), E(GetACP), E(GetThreadLocale), E(GetSystemDefaultLangID), E(GetLocaleInfoA),
    E(LoadLibraryExW), E(SetFilePointerEx), E(ReplaceFileW), E(GetCommandLineW), {"shlwapi.dll", "PathFileExistsW", k_PathFileExistsW},
    E(CreateSemaphoreW), E(CreateMutexW), E(WaitForSingleObjectEx), E(OpenThread), E(CreateFileMappingW), E(CreateFileMappingA),
    E(MapViewOfFile), E(UnmapViewOfFile), E(GetFileAttributesExW), E(GetCurrentDirectoryW), E(SetCurrentDirectoryW),
    E(GetEnvironmentVariableW), E(SetEnvironmentVariableW), E(GetEnvironmentStringsW),
};
#undef E
ImportRegistrar g_kernel32(kKernel32);


}  // namespace

uint32_t MonoExport(const char* name) {
    ExtraDll* e = ExtraByModule(0x10000000);
    return e ? FindExport(e->img, name) : 0;
}
void InstallStackSignal() {
    g_stack_thread = CurrentTid();
    signal(SIGUSR1, [](int) { g_stack_request = 1; });
}

void KObject::Notify(KWake& wake) {
    for (size_t i = 0; i < waiters.size();) if (!HandOver(*waiters[i], wake)) ++i;
}

// SetEvent for host code (dsound.cpp position notifications): signals an event handle from any host thread.
void SignalEventHandle(uint32_t handle) {
    auto* e = static_cast<Event*>(HandleObject(handle));
    KWake wake;
    std::lock_guard<std::mutex> lock(g_kernel_mutex);
    if (e && e->type == KType::Event) {
        e->state = true;
        e->Notify(wake);
    }
}

// _beginthreadex (msvcrt.cpp): CreateThread's arguments in the same order, but cdecl (the caller pops them).
void BeginThreadEx(Ctx* c) {
    k_CreateThread(c);
    c->esp -= 24;
}
// The _wstat-style helpers of the CRT use the same conversion as the wide kernel32 functions.
std::string WideToUtf8(uint32_t a, int32_t n) { return Wide(a, n); }
uint32_t PutWideString(uint32_t buf, uint32_t cap, const std::string& s) { return PutWide(buf, cap, s); }

void SetGuestEnv(const char* name, const char* value) {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    g_env[name] = value;
}
bool LoadGuestExe(const char* path) { return LoadImage(HostPath(path).c_str(), &g_engine); }
uint32_t GuestExeEntry() { return g_engine.entry; }
uint32_t LoadGuestLibrary(const char* path) { return LoadExtraDll(path); }
uint32_t ExtraDllExport(const char* dll, const char* name) { return ExtraDllExportImpl(dll, name); }
// Import resolution of the loader: exports of recompiled extra images are bound directly (0: not such an image).
uint32_t ExtraDllImport(const char* dll, const char* name) {
    return ExtraByName(LowerName(dll)) || !HasImport(dll, name) ? ExtraDllExportImpl(dll, name) : 0;
}

}  // namespace native
