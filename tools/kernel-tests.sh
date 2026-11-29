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
# A test's limit, for a run that hangs: far above any test's time, on a runner busy with check.sh's other jobs.
TIMEOUT="${TIMEOUT:-300}"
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

# A test's own flags.
flags_of() {
    case "$1" in
        proc_disabled) echo -DOS_HAS_PROCESSES=0 ;;
        preempt_memory_grow) echo -DOS_TASK_SLICE_FUEL=1ULL ;;
        task_memory_usage | task_store) echo -DOS_HAS_MEMORY_ACCOUNTING=1 -DWM_STORE_BYTES=1 ;;
        snapshot_portable) echo -DOS_TASK_SLICE_FUEL=997ULL ;;
    esac
}

# One test built and run; its line of the summary goes to its result file.
test_one() {
    local name="$1" dir="$out/tests/$1" objects
    local flags=($(flags_of "$1"))
    objects="$(objects_for ${flags[@]+"${flags[@]}"})"
    if ! "$CC_BIN" "${common[@]}" ${flags[@]+"${flags[@]}"} "$dir/main.c" "$objects"/*.o -lm -o "$dir/runner" >"$dir/build.txt" 2>&1; then
        echo "FAIL $name (does not build: $(grep -m1 -E 'error' "$dir/build.txt"))" >"$dir/result"
    elif (cd "$dir" && timeout "$TIMEOUT" ./runner >"$dir/out.txt" 2>&1); then
        echo "ok   $name ($(grep -c '^PASS' "$dir/out.txt") checks)" >"$dir/result"
    elif [ "$?" = 124 ]; then
        echo "FAIL $name: timed out after $TIMEOUT s ($(grep -c '^PASS' "$dir/out.txt") checks passed)" >"$dir/result"
    else
        echo "FAIL $name: $(grep -m2 '^FAIL' "$dir/out.txt" | tr '\n' ' ')" >"$dir/result"
    fi
}

# Every set of objects first (each built in parallel), then the tests, as
# many at once as there are processors; their lines in the names' order.
for name in "${names[@]}"; do
    if ! objects_for $(flags_of "$name") >/dev/null; then
        echo "FAIL the kernel or the engine does not build for $name: $(grep -m1 -E 'error' "$out"/objects/*/build.txt)"
        echo "total: 0 passed, ${#names[@]} failed"
        exit 1
    fi
done
mkfifo "$out/slots"
exec 3<>"$out/slots"
for ((i = 0; i < jobs; ++i)); do echo >&3; done
for name in "${names[@]}"; do
    read -r -u 3
    { test_one "$name"; echo >&3; } &
done
wait
exec 3>&-
passed=0
failed=0
for name in "${names[@]}"; do
    line="$(cat "$out/tests/$name/result" 2>/dev/null || echo "FAIL $name (no result)")"
    echo "$line"
    case "$line" in ok*) passed=$((passed + 1)) ;; *) failed=$((failed + 1)) ;; esac
done
echo "total: $passed passed, $failed failed"
[ "$failed" -eq 0 ]
