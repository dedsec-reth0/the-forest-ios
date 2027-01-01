#!/usr/bin/env python3
"""Mono's JIT output -> C (see src/host/jit_aot.cpp). Input: files saved with FOREST_JIT_SAVE. Output: build/recomp/jit,
made from the game's code, so never published. The instruction translation is x86recomp by VinTeRuS.

Mono compiles a method to the same instructions every time; only 32-bit addresses in them differ. Those ("live" words)
are read from the machine code at run time, and the rest is hashed to recognise the method. While translating, the method
sits at 0x7d000000 and live words carry marks: 0x7e0000kk = the word at offset kk, 0x7c0000kk = the target of the rel32
at kk. All other constants are small, so the marks cannot be confused with anything."""
import collections, contextlib, io, os, re, struct, sys
from multiprocessing import Pool

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "third_party", "x86recomp", "tools"))
import capstone
import capstone.x86 as X
import recomp

VA, WORD, TARGET = 0x7D000000, 0x7E000000, 0x7C000000
CALL = 1 << 31
recomp.BASE = recomp.ORIG_BASE = 0
recomp.INTERPRET_UNSUPPORTED = True
recomp.X87_SINGLE = False
# Every call goes through a pointer or a trampoline. Mono passes nothing but eax, ecx and edx in registers (trampolines), returns in
# eax:edx, and expects no flags from anybody.
recomp.FLAGS_LOCAL, recomp.FLAG_RETURNS, recomp.FLAG_ENTRIES = True, set(), set()
recomp.LIVE = {"in": {}, "out": {}, "may": {}, "ind_in": 7, "ind_out": 5}


def load(path):
    d, o = open(path, "rb").read(), 0
    while o < len(d):
        start, size, n = struct.unpack_from("<3I", d, o); o += 12
        name = d[o:o + n].decode(errors="replace"); o += n
        code = d[o:o + size]; o += size
        count, = struct.unpack_from("<I", d, o); o += 4
        tables = {}
        for _ in range(count):
            at, k = struct.unpack_from("<2I", d, o); o += 8
            tables[at] = struct.unpack_from(f"<{k}I", d, o); o += 4 * k
        yield name, code, tables


def big(v):
    v &= 0xffffffff
    return not (v <= 0x10000 or v >= 0xffff0000)


class FakePe:
    sections = ()

    def __init__(self, code): self.code = code
    def get_data(self, rva, n): return self.code[max(rva - VA, 0):max(rva - VA, 0) + n] if rva >= VA else b""


