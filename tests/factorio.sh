#!/usr/bin/env bash
# Optional Factorio 2.1.28 win64 correctness test on Linux with Wine.
# Uses a private copy of the binary. The original data directory is read only.
set -euo pipefail
ulimit -c 0
binary=$(realpath "${1:?pass the path to bin/x64/factorio.exe}")
data=$(realpath "$(dirname "$binary")/../../data")
cd "$(dirname "$0")"
proxy=$(realpath "${2:-../version.dll}")
test -r "$binary" && test -d "$data" && test -r "$proxy"
mkdir -p build
work=$(mktemp -d "$PWD/build/factorio.XXXXXXXX")
echo "Scenario logs and state samples in $work"
mkdir -p "$work/bin/x64"
cp "$binary" "$work/bin/x64/factorio.exe"
cp "$(dirname "$binary")/../../config-path.cfg" "$work/"
ln -s "$data" "$work/data"
cp -R scenarios "$work/"
cd "$work"
export WINEDEBUG=${WINEDEBUG:--all}
export WINEDLLOVERRIDES="version=n,b${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"
for name in ${!FA_@}; do unset "$name"; done
wine bin/x64/factorio.exe --version | grep -E '^Version: 2\.1\.28 '

scenario() {
    local dir=$1
    shift
    mkdir -p "$dir/mods"
    cp -R scenarios "$dir/"
    printf '[path]\nread-data=%s\nwrite-data=%s\n[other]\nenable-crash-log-uploading=false\n' \
        "$(winepath -w "$PWD/data")" "$(winepath -w "$PWD/$dir")" > "$dir/config.ini"
    timeout -k 5 180 env FA_POOL_GB=-1 FA_STATS=2 "$@" wine bin/x64/factorio.exe \
        -c "$dir/config.ini" --mod-directory "$dir/mods" \
        --test-scenario allocator --test-ticks 2300 >"$dir/run.log" 2>&1
    grep -q 'Test passed at tick' "$dir/run.log"
    test "$(wc -l < "$dir/script-output/state.txt")" -eq 220
    test -s "$dir/script-output/sectors.txt"
    if [[ $dir != native ]]; then
        for file in state.txt sectors.txt; do
            cmp "native/script-output/$file" "$dir/script-output/$file"
        done
    fi
}

scenario native
cp "$proxy" bin/x64/version.dll
# An ordinary launch must install the full preset without any feature flags.
scenario default
grep -Eq 'cb=[12]\(b=64,16/10/4,on=1\)' default/run.log
grep -Fq 'eolw=4(on=1) acb=2(on=1) acn=1(on=1) chart=1(on=1) cbsk=3(on=1)' default/run.log
grep -Fq 'all=1 rel=0 en=1(on=1) ensp=1(on=1,th=25) enw=1(on=1,min=4096) eol=2(n=9) eols=0(on=0,p=64) radar=1(on=1) rscan=4(on=1)' default/run.log
grep -Fq '[FA EOL_PRED] mode=1 mask=0x1008' default/run.log
grep -Fq '[FA PACK_21] mode=3' default/run.log
grep -Fq '[FA CB PREP] mode=1' default/run.log
for feature in CRAFT_FLOW CRAFT_ITEMS CRAFT_STEP ORBIT_SLOTS HUB_COUNTS INS_STACKS TL_SCHEDULE RADAR_QUEUE AC_SPAWN; do
    grep -Fq "[FA $feature] mode=1 on=1" default/run.log
done
grep -Fq '[FA REPACK] mode=2 on=1' default/run.log
grep -Fq '[FA EN_LAZY] mode=3 on=1' default/run.log
scenario allocator FA_ALL_OPT=0
grep -Fq 'eolw=0(on=0) acb=0(on=0) acn=0(on=0) chart=0(on=0) cbsk=0(on=0)' allocator/run.log
grep -Fq 'cb=0(b=64,16/10/4,on=0)' allocator/run.log
grep -Fq 'all=0 rel=0 en=0(on=0) ensp=0(on=0,th=25) enw=0(on=0,min=4096) eol=0(n=0) eols=0(on=0,p=64) radar=0(on=0) rscan=0(on=0)' allocator/run.log
# This small map needs a lower threshold to exercise parallel work.
scenario workers FA_EN_WINDOW_MIN=256 FA_RADAR_SCAN=0
grep -Fq 'radar=1(on=1) rscan=0(on=0)' workers/run.log
grep -Eq 'sp: rep=[1-9]' workers/run.log
grep -Eq 'enw: disp=[1-9].*desync=0' workers/run.log
scenario verify FA_ALL_OPT=1 FA_EN_WINDOW_MIN=256 FA_EN_WINDOW=3 FA_EN_SPARSE=2 FA_EOL_OPT=3
grep -Eq 'sp: rep=0.*checked=[1-9][0-9]* mismatch=0' verify/run.log
grep -Eq 'enw: disp=[1-9].*desync=0 checked=[1-9][0-9]* mismatch=0' verify/run.log
scenario window FA_ALL_OPT=0 FA_EN_WINDOW=5 FA_EN_WINDOW_MIN=256
grep -Fq 'en=0(on=1) ensp=0(on=0,th=25) enw=5(on=1,min=256)' window/run.log
grep -Eq 'enw: disp=[1-9].*desync=0' window/run.log
echo "PASS Windows Factorio scenario, 220 state samples and sector events match in each run"
