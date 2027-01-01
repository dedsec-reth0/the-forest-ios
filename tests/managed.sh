#!/bin/bash
# Methods of the game's own Assembly-CSharp, run by its own mono.dll in the host with no executable memory, against
# answers worked out independently. Needs your own copy of the game (FOREST_GAME).
cd "$(dirname "$0")/.." || exit 1
# In the iPhone Simulator: HOST="xcrun simctl spawn <device> build/iossim/forest-host" SIMCTL_CHILD_FOREST_GAME=<game folder>
HOST=${HOST:-build/macos/forest-host}
A='C:\Game\TheForest32_Data\Managed\Assembly-CSharp.dll'
out=$(mktemp -d); n=0
check() {  # expected-regex class method args...
    local want=$1; shift; n=$((n + 1))
    ( $HOST mono "$A" "$@" >"$out/$n.log" 2>&1
      if grep -qE -- "$want" "$out/$n.log"; then echo "ok   $*"; else echo "FAIL $* (want $want)"; tail -3 "$out/$n.log"; fi ) >"$out/$n.res" &
}
md5=$(python3 -c 'import hashlib;print(hashlib.md5(b"The Forest").hexdigest().upper())')
check "returned $md5 in"            TheForest.Tools.Hash ToMD5 'The Forest'
check 'returned -90 in'             NGUIMath WrapAngle 270
check 'returned ABCDEF in'          NGUIMath DecimalToHex24 11259375
check 'returned 2 in'               NGUIMath RepeatIndex 7 5
check 'threw: System.NotImplementedException: Obsolete' Pathfinding.AstarMath 'Repeat(int,int)' 7 5
check 'returned 6.25 in'            ScionEngine.ScionUtility Square 2.5
check 'returned red text in'        NGUIText StripSymbols '[ff0000]red[-] text'
check 'returned \{"axe":\[1,5000000000,true\],"name":"Timmy"\} in' LitJson.JsonMapper 'ToObject(string)>ToJson' '{ "axe": [1, 5000000000, true], "name" : "Timmy" }'
# The game's LitJson boxes a float and unboxes a double (seen in its IL), so a fraction must fail like this:
check 'threw: System.InvalidCastException' LitJson.JsonMapper 'ToObject(string)>ToJson' '[2.5]'
check 'threw: LitJson.JsonException' LitJson.JsonMapper 'ToObject(string)' '{ "axe": ]'
# Enough data for many garbage collections: what goes in must come back unchanged.
big=$(python3 -c 'print("["+",".join("{\"k%d\":[%d,\"v%d\"]}"%(i,i,i) for i in range(6000))+"]",end="")')
n=$((n + 1)); ( $HOST mono "$A" LitJson.JsonMapper 'ToObject(string)>ToJson' "$big" >"$out/$n.log" 2>&1
  if BIG=$big python3 -c 'import os,sys;sys.exit(os.environ["BIG"] not in open(sys.argv[1],errors="replace").read())' "$out/$n.log"
  then echo "ok   JSON of ${#big} characters, there and back"; else echo "FAIL large JSON"; tail -c 300 "$out/$n.log"; fi ) >"$out/$n.res" &
wait
cat "$out"/*.res
grep -l . "$out"/*.res >/dev/null; f=$(cat "$out"/*.res | grep -c ^FAIL)
echo "$n checks, $f failed"; rm -r "$out"; [ "$f" = 0 ]