class Method(recomp.FunctionCompiler):
    def __init__(self, md, code, tables):
        self.live, self.tables, self.calls, self.inner = [], tables, set(), {}
        patched = bytearray(code)
        for i in md.disasm(code, VA):
            off, e = i.address - VA, i.encoding
            flow = i.group(capstone.CS_GRP_JUMP) or i.group(capstone.CS_GRP_CALL)
            if flow and i.operands and i.operands[0].type == X.X86_OP_IMM:
                if VA <= i.operands[0].imm < VA + len(code) or i.size < 5:
                    if i.mnemonic == "call":
                        self.inner[i.address] = i.operands[0].imm
                    continue
                k = off + i.size - 4
                if i.mnemonic == "call":
                    assert i.size == 5
                    self.calls.add(i.address)
                    self.live.append(off | CALL)
                else:
                    self.live.append(k)
                struct.pack_into("<I", patched, k, (TARGET + k - (i.address + i.size)) & 0xffffffff)
                continue
            for at, size in ((e.disp_offset, e.disp_size), (e.imm_offset, e.imm_size)):
                if at and size == 4 and big(struct.unpack_from("<I", code, off + at)[0]):
                    self.live.append(off + at)
                    struct.pack_into("<I", patched, off + at, WORD + off + at)
        self.live.sort(key=lambda v: v & ~CALL)
        super().__init__(md, FakePe(bytes(patched)), VA, len(code), ())
        # ebp is the frame pointer when only the prologue and leave/pop write it (as frame_registers in recomp.py finds again).
        self.framed = any(i.mnemonic == "mov" and i.op_str == "ebp, esp" for i in self.ins[:2]) and not any(
            "ebp" in [i.reg_name(r) for r in i.regs_access()[1]] and i.mnemonic not in ("leave", "pop") and i.op_str != "ebp, esp"
            for i in self.ins)
        for i in self.ins:
            self.check(i)

    def decode(self):
        self.traps = set()
        ins = list(self.md.disasm(self.pe.code, VA))
        if sum(i.size for i in ins) != self.size:
            raise recomp.Unsupported("undecodable bytes")
        for at, to in self.tables.items():
            self.table_targets[VA + at] = [VA + t for t in to]
        for i in ins:
            if i.mnemonic == "jmp" and i.operands[0].type != X.X86_OP_IMM and not self.table_targets.get(i.address):
                raise recomp.Unsupported("jump table not recorded")
        return ins

    def targets(self):
        t = super().targets()
        for a, d in self.inner.items():
            t |= {d, a + 5}
        return t

    def fault(self, i, cond, code, address="0u"):
        return f"if (__builtin_expect({cond}, 0)) {{ RSPILL; RecompJitFault(c, 0x{i.address:08x}u, 0x{code:08x}u, {address}); return; }}"

    def check(self, i):
        lines, base = [], i.mnemonic.split()[-1]
        if i.group(capstone.CS_GRP_JUMP) and i.operands and i.operands[0].type == X.X86_OP_IMM and i.operands[0].imm <= i.address:
            lines.append(f"if (__builtin_expect(g_interp_poll != 0, 0)) {{ RSPILL; RecompJitPoll(c, 0x{i.address:08x}u); }}")
        string = base in ("movsd", "movsb", "movsw", "stosd", "stosb", "stosw", "cmpsb", "cmpsd", "scasb", "scasd")
        for op in i.operands:
            if op.type != X.X86_OP_MEM or base in ("lea", "nop"):
                continue
            m = op.mem
            reg = i.reg_name(m.base) if m.base else None
            if m.segment == X.X86_REG_FS or reg == "esp" or not (m.base or m.index) or (reg == "ebp" and self.framed):
                continue
            a = self.address(i, op)
            # Without a small offset the test is the same for every field of one object, and the compiler keeps the first.
            tested = a[:a.rindex(" + ")] + ")" if m.base and 0 < m.disp < 0x8000 else a
            lines.append(self.fault(i, f"{tested} < 0x10000u" + (" && c->ecx" if string and i.mnemonic != base else ""), 0xC0000005, a))
        if base in ("div", "idiv") and i.operands[0].size == 4:
            d = self.read(i, i.operands[0])
            lines.append(self.fault(i, f"{d} == 0u", 0xC0000094))
            if base == "idiv":
                lines.append(self.fault(i, f"{d} == 0xffffffffu && c->eax == 0x80000000u && c->edx == 0xffffffffu", 0xC0000095))
        if lines:
            self.before[i.address] = lines

    def emit(self, i):
        if i.address in self.inner:  # a finally block: called and left with ret
            return f"Push32(c, 0x{i.address + 5:08x}u); goto L_{self.inner[i.address]:08x};"
        if i.address in self.calls:
            return f"if (SR8(0x{i.address:08x}u) == 0xe8) {{ {super().emit(i)} }}"
        if i.mnemonic == "jmp" and i.address in self.table_targets:
            cases = " ".join(f"case 0x{t - VA:x}u: goto L_{t:08x};" for t in sorted(set(self.table_targets[i.address])))
            return (f"{{ uint32_t t = {self.read(i, i.operands[0])} - 0x{VA:08x}u; switch (t) {{ {cases} }} "
                    f'RecompUnimplemented(c, 0x{i.address:08x}u, "switch"); return; }}')
        if i.mnemonic == "ret" and self.inner:
            back = " ".join(f"case 0x{a + 5 - VA:x}u: c->esp += 4u; goto L_{a + 5:08x};" for a in sorted(self.inner))
            return f"{{ switch (R32(c->esp) - 0x{VA:08x}u) {{ {back} }} {super().emit(i)} }}"
        return super().emit(i)

    def text(self, name):
        s = self.compile()
        s = re.sub(r"\bSR8\(0x7d([0-9a-f]{6})u\)", r"SPR8(jp + 0x\1)", s)
        s = re.sub(r"0x7e([0-9a-f]{6})u", r"SPR32(jp + 0x\1)", s)
        s = re.sub(r"0x7c([0-9a-f]{6})u", lambda m: f"(jb + 0x{int(m.group(1), 16) + 4:x}u + SPR32(jp + 0x{m.group(1)}))", s)
        s = re.sub(r"0x7d([0-9a-f]{6})u", r"(jb + 0x\1u)", s)
        return s.replace(f"void f_{VA:08x}(Ctx* c) {{", f"static void {name}(Ctx* c) {{\n    const uint32_t jb = c->ret_target; const uint8_t* const jp = G(jb);", 1)

    def hash(self, code):
        h, at, live = 0xcbf29ce484222325, 0, {v & ~CALL: 5 if v & CALL else 4 for v in self.live}
        while at < len(code):
            if at in live:
                at += live[at]
                continue
            h = ((h ^ code[at]) * 0x100000001b3) & 0xffffffffffffffff
            at += 1
        return h


