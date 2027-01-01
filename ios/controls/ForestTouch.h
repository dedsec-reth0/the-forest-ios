// The whole joint between the touch controls (Swift) and the port (C++). Everything is called on the main thread.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void forest_touch_key(int vk, int scan, int down);      // Windows virtual key and scan code
void forest_touch_button(int button, int down);         // 0 left, 1 right
void forest_touch_look(int dx, int dy);                 // relative mouse motion, in mouse counts
void forest_touch_pointer(double x, double y);          // menu pointer, 0...1 of the game's picture
void forest_touch_wheel(int notches);                   // > 0: up
// TheForest.Utils.InputState as the game has it: 0 Locked, 1 Menu, 2 World, 3 Inventory, 4 Chat, 5 Book, 6 RadialWorld,
// 7 SavingMaps; -1 when the host cannot tell. The controls then follow their own buttons.
int forest_touch_context(void);
// What the keys under "More" would do now: 1 map, 2 pedometer or compass, 4 radio, 8 sleep, 16 a shelter but too early to sleep;
// -1 not known. ask: look again, the answer comes a moment later.
int forest_touch_tools(int ask);
void forest_touch_log(const char* line);                 // one line of Unity's log, for the above
// Implemented by the controls (Swift): put them over the game's UIWindow.
void forest_controls_attach(void* ui_window);
#ifdef __cplusplus
}
#endif
