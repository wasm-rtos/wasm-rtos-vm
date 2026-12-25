# Experiments

What was tried on the engine and how it came out, kept or not, so nobody
measures it again without knowing. [decisions.md](decisions.md) says what
the engine is; this file also says what it is not, and why.

A change stays only if it loses on none of the machines: a Mac, an ESP32
(Xtensa), a Black Pill (STM32F411, Cortex-M4), and an Uno for size.
CoreMark is the benchmark unless an entry says otherwise; on a Mac it runs
in slices of fuel, as an operating system runs it. Changes are against
the build before the experiment; ±0 is within noise.

## Summary

| Experiment | Result | ESP32 | Mac | Black Pill |
|---|---|---:|---:|---:|
| **Dispatch** | | | | |
| [Handlers the loop does not need](#handlers-the-loop-does-not-need) | rejected | | −24% | |
| [Fused instruction runs](#fused-instruction-runs) | microcontrollers only | gain | loss | gain |
| [Runs of block, loop, end, nop in one step](#runs-of-block-loop-end-and-nop-in-one-step) | microcontrollers only | gain | −12% | |
| [No records for block and end](#no-records-for-block-and-end) | rejected on paper | | | |
| [Aligning handlers](#aligning-handlers) | rejected | crash / +323 B | | |
| [The two loops as separate .c files](#the-two-loops-as-separate-c-files) | rejected | 2 copies | no inlining | |
| [Both loops generated from one description](#both-loops-generated-from-one-description) | rejected on paper | | | |
| [Fused records chosen by the profile](#fused-records-chosen-by-the-profile) | kept | +2.9% | +4.3% | +3.8% |
| [Forms: operands in the records before an instruction](#forms-operands-in-the-records-before-an-instruction) | kept, 18 of 63 | +3.7% | +2.0% chips | +8.8% |
| [Moves fused with what takes them next](#moves-fused-with-what-takes-them-next) | kept, 11 records | +7.7% | +7.5% chips | +11.0% |
| [A register loop, as a prototype](#a-register-loop-as-a-prototype) | kept, as decision 16 | +17.3% (-Os +35.8%) | +16.2% | +12.4% |
| [Fuel by segment: a record of its own, or in the branches](#fuel-by-segment-a-record-of-its-own-or-in-the-branches) | kept in the branches | +13.6% | −2.6% | |
| [The loop in place finding its place by walking the function](#the-loop-in-place-finding-its-place-by-walking-the-function) | rejected | | −12% in slices | |
| [A segment's offset and top in its record](#a-segments-offset-and-top-in-its-record) | moved to the tail | queue 66 → 50 ms | | |
| [The translator's memory by the byte](#the-translators-memory-by-the-byte) | rejected | | peak 34.8 → 19.1 KB | |
| [Shorter records for branches, constants and other accesses](#shorter-records-for-branches-constants-and-other-accesses) | kept | +2.5% | ±0 | |
| [Records of their own for 64-bit instructions](#records-of-their-own-for-64-bit-instructions) | rejected by the profile | | | |
| [A function in place by itself](#a-function-in-place-by-itself) | kept, as decision 21 | −0.7% bare | ±0 | CoreMark still short |
| [A tape of segments](#a-tape-of-segments) | became the engine ([72](decisions.md#72-one-loop-a-tape-of-segments)); the tape made as it runs rejected | | | CoreMark −8%, slices ×1.4 to ×6.8 |
| [Groups of instructions rewritten in the module](#groups-of-instructions-rewritten-in-the-module) | rejected | | | emulated, ×0.54 of the tape |
| [Register speed from plain WebAssembly](#register-speed-from-plain-webassembly) | rejected | | | +1% |
| [The tape in pieces, made as needed](#the-tape-in-pieces-made-as-needed) | rejected | | | ×0.31 with 8 KB |
| [An optimizer that is WebAssembly itself](#an-optimizer-that-is-webassembly-itself) | rejected | | | |
| [The tape in bytes, over the module](#the-tape-in-bytes-over-the-module) | kept, as decision 73 | +27% | | emulated, +30% |
| **Stack and registers** | | | | |
| [The top of the stack in a register](#the-top-of-the-stack-in-a-register) | kept | −0.5% | +7.6% | |
| [`misc` taking the stack pointer's address](#misc-taking-the-stack-pointers-address) | fixed | +6.6% | ±0 | |
| [`bytes` and `fuel_on` out of the loop's state](#bytes-and-fuel_on-out-of-the-loops-state) | rejected | code +44% | | |
| [Not reloading the instance after a call](#not-reloading-the-instance-after-a-call) | rejected on paper | | | |
| [Sign extension: shifts or a switch](#sign-extension-shifts-or-a-switch) | switch stays | +0.9% | −2.4% | |
| **Calls inside the loop** | | | | |
| [A call from a handler](#a-call-from-a-handler) | rejected | −15% | | |
| **Memory and paging** | | | | |
| [A window of memory in registers](#a-window-of-memory-in-registers) | rejected | −7.7% | −1% | +2.4% |
| [The paged path: an addend and fused loads](#the-paged-path-an-addend-and-fused-loads) | kept | paged +6.1% | paged +4.6% | |
| [The TLB and its space in the loop's state](#the-tlb-and-its-space-in-the-loops-state) | rejected | block −0.7% | | |
| [A TLB of 16 entries, not 64](#a-tlb-of-16-entries-not-64) | kept | | ±0 | |
| [Every memory paged once there is a pager](#every-memory-paged-once-there-is-a-pager) | replaced | | −10% | |
| [A block gathered from the heap](#a-block-gathered-from-the-heap) | replaced by a pool | no block | | |
| [A process in one block, or its objects in regions of its own](#a-process-in-one-block-or-its-objects-in-regions-of-its-own) | rejected: paging does it | | churn ×4.5 with paging | |
| [Dirty frames](#dirty-frames) | kept | SD writes −38% | | |
| [A module's imports and exports read in place](#a-modules-imports-and-exports-read-in-place) | rejected | | ±0 | module −2%, flash +88 B |
| **Records and code** | | | | |
| [Records in 32-bit cells](#records-in-32-bit-cells) | kept, a trade | −6% | −11% | −8%, in the OS ×2.06 |
| [All records at load, or none](#all-records-at-load-or-none) | replaced by a cache | 12 → 18 programs | | 6 → 9 programs |
| [A compact loop on the ESP32](#a-compact-loop-on-the-esp32) | kept | queue 89 → 53 ms | | |
| [Records read from flash](#records-read-from-flash) | kept, as decision 15 | −3.1% | | −5.7% |
| [Functions without room sent back to be copied in](#functions-without-room-sent-back-to-be-copied-in) | rejected | −0.9% | | |
| **Checks** | | | | |
| [Writing the fuel back at every trap](#writing-the-fuel-back-at-every-trap) | rejected on paper | | | |
| [Trusting snapshots, with a CRC only](#trusting-snapshots-with-a-crc-only) | rejected | | | |
| [Checking snapshots against the code](#checking-snapshots-against-the-code) | kept | +2.9 KB flash | | +2.0 KB flash |
| **Building** | | | | |
| [ESP32 Arduino's default flags](#esp32-arduinos-default-flags) | flags set | about +20% | | |
| [No `WM_PREDECODE`: the register loop by `wm_fast` alone](#no-wm_predecode-the-register-loop-by-wm_fast-alone) | rejected | | | +1968 B flash |
| [One exit for an instance's failures](#one-exit-for-an-instances-failures) | rejected | | | Uno +40 B flash |
| [Building the Uno set with size flags](#building-the-uno-set-with-size-flags) | rejected: gains by code | | | Uno −15% |
| [Cold code as WebAssembly bytecode](#cold-code-as-webassembly-bytecode) | rejected on paper | | | Uno ×0.91 |
| [Every part on an Uno](#every-part-on-an-uno) | does not fit | | | 60 868 B of 30 720 |
| [Macros as `static inline` functions](#macros-as-static-inline-functions) | some kept as macros | | | |

## Dispatch

### Handlers the loop does not need

**Rejected** · 2026-11-09

**Tried.** More handlers in the fast loop than a build uses.

| Machine | Result |
|---|---|
| Mac | −24% with handlers that never ran |

**Why.** Branch prediction and the loop's size suffer from every handler
there is. Each handler has to earn its place; a function whose operands do
not fit the records runs in place rather than getting handlers of its own.

### Fused instruction runs

**Kept on microcontrollers only** (`WM_FUSE`) · 2026-11-09

**Tried.** The commonest pairs and runs as one handler (superinstructions):
`local.get` + `i32.const`, a compare + `br_if`, and so on.

| Machine | Result |
|---|---|
| ESP32, Black Pill | faster |
| Mac | slower: dispatch is cheap where branch prediction is good |

**Why.** Off on x86 and 64-bit ARM, on elsewhere.

### Runs of block, loop, end and nop in one step

**Kept on microcontrollers only** (`WM_NOP_RUNS`) · 2026-11-09

**Tried.** One handler skips a whole run of these and pays its fuel at
once; they are about 13% of the instructions run.

| Machine | Result |
|---|---|
| Mac | −12%: the skipped dispatches helped predict the next ones |
| Mac, second try | no gain |

### No records for block and end

**Rejected on paper** · 2026-11-15

**Tried.** Leaving `block` and `end` (9–11% of instructions) without records.

**Why.** Records would no longer follow instructions one to one; fuel and
snapshots depend on that ([decision 2](decisions.md#2-records-follow-instructions-one-to-one)).

### Aligning handlers

**Rejected** · 2026-11-12

**Found.** An ESP32 loop over memory went 6.6% slower after an unrelated
change: 34 of 76 handlers had moved across 4-byte words, and a 3-byte
first instruction across a word costs a cycle on every jump to it.

| Tried | Result |
|---|---|
| `-falign-labels` for the library | crashed with an illegal instruction |
| aligning only the loop's labels | +323 bytes; moves again with the next change |

**Why.** It fixes one build of one toolchain. Builds are compared by
CoreMark and the board checks together, not by one loop
([decision 5](decisions.md#5-no-tuning-of-code-layout-per-processor)).

### The two loops as separate .c files

**Rejected** · 2026-11-15

**Tried.** `wm_exec_fast.c` and `wm_exec_inplace.c` compiled on their own.

| Machine | Result |
|---|---|
| desktop | the shared numeric helpers no longer inline into the loops (`WM_INLINE_OPS`) |
| ESP32 | a copy of them for each loop in flash |

**Kept instead.** `.c.h` files included at the end of `wm_exec.c`, as
CPython's `ceval.c` includes its cases: one unit to the compiler, machine
code the same byte for byte.

### Both loops generated from one description

**Rejected on paper** · 2026-11-15

**Tried.** A generator writing both loops from one description of every
instruction's body, as CPython does.

**Why.** A tool in the build and generated files to keep, for about eighty
records and two stacks of different shape. A list included with the
preprocessor does the part worth doing ([decision 9](decisions.md#9-the-instructions-are-described-once)).

### Fused records chosen by the profile

**Kept** · 2026-11-16

**Tried.** The commonest pairs of plain records in CoreMark's profile
(`tools/profile.py`) as fused records made from `wm_ops.def`: a
`local.tee` and the `i32.const` after it; `local.get` and an 8- or 16-bit
load; `i32.const` and `shl` or `shr_u`. With a constant, `or`, `xor` and
`shr_s` ran too seldom (0.09% at most) and were left out.

| | Before | After |
|---|---:|---:|
| CoreMark records run, as for chips | 20.8 million | 19.5 million (−6.0%) |
| CoreMark records run, plain | 24.7 million | 23.4 million (−5.1%) |
| ESP32 CoreMark, -O2 | 15.41 | 15.86 (+2.9%) |
| ESP32 CoreMark, -Os | 13.77 | 13.88 (+0.8%) |
| Black Pill CoreMark | 7.13 | 7.40 (+3.8%) |
| Mac CoreMark, plain | 2811 | 2932 (+4.3%) |
| Mac CoreMark, as for chips | 2946 | 3019 (+2.5%) |
| ESP32 free heap | 73 556 B | 73 540 B |

**Seen.** In the kernel's test programs the new records barely run
(`tee_const` 0.03% of records, the narrow loads 0.05%): the gain is code
like CoreMark's, with `char` and `short`. Where they do not run they cost
only their place in the loop.

### Forms: operands in the records before an instruction

**Kept, 18 of 63** · 2026-11-16

**Tried.** Nine i32 instructions (add, sub, mul, and, or, xor, shl,
shr_s, shr_u) in seven shapes each, operands from locals and constants,
results into a local. Kept the 18 that run 0.1% or more of the records of
CoreMark or of the kernel's test programs. See
[decision 14](decisions.md#14-operands-in-records-as-overlays-on-them) for
the numbers.

**Left out**, as they ran under 0.1% in both: every shape of `or` and
`xor` but two, `sub` but its constant, `mul` but its constant, every
shape of `shr_s`, and most of the three-address ones (`get_get_mul_set`,
`get_const_shl_set`, …). The most used were `const_and`, `const_add`,
`get_const_add_set` (`i = i + c`), `get_const_add`, `get_add`.

### Moves fused with what takes them next

**Kept** · 2026-11-20

**Tried.** After the forms, 38% of CoreMark's records only moved values or
marked blocks. Counted among pairs whose first record is a move, fused
ones included (the profile's list showed plain pairs only, which made the
rest look spread thin): the ten commonest were 14% of all records. Eleven
records for them, each one line of `wm_ops.def` and one pattern:
`set_get_const_add`, `set_get_get`, `tee_const_shr_u`, `tee_const_xor`,
`tee_load`, `get_tee`, `get_store`, `get_br_table`, and with `WM_FUSE`
`get_set_get_br_if`, `get_const_eq_br_if`, `get_const_ne_if`.

| CoreMark | Before | After |
|---|---:|---:|
| Records run, as for chips | 18.17 million | 15.93 million (−12.4%) |
| ESP32 -O2 | 16.55 | 17.83 (+7.7%) |
| ESP32 -Os | 14.23 | 15.40 (+8.2%) |
| Black Pill | 8.07 | 8.96 (+11.0%) |
| Mac, as for chips | 3109 | 3342 (+7.5%) |
| Mac, plain | 2985 | 3188 (+6.8%) |

**Found.** The kernel's board checks on the ESP32, the guard against a loop
too large for its cache of flash: 19 of 19 pass, CoreMark in the system
15.87 → 17.51, 500 round trips through a queue 110 → 50 ms, `fib(24)` 229
→ 225 ms, 19 programs at once in both. The Uno does not change.

### A register loop, as a prototype

**Kept, as decision 16** · 2026-11-21

**Tried.** Decision 16 as a prototype (`WM_REGISTER=1`, branch
`agent/register-experiment`): records name frame slots, the stack at
slots fixed by its depth, no stack pointer or `tos` while it runs;
`local.get`, `local.set`, `local.tee` and constants taken into the
operands of the records next to them within a block; no records for
`block`, `loop`, `end` and `nop`; an i32 compare and the branch on it in
one record; everything else on the slots below the record's top, through
the helpers the loops share. The spec suite passes in full. It is an
upper bound of what such a loop gives: fuel is one a record, not one an
instruction, snapshots are not made, and memory must be in one block.

| CoreMark | The fused moves | Prototype, first | Prototype, compares with branches |
|---|---:|---:|---:|
| Mac | 3307 | 3631 | 3844 (+16.2%) |
| ESP32 -O2 | 17.83 | 19.67 | 20.91 (+17.3%) |
| ESP32 -Os | 15.40 | 19.97 | 20.92 (+35.8%) |
| Black Pill | 8.96 | 9.35 | 10.07 (+12.4%) |
| Records and side table in RAM | 16 292 B | | 15 280 B |

**Found.** Above the bar of decision 16 on every machine. With -Os the
ESP32 gains most: the register loop's handlers are short, and the
compiler builds them as well at -Os as at -O2. What an exact version
costs is in decision 16.

### Fuel by segment: a record of its own, or in the branches

**Kept in the branches** · 2026-11-21

**Tried.** The register loop charging fuel by segments instead of a test
before every record: first with a `SEG` record at each segment's start,
then with branches, calls and returns charging the segment they go to and
stepping past its `SEG`.

| CoreMark | Fuel by the record | A `SEG` record | In branches, calls, returns |
|---|---:|---:|---:|
| Mac | 3933 | 3668 (−6.7%) | 3832 (−2.6%, near noise) |
| ESP32 -O2 | 20.91 | 22.43 (+7.3%) | 23.76 (+13.6%) |

**Found.** CoreMark's segments are one or two records long: a dispatch of
its own for the fuel costs more than the test it saves where branch
prediction makes that test free. Charged by the branch that is taken
anyway, it costs nearly nothing.

### The loop in place finding its place by walking the function

**Rejected** · 2026-11-21

**Tried.** Where a segment is short of fuel, the side table position for the
loop in place counted by walking the function from its start each time.

| Mac CoreMark, slices of 10 000 (the kernel's) | CoreMark |
|---|---:|
| walking the function each time | 3176 |
| the position kept with each place (`WmTailEntry.sides`) | 3600 |

**Found.** A slice of the kernel is a few microseconds on a Mac; walking a
function at each one cost a tenth of it.

### A segment's offset and top in its record

**Moved to the tail** · 2026-11-21

**Tried.** The register loop's `SEG` holding the segment's offset in the
module and its stack top beside its fuel, three cells.

| Records | Three cells | One cell, the rest in the tail |
|---|---:|---:|
| CoreMark | 20 668 B | 17 028 B |
| the kernel's board check program | 8 424 B | 7 448 B |
| ESP32 board checks: queue of 500 round trips | 66 ms | 50 ms |

**Found.** Only a stop and the loop in place need the offset and the top;
the tail the loop in place makes has them already.

### The translator's memory by the byte

**Rejected** · 2026-11-21

**Tried.** The translator's arrays by byte of the function: stack heights,
the record of every instruction, a flag for every label; the cells grown in
a buffer of their own and copied.

| CoreMark, heap at its peak while instantiating, above what stays | |
|---|---:|
| the stack loop's predecoder | 12.2 KB |
| arrays by the byte | 34.8 KB |
| heights by the instruction, labels only, cells in place | 19.1 KB |

### The translator's state on the C stack

**Kept: in the heap** · 2026-11-22

**Found.** The register loop's translator kept its state (`RegOut`, with
256 pending values) and a copy of the pending values for finding a stop
(`before`) on the C stack: 6 400 bytes on a Cortex-M4. STM32duino leaves
the stack 1 KiB above the heap; when programs had taken the heap nearly
whole, translating one more function wrote over it and the Black Pill
hung, so hard it no longer heard the command to flash it (the system
checks: in "many programs at once", since the register loop came; an
ESP32's task stack of 8 KiB held it).

**Kept.** `RegOut` from the heap, `before` in `RegFind`, which is there
already. The C stack of the translator 6 400 → 240 bytes (Cortex-M4,
`-O2`); CI builds every file with `-Wstack-usage=1024 -Werror`. The
Black Pill's system checks then pass but CoreMark (below): 9 programs at
once as before the register loop, all memory back after them.

**Tried too.** Making a function's tail (what the loop in place needs to
go on inside a segment) drop other code and try again when the heap
refuses it, as records do. CoreMark in the system checks on a computer
with the heap capped at 100 KiB ran without it as well (892 and 844),
and a test could not reach the case: not kept.

**Open.** CoreMark in the system checks on the Black Pill: 35 KB free
after loading (memory 64 KiB, stack 8 KiB), and the run ends with
"exhaustion: out of memory" while a tail is made.

### Shorter records for branches, constants and other accesses

**Kept** · 2026-11-21

**Tried.** A branch that keeps or drops no values both ways needs neither
its slots nor its top: its distance goes into its head (a function has at
most 0x7FFF cells, so it fits 16 bits). `br` one cell, `br_if` and a
compare with its branch two, `else` one. An i64 or f64 constant one record
of three cells, not two of two; an access through the shared code two
cells when its offset fits 16 bits.

| | Before | After |
|---|---:|---:|
| CoreMark's records | 17 028 B | 15 324 B (the stack loop had 16 220) |
| the kernel's board check program | 7 448 B | 6 480 B (5 744) |
| ESP32 CoreMark, -O2, alone | 23.72 | 24.32 |
| Mac CoreMark, slices of 10 000 | 3466 | 3507 |

**Found.** The records run are the same (12.92 million for CoreMark); the
gain alone is the loop's own. In the kernel on the ESP32, without the loop
in IRAM, CoreMark moved 22.10 → 19.69 and the queue 50 → 127 ms with
nothing changed but the layout of code in flash; with `-DWM_IRAM` (now how
the board checks build) 22.64 and 37 ms. Programs at once stay 18: the
19th fails to parse its module (`exhaustion`) with 74 KB free, so the heap
is split, not short; a module that finds no room now drops predecoded
code first and tries again.

### Records of their own for 64-bit instructions

**Rejected by the profile** · 2026-11-16

**Found.** The fast loop's shared numeric and access records run 0.01%
of CoreMark's records (`i64.store` most of it): records of their own for
64-bit instructions would gain nothing there.

## Stack and registers

### The top of the stack in a register

**Kept** · 2026-11-15

**Tried.** `tos` in a register, its slot written only when the stack goes
to memory, as wasm3's `_r0` and HotSpot's interpreter do.

| Machine | Result (with `misc` returning the stack, against it alone) |
|---|---|
| ESP32 | −0.5%: GCC keeps `tos` in the C stack, too few registers |
| Mac | +7.6% |
| Mac, built as for chips | +14.7% |

**Why kept.** With the rest of [decision 8](decisions.md#8-the-fast-loop-does-what-other-interpreters-do)
the ESP32 went +28.8%.

### `misc` taking the stack pointer's address

**Fixed** · 2026-11-15

**Found.** `misc(..., &sp)` for the rare bulk instructions made the
compiler keep the loop's stack pointer in memory on Xtensa: a store on
every change of it.

| Machine | `misc` returning the stack |
|---|---|
| ESP32 | 12.03 → 12.82 (+6.6%) |
| Mac | ±0 |
| Mac, built as for chips | +1.3% |

### `bytes` and `fuel_on` out of the loop's state

**Rejected** · 2026-11-15

**Tried.** Freeing a register on Xtensa by reading these from the runtime.

| Machine | Result |
|---|---|
| ESP32 | the fuel test reads the runtime in every handler; the loop's code +44% |

### Not reloading the instance after a call

**Rejected on paper** · 2026-11-15

**Why.** A call may grow memory, so memory must be read again after a call
in any case, as in wasm3; what was left to save was a load or two, the
cost of the test for it.

### Sign extension: shifts or a switch

**The switch stays** · 2026-11-15

**Found.** Since the static analyzer's change sign extension is a
`switch` (the shifts could shift by 64 as far as the analyzer knew), and
the ESP32 gives `run_fast` other registers.

| Variant | ESP32 -O2 | ESP32 -Os | Mac | Mac, as for chips |
|---|---:|---:|---:|---:|
| shifts (before the analyzer) | 15.49 | | | |
| `switch` (now) | 15.40 | 13.77 | 2819 | 2930 |
| shifts + `WM_ASSERT(size >= 1 && size < 8)` | 15.54 | 13.78 | 2750 (−2.4%) | 2921 (−0.3%) |
| `(v ^ sign) - sign` | 15.35 | | | |

Mac figures are the mean of four runs each, the shifts slower in all
four. **Why.** No change may lose on one machine to win on another.

## Calls inside the loop

### A call from a handler

**Rejected** · 2026-11-09

**Found.** On an ESP32 any function call in a handler costs the whole
loop, even when it only runs on a TLB miss: Xtensa's windowed calls make
the compiler give the loop worse registers everywhere.

| Variant (ESP32, memory in one block) | CoreMark | Against no MMU |
|---|---:|---:|
| no MMU | 12.29 | |
| a miss handled by a call | 10.49 | −15% |
| the slow path written inside the handlers | 12.06 | −1.9% (larger code) |
| a miss as an exception that stops the loop | 12.19 | −0.8% |

**Kept.** A TLB miss and a call into a function without records stop the
loop like fuel; the instruction runs again. Nothing is called from inside
the loop.

## Memory and paging

### A window of memory in registers

**Rejected** · 2026-11-09

**Tried.** The bounds of the whole memory, or of the last page used, in
registers before the TLB.

| Machine | Whole memory | Last page |
|---|---:|---:|
| Mac | ±0 | −1% |
| Black Pill | +2.4% | |
| ESP32 | −7.7% (the TLB alone −2.4%) | |

**Why.** It loses on the ESP32: too few registers, the window goes to the
stack.

### The paged path: an addend and fused loads

**Kept** · 2026-11-16

**Tried.** A TLB entry holding an addend, as QEMU's does (the host
address is `ea + addend`, no masking on a hit), and the fused
`local.get`-and-load records going through the TLB too instead of leaving
paged memories to the plain records.

| CoreMark | main | First version | Kept |
|---|---:|---:|---:|
| ESP32 -O2, memory in one block | 16.44 | 15.95 | 16.55 |
| ESP32 -Os, memory in one block | 14.09 | | 14.23 |
| ESP32 -O2, every memory paged | 13.39 | 14.11 | 14.21 (+6.1%) |
| Mac plain, one block / paged | 3144 / 2760 | | 3138 / 2886 (+4.6%) |
| Mac as for chips, one block | 3195 | | 3160 (−1.1%) |
| Black Pill, memory in one block | 8.05 | | 8.08 |

**Found.** The first version set the address to NULL and tested it after
the lookup: a test more on every access of a memory in one block, −3% on
ESP32. Kept: the bounds check first and alone, the TLB only in its else.
The Mac as for chips loses 1.1% with the fused loads put back as they were
too, so it is the layout of the loop there; the chips themselves gain.
The x86 runner in CI counts 2.2% more machine instructions each as for
chips (11.83 to 12.09) and 3.3% fewer plain: the same layout.

### The TLB and its space in the loop's state

**Rejected** · 2026-11-16

**Tried.** The TLB pointer and the memory's space in variables of the
fast loop, set where `mem` and `mem_size` are, so an access needs neither
`rt->tlb` nor `inst->memory->space`.

| ESP32 CoreMark | Without | With |
|---|---:|---:|
| -O2, memory in one block | 16.55 | 16.33 (−1.3%) |
| -Os, memory in one block | 14.23 | 14.22 |
| -O2, every memory paged | 14.21 | 14.76 (+3.9%) |

**Why not.** Memory in one block is the common case and loses: two more
values in the loop's state on Xtensa, where its registers are few, as the
window of memory in registers before.

### A TLB of 16 entries, not 64

**Kept** · 2026-11-09

| Machine | 64 entries | 16 entries |
|---|---:|---:|
| Mac | 2408 | 2405 |

16 entries are 128 bytes.

### Every memory paged once there is a pager

**Replaced** · 2026-11-12

| Machine | Paged | One block |
|---|---:|---:|
| Mac | 2343 | 2595 (+10.7%) |

**Kept instead.** Memory in one block while the RAM budget has room
([decision 4](decisions.md#4-memory-in-one-block-while-ram-has-room)), as
an operating system keeps huge pages and splits them under pressure.

### A block gathered from the heap

**Replaced by a pool** · 2026-11-12

**Found.** On an ESP32 with a page store, after paging the heap had
163 KB free but no piece over 59 KB, so a 64 KB memory never went back
into one block.

| Tried | Result |
|---|---|
| write the frames out, free them, read them back | the whole memory written and read each time; still depends on the heap |
| frames from a pool, a block is frames in a row | the block came back in 912 ms |

See [decision 6](decisions.md#6-frames-come-from-a-pool-a-block-is-frames-in-a-row).

### Dirty frames

**Kept** · 2026-11-11

**Tried.** A frame not written since it was read is not written again.

| ESP32 with an SD card, same card state | Before | After |
|---|---:|---:|
| writes | 216 | 134 (−38%) |
| time | 6270 ms | 5854 ms (−7%) |

### A module's imports and exports read in place

**Rejected** · 2026-12-12

**Tried.** A module kept no arrays of its imports and exports: pointers to
their sections, and one reader of an entry for each (`wm_import_read`,
`wm_export_read`) used by the loader's checks, instantiating, finding an
export and the listing (`wm_module_imports`, `wm_module_exports`), which
remembered where it read to so a host listing them in order stays linear.
The loops' machine code was the same byte for byte (Mac, Cortex-M4, AVR)
once the new field went last in `WmModule`.

| | Before | After |
|---|---:|---:|
| Black Pill, tour.wasm's module (23 imports) | 30 552 B | 29 952 B (−600) |
| Black Pill, CoreMark's module | 6 088 B | 6 024 B (−64) |
| Black Pill, `blackpill-os-nano` flash | 194 832 B | 194 920 B (+88) |
| Cortex-M4 -O2, `wm_module.o` + `wm_instance.o` | 19 705 B | 19 981 B (+276) |
| Uno (AVR set) | 29 972 B | 29 902 B (−70) |
| Load and instantiate, Mac | 99–123 µs | 101–130 µs (±0) |
| Sources | | +95 lines |

**Why not.** About 24 B of RAM an import and 16 an export on 32 bits, a
few hundred bytes a program, for more code and flash: the arrays cost
little code, as `append` stays for the types, functions and side table,
while every reader and every place that reads costs its own. Reading
globals, tables and segments in place as well would save tens of bytes
(programs have a few) for more readers and a search of segments by index
in `table.init` and `memory.init`.

## Records and code

### Records in 32-bit cells

**Kept, a trade** · 2026-11-09

**Tried.** A record's first cell holds its handler as a 16-bit offset and
a 16-bit operand on every target, instead of a pointer and full operands.

| | Before | After |
|---|---:|---:|
| CoreMark's records | 30.9 KB (61.8 KB on a Mac) | 16.7 KB (−46%) |
| Mac CoreMark | 2940 | 2620 (−11%) |
| ESP32 CoreMark | 13.09 | 12.29 (−6%) |
| Black Pill CoreMark, bare | 6.30 | 5.79 (−8%) |
| Black Pill CoreMark, in the OS | 2.79 (records did not fit) | 5.74 (×2.06) |
| ESP32 programs at once | 10 | 12 |

**Why kept.** On a board the records have to fit, or the program runs in
place, two to three times slower.

### All records at load, or none

**Replaced by a code cache** · 2026-11-12

| | Before | After |
|---|---:|---:|
| RAM for code in the wasm-rtos tests | | 14–36% less |
| ESP32 programs at once | 12 | 18 |
| Black Pill programs at once | 6 | 9 |
| Mac CoreMark | 2619 | 2619 |

Only the module in place is two to three times slower. See
[decision 3](decisions.md#3-code-is-a-cache).

### A compact loop on the ESP32

**Kept** · 2026-11-08

**Found.** Code runs from flash through a 32 KB cache; a larger loop
pushed the kernel's code out of it.

| ESP32, a queue of 500 exchanges | Time |
|---|---:|
| before | 45 ms |
| larger loop | 89 ms |
| compact loop | 53 ms |

### Records read from flash

**Kept, as decision 15** · 2026-11-20

**Tried.** CoreMark's records made in RAM, written to flash, and every
function pointed at its copy there (memory-mapped: an ESP32 app partition,
the Black Pill's last sector), against the same records in RAM, on one
instance in the same run. The loop only reads records, so nothing else
changed.

| CoreMark, 16 220 B of records | RAM | Flash | RAM again |
|---|---:|---:|---:|
| ESP32 -O2 | 16.55 | 16.03 (−3.1%) | 16.55 |
| Black Pill | 8.07 | 7.61 (−5.7%) | 8.07 |

**Found.** Reading records goes through the flash cache (ESP32) or the
flash accelerator (STM32): a few percent, against a factor of two or three
for a function that runs in place. Making CoreMark's records again
(instantiating, which predecodes every function once) takes 277 µs on a
Mac.

### Functions without room sent back to be copied in

**Rejected** · 2026-11-20

**Tried.** The CLOCK hand letting go of functions that ran from the code
image because there was no RAM for them, so that their next call copies
them in if there is room by then.

| ESP32, CoreMark from the image, no RAM for records | CoreMark |
|---|---:|
| sent back by the hand | 15.88 |
| kept in the image until the host trims the cache | 16.02 |

**Found.** With RAM short, every allocation for records sends the hand
round, and it sent those functions back to stop the loop at their next
call, again and again. `wm_code_cache_trim` lets them go instead.

### Records in an area of their own, on the Black Pill

**Built, not enough alone** · 2026-11-22 (decision 18)

**Tried.** Records in chunks of the code allocator, compacted when there
are holes, with tails in a window of cells and memory before code giving
the heap whole chunk tops back.

| Black Pill, in the OS (heap 110 KB) | Result |
|---|---|
| The system's other 17 checks | pass, nothing leaked |
| CoreMark | out of memory: `resume: exhaustion` |
| Chunks refused while it ran | 281 (2.6 to 7.5 KB, with 3 to 12 KB free in pieces) |
| Register translation buffers refused | 99 (1 to 2 KB) |
| Least free heap during the run | 4 756 B |
| The area after the run | 0 B: everything given back |

**Found.** The area does what it says: it compacts, cuts and gives back,
and holds nothing once CoreMark is gone (`test/area.c` and the spec suite
with code moved at every allocation agree). What it cannot do is make the
rest of the heap whole: the program's memory, stacks and the translator's
buffers leave free bytes in pieces too small for a chunk, so the records
CoreMark needs at once do not fit in 110 KB. The spec suite (27 437
checks) and the kernel's tests (1 734) pass with it; the ESP32 and Mac
CoreMark are not measured yet.

**Next.** A function with no room runs from its bytecode in place (the
loop that already exists for it), so a call never fails for records; or
smaller tails; or records kept in the board's flash (a code store).

### The engine's heap on the Black Pill

**Kept: holes gone; not enough memory for CoreMark's records** · 2026-11-22 (decision 20)

**Tried.** The whole system's `malloc` from `wm_heap` over one static
block, code from its top.

| Black Pill, in the OS | newlib's heap | `wm_heap`, 94 KB | `wm_heap`, 104 KB |
|---|---|---|---|
| Allocations refused | 514 | 0 | 0 |
| Free after CoreMark loads | — | 11.7 KB | 26.4 KB |
| CoreMark | out of memory | 2.52, every function in place | out of memory during the run |
| Least free during the run | 4.8 KB | 11.7 KB | 3.8 KB |
| Other checks, leaks | 17/17, none | 17/17, none | 17/17, none |

**Found.** The heap does its part: no allocation is refused while memory
is free, and everything comes back to one piece. With 94 KB the module
is judged too large to predecode when it loads and runs in place whole
(2.52, correct but slow). With 104 KB it is predecoded, and during the
run a function's records find no room once the program's 64 KB memory,
its 8 KB stack and the other functions' records are in: the call fails
instead of going on. Moving to the bytecode loop is decided per module,
at load, not per function when room runs out.

**Next.** A function whose records find no room runs in place, by
itself, while the others keep theirs (a decision of its own): then a
call never fails for want of records, and CoreMark runs at whatever
speed the memory allows.

### Values the register translator keeps pending

**Kept: 128** · 2026-11-22 (decision 18 branch)

**Tried.** How many operands the translator holds before it writes them
to slots (`WM_REG_PENDING`), each 12 bytes, twice (pending and a copy),
in the heap while a function is translated. CoreMark in the system on an
ESP32 (each result the same on every run):

| Pending | Translator's buffers | CoreMark |
|---:|---:|---:|
| 256 (main before) | 6 KB | 21.55 on main, 22.27 here |
| 128 | 3 KB | **22.38** |
| 64 | 1.5 KB | 21.17 (−1.8% against main) |

**Found.** With 64, CoreMark's longer expressions are written out early
and run slower; 128 is as fast as 256 at half its memory. With the code
area this branch is 3.9% faster than main on the ESP32; the loop's
machine code is the same byte for byte, so the gain is in the records.

### The heap on the board checks' own allocations

**Kept: a boundary for code, a control sized to the heap; not kept: slabs** · 2026-11-22 (decision 20)

**Tried.** The board checks (the same as on the Black Pill and the ESP32)
run on a computer with the whole system's memory from `wm_heap`, every
allocation recorded (`test/heap-trace.txt`, 14 991 calls) and replayed by
`tools/heap-replay`. The measure that says whether a board fits: the
smallest heap the trace runs in with nothing refused (its live data peak
at 99.8 KB).

| Heap | Smallest heap that fits | Lost to headers and holes |
|---|---:|---:|
| First version | 107.0 KB | 7.2 KB |
| Code kept above a boundary, blocks of code shrinking by their bottom, control sized to the heap | **105.0 KB** | **5.2 KB (−28%)** |

**Found.**
- Ordinary blocks taken among the code were the holes; keeping them
  below the lowest block of code, and having code shrink upwards, gives
  2 KB back. The control for a 104 KB heap is 0.7 KB instead of 1.2.
- At the peak only 38 blocks are live, 17 of them small: slabs for small
  sizes would save about 136 bytes on a 32-bit board. Not built.
- "How whole the free memory stays" measured while allocations are
  refused depends on which ones are refused, so it moves between runs;
  the smallest heap that fits does not.
- The checks need a 120 KB heap on a computer for CoreMark to keep its
  records (pointers are 8 bytes there); on the Black Pill 104 KB is not
  enough. The heap loses 5% to itself: the rest is memory the system
  needs, which a heap cannot give.

## Checks

### Writing the fuel back at every trap

**Rejected on paper** · 2026-11-15

**Found.** `fuzz_diff`: after a call that trapped, the fuel left differs
between the loops. Both keep it in a register and write it back only
where the program can go on (a stop, a host call); the predecoded loop had
written it at a miss in the code cache, the loop in place had not.

**Why not.** A store on every trap path of the fast loop, for a number no
host needs: a trapped program ends. `wm.h` says it is not defined.

### Trusting snapshots, with a CRC only

**Rejected** · 2026-11-15

**Found.** `fuzz_snapshot`: a frame placed between two instructions
passed the old checks, and the loop in place read past its arrays.

**Why not.** A CRC catches a card that changed a byte, not a snapshot
made to break the engine, and moving programs between devices needs
exactly the second. See [decision 11](decisions.md#11-a-snapshot-is-checked-as-a-module-is).

### Checking snapshots against the code

**Kept** · 2026-11-15

**Tried.** Each frame's function validated again up to the frame's
position: the frames checked against what the code holds there, and the
stack's references found.

| | Before | After |
|---|---:|---:|
| ESP32 flash, loader and snapshots | 19 420 B | 22 371 B |
| Black Pill flash, the same | 18 000 B | 20 040 B |
| funcref on the stack in a fresh instance | use after free | right |

**Found on the way.** A branch lands on its block's `end`, which the code
before it may never reach: the first version refused real snapshots
stopped there (`fuzz_diff` found it in its corpus). At an `end` the stack
is the block's and its results, however it is reached.

**Kept too.** Fuzzing builds skip comparing the CRC
(`FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION`, the libFuzzer and OSS-Fuzz
custom), or mutated snapshots would never get past it.

## Building

### ESP32 Arduino's default flags

**Flags set for the engine** · 2026-11-08

**Found.** The Arduino core builds with `-fno-jump-tables` and
`-fno-builtin-memcpy`: the interpreter's switches become chains of
compares, its copies calls.

**Kept.** The engine's files are built with `-fjump-tables
-ftree-switch-conversion` there (about 20% faster; see the README), and
the loop copies with `__builtin_memcpy`, which stays inline.

### A function in place by itself

**Kept, as decision 21** · 2026-11-23

**Tried.** A function whose records find no room, or of a runtime that
makes none, runs in the loop in place while the others keep their
records; a return looks at its caller's frame to pick the loop.

| | before | after |
|---|---:|---:|
| Mac CoreMark, ns per instruction (4 runs each, alternating) | 0.325–0.337 | 0.332–0.342 |
| Uno flash (`tools/avr-size.sh`) | 35 688 B | 35 644 B |
| spec, every function in place / at random | — | 27437 / 27437 |
| `fib(15)` sliced by 37: fuel, slices (records, none made, refused) | — | 22686, 613 in all three |

| ESP32 CoreMark bare (records in RAM) | 24.18 | 24.00 |
| ESP32 board checks (CoreMark from code images in flash) | 22.38 | 21.16–21.37 |

**Found.** The extra test per return costs nothing measurable on a Mac
and 0.7% on an ESP32, kept: a trampoline frame would take it out of the
return at the price of snapshots, traces and call depth knowing about it.
In the board checks CoreMark runs from code images in flash, through the
cache its hot code shares; a bisection put the rest of the difference on
`wm_snapshot.c`, whose changed code never runs there (counted): the
layout, not the work. On the Black Pill at 104 KB CoreMark still runs out
of memory, not for records (no function went in place) but where a
slice's fuel ends inside a segment and the translator needs memory for
the function's tail: a program with 64 KB of memory and an 8 KB stack is
at that board's limit.

### No `WM_PREDECODE`: the register loop by `wm_fast` alone

**Rejected** · 2026-12-10

**Tried.** Leaving out the setting `WM_PREDECODE`, since a host that does
not list `wm_fast` links none of the register loop: the setting looked
like a second switch for the same thing.

**Measured.** The smallest host (`tools/avr/size-main.c`), `wm_fast` not
listed, with the setting 0 against the register loop built in:

| Build | `WM_PREDECODE` 0 | built in | Change |
|---|---:|---:|---:|
| AVR ATmega2560, computed goto, flash | 40 460 B | 44 766 B | +4 306 B |
| AVR ATmega2560, computed goto, static RAM | 706 B | 846 B | +140 B |
| Cortex-M4 (GCC -Os), flash | 33 984 B | 35 952 B | +1 968 B |

**Why.** The setting leaves out more than the loop: what the loop in
place does for functions of the register loop (`mixed`, `WM_RUNS_FAST`),
the fields of modules, functions and runtimes for records
(`cached_next`, `unchecked`, `makes_code`), the stack heights the
validator keeps, and the callers' tracking. It changes the loop in place
and the structures, so it is a setting, not a part.

### The Black Pill's 2% with one set of error codes

**Kept anyway** · 2026-12-10

**Tried.** With decision 37 CoreMark on the Black Pill went from 11.19 to
10.97, while the Mac retired the same instructions and the ESP32 gained
1.7%. ARM GCC 12 put the register loop's state in high registers: 156
loads and many adds became 32-bit. Tried on copies, counting `ldr.w` in
`run_fast` (main 284, the change 403):

| Try | `ldr.w` |
|---|---:|
| the traps through one exit and `stop` | 403 |
| a host trap's reason not through a call | 403 |
| the traps returning a constant (no call at all) | 391 |
| the reason stored as a plain write, no call | 403 |
| `to_integer` returning a reason, to be specialised again | 403 |

**Why kept.** No form of the code tried gave the registers back; the
register allocator decides for the whole function, so any later change
could move them again. The user kept the clearer code.

### One exit for an instance's failures

**Rejected** · 2026-12-11

**Tried.** With decision 40, looking for the Uno's flash in code: the
failure paths of making an instance (`instantiate` in `wm_instance.c`),
each `wm_instance_free(inst); return result;`, sent through one `goto` to
a single exit.

**Measured.** Uno set without validation, i64 and reference types
(`tools/avr-size.sh`): +40 bytes; with `-flto` +184.

**Why.** Larger, and no clearer than paths that each say what they
return.

### Building the Uno set with size flags

**Rejected** · 2026-12-12

**Tried.** The Uno set (`tools/avr-size.sh`, avr-gcc 7.3) built with
`-flto -mcall-prologues -mrelax -fno-inline-small-functions
-fno-tree-loop-optimize -fno-move-loop-invariants`.

**Measured.** 29 972 B -> 25 530 B (−4.4 KB, −15%).

**Why not.** Flags are the board's choice, not the engine's; the engine
gains its bytes by code and structure, which every build keeps. Newer
avr-gcc releases are often larger than 7.3 (GCC bugs 109280, 114243).

### Cold code as WebAssembly bytecode

**Rejected on paper** · 2026-12-12

**Tried.** Code that runs once (the loader, making an instance) kept as
wasm and run by the engine itself, as SWEET16 or the Z-machine keep cold
code as bytecode. Measured as the size of those files compiled to wasm32
against AVR `-Os`.

**Measured.** wasm32 / AVR: 0.91 in all (the loader 0.84, an instance
0.76): about 1 KB on an Uno.

**Why not.** A second instance in RAM and a bridge for every structure
it touches cost more than the kilobyte.

### Every part on an Uno

**Does not fit** · 2026-12-12

**Measured.** Every part built for an ATmega328P: 60 868 B against 30 720
of flash. Paging +18 965, validation +3.4 KB, i64 +3.2 KB, reference types
+1.7 KB, floats at least +3.8 KB. In the Uno set the loader is 13.2 KB
(44%), making an instance 6.4 KB, the loop 6.3 KB.

**So.** An Uno runs the set without validation, i64 and reference types;
boards with every part are an Uno R4, a Mega 2560 or an ATmega1284P.

### Macros as `static inline` functions

**Some kept as macros** · 2026-12-12

**Tried.** With the cleanup that put every setting in `wm_config.h`, the
shared header's function-like macros as `static inline` functions,
compared object by object: clang (Mac), GCC for ARM, Xtensa, RISC-V and
AVR.

**Measured.** `WM_TYPE`, `WM_MEMORY_SIZE`, `WM_MEMORY_CHANGES`,
`WM_RUNS_FAST` and `wm_host_trapped` as functions each change the machine
code of 2 to 13 file and compiler pairs.

**Kept.** Those five stay macros; the cleanup's other changes leave every
object the same byte for byte.

### A process in one block, or its objects in regions of its own

**Rejected** · 2026-12-11

**Tried.** Whether processes that start and end leave the heap in holes
(external fragmentation), and what cures it: a process in one block, as
consoles and early systems without an MMU kept one; its objects in
regions of its own; compaction; or the paging there is. On a computer:
the kernel and the engine on a heap of the engine's own of 104 KB (a
Black Pill's), tasks of one program whose memories grow by 1 to 24 KB.
Churn: 4000 steps, a task made or deleted at random, five seeds, counting
the tasks that started and grew their memory. Without churn: tasks of one
size made until one is refused. A test first counted a task not yet
scheduled as refused (round robin); it now runs until the task has had
its turn.

**Measured.** Without paging the holes are real: 24 KB free and no piece
over 3.3 KB; about 40% of refusals had the memory in sum. Every task
leaves some 25 small blocks among other tasks' blocks.

| Variant | Without churn (memory 1, 4, 16 KB) | Churn, tasks started (mean of 5) |
|---|---|---:|
| As built, no `wm_paging` | 20, 11, 4 | 352 |
| Regions of the store's own, a TLSF heap in each of 2 KB | 8, 5, 3 | 581 |
| The same, small objects only, 1 KB | 10, 7, 3 | 796 |
| Regions as a bump pointer and a count, 1–2 KB | 13–14, 8, 4 | ~590 |
| Big blocks from the heap's top, small from the bottom | 20, 10, 4 | 346 |
| **`wm_paging` listed, as the boards list it** | 13, 8, 4 | **~1600** |
| `wm_paging` and a page store, 8 to 16 frames of RAM | 25, 23, 23 | ~1600 |

**Why.** Grouping a process's objects helps under churn, but each form
cost 30 to 60% of the tasks without it: a TLSF heap's control is 750 to
1000 bytes in a small region (64-bit), a bump region keeps what its
reallocations left. One block per process frees one hole but needs one as
large to start, the variable partitions of the 1960s, which lose memory
to holes unless they compact; compaction would at best have saved the
40% (×3). Paging already does better: a memory the heap has no block for
is made of frames of one size, which leave no holes, and the refusals
with memory in sum fell from about 850 to 0–21 a run. The boards list
`wm_paging` (`boardtest.c`, `sketch.cpp`), so they have it; a host that
starts and ends many programs lists it too. Only the cost stays: a memory
of 1 KB paged takes a 4 KB frame (13 tasks without churn, against 20 in
blocks), which a smaller `WM_FRAME_SIZE` would lower.

## Read the shared TLB directly from the engine

**Set aside.** Removing the TLB pointer from each runtime reduced its
size on Mac from 240 to 232 bytes. Both interpreter loops used the
engine's shared TLB directly. Paging, the frame pool, fuel and the
27,724 spec checks with a three-frame pager passed. The standalone
swap test did not finish during the run. No board timing was measured.

ESP32 test firmware flash grew from 453,464 to 453,604 bytes (+140),
and Black Pill from 207,832 to 207,840 (+8). Static RAM was unchanged
in both builds. The Uno build was unchanged at 29,964 bytes flash and
81 bytes static RAM. The runtime retains the TLB pointer pending a
design without those flash costs.

## Allocator context alongside the existing callback

**Adopted after review (decision 53).** A state can hold either the existing resize
callback or a pointer to a descriptor with a resize callback and its
context. Both use the same install-before-allocation rule. No block
header changes. The existing public allocator part keeps its signature.

The standalone Uno size build went from 30,102 to 30,124 bytes of flash
with the same 89 bytes of static RAM. The call path cost remains even when
the build uses the C heap. Clang syntax checks passed with store accounting
on and with accounting and predecode off. Runtime and board tests were
deferred. The patch is saved in the local workspace at
`patches/vm-allocator-context-experiment.patch`.

## The area of a .wasm object grown during the copy

**Rejected (decision 69).** A .wasm object's buffers walked once less:
the area grown through `cabi_realloc` at the first buffer that does not
fit, while copying in, instead of a pass that sums the bytes first (the
canonical ABI's realloc keeps the bytes already there). The tests
passed the same. It was not smaller: `wm_object.c` 969 against 957
bytes on Cortex-M4, 1,105 against 1,129 on Xtensa, 1,271 against 1,261
on RISC-V, 2,599 against 2,437 on AVR (`-Os`), and a call with several
new buffers could grow the area more than once.

## A .wasm object as the canonical ABI, a kind as a WIT interface

**Rejected (decision 69 kept).** A .wasm object made exactly as the
Component Model's canonical ABI lowers an export, so that a binding
generator for WIT makes a part in any language: a kind with methods named
by its WIT interface (`wasm-rtos:vm/code-images`), each method the export
`<interface>#<method>`; a `b` a `list<u8>` the module owns, put in its
memory by its `cabi_realloc` on every call; a `B` the room's size, the
export returning a tuple of the answer and a `list<u8>` through an
address, copied into the room and freed by the module's
`cabi_post_<export>`. The kinds of hw and the kernel's page store were
moved too, with a WIT file per brick and a check of the C kinds against
it. All tests passed (vm `check.sh`, the full test suite on the new
stack), and the same guest made a component gave the same answers in a
standard runtime.

It lost on memory and speed everywhere (`wm_object.c`, `-Os`, against
the area of decision 69):

| | Area (69) | Canonical ABI |
|---|---:|---:|
| Flash, Cortex-M4 | 1,289 | 1,618 |
| Flash, Xtensa | 1,589 | 1,934 |
| Flash, RISC-V | 1,699 | 2,055 |
| Flash, AVR | 3,403 | 4,111 |
| `WmWasmObject`, Cortex-M4 / AVR | 108 / 62 | 132 / 70 |
| Stack of `wm_object_wasm`, Cortex-M4 / AVR | 80 / 70 | 168 / 149 |
| Call `sum(7 bytes)`, Mac | 118 ns | 143 ns |

Native calls and calls with numbers alone were unchanged. The cost is the
standard's: an allocation in the module on every call with bytes, a
post-return call to free a returned list, a table of post-returns per
object, and export names built at attach. A guest from the binding
generator with its C library's allocator took 594 ns for the same call.

Two ways to win part of it back were tried and dropped: matching the
export names in pieces against the module's bytes, with no buffer for the
name (attach stack back to 88 / 70 bytes, but Cortex-M4 flash 1,687: a
second lookup beside `wm_instance_find_export`); and no table of
post-returns, each found when a list returns (16 / 32 bytes less per
object, but the call's stack 160 → 280 bytes on Cortex-M4, 142 → 217 on
AVR, and a search of the exports on every such call).

## A tape of segments

**Became the engine** ([decision 72](decisions.md#72-one-loop-a-tape-of-segments)); the experiment's own code is in the history, commit 716df50 · 2026-12-24

**Wanted.** One loop on every board in place of two: the register loop is
fast but translates while a program runs and leaves its state in records;
the loop in place stops anywhere and is slow. For a real-time system the
stop matters more than the speed.

**Where the two loops stood.** CoreMark, one iteration, Black Pill (96 MHz),
millions of cycles measured on the board:

| Loop | Whole | Slices of 1,000 | Slices of 37 |
|---|---:|---:|---:|
| Register loop | 129.4 | 206.0 | 2,012 |
| In place | 476.4 | 482.1 | 611.9 |

A slice of 1,000 instructions took the register loop up to 21.5 ms when its
records were not made yet (10 slices over 1 ms), 0.28 ms when they were. A
stop and going on: 59 us against 4.2 us in place.

**Tried before it.** The same board and program:

| Tried | Whole | 1,000 | 37 | Result |
|---|---:|---:|---:|---|
| In place, 4 KB of what was decoded kept | 471.4 | 476.9 | 644.4 | rejected: 1% |
| A tape made in pieces while running, 32 KB | 229 | | | rejected: 411 with 8 KB, stalls on a miss |
| The whole tape at installation, values folded across segments | 127.1 | 133.7 | 276.0 | the base of this one |

The last had the speed, but its state was not WebAssembly's: finding where a
stop was translated the function again (7 us for 64 instructions, 432 us for
4,096, on a computer), and some stops could not be told at all.

**The change.** Between two segments every value is in its slot, a segment is
at most 32 instructions, and its first word names the instruction it begins
with. A stop for a timer is asked at each segment. Memory in bulk and calls
of imports begin segments of their own. The translator run again as a map
(321 lines) is gone.

**Measured.** Cortex-M4 emulator, `-O2`, millions of estimated cycles; a
board is slower than the estimate by 9 to 20%:

| Tape | Whole | Slices of 37 |
|---|---:|---:|
| Values folded across segments, 32 at most | 144.8 | 280.7 |
| Every value in its slot between them | 144.8 | 280.7 |
| and the place in the segment's word | 148.0 | 284.0 |
| and state from the tape, bulk in pieces | 146.9 | 284.2 |
| the last with computed goto | 122.3 | 287.4 |
| the last, read by lines from a store, 16 in RAM | 236.7 | 536.9 |
| the last, `-Os`, one handler for all forms | 394.9 | 527.4 |

So the rule itself costs nothing measurable, naming the place 1 to 2%.

On the Black Pill (computed goto, the tape in RAM), millions of cycles: whole
141.0, slices of 1,000 147.6, slices of 37 293.9. Installation 55 ms.

How long a stop asked for by an interrupt waits there:

| Program | Average | Longest |
|---|---:|---:|
| CoreMark | 2.6 us | 11.5 us |
| 64-bit divisions, a segment full | 10 us | 21 us |
| `memory.fill` of 12,000 bytes | 12 us | 23 us |
| `memory.copy` of 11,000 bytes, over itself | 12 us | 26 us |
| `f64.sqrt` and `f64.div`, a segment full, in software | 80 us | 185 us |

So a limit in instructions is not a limit in time: a segment has to be cut by
what its instructions take. A stopped program is written down in 7 us and made
again in up to 79 us.

**Checked.** The spec suite: 27,724 of 27,724, also one instruction at a
time, with the tape in a store that makes it wait and memory in pages.
13,000 random programs against the loop in place: 299,356 segments' starts
with the same place, callers, slots, memory, globals and fuel. The same
programs written down, wiped and gone on from at 2.2 million stops, 2,668 of
them asked for by a timer: the same results. With the rule broken on purpose
857 of 1,000 programs differed.

**Rejected: the tape made as it runs.** Nothing kept but marks to begin
with again and where blocks end; a line of 16 words made by the same
translator when the loop asks for it. The lines were the stored tape's bit
for bit (172,773 of 13,000 programs). CoreMark, estimated: 524 M cycles with
10.9 KB of RAM, 347 with 16 KB, against 123 for the whole tape in 15.4 KB. A
line takes about 0.5 ms to make, and a stop may wait for it. On an Uno it
adds 4.4 KB of flash and saves little: a guest of 876 bytes has a tape of 738.

**Not solved.** An Uno: 36,978 bytes of flash, 35,244 without imports by
ports, of the 32,256 there are. The loop in place with the sections a
program does not need left out took 30,990 there, but then with no imports,
so no pins. An ESP32, and a tape in flash or read by lines on a board, are not
measured. Until an Uno has it, this would be a third loop, not one.

## From one tape to two loops

2026-12-24 and 25, as the tape of segments did not fit an Uno. Looked for:
one loop for every board as fast as register code, or what makes two worth
having. It ended as [decision 73](decisions.md#73-two-loops-each-a-part); the
story is in [two-loops.md](two-loops.md).

Emulated Cortex-M4, `-O2`, estimated cycles (no waits of flash). Speed is the
geometric mean of nine programs (CoreMark, `fib`, SHA-256, a sort, f32
matrices, a sieve, CRC-32, an interpreter, 64-bit numbers) against the loop in
place before, built without the register loop; the rest is CoreMark's, its
heap without its memory.

| | Speed | M cycles | Loading, M cycles | Heap, bytes | Flash, bytes |
|---|---:|---:|---:|---:|---:|
| In place, before | 1.00 | 433.6 | 1.22 | 9,448 | 48,688 |
| Register loop, before | 3.20 | 119.4 | 5.85 | 35,912 | 87,144 |
| Groups rewritten in the module | 2.36 | 179.6 | 6.98 | 19,664 | 73,456 |
| The same loop, nothing rewritten | 1.57 | 306.2 | 1.22 | 9,448 | 71,064 |
| Tape in words (72) | 3.40 | 117.9 | 2.79 | 17,568 | 67,200 |
| Tape in bytes, over the module | 4.42 | 109.1 | 4.17 | 2,240 | 73,040 |

### Groups of instructions rewritten in the module

**Rejected** · 2026-12-24

**Tried.** One loop for prepared and plain WebAssembly. The loader changes one
byte a group: the first opcode of a common run of instructions becomes the
group's, one of 72 the standard does not use; the rest stays as it was. A jump
into a group, a stop inside one and fuel that falls short go on from the plain
instructions, and a module nobody rewrote runs in the same loop. The state is
WebAssembly's at every instruction: snapshots were those of the loop in place,
byte for byte (133 of 133).

**Why not.** About half the tape's speed for the same flash, and no Uno: an
AVR's set took 92,958 bytes of flash and 1,921 of RAM (the tables of jumps lie
there) where the loop in place takes 38,510 and 89. What it could not save is
the stack in memory and a second jump by operation.

**Seen.** CoreMark alone misled. The first version took 169 M cycles there and
fell far behind on seven of the eight others: f32, i64, rotations and numbers
of five bytes went the slow way.

### Register speed from plain WebAssembly

**Rejected** · 2026-12-24

**Tried.** The module's bytes as they are, with short handlers beside the
general ones, chosen as a function is entered, fuel paid where control moves,
and 4 KB of what was decoded kept. A model that only counts gave 181 M
instructions for CoreMark, where the loop in place takes 313.

**Why not.** Built whole it took 284, and on a Black Pill 471 M cycles against
476. A place where a program may stop costs 35 to 40 instructions, as the state
only a stop needs is written there, and CoreMark passes 1.46 M of them. It was
fragile too: one assignment on the way back in from a stop moved CoreMark from
268 to 287 M instructions, by what the compiler then kept in registers.

### The tape in pieces, made as needed

**Rejected** · 2026-12-24

**Tried.** The tape as a cache: pieces translated when they are reached and
dropped when RAM is short. CoreMark on a Black Pill (96 MHz), against 127.1 M
cycles for a whole tape:

| Room for pieces | M cycles | Longest wait of a stop asked for, cycles |
|---:|---:|---:|
| 8 KB | 411.0 | 233,857 (2.4 ms) |
| 10 KB | 365.5 | 221,699 |
| 16 KB | 235.9 | 180,462 |
| 32 KB, all of it fits | 229.1 | 1,238 |

**Why not.** A miss is dear and a stop waits for it. With nothing missed it is
still 1.8 times slower than the whole tape: finding the pieces costs as well.

### An optimizer that is WebAssembly itself

**Rejected** · 2026-12-24

**Tried.** Two ways to have no translator in a firmware. A program made better
on a computer and still plain WebAssembly: about 7% faster in place, CoreMark
1%. And our translator built as a module of 50.7 KB that the plain loop runs:
CoreMark translated in 6.27 M instructions, so about 2.2 s at 100 MHz where the
native one takes 0.04, and 67 s on an Uno (worked out from the count, not
measured on a board).

**Why not.** The first asks for a tool on a computer and gives little: a
program built with `-O2` has little left. The second loads slowly, and nobody
checks the code it writes.

### The tape in bytes, over the module

**Kept, as [decision 73](decisions.md#73-two-loops-each-a-part)** · 2026-12-24

**Tried.** The tape's words written as bytes: the operation, a byte for each
slot, numbers and jumps of 8 or 16 bits. That was shorter than the WebAssembly
it is made of in all of 12 real programs (0.88 to 0.98), so it can be written
over the module's bytes as they are read.

**What made it faster**, M cycles:

| | Before | After |
|---|---:|---:|
| Asked to stop by exchanging the table of operations: nothing to pay in a segment (CoreMark) | 123 | 117 |
| Fuel signed, a segment's cost in a byte, entered in line after a branch (CoreMark) | 117 | 113 |
| Accesses with an offset of 16 bits of their own (CRC-32) | 32.6 | 24.6 |
| 64-bit operations with a small number (64-bit numbers) | 22 | 18.5 |

**Seen.** Fetching a word at each operation cost three times the speed where a
chip cannot read one anywhere, and on an ESP32 it was a call of `memcpy`, 520 of
them in the loop, as the usual flags there turn the builtin off. An operation
reads its fields as bytes now, in plain C, on every chip.

**Why there are two loops.** The translator takes 22.7 KB on an AVR, so an Uno
cannot have it, and no loop over plain WebAssembly came near the tape.
Everything but the loops themselves is shared.
