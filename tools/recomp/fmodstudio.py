# Recompiler settings for the game's fmodstudio.dll (FMOD, Unity 5.6.5p4), loaded at 0x103e0000 (kernel32.cpp, LoadExtraDll) and not
# at its preferred base 0x10000000, where mono.dll is. Static MSVC CRT. The recompiler is x86recomp by VinTeRuS.
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = os.environ.get("FOREST_GAME", os.path.expanduser("~/TheForest-data/game"))
IMAGE = os.path.join(GAME, "TheForest32_Data", "Plugins", "fmodstudio.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "fmodstudio.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "fmodstudio_extra.txt")
TABLE_SUFFIX = "_fmodstudio"
SETJMP_TARGETS = set()
LONGJMP_TARGETS = set()
SETJMP_IAT = set()
LONGJMP_IAT = set()
INLINE_HELPERS = {0x1010c090: "chkstk", 0x1010cb60: "allmul", 0x1010cba0: "chkstk16", 0x1010cbb6: "chkstk8", 0x10117440: "aullshr"}
INLINE_IMPORTS = {}
INTERPRET_UNSUPPORTED = True
