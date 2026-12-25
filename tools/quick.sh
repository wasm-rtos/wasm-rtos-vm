#!/usr/bin/env bash
# The check after an edit, in under a minute (docs/testing.md,
# Checkpoints): the engine built with warnings as errors, the spec suite
# in both forms of the loop, paged and swapped, calls in slices, the inputs
# the fuzzers once found bugs with.
# With SHA=1 also whether the loops' machine code differs from the last
# commit's (Mac -O2, and Xtensa -O2 where its GCC is installed): a change
# for readability must not change it (decision 13).
set -uo pipefail
cd "$(dirname "$0")/.."
SPEC="${SPEC:-$HOME/wasm-rtos/third-party/spec-2.0/json}"
XTENSA="${XTENSA:-$HOME/.platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32-elf}"
mkdir -p build
fail=0
python3 tools/check-api.py || fail=1
cc -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -Wcast-qual -Werror source/*.c test/loop.c tools/wm-spec.c -lm \
    -o build/quick-werror && echo "build:         ok" || { echo "build:         FAIL"; exit 1; }
for mode in "" -DWM_UNROLL=0 -DWM_MEMORY_ALWAYS_PAGED=1 -DWM_SPEC_PAGER=3; do
    cc -std=c11 -O1 -g -fsanitize=address -DWM_CHECKS=1 $mode source/*.c test/loop.c tools/wm-spec.c -lm -o build/quick-spec || exit 1
    python3 tools/spec.py build/quick-spec "$SPEC" > /dev/null && echo "spec:          ok $mode" ||
        { echo "spec:          FAIL $mode"; fail=1; }
done
cc -std=c11 -O1 -g -fsanitize=address source/*.c test/loop.c test/heap.c -lm -o build/quick-heap || exit 1
build/quick-heap >/dev/null && echo "heap:          ok" || { echo "heap:          FAIL"; fail=1; }
cc -std=c11 -O1 -g -fsanitize=address -DWM_CHECKS=1 source/*.c test/loop.c test/slices.c -lm -o build/quick-slices || exit 1
build/quick-slices >/dev/null && echo "slices:        ok" || { echo "slices:        FAIL"; fail=1; }
xxd -i test/fuzz/snapshot.wasm > build/snapshot_wasm.h
for t in load run diff snapshot; do
    ls test/fuzz/regress/$t/* > /dev/null 2>&1 || continue
    cc -std=c11 -O1 -g -fsanitize=address -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION -Ibuild source/*.c test/loop.c \
        test/fuzz/fuzz_$t.c test/fuzz/replay.c -lm -o build/quick-$t || exit 1
    build/quick-$t test/fuzz/regress/$t/* 2> /dev/null && echo "fuzz finds:    ok ($t)" ||
        { echo "fuzz finds:    FAIL ($t)"; fail=1; }
done
if [ "${SHA:-0}" = 1 ]; then
    base=build/quick-base
    rm -rf "$base" && git worktree add -q --detach "$base" HEAD
    code() { # tree compiler objdump flags...
        local tree=$1 cc=$2 dump=$3
        shift 3
        for f in wm_loop_tape wm_tape_translate wm_tape_pack wm_loop_place wm_place_check; do
            $cc -std=c11 "$@" -c "$tree/source/$f.c" -o build/quick-$f.o || { echo "no $f in $tree $RANDOM"; continue; }
            $dump -d build/quick-$f.o | tail -n +4
        done | shasum | cut -c1-12
    }
    same() { [ "$(code "$base" "$@")" = "$(code . "$@")" ] && echo "same" || echo "CHANGED"; }
    echo "machine code:  Mac -O2 $(same cc objdump -O2), small $(same cc objdump -O2 -DWM_UNROLL=0)"
    [ -x "$XTENSA-gcc" ] && echo "machine code:  Xtensa -O2 $(same "$XTENSA-gcc" "$XTENSA-objdump" -O2 -mlongcalls)"
    git worktree remove --force "$base"
fi
exit $fail
