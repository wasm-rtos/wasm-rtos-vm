#!/usr/bin/env bash
# Builds and runs a fuzz target of test/fuzz/ with libFuzzer.
#   tools/fuzz.sh target [seconds] [build] [loop]     build: plain (default), small (the loop's small form), paged
#   loop: tape (default) or place; diff runs both
# The corpus starts from the spec suite's modules ($SPEC) and test/*.wasm and
# grows in build/fuzz/corpus-<target>; crashes land in build/fuzz/.
set -euo pipefail
cd "$(dirname "$0")/.."
target="${1:?usage: tools/fuzz.sh load|run|diff|snapshot [seconds] [plain|small|paged] [tape|place]}"
seconds="${2:-60}"
build="${3:-plain}"
loop="${4:-tape}"
SPEC="${SPEC:-$HOME/wasm-rtos/third-party/spec-2.0/json}"
if [ -z "${FUZZ_CC:-}" ]; then
    if [ -x /opt/homebrew/opt/llvm/bin/clang ]; then FUZZ_CC=/opt/homebrew/opt/llvm/bin/clang; else FUZZ_CC=clang; fi
fi
case "$build" in
    plain) flags="" ;;
    small) flags="-DWM_UNROLL=0" ;;
    paged) flags="-DWM_MEMORY_ALWAYS_PAGED=1 -DWM_FRAME_SIZE=256" ;;
    *) echo "unknown build $build"; exit 2 ;;
esac
sanitizers="fuzzer,address,undefined"
out=build/fuzz
mkdir -p "$out/corpus-$target-$loop"
if [ "$target" = snapshot ]; then
    xxd -i test/fuzz/snapshot.wasm > "$out/snapshot_wasm.h"
fi
# shellcheck disable=SC2086
"$FUZZ_CC" -std=c11 -O1 -g -fsanitize="$sanitizers" -fno-sanitize-recover=all -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION \
    -I"$out" $flags \
    -DLOOP="wm_loop_$loop" source/*.c test/loop.c "test/fuzz/fuzz_$target.c" -lm -o "$out/fuzz_$target-$build-$loop"
max_len=65536
if [ "$target" != snapshot ]; then
    seeds=(test)
    [ -d "$SPEC" ] && seeds+=("$SPEC")
else
    # Real snapshots of the program to start from; a memory of 64 KiB is in each.
    mkdir -p "$out/seeds-snapshot-$loop"
    FUZZ_SEEDS="$out/seeds-snapshot-$loop" "$out/fuzz_$target-$build-$loop" -runs=0 "$out/seeds-snapshot-$loop" >/dev/null 2>&1
    seeds=("$out/seeds-snapshot-$loop")
    max_len=200000
fi
"$out/fuzz_$target-$build-$loop" -max_total_time="$seconds" -timeout=10 -rss_limit_mb=2048 -max_len="$max_len" \
    -artifact_prefix="$out/crash-$target-$build-$loop-" "$out/corpus-$target-$loop" "${seeds[@]}" 2>&1 | tail -20
