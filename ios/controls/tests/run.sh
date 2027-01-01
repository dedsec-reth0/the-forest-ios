#!/bin/bash
# The controls on the Mac, under a minute and without a Simulator: layout for the target phones, stick, taps, settings, the
# game's screens from its log, and touches on the real overlay.
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
SDK=$(xcrun --sdk macosx --show-sdk-path); I=$SDK/System/iOSSupport
swiftc -o "$T/layout" Layout.swift tests/main.swift && "$T/layout" & a=$!
clang++ -std=c++20 -Wall -Wextra -o "$T/context" ForestContext.cpp tests/context.cpp && "$T/context" & b=$!
swiftc -swift-version 5 -parse-as-library -target arm64-apple-ios17.0-macabi -sdk "$SDK" -F "$I/System/Library/Frameworks" -I "$I/usr/lib/swift" \
    -L "$I/usr/lib/swift" -import-objc-header ForestTouch.h -o "$T/touches" Layout.swift Icons.swift TouchControls.swift Settings.swift \
    tests/touches.swift && "$T/touches" & t=$!
r=0; for p in $a $b $t; do wait $p || r=1; done; exit $r
