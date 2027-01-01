#!/bin/sh
# The iPhone app from build/<platform>/forest-host. It contains code generated from your own copy of the game: for yourself only.
#   tools/ios-app.sh iossim    build/iossim/Forest.app, for the Simulator
#   tools/ios-app.sh ios       build/Forest.ipa, signed ad hoc with its entitlements; the sideloading tool signs it again
set -e
cd "$(dirname "$0")/.."
P=${1:-iossim}
make -C src/host -j"${JOBS:-7}" PLATFORM="$P" > "build/ios-app-$P.log" 2>&1 || { grep -E "error|Undefined|\"_" "build/ios-app-$P.log" | head -30; exit 1; }
APP=build/$P/Forest.app
rm -rf "$APP" && mkdir -p "$APP"
cp "build/$P/forest-host" "$APP/Forest"
cp ios/app/Info.plist "$APP/Info.plist"
if [ "$P" = ios ]; then
    plutil -insert CFBundleSupportedPlatforms -json '["iPhoneOS"]' "$APP/Info.plist"
    strip -S "$APP/Forest"
    codesign -f -s - --entitlements ios/app/Forest.entitlements "$APP"
    rm -rf build/ipa && mkdir -p build/ipa/Payload && cp -R "$APP" build/ipa/Payload/
    (cd build/ipa && rm -f ../Forest.ipa && zip -qry ../Forest.ipa Payload)
    ls -la build/Forest.ipa
else
    plutil -insert CFBundleSupportedPlatforms -json '["iPhoneSimulator"]' "$APP/Info.plist"
    codesign -f -s - "$APP"
    echo "$APP"
fi
