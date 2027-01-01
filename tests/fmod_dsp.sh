#!/bin/sh
# The mixer loops of src/host/fmod_dsp.cpp against the recompiled originals, on random input. Needs your copy of the game.
cd "$(dirname "$0")/.." || exit 1
PY=${PYTHON:-python3} out=build/tests/fmod_dsp   # with pefile and capstone
mkdir -p "$out"
printf '%s\n' 1005d1f0 10098460 10001120 10002070 10003bb0 10004dd0 > "$out/functions"
RECOMP_ROOT="$PWD" RECOMP_CONFIG="$PWD/tools/recomp/fmod.py" "$PY" -I third_party/x86recomp/tools/recomp.py --no-native --functions "$out/functions" \
  --base 0x10240000 --out "$out/reference.c" > "$out/log" 2>&1 || { cat "$out/log"; exit 1; }
"$PY" -I - "$out/image" "${GAME:-$HOME/TheForest-data/game}/TheForest32_Data/Plugins/fmod.dll" <<'END' || exit 1
import pefile, sys
pe = pefile.PE(sys.argv[2])
pe.relocate_image(0x10240000)
open(sys.argv[1], "wb").write(pe.get_memory_mapped_image())
END
F="-O2 -g -w -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY -DRECOMP_TSO -DRECOMP_GUEST_BASE=0x8000000000ull -Ithird_party/x86recomp/runtime -mcpu=apple-m1"
clang $F -c -o "$out/reference.o" "$out/reference.c" &&
clang++ -std=c++20 $F -Isrc/host -o "$out/test" tests/fmod_dsp.cpp src/host/fmod_dsp.cpp "$out/reference.o" && "$out/test" "$out/image"
