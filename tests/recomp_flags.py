#!/usr/bin/env python3
"""x87 and SSE instructions leave EFLAGS alone (but for comiss, fcomi and their kind), so the `cmp` before them stays alive.
Needs capstone and pefile."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "third_party", "x86recomp", "tools"))
import capstone, recomp

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True
NONE = {"cmpltps": "0fc2f901", "cmpleps": "0fc2c102", "cmpltss": "f30fc2c101", "cmpltpd": "660fc2c101", "cmpltsd": "f20fc2c101",
        "cmpeqps": "0fc2c100", "movaps": "0f28c1", "divps": "0f5ec1", "fld": "d900", "fstp": "d918", "fxch": "d9c9", "fabs": "d9e1",
        "fldz": "d9ee", "faddp": "dec1", "fcomp": "d818", "fucompp": "dae9", "fnstsw": "dfe0", "wait": "9b", "fldcw": "d928"}
SETS = {"cmp": "3bc1", "test": "85c0", "comiss": "0f2fc1", "ucomiss": "0f2ec1", "fcomi": "dbf1", "fucompi": "dfe9", "sahf": "9e",
        "cmpsd": "a7", "cmpsb": "a6"}
bad = 0
for table, want in ((NONE, False), (SETS, True)):
    for name, code in table.items():
        ins = next(md.disasm(bytes.fromhex(code), 0x401000))
        defs, uses = recomp.flag_sets(ins)
        if not ins.mnemonic.startswith(name) or bool(defs & recomp.STATUS) != want or (not want and uses):
            print("WRONG", name, ins.mnemonic, bin(defs), bin(uses)); bad += 1
print(f"recomp_flags: {len(NONE) + len(SETS)} instructions, {bad} wrong")
sys.exit(bad != 0)
