#!/bin/bash
# Live check on real headphones with no virtual device (docs/MACOS_PORT.md):
# the engine taps apps on the headphones themselves (--sink same), mutes
# their originals and plays the processed mix. The test player plays the
# kit's music signal; THX's own input and output (OPENTHX_DUMP) are
# compared with the source and the Windows render. Run it in a Terminal on
# the Mac (not over ssh): the first run asks for the audio-capture consent.
#   live_px7.sh <kit dir> <headphones name part> [stereo|spatial]
set -u
here="$(cd "$(dirname "$0")" && pwd)"
repo="$here/../.."
kit="$(cd "$1" && pwd)"
hp="$2"
mode="${3:-spatial}"
signal="${C2_SIGNAL:-quiet_music}"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all OPENTHX_NO_FADE=1 OPENTHX_STATS=5
bin=$(find "$HOME/wine" /Applications -maxdepth 6 -type d -path "*/Resources/wine/bin" 2>/dev/null | head -1)
[ -n "$bin" ] && export PATH="$bin:$PATH"
work=$(mktemp -d)
mkdir -p "$work/profiles/apps" "$work/dump"
cp "$kit/spatial.pb" "$kit/device.pb" "$kit/comm.pb" "$work/profiles/"
echo "ca_play=$mode" > "$work/profiles/apps.txt"
OPENTHX_DUMP="$work/dump" "$repo/engine/macos/openthx-engine" --profiles "$work/profiles" --out "$hp" --sink same --capture tap \
    --thxhost "$kit/openthx-thxhost.exe" </dev/null >"$work/engine.log" 2>&1 &
eng=$!
for i in $(seq 100); do grep -q "control on" "$work/engine.log" && break; sleep 0.1; done
if ! grep -q "control on" "$work/engine.log"; then echo "engine did not start:"; cat "$work/engine.log"; kill $eng 2>/dev/null; exit 1; fi
sleep 1
file="$kit/l4/in/$signal.f32"
echo "playing $signal in $mode through THX to $hp (listen)..."
"$here/ca_play" "$file" 2 >"$work/play.log" 2>&1
sleep 2
kill -TERM $eng 2>/dev/null; wait $eng 2>/dev/null
echo "   play: $(cat "$work/play.log")"
grep -E "playing|THX|tap|underrun|glitch|input gaps|stats" "$work/engine.log" | tail -5 | sed 's/^/   /'
dump=$(ls -t "$work/dump/"*.in.f32 2>/dev/null | head -1)
if [ -z "$dump" ]; then echo "FAIL: THX got no audio (no tap data: consent? see the engine log above)"; exit 1; fi
echo "   thx in vs source: $(python3 "$here/c2_compare.py" "$dump" "$file" 2>&1)"
r=$(python3 "$here/c2_compare.py" "${dump%.in.f32}.out.f32" "$kit/l4/out/$signal.$mode.f32" 2>&1)
echo "   thx out vs render: $r"
[ -n "${C2_KEEP:-}" ] && cp -r "$work/." "$C2_KEEP"
case $r in equal*) echo "PASS $signal $mode"; exit 0 ;; *) echo "FAIL $signal $mode"; exit 1 ;; esac
