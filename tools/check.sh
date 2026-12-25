#!/usr/bin/env bash
# Everything that must pass after a change: the static analyzer, the spec
# suite (also with 32-bit sizes and terse errors), the fuel test and the
# wasm-rtos tests on the engine.
#
# Each check is a job of its own, in a build directory of its own ($B); as
# many run at once as there are processors (JOBS), and their lines are
# printed in this file's order as they finish.
set -uo pipefail
cd "$(dirname "$0")/.."
# The spec suite's JSON, with extended-const-{global,data,elem}.json beside it (decision 32; as CI makes them).
export SPEC="${SPEC:-$HOME/wasm-rtos/third-party/spec-2.0/json}"
# Undefined behavior stops a sanitized build's run, so it fails its check.
export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"
# A directory of this run's own: jobs left over from a run that was stopped write where nothing is any more.
jobs="build/jobs/$$"
rm -rf build/jobs
mkdir -p "$jobs"
mkfifo "$jobs/slots"
exec 3<>"$jobs/slots"
for ((i = 0; i < JOBS; ++i)); do echo >&3; done
count=0

# A job: its script from stdin, run in $jobs/NNN with fail=0 at its
# start; it fails when it exits non-zero or sets fail=1.
job() {
    count=$((count + 1))
    local dir
    dir="$jobs/$(printf %03d "$count")"
    mkdir -p "$dir"
    { echo 'fail=0'; cat; echo 'exit $fail'; } >"$dir/job.sh"
    read -r -u 3
    { B="$dir" bash -uo pipefail "$dir/job.sh" >"$dir/out" 2>&1; echo $? >"$dir/rc"; echo >&3; } &
}

