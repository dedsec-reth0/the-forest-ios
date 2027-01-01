#!/bin/sh
# The launcher with the port inside, for the iPhone. It contains code generated from your own copy of the game: for yourself only.
#   tools/launcher-app.sh ios      a new build/launcher-out.<x>/ForestLauncher.ipa, signed ad hoc with its entitlements; the
#                                  sideloading tool signs it again
#   tools/launcher-app.sh iossim   ForestLauncher.app for the Simulator
set -e
cd "$(dirname "$0")/.."
P=${1:-ios}
SDK=iphoneos; DEST="generic/platform=iOS"
if [ "$P" != ios ]; then SDK=iphonesimulator; DEST="generic/platform=iOS Simulator"; fi
LOG="build/launcher-$P.log"
make -C src/host -j"${JOBS:-6}" PLATFORM="$P" "../../build/$P/forest.rsp" > "$LOG" 2>&1 || { grep -E "error|Error" "$LOG" | head -20; exit 1; }
T=$(mktemp -d)  # the linker flags cannot hold this folder's spaces
cp "build/$P/forest.rsp" "$T/forest.rsp"
ORDER=
if [ -f build/forest.order ]; then cp build/forest.order "$T/forest.order"; ORDER="-Wl,-order_file,$T/forest.order"; fi  # tools/order.py
xcodebuild -project ios/launcher/ForestLauncher.xcodeproj -scheme ForestLauncher -configuration Release -sdk "$SDK" -destination "$DEST" \
    -derivedDataPath "build/launcher-$P" ARCHS=arm64 CODE_SIGNING_ALLOWED=NO STRIP_INSTALLED_PRODUCT=NO \
    OTHER_LDFLAGS="-llzma @$T/forest.rsp $ORDER -Wl,-export_dynamic -Wl,-stack_size,0x2000000 -Wl,-U,_g_recomp_table_fmod -Wl,-U,_g_recomp_count_fmod -Wl,-U,_g_recomp_table_fmodstudio -Wl,-U,_g_recomp_count_fmodstudio -Wl,-U,_g_recomp_table_mono -Wl,-U,_g_recomp_count_mono -Wl,-U,_g_recomp_table_player -Wl,-U,_g_recomp_count_player -Wl,-U,_g_jit_parts -Wl,-U,_g_jit_counts -Wl,-U,_g_jit_part_count" \
    build >> "$LOG" 2>&1 || { grep -E "error|Undefined|duplicate|\"_" "$LOG" | head -30; exit 1; }
APP="build/launcher-$P/Build/Products/Release-$SDK/ForestLauncher.app"
if [ "$P" = ios ]; then
    OUT=$(mktemp -d build/launcher-out.XXXXXX)
    mkdir "$OUT/Payload"
    cp -R "$APP" "$OUT/Payload/"
    strip -S "$OUT/Payload/ForestLauncher.app/ForestLauncher"
    codesign -f -s - --entitlements ios/launcher/Launcher/Launcher.entitlements "$OUT/Payload/ForestLauncher.app"
    (cd "$OUT" && zip -qry ForestLauncher.ipa Payload)
    ls -la "$OUT/ForestLauncher.ipa"
else
    codesign -f -s - "$APP"
    echo "$APP"
fi
