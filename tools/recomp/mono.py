# Recompiler settings for the game's TheForest32_Data/Mono/mono.dll (Unity 5.6.5p4; sha256 c48aefa5...), loaded at its
# preferred base 0x10000000. Static MSVC CRT. The recompiler is x86recomp by VinTeRuS.
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = os.environ.get("FOREST_GAME", os.path.expanduser("~/TheForest-data/game"))
IMAGE = os.path.join(GAME, "TheForest32_Data", "Mono", "mono.dll")
FUNCTIONS_CSV = os.path.join(ROOT, "re", "mono.csv")
EXTRA_FUNCTIONS = os.path.join(ROOT, "re", "mono_extra.txt")
TABLE_SUFFIX = "_mono"
SETJMP_TARGETS = set()
LONGJMP_TARGETS = set()
SETJMP_IAT = set()
LONGJMP_IAT = set()
INLINE_HELPERS = {0x10114110: "chkstk", 0x10114640: "allmul", 0x10115180: "chkstk16", 0x10115196: "chkstk8",
                  0x101151b0: "aullshr", 0x101151d0: "allshl"}
INLINE_IMPORTS = {}
INTERPRET_UNSUPPORTED = True
X87_SINGLE = False
# Work on packed data (memory copies, unpacking, the metadata of assemblies): the log of src/host/memory.cpp, ReportCrossed, names them.
UNALIGNED = {0x10017f3b, 0x10033e08, 0x1003c8eb, 0x100434ce, 0x10051b9f, 0x100524f3, 0x100525cb, 0x10052866, 0x100529c2, 0x100538ea,
             0x10054387, 0x10055cb9, 0x10055da7, 0x100565a7, 0x10058755, 0x1005884f, 0x1005cae6, 0x100a9866, 0x100b9b55, 0x100b9c7b,
             0x100bde3d, 0x100bdf87, 0x100c783e, 0x100ccaf0, 0x100e79d7, 0x100e7df9, 0x100ec2aa, 0x100ec3eb, 0x100f9f1f, 0x100fead3,
             0x101131b0, 0x1011adb7, 0x10022e4a, 0x1002f8aa, 0x10033d47, 0x100685a9, 0x100ed426, 0x10106dcf, 0x10113d20, 0x10119410, 0x10119475}
