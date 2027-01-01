# Recompiler settings for TheForest32.exe (Unity 5.6.5p4 player; sha256 75c0f192...), loaded at its preferred base
# 0x400000. Static MSVC 2010 CRT. The recompiler is x86recomp by VinTeRuS.
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = os.environ.get("FOREST_GAME", os.path.expanduser("~/TheForest-data/game"))
IMAGE = os.path.join(GAME, "TheForest32.exe")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "player.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "player_extra.txt")
TABLE_SUFFIX = "_player"
SETJMP_TARGETS = set()
LONGJMP_TARGETS = set()
SETJMP_IAT = set()
LONGJMP_IAT = set()
INLINE_HELPERS = {0x00c86a30: "allshl", 0x00c86a50: "aullshr", 0x00c86a70: "allmul", 0x00c88ee0: "chkstk16",
                  0x00c88ef6: "chkstk8", 0x00c89880: "chkstk"}
INLINE_IMPORTS = {}
INTERPRET_UNSUPPORTED = True
X87_SINGLE = False
NATIVE_ALWAYS = True
NATIVE_OVERRIDES = {0x00808740,  # the log function (Native_<va>, src/host/win32_player.cpp)
                    0x00580670, 0x00580be0, 0x009ad8f0, 0x009c19e0,  # every object of a class; their order; the marks on changed grass; a piece of grass (src/host/objects.cpp)
                    0x007a8b40,  # bodies that bend: the loop over the vertices (src/host/skin.cpp)
                    0x0084ade0}  # which script asset belongs to a class (src/host/scripts.cpp)
# The queue between the main and the render thread: a thread with nothing to read turned 10,000 times in a tight loop before it
# slept, a hundred times a frame; half of the render thread's work. Now g_reader_turns (runtime.cpp) of about 1.3 us each with the core resting.
BEFORE = {0x009e5f0b: "RecompLongPause(); ", 0x009e5afc: "RecompLongPause(); ", 0x009e5428: "{ extern uint32_t g_reader_turns; W32(r_ecx + 0x58u, g_reader_turns); } ",
          # how much smaller a picture goes to the GPU, and which of them must not shrink (src/host/scripts.cpp)
          0x00765a86: "{ extern uint32_t ForestTextureLimit(uint32_t, uint32_t); r_ecx = ForestTextureLimit(R32(r_esi + 0x30u), r_ecx); } ",
          0x00761f97: "{ extern void ForestTextureNamed(uint32_t); ForestTextureNamed(r_edi); } ", 0x00765a65: "{ extern void ForestTextureNamed(uint32_t); ForestTextureNamed(r_esi); } ",
          **{at: "{ extern uint32_t ForestTextureLimit(uint32_t, uint32_t); r_eax = ForestTextureLimit(R32(r_esi + %s), r_eax); } " % id for at, id in
             {0x0071fee6: "0x10u", 0x0071ff92: "0x10u", 0x00720041: "0x10u", 0x007200c4: "0x10u", 0x00720171: "0x10u"}.items()},
          0x009cb896: "{ extern void ForestGrassMarked(uint32_t); ForestGrassMarked(r_ebx); } ",
          0x009e57d3: "{ extern uint32_t g_reader_turns; W32(r_eax + 0x58u, g_reader_turns); } ", 0x009e6123: "{ extern uint32_t g_reader_turns; W32(r_esi + 0x58u, g_reader_turns); } "}
# Work on packed data (memory copies, unpacking, the metadata of assemblies): the log of src/host/memory.cpp, ReportCrossed, names them.
UNALIGNED = {0x008da8b0, 0x00add5b0, 0x00addd00, 0x00b05650, 0x00c86330, 0x00c933b9}
