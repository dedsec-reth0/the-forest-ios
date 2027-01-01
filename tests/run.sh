#!/bin/sh
# Interpreter (arm64) vs a real x86 (Rosetta). Usage: tests/run.sh [seed] [rounds]
# The x86 side runs inside Xcode's signed x86-64 Python: freshly built x86 programs can hang in Rosetta until a restart.
cd "$(dirname "$0")/.." || exit 1
PY=${X86_PYTHON:-$(xcode-select -p)/Library/Frameworks/Python3.framework/Versions/Current/bin/python3}
seed=${1:-1} rounds=${2:-300} out=build/tests/$$
mkdir -p "$out" && trap 'rm -rf "$out"' EXIT
clang++ -std=c++20 -O1 -g -Wno-gnu-case-range -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY \
  -DRECOMP_GUEST_BASE=0x8000000000ull -Ithird_party/x86recomp/runtime -o "$out/oracle" tests/interp_oracle.cpp src/interp/interp.cpp &&
"$out/oracle" "$seed" "$rounds" "$out/cases" &&
arch -x86_64 "$PY" -I tests/x86_native.py "$out/cases" "$out/results" &&
"$out/oracle" "$seed" "$rounds" "$out/cases" "$out/results"
