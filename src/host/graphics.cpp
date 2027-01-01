// The window and the pieces of mafia2-re's shell that its Direct3D 9 bridge (d3d9.cpp, by VinTeRuS) asks for.
// Built only with GRAPHICS=1 (Makefile). FOREST_GRAPHICS=1 at run time opens the window.
#include <CoreFoundation/CoreFoundation.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>

#include <execinfo.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <atomic>
#include <vector>
#include <cstdlib>

#include "metalwatch.h"
#include "win.h"
#if TARGET_OS_IPHONE
#include <SDL2/SDL_syswm.h>
extern "C" void forest_controls_attach(void* ui_window);  // ios/controls
extern "C" void ForestPlaceWindow(void* ui_window);  // ios_app.mm
#endif

void PinToBigCores() {}
void PinDxvkThreads() {}

#ifdef FOREST_PROFILE  // a PGO=gen build (Makefile)
extern "C" int __llvm_profile_write_file(void);
#endif
extern float g_fx[5];  // metalfx.h
extern int g_fx_dump;
extern int g_up_mode, g_smooth;  // upscale.h
namespace native {
extern int g_shots_in_row;  // d3d9.cpp
extern int g_sun_every;  // d3d9.cpp; tests: `sunmap 1`: painted for every frame
extern SDL_Window* g_sdl_window;
void ClientSize(int* w, int* h);  // win32_player.cpp
void DumpUi();                    // ui.cpp
void UiTick();
bool MonoClosing();
extern int g_steps;
void Steps();
int Tools(bool ask);
extern std::atomic<int> g_mesh_dump, g_thin;
static int n_thin;
void KeepRegistry();  // win32_player.cpp
void DumpQuality(const char* line);
void DumpEffects(const char* line);
void DumpModels();
void QuitGame();
void DumpUiTree(const char* line);
void Cheat(const char* line);
void Inst(const char* line);
void AbStart(const char* line);
void Hide(const char* line);
void FindAll(const char* line);
extern float g_ui_scale;
extern std::atomic<float> g_mip_bias;  // d3d9.cpp
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
extern std::atomic<uint32_t> g_texof;  // d3d9.cpp
extern std::atomic<int> g_fps_cap, g_test_busy;  // d3d9.cpp
void SetClientSize(int w, int h);
extern void (*g_main_idle)();  // kernel32.cpp
void InitD3D9Bridge();  // d3d9.cpp
std::string ArenaUsage();  // memory.cpp
std::atomic<float> g_fps{0};

uint32_t HostWindow() { return 0x00010012u; }  // the player's first window (win32_player.cpp)
bool PresentRect(int*, int*, int*, int*) { return false; }  // the frame fills the window
[[noreturn]] void StartupFailure(const char* what) { Fatal("%s", what); }
void AutoplayFrame(double) {}
int GameStateBits() { return 0; }
void MemmoveStatsLog() {}
void PerfHintFrame(long long) {}
void RunSelfTest() {}
void VulkanDriverConfirm() {}

// kill -USR2: memory use, then every thread prints its host stack (lldb cannot attach without developer mode; `sample` never ends here).
void PrintHostStack(int, siginfo_t*, void* uc) {
    static std::atomic_flag busy = ATOMIC_FLAG_INIT;
    while (busy.test_and_set()) usleep(100);
    char name[64] = "", line[96];
    pthread_getname_np(pthread_self(), name, sizeof name);
    write(2, line, size_t(snprintf(line, sizeof line, "--- %s%s\n", pthread_main_np() ? "main " : "", name)));
    void* pc[40];
    pc[0] = reinterpret_cast<void*>(__darwin_arm_thread_state64_get_pc(static_cast<ucontext_t*>(uc)->uc_mcontext->__ss));
    backtrace_symbols_fd(pc, 1, 2);
    backtrace_symbols_fd(pc, backtrace(pc, 40), 2);
    busy.clear();
}
// `footprint` and `vmmap` never end on this process either.
void LogCopies();  // d3d9.cpp
void LogMemoryByKind() {
    struct Sum { uint64_t dirty, swapped, size; int n; };
    std::map<uint64_t, int> gpu;  // graphics regions by size
    static Sum sum[258];  // by VM tag; 256: guest window, 257: other untagged
    memset(sum, 0, sizeof sum);
    const uint64_t guest = reinterpret_cast<uint64_t>(Ptr<void>(0x10000)) - 0x10000;
    vm_address_t a = 0;
    natural_t depth = 0;
    for (;;) {
        vm_size_t size = 0;
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t n = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &a, &size, &depth, reinterpret_cast<vm_region_recurse_info_t>(&info), &n)) break;
        if (info.is_submap) { ++depth; continue; }
        const unsigned k = a >= guest && a < guest + (1ull << 32) ? 256 : info.user_tag ? info.user_tag & 255 : 257;
        if (k == 100) ++gpu[size >> 10];
        sum[k].dirty += info.pages_dirtied; sum[k].swapped += info.pages_swapped_out; sum[k].size += size; ++sum[k].n;
        a += size;
    }
    std::string sizes;
    for (auto& g : gpu) if (g.first * g.second >= 8192) sizes += " " + std::to_string(g.second) + "x" + std::to_string(g.first) + "K";
    Log("memory: graphics regions:%s", sizes.c_str());
    for (int k = 0; k < 258; ++k) if ((sum[k].dirty + sum[k].swapped) * vm_page_size >> 20 >= 4)
        Log("memory: tag %d%s: dirty %llu MiB, swapped %llu MiB of %llu MiB in %d regions", k, k == 256 ? " (guest)" : k == 257 ? " (untagged)" : "",
            (unsigned long long)(sum[k].dirty * vm_page_size >> 20), (unsigned long long)(sum[k].swapped * vm_page_size >> 20),
            (unsigned long long)(sum[k].size >> 20), sum[k].n);
}
void PrintHostStacks(int) {
    task_vm_info_data_t vm = {};
    mach_msg_type_number_t vn = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &vn);
    Log("memory: guest %s, process footprint %llu MiB", ArenaUsage().c_str(), (unsigned long long)(vm.phys_footprint >> 20));
    Log("memory: graphics %lld MiB + %lld MiB compressed (not all of it is mapped in the process)", vm.ledger_tag_graphics_footprint >> 20,
        vm.ledger_tag_graphics_footprint_compressed >> 20);
    LogCopies();
    LogMemoryByKind();
    if (FILE* f = fopen("heap_census.txt", "w")) { fputs(HeapCensus().c_str(), f); fclose(f); }
    thread_act_array_t threads;
    mach_msg_type_number_t n = 0;
    if (task_threads(mach_task_self(), &threads, &n)) return;
    for (mach_msg_type_number_t i = 0; i < n; ++i) if (pthread_t t = pthread_from_mach_thread_np(threads[i])) pthread_kill(t, SIGINFO);
}

