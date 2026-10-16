#!/bin/bash
# Test L3 (docs/LINUX_PORT.md section 6): what reaches THX from a PipeWire
# app stream. Test streams (engine/linux/test_pw, as "Game71.exe") play the
# reference signals into the openTHX sink while the engine runs with
# OPENTHX_DUMP; each app's THX input must equal the source, in the channel
# layout Windows gives THX, and match the Windows engine's own dump of the
# same signal. The stand-in headphones are recorded too: their audio must
# be the THX output as the engine mixes it, and (L4-style) the Windows
# engine's output for the same signal.
#
# Usage (inside Linux, PipeWire and WirePlumber running):
#   run_l3.sh <kit> <profiles dir>
#   <kit>: captures/reference (in/*.f32 signals, dump/ Windows OPENTHX_DUMP).
# Creates the stand-in headphones "test-hp" (a null sink) if missing.
# Needs engine/linux/{openthx-engine,test_pw} (build.sh), engine/openthx-thxhost.exe,
# the DLL in the Wine prefix and engine/linux/conf/openthx-upmix.conf in
# ~/.config/pipewire/client.conf.d/.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
engine="$here/../../engine"
kit="$(cd "$1" && pwd)"
profiles="$2"
cmp_py() { python3 "$here/l3_compare.py" "$@"; }
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all OPENTHX_NO_FADE=1
work=$(mktemp -d)
mkdir -p "$work/dump" "$work/in"
cp -r "$profiles" "$work/profiles"

if [ ! -f ~/.config/pipewire/client.conf.d/openthx-upmix.conf ]; then
    echo "missing ~/.config/pipewire/client.conf.d/openthx-upmix.conf (engine/linux/conf)"; exit 2
fi
pw-cli ls Node | grep -q 'node.name = "test-hp"' ||
    pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=test-hp node.description="Test Headphones"
        media.class=Audio/Sink audio.channels=2 audio.position=[FL FR] audio.rate=48000 object.linger=true priority.driver=2000 }' >/dev/null

OPENTHX_DUMP="$work/dump" "$engine/linux/openthx-engine" --profiles "$work/profiles" --out test-hp </dev/null >"$work/engine.log" 2>&1 &
eng=$!
trap 'kill -TERM $eng 2>/dev/null; wait $eng 2>/dev/null; rm -rf "$work"' EXIT
for i in $(seq 50); do grep -q "control on" "$work/engine.log" && break; sleep 0.1; done
grep -q "control on" "$work/engine.log" || { cat "$work/engine.log"; exit 1; }

# Source variants Windows has no capture of: true mono (1 channel), 5.1 with
# side or back surrounds, 44.1 kHz.
python3 - "$kit/in" "$work/in" <<'EOF'
import array, sys
src, dst = sys.argv[1], sys.argv[2]
def load(n):
    a = array.array("f"); a.frombytes(open(f"{src}/{n}.f32", "rb").read()); return a
def save(n, a): open(f"{dst}/{n}.f32", "wb").write(a.tobytes())
m = load("mono"); save("mono1", m[0::2])
s = load("surround_71"); n = len(s) // 8
save("side51", array.array("f", (s[f * 8 + c] for f in range(n) for c in (0, 1, 2, 3, 6, 7))))
save("back51", array.array("f", (s[f * 8 + c] for f in range(n) for c in range(6))))
EOF

pass=0 fail=0
result() {  # $1 = 0 for pass, $2 = label, $3 = detail
    if [ "$1" = 0 ]; then pass=$((pass+1)); echo "PASS $2: $3"; else fail=$((fail+1)); echo "FAIL $2: $3"; fi
}

# play <name> <file> <channels> [test_pw options]: plays it, waits for the
# engine to close the app's pipe; sets $dump to the app's dump (no suffix).
play() {
    local name=$1 file=$2 ch=$3 before secs
    shift 3
    before=$(grep -c ' stopped$' "$work/engine.log")
    secs=$(echo "$(stat -c %s "$file") / 4 / $ch / 44100 + 5" | bc)
    "$engine/linux/test_pw" record "$work/$name.rec.f32" "$secs" --target test-hp 2>/dev/null &
    local rec=$!
    sleep 0.3
    "$engine/linux/test_pw" play "$file" "$ch" --binary Game71.exe --name Game71 "$@" 2>"$work/$name.play.log"
    for i in $(seq 100); do [ "$(grep -c ' stopped$' "$work/engine.log")" -gt "$before" ] && break; sleep 0.1; done
    wait $rec
    dump=$(ls -t "$work/dump/"*.in.f32 | head -1)
    dump=${dump%.in.f32}
}

thx_ch() { echo $(( $(stat -c %s "$1.in.f32") * 2 / $(stat -c %s "$1.out.f32") )); }

