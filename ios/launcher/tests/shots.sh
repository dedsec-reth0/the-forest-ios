#!/bin/bash
# tests/shots.sh <folder>: pictures of every screen at the iPhone 16 Pro Max size, made by a Mac Catalyst build.
set -e
out=$(mkdir -p "$1" && cd "$1" && pwd); cd "$(dirname "$0")/.."
dd=${TMPDIR:-/tmp}/forest-shots
xcodebuild -project ForestLauncher.xcodeproj -scheme ForestLauncher -configuration Debug -derivedDataPath "$dd" -destination 'platform=macOS,variant=Mac Catalyst' \
  ARCHS=arm64 CODE_SIGN_ENTITLEMENTS= CODE_SIGN_IDENTITY=- build 2>&1 | grep -E 'error:|BUILD'
FOREST_SHOTS="$out" "$dd/Build/Products/Debug-maccatalyst/ForestLauncher.app/Contents/MacOS/ForestLauncher" 2>/dev/null &
pid=$!; ( sleep 60; kill $pid 2>/dev/null ) & wait $pid; ls "$out"
