#!/bin/bash
# Test L4 (docs/LINUX_PORT.md section 6): live Mode A against Windows. Test
# streams (engine/linux/test_pw) play the reference signals into the
# openTHX sink, starting on the graph clock's 480-frame grid (--align 480),
# so THX gets the same blocks as test_offline.exe on Windows. The stand-in
# headphones' recording must equal the Windows offline render
# (captures/reference/l4/out/<signal>.<mode>.f32, made on Windows by
# make_l4_refs.py from the signals without their leading silent blocks)
# frame for frame. Also prints the latency from the app's buffer to the
# headphones for each, and for a stream played to the headphones directly
# (the graph's own share).
#
# Usage (inside Linux, PipeWire and WirePlumber running):
#   run_l4.sh <kit> <profiles dir>
#   <kit>: captures/reference (l4/, spatial.pb, device.pb, comm.pb).
# The profiles are copied and get the kit's blobs, so the engine's THX
# Spatial Audio and crisp settings are those of the renders.
# Creates the stand-in headphones "test-hp" (a null sink) if missing. Needs
# what run_l3.sh needs. L4_KEEP=<dir> keeps the dumps, recordings and log there;
# L4_ONLY="loud_noise.spatial ..." runs only those. L4_HP=<sink node.name>
# plays to real headphones instead of the stand-in (audible); L4_CASES
# replaces the case list ("signal:channels:exe:mode ...").
set -u
here="$(cd "$(dirname "$0")" && pwd)"
engine="$here/../../engine"
kit="$(cd "$1" && pwd)"
profiles="$2"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all OPENTHX_NO_FADE=1 OPENTHX_STATS=5
work=$(mktemp -d)
mkdir -p "$work/dump"
cp -r "$profiles" "$work/profiles"
cp "$kit/spatial.pb" "$kit/device.pb" "$kit/comm.pb" "$work/profiles/"
# An app not in apps.txt plays in Stereo.
echo "Game71.exe=spatial" >> "$work/profiles/apps.txt"
echo "L4Crisp.exe=crisp" >> "$work/profiles/apps.txt"
echo "MusicSpatial.exe=spatial" >> "$work/profiles/apps.txt"
echo "MusicStereo.exe=stereo" >> "$work/profiles/apps.txt"
hp=${L4_HP:-test-hp}

[ "$hp" != test-hp ] || pw-cli ls Node | grep -q 'node.name = "test-hp"' ||
    pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=test-hp node.description="Test Headphones"
        media.class=Audio/Sink audio.channels=2 audio.position=[FL FR] audio.rate=48000 object.linger=true priority.driver=2000 }' >/dev/null
# --out takes the sink's description.
hp_desc=$(pw-cli ls Node | grep -A12 "node.name = \"$hp\"" | sed -n 's/.*node.description = "\(.*\)"/\1/p' | head -1)

OPENTHX_DUMP="$work/dump" "$engine/linux/openthx-engine" --profiles "$work/profiles" --out "${hp_desc:-$hp}" </dev/null >"$work/engine.log" 2>&1 &
eng=$!
trap 'kill -TERM $eng 2>/dev/null; wait $eng 2>/dev/null; [ -n "${L4_KEEP:-}" ] && cp -r "$work/." "$L4_KEEP"; rm -rf "$work"' EXIT
for i in $(seq 50); do grep -q "control on" "$work/engine.log" && break; sleep 0.1; done
grep -q "control on" "$work/engine.log" || { cat "$work/engine.log"; exit 1; }

pass=0 fail=0
tick() { sed -n 's/.*first at tick \([0-9]*\).*/\1/p' "$1"; }

# play <name> <signal> <channels> <exe> [target]: records the headphones
# while the signal plays; with a target the stream goes there directly.
play() {
    local name=$1 file="$kit/l4/in/$2.f32" ch=$3 exe=$4 target=${5:-} before secs
    before=$(grep -c ' stopped$' "$work/engine.log")
    secs=$(echo "$(stat -c %s "$file") / 4 / $ch / 48000 + 3" | bc)
    "$engine/linux/test_pw" record "$work/$name.rec.f32" "$secs" --target "$hp" 2>"$work/$name.rec.log" &
    local rec=$!
    sleep 0.3
    "$engine/linux/test_pw" play "$file" "$ch" --binary "$exe" --name "${exe%.exe}" --align 480 \
        ${target:+--target "$target"} 2>"$work/$name.play.log"
    [ -n "$target" ] || for i in $(seq 100); do [ "$(grep -c ' stopped$' "$work/engine.log")" -gt "$before" ] && break; sleep 0.1; done
    wait $rec
}

cases=${L4_CASES:-"loud_noise:2:Game71.exe:spatial quiet_music:2:Game71.exe:spatial transients:2:Game71.exe:spatial
         mono:2:Game71.exe:spatial silence_reset:2:Game71.exe:spatial surround_71:8:Game71.exe:spatial
         loud_noise:2:L4Crisp.exe:crisp quiet_music:2:L4Crisp.exe:crisp"}
for c in $cases; do
    IFS=: read -r sig ch exe mode <<< "$c"
    [ -z "${L4_ONLY:-}" ] || [[ " $L4_ONLY " == *" $sig.$mode "* ]] || continue
    play "$sig.$mode" "$sig" "$ch" "$exe"
    # The newest dump of this app: node ids are reused, so not by name.
    dump=$(ls -t "$work/dump/$exe".*.in.f32 | head -1)
    tch=$(( $(stat -c %s "$dump") * 2 / $(stat -c %s "${dump%.in.f32}.out.f32") ))
    r=$(python3 "$here/l4_compare.py" "$work/$sig.$mode.rec.f32" "$kit/l4/out/$sig.$mode.f32" "$dump" "$tch" "$kit/l4/in/$sig.f32" "$ch" \
        "$(tick "$work/$sig.$mode.play.log")" "$(tick "$work/$sig.$mode.rec.log")")
    if [ $? = 0 ]; then pass=$((pass+1)); echo "PASS $sig $mode: $r"; else fail=$((fail+1)); echo "FAIL $sig $mode: $r"; fi
done

# The graph alone: a stream straight to the headphones, recorded the same way.
if [ "${L4_DIRECT:-1}" = 1 ]; then  # L4_DIRECT=0 skips it (loud noise on real headphones)
play direct loud_noise 2 Direct.exe "$hp"
r=$(python3 "$here/l4_compare.py" "$work/direct.rec.f32" "$kit/l4/in/loud_noise.f32" "$kit/l4/in/loud_noise.f32" 2 "$kit/l4/in/loud_noise.f32" 2 \
    "$(tick "$work/direct.play.log")" "$(tick "$work/direct.rec.log")")
echo "INFO direct to the headphones (no openTHX): $r"
fi

kill -TERM $eng; wait $eng
grep -E "stats|underrun|real time|THX instance" "$work/engine.log"
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
