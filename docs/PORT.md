# How the port works

Goal: run the PC version of The Forest on iPhone natively, from your own bought copy, without an emulator app and
without JIT memory. Built on [mafia2-ios](https://github.com/dedsec-reth0/mafia2-ios) and
[mafia2-re](https://github.com/VinTeRuS/mafia2-re) by **VinTeRuS**: the x86 recompiler (`third_party/x86recomp`) and the Win32
host (`src/host`) come from there.

This repository holds no game files and no code generated from them, and must stay that way.

## State

- `src/interp`: x86-32 interpreter. It runs the machine code that the game's own Mono writes, kept as plain data.
- `src/host`: memory, PE loader, Win32 functions, threads, exceptions.
- `tools/regen.sh`: C for all of mono.dll and TheForest32.exe (into `build/`, from your copy). Rare instructions and the
  code Mono compiles at run time stay with the interpreter.
- `tools/jit2c.py`: C for what Mono compiles at run time, from recordings of play on the Mac; what was never recorded is interpreted.
- The whole single-player game runs on macOS arm64 with graphics (D3D9 -> DXVK -> MoltenVK -> Metal) and sound, and on an iPhone 16 Pro
  Max as an app with its own start screen (`ios/launcher`): Steam sign-in and download of the own copy, settings, touch controls.
- Missing: multiplayer, Steam (answers "not running"), VR.

## How the game is started

`forest-host player [Unity arguments]`: `main.cpp` maps mono.dll and TheForest32.exe from the game folder (`FOREST_GAME`, default
`~/TheForest-data/game`) and calls the exe's entry point on the main thread. Everything after that is the game calling Win32
functions in `src/host`. Always pass `-force-d3d9`; `FOREST_GRAPHICS=1` turns the window on. Full command: `docs/RESUME.md`.

## How input enters the port

One place: `InputCursor`, `InputPost`, `InputRawMouse`, `InputKey` and `InputButton` in `src/host/win32_player.cpp`. They fill the
Win32 side the way Windows would; Unity and the game see an ordinary keyboard and mouse.

- keys: `InputKey` (WM_KEYDOWN/WM_KEYUP and GetKeyState), virtual-key codes
- mouse buttons, wheel and relative motion (camera): `InputRawMouse`; `InputButton` keeps the state GetKeyState reports
- pointer position in menus: `InputCursor`
- the window must have had WM_ACTIVATE, otherwise the game ignores all input (`PumpWindow` sends it)

`Translate()` in `src/host/graphics.cpp` turns SDL events into these calls; touch controls belong next to it. For tests, a file
`input_now` in the working directory is read as a script: `move x y`, `click x y`, `key E`, `hold 500 W`, `look dx dy`, `wait 300`.

## Build and test (macOS)

    tools/regen.sh             # optional: without it the interpreter runs everything, much slower
    make -C src/host -j8       # GRAPHICS=1 for a window
    build/macos/forest-host player
    bash tests/run.sh          # interpreter against Rosetta
    bash tests/managed.sh      # game methods; FOREST_GAME or ~/TheForest-data/game
    tests/recomp_x86.sh player # every translated function against its x86 code; also mono, fmod, fmodstudio, jit
    sh tools/launcher-app.sh ios   # the iPhone app; contains generated code: never publish

DXVK for this game is a copy of mafia2-ios's (`~/TheForest-data/dxvk`, branch `forest`) with `tools/patches/dxvk-forest.patch` on top, built into `build-macos` and `build-ios` there with the options of `apple/build-deps.sh`.
