#!/bin/sh
# The skinning loop of src/host/skin.cpp against the recompiled original, on random bones. Needs your copy of the game.
cd "$(dirname "$0")/.." || exit 1
PY=${PYTHON:-python3} out=build/tests/skin   # with pefile and capstone
mkdir -p "$out"
printf '%s\n' 7a8b40 7a7f50 > "$out/functions"
RECOMP_ROOT="$PWD" RECOMP_CONFIG="$PWD/tools/recomp/player.py" "$PY" -I third_party/x86recomp/tools/recomp.py --no-native --functions "$out/functions" \
  --base 0x400000 --out "$out/reference.c" > "$out/log" 2>&1 || { cat "$out/log"; exit 1; }
"$PY" -I -c 'import pefile, sys
open(sys.argv[1], "wb").write(pefile.PE(sys.argv[2]).get_memory_mapped_image()[0xe81670:0xe81680])' "$out/mask" "${GAME:-$HOME/TheForest-data/game}/TheForest32.exe" || exit 1
F="-O2 -g -w -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY -DRECOMP_TSO -DRECOMP_GUEST_BASE=0x8000000000ull -Ithird_party/x86recomp/runtime -mcpu=apple-m1"
clang $F -c -o "$out/reference.o" "$out/reference.c" &&
clang++ -std=c++20 $F -Isrc/host -o "$out/test" tests/skin.cpp src/host/skin.cpp "$out/reference.o" && "$out/test" "$out/mask"
