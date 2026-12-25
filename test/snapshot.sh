#!/usr/bin/env bash
# Snapshots between builds: each program stopped by fuel in one build and
# finished in the other must give the result and the total fuel of a run in
# one go. The other build runs in the other loop; with emcc and node it has
# 32-bit pointers too.
set -uo pipefail
cd "$(dirname "$0")/.."
CLANG="${WASM_CC:-/opt/homebrew/opt/llvm/bin/clang}"
mkdir -p build
# From the tape to the loop in place, or with IN=place OUT=tape the other way.
IN="${IN:-tape}"; OUT="${OUT:-place}"
cc -std=c11 -O2 -DLOOP="wm_loop_$IN" source/*.c test/loop.c tools/wm-snapshot.c -lm -o build/wm-snapshot || exit 1
cc -std=c11 -O2 -DLOOP="wm_loop_$OUT" source/*.c test/loop.c tools/wm-snapshot.c -lm -o build/wm-snapshot-other || exit 1
other=(build/wm-snapshot-other)
if command -v emcc >/dev/null && command -v node >/dev/null; then
    emcc -std=c11 -O2 -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -DLOOP="wm_loop_$OUT" source/*.c test/loop.c tools/wm-snapshot.c \
        -o build/wm-snapshot32.js 2>/dev/null && other=(node build/wm-snapshot32.js)
fi
"$CLANG" --target=wasm32 -nostdlib -O2 -Wl,--no-entry -o build/sort.wasm test/sort.c || exit 1
fail=0
check() # program function argument fuel
{
    local saved loaded total after expected
    saved="$(build/wm-snapshot save "$1" "$2" "$3" "$4" build/snapshot.bin)"
    loaded="$("${other[@]}" load "$1" "$2" build/snapshot.bin)"
    expected="$(sed -n 's/.*going on here: result \([0-9]*\), \([0-9]*\) instructions.*/\1 \2/p' <<<"$saved")"
    after="$(sed -n 's/.*went on: result \([0-9]*\), \([0-9]*\) instructions.*/\1 \2/p' <<<"$loaded")"
    total="${after%% *} $(( ${after##* } + $4 ))"
    if [ -n "$after" ] && [ "$total" = "$expected" ]; then
        echo "ok   $1 $2($3) stopped at $4: result and fuel ($expected) match"
    else
        echo "FAIL $1 $2($3) stopped at $4: expected '$expected', got '$total'"
        fail=1
    fi
}
check test/fuel.wasm fib 25 777777
check build/sort.wasm run 20 1234567
# Between the two forms of the loop.
cc -std=c11 -O2 -DWM_UNROLL=0 -DLOOP="wm_loop_$OUT" source/*.c test/loop.c tools/wm-snapshot.c -lm -o build/wm-snapshot-small || exit 1
other=(build/wm-snapshot-small)
check test/fuel.wasm fib 25 333333
check build/sort.wasm run 20 4567890
# Between a memory in one block and a paged one.
cc -std=c11 -O2 -DWM_MEMORY_ALWAYS_PAGED=1 -DLOOP="wm_loop_$OUT" source/*.c test/loop.c tools/wm-snapshot.c -lm -o build/wm-snapshot-paged || exit 1
other=(build/wm-snapshot-paged)
check test/fuel.wasm fib 25 555555
check build/sort.wasm run 20 3456789
exit $fail
