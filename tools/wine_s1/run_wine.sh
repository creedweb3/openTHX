#!/bin/bash
# Spike S1 (docs/LINUX_PORT.md): run the unchanged Windows test programs and
# Razer's THX DLL under Wine and compare every output with the Windows run.
# Usage (inside WSL, from this folder): ./run_wine.sh
set -u
cd "$(dirname "$0")"
export WINEPREFIX="$HOME/.openthx-wine" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
if [ ! -d "$WINEPREFIX/drive_c/windows/system32" ]; then
    wineboot -i >/dev/null 2>&1
    wineserver -w
fi
cp RZTHXHPAPO.dll "$WINEPREFIX/drive_c/windows/system32/RZTHXHPAPO.dll"
mkdir -p out
pass=0 fail=0
while IFS='|' read -r name env cmd; do
    case "$name" in \#*|"") continue;; esac
    name=$(echo $name); env=$(echo $env)
    out="out/$name.f32"; c=${cmd//OUT/$out}
    start=$(date +%s.%N)
    if [ -n "$env" ]; then env $env wine $c >/dev/null 2>out/$name.err; else wine $c >/dev/null 2>out/$name.err; fi
    took=$(echo "$(date +%s.%N) - $start" | bc)
    got=$(sha256sum "$out" 2>/dev/null | cut -c1-16)
    want=$(grep "^$name " ref/hashes.txt | cut -d' ' -f2)
    if [ "$got" = "$want" ]; then echo "PASS $name ($took s)"; pass=$((pass+1)); else echo "FAIL $name: wine $got vs windows $want"; fail=$((fail+1)); fi
done < cases.txt
echo "$pass passed, $fail failed"
