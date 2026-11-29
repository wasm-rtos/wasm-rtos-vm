#!/usr/bin/env bash
# Runs the wasm-rtos tests with the kernel built on this engine.
#
#   tools/kernel-tests.sh [test names...]
#
# KERNEL (default ~/wasm-rtos/wasm-rtos) and TESTS_DIR
# (default ~/wasm-rtos/wasm-rtos-tests/tests) say where they are; CFLAGS
# adds compiler flags (-DWM_MEMORY_ALWAYS_PAGED=1 pages every memory),
# SANITIZE=1 builds with AddressSanitizer and UndefinedBehaviorSanitizer. The
# tests run in a copy, with the .wasm programs already in the repository.
set -uo pipefail
cd "$(dirname "$0")/.."
VM="$PWD"
KERNEL="${KERNEL:-$HOME/wasm-rtos/wasm-rtos}"
TESTS_DIR="${TESTS_DIR:-$HOME/wasm-rtos/wasm-rtos-tests/tests}"
CC_BIN="${CC:-cc}"
EXTRA_CFLAGS="${CFLAGS:-}"
out="$VM/build/kernel-tests${CFLAGS:+-paged}${SANITIZE:+-sanitized}"
rm -rf "$out"
mkdir -p "$out/kernel/vm" "$out/tests"
for f in "$KERNEL"/*.c "$KERNEL"/*.h; do ln -s "$f" "$out/kernel/"; done
ln -s "$KERNEL/include" "$out/kernel/include"
# The devices (the kernel's hw/ submodule, its decision 14).
ln -s "$KERNEL/hw" "$out/kernel/hw"
ln -s "$VM/source" "$out/kernel/vm/source"
cp -R "$TESTS_DIR"/. "$out/tests/"

names=("$@")
if [ "${#names[@]}" -eq 0 ]; then
    for dir in "$out"/tests/*/; do names+=("$(basename "$dir")"); done
fi
common=(-std=c11 -O1 -g ${SANITIZE:+-fsanitize=address,undefined} -w -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L
        $EXTRA_CFLAGS -I"$out/kernel" -I"$VM/source")
jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"

# The kernel, its devices and the engine built once for each set of a test's
# flags (most tests have none), every file on its own, in parallel; a test then
# builds its main.c and links. Prints the objects' directory, or fails.
objects_for() {
    local key="${*:-plain}"
    local at="$out/objects/${key//[^A-Za-z0-9_]/_}"
    if [ ! -f "$at/done" ]; then
        mkdir -p "$at"
        {
            for f in "$out"/kernel/*.c; do echo "$f $at/k_$(basename "$f" .c).o"; done
            for f in "$out"/kernel/hw/*.c; do echo "$f $at/h_$(basename "$f" .c).o"; done
            for f in "$VM"/source/wm_*.c; do echo "$f $at/v_$(basename "$f" .c).o"; done
        } >"$at/list"
        # The compiler and its flags first; xargs adds a source and its object last.
        xargs -P "$jobs" -n 2 bash -c 'a=("$@"); n=${#a[@]}; "${a[@]:0:n-2}" -c "${a[n-2]}" -o "${a[n-1]}"' \
            bash "$CC_BIN" "${common[@]}" "$@" <"$at/list" >"$at/build.txt" 2>&1 || true
        while read -r src obj; do [ -f "$obj" ] || return 1; done <"$at/list"
        : >"$at/done"
    fi
    echo "$at"
}

passed=0
failed=0
for name in "${names[@]}"; do
    dir="$out/tests/$name"
    flags=()
    case "$name" in
        proc_disabled) flags+=(-DOS_HAS_PROCESSES=0) ;;
        preempt_memory_grow) flags+=(-DOS_TASK_SLICE_FUEL=1ULL) ;;
        task_memory_usage | task_store) flags+=(-DOS_HAS_MEMORY_ACCOUNTING=1 -DWM_STORE_BYTES=1) ;;
        snapshot_portable) flags+=(-DOS_TASK_SLICE_FUEL=997ULL) ;;
    esac
    if ! objects="$(objects_for ${flags[@]+"${flags[@]}"})" ||
       ! "$CC_BIN" "${common[@]}" ${flags[@]+"${flags[@]}"} "$dir/main.c" "$objects"/*.o -lm -o "$dir/runner" >"$dir/build.txt" 2>&1; then
        echo "FAIL $name (does not build: $(cat "$dir/build.txt" "$objects/build.txt" 2>/dev/null | grep -m1 -E 'error'))"
        failed=$((failed + 1))
        continue
    fi
    if (cd "$dir" && timeout 120 ./runner >"$dir/out.txt" 2>&1); then
        echo "ok   $name ($(grep -c '^PASS' "$dir/out.txt") checks)"
        passed=$((passed + 1))
    else
        echo "FAIL $name: $(grep -m2 '^FAIL' "$dir/out.txt" | tr '\n' ' ')"
        failed=$((failed + 1))
    fi
done
echo "total: $passed passed, $failed failed"
[ "$failed" -eq 0 ]
