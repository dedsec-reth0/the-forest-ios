#!/bin/bash
# Builds the Steam module for macOS and checks it without an account. `tests/run.sh <empty folder>` also downloads free files.
set -e
cd "$(dirname "$0")/.."
out=${TMPDIR:-/tmp}/forest-steamcheck; mkdir -p "$out"
for f in zstd lzma; do clang -O2 -Wall -Wextra -c Launcher/Codec/$f.c -o "$out/$f.o"; done
swiftc -O -swift-version 5 -import-objc-header Launcher/Codec/codec.h Launcher/Steam/*.swift tests/main.swift "$out"/*.o -llzma -o "$out/steamcheck"
"$out/steamcheck" "$@"
