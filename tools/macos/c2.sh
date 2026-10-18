#!/bin/bash
# Test C2 (docs/MACOS_PORT.md section 5): the macOS engine live, end to end,
# against the Windows offline render. BlackHole 16ch stands in for the
# virtual device apps play into (the engine makes it the default output),
# BlackHole 2ch for the headphones: what the engine plays there comes back
# on its input, where ca_record reads it. ca_play plays the signal into
# the default output on the 480-frame grid. --capture mix (no consent
# needed): the signal is "the system", in Stereo then THX Spatial Audio.
#   c2.sh <kit dir>   (kit: l4/in/<signal>.f32, l4/out/<signal>.<mode>.f32, spatial.pb device.pb comm.pb)
# Needs: engine/macos built, wine on PATH with the kit's host, BlackHole
# 16ch and 2ch installed, swiftc. Prints PASS/FAIL per mode.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
repo="$here/../.."
kit="$(cd "$1" && pwd)"
signal="${C2_SIGNAL:-quiet_music}"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all OPENTHX_NO_FADE=1 OPENTHX_STATS=5 OPENTHX_THXHOST="$kit/openthx-thxhost.exe"
work=$(mktemp -d)
mkdir -p "$work/profiles/apps"
cp "$kit/spatial.pb" "$kit/device.pb" "$kit/comm.pb" "$work/profiles/"
cp "$repo/profiles/games.txt" "$work/profiles/" 2>/dev/null || true
(cd "$here" && swiftc -O ca_play.swift -o ca_play -framework CoreAudio -framework AudioToolbox && swiftc -O ca_record.swift -o ca_record -framework CoreAudio) || exit 1
pass=0 fail=0
tick() { sed -n 's/.*first at tick \([0-9]*\).*/\1/p' "$1"; }

for mode in stereo spatial; do
    echo "system=$mode" > "$work/profiles/apps.txt"
    mkdir -p "$work/dump"
    OPENTHX_DUMP="$work/dump" "$repo/engine/macos/openthx-engine" --profiles "$work/profiles" --out "BlackHole 2ch" --sink "BlackHole 16ch" --capture mix \
        --thxhost "$kit/openthx-thxhost.exe" </dev/null >"$work/engine.$mode.log" 2>&1 &
    eng=$!
    for i in $(seq 100); do grep -q "control on" "$work/engine.$mode.log" && break; sleep 0.1; done
    if ! grep -q "control on" "$work/engine.$mode.log"; then echo "FAIL $mode: engine did not start"; cat "$work/engine.$mode.log"; fail=$((fail+1)); kill $eng 2>/dev/null; continue; fi
    sleep 1
    file="$kit/l4/in/$signal.f32"
    secs=$(( $(stat -f %z "$file") / 4 / 2 / 48000 + 4 ))
    "$here/ca_record" "$work/$mode.rec.f32" "$secs" "BlackHole 2ch" >"$work/$mode.rec.log" 2>&1 &
    rec=$!
    sleep 0.5
    "$here/ca_play" "$file" 2 >"$work/$mode.play.log" 2>&1
    wait $rec
    kill -TERM $eng 2>/dev/null; wait $eng 2>/dev/null
    echo "   play: $(cat "$work/$mode.play.log")"; echo "   rec:  $(cat "$work/$mode.rec.log")"
    grep -E "underrun|glitch|playing|THX instance|stats" "$work/engine.$mode.log" | tail -4 | sed 's/^/   /'
    r=$(python3 "$here/c2_compare.py" "$work/$mode.rec.f32" "$kit/l4/out/$signal.$mode.f32")
    if [ $? = 0 ]; then pass=$((pass+1)); echo "PASS $signal $mode: $r"; else fail=$((fail+1)); echo "FAIL $signal $mode: $r"; fi
    # THX's own input and output inside the engine (OPENTHX_DUMP), against the source and the render.
    dump=$(ls -t "$work/dump/"*.in.f32 2>/dev/null | head -1)
    if [ -n "$dump" ]; then
        mv "$dump" "$work/$mode.thx_in.f32"; mv "${dump%.in.f32}.out.f32" "$work/$mode.thx_out.f32"
        echo "   thx in vs source: $(python3 "$here/c2_compare.py" "$work/$mode.thx_in.f32" "$file" 2>&1)"
        echo "   thx out vs render: $(python3 "$here/c2_compare.py" "$work/$mode.thx_out.f32" "$kit/l4/out/$signal.$mode.f32" 2>&1)"
    fi
done
[ -n "${C2_KEEP:-}" ] && cp -r "$work/." "$C2_KEEP"
rm -rf "$work"
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
