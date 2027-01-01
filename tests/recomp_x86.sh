#!/bin/bash
# Every translated function against the x86 code it was made from: both run from the same made-up registers and memory, the x86 in
# the interpreter (which tests/run.sh checks against Rosetta). Found: sin(sin(x)) after fxam, `call next; pop reg` run as a call,
# addresses above 2 GiB. What it prints is not always wrong: NaN bits, words nobody wrote on the stack, data read as code.
#   tests/recomp_x86.sh [player|mono|fmod|fmodstudio|jit] [rounds] [heap]     heap 0xb0000000: pointers above 2 GiB
#   OUT=dir keeps the libraries; needs the game (tools/recomp/*.py) and a python with pefile (PY)
cd "$(dirname "$0")/.." || exit 1
name=${1:-player} rounds=${2:-4} heap=${3:-0x30000000} OUT=${OUT:-build/recomp-x86/${1:-player}}
PY=${PY:-$HOME/mafia2-re-data/venv/bin/python3}
case $name in player) base=0x400000;; mono) base=0x10000000;; fmod) base=0x10240000;; fmodstudio) base=0x103e0000;; jit) base=0;; esac
mkdir -p "$OUT"
F="-w -fexceptions -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY -DRECOMP_GUEST_BASE_DYNAMIC -DRECOMP_THREAD_POLL -Ithird_party/x86recomp/runtime -mcpu=apple-m1 -DHEAP=${heap}u"
printf 'all: $(patsubst build/recomp/%s/%%.c,%s/%%.o,$(wildcard build/recomp/%s/*.c))\n%s/%%.o: build/recomp/%s/%%.c\n\t@clang -O1 %s -c $< -o $@\n' $name "$OUT" $name "$OUT" $name "$F" > "$OUT/mk"
nice make -s -j8 -f "$OUT/mk" all || exit 1
if [ $name = jit ]; then D="-DJIT -DSIDE_IMAGE=1,1 -DSIDE_NATIVE=1 -DSIDE_INLINED=1" M=-DJIT; image=$(ls -t build/jit/run*.bin | head -1); lo=1; hi=ffffffff
else
    D=$($PY -I - $name $base "$OUT/image" <<'P'
import importlib.util, pefile, sys
name, base, out = sys.argv[1], int(sys.argv[2], 16), sys.argv[3]
spec = importlib.util.spec_from_file_location("c", f"tools/recomp/{name}.py"); c = importlib.util.module_from_spec(spec); spec.loader.exec_module(c)
p = pefile.PE(c.IMAGE); old = p.OPTIONAL_HEADER.ImageBase
text = [s for s in p.sections if s.Characteristics & 0x20000000]
lo, hi = min(s.VirtualAddress for s in text) + base, max(s.VirtualAddress + s.Misc_VirtualSize for s in text) + base
if base != old: p.relocate_image(base)
open(out, "wb").write(p.get_memory_mapped_image())
def at(x): return ",".join(hex(a - old + base) for a in x) or "1"
print(f"-DSIDE_IMAGE={lo:#x},{hi:#x} -DSIDE_NATIVE={at(getattr(c, 'NATIVE_OVERRIDES', []))} -DSIDE_INLINED={at(c.INLINE_HELPERS)}")
P
) || exit 1
    M="-DIMAGE=$name -DFMOD_AT=${base}u"; image=$OUT/image; r=${D#*IMAGE=}; r=${r%% *}; lo=${r%,*} hi=${r#*,}
fi
clang -O2 $F $M -c tests/recomp_side.c -o "$OUT/side.o_" && clang -dynamiclib "$OUT/side.o_" "$OUT"/*.o -o "$OUT/new.dylib" &&
clang++ -std=c++20 -O2 $F $D -DINTERP_LOW_PAGES -dynamiclib tests/interp_side.cpp src/interp/interp.cpp -o "$OUT/x86.dylib" &&
clang -O2 -w -Ithird_party/x86recomp/runtime -DRECOMP_FLAT_MEMORY -DRECOMP_GUEST_BASE=0x7000000000ull -DHEAP=${heap}u tests/recomp_diff.c -o "$OUT/diff" || exit 1
lo=$((lo)) hi=$((${hi/#ffffffff/0xffffffff})); [ $name = jit ] && parts=1 || parts=7; step=$(((hi - lo) / parts + 1))
for i in $(seq 0 $((parts - 1))); do
    nice "$OUT/diff" "$OUT/new.dylib" "$OUT/x86.dylib" "$image" $base $rounds $(printf '%x %x' $((lo + i * step)) $((lo + i * step + step - 1))) > "$OUT/found.$i" &
done; wait
cat "$OUT"/found.[0-6] | grep -v 'differ$'
cat "$OUT"/found.[0-6] | awk -v n=$name '/differ$/ {a += $1; b += $(NF-1)} END {print n ": " a " runs compared, " b " differ"}'
