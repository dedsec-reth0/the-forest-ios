// The game's own menus (NGUI) seen from the host through Mono's embedding API. Everything here runs on the game's main thread.
#include <array>
#include "guest.h"
#include "win.h"

#ifdef FOREST_GRAPHICS
#include <CoreText/CoreText.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <sstream>
#include <string>

namespace native {
bool g_world_left = false;  // the player went from the world to the menu (runtime.cpp: UnloadUnused); main thread only
void ClientSize(int* w, int* h);  // win32_player.cpp
namespace {
uint32_t Mono(const char* name, std::initializer_list<uint32_t> args) {
    static std::map<std::string, uint32_t> at;
    uint32_t& f = at[name];
    if (!f) f = MonoExport(name);
    return f ? GuestCall(f, args) : 0;
}
struct Text {  // a C string for the length of a call
    uint32_t at;
    explicit Text(const std::string& s) : at(GuestStrdup(s.c_str())) {}
    ~Text() { HeapFree(at); }
};
struct Keep {  // the garbage collector does not see the host's variables
    uint32_t object, handle;
    explicit Keep(uint32_t o) : object(o), handle(o ? Mono("mono_gchandle_new", {o, 1}) : 0) {}
    ~Keep() { if (handle) Mono("mono_gchandle_free", {handle}); }
    Keep(const Keep&) = delete;
};
uint32_t Class(const char* image, const char* space, const char* name) {
    static std::map<std::string, uint32_t> known;
    uint32_t& k = known[std::string(space) + "." + name];
    if (!k) {
        Text i(image), s(space), n(name);
        if (const uint32_t im = Mono("mono_image_loaded", {i.at})) k = Mono("mono_class_from_name", {im, s.at, n.at});
    }
    return k;
}
uint32_t Engine(const char* name) { return Class("UnityEngine", "UnityEngine", name); }
uint32_t Game(const char* name) { return Class("Assembly-CSharp", "", name); }
// Calls a method by its description, ":name(types)"; arguments as mono_runtime_invoke wants them.
uint32_t Invoke(uint32_t klass, const char* what, uint32_t self, std::initializer_list<uint32_t> args = {}) {
    static std::map<std::string, uint32_t> known;
    if (!klass) return 0;
    uint32_t& m = known[std::to_string(klass) + what];
    if (!m) {
        Text t(std::string("*") + what);
        const uint32_t d = Mono("mono_method_desc_new", {t.at, 1});
        for (uint32_t k = klass; k && !m; k = Mono("mono_class_get_parent", {k})) m = Mono("mono_method_desc_search_in_class", {d, k});
        Mono("mono_method_desc_free", {d});
        if (!m) { Log("ui: no method %s", what); return 0; }
    }
    const uint32_t a = HeapAlloc(4 * 8);
    uint32_t n = 1;
    W32(a, 0);
    for (uint32_t v : args) W32(a + 4 * n++, v);
    const uint32_t r = Mono("mono_runtime_invoke", {m, self, a + 4, a});
    const uint32_t thrown = R32(a);
    HeapFree(a);
    if (thrown) { Log("ui: %s threw", what); return 0; }
    return r;
}
std::string String(uint32_t s) {
    if (!s) return "";
    const uint32_t p = Mono("mono_string_to_utf8", {s});
    std::string r = p ? Str(p) : "";
    if (p) Mono("g_free", {p});
    return r;
}
struct V3 { float x, y, z; };
V3 Vector(uint32_t boxed) { V3 v = {}; if (boxed) memcpy(&v, Ptr<void>(Mono("mono_object_unbox", {boxed})), sizeof v); return v; }
int32_t Int(uint32_t boxed) { return boxed ? int32_t(R32(Mono("mono_object_unbox", {boxed}))) : 0; }
std::string Path(uint32_t transform) {
    std::string s;
    for (uint32_t t = transform; t; t = Invoke(Engine("Transform"), ":get_parent()", t)) s = "/" + String(Invoke(Engine("Object"), ":get_name()", t)) + s;
    return s;
}
uint32_t AllOf(uint32_t klass) {  // active objects of a class
    if (!klass) return 0;
    const uint32_t type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {klass})});
    return Invoke(Engine("Object"), ":FindObjectsOfType(System.Type)", 0, {type});
}
uint32_t Length(uint32_t array) { return array ? R32(array + 12) : 0; }
uint32_t Item(uint32_t array, uint32_t i) { return R32(array + 16 + 4 * i); }
uint32_t FieldAt(uint32_t object, const char* name) {  // its guest address
    if (!object) return 0;
    static std::map<std::string, uint32_t> known;
    const uint32_t klass = Mono("mono_object_get_class", {object});
    uint32_t& at = known[std::to_string(klass) + name];
    if (!at) {
        Text t(name);
        if (const uint32_t f = Mono("mono_class_get_field_from_name", {klass, t.at})) at = Mono("mono_field_get_offset", {f});
        if (!at) { Log("ui: no field %s", name); return 0; }
    }
    return object + at;
}
uint32_t Field(uint32_t object, const char* name) { const uint32_t a = FieldAt(object, name); return a ? R32(a) : 0; }
uint32_t StaticField(uint32_t klass, const char* name, const uint32_t* set = nullptr) {  // of reference type, or a small value
    if (!klass) return 0;
    static std::map<std::string, uint32_t> known;
    uint32_t& f = known[std::to_string(klass) + name];
    if (!f) { Text t(name); f = Mono("mono_class_get_field_from_name", {klass, t.at}); }
    const uint32_t table = f ? Mono("mono_class_vtable", {Mono("mono_domain_get", {}), klass}) : 0;
    if (!table) return 0;
    const uint32_t out = HeapAlloc(4);
    W32(out, 0);
    if (set) W32(out, *set);
    Mono(set ? "mono_field_static_set_value" : "mono_field_static_get_value", {table, f, out});
    const uint32_t r = R32(out);
    HeapFree(out);
    return r;
}
uint32_t CameraFor(uint32_t object) {
    const int32_t layer = Int(Invoke(Engine("GameObject"), ":get_layer()", object));
    const uint32_t a = HeapAlloc(4);
    W32(a, uint32_t(layer));
    const uint32_t c = Invoke(Game("NGUITools"), ":FindCameraForLayer(int)", 0, {a});
    HeapFree(a);
    return c;
}
V3 OnScreen(uint32_t camera, V3 p) {
    const uint32_t a = HeapAlloc(12);
    memcpy(Ptr<void>(a), &p, 12);
    const V3 r = Vector(Invoke(Engine("Camera"), ":WorldToScreenPoint(UnityEngine.Vector3)", camera, {a}));
    HeapFree(a);
    return r;
}
}  // namespace

// The game writes the name of every language with a system font before it offers the language, and Unity looks for those in
// C:\\Windows\\Fonts: Arial, which iOS and macOS have, is linked there. The bold one too: without it Unity draws the plain
// letters stretched, but no further apart, and the headings of the Russian book ran together.
void ProvideFonts() {
    const std::string dir = HostPath("C:\\Windows\\Fonts");
    for (size_t i = 1; i <= dir.size(); ++i) if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0755);
    const std::pair<CFStringRef, const char*> fonts[] = {{CFSTR("ArialMT"), "/arial.ttf"}, {CFSTR("Arial-BoldMT"), "/arialbd.ttf"}};
    for (const auto& [name, file] : fonts) {
        const std::string to = dir + file;
        CTFontRef font = CTFontCreateWithName(name, 12, nullptr);
        CFURLRef url = font ? static_cast<CFURLRef>(CTFontCopyAttribute(font, kCTFontURLAttribute)) : nullptr;
        char from[1024] = "";
        if (url) { CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8*>(from), sizeof from); CFRelease(url); }
        if (font) CFRelease(font);
        struct stat st;
        if (lstat(to.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) unlink(to.c_str());
        if (*from) symlink(from, to.c_str());
        Log("ui: system font %s, %s", from, access(to.c_str(), R_OK) == 0 ? "readable" : "cannot be read");
    }
}

