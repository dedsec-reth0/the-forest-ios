# How to resume

State and commands are in PORT.md. Generated code (`build/recomp`), recordings (`build/jit/run*.bin`), measurements for the compiler
(`build/forest.profdata`, `build/forest.order`) and function lists (`re/`) stay on disk but not in git: they are made from the game.
Python with pefile and capstone: `~/mafia2-re-data/venv/bin/python3`.

## Build
- Mac, as the phone runs it: `make -C src/host -j10 GRAPHICS=1 BASE=-DRECOMP_GUEST_BASE_DYNAMIC RDIR=../../build/macos/recomp-pgo
  OUT=../../build/macos-pgo`. Do not link over a program that is running.
- iPhone: `sh tools/launcher-app.sh ios` -> `build/launcher-out.*/ForestLauncher.ipa`. Version: `ios/launcher/ForestLauncher.xcodeproj`.
- C from the game: `tools/regen.sh` (edits by hand in build/recomp are lost); scripts: `tools/jit2c.py build/jit/run*.bin`, newest first.
- New recordings: `FOREST_JIT_SAVE=file`, `kill -USR1` before quitting. The log's `jit: not in C` names what is still interpreted.
- After the C has changed, measure anew: build with `PGO=gen` and an OUT/RDIR of its own, play every place, `llvm-profdata merge`,
  `tools/order.py`. A function whose shape has changed loses its old measurements without a word.

## Run and look
- In a folder of its own: `FOREST_GRAPHICS=1 MAFIA2RE_PLAY_LOG=1 forest-host player -force-d3d9 -screen-fullscreen 0 -screen-width 1176
  -screen-height 540`. A file `input_now` there is a script: keys, `click`, `look`, `cheat goto x y z`, `quit`; see ReadScript in graphics.cpp.
- `touch shot_now`: a picture with statistics. `play:` and `perf:` lines tell the place, frame times, cores and heat.
- `FOREST_HEAPCHECK=30` checks the guest heap every 30 s and names the first broken block.

## Tests
- `tests/run.sh` (interpreter against Rosetta), `tests/recomp_x86.sh` (translated code against the interpreter; third argument 0xb0000000
  puts pointers above 2 GiB), `tests/recomp_flags.py`, `tests/fmod_dsp.sh`, `tests/skin.sh`, `tests/managed.sh`, `tests/launcher_env.py`,
  `tests/pace.cpp`, `ios/launcher/tests`.
- Crashes that only long play showed: see the translator's history (flags of SSE compares, addresses above 2 GiB). When the game
  misbehaves as the original would not, suspect the translator first.

## Traps
- What ios_app.mm sets with setenv must be read after the start, never in a global.
- Unity's render thread needs `TSO=1` (x86 memory order, the default) and 4 GB of guest addresses.
- The recompiled C ignores the sign of NaN results. x86 programs built here hang in Rosetta; the tests run inside Xcode's signed Python.
- Mono is asked nothing once it closes (`MonoClosing`).
- `src/host/d3d9.cpp` and `d3d9_gen.inc` are VinTeRuS's bridge from mafia2-re; lines marked "The Forest" are ours.
- Apple9 GPUs (A17 Pro, A18) sample BC textures; the Simulator does not, there d3d9.cpp decodes them.