static std::atomic<bool> g_print_stacks{false};
// `peek` in the working directory: lines of "address words" in hex; a leading * reads the address from there first.
static void PrintPeek() {
    FILE* f = fopen("peek", "r");
    if (!f) return;
    for (char l[128]; fgets(l, sizeof l, f);) {
        const char* p = l;
        int deref = 0;
        uint32_t a = 0, n = 1;
        for (; *p == '*'; ++p) ++deref;
        if (sscanf(p, "%x %x", &a, &n) < 1) continue;
        while (deref-- && a >= 0x10000) a = R32(a);
        std::string t;
        for (uint32_t i = 0; a >= 0x10000 && i < n; ++i) { char w[16]; snprintf(w, sizeof w, " %08x", R32(a + 4 * i)); t += w; }
        Log("peek %.*s -> %08x:%s", int(strcspn(l, "\n")), l, a, t.c_str());
    }
    fclose(f);
}
// Render thread, at every Present: what a screenshot of this frame says about it (tools/shot.py draws it beside the picture).
std::atomic<float> g_worst_ms{0};  // since the statistics panel (ios_app.mm) last read it
static std::vector<double> g_frame_ms;  // the last 600 frames, oldest first
static uint32_t g_shot_draws = 0;
std::string SceneName();  // win32_player.cpp
void ShotFrame(double frame_ms, uint32_t draws) {
    if (g_frame_ms.size() == 600) g_frame_ms.erase(g_frame_ms.begin());
    g_frame_ms.push_back(frame_ms);
    if (frame_ms > g_worst_ms.load(std::memory_order_relaxed)) g_worst_ms.store(float(frame_ms), std::memory_order_relaxed);
    g_shot_draws = draws;
}
void ShotStats(const char* image, uint32_t frame) {
    double ms = 0, worst = 0;
    int n = 0;
    for (auto f = g_frame_ms.rbegin(); f != g_frame_ms.rend() && ms < 1000; ++f, ++n) { ms += *f; worst = std::max(worst, *f); }
    task_vm_info_data_t vm = {};
    mach_msg_type_number_t vn = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &vn);
    if (FILE* f = fopen((std::string(image) + ".txt").c_str(), "w")) {
        fprintf(f, "frame=%u\nfps=%.1f\nframe_ms=%.1f\nworst_ms=%.1f\ndraws=%u\nmemory_mb=%llu\nseconds=%.0f\nscene=%s\n", frame, ms > 0 ? n * 1000 / ms : 0,
                g_frame_ms.empty() ? 0 : g_frame_ms.back(), worst, g_shot_draws, (unsigned long long)(vm.phys_footprint >> 20), SDL_GetTicks() / 1000.0, SceneName().c_str());
        fclose(f);
    }
}