# Signals Windows played (2 or 8 channels): equal to the source, to Windows' dump, and the
# headphones get the THX output as mixed, equal to the Windows engine's output.
for sig in loud_noise quiet_music transients mono silence_reset surround_71; do
    ch=$([ $sig = surround_71 ] && echo 8 || echo 2)
    play "$sig" "$kit/in/$sig.f32" "$ch"
    tch=$(thx_ch "$dump")
    r=$(cmp_py same "$dump.in.f32" "$tch" "$kit/in/$sig.f32" "$ch"); result $? "$sig ${ch}ch input = source" "THX got $tch ch, $r"
    win=$(cmp_py find "$dump.in.f32" "$tch" "$kit/dump"); result $? "$sig ${ch}ch input = Windows dump" "$win"
    r=$(cmp_py mix "$work/$sig.rec.f32" "$dump.out.f32"); result $? "$sig headphones = THX output mixed" "$r"
    # The engine plays Game71.exe in Stereo (not in apps.txt): the Windows
    # session of that mode is the earlier one in its log.
    w=""
    for s in $win; do
        p=${s%.in.f32}; p=${p##*.}
        [ -z "$w" ] || [ "$(grep -n "(pid $p)" "$kit/dump/engine.log" | head -1 | cut -d: -f1)" -lt \
            "$(grep -n "(pid ${w##*.})" "$kit/dump/engine.log" | head -1 | cut -d: -f1)" ] && w=${s%.in.f32}
    done
    # THX works in 480-frame blocks: its output can only match when the signal
    # starts at the same place in the first block on both systems.
    if [ -n "$w" ]; then
        lin=$(cmp_py lead "$dump.in.f32" "$tch") win_lead=$(cmp_py lead "$kit/dump/$w.in.f32" "$tch")
        if [ $((lin % 480)) = $((win_lead % 480)) ]; then
            r=$(cmp_py mix "$work/$sig.rec.f32" "$kit/dump/$w.out.f32"); result $? "$sig headphones = Windows engine output ($w)" "$r"
        else
            echo "INFO $sig: signal starts at frame $((lin % 480)) of THX's first block here, $((win_lead % 480)) on Windows ($w): outputs not comparable (L4 needs aligned playback)"
        fi
    fi
done

# Layouts without a Windows capture: the channel map Windows' 7.1 cable uses (mask 0x63F).
play mono1 "$work/in/mono1.f32" 1
r=$(cmp_py same "$dump.in.f32" "$(thx_ch "$dump")" "$work/in/mono1.f32" 1 0,0); result $? "mono 1ch to FL+FR" "$r"
play side51 "$work/in/side51.f32" 6 --pos FL,FR,FC,LFE,SL,SR
r=$(cmp_py same "$dump.in.f32" "$(thx_ch "$dump")" "$work/in/side51.f32" 6 0,1,2,3,-,-,4,5); result $? "5.1 side to FL FR FC LFE . . SL SR" "$r"
play back51 "$work/in/back51.f32" 6 --pos FL,FR,FC,LFE,RL,RR
r=$(cmp_py same "$dump.in.f32" "$(thx_ch "$dump")" "$work/in/back51.f32" 6 0,1,2,3,4,5,-,-); result $? "5.1 back to FL FR FC LFE RL RR . ." "$r"

# Volume (plan 1.4, spike S5): the app at 50 %: THX still gets the source at full level.
play volume "$kit/in/loud_noise.f32" 2 --volume 0.5
r=$(cmp_py same "$dump.in.f32" "$(thx_ch "$dump")" "$kit/in/loud_noise.f32" 2); result $? "app volume 0.5: input = source (full level)" "$r"
r=$(cmp_py mix "$work/volume.rec.f32" "$dump.out.f32" 0.5); result $? "app volume 0.5: headphones = THX output x 0.5" "$r"

# Two apps at once: each THX instance gets its own app only (unmixed).
# Counted in the engine's log: PipeWire reuses node ids, so a dump file can be overwritten.
before=$(grep -c " playing (" "$work/engine.log")
"$engine/linux/test_pw" play "$kit/in/quiet_music.f32" 2 --binary Spotify.exe --name Spotify 2>/dev/null &
other=$!
"$engine/linux/test_pw" play "$kit/in/surround_71.f32" 8 --binary Game71.exe --name Game71 2>/dev/null
wait $other
sleep 1
for app in Spotify.exe:quiet_music:2 Game71.exe:surround_71:8; do
    IFS=: read -r exe sig ch <<< "$app"
    d=$(ls -t "$work/dump/$exe".*.in.f32 | head -1)
    r=$(cmp_py same "$d" "$ch" "$kit/in/$sig.f32" "$ch"); result $? "two apps: $exe gets only its own audio" "$r"
done
n=$(( $(grep -c " playing (" "$work/engine.log") - before ))
[ $n = 2 ]; result $? "two apps: one THX instance each" "$n pipes opened"

# Moved to the headphones while playing: the stream applies its own volume again.
"$engine/linux/test_pw" play "$kit/in/loud_noise.f32" 2 --binary Game71.exe --name Game71 --volume 0.5 2>/dev/null &
player=$!
sleep 3
node=$(pw-dump | python3 -c 'import json,sys; print([o["id"] for o in json.load(sys.stdin) if o.get("type")=="PipeWire:Interface:Node" and o["info"]["props"].get("node.name")=="Game71"][0])')
pw-metadata "$node" target.object test-hp >/dev/null
sleep 1.5
soft=$(pw-dump | python3 -c '
import json,sys
for o in json.load(sys.stdin):
    if o.get("type")=="PipeWire:Interface:Node" and o["info"]["props"].get("node.name")=="Game71":
        print([p["softVolumes"] for p in o["info"]["params"].get("Props",[]) if "softVolumes" in p][0])')
wait $player
[ "$soft" = "[0.5, 0.5]" ]; result $? "moved to the headphones: own volume back" "softVolumes $soft"

# 44.1 kHz app: PipeWire resamples to 48 kHz before openTHX (not bit-exact by nature).
play rate441 "$kit/in/loud_noise.f32" 2 --rate 44100
frames=$(( $(stat -c %s "$dump.in.f32") / 4 / $(thx_ch "$dump") ))
src=$(( $(stat -c %s "$kit/in/loud_noise.f32") / 8 ))
echo "INFO 44.1 kHz: $src frames played, THX got $frames at 48 kHz (ratio $(echo "scale=4; $frames / $src" | bc))"

kill -TERM $eng; wait $eng
grep -E "error|underrun|failed" "$work/engine.log" && echo "(engine log above)"
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
