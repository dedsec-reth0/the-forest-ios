// Host process for the first stage: Unity's own mono.dll (x86) with no JIT memory and no graphics.
//   forest-host mono <assembly.dll>        lists its methods
//   forest-host mono <assembly.dll> <Namespace.Class> <method> [arguments...]
//   forest-host player [options...]          runs TheForest32.exe -batchmode -nographics (FOREST_GRAPHICS=1: without these two)
// The game folder is FOREST_GAME (default ~/TheForest-data/game).
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "guest.h"
#include "win.h"

namespace native {
void HeapCheck(const char* when);  // heapcheck.cpp
const char* g_game_dir = nullptr;
const char* g_data_dir = nullptr;
std::string g_command_line = "\"C:\\Game\\TheForest32.exe\" -batchmode -nographics";
void InitRuntime();
void AdoptMainThread();
uint32_t LoadGuestLibrary(const char* path);  // kernel32.cpp
bool LoadGuestExe(const char* path);
uint32_t GuestExeEntry();
void InstallStackSignal();
void HitchStart();  // hitch.cpp
void OpenGraphics();  // graphics.cpp
void HookUnityLog();
void SetGuestEnv(const char* name, const char* value);

void Log(const char* fmt, ...) {
    static std::mutex m;
    static const auto t0 = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m);
    static size_t written = 0;  // an evening's play stays a file that can be sent
    if (written > (16u << 20) && strncmp(fmt, "play:", 5) && strncmp(fmt, "state:", 6) && strncmp(fmt, "perf: GPU", 9) && strncmp(fmt, "FATAL", 5) && strncmp(fmt, "app:", 4)) return;
    written += 10;
    fprintf(stderr, "%8.3f ", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    va_list ap;
    va_start(ap, fmt);
    written += size_t(std::max(0, vfprintf(stderr, fmt, ap)));
    va_end(ap);
    fputc('\n', stderr);
}
void Fatal(const char* fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    Log("FATAL: %s", b);
    fflush(stdout);
    _exit(70);
}
}  // namespace native

using namespace native;

