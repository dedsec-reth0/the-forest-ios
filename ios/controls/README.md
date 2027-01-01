# Touch controls

Buttons, stick and camera for the iPhone, laid out for the 16 Pro Max (956 x 440 points on its side). They press the keys of the
game's default keyboard map; keys changed in the game's own options are not followed. All icons and shapes are drawn in `Icons.swift`.
The idea of an overlay on the window that feeds SDL events comes from mafia2-ios, a port based on mafia2-re by **VinTeRuS**.

| Screen | Touch | Game |
|---|---|---|
| World | stick at the left, pushed past its rim | WASD, with Shift |
| World | drag anywhere at the right; also on Attack and Block | mouse look |
| World | Attack, Block, Jump, Crouch (stays down until the next tap) | left and right button, Space, Ctrl |
| World | Take, Use, Rotate, Drop, Light, 1-4, Bag, Book, Menu | E, C, R, G, L, 1-4, I, B, Esc |
| World | More: Sleep (one touch holds the key long enough), Map, Tool, Radio, Setup; a dim one says what is missing | Z, M, P, Q, the controls' settings |
| Bag | drag to look at things, tap or Equip, Combine, Batch | pointer, left button, right button, Ctrl |
| Book | tap to point, drag to correct, tap the pointer or Choose; two fingers | pointer, left button; wheel |
| Menus | tap, drag (sliders), two fingers | click, drag, wheel |

`Layout.swift` is the table of controls, `TouchControls.swift` the overlay, `Settings.swift` the settings and the layout editor.

## Joining it to the port

`ForestTouch.h` is all of it. The iOS build adds the Swift files, `ForestTouch.cpp` and `ForestContext.cpp`, and calls

- `forest_controls_attach(uiwindow)` once SDL's window exists (`SDL_GetWindowWMInfo`, `info.uikit.window`);
- `forest_touch_log(line)` for each line in `UnityLogV` (`src/host/win32_player.cpp`): the game writes its input state there (menu, world, bag and
  book checked against logs of real runs), and
  the controls change with it. Without it they follow their own buttons and show a "Mode" button.

## Tests

    ios/controls/tests/run.sh      # layout, stick, taps, settings, the game's log, and touches on the real overlay (Mac Catalyst)
    ios/controls/demo/build.sh     # an app for the Simulator with a stand-in forest that shows every event it gets

The controls run in the game on a real iPhone 16 Pro Max (December 2026). The stand-in app was built but never seen running: the Simulators on this Mac hang (2026-12-27).
