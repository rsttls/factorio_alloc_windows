#!/usr/bin/env bash
# Fails when a library fuses a multiplication and an addition. The game rounds after
# both, and the compiler decides per build and CPU, so results would depend on the build
set -u
[ $# -gt 0 ] || { echo "usage $0 DLL..."; exit 2; }
for objdump in x86_64-w64-mingw32-objdump objdump llvm-objdump none; do
    command -v "$objdump" >/dev/null && break
done
[ "$objdump" != none ] || { echo "no objdump found, nothing checked"; exit 0; }
status=0
for lib in "$@"; do
    # MSVC does not fuse without /arch:AVX2, but links log10 of its runtime, which does
    "$objdump" -t "$lib" | grep '^\[' >/dev/null || { echo "$lib has no symbols, built with MSVC, not checked"; continue; }
    dump=$("$objdump" -d --no-show-raw-insn "$lib") || { echo "$lib could not be disassembled"; status=1; continue; }
    grep -q 'vmul[ps]d' <<<"$dump" || { echo "$lib has no AVX multiplication, nothing to check"; continue; }
    bad=$(awk '/^[0-9a-f]+ </ { cur = $2 } /[ \t]vfn?m(add|sub)/ { n[cur]++ } END { for (f in n) printf " %s%d", f, n[f] }' <<<"$dump")
    if [ -n "$bad" ]; then echo "$lib uses FMA in$bad"; status=1; else echo "$lib ok"; fi
done
exit $status