// Moves an object up or down to a height in the picture.
void PlaceAt(uint32_t cam, uint32_t transform, V3 screen, float y) {
    int w, h;
    ClientSize(&w, &h);
    screen.y = float(h) - y;
    const uint32_t a = HeapAlloc(12);
    memcpy(Ptr<void>(a), &screen, 12);
    const V3 world = Vector(Invoke(Engine("Camera"), ":ScreenToWorldPoint(UnityEngine.Vector3)", cam, {a}));
    memcpy(Ptr<void>(a), &world, 12);
    Invoke(Engine("Transform"), ":set_position(UnityEngine.Vector3)", transform, {a});
    HeapFree(a);
}
// The menus are placed from the middle of the screen, so in larger ones the lines nearest to the upper and lower edge would be
// cut off: every control there is brought back in. Pages wait beside the screen, so those are left alone.
void KeepOnScreen(uint32_t cam) {
    int w, h;
    ClientSize(&w, &h);
    const float top = 40.f * h / 720, bottom = 678.f * h / 720;
    const uint32_t list = StaticField(Game("UIKeyNavigation"), "list");
    for (uint32_t i = 0; i < (list ? Field(list, "size") : 0); ++i) {
        const uint32_t one = Item(Field(list, "buffer"), i);
        if (!one || !Field(one, "m_CachedPtr")) continue;  // of a page that is gone
        const uint32_t t = Invoke(Engine("Component"), ":get_transform()", one);
        const V3 at = OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", t)));
        const float y = float(h) - at.y;
        if (at.x < 0 || at.x > w || y < -200 || y > h + 200) continue;
        if (y < top - 1 || y > bottom + 1) PlaceAt(cam, t, at, y < top ? top : bottom);
    }
}
uint32_t Child(uint32_t transform, const char* path) {  // an inactive one too
    Text t(path);
    Keep s(Mono("mono_string_new", {Mono("mono_domain_get", {}), t.at}));
    return Invoke(Engine("Transform"), ":Find(string)", transform, {s.object});
}
uint32_t Find(const char* path) {  // an active object's transform by its whole path
    Text t(path);
    Keep s(Mono("mono_string_new", {Mono("mono_domain_get", {}), t.at}));
    const uint32_t o = Invoke(Engine("GameObject"), ":Find(string)", 0, {s.object});
    return o ? Invoke(Engine("GameObject"), ":get_transform()", o) : 0;
}
void SetScale(uint32_t transform, float to) {
    const V3 size = {to, to, 1};
    const uint32_t a = HeapAlloc(12);
    memcpy(Ptr<void>(a), &size, 12);
    Invoke(Engine("Transform"), ":set_localScale(UnityEngine.Vector3)", transform, {a});
    HeapFree(a);
}
float Angle(uint32_t cam) {
    float now = 0;
    if (const uint32_t boxed = Invoke(Engine("Camera"), ":get_fieldOfView()", cam)) memcpy(&now, Ptr<void>(Mono("mono_object_unbox", {boxed})), 4);
    return now;
}
void SetAngle(uint32_t cam, float to) {
    const uint32_t a = HeapAlloc(4);
    memcpy(Ptr<void>(a), &to, 4);
    Invoke(Engine("Camera"), ":set_fieldOfView(single)", cam, {a});
    HeapFree(a);
}
// The round gauge keeps its own size and place, whatever the scale: the attack buttons stand around it (gauge in ios/controls/Layout.swift).
void Gauge(uint32_t cam, uint32_t root, float scale) {
    const uint32_t t = Child(root, "Camera_HUD/ToggleableHud/HealthBars/HealthBars (1)");
    if (!t) return;
    int w, h;
    ClientSize(&w, &h);
    V3 at = OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", t)));
    const float x = w - 0.171f * h, y = h - 0.143f * h;
    if (std::fabs(at.x - x) < 1 && std::fabs(h - at.y - y) < 1) return;
    SetScale(t, 1 / scale);
    at.x = x;
    PlaceAt(cam, t, at, y);
}
// The row of five save slots, wider than the picture: made to fit. Before and after: how far a slot reaches, in steps between two.
void FitSlots(uint32_t cam, uint32_t row, const std::string& in, float before, float after) {
    if (!row || !(Int(Invoke(Engine("GameObject"), ":get_activeInHierarchy()", Invoke(Engine("Component"), ":get_gameObject()", row))) & 1)) return;
    const uint32_t one = Child(row, (in + "Button - Slot 1").c_str()), five = Child(row, (in + "Button - Slot 5").c_str());
    if (!one || !five) return;
    int w, h;
    ClientSize(&w, &h);
    auto on = [&](uint32_t t) { return OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", t))); };
    const float a = on(one).x, b = on(five).x, step = (b - a) / 4, left = a - before * step, right = b + after * step;
    if (step <= 0 || left < -w / 2.f || left > w / 2.f || (left >= 12 && right <= w - 12)) return;  // fits, or the page is still sliding in
    const float ratio = std::min(1.f, (w - 40) / (right - left));
    V3 at = on(row);
    const float now = Vector(Invoke(Engine("Transform"), ":get_localScale()", row)).x;
    Log("ui: save slots %g to %g, scale %g to %g", left, right, now, now * ratio);
    SetScale(row, now * ratio);
    at.x += 20 - (at.x + (left - at.x) * ratio);
    PlaceAt(cam, row, at, h - at.y);
}
void TitleScreen(uint32_t cam, uint32_t root) {
    int w, h;
    ClientSize(&w, &h);
    for (const char* path : {"Early Access Blurb/Title_Classic", "Panel - Main/Title_Classic"}) {  // the main menu's, the pause menu's
        const uint32_t logo = Child(root, path);
        if (!logo) continue;
        const V3 at = OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", logo)));
        const float y = float(h) - at.y, want = 118.f * h / 720;
        if (y < want - 1) PlaceAt(cam, logo, at, want);
    }
    for (const char* path : {"Menu/Panel - Options/Option Panel_Graphics(Clone)/Window", "LeftScreenAnchor/Panel - Options/Option Panel_Graphics(Clone)/Window"}) {  // its tabs down from the edge
        const uint32_t page = Child(root, path);
        if (!page) continue;
        const uint32_t tab = Child(page, "DynamicAspectRatioContainer/Display/Button - Display");
        const float y = tab ? float(h) - OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", tab))).y : 0, want = 42.f * h / 720;
        if (y > 0 && y < want - 1) {
            const V3 at = OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", page)));
            PlaceAt(cam, page, at, float(h) - at.y + want - y);
        }
    }
    FitSlots(cam, Child(root, "Menu/Panel - SP Save slots/Slots"), "DynamicAspectRatioContainer/", 0, 0.92f);
    FitSlots(cam, Child(root, "Panel - Save Slot Selection Screen/Slots"), "DynamicAspectRatioContainer/", 0, 0.92f);
    // The language list: lines a finger can hit.
    if (const uint32_t t = Child(root, "Early Access Blurb/Option - Language/Popup List")) {
        static uint32_t done = 0;
        const uint32_t type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Game("UIPopupListIcon")})});
        const uint32_t list = Invoke(Engine("Component"), ":GetComponent(System.Type)", t, {type});
        if (list && Field(list, "fontSize") != done) {
            done = Field(list, "fontSize") * 7 / 4;
            W32(FieldAt(list, "fontSize"), done);
            const float icons = RF32(FieldAt(list, "iconWidth")) * 1.75f, gap = 9;
            memcpy(Ptr<void>(FieldAt(list, "iconWidth")), &icons, 4);
            memcpy(Ptr<void>(FieldAt(list, "padding") + 4), &gap, 4);
            if (const uint32_t flag = Child(t, "PopupTexture")) SetScale(flag, 1.75f);
        }
    }
}

