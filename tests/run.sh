#!/usr/bin/env bash
# factorio_alloc_windows test runner, see README.md
set -u
cd "$(dirname "$0")"
B=build
MODE=${1:-quick}
LOG=$B/logs
mkdir -p "$LOG"

# Never lock large pages, set another value to run the tests with them
export FA_POOL_GB=${FA_POOL_GB:--1}

case "$(uname -s)" in
    *_NT*)
        # Windows has a timeout command of its own
        PATH=/usr/bin:$PATH
        start=()
        # Tests named after Factorio write reports to %TEMP%\falloc, keep those of the game
        mkdir -p "$B/tmp"
        export TMP="$PWD/$B/tmp" TEMP="$PWD/$B/tmp"
        ;;
    *)
        start=(${WINE-wine})
        export WINEDEBUG=${WINEDEBUG--all}
        export WINEDLLOVERRIDES="version=n,b${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"
        ;;
esac

# Some tests abort on purpose
ulimit -c 0

pass=0
fail=0
skip=0
failed=()

# Tests at a time: JOBS, or the -jN of make, or one for each CPU thread
JOBS=${JOBS:-$(sed -nE 's/.*(^| )-j([0-9]+).*/\2/p' <<<"${MAKEFLAGS:-}")}
[[ $JOBS =~ ^[1-9][0-9]*$ ]] || JOBS=$(nproc)

pending=() # result files of started tests and section titles, printed in this order

