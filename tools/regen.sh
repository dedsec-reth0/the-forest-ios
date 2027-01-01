#!/bin/sh
# Regenerates the C of mono.dll, TheForest32.exe and the two FMOD libraries from your own copy of the game (build/recomp, never published), with
# x86recomp by VinTeRuS. Function lists: re/<image>.csv from tools/ghidra/ExportFunctions.java. About 5 minutes.
# Then: make -C src/host -j8
cd "$(dirname "$0")/.." || exit 1
PY=${PYTHON:-python3}   # with pefile and capstone
one() {  # image base split
  export RECOMP_ROOT="$PWD" RECOMP_CONFIG="$PWD/tools/recomp/$1.py"
  "$PY" -I third_party/x86recomp/tools/data_entries.py &&
  "$PY" -I third_party/x86recomp/tools/recomp.py --jobs "${JOBS:-8}" --functions all --split "$3" --base "$2" --out "build/recomp/$1" > "build/recomp_$1.log" 2>&1 ||
  { echo "FAILED $1, see build/recomp_$1.log"; exit 1; }
}
mkdir -p build/recomp
one mono 0x10000000 200
one player 0x400000 300
one fmod 0x10240000 200
one fmodstudio 0x103e0000 200
