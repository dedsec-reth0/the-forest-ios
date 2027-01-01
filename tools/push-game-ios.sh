#!/bin/sh
# Copies your own copy of the game (1.8 GB: the 32-bit player and its data) from the Mac into the app's Documents/game.
#   tools/push-game-ios.sh [game dir] [device id]
# In LiveContainer the app's folder is LiveContainer's Documents/Data/Application/<UUID> (LCAppInfo.plist, LCDataUUID).
# After push-game-ios.sh of mafia2-ios, based on mafia2-re by VinTeRuS.
set -eu
GAME=${1:-$HOME/TheForest-data/game}
DEV=${2:-$(xcrun devicectl list devices 2>/dev/null | awk '/iPhone 16 Pro Max/ && /physical/ && !/unavailable/ {for (i=1;i<=NF;i++) if ($i ~ /^[0-9A-F]+-[0-9A-F-]+$/) print $i}' | head -1)}
[ -n "$DEV" ] || { echo "no iPhone 16 Pro Max in reach: unlock it, same Wi-Fi or a cable"; exit 1; }
APP=com.dedsec.forest
LC=$(xcrun devicectl device info apps --device "$DEV" 2>/dev/null | awk '/com\.kdt\.livecontainer/ {for (i=1;i<=NF;i++) if ($i ~ /^com\.kdt\.livecontainer/) print $i}' | head -1)
DOMAIN=$APP; DEST=Documents/game
if [ -n "$LC" ]; then
    TMP=$(mktemp -d)
    if xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer --domain-identifier "$LC" \
        --source "Documents/Applications/$APP.app/LCAppInfo.plist" --destination "$TMP/LCAppInfo.plist" >/dev/null 2>&1; then
        DOMAIN=$LC; DEST="Documents/Data/Application/$(/usr/libexec/PlistBuddy -c "Print :LCDataUUID" "$TMP/LCAppInfo.plist")/Documents/game"
    fi
    rm -r "$TMP"
fi
echo "copying to $DOMAIN:$DEST"
for part in TheForest32.exe steam_api.dll steam_appid.txt lang TheForest32_Data; do
    xcrun devicectl device copy to --device "$DEV" --domain-type appDataContainer --domain-identifier "$DOMAIN" \
        --source "$GAME/$part" --destination "$DEST/$part"
done
echo done