job <<'EOF'
cc -std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -DWM_CHECKS=1 source/*.c test/loop.c tools/wm-spec.c -lm -o $B/wm-spec || exit 1
out="$(python3 tools/spec.py $B/wm-spec "$SPEC")" || fail=1
echo "spec:          $(tail -1 <<<"$out")"
[ $fail = 0 ] || grep -E '^(FAIL|     )' <<<"$out"
EOF
job <<'EOF'
# Standard C alone: no builtin, attribute or computed goto, as a compiler without them builds the engine.
std="-std=c11 -pedantic-errors -DWM_COMPUTED_GOTO=0 -DWM_HAS_BUILTIN(name)=0 -DWM_HAS_ATTRIBUTE(name)=0"
cc $std -O1 -g -fsanitize=address,undefined -DWM_CHECKS=1 source/*.c test/loop.c tools/wm-spec.c -lm -o $B/wm-spec-std || exit 1
python3 tools/spec.py $B/wm-spec-std "$SPEC" >/dev/null && echo "spec (standard C): ok" || { echo "spec (standard C): FAIL"; fail=1; }
cc $std -O1 -g -fsanitize=address,undefined source/*.c test/loop.c test/heap.c -lm -o $B/heap-std || exit 1
$B/heap-std >/dev/null && echo "heap (standard C): ok" || { echo "heap (standard C): FAIL"; fail=1; }
EOF
job <<'EOF'
out="$(tools/analyze.sh)" && echo "analyzer:      ok" || { echo "analyzer:      FAIL"; echo "$out"; fail=1; }
EOF
job <<'EOF'
# A host that does not add paging (decision 30): memories in one block.
cc -std=c11 -O1 -g -fsanitize=address -DWM_CHECKS=1 -DWM_SPEC_BARE=1 source/*.c test/loop.c tools/wm-spec.c -lm -o $B/wm-spec-bare || exit 1
python3 tools/spec.py $B/wm-spec-bare "$SPEC" >/dev/null && echo "spec (no paging): ok" || { echo "spec (no paging): FAIL"; fail=1; }
EOF
job <<'EOF'
cc -std=c11 -O1 -g -fsanitize=address -DWM_CHECKS=1 -DWM_SPEC_PAGER=3 source/*.c test/loop.c tools/wm-spec.c -lm -o $B/wm-spec-fast-swap || exit 1
python3 tools/spec.py $B/wm-spec-fast-swap "$SPEC" >/dev/null 2>&1 && echo "spec (swapped): ok" || { echo "spec (swapped): FAIL"; fail=1; }
EOF
job <<'EOF'
# The engine's heap (decision 20).
cc -std=c11 -O1 -g -Wall -Wextra -fsanitize=address,undefined source/*.c test/loop.c test/heap.c -lm -o $B/heap || exit 1
$B/heap >/dev/null && echo "heap:          ok" || { echo "heap:          FAIL"; $B/heap | grep FAIL; fail=1; }
EOF
job <<'EOF'
# Calls stopped anywhere, on one runtime and moved to another at each stop by a snapshot (test/slices.c).
for mode in "" "-DWM_UNROLL=0" "-DWM_MEMORY_ALWAYS_PAGED=1" "-DWM_COMPUTED_GOTO=0 -DWM_STACK_START=0" "-DWM_SEGMENT=5"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined -DWM_CHECKS=1 $mode source/*.c test/loop.c test/slices.c -lm -o $B/slices || exit 1
    $B/slices >/dev/null && echo "slices:        ok $mode" || { echo "slices:        FAIL $mode"; $B/slices | grep FAIL; fail=1; }
done
python3 test/programs.py $B/programs 1000 >/dev/null
find $B/programs -name '*.wasm' -print0 | xargs -0 $B/slices >/dev/null && echo "slices:        ok (1000 random programs)" || { echo "slices:        FAIL (random programs)"; fail=1; }
EOF
job <<'EOF'
for mode in "" -DWM_UNROLL=0; do
    cc -std=c11 -O1 -g -fsanitize=address $mode source/*.c test/loop.c test/refs.c -lm -o $B/refs || exit 1
    $B/refs >/dev/null && echo "snapshot refs and checks: ok $mode" || { echo "snapshot refs and checks: FAIL $mode"; $B/refs | grep FAIL; fail=1; }
done
cc -std=c11 -O1 -g -fsanitize=address,undefined source/*.c test/loop.c test/host_objects.c -lm -o $B/host_objects || exit 1
$B/host_objects >/dev/null && echo "host globals and tables: ok" || { echo "host globals and tables: FAIL"; $B/host_objects | grep FAIL; fail=1; }
# Profiling (decision 34): counted host functions, the frames of a suspended call.
for flags in "" "-DWM_UNROLL=0"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined $flags source/*.c test/loop.c test/profile.c -lm -o $B/profile || exit 1
    $B/profile >/dev/null && echo "profiling: ok $flags" || { echo "profiling: FAIL $flags"; $B/profile | grep FAIL; fail=1; }
done
# Parts (decision 35): lists attached in order and undone on an error, host import tables a module links by.
for flags in "" "-DWM_UNROLL=0" "-DWM_HAS_VALIDATION=0 -DWM_HAS_I64=0 -DWM_HAS_REF_TYPES=0"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined $flags source/*.c test/loop.c test/parts.c -lm -o $B/parts || exit 1
    $B/parts >/dev/null && echo "parts: ok $flags" || { echo "parts: FAIL $flags"; $B/parts | grep FAIL; fail=1; }
done
# Objects (decision 68): one kind native and of a .wasm module's exports, the same client, refusals.
for flags in "" "-DWM_UNROLL=0" "-DWM_STORE_BYTES=1"; do
    cc -std=c11 -O1 -g -Wall -Wextra -fsanitize=address,undefined $flags source/*.c test/loop.c test/objects.c -lm -o $B/objects || exit 1
    $B/objects >/dev/null && echo "objects: ok $flags" || { echo "objects: FAIL $flags"; $B/objects | grep FAIL; fail=1; }
done
# Stack need (decision 41): exact for wm_runtime_new, no bound through recursion or a table the host fills.
for flags in "" "-DWM_UNROLL=0" "-DWM_HAS_VALIDATION=0"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined $flags source/*.c test/loop.c test/stack.c -lm -o $B/stack || exit 1
    $B/stack >/dev/null && echo "stack need: ok $flags" || { echo "stack need: FAIL $flags"; $B/stack | grep FAIL; fail=1; }
done
# Function objects (decision 33): one for each function of an instance, made when it is first a value.
for flags in "" "-DWM_UNROLL=0"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined $flags source/*.c test/loop.c test/funcs.c -lm -o $B/funcs || exit 1
    $B/funcs >/dev/null && echo "function objects: ok $flags" || { echo "function objects: FAIL $flags"; $B/funcs | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
# Reading and linking modules through wm.h (decision 23), in both forms of the loop and without validation.
for mode in "-fsanitize=address,undefined" "-fsanitize=address" "-fsanitize=address -DWM_UNROLL=0" "-fsanitize=address -DWM_HAS_VALIDATION=0" "-O2 -DWM_STORE_BYTES=1" "-fsanitize=address -DWM_STORE_BYTES=1 -DWM_UNROLL=0"; do
    cc -std=c11 -O1 -g -DWM_CHECKS=1 $mode source/*.c test/loop.c test/link.c -lm -o $B/link || exit 1
    $B/link >/dev/null && echo "linking modules: ok $mode" || { echo "linking modules: FAIL $mode"; $B/link | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
# Without stores (WM_HAS_STORES=0, as an Uno builds): the functions of 1.0 alone.
cc -std=c11 -O1 -g -fsanitize=address -DWM_CHECKS=1 -DWM_HAS_STORES=0 source/*.c test/loop.c tools/wm-spec.c -lm -o $B/wm-spec-nostore || exit 1
python3 tools/spec.py $B/wm-spec-nostore "$SPEC" >/dev/null && echo "spec (no stores): ok" || { echo "spec (no stores): FAIL"; fail=1; }
EOF
job <<'EOF'
# A kept memory the module imports (decision 24): a library rebuilt on a program's memory, nothing written over.
for mode in "-fsanitize=address,undefined" "-fsanitize=address -DWM_UNROLL=0" "-fsanitize=address -DWM_MEMORY_ALWAYS_PAGED=1"; do
    cc -std=c11 -O1 -g -DWM_CHECKS=1 $mode source/*.c test/loop.c test/kept.c -lm -o $B/kept || exit 1
    $B/kept >/dev/null && echo "kept imported memory: ok $mode" || { echo "kept imported memory: FAIL $mode"; $B/kept | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
# Stores (decision 25): what a process makes freed in one call, its growth asked of the host, released to its
# memory; with every byte counted too (WM_STORE_BYTES=1).
for mode in "-fsanitize=address,undefined" "-fsanitize=address -DWM_UNROLL=0" "-fsanitize=address -DWM_MEMORY_ALWAYS_PAGED=1" "-fsanitize=address -DWM_STORE_BYTES=1" "-fsanitize=address,undefined -DWM_STORE_BYTES=1 -DWM_MEMORY_ALWAYS_PAGED=1" "-O2 -DWM_STORE_BYTES=1"; do
    cc -std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter -DWM_CHECKS=1 $mode source/*.c test/loop.c test/store.c -lm -o $B/store || exit 1
    $B/store >/dev/null && echo "stores:        ok $mode" || { echo "stores:        FAIL $mode"; $B/store | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
# Engines made and freed through the public API (decision 67): two engines, one freed, the other going on.
for mode in "-fsanitize=address,undefined" "-fsanitize=address,undefined -DWM_STORE_BYTES=1" "-fsanitize=address -DWM_STORE_BYTES=1" "-fsanitize=address,undefined -DWM_STORE_BYTES=1 -DWM_UNROLL=0" "-fsanitize=address,undefined -DWM_STORE_BYTES=1 -DWM_MEMORY_ALWAYS_PAGED=1" "-O2 -DWM_STORE_BYTES=1"; do
    cc -std=c11 -O1 -g -Wall -Wextra -DWM_CHECKS=1 $mode source/*.c test/loop.c test/engines.c -lm -o $B/engines || exit 1
    $B/engines >/dev/null && echo "engines:       ok $mode" || { echo "engines:       FAIL $mode"; $B/engines | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
# Errors (decision 37): each engine keeps its own reason; nested calls, host results and a rolled back attach.
for mode in "-fsanitize=address,undefined" "-fsanitize=address,undefined -DWM_STORE_BYTES=1" "-fsanitize=address,undefined -DWM_STORE_BYTES=1 -DWM_UNROLL=0" "-fsanitize=address,undefined -DWM_STORE_BYTES=1 -DWM_MEMORY_ALWAYS_PAGED=1" "-O2 -DWM_STORE_BYTES=1"; do
    cc -std=c11 -O1 -g -Wall -Wextra -DWM_CHECKS=1 $mode source/*.c test/loop.c test/errors.c -lm -o $B/errors || exit 1
    $B/errors >/dev/null && echo "errors:        ok $mode" || { echo "errors:        FAIL $mode"; $B/errors | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
# Snapshots of linked instances (decision 23): frames in both modules, shared memory and global, a host function in a table.
for mode in "-fsanitize=address,undefined" "-fsanitize=address" "-fsanitize=address -DWM_UNROLL=0" "-fsanitize=address -DWM_HAS_VALIDATION=0" "-fsanitize=address -DWM_MEMORY_ALWAYS_PAGED=1" "-O2 -DWM_STORE_BYTES=1 -DWM_MEMORY_ALWAYS_PAGED=1" "-fsanitize=address,undefined -DWM_STORE_BYTES=1 -DWM_UNROLL=0"; do
    cc -std=c11 -O1 -g -DWM_CHECKS=1 $mode source/*.c test/loop.c test/group.c -lm -o $B/group || exit 1
    $B/group >/dev/null && echo "linked snapshots: ok $mode" || { echo "linked snapshots: FAIL $mode"; $B/group | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
cc -std=c11 -O1 -g -fsanitize=address source/*.c test/loop.c test/pool.c -lm -o $B/pool || exit 1
$B/pool >/dev/null && echo "frame pool:    ok" || { echo "frame pool:    FAIL"; $B/pool | grep FAIL; fail=1; }
cc -std=c11 -O1 -g -fsanitize=address,undefined source/*.c test/loop.c test/unstore.c -lm -o $B/unstore || exit 1
$B/unstore >/dev/null && echo "frame unstore: ok" || { echo "frame unstore: FAIL"; $B/unstore | grep FAIL; fail=1; }
EOF
job <<'EOF'
for size in 4096 256; do
    cc -std=c11 -O1 -g -fsanitize=address -DWM_FRAME_SIZE=$size source/*.c test/loop.c test/block.c -lm -o $B/block || exit 1
    $B/block >/dev/null && echo "block memory:  ok (frames $size)" || { echo "block memory:  FAIL (frames $size)"; $B/block | grep FAIL; fail=1; }
done
EOF
job <<'EOF'
for mode in "-DWM_FRAME_SIZE=4096" "-DWM_FRAME_SIZE=256" "-DWM_UNROLL=0"; do
    cc -std=c11 -O1 -g $mode -fsanitize=address,undefined source/*.c test/loop.c test/clean.c -lm -o $B/clean || exit 1
    $B/clean >/dev/null && echo "written ahead: ok ($mode)" || { echo "written ahead: FAIL ($mode)"; $B/clean | grep FAIL; fail=1; }
done
EOF
# The spec suite in other builds, each with UBSan: label, then flags.
while IFS='|' read -r label flags; do
    job <<EOF
cc -std=c11 -O1 -g $flags -fsanitize=address,undefined source/*.c test/loop.c tools/wm-spec.c -lm -o \$B/wm-spec || exit 1
python3 tools/spec.py \$B/wm-spec "\$SPEC" >/dev/null 2>&1 && echo "spec ($label): ok" || { echo "spec ($label): FAIL"; fail=1; }
EOF
done <<'EOF'
small|-DWM_SMALL_SIZES
switch|-DWM_COMPUTED_GOTO=0
small form|-DWM_UNROLL=0
short segments|-DWM_SEGMENT=3
long segments|-DWM_SEGMENT=60
paged|-DWM_MEMORY_ALWAYS_PAGED=1
swapped, 3 frames of RAM|-DWM_SPEC_PAGER=3
EOF
job <<'EOF'
for form in 0 1; do
    cc -std=c11 -O1 -g -DWM_UNROLL=$form -fsanitize=address,undefined source/*.c test/loop.c test/fuel.c -lm -o $B/fuel || exit 1
    $B/fuel >/dev/null && echo "fuel (unroll $form): ok" || { echo "fuel (unroll $form): FAIL"; fail=1; }
done
cc -std=c11 -O1 -DWM_MEMORY_ALWAYS_PAGED=1 -fsanitize=address,undefined source/*.c test/loop.c test/fuel.c -lm -o $B/fuel || exit 1
$B/fuel >/dev/null && echo "fuel (paged):  ok" || { echo "fuel (paged):  FAIL"; fail=1; }
EOF
job <<'EOF'
for mode in "" "-DWM_MEMORY_ALWAYS_PAGED=1" "-DWM_STORE_BYTES=1"; do
    cc -std=c11 -O1 -g $mode -fsanitize=address,undefined source/*.c test/loop.c test/wasi.c -lm -o $B/wasi || exit 1
    $B/wasi >/dev/null && echo "wasi:          ok ${mode:-(one block)}" || { echo "wasi:          FAIL $mode"; fail=1; }
done
EOF
job <<'EOF'
for mode in "" "-DWM_UNROLL=0"; do
    cc -std=c11 -O1 -g $mode -fsanitize=address,undefined source/*.c test/loop.c test/paged.c -lm -o $B/paged || exit 1
    $B/paged >/dev/null && echo "paged memory:  ok $mode" || { echo "paged memory:  FAIL $mode"; fail=1; }
done
EOF
# The longest runs: a job each.
for mode in "-fsanitize=address" "-fsanitize=address,undefined"; do
    job <<EOF
cc -std=c11 -O1 -g $mode source/*.c test/loop.c test/swap.c -lm -o \$B/swap || exit 1
\$B/swap >/dev/null && echo "swapping:      ok ($mode)" || { echo "swapping:      FAIL $mode"; fail=1; }
EOF
done
# How deep calls go, the same numbers in every loop, build and size of pointer, and programs as large as a loop takes.
job <<'EOF'
for loop in wm_loop_tape wm_loop_place test_mixed; do for mode in "" "-DWM_UNROLL=0 -DWM_STACK_START=0"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined -DWM_CHECKS=1 -DLOOP=$loop $mode source/*.c test/loop.c test/depth.c -lm -o $B/depth || exit 1
    $B/depth >$B/depth.txt 2>&1 && echo "calls deep:    ok ($loop $mode)" || { echo "calls deep:    FAIL ($loop $mode)"; grep -m3 -E 'FAIL|rror' $B/depth.txt; fail=1; }
done; done
if command -v emcc >/dev/null && command -v node >/dev/null; then
    for loop in wm_loop_tape wm_loop_place; do
        emcc -std=c11 -O1 -w -DLOOP=$loop -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1mb source/*.c test/loop.c test/depth.c -o $B/depth32.js 2>/dev/null &&
            node $B/depth32.js >$B/depth.txt 2>&1 && echo "calls deep:    ok ($loop, 32 bits)" || { echo "calls deep:    FAIL ($loop, 32 bits)"; grep -m3 FAIL $B/depth.txt; fail=1; }
    done
fi
cc -std=c11 -O1 -g -fsanitize=address,undefined -DWM_CHECKS=1 source/*.c test/loop.c test/large.c -lm -o $B/large || exit 1
$B/large >$B/large.txt 2>&1 && echo "large:         ok" || { echo "large:         FAIL"; grep -m3 -E 'FAIL|rror' $B/large.txt; fail=1; }
EOF
# Loading and snapshots with the heap refusing every request in turn (test/nomem.c): told as that and as nothing else.
job <<'EOF'
for loop in tape place; do for mode in "" "-DWM_STORE_BYTES=1"; do
    cc -std=c11 -O1 -g -fsanitize=address,undefined -DWM_CHECKS=1 -DLOOP=wm_loop_$loop $mode source/*.c test/loop.c test/nomem.c -lm -o $B/nomem || exit 1
    $B/nomem >$B/nomem.txt 2>&1 && echo "no heap:       ok ($loop $mode)" || { echo "no heap:       FAIL ($loop $mode)"; grep -m3 -E 'FAIL|rror' $B/nomem.txt; fail=1; }
done; done
EOF
job <<'EOF'
# A call short of heap for a frame (decision 26): it waits where it stood and goes on as if it never stopped.
for mode in "-fsanitize=address" "-fsanitize=address -DWM_UNROLL=0" "-fsanitize=address,undefined"; do
    cc -std=c11 -O1 -g $mode source/*.c test/loop.c test/short.c -lm -o $B/short || exit 1
    $B/short >/dev/null && echo "short of heap: ok ($mode)" || { echo "short of heap: FAIL $mode"; fail=1; }
done
EOF
for mode in "-fsanitize=address" "-fsanitize=address,undefined" "-fsanitize=address -DWM_MEMORY_ALWAYS_PAGED=1"; do
    job <<EOF
cc -std=c11 -O1 -g $mode source/*.c test/loop.c test/state.c -lm -o \$B/state || exit 1
\$B/state >/dev/null && echo "state snapshot: ok ($mode)" || { echo "state snapshot: FAIL $mode"; fail=1; }
EOF
done
# Other frame sizes: the spec suite swapped through 3 frames, and the paging tests.
for size in 256 1024 65536; do
    job <<EOF
size=$size
cc -std=c11 -O1 -g -fsanitize=address -DWM_FRAME_SIZE=\$size -DWM_SPEC_PAGER=3 source/*.c test/loop.c tools/wm-spec.c -lm -o \$B/wm-spec-frames || exit 1
python3 tools/spec.py \$B/wm-spec-frames "\$SPEC" >/dev/null 2>&1 || { echo "frames \$size: FAIL spec swapped"; exit 1; }
for t in paged swap state; do
    cc -std=c11 -O1 -g -fsanitize=address -DWM_FRAME_SIZE=\$size source/*.c test/loop.c test/\$t.c -lm -o \$B/frames-\$t || exit 1
    \$B/frames-\$t >/dev/null || { echo "frames \$size: FAIL \$t"; fail=1; }
done
[ \$fail = 0 ] && echo "frames \$size:  ok (spec swapped, paged, swap, state)"
EOF
done
# The inputs that once made a fuzz target find a bug (test/fuzz/regress/), each through its target.
for t in load run diff snapshot; do
    ls test/fuzz/regress/$t/* >/dev/null 2>&1 || continue
    job <<EOF
xxd -i test/fuzz/snapshot.wasm > \$B/snapshot_wasm.h
cc -std=c11 -O1 -g -fsanitize=address,undefined -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION -I\$B source/*.c test/loop.c test/fuzz/fuzz_$t.c test/fuzz/replay.c -lm \\
    -o \$B/replay-$t || exit 1
\$B/replay-$t test/fuzz/regress/$t/* 2>/dev/null && echo "fuzz finds ($t): ok" || { echo "fuzz finds ($t): FAIL"; fail=1; }
EOF
done
# The Uno's budget: the loop in place, the AVR set without validation, i64, reference types and snapshots, with the size test's host, fits 30 KiB, leaving the bootloader and a host program room.
if [ -x "${AVR_BIN:-$HOME/.platformio/packages/toolchain-atmelavr/bin}/avr-gcc" ]; then
    job <<'EOF'
tiny=$(tools/avr-size.sh atmega328p -DWM_HAS_VALIDATION=0 -DWM_HAS_I64=0 -DWM_HAS_REF_TYPES=0 | awk '{print $2}')
[ "$tiny" -le 30720 ] && echo "Uno budget:    ok ($tiny of 30720 bytes)" || { echo "Uno budget:    FAIL ($tiny > 30720 bytes)"; fail=1; }
EOF
fi
# The spec suite and the engine's tests in the loop in place, and with modules in both loops by turns (the jobs above run the tape).
for loop in place mixed; do
    job <<EOF
out="\$(tools/loops.sh $loop)"
case "\$out" in *" 0 failed"*) ;; *) fail=1;; esac
[ \$(wc -l <<<"\$out") = 2 ] || fail=1
[ \$fail = 0 ] && echo "loop $loop:   ok (spec, tests)" || { echo "loop $loop:   FAIL"; echo "\$out"; }
EOF
done
job <<'EOF'
test/snapshot.sh >/dev/null && IN=place OUT=tape test/snapshot.sh >/dev/null && echo "snapshots:     ok (between builds and loops)" || { echo "snapshots:     FAIL"; fail=1; }
EOF
# The kernel's tests in each loop: as they are, every memory paged, and sanitized.
for loop in tape place; do
    job <<EOF
out="\$(LOOP=$loop tools/kernel-tests.sh)" || fail=1
echo "kernel tests ($loop):  \$(tail -1 <<<"\$out")"
grep '^FAIL' <<<"\$out"
EOF
    job <<EOF
out="\$(LOOP=$loop CFLAGS=-DWM_MEMORY_ALWAYS_PAGED=1 tools/kernel-tests.sh)" || fail=1
echo "kernel tests ($loop, paged): \$(tail -1 <<<"\$out")"
grep '^FAIL' <<<"\$out"
EOF
    job <<EOF
# All but instance_fail, which reads the heap of the system allocator: ASan replaces it.
sanitized=()
for dir in "\${TESTS_DIR:-\$HOME/wasm-rtos/wasm-rtos-tests/tests}"/*/; do
    name="\$(basename "\$dir")"
    [ "\$name" = instance_fail ] || sanitized+=("\$name")
done
out="\$(LOOP=$loop SANITIZE=1 tools/kernel-tests.sh "\${sanitized[@]}")" || fail=1
echo "kernel tests ($loop, ASan+UBSan): \$(tail -1 <<<"\$out")"
grep '^FAIL' <<<"\$out"
EOF
done

# The lines of every job in order, each as soon as it and those before it are done.
fail=0
for ((i = 1; i <= count; ++i)); do
    dir="$jobs/$(printf %03d "$i")"
    while [ ! -f "$dir/rc" ]; do sleep 0.2; done
    cat "$dir/out"
    [ "$(cat "$dir/rc")" = 0 ] || fail=1
done
wait
exec 3>&-
exit $fail
