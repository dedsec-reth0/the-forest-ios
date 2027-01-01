#!/bin/bash
# tests/settings.sh: checks of the game's settings, without the app.
set -e
cd "$(dirname "$0")/.."; out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
swiftc -swift-version 5 -o "$out/t" Launcher/GameSettings.swift tests/settings.swift && "$out/t"