// Main thread, before the player starts (AppKit).
void OpenGraphics() {
    InitD3D9Bridge();
    struct sigaction sa = {};
    sa.sa_sigaction = PrintHostStack;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGINFO, &sa, nullptr);
    signal(SIGUSR2, [](int) { g_print_stacks = true; });  // the printing takes locks a signal handler must not
    std::thread([] {
        for (;; usleep(100000)) if (g_print_stacks.exchange(false)) { PrintHostStacks(0); PrintPeek(); fflush(stdout); }
    }).detach();
    // AppKit and MoltenVK may hand work to the main thread, which often waits for the player's render thread. A precaution:
    // the hang it was written for turned out to be missing guest memory.
    g_main_idle = [] { CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true); };
    setenv("DXVK_WSI_DRIVER", "SDL2", 0);  // the HWNDs DXVK gets are SDL windows
    setenv("DXVK_LOG_LEVEL", "info", 0);
    setenv("DXVK_LOG_PATH", "none", 0);
    // One copy of what Unity puts in the managed pool: textures lose the system copy once uploaded, buffers (BufferPool, d3d9.cpp)
    // live in the default pool, which must not stop Reset.
    // The frame goes to the GPU in one piece (reproducibleCommandStream): by itself DXVK sends it in seven, and on these GPUs each
    // cut inside a pass writes all its buffers out to memory and reads them back.
    std::string config = "d3d9.freeManagedCopies = True; d3d9.countLosableResources = False; d3d9.reproducibleCommandStream = True; dxvk.numCompilerThreads = 4";
    // A small picture made larger from several frames can show finer mip levels than its lines ask for: log2(2 / 3), written into
    // the shaders of the world. Set on the samplers it did nothing, Metal's have no such value.
    if (const char* bias = getenv("FOREST_TEXTURE_BIAS")) config += std::string("; d3d9.textureBias = ") + bias;
    else if (getenv("FOREST_UPSCALE")) config += "; d3d9.textureBias = -0.58";
    setenv("DXVK_CONFIG", config.c_str(), 0);
    // Metal compiles a material on its first draw; done in the frame that froze the phone for 0.3 to 0.8 s at every new place.
    // 2: world geometry is left out for the few frames its compile takes on another thread, everything else is waited for.
    setenv("DXVK_ASYNC", "2", 0);
    WatchMetal();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) Fatal("SDL_Init: %s", SDL_GetError());
    if (int w, h; getenv("FOREST_SIZE") && sscanf(getenv("FOREST_SIZE"), "%dx%d", &w, &h) == 2) SetClientSize(w, h);  // e.g. a phone's shape on the Mac
    int client_w, client_h;
    ClientSize(&client_w, &client_h);
    Uint32 flags = SDL_WINDOW_VULKAN;
#if TARGET_OS_IPHONE
    flags |= SDL_WINDOW_FULLSCREEN | SDL_WINDOW_ALLOW_HIGHDPI;  // the layer at the screen's pixel size
