# Testing wasm-rtos-vm

## Everything at once

```sh
tools/check.sh
```

Runs all of the below that needs no board, in about ten minutes, and must
pass after every change. It expects the official test suite converted to
JSON in `~/wasm-rtos/third-party/spec-2.0/json` (`SPEC` sets another place)
and the wasm-rtos kernel and tests next to this repository (see
[wasm-rtos tests](#wasm-rtos-tests)).

## Both loops

A test gets its loop from `test/loop.c`: the tape, or what `-DLOOP=` names
(`wm_loop_place`, or `test_mixed`, where modules take the two by turns).
`tools/loops.sh tape|place|mixed` runs the spec suite and every test in one of
the three; `test/depth.c` has how deep calls go, the same number in all; `test/slices.c` and `test/group.c` move calls between the loops,
and `fuzz.sh diff` compares them.

## Spec tests

The official WebAssembly test suite (tag `wg-2.0`), 27437 checks:

```sh
cc -std=c11 -O1 source/*.c test/loop.c tools/wm-spec.c -lm -o build/wm-spec   # -DLOOP=wm_loop_place: in place
wast2json test.wast -o json/test.json     # for every .wast of the suite
tools/spec.py build/wm-spec json/
```

`check.sh` runs them in many builds: with AddressSanitizer and UBSan, with
32-bit sizes and terse errors, with a `switch` loop, with one handler for
all forms of an operation (`-DWM_UNROLL=0`), with segments of 3 and 60
instructions, as on chips, with every memory paged, swapped with 3 frames of
RAM (`-DWM_SPEC_PAGER=3`), and with frames of 256, 1024 and 65536 bytes.

For a build without validation, run `tools/spec.py` with `--trusted`: it
skips the checks that invalid programs are refused.

## Fuel

`test/fuel.c` runs functions of `test/fuel.wat` whole and in slices of
fuel, and checks that the results and the fuel used match instruction for
instruction; also host functions that yield or set the fuel to 0, and a
trap after many resumes:

```sh
wat2wasm test/fuel.wat -o test/fuel.wasm   # only after changing the .wat
cc -std=c11 -O1 source/*.c test/loop.c test/fuel.c -lm -o build/fuel && build/fuel
```

`test/slices.c` runs functions with references, far slots, bulk memory and
host calls in slices of 1 to 100 instructions, on one runtime and moved by a
snapshot to another at each stop: the same result, and the fuel an
interpreter that counts one instruction at a time gave. `test/programs.py` makes random programs
for it.

## Memory and swapping

- `test/paged.c`: a memory that turns paged when the heap refuses a block,
  `memory.copy` across frames, untouched frames read as zeros.
- `test/swap.c`: frames to a pager's storage and back, dirty and clean,
  background reads and writes.
- `test/state.c`: a call stopped by fuel, its runtime, instance and module
  freed but its memory kept, goes on in a new instance.
- `test/block.c`: a memory with a pager in one block, sent to storage whole
  between two slices of a program, paged for a few slices, back into one
  block, and the program ends as it would have; zero frames need no copy; a
  pin or a failed write keeps the block, a pin keeps a paged memory paged;
  `memory.grow` in one block, then paged.
- `test/pool.c`: the frame pool: frames of three memories in turn and one
  still goes into one block; pins; a program's memory does not move during
  its host call and does between calls; a program goes into one block
  between two slices; a block grows in place or goes out; the whole pool
  as one block once freed.
- `test/short.c`: a call short of heap waits (`WM_STOP_MEMORY`) and goes on.
- `test/large.c`: megabytes of code, 40,000 functions, and one function whose
  jumps of every kind are further than 16 bits say, run in both loops and from
  one to the other; what is too large for one is refused by both.
- `test/nomem.c`: the heap refuses the first request, then the second, and so
  on, while every module of the tests is loaded, and while a stopped call is
  written down and read into the other loop: the answer is always
  `-WM_ENOMEM`, nothing is left behind, and with room again it is done.

## Snapshots between builds

`test/snapshot.sh` stops programs at many points by fuel in one build and
finishes them in another: one with 32-bit pointers (with emcc and node),
one with `-DWM_UNROLL=0`, one with every memory paged. The result and the
total fuel must match a run in one go.

## wasm-rtos tests

`tools/kernel-tests.sh [names...]` builds the wasm-rtos kernel on this
engine and runs its tests: `KERNEL` (default `~/wasm-rtos/wasm-rtos`) and
`TESTS_DIR` (default `~/wasm-rtos/wasm-rtos-tests/tests`) say where they
are, `LOOP=place` runs the programs in place (the tape without it),
`CFLAGS` adds compiler flags (`-DWM_MEMORY_ALWAYS_PAGED=1` pages every
memory).

## Size and speed

- `tools/avr-size.sh [mcu] [flags]`: flash and static RAM on AVR.
- `tools/wm-bench.c`: CoreMark (or another program exporting `run`) on the
  computer; arguments are the program, a fuel slice (0:
  none). Noise is a few percent: compare builds by turns.

```sh
cc -std=c11 -O3 source/*.c test/loop.c tools/wm-bench.c -lm -o build/wm-bench
build/wm-bench build/coremark.wasm 0
```

`tools/coremark.sh` builds `build/coremark-wm.wasm`: CoreMark's sources and
a bare port, fetched at pinned commits, for WebAssembly 2.0. With
`WM_BENCH_CLOCK_STEP=5000` wm-bench gives CoreMark a clock that moves 5 s a
call: a short run, the same every time, for counting.

- `tools/perf.sh base-tree`: machine instructions per WebAssembly
  instruction of that run under cachegrind, plain and as for chips, and
  the AVR test program's flash, against another tree built by the same
  compiler; fails past 2% worse. CI runs it against a pull request's base.

## Fuzzing

`tools/fuzz.sh load|run|diff|snapshot [seconds] [plain|small|paged] [tape|place]`
runs a libFuzzer target of `test/fuzz/` (decision 10); crashes land in
`build/fuzz/`. An input that found a bug goes to `test/fuzz/regress/<target>/`,
which `check.sh` runs every time.

## Checkpoints

Not everything after every change:

| When | What | Time |
|---|---|---|
| After an edit | `tools/quick.sh`: the build with warnings as errors, the spec suite in both forms of the loop, paged and swapped, calls in slices, the fuzz finds; with `SHA=1`, whether the loop's machine code changed | under a minute |
| At the end of a step | `tools/check.sh` in full, CoreMark on a Mac | about 15 min |
| Before a pull request | CoreMark on the boards (ESP32 at -O2 and -Os, Black Pill), then one pull request for the whole piece of work; CI runs everything and `perf` | about 40 min |