# Prints finished results, or all of them after waiting with "all"
results() {
    local name rc secs log
    while [ ${#pending[@]} -gt 0 ]; do
        if [[ ${pending[0]} == ==* ]]; then echo "${pending[0]}"; pending=("${pending[@]:1}"); continue; fi
        while [ ! -e "${pending[0]}" ]; do
            [ "${1:-}" = all ] || return 0
            wait -n
        done
        { read -r rc; read -r secs; read -r name; read -r log; } <"${pending[0]}"
        rm -f -- "${pending[0]}"
        pending=("${pending[@]:1}")
        if [ "$rc" = 0 ]; then
            pass=$((pass + 1))
            printf '  PASS  %-58s %4ds\n' "$name" "$secs"
        else
            fail=$((fail + 1))
            failed+=("$name")
            printf '  FAIL  %-58s %4ds  exit %d, log %s\n' "$name" "$secs" "$rc" "$log"
            tail -n 15 "$log" | sed 's/^/        /'
        fi
    done
}

section() {
    pending+=("$1")
    results
}

# run NAME TIMEOUT LIB [VAR=value...] -- test [argument...]
# With LIB "none" a shell command takes the place of the test
run() {
    if [ "$MODE" = all_features ] && [[ $1 == *random_* ]]; then skip=$((skip + 1)); return; fi
    local name=$1 limit=$2 lib=$3
    shift 3
    local vars=("FA_TEST_LIB=$lib")
    while [ "$1" != "--" ]; do
        vars+=("$1")
        shift
    done
    shift
    [ "$lib" = none ] || set -- "${start[@]}" "$B/$1.exe" "${@:2}"
    local log="$LOG/$(printf '%s' "$name" | tr -c 'A-Za-z0-9_.=' '_').log"
    local result="$log.result"
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done
    rm -f -- "$result"
    pending+=("$result")
    (
        t0=$SECONDS
        timeout -k 10 "$limit" env "${vars[@]}" "$@" >"$log" 2>&1
        printf '%s\n' $? $((SECONDS - t0)) "$name" "$log" >"$result.part"
        mv -f -- "$result.part" "$result"
    ) &
    results
}

T=FA_FORCE_INIT=1

# A test which nobody runs finds nothing
all_cases_listed() {
    local f name missing=0
    for f in cases/*.c; do
        name=$(basename "$f" .c)
        grep -qE -- "-- $name( |\$)" run.sh && continue
        echo "cases/$name.c is not in run.sh"
        missing=1
    done
    return $missing
}
export -f all_cases_listed

suite_quick() {
    section "== test list and builds"
    run "all cases are listed" 30 none -- bash -c all_cases_listed
    run "no fused multiply-add" 120 none -- bash check_fma.sh $B/fa_release.dll $B/version.dll $B/version_relaxed.dll

    section "== test build, target process"
    run "api"                                 300 fa_test.dll $T -- api
    run "invalid_free"                        300 fa_test.dll $T -- invalid_free
    for seed in 1 2; do
        run "random_single seed $seed"            600 fa_test.dll $T -- random_single $seed 200000
    done
    run "random_threads seed 1"               600 fa_test.dll $T -- random_threads 1 3 6 40000
    run "random_threads seed 2 16 threads"    600 fa_test.dll $T -- random_threads 2 3 16 20000
    run "random_threads 64 MiB pool"          600 fa_test.dll $T FA_TEST_POOL_MB=64 -- random_threads 3 3 6 20000
    run "thread_churn"                        600 fa_test.dll $T -- thread_churn 3600
    run "size_classes default"                300 fa_test.dll $T -- size_classes \
        5=16 40=48 200=208 512=576 600=704 2120=2240 4640=4672
    run "size_classes packed"                 300 fa_test.dll $T FA_PACK_21=3 -- size_classes 464=464 592=624 616=624
    run "size_classes FA_A600=0"              300 fa_test.dll $T FA_A600=0 -- size_classes 600=608
    run "size_classes FA_ODD64=0"             300 fa_test.dll $T FA_ODD64=0 -- size_classes 600=640
    run "size_classes no rounding"            300 fa_test.dll $T FA_ALLOW_8B=1 FA_A48=1 FA_TIGHT=1 -- size_classes \
        5=8 40=64 2120=2128 4640=4640
    run "trim"                                300 fa_test.dll $T -- trim 1
    run "trim FA_TRIM=0"                      300 fa_test.dll $T FA_TRIM=0 -- trim 0
    run "sym grouping default"                300 fa_test.dll $T -- sym_grouping 1
    run "sym grouping disabled"               300 fa_test.dll $T FA_SYM=0 FA_PC_SHIFT=0 -- sym_grouping 0
    run "unwrap caller"                       300 fa_test.dll $T -- unwrap_caller
    run "decoder_patch"                       300 fa_test.dll $T -- decoder_patch
    run "detours_cb"                          300 fa_test.dll $T -- detours_cb
    run "optimization regressions"            300 fa_test.dll $T -- opts
    run "process_exit"                        60 fa_test.dll $T -- process_exit

    section "== allocator with the preset, target process"
    local P="$T FA_ALL_OPT=1"
    run "preset api"                          300 fa_test.dll $P -- api
    run "preset invalid_free"                 300 fa_test.dll $P -- invalid_free
    run "preset random_single seed 11"        600 fa_test.dll $P -- random_single 11 200000
    run "preset random_threads seed 11"       600 fa_test.dll $P -- random_threads 11 3 6 20000
    run "preset thread_churn"                 600 fa_test.dll $P -- thread_churn 3600
    run "preset process_exit"                 60 fa_test.dll $P FA_STATS=2 -- process_exit
    run "preset size_classes"                 300 fa_test.dll $P -- size_classes \
        448=448 449=464 464=464 465=576 577=624 624=624 625=704

    section "== release builds without test hooks"
    for lib in fa_release.dll version.dll version_relaxed.dll; do
        run "$lib api"                            300 $lib $T -- api
        run "$lib invalid_free"                   300 $lib $T -- invalid_free
        run "$lib random_threads seed 4"          600 $lib $T -- random_threads 4 3 6 40000
        run "$lib process_exit FA_STATS=2"        60 $lib $T FA_STATS=2 -- process_exit
    done

    section "== without FA_FORCE_INIT"
    run "preset default" 60 fa_test.dll -- factorio_preset 1
    run "preset alias off" 60 fa_test.dll FA_OPT_ALL=0 -- factorio_preset 0
    run "preset explicit overrides" 60 fa_test.dll FA_ALL_OPT=0 FA_OPT_ALL=1 FA_CB_OPT=3 FA_CB_SKIP=3 \
        FA_EN_OPT=1 FA_EN_SPARSE=1 FA_EN_WINDOW=1 FA_EOL_OPT=2 FA_RADAR_OPT=1 FA_RADAR_SCAN=4 \
        FA_AC_BLEND=2 FA_AC_NURBS=1 FA_EOL_WIN=4 FA_CHART_BATCH=1 \
        FA_EN_LAZY=3 FA_EOL_PRED=1 FA_RADAR_QUEUE=1 FA_CB_PREP=1 FA_AC_SPAWN=1 \
        FA_CRAFT_FLOW=1 FA_CRAFT_ITEMS=1 FA_CRAFT_STEP=1 FA_ORBIT_SLOTS=1 FA_HUB_COUNTS=1 \
        FA_INS_STACKS=1 FA_TL_SCHEDULE=1 FA_PACK_21=3 FA_REPACK=2 -- factorio_preset 2
    run "preset disable overrides" 60 fa_test.dll FA_ALL_OPT=1 FA_OPT_ALL=0 FA_CB_OPT=0 FA_CB_SKIP=0 \
        FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0 FA_EOL_OPT=0 FA_RADAR_OPT=0 FA_RADAR_SCAN=0 \
        FA_AC_BLEND=0 FA_AC_NURBS=0 FA_EOL_WIN=0 FA_CHART_BATCH=0 \
        FA_EN_LAZY=0 FA_EOL_PRED=0 FA_RADAR_QUEUE=0 FA_CB_PREP=0 FA_AC_SPAWN=0 \
        FA_CRAFT_FLOW=0 FA_CRAFT_ITEMS=0 FA_CRAFT_STEP=0 FA_ORBIT_SLOTS=0 FA_HUB_COUNTS=0 \
        FA_INS_STACKS=0 FA_TL_SCHEDULE=0 FA_PACK_21=0 FA_REPACK=0 -- factorio_preset 3
    run "preset relaxed on" 60 fa_test.dll FA_RELAXED=1 -- factorio_preset 4
    run "preset relaxed only" 60 fa_test.dll FA_ALL_OPT=0 FA_RELAXED=1 -- factorio_preset 5
    run "preset relaxed overrides" 60 fa_test.dll FA_RELAXED=1 FA_CB_SKIP=3 FA_EOL_SORT=0 -- factorio_preset 6
    run "preset relaxed dll default" 60 fa_test_relaxed.dll -- factorio_preset 4
    run "preset relaxed dll off" 60 fa_test_relaxed.dll FA_RELAXED=0 -- factorio_preset 1
    run "preset relaxed dll all off" 60 fa_test_relaxed.dll FA_ALL_OPT=0 -- factorio_preset 0
    run "factorio_proxy"                      60 version.dll -- factorio_proxy
    run "other_program"                       60 fa_test.dll -- other_program
}

suite_full() {
    section "== long randomized runs"
    for seed in $(seq 100 119); do
        run "random_single seed $seed 1M ops"     1800 fa_test.dll $T -- random_single $seed 1000000
    done
    for seed in $(seq 200 207); do
        run "random_threads seed $seed"           1800 fa_test.dll $T -- random_threads $seed 40 12 40000
    done
    run "thread_churn 100000"                 1800 fa_test.dll $T -- thread_churn 100000
    run "detours_cb 5000"                     1800 fa_test.dll $T -- detours_cb 5000
    for i in $(seq 1 20); do
        run "process_exit run $i"                 60 version.dll $T FA_STATS=2 -- process_exit
    done
}

MATRIX=(
    "FA_WTLS=0"
    "FA_PROMOTE=0"
    "FA_PROMOTE=2"
    "FA_GEOM_SLAB=0"
    "FA_GEOM_SLAB=1"
    "FA_FULL_RECYCLE=0"
    "FA_RECYCLE_HYST=0"
    "FA_ODD64=0 FA_COLOR=0 FA_ALIGN64=0"
    "FA_ODD64=2 FA_ALIGN64=2"
    "FA_ALLOW_8B=1"
    "FA_A48=1 FA_A600=0 FA_TIGHT=1"
    "FA_COLOR_KB=0 FA_EVEN_COLOR=0"
    "FA_COLOR_KB=60 FA_EVEN_COLOR=0"
    "FA_SLACK_COLOR=0"
    "FA_SYM=0"
    "FA_SYM=0 FA_PC_SHIFT=0"
    "FA_SYM=0 FA_PC_SHIFT=16"
    "FA_PACK_21=1"
    "FA_PACK_21=2"
    "FA_PACK_21=3 FA_PROMOTE=2"
    "FA_UNWRAP=0"
    "FA_STATS=1"
    "FA_NEXT_FIT=0"
    "FA_LAZY=0"
    "FA_TRIM=0"
    "FA_WTLS=0 FA_PROMOTE=0 FA_GEOM_SLAB=0 FA_COLOR=0 FA_ODD64=0 FA_ALIGN64=0 FA_A600=0 FA_TIGHT=1"
)

suite_matrix() {
    section "== flag matrix"
    local i=0
    for flags in "${MATRIX[@]}"; do
        i=$((i + 1))
        # shellcheck disable=SC2086
        run "[$flags] api"                        300 fa_test.dll $T $flags -- api
        # shellcheck disable=SC2086
        run "[$flags] random_single"              600 fa_test.dll $T $flags -- random_single $((300 + i)) 150000
        # shellcheck disable=SC2086
        run "[$flags] random_threads"             600 fa_test.dll $T $flags -- random_threads $((400 + i)) 3 6 20000
        # shellcheck disable=SC2086
        run "[$flags] invalid_free"               300 fa_test.dll $T $flags -- invalid_free
    done
}

case "$MODE" in
    quick)  suite_quick ;;
    full)   suite_quick; suite_full ;;
    matrix) suite_matrix ;;
    all)    suite_quick; suite_full; suite_matrix ;;
    all_features) suite_quick; suite_matrix ;;
    *)      echo "unknown mode $MODE, use quick, all_features, full, matrix or all"; exit 2 ;;
esac
results all

echo
echo "passed $pass, failed $fail, skipped $skip"
for f in "${failed[@]}"; do echo "  failed: $f"; done
[ "$fail" -eq 0 ]