// Larger menus for a finger: each menu camera sees less, and NGUI lays the anchored parts out again by itself. A perspective
// camera (the main menu) gets a smaller angle; for the others UIRoot gives the screen's height fewer units.
// "uiscale 1.3" in input_now, FOREST_UI_SCALE.
float g_ui_scale = getenv("FOREST_UI_SCALE") ? float(atof(getenv("FOREST_UI_SCALE"))) : 1.25f;
// What the keys under "More" would do now: bit 0 map, 1 pedometer or compass, 2 radio, 3 sleep here, 4 a shelter but too early to
// sleep. The game ignores the keys without a word otherwise. -1: not known (yet). ask: look again at the next tick.
static int g_tools = -1;
static bool g_tools_asked = false;
int Tools(bool ask) {
    if (ask) { g_tools = -1; g_tools_asked = true; }
    return g_tools;
}
static uint32_t TypeOf(uint32_t klass) { return klass ? Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {klass})}) : 0; }
// Asked for whenever "More" is opened. Only what belongs to the player or is a few metres away is looked at: a search through
// everything there is (AllOf) stopped the test phone for 0.4 s each time.
static void LookAtTools() {
    const auto begun = std::chrono::steady_clock::now();
    const uint32_t body = StaticField(Class("Assembly-CSharp", "TheForest.Utils", "LocalPlayer"), "Transform");
    if (!body) return;
    auto enabled = [](uint32_t o) { return Int(Invoke(Engine("Behaviour"), ":get_enabled()", o)) & 1; };
    int now = 0;
    // A controller of a special item is switched on while the player owns the item (the radio's: in a network game only).
    static const uint32_t yes = HeapAlloc(4), ball = HeapAlloc(16);
    W32(yes, 1);
    Keep items(Invoke(Engine("Component"), ":GetComponentsInChildren(System.Type,bool)", body, {TypeOf(Class("Assembly-CSharp", "TheForest.Items.Special", "SpecialItemControlerBase")), yes}));
    if (!Length(items.object)) return;
    static const std::pair<const char*, int> kBits[] = {{"MapControler", 1}, {"PedometerControler", 2}, {"CompassControler", 2}, {"TalkyWalkyControler", 4}};
    for (uint32_t i = 0; i < Length(items.object); ++i) {
        const uint32_t o = Item(items.object, i);
        for (const auto& [name, bit] : kBits)
            if (Mono("mono_object_get_class", {o}) == Class("Assembly-CSharp", "TheForest.Items.Special", name) && enabled(o)) now |= bit;
    }
    if (!(Int(Invoke(Class("bolt", "", "BoltNetwork"), ":get_isRunning()", 0)) & 1)) now &= ~4;  // owned or not, alone it does nothing
    const V3 at = Vector(Invoke(Engine("Transform"), ":get_position()", body));
    const float reach = 10;
    memcpy(Ptr<void>(ball), &at, 12); memcpy(Ptr<void>(ball + 12), &reach, 4);
    Keep near(Invoke(Engine("Physics"), ":OverlapSphere(UnityEngine.Vector3,single)", 0, {ball, ball + 12}));
    const uint32_t shelter = TypeOf(Game("ShelterTrigger"));
    for (uint32_t i = 0; i < Length(near.object); ++i) {
        const uint32_t o = Invoke(Engine("Component"), ":GetComponentInParent(System.Type)", Item(near.object, i), {shelter});
        if (!o || !enabled(o)) continue;  // switched on while the player looks at it
        const uint32_t icon = Field(o, "SleepIcon");
        if (icon) now |= Int(Invoke(Engine("GameObject"), ":get_activeSelf()", icon)) & 1 ? 8 : 16;
    }
    g_tools = now;
    Log("ui: keys under More: %d, %u items, %u things near, %.1f ms", now, Length(items.object), Length(near.object), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count());
    if (getenv("FOREST_TOOLS_CHECK")) {  // tests: what a search through everything finds
        const auto from = std::chrono::steady_clock::now();
        Keep all(AllOf(Class("Assembly-CSharp", "TheForest.Items.Special", "SpecialItemControlerBase"))), s(AllOf(Game("ShelterTrigger")));
        int on = 0;
        for (uint32_t i = 0; i < Length(s.object); ++i) {
            on += enabled(Item(s.object, i));
            const V3 v = Vector(Invoke(Engine("Transform"), ":get_position()", Invoke(Engine("Component"), ":get_transform()", Item(s.object, i))));
            Log("ui: a shelter at %.0f %.0f %.0f", v.x, v.y, v.z);
        }
        Log("ui: all: %u items, %u shelters, %d looked at, %.1f ms", Length(all.object), Length(s.object), on, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
    }
}
// The game's switch for a 32-bit Windows: smaller textures, simpler shadows and water. Returns what it was.
uint32_t Small(uint32_t on) {
    const uint32_t was = StaticField(Game("PlayerPreferences"), "is32bit");
    if (was != on) StaticField(Game("PlayerPreferences"), "is32bit", &on);
    return was;
}
// For LauncherGraphics in runtime.cpp. The settings are plain numbers behind the object's head of 12 bytes (Unity's pointer).
std::vector<uint8_t> GraphicsNow() {
    const uint32_t k = Game("TheForestQualitySettings"), q = StaticField(k, "userSettings");
    if (!q) return {};
    const uint32_t size = Mono("mono_class_instance_size", {k}), preset = StaticField(k, "Preset");
    std::vector<uint8_t> v(size - 12 + 4);
    memcpy(v.data(), &preset, 4);
    memcpy(v.data() + 4, Ptr<void>(q + 12), size - 12);
    return v;
}
void GraphicsBack(const std::vector<uint8_t>& was) {
    const uint32_t k = Game("TheForestQualitySettings"), q = StaticField(k, "userSettings");
    if (was.empty() || !q) return;
    if (memcmp(Ptr<void>(q + 12), was.data() + 4, was.size() - 4)) {
        static int said = 0;
        if (said++ < 20) Log("options: the launcher's graphics settings put back");
        memcpy(Ptr<void>(q + 12), was.data() + 4, was.size() - 4);
    }
    uint32_t preset;
    memcpy(&preset, was.data(), 4);
    StaticField(k, "Preset", &preset);
}
float g_shadow_part = -1;  // of the distance the game wants; `quality shadowPart=0.5` in input_now
void NearerShadows() {
    if (g_shadow_part < 0) {
        const char* gfx = getenv("FOREST_GFX");
        g_shadow_part = gfx && *gfx == '0' ? 0.6f : 1;
    }
    if (g_shadow_part >= 1) return;
    static const uint32_t n = HeapAlloc(4);
    const uint32_t k = Engine("QualitySettings"), now = Invoke(k, ":get_shadowDistance()", 0);
    if (!now) return;
    const float metres = RF32(Mono("mono_object_unbox", {now})) * g_shadow_part;
    memcpy(Ptr<void>(n), &metres, 4);
    Invoke(k, ":set_shadowDistance", 0, {n});
}
void HideGraphicsRows(uint32_t options) {  // what cannot be changed here is not shown
    static const uint32_t off = HeapAlloc(4);
    W32(off, 0);
    for (const char* row : {"Preset", "MaterialQuality", "Antialias", "Gi", "Bloom", "FilmGrain", "ChromaticAberation", "Dof", "ScreenSpaceReflection", "SunshineOcclusion", "VolumetricsType",
                            "VolumetricClouds", "Shadows", "FarShadows", "Scatter", "SSAOType", "SSAO", "MotionBlur", "GrassMode", "Grass", "GrassD", "Resolution", "PostEffectsSystem", "DrawDistance",
                            "TerrainQuality", "TextureQuality", "MaxFrameRate", "LowQualityPhysics", "ReflexionMode", "OceanQuality", "Fullscreen", "VSync", "VoiceCount"}) {
        const uint32_t list = Field(options, row);
        if (!list || !R32(list + 8)) continue;  // not on this screen, or destroyed
        const uint32_t at = Invoke(Engine("Component"), ":get_transform()", list), over = at ? Invoke(Engine("Transform"), ":get_parent()", at) : 0;
        if (const uint32_t object = over ? Invoke(Engine("Component"), ":get_gameObject()", over) : 0) Invoke(Engine("GameObject"), ":SetActive(bool)", object, {off});
    }
}
// Mono's garbage collector stops the game for 0.1 s on the Mac and 0.3 s on an iPhone, every half a minute, because it keeps its
// heap as small as it can. There is memory to spare: no collection below kRoomy, and a wide margin above it. The addresses are
// Boehm's GC_dont_gc and GC_free_space_divisor in the game's mono.dll, checked by the code that uses them.
void RareCollections() {
    constexpr uint32_t kCode = 0x1010bf70u, kDont = 0x101f7058u, kDivisor = 0x101f4608u, kRoomy = 400;
    static const uint32_t size = MonoExport("mono_gc_get_heap_size");
    static const bool known = size && R64(kCode) == 0x39ff335756ec8b55ull && R32(kCode + 0x11) == kDont && R32(kCode + 0x78) == kDivisor;
    static int was = 0;
    if (!known) return;
    const bool plenty = M2AvailPhysBytes() >> 20 > 1024;
    const uint32_t heap = GuestCall(size, {}) >> 20;
    const int now = plenty ? heap < kRoomy : 0;
    if (now == was) return;
    Log("garbage collector: %s, heap %u MiB", now ? "rests" : "works", heap);
    static const uint32_t theirs = R32(kDivisor);
    W32(kDont, R32(kDont) + uint32_t(now - was));  // a count: Mono has its own reasons to stop it for a while
    W32(kDivisor, plenty ? 1 : theirs);
    was = now;
}
// The game limits itself to 60 frames a second whenever a game starts or the inventory opens (TitleScreen.Update,
// PlayerInventory.PauseTimeInInventory). The limit and the pacing are the port's (d3d9.cpp): two at once make uneven frames.
void OnlyOneLimit() {
    static const uint32_t none = [] { const uint32_t n = HeapAlloc(4); W32(n, uint32_t(-1)); return n; }();
    const uint32_t k = Engine("Application"), now = Invoke(k, ":get_targetFrameRate()", 0);
    if (!now || int(R32(Mono("mono_object_unbox", {now}))) <= 0) return;
    Invoke(k, ":set_targetFrameRate", 0, {none});
    static bool said = false;
    if (!said) { said = true; Log("fps: the game's own limit taken off"); }
}
// Below 30 frames a second the game draws trees, bushes and rocks nearer and nearer, down to a third of their distance, so they
// jump in and out on a phone that stays at 25 to 30. It may do so from 20 on: below that every frame counts.
void DistancesHold() {
    static uint32_t done = 0;
    const uint32_t m = StaticField(Game("LOD_Manager"), "instance"), at = m ? FieldAt(m, "TargetFPS") : 0;
    if (!at || RF32(at) != 30.f) return;
    const float ours = 20.f;
    memcpy(Ptr<void>(at), &ours, 4);
    if (!done++) Log("distances: they shrink below %.0f frames a second, not below 30", ours);
}
// The menu's grass settings do not reach the terrain (it kept 250 m and 0.35 whatever was chosen), and grass is a quarter of
// the GPU's frame: the port hands them over itself.
void GrassAsChosen() {
    static const uint32_t n = HeapAlloc(4);
    const uint32_t q = StaticField(Game("TheForestQualitySettings"), "userSettings"), k = Engine("Terrain"), land = Invoke(k, ":get_activeTerrain()", 0);
    if (!q || !land) return;
    auto hand = [&](const char* get, const char* set, const char* field) {
        const uint32_t at = FieldAt(q, field), now = Invoke(k, get, land);
        if (!at || !now) return;
        const float want = RF32(at), is = RF32(Mono("mono_object_unbox", {now}));
        if (want < 0 || std::fabs(want - is) < 0.001f) return;
        W32(n, R32(at));
        Invoke(k, set, land, {n});
        static int said = 0;
        if (said++ < 6) Log("grass: %s %.2f -> %.2f", field, is, want);
    };
    hand(":get_detailObjectDistance()", ":set_detailObjectDistance", "GrassDistance");
    hand(":get_detailObjectDensity()", ":set_detailObjectDensity", "GrassDensity");
}
// The light between the trees (Sunshine) has a shadow map of its own, 75 to 280 draws, painted anew for every picture. The
// component knows how to rest: every fifth picture is enough for it, as the map is looked up in the world and not on the
// screen, and reaches 4 m further than needed for what the player walks meanwhile. sunshine_every=1: as before.
int g_rays_every = 0;  // `quality rays=N`
void LightRests() {
    if (!g_rays_every) g_rays_every = SettingInt("sunshine_every", 5);
    const int every = g_rays_every;
    const uint32_t klass = Game("Sunshine"), o = klass && every > 1 ? StaticField(klass, "Instance") : 0;
    const uint32_t how = FieldAt(o, "UpdateInterval"), frames = FieldAt(o, "UpdateIntervalFrames"), further = FieldAt(o, "UpdateIntervalPadding");
    if (!how || !frames || !further || (R32(how) == 1 && R32(frames) == uint32_t(every))) return;
    Log("light: painted every %d pictures (was: way %u, %u, %.1f m)", every, R32(how), R32(frames), RF32(further));
    const float metres = std::max(4.0f, RF32(further));
    W32(how, 1); W32(frames, uint32_t(every)); memcpy(Ptr<void>(further), &metres, 4);
}
void KeepRegistry();
void DumpQuality(const char* line);
void DumpEffects(const char* line);
std::atomic<uint32_t> g_log_us{0}, g_log_most{0};
struct LogCost {  // what the log itself takes, told in the log
    std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
    ~LogCost() {
        const uint32_t us = uint32_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count());
        g_log_us += us;
        if (us > g_log_most) g_log_most = us;
    }
};
// The log is all there is to know about a game on the phone: where the player is and what they do, every 5 s and at each change.
void PlayLog() {
    LogCost cost;
    static uint32_t inventory = 0;
    static int view = -2, cave = -1, day = -1;
    static bool told = false;
    static auto began = std::chrono::steady_clock::now(), last = began;
    const uint32_t local = Class("Assembly-CSharp", "TheForest.Utils", "LocalPlayer"), body = StaticField(local, "Transform");
    if (!body) {
        if (inventory) Log("play: no player any more"), g_world_left = true;
        inventory = 0; told = false; view = -2; cave = day = -1;
        began = std::chrono::steady_clock::now();
        return;
    }
    if (!inventory) {
        inventory = StaticField(local, "Inventory");
        if (!inventory) return;
        Log("play: the player is there");
    }
    inventory = StaticField(local, "Inventory");  // the collector may have moved on
    const auto now = std::chrono::steady_clock::now();
    if (const int v = inventory ? int(Field(inventory, "_currentView")) : -1; v != view) {
        static const char* names[] = {"loading", "waking up", "world", "bag", "closing the bag", "book", "pause", "death", "loot", "sleep", "end crash", "player list"};
        Log("play: view: %s", v >= 0 && v < 12 ? names[v] : v == -1 ? "plane crash" : "?"); view = v; }
    if (const int v = int(StaticField(Game("Clock"), "InCave") & 0xff); v != cave) { Log("play: %s", v ? "in a cave" : "in the open"); cave = v; }
    if (const int v = int(StaticField(Game("Clock"), "Day")); v != day) { Log("play: day %d", v); day = v; }
    if (!told && now - began > std::chrono::seconds(15)) { told = true; DumpQuality("quality"); DumpEffects("effects"); }
    if (now - last < std::chrono::seconds(5)) return;
    const double secs = std::chrono::duration<double>(now - last).count();
    last = now;
    auto vector = [](uint32_t boxed) { float f[3] = {}; if (boxed) memcpy(f, Ptr<void>(Mono("mono_object_unbox", {boxed})), sizeof f); return std::array<float, 3>{f[0], f[1], f[2]}; };
    static std::array<float, 3> before = {};
    const std::array<float, 3> at = vector(Invoke(Engine("Transform"), ":get_position()", body));
    const uint32_t cam = Invoke(Engine("Camera"), ":get_main()", 0), eye = cam ? Invoke(Engine("Component"), ":get_transform()", cam) : 0;
    const std::array<float, 3> look = vector(eye ? Invoke(Engine("Transform"), ":get_eulerAngles()", eye) : 0);
    auto real = [](uint32_t object, const char* name) { const uint32_t f = object ? FieldAt(object, name) : 0; return f ? RF32(f) : -1.0f; };
    const uint32_t sky = StaticField(Game("TheForestAtmosphere"), "Instance"), stats = StaticField(local, "Stats");
    Log("play: at %.0f %.0f %.0f, looking %.0f, %.0f down, %.1f m/s; time of day %.0f, health %.0f, stamina %.0f", at[0], at[1], at[2], look[1], look[0] > 180 ? look[0] - 360 : look[0],
        hypotf(at[0] - before[0], at[2] - before[2]) / secs, real(sky, "TimeOfDay"), real(stats, "Health"), real(stats, "Stamina"));
    before = at;
}
void HeapTick();  // heapcheck.cpp
// The player still pumps messages while and after it closes Mono: 0.19 crashed there on the way out, 0.34 when a finger came down.
bool MonoClosing() {
    static bool closing = false;
    return closing = closing || Mono("mono_runtime_is_shutting_down", {});
}
void UiTick() {  // main thread, a few times a second
    HeapTick();
    static bool over = false;
    static std::chrono::steady_clock::time_point since;
    if (!over && MonoClosing()) { over = true; since = std::chrono::steady_clock::now(); Log("play: the game is closing"); }
    if (over) {  // all is cleaned up by then, and it would wait for ever for a last message to its window
        if (std::chrono::steady_clock::now() - since < std::chrono::seconds(1)) return;
        KeepRegistry();
        Log("play: closed");
        fflush(nullptr);
        _exit(0);
    }
    PlayLog();
    OnlyOneLimit();
    DistancesHold();
    GrassAsChosen();
    LightRests();
    RareCollections();
    if (g_tools_asked) { g_tools_asked = false; LookAtTools(); }
    struct Kept { float theirs = 0, ours = 0; };
    static std::map<uint32_t, Kept> seen;  // camera or UIRoot -> the game's value, ours
    auto scaled = [](uint32_t object, float now, float (*change)(float)) {  // the game sets a value anew when a scene loads
        Kept& k = seen[object];
        if (std::fabs(now - k.ours) > 0.01f) { k.theirs = now; return change(now); }
        return change(k.theirs);
    };
    // Menus only: the player's own camera, with the hands and the book in them, stays as the game sets it.
    const uint32_t list = StaticField(Game("UICamera"), "list");
    for (uint32_t i = 0; i < (list ? Field(list, "size") : 0); ++i) {
        const uint32_t one = Item(Field(list, "buffer"), i), cam = one ? Invoke(Game("UICamera"), ":get_cachedCamera()", one) : 0;
        if (!cam) continue;
        const bool flat = Int(Invoke(Engine("Camera"), ":get_orthographic()", cam)) & 1;
        const uint32_t type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Game("UIRoot")})});
        const uint32_t root = Invoke(Engine("Component"), ":GetComponentInParent(System.Type)", one, {type});
        if (!seen.count(cam)) {
            seen[cam];
            Log("ui: camera %s, %s, root %s of %u units", Path(Invoke(Engine("Component"), ":get_transform()", cam)).c_str(), flat ? "flat" : "perspective",
                root ? Path(Invoke(Engine("Component"), ":get_transform()", root)).c_str() : "none", root ? Field(root, "manualHeight") : 0);
        }
        if (flat && root) {
            const uint32_t at = FieldAt(root, "manualHeight");
            const float want = scaled(root, float(R32(at)), [](float v) { return roundf(v / g_ui_scale); });
            seen[root].ours = want;
            if (R32(at) != uint32_t(want)) W32(at, uint32_t(want));
            if (g_ui_scale > 1.01f) Gauge(cam, Invoke(Engine("Component"), ":get_transform()", root), g_ui_scale);
        } else if (!flat) {
            const float now = Angle(cam);
            const float want = scaled(cam, now, [](float v) { return 2 * atanf(tanf(v * float(M_PI) / 360) / g_ui_scale) * 180 / float(M_PI); });
            seen[cam].ours = want;
            if (std::fabs(now - want) > 0.01f) SetAngle(cam, want);
            if (g_ui_scale > 1.01f && root) {
                KeepOnScreen(cam);
                TitleScreen(cam, Invoke(Engine("Component"), ":get_transform()", root));
            }
        }
    }
}