def one(job):
    name, code, tables = job
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True
    try:
        m = Method(md, code, tables)
        h = m.hash(code)
        with contextlib.redirect_stdout(io.StringIO()):  # its notes about flags across calls
            text = m.text(f"j_{h:016x}_{len(code):x}")
        return name, len(code), h, m.live, text, m.unsupported, None
    except Exception as e:
        return name, len(code), 0, [], "", {}, f"{type(e).__name__}: {e}"


def main():
    out = os.path.join(ROOT, "build", "recomp", "jit")
    jobs = {}
    for path in sys.argv[1:]:
        for name, code, tables in load(path):
            if "dynamic-method" not in name:
                jobs.setdefault((name, code), (name, code, tables))
    seen, methods, unsupported, failed = set(), [], collections.Counter(), collections.Counter()
    with Pool(6) as pool:
        for name, size, h, live, text, uns, error in pool.imap(one, jobs.values(), 32):
            if error:
                failed[error] += 1
            elif (size, h) not in seen:
                seen.add((size, h))
                unsupported.update(uns)
                methods.append((name, size, h, live, text))
    methods.sort(key=lambda m: m[2])  # by hash: a new recording changes few files
    os.makedirs(out, exist_ok=True)
    head = ('/* Generated by tools/jit2c.py from the game; do not edit or publish. */\n#include <math.h>\n#include "runtime.h"\n#include "runtime_fp.h"\n'
            "typedef struct { uint32_t size, live_count; uint64_t hash; const uint32_t* live; RecompFn fn; } JitMethod;\n"
            "void RecompJitFault(Ctx* c, uint32_t pc, uint32_t code, uint32_t address);\nvoid RecompJitPoll(Ctx* c, uint32_t pc);\n\n")
    parts = 64
    for p in range(parts):
        mine = [m for m in methods if m[2] >> 58 == p]
        with recomp.WriteIfChanged(os.path.join(out, f"part_{p:02d}.c")) as f:
            f.write(head)
            for name, size, h, live, text in mine:
                f.write("/* " + name.replace("*/", "* /").replace("/*", "/ *") + " */\n" + text + "\n\n")
            for name, size, h, live, text in mine:
                if live:
                    f.write(f"static const uint32_t v_{h:016x}_{size:x}[] = {{{', '.join(f'{v:#x}u' for v in live)}}};\n")
            f.write(f"const JitMethod g_jit_part_{p}[] = {{\n")
            for name, size, h, live, text in mine:
                f.write(f"    {{{size}, {len(live)}, 0x{h:016x}ull, {f'v_{h:016x}_{size:x}' if live else '0'}, j_{h:016x}_{size:x}}},\n")
            f.write(f"    {{0}}}};\nconst uint32_t g_jit_count_{p} = {len(mine)};\n")
    with recomp.WriteIfChanged(os.path.join(out, "table.c")) as f:
        f.write(head + "".join(f"extern const JitMethod g_jit_part_{p}[];\nextern const uint32_t g_jit_count_{p};\n" for p in range(parts)))
        f.write("const JitMethod* const g_jit_parts[] = {" + ", ".join(f"g_jit_part_{p}" for p in range(parts)) + "};\n")
        f.write("const uint32_t* const g_jit_counts[] = {" + ", ".join(f"&g_jit_count_{p}" for p in range(parts)) + f"}};\nconst uint32_t g_jit_part_count = {parts};\n")
    print(f"{len(jobs)} recorded, {len(methods)} different bodies; failed: {dict(failed)}; one by one: {unsupported.most_common(12)}")


if __name__ == "__main__":
    main()
