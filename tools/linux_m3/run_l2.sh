#!/bin/bash
# Test L2 (docs/LINUX_PORT.md section 6): every app session dumped by the
# Windows engine (OPENTHX_DUMP, OPENTHX_NO_FADE=1) is fed through the Linux
# engine path (engine/linux/test_l2: tap ring, core, Wine host) and its mix
# must equal the Windows engine's mix of that THX output byte for byte.
#
# Usage (inside Linux): run_l2.sh <dump dir> <profiles dir> [quantum ...]
#   <dump dir>: <exe>.<pid>.in.f32 / .out.f32 pairs and engine.log
#     (captures/reference/dump from tools/make_reference.py --live).
#   <profiles dir>: the profiles the Windows engine used (copied, not changed).
#   Modes: make_reference.py plays every signal in Stereo, then all again in
#   THX Spatial Audio, so the first half of the sessions in engine.log are
#   stereo and the second half spatial. Override with MODES="stereo spatial ...".
# Needs engine/openthx-thxhost.exe (engine/build.cmd), engine/linux/test_l2
# (engine/linux/build.sh) and the DLL in the Wine prefix (run_l0_l1.sh puts it there).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
engine="$here/../../engine"
dump="$(cd "$1" && pwd)"
shift
profiles="$1"
shift
quanta="${*:-1024 480 256}"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
export OPENTHX_THXHOST="$engine/openthx-thxhost.exe"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
wineserver -p

mapfile -t sessions < <(tr -d '\r' < "$dump/engine.log" | sed -n 's/^openthx: \(.*\) (pid \([0-9]*\)) playing.*/\1.\2/p')
n=${#sessions[@]}
if [ -n "${MODES:-}" ]; then read -r -a modes <<< "$MODES"
else modes=(); for ((i = 0; i < n; i++)); do modes+=("$([ $i -lt $((n / 2)) ] && echo stereo || echo spatial)"); done; fi

pass=0 fail=0
for ((i = 0; i < n; i++)); do
    s=${sessions[$i]} mode=${modes[$i]}
    exe=${s%.*}
    in="$dump/$s.in.f32" want="$dump/$s.out.f32"
    ch=$(( $(stat -c %s "$in") / $(stat -c %s "$want") * 2 ))
    for q in $quanta; do
        rm -rf "$work/profiles" && cp -r "$profiles" "$work/profiles"
        # The device and comm settings of the kit the dumps belong to: the
        # Windows engine rewrites profiles/ as it is used.
        for b in device comm; do [ -f "$dump/../$b.pb" ] && cp "$dump/../$b.pb" "$work/profiles/"; done
        if "$engine/linux/test_l2" "$work/profiles" "$exe" "$mode" "$in" "$ch" "$work/out.f32" "$q" "$want" 2>"$work/err"; then
            pass=$((pass+1)); echo "PASS $s $mode ${ch}ch quantum $q"
        else
            fail=$((fail+1)); echo "FAIL $s $mode ${ch}ch quantum $q"; cat "$work/err"
        fi
    done
done
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