#endif
    g_sdl_window = SDL_CreateWindow("The Forest - port based on mafia2-re by VinTeRuS", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                    client_w, client_h, flags);
    if (!g_sdl_window) Fatal("SDL_CreateWindow: %s", SDL_GetError());
#if TARGET_OS_IPHONE
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (SDL_GetWindowWMInfo(g_sdl_window, &info)) {
        ForestPlaceWindow((void*)info.info.uikit.window);
        forest_controls_attach((void*)info.info.uikit.window);
    }
#endif
    auto gipa = SDL_Vulkan_GetVkGetInstanceProcAddr();
    if (!gipa) Fatal("Vulkan (MoltenVK) is not available: %s", SDL_GetError());
    char hex[32];
    snprintf(hex, sizeof hex, "%llx", (unsigned long long)reinterpret_cast<uintptr_t>(gipa));
    setenv("DXVK_VK_GIPA", hex, 1);
    Log("graphics: window %dx%d, MoltenVK at %s", client_w, client_h, hex);
}
// win32_player.cpp
void InputCursor(int x, int y);
void InputPost(uint32_t msg, uint32_t wp, uint32_t lp);
void InputRawMouse(uint32_t buttons, int wheel, int dx, int dy);
void InputKey(uint8_t vk, uint8_t scan, bool extended, bool down, bool repeat);
void InputButton(uint8_t vk, bool down);
namespace {
// The key table is VinTeRuS's (mafia2-re input.cpp).
struct KeyMap {
    SDL_Scancode sdl;
    uint8_t vk;
    uint8_t scan;      // PC/AT set 1
    bool extended;
};

// Scancodes, not keycodes: the game binds physical keys, so a Russian layout still gives WASD.
const KeyMap kKeys[] = {
    {SDL_SCANCODE_ESCAPE, 0x1b, 0x01, false}, {SDL_SCANCODE_1, '1', 0x02, false}, {SDL_SCANCODE_2, '2', 0x03, false},
    {SDL_SCANCODE_3, '3', 0x04, false}, {SDL_SCANCODE_4, '4', 0x05, false}, {SDL_SCANCODE_5, '5', 0x06, false},
    {SDL_SCANCODE_6, '6', 0x07, false}, {SDL_SCANCODE_7, '7', 0x08, false}, {SDL_SCANCODE_8, '8', 0x09, false},
    {SDL_SCANCODE_9, '9', 0x0a, false}, {SDL_SCANCODE_0, '0', 0x0b, false}, {SDL_SCANCODE_MINUS, 0xbd, 0x0c, false},
    {SDL_SCANCODE_EQUALS, 0xbb, 0x0d, false}, {SDL_SCANCODE_BACKSPACE, 0x08, 0x0e, false},
    {SDL_SCANCODE_TAB, 0x09, 0x0f, false}, {SDL_SCANCODE_Q, 'Q', 0x10, false}, {SDL_SCANCODE_W, 'W', 0x11, false},
    {SDL_SCANCODE_E, 'E', 0x12, false}, {SDL_SCANCODE_R, 'R', 0x13, false}, {SDL_SCANCODE_T, 'T', 0x14, false},
    {SDL_SCANCODE_Y, 'Y', 0x15, false}, {SDL_SCANCODE_U, 'U', 0x16, false}, {SDL_SCANCODE_I, 'I', 0x17, false},
    {SDL_SCANCODE_O, 'O', 0x18, false}, {SDL_SCANCODE_P, 'P', 0x19, false},
    {SDL_SCANCODE_LEFTBRACKET, 0xdb, 0x1a, false}, {SDL_SCANCODE_RIGHTBRACKET, 0xdd, 0x1b, false},
    {SDL_SCANCODE_RETURN, 0x0d, 0x1c, false}, {SDL_SCANCODE_LCTRL, 0x11, 0x1d, false},
    {SDL_SCANCODE_A, 'A', 0x1e, false}, {SDL_SCANCODE_S, 'S', 0x1f, false}, {SDL_SCANCODE_D, 'D', 0x20, false},
    {SDL_SCANCODE_F, 'F', 0x21, false}, {SDL_SCANCODE_G, 'G', 0x22, false}, {SDL_SCANCODE_H, 'H', 0x23, false},
    {SDL_SCANCODE_J, 'J', 0x24, false}, {SDL_SCANCODE_K, 'K', 0x25, false}, {SDL_SCANCODE_L, 'L', 0x26, false},
    {SDL_SCANCODE_SEMICOLON, 0xba, 0x27, false}, {SDL_SCANCODE_APOSTROPHE, 0xde, 0x28, false},
    {SDL_SCANCODE_GRAVE, 0xc0, 0x29, false}, {SDL_SCANCODE_LSHIFT, 0x10, 0x2a, false},
    {SDL_SCANCODE_BACKSLASH, 0xdc, 0x2b, false}, {SDL_SCANCODE_Z, 'Z', 0x2c, false},
    {SDL_SCANCODE_X, 'X', 0x2d, false}, {SDL_SCANCODE_C, 'C', 0x2e, false}, {SDL_SCANCODE_V, 'V', 0x2f, false},
    {SDL_SCANCODE_B, 'B', 0x30, false}, {SDL_SCANCODE_N, 'N', 0x31, false}, {SDL_SCANCODE_M, 'M', 0x32, false},
    {SDL_SCANCODE_COMMA, 0xbc, 0x33, false}, {SDL_SCANCODE_PERIOD, 0xbe, 0x34, false},
    {SDL_SCANCODE_SLASH, 0xbf, 0x35, false}, {SDL_SCANCODE_RSHIFT, 0x10, 0x36, false},
    {SDL_SCANCODE_KP_MULTIPLY, 0x6a, 0x37, false}, {SDL_SCANCODE_LALT, 0x12, 0x38, false},
    {SDL_SCANCODE_SPACE, 0x20, 0x39, false}, {SDL_SCANCODE_CAPSLOCK, 0x14, 0x3a, false},
    {SDL_SCANCODE_F1, 0x70, 0x3b, false}, {SDL_SCANCODE_F2, 0x71, 0x3c, false}, {SDL_SCANCODE_F3, 0x72, 0x3d, false},
    {SDL_SCANCODE_F4, 0x73, 0x3e, false}, {SDL_SCANCODE_F5, 0x74, 0x3f, false}, {SDL_SCANCODE_F6, 0x75, 0x40, false},
    {SDL_SCANCODE_F7, 0x76, 0x41, false}, {SDL_SCANCODE_F8, 0x77, 0x42, false}, {SDL_SCANCODE_F9, 0x78, 0x43, false},
    {SDL_SCANCODE_F10, 0x79, 0x44, false}, {SDL_SCANCODE_NUMLOCKCLEAR, 0x90, 0x45, false},
    {SDL_SCANCODE_SCROLLLOCK, 0x91, 0x46, false}, {SDL_SCANCODE_KP_7, 0x67, 0x47, false},
    {SDL_SCANCODE_KP_8, 0x68, 0x48, false}, {SDL_SCANCODE_KP_9, 0x69, 0x49, false},
    {SDL_SCANCODE_KP_MINUS, 0x6d, 0x4a, false}, {SDL_SCANCODE_KP_4, 0x64, 0x4b, false},
    {SDL_SCANCODE_KP_5, 0x65, 0x4c, false}, {SDL_SCANCODE_KP_6, 0x66, 0x4d, false},
    {SDL_SCANCODE_KP_PLUS, 0x6b, 0x4e, false}, {SDL_SCANCODE_KP_1, 0x61, 0x4f, false},
    {SDL_SCANCODE_KP_2, 0x62, 0x50, false}, {SDL_SCANCODE_KP_3, 0x63, 0x51, false},
    {SDL_SCANCODE_KP_0, 0x60, 0x52, false}, {SDL_SCANCODE_KP_PERIOD, 0x6e, 0x53, false},
    {SDL_SCANCODE_F11, 0x7a, 0x57, false}, {SDL_SCANCODE_F12, 0x7b, 0x58, false},
    {SDL_SCANCODE_KP_ENTER, 0x0d, 0x1c, true}, {SDL_SCANCODE_RCTRL, 0x11, 0x1d, true},
    {SDL_SCANCODE_KP_DIVIDE, 0x6f, 0x35, true}, {SDL_SCANCODE_RALT, 0x12, 0x38, true},
    {SDL_SCANCODE_HOME, 0x24, 0x47, true}, {SDL_SCANCODE_UP, 0x26, 0x48, true}, {SDL_SCANCODE_PAGEUP, 0x21, 0x49, true},
    {SDL_SCANCODE_LEFT, 0x25, 0x4b, true}, {SDL_SCANCODE_RIGHT, 0x27, 0x4d, true}, {SDL_SCANCODE_END, 0x23, 0x4f, true},
    {SDL_SCANCODE_DOWN, 0x28, 0x50, true}, {SDL_SCANCODE_PAGEDOWN, 0x22, 0x51, true},
    {SDL_SCANCODE_INSERT, 0x2d, 0x52, true}, {SDL_SCANCODE_DELETE, 0x2e, 0x53, true},
    {SDL_SCANCODE_PAUSE, 0x13, 0x45, false},
};

// Tests drive the game with a file `input_now` in the working directory: "move x y", "click x y", "rclick x y", "key <SDL name>",
// "hold ms <SDL name>", "look dx dy", "wait ms", "ui" (what a pointer can hit, ui.cpp).
struct Timed { uint32_t at; SDL_Event e; };
std::vector<Timed> g_script;
void ReadScript() {
    Steps();
    static uint32_t next = 0, t = 0;
    const uint32_t now = SDL_GetTicks();
    if (int32_t(now - next) >= 0) {
        next = now + 100;
        if (FILE* f = fopen("input_now", "r")) {
            t = std::max(t, now);
            for (char line[512]; fgets(line, sizeof line, f);) {
                int x, y;
                char name[32];
                SDL_Event e = {};
                if (sscanf(line, "uiscale %f", &g_ui_scale) == 1) continue;
                if (sscanf(line, "steps %d", &g_steps) == 1) continue;
                if (float b; sscanf(line, "mip %f", &b) == 1) { g_mip_bias = b; continue; }
                if (sscanf(line, "fx %f %f %f %f %f", &::g_fx[0], &::g_fx[1], &::g_fx[2], &::g_fx[3], &::g_fx[4]) == 5) continue;
                if (sscanf(line, "up %d", &::g_up_mode) == 1) continue;
                if (sscanf(line, "smooth %d", &::g_smooth) == 1) continue;
                if (int n; sscanf(line, "cap %d", &n) == 1) { g_fps_cap = n; continue; }    // as a hot phone: at most n frames a second
                if (int n; sscanf(line, "busy %d", &n) == 1) { g_test_busy = n; continue; }  // n ms more of work a frame
                if (!strncmp(line, "cheat ", 6)) { Cheat(line); continue; }
                if (sscanf(line, "passes %d", &g_list_passes) == 1) continue;
                if (sscanf(line, "shots %d", &native::g_shots_in_row) == 1) continue;
                if (sscanf(line, "fxdump %d", &::g_fx_dump) == 1) continue;
                if (sscanf(line, "sunmap %d", &native::g_sun_every) == 1) continue;
                if (!strncmp(line, "ab ", 3)) { AbStart(line); continue; }
                if (unsigned h; sscanf(line, "texof %x", &h) == 1) { g_texof = h; continue; }
                if (!strncmp(line, "hide", 4)) { Hide(line); continue; }
                if (!strncmp(line, "inst ", 5)) { Inst(line); continue; }
                if (!strncmp(line, "find ", 5)) { FindAll(line); continue; }
                if (!strncmp(line, "tree", 4)) { DumpUiTree(line); continue; }
                if (!strncmp(line, "quit", 4)) { QuitGame(); continue; }
                if (!strncmp(line, "models", 6)) { DumpModels(); continue; }
                if (!strncmp(line, "effects", 7)) { DumpEffects(line); continue; }
                if (!strncmp(line, "quality", 7)) { DumpQuality(line); continue; }
#ifdef FOREST_PROFILE
                if (!strncmp(line, "profile", 7)) { Log("profile written: %d", __llvm_profile_write_file()); continue; }
#endif
                if (sscanf(line, "thin %d", &n_thin) == 1) { g_thin = n_thin; continue; }
                if (!strncmp(line, "meshes", 6)) { g_mesh_dump = 1; continue; }
                if (!strncmp(line, "tools", 5)) { Tools(true); continue; }
                if (!strncmp(line, "ui", 2)) { DumpUi(); continue; }
                if (sscanf(line, "wait %d", &x) == 1) { t += uint32_t(x); continue; }
                if (sscanf(line, "press %31[^\n]", name) == 1 || sscanf(line, "release %31[^\n]", name) == 1) {  // held over other lines
                    e.type = line[0] == 'p' ? SDL_KEYDOWN : SDL_KEYUP; e.key.keysym.scancode = SDL_GetScancodeFromName(name);
                    g_script.push_back({t, e});
                    continue;
                }
                if (sscanf(line, "hold %d %31[^\n]", &x, name) == 2) {  // a key held for x ms
                    e.type = SDL_KEYDOWN; e.key.keysym.scancode = SDL_GetScancodeFromName(name);
                    g_script.push_back({t, e}); e.type = SDL_KEYUP; g_script.push_back({t += uint32_t(x), e});
                    continue;
                }
                if (sscanf(line, "key %31[^\n]", name) == 1) {
                    e.type = SDL_KEYDOWN; e.key.keysym.scancode = SDL_GetScancodeFromName(name);
                    g_script.push_back({t, e}); e.type = SDL_KEYUP; g_script.push_back({t += 120, e});
                    continue;
                }
                if (sscanf(line, "look %d %d", &x, &y) == 2) {  // the mouse moved this far
                    e.type = SDL_MOUSEMOTION; SDL_GetMouseState(&e.motion.x, &e.motion.y); e.motion.xrel = x / 10; e.motion.yrel = y / 10;
                    for (int i = 0; i < 10; ++i) g_script.push_back({t += 30, e});
                    continue;
                }
                if (sscanf(line, "hold %d %31[^\n]", &x, name) == 2) {
                    e.type = SDL_KEYDOWN; e.key.keysym.scancode = SDL_GetScancodeFromName(name);
                    g_script.push_back({t, e}); e.type = SDL_KEYUP; g_script.push_back({t += uint32_t(x), e});
                    continue;
                }
                const bool right = sscanf(line, "rclick %d %d", &x, &y) == 2, click = right || sscanf(line, "click %d %d", &x, &y) == 2;
                if (!click && sscanf(line, "move %d %d", &x, &y) != 2) { Log("input_now: %s", line); continue; }
                e.type = SDL_MOUSEMOTION; e.motion.x = x; e.motion.y = y;  // no relative motion: what a finger sends
                g_script.push_back({t, e});
                if (!click) continue;
                e = {}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = right ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT; e.button.x = x; e.button.y = y;
                g_script.push_back({t += 200, e}); e.type = SDL_MOUSEBUTTONUP; g_script.push_back({t += 120, e});
            }
            fclose(f);
            unlink("input_now");
        }
    }
    while (!g_script.empty() && int32_t(now - g_script.front().at) >= 0) { SDL_PushEvent(&g_script.front().e); g_script.erase(g_script.begin()); }
}
// In the bag and the book the game draws its own pointer, TheForest.UI.VirtualCursor, and moves it only by relative motion
// (axis * 7.5 * height / 600). A finger has a place, not a motion, so that place is written to its _position field.
// Runs on the game's main thread, inside a Win32 call.
void PlaceGameCursor(int x, int y) {
    static uint32_t klass = 0, instance = 0, position = 0, out = 0;
    static const uint32_t domain_get = MonoExport("mono_domain_get"), vtable_of = MonoExport("mono_class_vtable"),
                          static_get = MonoExport("mono_field_static_get_value");
    if (!domain_get || !vtable_of || !static_get || MonoClosing()) return;
    const uint32_t domain = GuestCall(domain_get, {});
    if (!domain) return;
    if (!klass) {
        out = out ? out : HeapAlloc(64);
        auto text = [](const char* t, uint32_t at) { strcpy(Str(at), t); return at; };
        const uint32_t image = GuestCall(MonoExport("mono_image_loaded"), {text("Assembly-CSharp", out)});
        if (!image) return;
        const uint32_t k = GuestCall(MonoExport("mono_class_from_name"), {image, text("TheForest.UI", out), text("VirtualCursor", out + 32)});
        if (!k) return;
        const uint32_t field = MonoExport("mono_class_get_field_from_name");
        instance = GuestCall(field, {k, text("Instance", out)});
        const uint32_t p = GuestCall(field, {k, text("_position", out)});
        if (!instance || !p) return;
        position = GuestCall(MonoExport("mono_field_get_offset"), {p});
        klass = k;
    }
    const uint32_t vtable = GuestCall(vtable_of, {domain, klass});
    if (!vtable) return;
    W32(out, 0);
    GuestCall(static_get, {vtable, instance, out});
    const uint32_t cursor = R32(out);
    if (!cursor) return;
    int w, h;
    ClientSize(&w, &h);
    const float at[2] = {float(x), float(h - y)};  // Unity counts from the bottom
    memcpy(Ptr<void>(cursor + position), at, sizeof at);
}
void Translate(const SDL_Event& e) {
    static uint32_t held = 0;  // MK_ flags
    auto point = [](int x, int y) { return uint32_t(x & 0xffff) | uint32_t(y) << 16; };
    switch (e.type) {
        case SDL_MOUSEMOTION:
            InputCursor(e.motion.x, e.motion.y);
            InputPost(0x200, held, point(e.motion.x, e.motion.y));
            if (e.motion.xrel || e.motion.yrel) InputRawMouse(0, 0, e.motion.xrel, e.motion.yrel);
            else PlaceGameCursor(e.motion.x, e.motion.y);
            break;
        case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
            const int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : e.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
            if (b < 0) break;
            const bool down = e.type == SDL_MOUSEBUTTONDOWN;
            static const uint8_t vk[] = {1, 2, 4};
            static const uint32_t mk[] = {1, 2, 0x10}, msg[] = {0x201, 0x204, 0x207};
            held = down ? held | mk[b] : held & ~mk[b];
            InputCursor(e.button.x, e.button.y);
            InputButton(vk[b], down);
            InputRawMouse((down ? 1u : 2u) << (2 * b), 0, 0, 0);
            InputPost(msg[b] + (down ? 0 : 1), held, point(e.button.x, e.button.y));
            break;
        }
        case SDL_MOUSEWHEEL:
            InputRawMouse(0x400, 120 * e.wheel.y, 0, 0);
            InputPost(0x20a, uint32_t(120 * e.wheel.y) << 16 | held, 0);
            break;
        case SDL_KEYDOWN: case SDL_KEYUP:
            for (const KeyMap& k : kKeys) if (k.sdl == e.key.keysym.scancode) InputKey(k.vk, k.scan, k.extended, e.type == SDL_KEYDOWN, e.key.repeat);
            break;
        case SDL_TEXTINPUT:
            for (const char* p = e.text.text; *p; ++p) if (!(*p & 0x80)) InputPost(0x102, uint8_t(*p), 1);
            break;
        case SDL_QUIT: Log("window closed"); fflush(stdout); _exit(0);
    }
}
}  // namespace
void PumpWindow() {
    if (!g_sdl_window) return;
    ReadScript();
    static uint32_t ui_next = 0;
    if (const uint32_t now = SDL_GetTicks(); g_frames > 5 && int32_t(now - ui_next) >= 0) { ui_next = now + 300; UiTick(); KeepRegistry(); }
    // WM_ACTIVATE: without it the game has no focus and its input library (Rewired) ignores everything. Sent again with the
    // first input, as the player drops it while it starts. Losing the focus is not reported: tests run behind other windows.
    static int activated = 0;
    if (!activated) { activated = 1; InputPost(6, 1, 0); }
    for (SDL_Event e; SDL_PollEvent(&e);) {
        if (activated == 1 && (e.type == SDL_MOUSEMOTION || e.type == SDL_KEYDOWN)) { activated = 2; InputPost(6, 1, 0); }
        static int said = 0;  // the log tells how far a touch came
        if (said < 12 && (e.type == SDL_FINGERDOWN || e.type == SDL_MOUSEBUTTONDOWN)) {
            ++said;
            if (e.type == SDL_FINGERDOWN) Log("input: a touch went to SDL's view, not to the controls");
            else Log("input: button %d down at %d,%d", e.button.button, e.button.x, e.button.y);
        }
        Translate(e);
    }
}
}  // namespace native