// `ui` in input_now: everything a pointer can hit now, with its place in the picture and its components.
void DumpUi() {
    int w, h;
    ClientSize(&w, &h);
    Keep all(AllOf(Engine("Collider")));
    Log("ui: %u colliders", Length(all.object));
    for (uint32_t i = 0; i < Length(all.object); ++i) {
        const uint32_t c = Item(all.object, i), t = Invoke(Engine("Component"), ":get_transform()", c), o = Invoke(Engine("Component"), ":get_gameObject()", c), cam = CameraFor(o);
        if (!cam) continue;
        const uint32_t b = Invoke(Engine("Collider"), ":get_bounds()", c);
        if (!b) continue;
        float f[6];
        memcpy(f, Ptr<void>(Mono("mono_object_unbox", {b})), sizeof f);
        const V3 lo = OnScreen(cam, {f[0] - f[3], f[1] - f[4], f[2]}), hi = OnScreen(cam, {f[0] + f[3], f[1] + f[4], f[2]});
        std::string parts;
        const uint32_t type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Engine("MonoBehaviour")})});
        Keep list(Invoke(Engine("GameObject"), ":GetComponents(System.Type)", o, {type}));
        for (uint32_t j = 0; j < Length(list.object); ++j) parts += std::string(" ") + Str(Mono("mono_class_get_name", {Mono("mono_object_get_class", {Item(list.object, j)})}));
        Log("ui: %.0f,%.0f - %.0f,%.0f z %.2f %s:%s", lo.x, h - hi.y, hi.x, h - lo.y, lo.z, Path(t).c_str(), parts.c_str());
        if (const uint32_t p = Mono("mono_object_get_class", {Item(list.object, 0)}); Length(list.object) && !strncmp(Str(Mono("mono_class_get_name", {p})), "UIPopupList", 11)) {
            const uint32_t items = Field(Item(list.object, 0), "items");
            std::string all;
            for (uint32_t j = 0; j < Field(items, "_size"); ++j) all += " [" + String(Item(Field(items, "_items"), j)) + "]";
            Log("ui:   choices:%s, openOn %u, atlas %x, bitmapFont %x, trueTypeFont %x, enabled %d", all.c_str(), Field(Item(list.object, 0), "openOn"), Field(Item(list.object, 0), "atlas"),
                Field(Item(list.object, 0), "bitmapFont"), Field(Item(list.object, 0), "trueTypeFont"), Int(Invoke(Engine("Behaviour"), ":get_enabled()", Item(list.object, 0))) & 1);
        }
    }
}
void QuitGame() { if (!MonoClosing()) Invoke(Engine("Application"), ":Quit()", 0); }  // `quit` in input_now
// `models` in input_now: what the cameras see now, by model: how many, triangles in each, the material's shader. And the terrains.
void DumpModels() {
    const uint32_t zero = HeapAlloc(4); W32(zero, 0);
    auto name = [](uint32_t o) { return o ? String(Invoke(Engine("Object"), ":get_name()", o)) : std::string("-"); };
    auto unboxed = [](uint32_t v) { return v ? R32(Mono("mono_object_unbox", {v})) : 0u; };
    const uint32_t filter = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Engine("MeshFilter")})});
    struct Seen { int many = 0; uint32_t each = 0; };
    std::map<std::string, Seen> by;
    Keep all(AllOf(Engine("MeshRenderer")));
    for (uint32_t i = 0; i < Length(all.object); ++i) {
        const uint32_t r = Item(all.object, i);
        if (!(unboxed(Invoke(Engine("Renderer"), ":get_isVisible()", r)) & 0xff)) continue;
        const uint32_t f = Invoke(Engine("Component"), ":GetComponent(System.Type)", r, {filter});
        const uint32_t m = f ? Invoke(Engine("MeshFilter"), ":get_sharedMesh()", f) : 0, mat = Invoke(Engine("Renderer"), ":get_sharedMaterial()", r);
        if (!m) continue;
        Seen& s = by[name(m) + " | " + name(mat) + " | " + (mat ? name(Invoke(Engine("Material"), ":get_shader()", mat)) : "-")];
        ++s.many;
        s.each = unboxed(Invoke(Engine("Mesh"), ":GetIndexCount(int)", m, {zero})) / 3;
    }
    std::vector<std::pair<std::string, Seen>> list(by.begin(), by.end());
    std::sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.second.many * a.second.each > b.second.many * b.second.each; });
    for (size_t i = 0; i < std::min<size_t>(list.size(), 30); ++i) Log("models: %uk = %d x %u %s", list[i].second.many * list[i].second.each / 1000, list[i].second.many, list[i].second.each, list[i].first.c_str());
    Keep lights(AllOf(Engine("Light")));
    for (uint32_t i = 0; i < Length(lights.object); ++i) {
        const uint32_t l = Item(lights.object, i), k = Engine("Light");
        if (!(unboxed(Invoke(Engine("Behaviour"), ":get_isActiveAndEnabled()", l)) & 0xff)) continue;
        const uint32_t b = unboxed(Invoke(k, ":get_intensity()", l)), c = unboxed(Invoke(k, ":get_range()", l));
        float bright, range; memcpy(&bright, &b, 4); memcpy(&range, &c, 4);
        Log("models: light %s, type %u, shadows %u, intensity %.2f, range %.0f", Path(Invoke(Engine("Component"), ":get_transform()", l)).c_str(), unboxed(Invoke(k, ":get_type()", l)), unboxed(Invoke(k, ":get_shadows()", l)), bright, range);
    }
    Keep cameras(AllOf(Engine("Camera")));
    for (uint32_t i = 0; i < Length(cameras.object); ++i) {
        const uint32_t c = Item(cameras.object, i);
        if (unboxed(Invoke(Engine("Behaviour"), ":get_isActiveAndEnabled()", c)) & 0xff) Log("models: camera %s, mask %x", Path(Invoke(Engine("Component"), ":get_transform()", c)).c_str(), unboxed(Invoke(Engine("Camera"), ":get_cullingMask()", c)));
    }
    Keep lands(AllOf(Engine("Terrain")));
    for (uint32_t i = 0; i < Length(lands.object); ++i) {
        const uint32_t t = Item(lands.object, i);
        float far = 0, thick = 0;
        const uint32_t a = unboxed(Invoke(Engine("Terrain"), ":get_detailObjectDistance()", t)), b = unboxed(Invoke(Engine("Terrain"), ":get_detailObjectDensity()", t));
        memcpy(&far, &a, 4); memcpy(&thick, &b, 4);
        Log("models: terrain %s, details to %.0f, density %.2f", name(t).c_str(), far, thick);
    }
    HeapFree(zero);
}
// `effects` in input_now: the scripts on the world's camera and whether each works; `effects Name=0` switches one.
void DumpEffects(const char* line) {
    std::stringstream words(line);
    std::string one, all;
    words >> one;
    std::map<std::string, bool> want;
    while (words >> one) if (const size_t e = one.find('='); e != std::string::npos) want[one.substr(0, e)] = one[e + 1] != '0';
    const uint32_t cam = Invoke(Engine("Camera"), ":get_main()", 0);
    if (!cam) { Log("effects: no camera"); return; }
    const uint32_t o = Invoke(Engine("Component"), ":get_gameObject()", cam);
    const uint32_t type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Engine("MonoBehaviour")})});
    Keep list(Invoke(Engine("GameObject"), ":GetComponents(System.Type)", o, {type}));
    const uint32_t n = HeapAlloc(4);
    for (uint32_t j = 0; j < Length(list.object); ++j) {
        const uint32_t c = Item(list.object, j);
        const std::string name = Str(Mono("mono_class_get_name", {Mono("mono_object_get_class", {c})}));
        if (want.count(name)) { W32(n, want[name]); Invoke(Engine("Behaviour"), ":set_enabled(bool)", c, {n}); }
        all += " " + name + "=" + std::to_string(Int(Invoke(Engine("Behaviour"), ":get_enabled()", c)) & 1);
    }
    HeapFree(n);
    Log("effects:%s", all.c_str());
}
// `quality` in input_now: the game's graphics settings now in use; `quality GrassDensity=0.2 SSAO=3` changes them first.
// UnityEngine.QualitySettings, shadowProjection: 0 fits the shadow map to the view at every turn, 1 keeps it still. The game's
// UnityEngine.dll has no method for it any more, the engine still has the functions.
constexpr uint32_t kGetShadowProjection = 0x00ac0bd0, kSetShadowProjection = 0x00abe630;
void DumpQuality(const char* line) {
    const uint32_t q = StaticField(Game("TheForestQualitySettings"), "userSettings");
    std::stringstream words(line);
    std::string one;
    words >> one;
    while (words >> one) {
        const size_t e = one.find('=');
        if (one.rfind("sun.", 0) == 0) {  // a field of the shadow system
            const std::string field = one.substr(4, e == std::string::npos ? e : e - 4);
            const uint32_t at = FieldAt(StaticField(Game("Sunshine"), "Instance"), field.c_str());
            if (!at) { Log("quality: no %s", one.c_str()); continue; }
            const uint32_t was = R32(at);
            if (e != std::string::npos) {
                const float f = float(atof(one.c_str() + e + 1));
                if (one.find('.', e) != std::string::npos) memcpy(Ptr<void>(at), &f, 4); else W32(at, uint32_t(atoi(one.c_str() + e + 1)));
            }
            float f; memcpy(&f, &was, 4);
            Log("quality: %s was %d or %.3f", one.c_str(), int(was), f);
            continue;
        }
        if (one.rfind("fps=", 0) == 0) {  // Unity's own frame limit; `fps=?` only shows it
            const uint32_t n = HeapAlloc(4), k = Engine("Application");
            auto now = [&] { return int(R32(Mono("mono_object_unbox", {Invoke(k, ":get_targetFrameRate()", 0)}))); };
            const int was = now();
            W32(n, uint32_t(atoi(one.c_str() + 4)));
            if (one[4] != '?') Invoke(k, ":set_targetFrameRate", 0, {n});
            HeapFree(n);
            Log("quality: frame limit %d -> %d", was, now());
            continue;
        }
        if (sscanf(one.c_str(), "rays=%d", &g_rays_every) == 1) continue;  // sunshine_every
        if (int fit; sscanf(one.c_str(), "shadowFit=%d", &fit) == 1) {
            const uint32_t was = GuestCall(kGetShadowProjection, {});
            GuestCall(kSetShadowProjection, {uint32_t(fit)});
            Log("quality: shadow projection %u -> %u", was, GuestCall(kGetShadowProjection, {}));
            continue;
        }
        if (one.rfind("lod", 0) == 0 && one.rfind("lodBias", 0) != 0) {  // the game's own distances: "lod" shows them, lod.Trees.1=60.0 sets one, lod.TargetFPS=30.0
            const uint32_t m = StaticField(Game("LOD_Manager"), "instance");
            if (!m) continue;
            auto number = [](uint32_t at) { float f = 0; if (at) memcpy(&f, Ptr<void>(at), 4); return f; };
            if (char kind[32]; e != std::string::npos) {
                const float f = float(atof(one.c_str() + e + 1));
                if (int i; sscanf(one.c_str(), "lod.%31[A-Za-z].%d", kind, &i) == 2) {
                    const uint32_t s = Field(m, kind), base = s ? Field(s, "BaseRanges") : 0;
                    if (base && uint32_t(i) < Length(base)) memcpy(Ptr<void>(base + 16 + 4 * uint32_t(i)), &f, 4);
                } else if (sscanf(one.c_str(), "lodpart.%31[A-Za-z]", kind) == 1) {  // how much of the place's density counts for the trees
                    if (const uint32_t at = FieldAt(Field(m, "Trees"), "TreeOcclusionBonusMultiplier")) memcpy(Ptr<void>(at), &f, 4);
                } else if (sscanf(one.c_str(), "lod.%31[A-Za-z]", kind) == 1) {
                    if (const uint32_t at = FieldAt(m, kind)) { if (!strcmp(kind, "FpsQualityScaling")) Ptr<uint8_t>(at)[0] = f != 0; else memcpy(Ptr<void>(at), &f, 4); }
                }
            }
            { const uint32_t r = StaticField(Game("LOD_Manager"), "TreeOcclusionBonusRatio"); Log("quality: lod density ratio %.2f, counted %.2f", [&] { float f; memcpy(&f, &r, 4); return f; }(), number(FieldAt(Field(m, "Trees"), "TreeOcclusionBonusMultiplier"))); }
            Log("quality: lod fps scaling %d, target %.0f, fps %.1f, quality %.2f, padding %.1f", int(Field(m, "FpsQualityScaling") & 0xff), number(FieldAt(m, "TargetFPS")), number(FieldAt(m, "fps")),
                number(FieldAt(m, "currentQuality")), number(FieldAt(m, "Padding")));
            for (const char* k : {"Trees", "Bush", "Plant", "Rocks", "SmallBush", "SmallRocks", "PickUps", "CaveEntrance", "Cave", "MediumCave", "SmallCave"}) {
                const uint32_t s = Field(m, k), base = s ? Field(s, "BaseRanges") : 0, now = s ? Field(s, "currentRanges") : 0;
                std::string t;
                for (uint32_t i = 0; i < Length(base); ++i) { char b[48]; snprintf(b, sizeof b, " %.0f (now %.0f)", number(base + 16 + 4 * i), i < Length(now) ? number(now + 16 + 4 * i) : 0); t += b; }
                Log("quality: lod %s:%s", k, t.c_str());
            }
            for (const char* k : {"RangeMultiplierPerQuality", "RangeMultiplierPerQualitySmall", "StipplingRangeMultiplierPerQuality"}) {
                const uint32_t v = Field(m, k);
                std::string t;
                for (uint32_t i = 0; i < Length(v); ++i) { char b[24]; snprintf(b, sizeof b, " %.2f", number(v + 16 + 4 * i)); t += b; }
                Log("quality: lod %s%s", k, t.c_str());
            }
            continue;
        }
        if (one.rfind("shadowPart=", 0) == 0) { g_shadow_part = float(atof(one.c_str() + 11)); continue; }
        if (one.rfind("lodBias=", 0) == 0 || one.rfind("shadowDistance=", 0) == 0) {  // Unity's own
            const bool lod = one[0] == 'l';
            const uint32_t n = HeapAlloc(4), k = Engine("QualitySettings");
            const float f = float(atof(one.c_str() + e + 1));
            auto now = [&] { return RF32(Mono("mono_object_unbox", {Invoke(k, lod ? ":get_lodBias()" : ":get_shadowDistance()", 0)})); };
            const float was = now();
            memcpy(Ptr<void>(n), &f, 4);
            Invoke(k, lod ? ":set_lodBias" : ":set_shadowDistance", 0, {n});
            HeapFree(n);
            Log("quality: %s %.2f -> %.2f", lod ? "lodBias" : "shadowDistance", was, now());
            continue;
        }
        const uint32_t a = e == std::string::npos ? 0 : FieldAt(q, one.substr(0, e).c_str());
        if (!a) continue;
        const std::string v = one.substr(e + 1);
        const float f = float(atof(v.c_str()));
        if (v.find('.') != std::string::npos) memcpy(Ptr<void>(a), &f, 4);
        else W32(a, uint32_t(atoi(v.c_str())));
        if (one.rfind("ShadowLevel", 0) == 0) {
            const uint32_t n = HeapAlloc(4);
            W32(n, uint32_t(atoi(v.c_str())));
            Invoke(Game("TheForestQualitySettings"), ":SetUnityQualityFromShadowLevel", 0, {n});
            HeapFree(n);
        }
    }
    std::string all;
    for (const char* f : {"Preset", "DrawDistance", "ShadowLevel", "_cascadeCount", "FarShadowMode", "GrassMode", "SSAOType", "SSAO", "SEBloom", "CA", "Fg", "DofTech", "screenSpaceReflection", "volumetricClouds",
                          "SunshineOcclusion", "VolumetricsType", "SkyLighting", "_postEffectSystem", "Caustics", "AntiAliasing", "MotionBlur", "LightmapResolution", "LightmapUpdateIntervalFrames", "TextureQuality",
                          "ScatterResolution", "ScatterSamplingQuality", "TerrainQuality", "ReflexionMode", "OceanQuality", "MaterialQuality"})
        if (const uint32_t a = FieldAt(q, f)) all += std::string(" ") + f + "=" + std::to_string(int32_t(R32(a)));
    for (const char* f : {"GrassDistance", "GrassDensity", "LightDistance"}) if (const uint32_t a = FieldAt(q, f)) all += std::string(" ") + f + "=" + std::to_string(RF32(a));
    Log("quality:%s", all.c_str());
}
// `tree` in input_now: every active object under the menu cameras' roots, with its place and size in the picture.
void DumpTree(uint32_t t, uint32_t cam, int depth) {
    int w, h;
    ClientSize(&w, &h);
    const uint32_t o = Invoke(Engine("Component"), ":get_gameObject()", t);
    if (!(Int(Invoke(Engine("GameObject"), ":get_activeSelf()", o)) & 1)) return;
    const V3 at = OnScreen(cam, Vector(Invoke(Engine("Transform"), ":get_position()", t))), l = Vector(Invoke(Engine("Transform"), ":get_localPosition()", t));
    std::string parts;
    Keep list(Invoke(Engine("GameObject"), ":GetComponents(System.Type)", o, {Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Engine("MonoBehaviour")})})}));
    for (uint32_t j = 0; j < Length(list.object); ++j) {
        const uint32_t c = Item(list.object, j);
        if (!c) continue;
        const std::string n = Str(Mono("mono_class_get_name", {Mono("mono_object_get_class", {c})}));
        parts += " " + n;
        if (n == "UILabel") parts += "[" + String(Field(c, "mText")).substr(0, 24) + "]";
        if (n == "UILabel" || n == "UISprite" || n == "UITexture" || n == "UI2DSprite") parts += "(" + std::to_string(Field(c, "mWidth")) + "x" + std::to_string(Field(c, "mHeight")) + ")";
        if (n == "UIAnchor") parts += "(side " + std::to_string(Field(c, "side")) + ")";
    }
    Log("tree:%*s%s @%.0f,%.0f local %.0f,%.0f%s", depth + 1, "", String(Invoke(Engine("Object"), ":get_name()", t)).c_str(), at.x, h - at.y, l.x, l.y, parts.c_str());
    const uint32_t a = HeapAlloc(4), n = uint32_t(Int(Invoke(Engine("Transform"), ":get_childCount()", t)));
    for (uint32_t i = 0; i < n; ++i) { W32(a, i); if (const uint32_t k = Invoke(Engine("Transform"), ":GetChild(int)", t, {a})) DumpTree(k, cam, depth + 1); }
    HeapFree(a);
}
// `tree` in input_now: the menus on screen; `tree /HudGui/HUD_Ngui Camera_HUD`: one object, seen by a camera under it. Also lists the cameras.
void DumpUiTree(const char* line) {
    char path[200] = "", camera[200] = "";
    if (sscanf(line, "tree %199s %199s", path, camera) == 2) {
        const uint32_t t = Find(path), c = t ? Child(t, camera) : 0;
        const uint32_t type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Engine("Camera")})});
        if (c) DumpTree(t, Invoke(Engine("Component"), ":GetComponent(System.Type)", c, {type}), 0);
        return;
    }
    Keep all(Invoke(Engine("Camera"), ":get_allCameras()", 0));
    for (uint32_t i = 0; i < Length(all.object); ++i) {
        const uint32_t c = Item(all.object, i), boxed = Invoke(Engine("Camera"), ":get_fieldOfView()", c), deep = Invoke(Engine("Camera"), ":get_depth()", c);
        float fov = 0, depth = 0;
        memcpy(&fov, Ptr<void>(Mono("mono_object_unbox", {boxed})), 4);
        memcpy(&depth, Ptr<void>(Mono("mono_object_unbox", {deep})), 4);
        Log("cam: %s, angle %g, depth %g, sees %08x", Path(Invoke(Engine("Component"), ":get_transform()", c)).c_str(), fov, depth, Int(Invoke(Engine("Camera"), ":get_cullingMask()", c)));
    }
    const uint32_t list = StaticField(Game("UICamera"), "list");
    for (uint32_t i = 0; i < (list ? Field(list, "size") : 0); ++i) {
        const uint32_t one = Item(Field(list, "buffer"), i), type = Mono("mono_type_get_object", {Mono("mono_domain_get", {}), Mono("mono_class_get_type", {Game("UIRoot")})});
        if (const uint32_t root = one ? Invoke(Engine("Component"), ":GetComponentInParent(System.Type)", one, {type}) : 0)
            DumpTree(Invoke(Engine("Component"), ":get_transform()", root), Invoke(Game("UICamera"), ":get_cachedCamera()", one), 0);
    }
}
// `find CaveTriggers`: the active objects of a class, with their places in the world.
void FindAll(const char* line) {
    char name[80] = "";
    if (sscanf(line, "find %79s", name) != 1) return;
    Keep all(AllOf(Game(name)));
    for (uint32_t i = 0; i < Length(all.object) && i < 60; ++i) {
        const uint32_t t = Invoke(Engine("Component"), ":get_transform()", Item(all.object, i));
        const V3 p = Vector(Invoke(Engine("Transform"), ":get_position()", t));
        Log("find: %.0f %.0f %.0f %s", p.x, p.y, p.z, Path(t).c_str());
    }
}
// `steps 60`: how far the player's eyes move in each of the next frames, in millimetres; an even walk is an even row.
extern std::atomic<uint64_t> g_frames;
int g_steps = 0;
void Steps() {
    static uint32_t frame = 0;
    static V3 was;
    static double at = 0;
    static std::string row;
    if (g_steps <= 0 || frame == uint32_t(g_frames)) return;
    frame = uint32_t(g_frames);
    const uint32_t cam = Invoke(Engine("Camera"), ":get_main()", 0);
    if (!cam) return;
    const V3 p = Vector(Invoke(Engine("Transform"), ":get_position()", Invoke(Engine("Component"), ":get_transform()", cam)));
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    char b[48];
    snprintf(b, sizeof b, " %.0f/%.0f", std::hypot(p.x - was.x, p.z - was.z) * 1000, (now - at) * 1000);
    was = p; at = now; row += b;
    if (--g_steps == 0) { Log("steps (mm/ms):%s", row.c_str()); row.clear(); }
}
// `inst Sunshine UpdateInterval=1 UpdateIntervalPadding=4.0`: fields of a class's one Instance; without `=` shows it.
void Inst(const char* line) {
    std::stringstream words(line);
    std::string one, all;
    words >> one >> one;
    const uint32_t klass = Game(one.c_str()), o = klass ? StaticField(klass, "Instance") : 0;
    while (o && words >> one) {
        const size_t e = one.find('=');
        const uint32_t a = FieldAt(o, one.substr(0, e).c_str());
        if (!a) { all += " no " + one; continue; }
        if (e != std::string::npos) {
            const std::string v = one.substr(e + 1);
            const float f = float(atof(v.c_str()));
            if (v.find('.') != std::string::npos) memcpy(Ptr<void>(a), &f, 4); else W32(a, uint32_t(atoi(v.c_str())));
        }
        char b[96];
        snprintf(b, sizeof b, " %s=%d (%g)", one.substr(0, e).c_str(), int32_t(R32(a)), double(RF32(a)));
        all += b;
    }
    Log("inst: %08x%s", o, all.c_str());
}
// `cheat addAllItems`, `cheat goto cave1`: a command of the game's own console, for tests.
void Cheat(const char* line) {
    char name[80] = "", arg[80] = "";
    if (sscanf(line, "cheat %79s %79[^\n]", name, arg) < 1) return;
    if (!strcmp(name, "language")) {  // as the options menu does it: "cheat language русский"
        Text l(arg);
        Keep v(Mono("mono_string_new", {Mono("mono_domain_get", {}), l.at}));
        Invoke(Class("Assembly-CSharp", "TheForest.UI", "UiTranslationDatabase"), ":SetLanguage(string)", 0, {v.object});
        return;
    }
    if (!strcmp(name, "tabs")) {  // every mark in the open book as if there were news behind it
        const Keep all(AllOf(Game("SelectPageNumber")));
        for (uint32_t i = 0; i < Length(all.object); ++i) Invoke(Game("SelectPageNumber"), ":Highlight(UnityEngine.GameObject)", Item(all.object, i), {0});
        Log("ui: %u marks", Length(all.object));
        return;
    }
    static Keep* console = nullptr;
    const uint32_t klass = Class("Assembly-CSharp", "TheForest", "DebugConsole");
    if (!klass) return;
    if (!console) console = new Keep(Mono("mono_object_new", {Mono("mono_domain_get", {}), klass}));
    Text t(arg);
    Keep s(Mono("mono_string_new", {Mono("mono_domain_get", {}), t.at}));
    const bool place = strstr(name, "Family");  // these take a place and not a word; none: where the player is
    Invoke(klass, (":_" + std::string(name)).c_str(), console->object, {place ? 0u : s.object});
}
}  // namespace native
#endif
