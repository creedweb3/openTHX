#!/bin/bash
# Test L5 (docs/LINUX_PORT.md section 6): live Mode B against Windows. The
# stand-in headphones are a 44.1 kHz null sink ("test-hp44"), so the engine
# runs Mode B: THX and the block grid on openTHX's 48 kHz graph, the mix
# through THX's MFX resampler into the headphones' own 44.1 kHz graph.
# Each case plays an L4 signal (--align 480) into a fresh engine (a fresh
# resampler, as THX's MFX after a reconnect) and records the headphones.
# Pass: the recording holds, frame for frame, the Windows offline render
# (captures/reference/l4/out) resampled after some silent blocks (the app's
# lead-in, found by engine/linux/test_mfx), and that resampled output's
# SHA-256 is the one THX's own MFX resampler gives on Windows for the same
# lead (captures/reference/l5/refs.txt, tools/linux_m5/make_l5_refs.cpp).
#
# Usage (inside Linux, PipeWire and WirePlumber running):
#   run_l5.sh <kit> <profiles dir>
#   <kit>: captures/reference (l4/, l5/refs.txt, spatial.pb, device.pb, comm.pb).
# L5_KEEP=<dir> keeps the recordings and logs; L5_ONLY="loud_noise.spatial ..."
# runs only those.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
engine="$here/../../engine"
kit="$(cd "$1" && pwd)"
profiles="$2"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all OPENTHX_NO_FADE=1
work=$(mktemp -d)
cp -r "$profiles" "$work/profiles"
cp "$kit/spatial.pb" "$kit/device.pb" "$kit/comm.pb" "$work/profiles/"
echo "Game71.exe=spatial" >> "$work/profiles/apps.txt"
echo "L4Crisp.exe=crisp" >> "$work/profiles/apps.txt"
trap '[ -n "${L5_KEEP:-}" ] && cp -r "$work/." "$L5_KEEP"; rm -rf "$work"' EXIT

pw-cli ls Node | grep -q 'node.name = "test-hp44"' ||
    pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=test-hp44 node.description="Test Headphones 44k"
        media.class=Audio/Sink audio.channels=2 audio.position=[FL FR] audio.rate=44100 object.linger=true priority.driver=2000 }' >/dev/null
sleep 0.5

pass=0 fail=0
for c in loud_noise:2:Game71.exe:spatial quiet_music:2:Game71.exe:spatial transients:2:Game71.exe:spatial \
         mono:2:Game71.exe:spatial silence_reset:2:Game71.exe:spatial surround_71:8:Game71.exe:spatial \
         loud_noise:2:L4Crisp.exe:crisp quiet_music:2:L4Crisp.exe:crisp; do
    IFS=: read -r sig ch exe mode <<< "$c"
    name="$sig.$mode"
    [ -z "${L5_ONLY:-}" ] || [[ " $L5_ONLY " == *" $name "* ]] || continue
    log="$work/$name.engine.log"
    "$engine/linux/openthx-engine" --profiles "$work/profiles" --out test-hp44 </dev/null >"$log" 2>&1 &
    eng=$!
    for i in $(seq 100); do grep -q "control on" "$log" && break; sleep 0.1; done
    file="$kit/l4/in/$sig.f32"
    secs=$(echo "$(stat -c %s "$file") / 4 / $ch / 48000 + 3" | bc)
    "$engine/linux/test_pw" record "$work/$name.rec.f32" "$secs" --rate 44100 --target test-hp44 2>"$work/$name.rec.log" &
    rec=$!
    sleep 0.3
    "$engine/linux/test_pw" play "$file" "$ch" --binary "$exe" --name "${exe%.exe}" --align 480 2>"$work/$name.play.log"
    wait $rec
    kill -TERM $eng; wait $eng
    r=$("$engine/linux/test_mfx" match "$work/$name.rec.f32" "$kit/l4/out/$name.f32" "$work/$name.out.f32")
    ok=$?
    lead=$(echo "$r" | sed -n 's/^lead \([0-9]*\):.*/\1/p')
    if [ $ok = 0 ]; then
        sum=$(sha256sum "$work/$name.out.f32" | cut -d' ' -f1)
        grep -q "^$name.f32 $lead $sum\$" "$kit/l5/refs.txt" || { ok=1; r="$r; but not the Windows MFX output for lead $lead"; }
    fi
    grep -q "through THX's resampler (DLL table)" "$log" || { ok=1; r="$r; engine not in Mode B with the DLL table"; }
    under=$(grep -o '[0-9]* underruns, [0-9]* glitches' "$log" | tail -1)
    if [ $ok = 0 ]; then pass=$((pass+1)); echo "PASS $name: $r (${under:-0 underruns})"; else fail=$((fail+1)); echo "FAIL $name: $r (${under:-0 underruns})"; fi
done
grep -h -E "output at|headphones' graph|real time" "$work"/*.engine.log | sort | uniq -c
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
