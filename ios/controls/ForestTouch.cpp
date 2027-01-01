// Touch controls -> the port's input, as SDL events: Translate() in src/host/graphics.cpp turns them into the Win32 calls,
// so touches, a keyboard and the test script share one path. Built into the host together with src/host.
#include "ForestTouch.h"

#include <SDL2/SDL.h>
#include <cstring>

namespace native { void ClientSize(int* w, int* h); int Tools(bool ask); void Log(const char* fmt, ...); }
extern "C" int forest_touch_tools(int ask) { return native::Tools(ask != 0); }

static int g_x = 0, g_y = 0;

static SDL_Scancode FromVk(int vk) {
    if (vk >= 'A' && vk <= 'Z') return SDL_Scancode(SDL_SCANCODE_A + (vk - 'A'));
    if (vk >= '1' && vk <= '9') return SDL_Scancode(SDL_SCANCODE_1 + (vk - '1'));
    switch (vk) {
        case 0x1b: return SDL_SCANCODE_ESCAPE;
        case 0x20: return SDL_SCANCODE_SPACE;
        case 0x10: return SDL_SCANCODE_LSHIFT;
        case 0x11: return SDL_SCANCODE_LCTRL;
        case 0x0d: return SDL_SCANCODE_RETURN;
        default: return SDL_SCANCODE_UNKNOWN;
    }
}

extern "C" void forest_touch_key(int vk, int, int down) {  // the scan code comes from the port's own table
    SDL_Event e = {};
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.scancode = FromVk(vk);
    if (e.key.keysym.scancode == SDL_SCANCODE_UNKNOWN) return;
    SDL_PushEvent(&e);
    const char* name = SDL_GetScancodeName(e.key.keysym.scancode);
    const bool stick = !name[1] && strchr("WASD", name[0]);  // its four would fill the log
    if (down && !stick) native::Log("play: key %s", name);
}
extern "C" void forest_touch_button(int button, int down) {
    SDL_Event e = {};
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.button = button ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
    e.button.x = g_x; e.button.y = g_y;
    SDL_PushEvent(&e);
    if (down) native::Log("play: %s button at %d %d", button ? "right" : "left", g_x, g_y);
}
static void Motion(int dx, int dy) {
    SDL_Event e = {};
    e.type = SDL_MOUSEMOTION;
    e.motion.x = g_x; e.motion.y = g_y; e.motion.xrel = dx; e.motion.yrel = dy;
    SDL_PushEvent(&e);
}
extern "C" void forest_touch_look(int dx, int dy) { Motion(dx, dy); }
extern "C" void forest_touch_pointer(double x, double y) {
    int w = 0, h = 0;
    native::ClientSize(&w, &h);
    g_x = int(x * (w - 1) + 0.5); g_y = int(y * (h - 1) + 0.5);
    Motion(0, 0);
}
extern "C" void forest_touch_wheel(int notches) {
    SDL_Event e = {};
    e.type = SDL_MOUSEWHEEL;
    e.wheel.y = notches;
    SDL_PushEvent(&e);
}
