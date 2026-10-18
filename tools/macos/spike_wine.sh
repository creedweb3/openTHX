#!/bin/bash
# macOS spike M0, part 1 (docs/MACOS_PORT.md): the THX DLL under Wine on a
# Mac renders byte-identically to Windows. Runs the kit's cases (L0:
# test_offline.exe under Wine) and, when the native client builds, L1
# (test_offline_remote with THX in openthx-thxhost.exe under Wine), and
# compares every output's SHA-256 with the Windows reference.
#   spike_wine.sh <kit dir> <RZTHXHPAPO.dll>
# Needs wine on PATH (brew install --cask wine-stable; Rosetta on Apple
# Silicon). Prints PASS/FAIL per case and what the DLL saw (HELLO line).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
repo="$here/../.."
kit="$(cd "$1" && pwd)"
dll="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"  # absolute: the kit is the working dir below
cd "$kit"
export WINEPREFIX="${WINEPREFIX:-$HOME/.openthx-wine}" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
echo "== wine: $(wine --version 2>&1)"
echo "== cpu: $(sysctl -n machdep.cpu.brand_string 2>/dev/null) arm64=$(sysctl -n hw.optional.arm64 2>/dev/null)"
if [ ! -d "$WINEPREFIX/drive_c/windows/system32" ]; then
    wineboot -i >/dev/null 2>&1
    wineserver -w
fi
cp "$dll" "$WINEPREFIX/drive_c/windows/system32/RZTHXHPAPO.dll"
ls -la "$WINEPREFIX/drive_c/windows/system32/RZTHXHPAPO.dll" "$WINEPREFIX/drive_c/windows/"
wineserver -p
mkdir -p out
echo "== loader trace of one case (out/trace.log):"
WINEDEBUG=+loaddll,+module wine test_offline.exe in/loud_noise.f32 2 out/trace.f32 device.pb device.pb comm.pb >/dev/null 2>out/trace.log
grep -i "RZTHX\|err:\|warn:module" out/trace.log | head -12
pass=0 fail=0

want_hash() { tr -d '\r' < ref/hashes.txt | grep "^$1 " | awk '{print ($3 != "") ? $3 : $2}'; }
check() {  # label, case, file
    local got want
    got=$(shasum -a 256 "$3" 2>/dev/null | cut -c1-64)
    want=$(want_hash "$2")
    if [ -n "$want" ] && [ "${got:0:${#want}}" = "$want" ]; then pass=$((pass+1)); echo "PASS $1 $2"
    else fail=$((fail+1)); echo "FAIL $1 $2: ${got:0:16} vs windows ${want:0:16}"; fi
}

echo "== L0: Windows test_offline.exe under Wine"
while IFS='|' read -r name env args; do
    [ -z "$name" ] || [ "${name:0:1}" = "#" ] && continue
    out="out/$name.L0.f32"
    cmd=${args//OUT/$out}
    t0=$(date +%s)
    env $env wine $cmd >/dev/null 2>"out/$name.L0.log"
    echo "   $name: $(( $(date +%s) - t0 )) s"
    check L0 "$name" "$out"
done < cases.txt

echo "== L1: native client, THX in the Wine host"
if clang++ -O2 -std=c++17 -I"$repo/engine" -o test_offline_remote "$repo/engine/linux/test_offline_remote.cpp" "$repo/engine/linux/thx_remote.cpp" 2>out/build_l1.log; then
    export OPENTHX_THXHOST="$kit/openthx-thxhost.exe"
    while IFS='|' read -r name env args; do
        [ -z "$name" ] || [ "${name:0:1}" = "#" ] && continue
        case $args in test_offline.exe*) ;; *) continue ;; esac
        out="out/$name.L1.f32"
        cmd=${args//OUT/$out}
        cmd=${cmd/test_offline.exe/./test_offline_remote}
        env $env $cmd >/dev/null 2>"out/$name.L1.log"
        grep -m1 "HELLO\|sha256\|MXCSR" "out/$name.L1.log" | head -1 | sed 's/^/   /'
        check L1 "$name" "$out"
    done < cases.txt
else
    echo "   test_offline_remote does not build on macOS:"; head -20 out/build_l1.log
    fail=$((fail+1))
fi
wineserver -k 2>/dev/null
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
