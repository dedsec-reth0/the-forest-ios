// What TheForest32.exe imports beyond mono.dll, enough for -batchmode -nographics: windows that receive no messages, an
// registry kept in a text file, no network, sound, HID or OpenGL. Functions left out stop the process with their name.
#include <atomic>
#include <pthread.h>
#include <chrono>
#include <deque>
#include <arpa/inet.h>
#include <sched.h>
#include <unistd.h>

#include <cstring>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "guest.h"
#include "win.h"

namespace native {
namespace {
#define K(name) void k_##name(Ctx* c)
template <uint32_t Value, int Args>
void Const(Ctx* c) { Return(c, Value, Args); }

std::string Lower(std::string s) { for (char& ch : s) ch = char(tolower(ch)); return s; }

// ---- kernel32 ----
K(lstrlenA) { Return(c, Arg(c, 0) ? uint32_t(strlen(Str(Arg(c, 0)))) : 0, 1); }
K(lstrcpyA) { strcpy(Str(Arg(c, 0)), Str(Arg(c, 1))); Return(c, Arg(c, 0), 2); }
K(lstrcpynA) { if (Arg(c, 2)) strlcpy(Str(Arg(c, 0)), Str(Arg(c, 1)), Arg(c, 2)); Return(c, Arg(c, 0), 3); }
K(lstrcpynW) {
    for (uint32_t i = 0; i < Arg(c, 2); ++i) {
        const uint16_t w = i + 1 < Arg(c, 2) ? R16(Arg(c, 1) + 2 * i) : 0;
        W16(Arg(c, 0) + 2 * i, w);
        if (!w) break;
    }
    Return(c, Arg(c, 0), 3);
}
K(VerSetConditionMask) {
    const uint64_t m = Arg(c, 0) | (uint64_t(Arg(c, 1)) << 32);
    const uint32_t type = Arg(c, 2), cond = Arg(c, 3) & 7;
    uint64_t r = m;
    for (uint32_t bit = 0; bit < 8; ++bit) if (type & (1u << bit)) r |= uint64_t(cond) << (3 * bit);
    r |= 1ull << 63;
    c->edx = uint32_t(r >> 32);
    Return(c, uint32_t(r), 4);
}
K(GetSystemPowerStatus) { memset(Ptr<void>(Arg(c, 0)), 0xff, 12); W8(Arg(c, 0), 1); Return(c, 1, 1); }
K(SwitchToThread) { sched_yield(); Return(c, 1); }
std::mutex g_slist;
K(InitializeSListHead) { W64(Arg(c, 0), 0); Return(c, 0, 1); }
K(InterlockedPushEntrySList) {
    std::lock_guard<std::mutex> l(g_slist);
    const uint32_t h = Arg(c, 0), e = Arg(c, 1), old = R32(h);
    W32(e, old); W32(h, e); W16(h + 4, uint16_t(R16(h + 4) + 1));
    Return(c, old, 2);
}
K(InterlockedPopEntrySList) {
    std::lock_guard<std::mutex> l(g_slist);
    const uint32_t h = Arg(c, 0), e = R32(h);
    if (e) { W32(h, R32(e)); W16(h + 4, uint16_t(R16(h + 4) - 1)); }
    Return(c, e, 1);
}
K(InterlockedFlushSList) {
    std::lock_guard<std::mutex> l(g_slist);
    const uint32_t e = R32(Arg(c, 0));
    W64(Arg(c, 0), 0);
    Return(c, e, 1);
}
K(FileTimeToDosDateTime) {
    const time_t s = time_t(R64(Arg(c, 0)) / 10000000u) - 11644473600ll;
    struct tm t;
    gmtime_r(&s, &t);
    W16(Arg(c, 1), uint16_t(((t.tm_year - 80) << 9) | ((t.tm_mon + 1) << 5) | t.tm_mday));
    W16(Arg(c, 2), uint16_t((t.tm_hour << 11) | (t.tm_min << 5) | (t.tm_sec / 2)));
    Return(c, 1, 3);
}
K(ExpandEnvironmentStringsW) { const std::string s = WideToUtf8(Arg(c, 0)); PutWideString(Arg(c, 1), Arg(c, 2), s); Return(c, uint32_t(s.size()) + 1, 3); }
K(ExpandEnvironmentStringsA) { if (Arg(c, 2)) strlcpy(Str(Arg(c, 1)), Str(Arg(c, 0)), Arg(c, 2)); Return(c, uint32_t(strlen(Str(Arg(c, 0)))) + 1, 3); }
K(GetOverlappedResult) { W32(Arg(c, 2), R32(Arg(c, 1) + 4)); Return(c, 1, 4); }  // files are read synchronously
K(HeapQueryInformation) { if (Arg(c, 2) && Arg(c, 3) >= 4) W32(Arg(c, 2), 2); if (Arg(c, 4)) W32(Arg(c, 4), 4); Return(c, 1, 5); }

std::string FormatGuest(const char* f, uint32_t args) {  // printf with guest arguments
    std::string out;
    for (; *f; ++f) {
        if (*f != '%') { out += *f; continue; }
        std::string spec = "%";
        for (++f; *f && strchr("-+ #0123456789.*", *f); ++f) {
            if (*f == '*') { spec += std::to_string(int32_t(R32(args))); args += 4; } else spec += *f;
        }
        bool wide64 = false;
        for (; *f == 'l' || *f == 'h' || *f == 'I'; ++f) {
            if (*f == 'l' && f[1] == 'l') { wide64 = true; ++f; }
            else if (*f == 'I' && f[1] == '6') { wide64 = true; f += 2; }
        }
        if (!*f) break;
        if (*f == '%') { out += '%'; continue; }
        char b[2048];
        if (strchr("eEfgG", *f)) { double d; memcpy(&d, Ptr<void>(args), 8); args += 8; snprintf(b, sizeof b, (spec + *f).c_str(), d); out += b; continue; }
        if (wide64) { const uint64_t v = R64(args); args += 8; snprintf(b, sizeof b, (spec + "ll" + *f).c_str(), v); out += b; continue; }
        const uint32_t v = R32(args);
        args += 4;
        if (*f == 's') snprintf(b, sizeof b, (spec + "s").c_str(), v ? Str(v) : "(null)");
        else if (*f == 'S') snprintf(b, sizeof b, (spec + "s").c_str(), v ? WideToUtf8(v).c_str() : "(null)");
        else if (*f == 'p') snprintf(b, sizeof b, "%08X", v);
        else snprintf(b, sizeof b, (spec + *f).c_str(), v);
        out += b;
    }
    return out;
}
K(wsprintfA) { const std::string r = FormatGuest(Str(Arg(c, 1)), c->esp + 12).substr(0, 1023); strcpy(Str(Arg(c, 0)), r.c_str()); Return(c, uint32_t(r.size())); }  // cdecl
K(wvsprintfA) { const std::string r = FormatGuest(Str(Arg(c, 1)), Arg(c, 2)).substr(0, 1023); strcpy(Str(Arg(c, 0)), r.c_str()); Return(c, uint32_t(r.size()), 3); }

// ---- advapi32: the registry holds Unity's PlayerPrefs ----
struct Value { uint32_t type; std::vector<uint8_t> data; };
std::mutex g_reg_mutex;
std::map<std::string, std::map<std::string, Value>> g_keys;
std::map<uint32_t, std::string> g_open;
bool g_reg_changed = false;
uint32_t g_next_key = 0x00d10000u;
// Kept in a file between runs, one value a line: key, name, type, bytes in hex, with tabs between.
std::string RegistryFile() { return HostPath("C:\\Users\\Player\\registry.txt"); }
void LoadRegistry() {  // with g_reg_mutex held
    static bool done = false;
    if (done) return;
    done = true;
    std::ifstream f(RegistryFile());
    size_t n = 0;
    for (std::string line; std::getline(f, line);) {
        const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1), t = b == std::string::npos ? b : line.find('\t', b + 1);
        if (t == std::string::npos) continue;
        Value v{uint32_t(strtoul(line.c_str() + b + 1, nullptr, 10)), {}};
        for (size_t i = t + 1; i + 1 < line.size(); i += 2) v.data.push_back(uint8_t(strtoul(line.substr(i, 2).c_str(), nullptr, 16)));
        g_keys[line.substr(0, a)][line.substr(a + 1, b - a - 1)] = v;
        ++n;
    }
    Log("registry: %zu values kept from the last run", n);
}
void SaveRegistry() {  // with g_reg_mutex held
    const std::string to = RegistryFile(), part = to + ".part";
    {
        std::ofstream f(part);
        for (const auto& [key, values] : g_keys) for (const auto& [name, v] : values) {
            if (name.find_first_of("\t\n") != std::string::npos) continue;
            f << key << '\t' << name << '\t' << v.type << '\t';
            for (uint8_t b : v.data) { char h[3]; snprintf(h, sizeof h, "%02x", b); f << h; }
            f << '\n';
        }
        if (!f) return;
    }
    rename(part.c_str(), to.c_str());
}
// Settings by the start of their names (Unity adds _h<number>). Unity keeps a float as a double.
using Settings = std::vector<std::pair<std::string, Value>>;
Settings ReadSettings(const char* list) {  // "name=1,other=0.5"
    Settings v;
    std::stringstream s(list ? list : "");
    for (std::string one; std::getline(s, one, ',');) {
        const size_t e = one.find('=');
        if (e == std::string::npos) continue;
        const char* number = one.c_str() + e + 1;
        const int32_t i = atoi(number);
        const double d = atof(number);
        const bool real = strchr(number, '.') != nullptr;
        const uint8_t* from = real ? reinterpret_cast<const uint8_t*>(&d) : reinterpret_cast<const uint8_t*>(&i);
        v.push_back({Lower(one.substr(0, e)) + "_h", {4, std::vector<uint8_t>(from, from + (real ? 8 : 4))}});
    }
    return v;
}
// What the launcher's settings screen (ios/launcher/Launcher/GameSettings.swift) means in the game's own settings. The
// launcher hands its choice over in FOREST_GFX, "shadows,distance,grass,textures,light,effects,physics", each a small number.
std::string LauncherSettings(const char* chosen) {
    int v[7] = {1, 1, 1, 1, 2, 1, 0};
    const int most[7] = {3, 3, 2, 2, 2, 2, 1};
    sscanf(chosen, "%d,%d,%d,%d,%d,%d,%d", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6);
    for (int i = 0; i < 7; ++i) v[i] = std::clamp(v[i], 0, most[i]);
    // Metres and thickness. Up to 0.18 none of it reached the terrain, which had 250 and 0.35 (GrassAsChosen in ui.cpp).
    const char* grass[] = {"60.0,Quality_v016_GrassDensity=0.25", "100.0,Quality_v016_GrassDensity=0.35", "150.0,Quality_v016_GrassDensity=0.5"};
    // Physics 30 times a second instead of 60 is the game's own option; it moves things evenly between the steps.
    std::string all = v[6] ? "preset_v16=5,LowQualityPhysics=0" : "preset_v16=5,LowQualityPhysics=1";
    all += ",VoiceCount=20";  // the mixer worked as much as the game's main thread; the quietest sounds go first

    auto set = [&](const char* name, const std::string& value) { all += std::string(",Quality_v016_") + name + "=" + value; };
    set("Saved", "1");
    set("Version", "35");
    set("Preset", "5");
    const char* shadows[] = {"5", "4", "3", "1"};  // 4 draws a third less than 3 and looks nearly the same
    set("ShadowLevel", shadows[v[0]]);
    set("CascadeCount", v[0] == 0 ? "5" : v[0] == 1 ? "4" : v[0] == 2 ? "1" : "0");  // how many times the shadows are drawn: 1, 1, 2, 4
    set("FarShadowMode", v[0] == 3 ? "0" : "1");  // the far shadows alone double the draws
    // The game's options screen used to work these out from the shadows' level (LauncherGraphics in runtime.cpp keeps it off them).
    if (v[0] == 0) { set("LightmapResolution", "128"); set("LightmapUpdateIntervalFrames", "2"); set("LightDistance", "30.0"); set("SunshineOcclusion", "0"); }
    set("DrawDistance", std::to_string(5 - v[1]));
    set("GrassDistance", grass[v[2]]);
    set("TextureQuality", std::to_string(2 - v[3]));
    set("VolumetricsType", v[4] ? "0" : "1");
    set("ScatterResolution", v[4] == 1 ? "3" : "1");
    set("ScatterSamplingQuality", v[4] == 1 ? "0" : "2");
    set("SEBloom", v[5] ? "0" : "1");
    for (const char* off : {"CA", "Fg"}) set(off, v[5] == 2 ? "0" : "1");
    set("MotionBlur", v[5] == 2 ? "1" : "0");
    set("OceanQuality", v[1] == 3 ? "0" : "1");  // the ocean's finer net is a quarter of all triangles, drawn twice, seen or not
    set("SSAO", v[5] == 2 ? "2" : "3");
    if (v[5] == 0) { set("TerrainQuality", "2"); set("MaterialQuality", "2"); }  // no false depth in ground and rock
    if (getenv("FOREST_UPSCALE")) set("AntiAliasing", "0");  // the upscaler smooths edges itself, better from an untouched picture
    return all;
}
Settings Forced() {
    const char* gfx = getenv("FOREST_GFX");
    Settings v = ReadSettings(getenv("FOREST_PREFS"));  // tests; before the launcher's
    if (const char* chosen = getenv("FOREST_CHOSEN")) Log("the launcher's choice: %s", chosen);
    if (gfx) { const std::string all = LauncherSettings(gfx); Log("settings from the launcher: %s -> %s", gfx, all.c_str()); for (auto& one : ReadSettings(all.c_str())) v.push_back(one); }
    return v;
}
const Value* Setting(const Settings& all, const std::string& name) {
    for (const auto& [start, value] : all) if (name.rfind(start, 0) == 0) return &value;
    return nullptr;
}
// For a setting the player has never saved.
// VoiceCount: sounds mixed at a time; the game's own 128 took most of a core. The graphics are the game's own choice but for the
// distance of small things and the shadows' detail one step lower: 40% fewer draws and hardly a difference to see.
const char kDefaults[] = "VoiceCount=32,Quality_v016_Saved=1,Quality_v016_Version=35,Quality_v016_DrawDistance=4,Quality_v016_ShadowLevel=3";
std::string KeyPath(uint32_t h, const std::string& sub) {
    auto it = g_open.find(h);
    char root[16];
    snprintf(root, sizeof root, "%08x", h);
    return (it == g_open.end() ? std::string(root) : it->second) + "\\" + Lower(sub);
}
uint32_t OpenKey(uint32_t h, const std::string& sub, bool create, uint32_t out) {
    std::lock_guard<std::mutex> l(g_reg_mutex);
    LoadRegistry();
    const std::string p = KeyPath(h, sub);
    if (!g_keys.count(p)) { if (!create) return 2; g_keys[p]; }
    g_open[g_next_key += 4] = p;
    W32(out, g_next_key);
    return 0;
}
void QueryValue(Ctx* c, const std::string& name) {
    std::lock_guard<std::mutex> l(g_reg_mutex);
    const uint32_t type = Arg(c, 3), data = Arg(c, 4), size = Arg(c, 5);
    auto k = g_open.find(Arg(c, 0));
    if (k == g_open.end()) { Return(c, 2, 6); return; }
    static const bool trace = getenv("FOREST_TRACE_PREFS");
    static const Settings forced = Forced(), defaults = ReadSettings(kDefaults);
    Value v;
    if (const Value* f = Setting(forced, name)) v = *f;
    else if (g_keys[k->second].count(name)) v = g_keys[k->second][name];
    else if (const Value* f = Setting(defaults, name)) v = *f;
    else { if (trace) Log("registry: no %s", name.c_str()); Return(c, 2, 6); return; }
    if (trace) Log("registry: %s, type %u, %zu bytes, %d", name.c_str(), v.type, v.data.size(), v.data.size() >= 4 ? *reinterpret_cast<const int32_t*>(v.data.data()) : 0);
    const uint32_t n = uint32_t(v.data.size()), room = size ? R32(size) : 0;
    if (type) W32(type, v.type);
    if (size) W32(size, n);
    if (data && room < n) { Return(c, 234, 6); return; }
    if (data) memcpy(Ptr<void>(data), v.data.data(), n);
    Return(c, 0, 6);
}
void SetValue(Ctx* c, const std::string& name) {
    std::lock_guard<std::mutex> l(g_reg_mutex);
    auto k = g_open.find(Arg(c, 0));
    if (k == g_open.end()) { Return(c, 6, 6); return; }
    const uint8_t* d = Ptr<uint8_t>(Arg(c, 4));
    Value& v = g_keys[k->second][name];
    std::vector<uint8_t> now(d, d + Arg(c, 5));
    if (v.type != Arg(c, 3) || v.data != now) { v = {Arg(c, 3), std::move(now)}; g_reg_changed = true; }
    Return(c, 0, 6);
}
std::string NameA(uint32_t a) { return a ? Lower(Str(a)) : ""; }
std::string NameW(uint32_t a) { return a ? Lower(WideToUtf8(a)) : ""; }
K(RegOpenKeyExW) { Return(c, OpenKey(Arg(c, 0), NameW(Arg(c, 1)), false, Arg(c, 4)), 5); }
K(RegCreateKeyW) { Return(c, OpenKey(Arg(c, 0), NameW(Arg(c, 1)), true, Arg(c, 2)), 3); }
K(RegCreateKeyExW) { if (Arg(c, 8)) W32(Arg(c, 8), 2); Return(c, OpenKey(Arg(c, 0), NameW(Arg(c, 1)), true, Arg(c, 7)), 9); }
K(RegQueryValueExA) { QueryValue(c, NameA(Arg(c, 1))); }
K(RegQueryValueExW) { QueryValue(c, NameW(Arg(c, 1))); }
K(RegSetValueExA) { SetValue(c, NameA(Arg(c, 1))); }
K(RegSetValueExW) { SetValue(c, NameW(Arg(c, 1))); }
K(RegDeleteValueA) {
    std::lock_guard<std::mutex> l(g_reg_mutex);
    auto k = g_open.find(Arg(c, 0));
    Return(c, k != g_open.end() && g_keys[k->second].erase(NameA(Arg(c, 1))) ? (g_reg_changed = true, 0) : 2, 2);
}
K(RegCloseKey) { std::lock_guard<std::mutex> l(g_reg_mutex); g_open.erase(Arg(c, 0)); Return(c, 0, 1); }
K(GetUserNameA) { strcpy(Str(Arg(c, 0)), "Player"); W32(Arg(c, 1), 7); Return(c, 1, 2); }

// ---- user32: one invisible desktop ----
// The one window is the whole screen, in the game's own pixels (the iPhone app picks the phone's shape).
std::atomic<int> g_width{1280}, g_height{720};
struct Window { uint32_t proc = 0; std::map<uint32_t, uint32_t> longs; };
std::mutex g_win_mutex;
std::map<std::string, uint32_t> g_classes;  // name or atom -> window procedure
std::map<uint32_t, Window> g_windows;
uint32_t g_next_atom = 0xc000, g_next_window = 0x00010010;
std::string ClassKey(uint32_t a) { return a < 0x10000u ? "#" + std::to_string(a) : NameW(a); }
uint32_t AddClass(uint32_t name, uint32_t proc) {
    std::lock_guard<std::mutex> l(g_win_mutex);
    const uint32_t atom = ++g_next_atom;
    g_classes[ClassKey(name)] = g_classes["#" + std::to_string(atom)] = proc;
    return atom;
}
K(RegisterClassExW) { Return(c, AddClass(R32(Arg(c, 0) + 40), R32(Arg(c, 0) + 8)), 1); }
K(RegisterClassW) { Return(c, AddClass(R32(Arg(c, 0) + 36), R32(Arg(c, 0) + 4)), 1); }
K(CreateWindowExW) {
    uint32_t hwnd, proc;
    {
        std::lock_guard<std::mutex> l(g_win_mutex);
        auto it = g_classes.find(ClassKey(Arg(c, 1)));
        proc = it == g_classes.end() ? 0 : it->second;
        hwnd = g_next_window += 2;
        g_windows[hwnd] = {proc, {{uint32_t(-16), Arg(c, 3)}, {uint32_t(-20), Arg(c, 0)}}};
    }
    Log("window %08x: \"%s\"", hwnd, Arg(c, 2) ? WideToUtf8(Arg(c, 2)).c_str() : "");
    const uint32_t cs = HeapAlloc(48);  // CREATESTRUCTW is the arguments, last to first
    for (uint32_t i = 0; i < 12; ++i) W32(cs + 4 * i, Arg(c, int(11 - i)));
    if (proc) { GuestCall(proc, {hwnd, 0x81, 0, cs}); GuestCall(proc, {hwnd, 1, 0, cs}); }  // WM_NCCREATE, WM_CREATE
    HeapFree(cs);
    Return(c, hwnd, 12);
}
K(DestroyWindow) {
    const uint32_t hwnd = Arg(c, 0);
    uint32_t proc = 0;
    { std::lock_guard<std::mutex> l(g_win_mutex); if (g_windows.count(hwnd)) proc = g_windows[hwnd].proc; }
    if (proc) GuestCall(proc, {hwnd, 2, 0, 0});  // WM_DESTROY
    { std::lock_guard<std::mutex> l(g_win_mutex); g_windows.erase(hwnd); }
    Return(c, 1, 1);
}
K(DefWindowProcW) { Return(c, Arg(c, 1) == 0x81, 4); }
K(GetWindowLongW) { std::lock_guard<std::mutex> l(g_win_mutex); Return(c, g_windows[Arg(c, 0)].longs[Arg(c, 1)], 2); }
K(SetWindowLongW) {
    std::lock_guard<std::mutex> l(g_win_mutex);
    Window& w = g_windows[Arg(c, 0)];
    uint32_t& v = Arg(c, 1) == uint32_t(-4) ? w.proc : w.longs[Arg(c, 1)];  // GWL_WNDPROC
    const uint32_t old = v;
    v = Arg(c, 2);
    Return(c, old, 3);
}
K(SendMessageA) {
    uint32_t proc = 0;
    { std::lock_guard<std::mutex> l(g_win_mutex); if (g_windows.count(Arg(c, 0))) proc = g_windows[Arg(c, 0)].proc; }
    Return(c, proc ? GuestCall(proc, {Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3)}) : 0, 4);
}
}
#ifdef FOREST_GRAPHICS
void PumpWindow();  // graphics.cpp
#else
void PumpWindow() {}
#endif
namespace {
// ---- input: graphics.cpp turns SDL events into these; Unity reads keys from WM_KEY*, buttons and deltas from WM_INPUT,
// the pointer from GetCursorPos and GetMessagePos ----
struct Message { uint32_t hwnd, msg, wp, lp, time, pos; uint32_t raw[10]; };
std::deque<Message> g_messages;       // under g_win_mutex
std::map<uint32_t, Message> g_raws;   // WM_INPUT handle -> its data, for the last 64
uint32_t g_cursor = 0, g_last_time = 0, g_last_pos = 0, g_next_raw = 0x00e00000u, g_raw_mouse = 0;
uint8_t g_vk_down[256] = {};
uint8_t g_scan_to_vk[256] = {};
}
constexpr uint32_t kMainWindow = 0x00010012u;  // the player's first window
void InputCursor(int x, int y) { std::lock_guard<std::mutex> l(g_win_mutex); g_cursor = uint32_t(x & 0xffff) | uint32_t(y) << 16; }
static void PostLocked(Message m) {
    m.time = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    m.pos = g_cursor;
    if (g_messages.size() < 1024) g_messages.push_back(m);
}
void InputPost(uint32_t msg, uint32_t wp, uint32_t lp) {
    std::lock_guard<std::mutex> l(g_win_mutex);
    PostLocked({kMainWindow, msg, wp, lp, 0, 0, {}});
}
void InputRawMouse(uint32_t buttons, int wheel, int dx, int dy) {  // RAWINPUT of a mouse
    std::lock_guard<std::mutex> l(g_win_mutex);
    const uint32_t handle = ++g_next_raw;
    PostLocked({g_raw_mouse ? g_raw_mouse : kMainWindow, 0xff, 0, handle, 0, 0, {0, 40, 1, 0, 0, buttons | uint32_t(wheel) << 16, 0, uint32_t(dx), uint32_t(dy), 0}});
    g_raws[handle] = g_messages.back();
    if (g_raws.size() > 1024) g_raws.erase(g_raws.begin());
}
void InputKey(uint8_t vk, uint8_t scan, bool extended, bool down, bool repeat) {
    std::lock_guard<std::mutex> l(g_win_mutex);
    g_vk_down[vk] = down ? 0x80 : 0;
    // Shift, Ctrl and Alt have a second code for their side; Unity asks GetKeyState for that one only.
    if (vk >= 0x10 && vk <= 0x12) g_vk_down[0xa0 + (vk - 0x10) * 2 + (extended || scan == 0x36)] = down ? 0x80 : 0;
    g_scan_to_vk[scan] = vk;
    PostLocked({kMainWindow, down ? 0x100u : 0x101u, vk, 1u | uint32_t(scan) << 16 | (extended ? 1u << 24 : 0) | (down ? (repeat ? 1u << 30 : 0) : 3u << 30), 0, 0, {}});
}
void InputButton(uint8_t vk, bool down) { std::lock_guard<std::mutex> l(g_win_mutex); g_vk_down[vk] = down ? 0x80 : 0; }
namespace {
K(PeekMessageW) {  // MSG*, hwnd, first, last, remove
    if (pthread_main_np()) PumpWindow();
    std::lock_guard<std::mutex> l(g_win_mutex);
    const uint32_t hwnd = Arg(c, 1), lo = Arg(c, 2), hi = Arg(c, 3);
    if (pthread_main_np()) for (auto m = g_messages.begin(); m != g_messages.end(); ++m) {
        if ((hwnd && hwnd != m->hwnd) || ((lo || hi) && (m->msg < lo || m->msg > hi))) continue;
        const uint32_t p = Arg(c, 0);
        W32(p, m->hwnd); W32(p + 4, m->msg); W32(p + 8, m->wp); W32(p + 12, m->lp); W32(p + 16, m->time);
        W32(p + 20, m->pos & 0xffff); W32(p + 24, m->pos >> 16);
        g_last_time = m->time; g_last_pos = m->pos;
        if (Arg(c, 4) & 1) g_messages.erase(m);
        Return(c, 1, 5);
        return;
    }
    Return(c, 0, 5);
}
K(DispatchMessageW) {
    const uint32_t m = Arg(c, 0);
    uint32_t proc = 0;
    { std::lock_guard<std::mutex> l(g_win_mutex); if (auto w = g_windows.find(R32(m)); w != g_windows.end()) proc = w->second.proc; }
    static const bool trace = getenv("FOREST_TRACE_INPUT");
    if (trace && R32(m + 4) != 0x200 && R32(m + 4) != 0xff) Log("input: message %x (%x, %x) to %08x, proc %08x", R32(m + 4), R32(m + 8), R32(m + 12), R32(m), proc);
    Return(c, proc ? GuestCall(proc, {R32(m), R32(m + 4), R32(m + 8), R32(m + 12)}) : 0, 1);
}
K(GetMessageTime) { Return(c, g_last_time, 0); }
K(GetMessagePos) { Return(c, g_last_pos, 0); }
K(GetCursorPos) { std::lock_guard<std::mutex> l(g_win_mutex); W32(Arg(c, 0), g_cursor & 0xffff); W32(Arg(c, 0) + 4, g_cursor >> 16); Return(c, 1, 1); }
K(GetKeyState) { std::lock_guard<std::mutex> l(g_win_mutex); Return(c, g_vk_down[Arg(c, 0) & 255] ? 0xffff8000u : 0, 1); }
K(MapVirtualKeyExA) {  // code, kind, layout
    const uint32_t code = Arg(c, 0) & 255, kind = Arg(c, 1);
    std::lock_guard<std::mutex> l(g_win_mutex);
    uint32_t r = 0;
    if (kind == 1 || kind == 3) r = g_scan_to_vk[code];
    else if (kind == 0) for (uint32_t i = 1; i < 256 && !r; ++i) if (g_scan_to_vk[i] == code) r = i;
    if (kind == 2) r = code >= 0x20 && code < 0x5b ? code : 0;
    Return(c, r, 3);
}
K(RegisterRawInputDevices) {  // RAWINPUTDEVICE {page, usage, flags, target}[n]
    std::lock_guard<std::mutex> l(g_win_mutex);
    for (uint32_t i = 0; i < Arg(c, 1); ++i) if (const uint32_t d = Arg(c, 0) + 12 * i; R32(d) == 0x00020001u) g_raw_mouse = R32(d + 8);
    Return(c, 1, 3);
}
K(GetRawInputData) {  // handle, command, data, size*, header size
    std::lock_guard<std::mutex> l(g_win_mutex);
    auto r = g_raws.find(Arg(c, 0));
    if (r == g_raws.end()) { Return(c, 0xffffffffu, 5); return; }
    const uint32_t n = Arg(c, 1) == 0x10000005u ? 16 : 40;  // RID_HEADER, RID_INPUT
    if (!Arg(c, 2)) { W32(Arg(c, 3), n); Return(c, 0, 5); return; }
    if (R32(Arg(c, 3)) < n) { Return(c, 0xffffffffu, 5); return; }
    memcpy(Ptr<void>(Arg(c, 2)), r->second.raw, n);
    Return(c, n, 5);
}
K(GetSystemMetrics) {
    const uint32_t i = Arg(c, 0);
    Return(c, i == 0 || i == 16 || i == 78 ? uint32_t(g_width) : i == 1 || i == 17 || i == 79 ? uint32_t(g_height) : i == 80 ? 1 : 0, 1);
}
void Rect(uint32_t r) { W32(r, 0); W32(r + 4, 0); W32(r + 8, uint32_t(g_width)); W32(r + 12, uint32_t(g_height)); }
K(GetClientRect) { Rect(Arg(c, 1)); Return(c, 1, 2); }
K(GetWindowRect) { Rect(Arg(c, 1)); Return(c, 1, 2); }
K(GetMonitorInfoA) {
    const uint32_t m = Arg(c, 1);
    Rect(m + 4); Rect(m + 20); W32(m + 36, 1);
    if (R32(m) >= 72) strcpy(Str(m + 40), "\\\\.\\DISPLAY1");
    Return(c, 1, 2);
}
K(EnumDisplayMonitors) {
    const uint32_t proc = Arg(c, 2), data = Arg(c, 3), r = HeapAlloc(16);
    Rect(r);
    GuestCall(proc, {1, 0, r, data});
    HeapFree(r);
    Return(c, 1, 4);
}
K(EnumDisplayDevicesA) {
    const uint32_t d = Arg(c, 2);
    if (Arg(c, 1)) { Return(c, 0, 4); return; }
    memset(Ptr<uint8_t>(d) + 4, 0, R32(d) - 4);
    strcpy(Str(d + 4), "\\\\.\\DISPLAY1");
    strcpy(Str(d + 36), "Display");
    W32(d + 164, 5);  // attached, primary
    Return(c, 1, 4);
}
K(EnumDisplaySettingsA) {
    const uint32_t i = Arg(c, 1), m = Arg(c, 2);
    if (i && i < 0xfffffff0u) { Return(c, 0, 3); return; }
    W32(m + 104, 32); W32(m + 108, uint32_t(g_width)); W32(m + 112, uint32_t(g_height)); W32(m + 116, 0); W32(m + 120, 60);
    Return(c, 1, 3);
}
K(MsgWaitForMultipleObjects) {  // no messages ever come: wait for the handles
    const uint32_t r = Arg(c, 3) ? 258 : 0;
    if (Arg(c, 0)) Fatal("MsgWaitForMultipleObjects with %u handles", Arg(c, 0));
    usleep(1000 * (Arg(c, 3) < 10 ? Arg(c, 3) : 10));
    Return(c, r, 5);
}
K(MessageBoxW) { Log("MessageBox: %s: %s", Arg(c, 2) ? WideToUtf8(Arg(c, 2)).c_str() : "", Arg(c, 1) ? WideToUtf8(Arg(c, 1)).c_str() : ""); Return(c, 1, 4); }

K(DialogBoxParamW) {  // the player's fatal error window: its caller has the text as its first argument
    const uint32_t text = R32(c->ebp + 8);
    Fatal("dialog %u from %08x: %.400s", Arg(c, 1), R32(c->esp), text > 0x400000u ? Str(text) : "");
}

K(GetRawInputDeviceList) { if (Arg(c, 1)) W32(Arg(c, 1), 0); Return(c, 0, 3); }  // no HID devices: input comes from the phone
K(CopyRect) { memmove(Ptr<void>(Arg(c, 0)), Ptr<void>(Arg(c, 1)), 16); Return(c, 1, 2); }
K(OffsetRect) {
    for (int i = 0; i < 4; ++i) { const uint32_t a = Arg(c, 0) + 4 * uint32_t(i); W32(a, R32(a) + Arg(c, i & 1 ? 2 : 1)); }
    Return(c, 1, 3);
}
K(PtInRect) {
    const uint32_t r = Arg(c, 0); const int32_t x = int32_t(Arg(c, 1)), y = int32_t(Arg(c, 2));
    Return(c, r && x >= int32_t(R32(r)) && y >= int32_t(R32(r + 4)) && x < int32_t(R32(r + 8)) && y < int32_t(R32(r + 12)), 3);
}
K(DialogBoxParamA) {  // 9: Unity's resolution launcher; answered with "Play!" (command line and saved settings decide)
    if (Arg(c, 1) != 9) Fatal("dialog %u from %08x", Arg(c, 1), R32(c->esp));
    Return(c, 1, 5);
}
K(CreateDIBSection) {  // cursors and icons: drawn to, never shown
    const uint32_t h = Arg(c, 1), w = R32(h + 4), n = uint32_t(abs(int32_t(R32(h + 8)))), bpp = R16(h + 14);
    const uint32_t size = ((w * bpp + 31) / 32) * 4 * n, bits = HeapAlloc(size ? size : 4);
    memset(Ptr<void>(bits), 0, size);
    if (Arg(c, 3)) W32(Arg(c, 3), bits);
    Return(c, 0x00200001, 6);
}

// ---- shell32, ws2_32, ole32, oleaut32 ----
K(CommandLineToArgvW) {
    const std::string line = WideToUtf8(Arg(c, 0));
    std::vector<std::string> args;
    bool quoted = false, in = false;
    for (char ch : line) {
        if (ch == '"') { quoted = !quoted; if (!in) { args.emplace_back(); in = true; } continue; }
        if (!quoted && (ch == ' ' || ch == '\t')) { in = false; continue; }
        if (!in) { args.emplace_back(); in = true; }
        args.back() += ch;
    }
    const uint32_t n = uint32_t(args.size()), a = HeapAlloc(4 * (n + 1) + 2 * uint32_t(line.size() + n + 1));
    uint32_t at = a + 4 * (n + 1);
    for (uint32_t i = 0; i < n; ++i) {
        W32(a + 4 * i, at);
        PutWideString(at, uint32_t(args[i].size()) + 1, args[i]);
        at += 2 * uint32_t(args[i].size() + 1);
    }
    W32(a + 4 * n, 0);
    W32(Arg(c, 1), n);
    Return(c, a, 2);
}
K(DllGetVersion) { W32(Arg(c, 0) + 4, 6); W32(Arg(c, 0) + 8, 1); W32(Arg(c, 0) + 12, 7601); W32(Arg(c, 0) + 16, 2); Return(c, 0, 1); }
K(PathCanonicalizeW) {
    std::string in = WideToUtf8(Arg(c, 1)), part;
    std::vector<std::string> parts;
    in += '\\';
    for (char ch : in) {
        if (ch != '\\') { part += ch; continue; }
        if (part == "..") { if (parts.size() > 1) parts.pop_back(); }
        else if (part != ".") parts.push_back(part);
        part.clear();
    }
    std::string r;
    for (size_t i = 0; i < parts.size(); ++i) r += (i ? "\\" : "") + parts[i];
    PutWideString(Arg(c, 0), 260, r);
    Return(c, 1, 2);
}
K(htonl) { Return(c, __builtin_bswap32(Arg(c, 0)), 1); }
K(htons) { Return(c, __builtin_bswap16(uint16_t(Arg(c, 0))), 1); }
K(inet_addr) { Return(c, inet_addr(Str(Arg(c, 0))), 1); }
K(inet_ntoa) {
    static const uint32_t buf = HeapAlloc(16);
    const uint32_t a = Arg(c, 0);
    snprintf(Str(buf), 16, "%u.%u.%u.%u", a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24);
    Return(c, buf, 1);
}
K(gethostname) { strlcpy(Str(Arg(c, 0)), "iphone", Arg(c, 1)); Return(c, 0, 2); }
K(CoCreateGuid) { arc4random_buf(Ptr<void>(Arg(c, 0)), 16); Return(c, 0, 1); }
K(CoCreateInstance) { if (Arg(c, 4)) W32(Arg(c, 4), 0); Return(c, 0x80040154u, 5); }  // REGDB_E_CLASSNOTREG
K(VariantInit) { memset(Ptr<void>(Arg(c, 0)), 0, 16); Return(c, 0, 1); }
#undef K

#define E(dll, name) {dll, #name, k_##name}
// No Oculus headset: no version, so the game asks in the oldest way, for a structure of 48 bytes, all zero: no controller.
void ovrp_GetControllerState(Ctx* c) {  // cdecl; the first argument is where the structure goes
    const uint32_t to = Arg(c, 0);
    memset(Ptr<void>(to), 0, 48);
    Return(c, to, 0);
}
#define C(dll, name, value, args) {dll, #name, Const<uint32_t(value), args>}
const ImportDef kDefs[] = {
#define D "kernel32.dll"
    E(D, lstrlenA), E(D, FileTimeToDosDateTime), E(D, lstrcpyA), E(D, lstrcpynA), E(D, lstrcpynW), E(D, VerSetConditionMask), E(D, GetSystemPowerStatus), E(D, SwitchToThread),
    E(D, InitializeSListHead), E(D, InterlockedPushEntrySList), E(D, InterlockedPopEntrySList), E(D, InterlockedFlushSList),
    E(D, ExpandEnvironmentStringsW), E(D, ExpandEnvironmentStringsA), E(D, GetOverlappedResult), E(D, HeapQueryInformation),
    C(D, VerifyVersionInfoW, 1, 4), C(D, VerifyVersionInfoA, 1, 4), C(D, GetUserDefaultUILanguage, 0x409, 0), C(D, SetDllDirectoryW, 1, 1),
    C(D, SetFileTime, 1, 4), C(D, SetConsoleMode, 1, 2), C(D, OpenEventA, 0, 3), C(D, PeekNamedPipe, 0, 6),
#undef D
#define D "advapi32.dll"
    E(D, RegOpenKeyExW), E(D, RegCreateKeyW), E(D, RegCreateKeyExW), E(D, RegQueryValueExA), E(D, RegQueryValueExW), E(D, RegSetValueExA),
    E(D, RegSetValueExW), E(D, RegDeleteValueA), E(D, RegCloseKey), E(D, GetUserNameA), C(D, OpenProcessToken, 0, 3),
    C(D, RegisterEventSourceA, 0, 2), C(D, ReportEventA, 1, 9), C(D, DeregisterEventSource, 1, 1),
#undef D
#define D "user32.dll"
    E(D, DialogBoxParamW), E(D, wsprintfA), E(D, wvsprintfA), E(D, RegisterClassExW), E(D, RegisterClassW), E(D, CreateWindowExW), E(D, DestroyWindow), E(D, DefWindowProcW), E(D, GetWindowLongW), E(D, SetWindowLongW),
    E(D, GetRawInputDeviceList), E(D, CopyRect), E(D, OffsetRect), E(D, PtInRect), C(D, OpenClipboard, 0, 1), C(D, CloseClipboard, 1, 0),
    C(D, EmptyClipboard, 1, 0), C(D, GetClipboardData, 0, 1), C(D, SetClipboardData, 0, 2), C(D, IsClipboardFormatAvailable, 0, 1),
    C(D, GetWindowPlacement, 0, 2), C("imm32.dll", ImmGetConversionStatus, 0, 3), C("imm32.dll", ImmGetCompositionStringW, 0, 4),
    C("imm32.dll", ImmSetCompositionStringW, 0, 6),
    E(D, DialogBoxParamA), E(D, SendMessageA), {D, "GetWindowLongA", k_GetWindowLongW}, {D, "SetWindowLongA", k_SetWindowLongW}, E(D, GetSystemMetrics), E(D, GetClientRect), E(D, GetWindowRect), E(D, GetCursorPos), E(D, GetMonitorInfoA), E(D, EnumDisplayMonitors),
    E(D, EnumDisplayDevicesA), E(D, EnumDisplaySettingsA), E(D, MsgWaitForMultipleObjects), E(D, MessageBoxW),
    C(D, SystemParametersInfoW, 0, 4), {D, "GetAsyncKeyState", k_GetKeyState}, E(D, GetKeyState), C(D, ClientToScreen, 1, 2), C(D, ScreenToClient, 1, 2),
    E(D, RegisterRawInputDevices), E(D, GetMessageTime), E(D, GetMessagePos), C(D, GetMessageExtraInfo, 0, 0), E(D, MapVirtualKeyExA),
    E(D, GetRawInputData), C(D, GetRawInputDeviceInfoW, 0xffffffff, 4), C(D, GetKeyNameTextW, 0, 3), C(D, LoadKeyboardLayoutA, 0x04090409, 2),
    C(D, PostQuitMessage, 0, 1), C(D, SetFocus, 0, 1), C(D, GetFocus, 0, 0), C(D, ShowCursor, 0, 1), C(D, SetWindowTextW, 1, 2), C(D, SetTimer, 1, 4), C(D, KillTimer, 1, 2),
    {D, "PeekMessageA", k_PeekMessageW}, E(D, PeekMessageW), C(D, TranslateMessage, 0, 1), {D, "DispatchMessageA", k_DispatchMessageW}, E(D, DispatchMessageW),
    C(D, SetWindowPos, 1, 7), C(D, SetCursorPos, 1, 2), C(D, RegisterDeviceNotificationW, 1, 3), C(D, UnregisterDeviceNotification, 1, 1), C(D, SetCapture, 0, 1), C(D, ReleaseCapture, 1, 0),
    C(D, DestroyIcon, 1, 1), C(D, CreateIconIndirect, 0x00100002, 1), C(D, DestroyCursor, 1, 1), C(D, SetCursor, 0, 1), C(D, GetDC, 0x00dc0001, 1), C(D, ReleaseDC, 1, 2), C(D, ChangeDisplaySettingsA, 0, 2),
    C(D, IsWindowVisible, 1, 1), C(D, GetCaretBlinkTime, 500, 0), C(D, UpdateWindow, 1, 1), C(D, SetForegroundWindow, 1, 1), C(D, LoadImageW, 0x00100001, 6), C(D, LoadIconA, 0x00100001, 2), C(D, LoadCursorA, 0x00100001, 2),
    C(D, GetDesktopWindow, 0x00010000, 0), C(D, AdjustWindowRectEx, 1, 4), C(D, ClipCursor, 1, 1), C(D, MonitorFromWindow, 1, 2), C(D, IsDialogMessageW, 0, 2),
    C(D, GetProcessWindowStation, 0x00020001, 0), C(D, GetThreadDesktop, 0x00020002, 1), C(D, GetUserObjectInformationA, 0, 5), C(D, GetUserObjectInformationW, 0, 5), C(D, UnregisterClassW, 1, 2), C(D, EnableWindow, 0, 2), C(D, ShowWindow, 0, 2), C(D, GetParent, 0, 1), C(D, ValidateRect, 1, 2),
    C(D, EnumWindows, 1, 2), C(D, RegisterWindowMessageA, 0xc123, 1), C(D, IsIconic, 0, 1), C(D, GetAncestor, 0, 2), C(D, WindowFromPoint, 0, 2),
#undef D
#define D "gdi32.dll"
    E(D, CreateDIBSection), C(D, CreateBitmap, 0x00200002, 5), C(D, GetDeviceCaps, 96, 2), C(D, DeleteObject, 1, 1),
#undef D
#define D "imm32.dll"
    C(D, ImmGetContext, 0, 1), C(D, ImmReleaseContext, 1, 2), C(D, ImmAssociateContext, 0, 2), C(D, ImmAssociateContextEx, 1, 3), C(D, ImmSetOpenStatus, 1, 2),
#undef D
#define D "winmm.dll"
    C(D, waveInGetNumDevs, 0, 0),
#undef D
#define D "wsock32.dll"
    E(D, htonl), E(D, htons), {D, "WSAAsyncGetHostByName", Const<0, 5>}, {D, "socket", Const<0xffffffffu, 3>},
    {D, "connect", Const<0xffffffffu, 3>}, {D, "listen", Const<0xffffffffu, 2>}, {D, "recv", Const<0xffffffffu, 4>}, {D, "select", Const<0xffffffffu, 5>}, {D, "send", Const<0xffffffffu, 4>}, {D, "setsockopt", Const<0xffffffffu, 5>}, {D, "closesocket", Const<0xffffffffu, 1>}, {D, "bind", Const<0xffffffffu, 3>}, {D, "accept", Const<0xffffffffu, 3>}, {D, "ioctlsocket", Const<0xffffffffu, 3>}, {D, "WSACancelAsyncRequest", Const<0xffffffffu, 1>},
#undef D
// No Steam client on the phone. The answers are the real library's when Steam is not running: the game was not asked to
// restart through Steam, and SteamAPI_Init fails. The game then goes on without Steam (SteamManager.Awake).
#define D "csteamworks.dll"  // cdecl
    {D, "RestartAppIfNecessary", Const<0, 0>}, {D, "InitSafe", Const<0, 0>}, {D, "Shutdown", Const<0, 0>},
    {D, "IsSteamRunning", Const<0, 0>},
#undef D
#define D "ovrplugin.dll"
    {D, "ovrp_GetVersion", Const<0, 0>}, {D, "ovrp_GetControllerState", ovrp_GetControllerState},
#undef D
#define D "ws2_32.dll"  // by ordinal; every socket call fails with WSAENETDOWN
    {D, "#8", k_htonl}, {D, "#14", k_htonl}, {D, "#9", k_htons}, {D, "#15", k_htons}, {D, "#11", k_inet_addr}, {D, "#57", k_gethostname},
    {D, "#112", Const<0, 1>}, {D, "#23", Const<0xffffffffu, 3>}, {D, "#3", Const<0, 1>}, {D, "#52", Const<0, 1>}, {D, "#53", Const<0, 1>},
    {D, "#12", k_inet_ntoa}, {D, "#21", Const<0xffffffffu, 5>}, {D, "#10", Const<0xffffffffu, 3>}, {D, "#7", Const<0xffffffffu, 5>}, {D, "#13", Const<0xffffffffu, 2>}, {D, "#2", Const<0xffffffffu, 3>}, {D, "#4", Const<0xffffffffu, 3>}, {D, "#6", Const<0xffffffffu, 3>}, {D, "#5", Const<0xffffffffu, 3>}, {D, "#16", Const<0xffffffffu, 4>}, {D, "#17", Const<0xffffffffu, 6>}, {D, "#19", Const<0xffffffffu, 4>}, {D, "#20", Const<0xffffffffu, 6>}, {D, "#18", Const<0xffffffffu, 5>}, {D, "#22", Const<0xffffffffu, 2>}, {D, "#1", Const<0xffffffffu, 3>}, {D, "#108", Const<0xffffffffu, 1>}, {D, "#103", Const<0, 5>}, {D, "#151", Const<0, 2>}, C(D, WSAEnumNetworkEvents, 0xffffffff, 3), C(D, WSAWaitForMultipleEvents, 0xffffffff, 5), C(D, WSAEventSelect, 0xffffffff, 3), C(D, WSACreateEvent, 0, 0), C(D, WSARecvFrom, 0xffffffff, 9), C(D, WSAIoctl, 0xffffffff, 9), C(D, getnameinfo, 11001, 7),
    C(D, WSASocketA, 0xffffffff, 6), C(D, getaddrinfo, 11001, 4), C(D, freeaddrinfo, 0, 1), C(D, WSACloseEvent, 1, 1), C(D, WSASetEvent, 1, 1), C(D, WSAResetEvent, 1, 1),
#undef D
    E("shlwapi.dll", PathCanonicalizeW), E("shell32.dll", CommandLineToArgvW), E("shell32.dll", DllGetVersion), E("ole32.dll", CoCreateGuid), E("ole32.dll", CoCreateInstance), C("ole32.dll", PropVariantClear, 0, 1),
    C("ole32.dll", CoSetProxyBlanket, 0x80004002, 8), E("oleaut32.dll", VariantInit), C("oleaut32.dll", VariantClear, 0, 1),
    C("version.dll", GetFileVersionInfoSizeA, 0, 2), C("version.dll", GetFileVersionInfoA, 0, 4), C("version.dll", VerQueryValueA, 0, 4),
    C("winhttp.dll", WinHttpGetIEProxyConfigForCurrentUser, 0, 1), C("iphlpapi.dll", GetIpAddrTable, 232, 3), C("dnsapi.dll", DnsQuery_A, 9003, 6), C("dnsapi.dll", DnsFree, 0, 2),
};
ImportRegistrar g_reg(kDefs);
}  // namespace