namespace {
struct Mono {
    uint32_t dll;
    uint32_t operator()(const char* name, std::initializer_list<uint32_t> args) const {
        static LoadedImage img;
        img.base = dll;
        const uint32_t f = FindExport(img, name);
        if (!f) Fatal("mono.dll has no %s", name);
        return GuestCall(f, args);
    }
};

int RunMono(int argc, char** argv) {
    const uint32_t dll = LoadGuestLibrary("C:\\Game\\TheForest32_Data\\Mono\\mono.dll");
    if (!dll) Fatal("cannot load mono.dll");
    const Mono mono{dll};
    auto S = [](const char* s) { return GuestStrdup(s); };
    if (getenv("FOREST_MONO_LOG")) { mono("mono_trace_set_level_string", {S("debug")}); }
    mono("mono_set_dirs", {S("C:\\Game\\TheForest32_Data\\Managed"), S("C:\\Game\\TheForest32_Data\\Mono\\etc")});
    mono("mono_set_assemblies_path", {S("C:\\Game\\TheForest32_Data\\Managed")});
    const uint32_t domain = mono("mono_jit_init_version", {S("Forest Root Domain"), S("v2.0.50727")});
    if (!domain) Fatal("mono_jit_init_version failed");
    Log("mono: runtime is up, domain %08x", domain);
    const uint32_t assembly = mono("mono_domain_assembly_open", {domain, S(argv[0])});
    if (!assembly) Fatal("cannot open %s", argv[0]);
    const uint32_t image = mono("mono_assembly_get_image", {assembly});
    if (argc == 1) {  // list the methods
        const uint32_t rows = mono("mono_image_get_table_rows", {image, 2}), iter = HeapAlloc(4);
        for (uint32_t i = 2; i <= rows; ++i) {
            const uint32_t k = mono("mono_class_get", {image, 0x02000000u | i});
            if (!k) { printf("class %u does not load\n", i); continue; }
            W32(iter, 0);
            while (const uint32_t m = mono("mono_class_get_methods", {k, iter})) {
                const uint32_t name = mono("mono_method_full_name", {m, 1});
                printf("%s%s\n", mono("mono_method_get_flags", {m, 0}) & 0x10 ? "static " : "", Str(name));
                mono("g_free", {name});
            }
        }
        return 0;
    }
    std::string cls = argv[1], ns;
    if (size_t dot = cls.find_last_of('.'); dot != std::string::npos) { ns = cls.substr(0, dot); cls = cls.substr(dot + 1); }
    const uint32_t klass = mono("mono_class_from_name", {image, S(ns.c_str()), S(cls.c_str())});
    if (!klass) Fatal("no class %s", argv[1]);
    // The collector sees guest memory, not our variables: a handle keeps each object we hold.
    auto Keep = [&](uint32_t object) { if (object) mono("mono_gchandle_new", {object, 1}); return object; };
    std::string name = argv[2], then;  // "ToObject(string)>ToJson": pick an overload, then call a method on the result
    if (size_t gt = name.find('>'); gt != std::string::npos) { then = name.substr(gt + 1); name.resize(gt); }
    const uint32_t method = name.find('(') == std::string::npos
        ? mono("mono_class_get_method_from_name", {klass, S(name.c_str()), uint32_t(argc - 3)})
        : mono("mono_method_desc_search_in_class", {mono("mono_method_desc_new", {S(("*:" + name).c_str()), 0}), klass});
    if (!method) Fatal("no method %s with %d arguments", argv[2], argc - 3);
    const uint32_t args = HeapAlloc(64), exc = HeapAlloc(4);
    W32(exc, 0);
    const uint32_t iter = HeapAlloc(4), sig = mono("mono_method_signature", {method});
    W32(iter, 0);
    for (int i = 3; i < argc; ++i) {  // strings go as objects, numbers by address
        const uint32_t type = mono("mono_signature_get_params", {sig, iter}), name = mono("mono_type_get_name", {type});
        const std::string t = Str(name);
        uint32_t v = 0;
        if (t == "System.String") v = Keep(mono("mono_string_new", {domain, S(argv[i])}));
        else {
            v = HeapAlloc(8);
            W64(v, 0);
            if (t == "System.Single") { const float f = strtof(argv[i], nullptr); memcpy(Ptr<void>(v), &f, 4); }
            else if (t == "System.Double") { const double f = strtod(argv[i], nullptr); memcpy(Ptr<void>(v), &f, 8); }
            else W64(v, uint64_t(strtoll(argv[i], nullptr, 0)));
        }
        W32(args + 4 * uint32_t(i - 3), v);
    }
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t result = Keep(mono("mono_runtime_invoke", {method, 0, args, exc}));
    if (!then.empty() && !R32(exc)) {
        const uint32_t next = mono("mono_class_get_method_from_name", {mono("mono_object_get_class", {result}), S(then.c_str()), 0});
        result = Keep(mono("mono_runtime_invoke", {next, result, 0, exc}));
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    auto Text = [&](uint32_t object) -> std::string {
        if (!object) return "null";
        const uint32_t object_class = mono("mono_get_object_class", {});
        const uint32_t to_string = mono("mono_class_get_method_from_name", {object_class, S("ToString"), 0});
        const uint32_t s = Keep(mono("mono_runtime_invoke", {mono("mono_object_get_virtual_method", {object, to_string}),
                                 mono("mono_class_is_valuetype", {mono("mono_object_get_class", {object})}) ? mono("mono_object_unbox", {object}) : object, 0, 0}));
        return s ? Str(mono("mono_string_to_utf8", {s})) : "?";
    };
    if (Keep(R32(exc))) { Log("mono: %s.%s threw: %s", argv[1], argv[2], Text(R32(exc)).c_str()); return 1; }
    Log("mono: %s.%s returned %s in %.1f ms", argv[1], argv[2], Text(result).c_str(), ms);
    return 0;
}

void OnCrash(int sig, siginfo_t* info, void* context) {
    if (sig == SIGBUS && CrossedAccess(context)) return;
    void* f[40];
    fprintf(stderr, "crash: signal %d at %p (guest %llx)\n", sig, info->si_addr, (unsigned long long)(uintptr_t(info->si_addr) - kGuestBase));
    backtrace_symbols_fd(f, backtrace(f, 40), 2);
    if (const Ctx* c = tl_ctx) fprintf(stderr, "guest: stack %08x to %08x, last call to the host at %08x\n", CurrentThread()->stack_lo, CurrentThread()->stack_hi, c->esp);
    static bool again = false;
    if (getenv("FOREST_HEAPCHECK") && !again) { again = true; HeapCheck("at the crash"); }
    _exit(71);
}
}  // namespace

// The player runs on the main thread, and inside LiveContainer that one has 1 MiB of stack whatever this program asks for.
__attribute__((naked)) static int OnStack(void* top, int (*fn)(int, char**), int argc, char** argv) {
    __asm__(
            "stp x29, x30, [sp, #-16]!\n"
            "mov x29, sp\n"
            ".cfi_def_cfa w29, 16\n"
            ".cfi_offset w30, -8\n"
            ".cfi_offset w29, -16\n"
            "mov sp, x0\n"
            "mov x8, x1\n"
            "mov x0, x2\n"
            "mov x1, x3\n"
            "blr x8\n"
            "mov sp, x29\n"
            "ldp x29, x30, [sp], #16\n"
            "ret\n");
}
static int Main(int argc, char** argv);
#if TARGET_OS_IPHONE
int ForestMain(int argc, char** argv) {  // called by ios_app.mm
#else
int main(int argc, char** argv) {
#endif
    const size_t own = pthread_get_stacksize_np(pthread_self()), size = 64u << 20;
    if (own >= 16u << 20) return Main(argc, argv);
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return Main(argc, argv);
    mprotect(p, 16384, PROT_NONE);
    Log("main thread: %zu KiB of stack, using %zu MiB of its own", own >> 10, size >> 20);
    return OnStack(static_cast<char*>(p) + size, Main, argc, argv);
}
static int Main(int argc, char** argv) {
    struct sigaction sa {};
    sa.sa_sigaction = OnCrash;
    sa.sa_flags = SA_SIGINFO;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGTRAP, SIGFPE}) sigaction(s, &sa, nullptr);
    static std::string game = getenv("FOREST_GAME") ? getenv("FOREST_GAME") : std::string(getenv("HOME")) + "/TheForest-data/game";
    g_game_dir = game.c_str();
    static std::string data = getenv("FOREST_DATA") ? getenv("FOREST_DATA") : "";  // saves and settings; default: beside the game
    if (!data.empty()) g_data_dir = data.c_str();
#ifdef FOREST_GRAPHICS
    ProvideFonts();
    pthread_setname_np("main");  // for the log's times by thread
    FixedPriority(pthread_self(), 47);
#endif
    InitGuestMemory();
    ReportCrossed();
    InitRuntime();
    AttachThread(8u << 20);
    AdoptMainThread();
    if (getenv("FOREST_NO_GC")) SetGuestEnv("GC_DONT_GC", "1");  // to tell collector bugs from the rest
    if ((argc == 3 || argc >= 5) && !strcmp(argv[1], "mono")) {
        const int r = RunMono(argc - 2, argv + 2);
        fflush(stdout);
        _exit(r);
    }
    if (argc >= 2 && !strcmp(argv[1], "player")) {
#ifdef FOREST_GRAPHICS
        if (getenv("FOREST_GRAPHICS")) OpenGraphics();
#endif
        if (getenv("FOREST_GRAPHICS")) g_command_line = "\"C:\\Game\\TheForest32.exe\"";  // graphics device wanted: no -batchmode -nographics
        for (int i = 2; i < argc; ++i) g_command_line += std::string(" ") + argv[i];
        if (!LoadGuestExe("C:\\Game\\TheForest32.exe")) Fatal("cannot load TheForest32.exe");
        HookUnityLog();
        InstallStackSignal();
        HitchStart();
        Log("player: starting at %08x: %s", GuestExeEntry(), g_command_line.c_str());
        GuestCall(GuestExeEntry(), {});
        Log("player: the entry point returned");
        fflush(stdout);
        _exit(0);
    }
    fprintf(stderr, "usage: forest-host mono <assembly.dll> <Class> <method> [strings]\n");
    return 2;
}
