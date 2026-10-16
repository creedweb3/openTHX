#!/bin/bash
# Tests L0 and L1 (docs/LINUX_PORT.md section 6) on a reference kit: the S1
# kit (tools/wine_s1) or the M1 set (captures/reference, tools/make_reference.py).
#   L0: the Windows test_offline.exe / test_multi.exe under Wine.
#   L1: native test_offline_remote with THX in openthx-thxhost.exe under Wine.
# Each output must hash equal to the Windows reference (ref/<name>.f32 if it
# is there, else ref/hashes.txt). Prints the time of every L0 run and the
# host's THX start time and batch round trips for every L1 run.
# Usage (inside Linux): run_l0_l1.sh <kit> [L0|L1]   (default both)
# Needs engine/openthx-thxhost.exe (engine/build.cmd) and
# engine/linux/test_offline_remote (engine/linux/build.sh).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
engine="$here/../../engine"
kit="$1"
levels="${2:-L0 L1}"
cd "$kit"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
if [ ! -d "$WINEPREFIX/drive_c/windows/system32" ]; then
    wineboot -i >/dev/null 2>&1
    wineserver -w
fi
cp RZTHXHPAPO.dll "$WINEPREFIX/drive_c/windows/system32/RZTHXHPAPO.dll"
cp "$engine/openthx-thxhost.exe" "$engine/linux/test_offline_remote" .
wineserver -p  # keep wineserver up between runs, as the engine's host would
mkdir -p out
pass=0 fail=0

want_hash() {  # $1 = case name
    if [ -f "ref/$1.f32" ]; then sha256sum "ref/$1.f32" | cut -c1-64
    else tr -d '\r' < ref/hashes.txt | grep "^$1 " | awk '{print ($3 != "") ? $3 : $2}'; fi
}

check() {  # $1 = label, $2 = case name, $3 = output file
    local got want
    got=$(sha256sum "$3" 2>/dev/null | cut -c1-64)
    want=$(want_hash "$2")
    if [ -n "$want" ] && [ "${got:0:${#want}}" = "$want" ]; then pass=$((pass+1)); echo "PASS $1 $2"
    else fail=$((fail+1)); echo "FAIL $1 $2: ${got:0:16} vs windows ${want:0:16}"; fi
}

timing() {  # $1 = stderr file: one line of L1 figures
    local s rt
    s=$(grep -o 'THX start: [0-9]* ms' "$1" | tail -1 | grep -o '[0-9]*')
    rt=$(grep '^round trip' "$1" | sed 's/^round trip: //')
    echo "      start ${s:-?} ms, $rt"
}

run() {  # $1 = level, $2 = name, $3 = env, $4 = command line (OUT = output path)
    local out="out/$1.$2.f32" c start took
    c=${4//OUT/$out}
    [ "$1" = L1 ] && c=${c/test_offline.exe/.\/test_offline_remote} && c=${c/test_multi.exe/.\/test_offline_remote --multi}
    [ "$1" = L0 ] && c="wine $c"
    start=$(date +%s.%N)
    env $3 $c >/dev/null 2>"out/$1.$2.err"
    took=$(echo "$(date +%s.%N) - $start" | bc)
    if [ "${4%% *}" = test_multi.exe ]; then
        for i in 1 2 3 4; do check "$1" "$2$i" "${out%.f32}$i.f32"; done
    else
        check "$1" "$2" "$out"
    fi
    echo "      $1 $2: ${took} s"
    [ "$1" = L1 ] && timing "out/$1.$2.err"
}

cases() {  # the kit's cases, plus the M1 set's four-instance runs
    grep -v '^#' cases.txt | grep .
    grep -o '^[^ ]*\.multi1 ' ref/hashes.txt 2>/dev/null | while read -r m; do
        sig=${m%.multi1}
        ch=$(grep "in/$sig.f32 " cases.txt | head -1 | sed "s|.*in/$sig.f32 \([0-9]*\) .*|\1|")
        echo "$sig.multi||test_multi.exe in/$sig.f32 $ch device.pb comm.pb OUT spatial.pb rdr2_imm.pb valorant_com.pb spatial.pb"
    done
}

for level in $levels; do
    while IFS='|' read -r name env cmd; do
        name=$(echo $name); env=$(echo $env)
        # test_multi writes OUT<n>.f32: give it the prefix without .f32.
        [ "${cmd%% *}" = test_multi.exe ] && cmd=${cmd/OUT/out\/$level.$name}
        run "$level" "$name" "$env" "$cmd"
    done < <(cases)
done
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