// The game turns Unity's log file off; this takes the place of its LogV(level, format, va_list) in TheForest32.exe
// (sha256 75c0f192...) and prints the log here.
#if TARGET_OS_IPHONE
extern "C" void forest_touch_log(const char* line);  // ios/controls
#endif
void KeepRegistry() {  // now and then, from the main thread
    std::lock_guard<std::mutex> l(g_reg_mutex);
    if (g_reg_changed) { g_reg_changed = false; SaveRegistry(); }
}
void ClientSize(int* w, int* h) { *w = g_width; *h = g_height; }
void SetClientSize(int w, int h) { g_width = w; g_height = h; }
void UnityLogV(Ctx* c);
std::string g_scene;  // the last level the game says it loaded (under g_win_mutex), for screenshots
extern "C" void Native_00808740(Ctx* c) { UnityLogV(c); }  // called by the recompiled player
void UnityLogV(Ctx* c) {
    static std::string line;
    static std::mutex m;
    std::lock_guard<std::mutex> l(m);
    line += FormatGuest(Str(Arg(c, 1)), Arg(c, 2));
    for (size_t n; (n = line.find('\n')) != std::string::npos; line.erase(0, n + 1)) {
        if (!n) continue;
        if (line.find_first_not_of(" \r") >= n) continue;
        static std::map<std::string, int> said;  // the same words over and over: the first five, then at 10, 100, 1000 …
        const std::string words = line.substr(0, std::min<size_t>(n, 200));
        if (said.size() > 5000) said.clear();
        const int times = ++said[words];
        bool round = times >= 10; for (int t = times; round && t > 1; t /= 10) round = t % 10 == 0;
        if (times <= 5) Log("unity: %s", line.substr(0, n).c_str()); else if (round) Log("unity: (%d times by now) %s", times, words.c_str());
#if TARGET_OS_IPHONE
        forest_touch_log(line.substr(0, n).c_str());  // the touch controls follow the game's input state
#endif
        if (char name[64]; sscanf(line.c_str(), "[<color=#FFF>TIMER</color>] Load %63s - Elapsed", name) == 1 && strcmp(name, "Async")) {
            std::lock_guard<std::mutex> g(g_win_mutex);
            g_scene = name;
        }
    }
    Return(c, 0);
}
std::string SceneName() { std::lock_guard<std::mutex> l(g_win_mutex); return g_scene; }
extern uint32_t g_unity_log;  // runtime.cpp
void HookUnityLog() {
    constexpr uint32_t at = 0x00808740u;
    if (R64(at) == 0x01452514a1ec8b55ull) g_unity_log = at; else Log("unity: another player version, its log stays off");
}
}  // namespace native
