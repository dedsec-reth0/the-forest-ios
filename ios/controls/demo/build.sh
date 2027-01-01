#!/bin/bash
# The test stand for the iOS Simulator: demo/build.sh -> build/controls/ControlsDemo.app
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=../../build/controls; APP=$OUT/ControlsDemo.app
mkdir -p "$APP"
cp demo/Info.plist "$APP/"
xcrun -sdk iphonesimulator swiftc -O -swift-version 5 -target arm64-apple-ios17.0-simulator -import-objc-header ForestTouch.h -module-name ControlsDemo \
    -o "$APP/ControlsDemo" Layout.swift Icons.swift TouchControls.swift Settings.swift demo/Demo.swift
codesign -s - -f "$APP" 2>/dev/null
echo "$(cd "$APP" && pwd)"
