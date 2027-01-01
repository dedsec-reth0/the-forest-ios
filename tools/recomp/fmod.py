# Recompiler settings for the game's fmod.dll (FMOD, Unity 5.6.5p4), loaded at 0x10240000 (kernel32.cpp, LoadExtraDll) and not
# at its preferred base 0x10000000, where mono.dll is. Static MSVC CRT. The recompiler is x86recomp by VinTeRuS.
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = os.environ.get("FOREST_GAME", os.path.expanduser("~/TheForest-data/game"))
IMAGE = os.path.join(GAME, "TheForest32_Data", "Plugins", "fmod.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "fmod.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "fmod_extra.txt")
TABLE_SUFFIX = "_fmod"
SETJMP_TARGETS = set()
LONGJMP_TARGETS = set()
SETJMP_IAT = set()
LONGJMP_IAT = set()
INLINE_HELPERS = {0x100e3380: "chkstk", 0x100e4f40: "allmul", 0x100e2580: "chkstk16", 0x100e2596: "chkstk8", 0x100f1a70: "aullshr", 0x100e56d0: "allshl"}
INLINE_IMPORTS = {}
INTERPRET_UNSUPPORTED = True
NATIVE_ALWAYS = True
NATIVE_OVERRIDES = {0x1009d8b0,  # the automatic choice of an output (Native_<va>, src/host/audio.cpp)
                    # the busiest loops of the mixer (src/host/fmod_dsp.cpp): low pass, 5.1 to stereo, Vorbis bit reader and codewords
                    0x1005d1f0, 0x10098460, 0x10002070, 0x10003bb0, 0x10004dd0}
