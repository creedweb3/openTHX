#!/bin/bash
# Other rates while playing: a quiet 1 kHz tone plays through the engine to
# stand-in headphones (a virtual sink) at `rate` (TIDAL at 44.1 kHz) while
# PipeWire allows other graph rates. The tone must keep its pitch, without
# gaps, the whole time: a wrong speed moves it (1000 Hz at 48/44.1 is 1088 Hz).
#
# OPENTHX_FORCE_RATE=1: the tone plays at 48 kHz and 4 s in the whole graph
# is forced to `rate` (clock.force-rate), as a device switching rates does.
# The engine rebuilds its output at `rate` and resamples the captures (now
# at `rate` too) to 48 kHz. The second of the switch may have one short gap
# (under 150 ms, the output being rebuilt); its pitch is not checked.
#
# Usage (inside Linux, PipeWire and WirePlumber running):
#   run_rate_change.sh <profiles dir> [rate]
# Needs engine/linux/{openthx-engine,test_pw} (build.sh), engine/openthx-thxhost.exe
# and the DLL in the Wine prefix.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
engine="$here/../../engine"
profiles="$1"
rate="${2:-44100}"
export WINEPREFIX="${WINEPREFIX:-$HOME/.local/share/openthx/wine}" WINEDEBUG=-all OPENTHX_NO_FADE=1
work=$(mktemp -d)
cp -r "$profiles" "$work/profiles"

pw-cli ls Node | grep -q 'node.name = "test-hp"' ||
    pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=test-hp node.description="Test Headphones"
        media.class=Audio/Sink audio.channels=2 audio.position=[FL FR] object.linger=true priority.driver=2000 }' >/dev/null
pw-metadata -n settings 0 clock.allowed-rates "[ 16000 44100 48000 96000 ]" >/dev/null

"$engine/linux/openthx-engine" --profiles "$work/profiles" --out test-hp </dev/null >"$work/engine.log" 2>&1 &
eng=$!
cleanup() {
    pw-metadata -n settings 0 clock.force-rate 0 >/dev/null
    pw-metadata -n settings 0 clock.allowed-rates "[ 48000 ]" >/dev/null
    kill -TERM $eng 2>/dev/null
    wait $eng 2>/dev/null
    rm -rf "$work"
}
trap cleanup EXIT
for i in $(seq 100); do grep -q "control on" "$work/engine.log" && break; sleep 0.1; done
grep -q "control on" "$work/engine.log" || { cat "$work/engine.log"; exit 1; }

force="${OPENTHX_FORCE_RATE:-0}"
app_rate=$rate
[ "$force" = 1 ] && app_rate=48000
python3 - "$work/tone.f32" "$app_rate" <<'EOF'
import array, math, sys
r = int(sys.argv[2])
n = r * 12  # 12 s of 1 kHz at -30 dBFS, stereo
s = [0.03 * math.sin(2 * math.pi * 1000 * i / r) for i in range(n)]
open(sys.argv[1], "wb").write(array.array("f", (v for x in s for v in (x, x))).tobytes())
EOF
"$engine/linux/test_pw" record "$work/rec.f32" 18 --target test-hp 2>/dev/null &
rec=$!
sleep 0.5
"$engine/linux/test_pw" play "$work/tone.f32" 2 --rate "$app_rate" --binary Game71.exe --name Game71 2>/dev/null &
play=$!
sleep 4
[ "$force" = 1 ] && pw-metadata -n settings 0 clock.force-rate "$rate" >/dev/null
wait $play
wait $rec

python3 - "$work/rec.f32" "$force" <<'EOF'
import array, sys
# The tone's pitch, second by second, from its upward zero crossings.
a = array.array("f"); a.frombytes(open(sys.argv[1], "rb").read())
force = sys.argv[2] == "1"
left = a[0::2]
loud = [i for i, v in enumerate(left) if abs(v) > 1e-3]
if not loud:
    print("nothing recorded"); sys.exit(1)
bad = 0
for t in range(loud[0] + 48000 // 2, loud[-1] - 48000, 48000):  # past the start's fade
    w = left[t:t + 48000]
    ups = [i for i in range(1, len(w)) if w[i - 1] < 0 <= w[i]]
    hz = (len(ups) - 1) * 48000 / (ups[-1] - ups[0]) if len(ups) > 2 else 0
    gap = sum(1 for v in w if v == 0) > 480  # 10 ms of silence in the second: an underrun
    t0 = (t - loud[0]) / 48000
    if force and t0 <= 4.3 and t0 + 1 >= 3.7:  # the switch (4 s after the tone starts, give or take)
        run = longest = 0
        for v in w:
            run = run + 1 if v == 0 else 0
            longest = max(longest, run)
        ok = longest < 48000 * 0.15
        bad += not ok
        print(f"  {t0:4.1f} s: the switch, longest gap {longest / 48:.0f} ms{'' if ok else '  <-- too long'}")
        continue
    ok = abs(hz - 1000) < 5 and not gap
    bad += not ok
    print(f"  {t0:4.1f} s: {hz:7.1f} Hz{', gaps' if gap else ''}{'' if ok else '  <-- wrong'}")
sys.exit(1 if bad else 0)
EOF
ok=$?
grep -E "now runs at|playing to|arrives at|graph runs at" "$work/engine.log"
[ $ok = 0 ] && echo "PASS: the tone keeps its pitch ($rate Hz, forced: $force)" || echo "FAIL"
exit $ok
