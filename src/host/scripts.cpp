// Which script asset belongs to a class: Unity asks at every AddComponent and walks the list of all the game's scripts, with two
// lookups by number for each. The first opening of the bag asks for every item in it: 83% of a hitch of 426 ms on the phone.
// Here the place found last time is tried first, with the game's own step. Native_<address>: tools/recomp/player.py.
#include <stdlib.h>
#include <string.h>
#include <mutex>
#include <set>
#include <unordered_map>
#include "guest.h"
#include "guest.h"
extern "C" void f_0084ab70(Ctx* c);  // {next, end} in ecx: steps over what is gone, gives the script and moves on
namespace native {
namespace {
struct Found { uint32_t list, begin, end, at; };
uint32_t Step(Ctx* c, uint32_t walk) {
    c->ecx = walk;
    c->esp -= 4;
    W32(c->esp, 0x0084ae08u);
    f_0084ab70(c);
    return c->eax;
}
uint32_t ClassOf(uint32_t script) { const uint32_t k = R32(script + 0x70); return k ? R32(k + 4) : 0; }
}
extern "C" void Native_0084ade0(Ctx* c) {
    static thread_local std::unordered_map<uint32_t, Found> known;  // class -> where its script was
    static const bool check = getenv("FOREST_SCRIPT_CHECK") != nullptr;
    const uint32_t list = c->ecx, klass = Arg(c, 0), esp = c->esp;
    const uint32_t begin = R32(list), end = begin + ((R32(list + 4) - begin) & ~3u);
    const uint32_t walk = esp - 8;
    c->esp = walk;
    uint32_t script = 0, quick = 0;
    if (const auto it = known.find(klass); klass && it != known.end() && it->second.list == list && it->second.begin == begin && it->second.end == end) {
        W32(walk, it->second.at); W32(walk + 4, end);
        script = Step(c, walk);
        if (script && (R32(walk) != it->second.at + 4 || ClassOf(script) != klass)) script = 0;
        quick = script;
    }
    if (!script || check) {
        W32(walk, begin); W32(walk + 4, end);
        do script = Step(c, walk); while (script && ClassOf(script) != klass);
        if (script && klass) known[klass] = {list, begin, end, R32(walk) - 4};
        if (check && quick) {
            static uint32_t same = 0;
            if (quick != script) Log("scripts: WRONG for class %08x: %08x, not %08x", klass, quick, script);
            else if (++same % 100 == 0) Log("scripts: %u remembered places right", same);
        }
    }
    c->esp = esp;
    Return(c, script, 0);
}
}

// Textures go to the GPU at half their size (runtime.cpp, TextureQuality). The flat pictures of far trees and bushes were left with
// 64 x 128 dots for a whole tree, a smear 300 lines high; whole, all of them together take some 15 MB more. A texture is known by
// its number (Unity's TextureID) when the engine uploads it, on another thread and without its name.
namespace {
std::mutex g_whole_mutex;
std::set<uint32_t> g_whole;
}
extern "C" void ForestTextureNamed(uint32_t texture) {  // Texture2D*, before it is sent off
    const char* name = R32(texture + 0x1c) ? native::Ptr<char>(R32(texture + 0x1c)) : "";
    bool whole = false;
    for (const char* tree : {"billboard_atlas", "Bush", "bush05", "Mapple", "mapple", "PineTree", "WinterPine", "SmallTreeAlbedo", "SmallTreeNormal", "DeadTree01_Billboards"})
        whole |= !strncmp(name, tree, strlen(tree));
    static const bool never = getenv("FOREST_FLAT_TREES") && atoi(getenv("FOREST_FLAT_TREES")) == 0;  // 0: as the game does it
    const uint32_t id = R32(texture + 0x30);
    static const bool tell = getenv("FOREST_TEXTURES") != nullptr;
    if (tell) native::Log("texture: named %x %s%s", id, name, whole ? " WHOLE" : "");
    std::lock_guard<std::mutex> l(g_whole_mutex);
    if (whole && !never) g_whole.insert(id); else g_whole.erase(id);
}
extern "C" uint32_t ForestTextureLimit(uint32_t id, uint32_t limit) {
    if (!limit) return 0;
    static const bool tell = getenv("FOREST_TEXTURES") != nullptr;
    std::lock_guard<std::mutex> l(g_whole_mutex);
    if (tell) native::Log("texture: upload %x%s", id, g_whole.count(id) ? " WHOLE" : "");
    return g_whole.count(id) ? 0 : limit;
}
