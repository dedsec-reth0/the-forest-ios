// Which screen the game shows, from its own log: TheForest.Utils.Input.SetState writes all states at every change,
//   Input States: World : False
//   Menu : True
// The port hands over each line of Unity's log (UnityLogV in src/host/win32_player.cpp).
#include "ForestTouch.h"

#include <atomic>
#include <cstdio>
#include <cstring>

static std::atomic<int> g_context{-1};

extern "C" int forest_touch_context(void) { return g_context; }

extern "C" void forest_touch_log(const char* line) {
    static const char* const kNames[] = {"Locked", "Menu", "World", "Inventory", "Chat", "Book", "RadialWorld", "SavingMaps"};
    static const int kFirst[] = {0, 4, 1, 6, 5, 3, 2};  // the order in which Input.ForceRefreshState lets one win
    static unsigned on = 0;
    static bool reading = false;
    static const char kHead[] = "Input States: ";
    if (!strncmp(line, kHead, sizeof kHead - 1)) { line += sizeof kHead - 1; on = 0; reading = true; }
    if (!reading) return;
    char name[16], value[8];
    int id = -1;
    if (sscanf(line, "%15s : %7s", name, value) == 2)
        for (int i = 0; i < 8; ++i) if (!strcmp(name, kNames[i])) id = i;
    if (id < 0) { reading = false; return; }
    if (!strcmp(value, "True")) on |= 1u << id;
    for (int i : kFirst) if (on >> i & 1) { g_context = i; return; }
}
