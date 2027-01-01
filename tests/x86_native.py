"""Runs the cases written by interp_oracle inside an x86-64 Python (Rosetta) and stores what the instructions did.

Rosetta still runs Apple's signed programs when it hangs on freshly built ones, so the reference needs no x86 build.
Usage: arch -x86_64 python3 -I x86_native.py <cases> <results>
Record: Native (640 bytes: registers, slot at 40 for the 64-bit rsi, ...), 256 bytes of guest memory, 304 bytes of code.
"""
import ctypes as C
import platform
import struct
import sys

NATIVE, MEM, CODE = 640, 256, 304
K_MEM = 0x21000000
assert platform.machine() == "x86_64", platform.machine()
lib = C.CDLL(None, use_errno=True)
lib.mmap.restype = C.c_void_p
lib.mmap.argtypes = [C.c_void_p, C.c_size_t, C.c_int, C.c_int, C.c_int, C.c_int64]
lib.mprotect.argtypes = [C.c_void_p, C.c_size_t, C.c_int]


def anon(size, at=None):
    p = lib.mmap(at, size, 3, 0x1002, -1, 0)
    if p in (None, 2**64 - 1) or (at and p != at):
        sys.exit("mmap failed: errno %d" % C.get_errno())
    return p


data = open(sys.argv[1], "rb").read()
rec = NATIVE + MEM + CODE
n = len(data) // rec
assert n and len(data) == n * rec
code = anon(n * CODE)
C.memmove(code, b"".join(data[i * rec + NATIVE + MEM:(i + 1) * rec] for i in range(n)), n * CODE)
if lib.mprotect(code, n * CODE, 5):
    sys.exit("mprotect failed: errno %d" % C.get_errno())
state = (anon(4096) + 15) & ~15
# The low half of every guest address is what the 32-bit code sees; the high half keeps clear of the zero page and the system's ranges.
for high in range(0x100, 0x5000, 0x100):
    base = high << 32
    mem = lib.mmap(base + K_MEM, 4096, 3, 0x1002, -1, 0)
    if mem == base + K_MEM:
        break
else:
    sys.exit("no room for the guest memory")
out = bytearray()
for i in range(n):
    r = data[i * rec:i * rec + NATIVE + MEM]
    C.memmove(state, r[:40] + struct.pack("<Q", base + K_MEM + 64) + r[48:NATIVE], NATIVE)
    C.memmove(mem, r[NATIVE:], MEM)
    C.CFUNCTYPE(None, C.c_void_p)(code + i * CODE)(state)
    out += C.string_at(state, NATIVE) + C.string_at(mem, MEM)
open(sys.argv[2], "wb").write(out)
print("%d cases on %s" % (n, platform.machine()))
