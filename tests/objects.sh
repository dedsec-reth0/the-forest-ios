#!/bin/sh
# "Every object of a class", their order and "the marks on changed grass" (src/host/objects.cpp) against the recompiled original, on random tables. Needs your copy of the game.
cd "$(dirname "$0")/.." || exit 1
PY=${PYTHON:-python3} out=build/tests/objects   # with pefile and capstone
mkdir -p "$out"
printf '%s\n' 580670 6c17c0 580be0 5807a0 57f100 57f070 580900 9ad8f0 > "$out/functions"
RECOMP_ROOT="$PWD" RECOMP_CONFIG="$PWD/tools/recomp/player.py" "$PY" -I third_party/x86recomp/tools/recomp.py --no-native --functions "$out/functions" \
  --base 0x400000 --out "$out/reference.c" > "$out/log" 2>&1 || { cat "$out/log"; exit 1; }
sed -i "" "s/^void f_0066a690(Ctx\* c) {/__attribute__((weak)) &/; s/^void f_00c87070(Ctx\* c) {/__attribute__((weak)) &/" "$out/reference.c"  # the test has its own: no memory manager and no jump tables here
F="-O2 -g -w -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY -DRECOMP_TSO -DRECOMP_GUEST_BASE=0x8000000000ull -Ithird_party/x86recomp/runtime -mcpu=apple-m1"
clang $F -c -o "$out/reference.o" "$out/reference.c" &&
clang++ -std=c++20 $F -Isrc/host -o "$out/test" tests/objects.cpp src/host/objects.cpp "$out/reference.o" && "$out/test"
