# Decisions

Why the engine is the way it is: each entry says what was decided, why, and
what was considered instead. New entries start as **Proposed** and are
discussed before any code; once built they say what was measured.
What was tried and not kept, with its numbers, is in
[experiments.md](experiments.md). The rules of the code are in one file
for every repository: [AGENTS.md](https://github.com/wasm-rtos/wasm-rtos/blob/main/AGENTS.md).

| # | Decision | Built | What it gave |
|---|---|---|---|
| [1](#1-the-interpreter-counts-fuel-itself) | The interpreter counts fuel itself | 2026-11-08 | fuel = the module's instructions, the same on every device |
| [2](#2-records-follow-instructions-one-to-one) | Records follow instructions one to one | 2026-11-09 | snapshots move between builds and chips |
| [3](#3-code-is-a-cache) | Code is a cache | 2026-11-12 | 14–36% less RAM for code; ESP32 runs 18 programs at once, not 12 |
| [4](#4-memory-in-one-block-while-ram-has-room) | Memory in one block while RAM has room | 2026-11-12 | Mac CoreMark with a pager +10.7% |
| [6](#6-frames-come-from-a-pool-a-block-is-frames-in-a-row) | Frames come from a pool | 2026-11-12 | an ESP32 memory gets its block back (912 ms) |
| [7](#7-an-instance-and-a-module-keep-only-the-memory-they-use) | An instance and a module keep only what they use | 2026-11-15 | module −26%, −920 bytes a process on ESP32; Uno runs again |
| [8](#8-the-fast-loop-does-what-other-interpreters-do) | The fast loop does what other interpreters do | 2026-11-15 | CoreMark ESP32 +28.8%, Black Pill +21.7%, Mac +15.5% |
| [9](#9-the-instructions-are-described-once) | The instructions are described once | 2026-11-15 | one list for every record; speed unchanged |
| [10](#10-the-engine-is-fuzzed-and-against-itself) | The engine is fuzzed, and against itself | 2026-11-15 | two loader bugs found and fixed; the two loops agree |
| [11](#11-a-snapshot-is-checked-as-a-module-is) | A snapshot is checked as a module is | 2026-11-15 | no use after free on references; a bad snapshot is refused |
| [12](#12-what-runs-is-counted-and-speed-is-guarded-by-counts) | What runs is counted, and speed is guarded by counts | 2026-11-16 | a profile of records and pairs; CI fails a change 2% slower |
| [13](#13-hot-code-is-written-for-people-and-checked-by-its-machine-code) | Hot code is written for people, and checked by its machine code | 2026-11-16 | fast loops as variants |
| [14](#14-operands-in-records-as-overlays-on-them) | Operands in records, as overlays on them (replaced by 16) | 2026-11-16 | 18 forms; CoreMark ESP32 +3.7%, Black Pill +8.8%; exact fuel and snapshots kept |
| [15](#15-records-in-storage-the-processor-reads-ram-for-the-hot-ones) | Records in storage the processor reads, RAM for the hot ones | 2026-11-20 | code from flash with no RAM: ESP32 −3.2%, Black Pill −5.8%; short of RAM −1.6% instead of −48% |
| [16](#16-operands-in-slots-fixed-by-depth-in-records-that-overlay-the-stacks) | Operands in slots fixed by depth, in records that overlay the stack's | 2026-11-21 | the register loop: CoreMark ESP32 +33%, Black Pill +28%; fuel and snapshots exact as before |

## 1. The interpreter counts fuel itself

**Decided.** One unit of fuel is one WebAssembly instruction of the module,
counted by the interpreter as it runs.

**Why.** Preemption, fair shares and snapshots need a program to stop at a
known point, on every device the same. Counting in the interpreter needs
nothing from the program: any `.wasm` from any compiler is counted.

**Instead.** Rewriting modules before they run to count for themselves
(instrumentation): an extra tool, and programs differ from what was built.
Stopping by time: points differ from device to device, snapshots lose their
meaning.

## 2. Records follow instructions one to one

**Decided.** Predecoded records are one per instruction (fused runs are the
first record of the run), so a record's position converts to an offset in
the module and back.

**Why.** Fuel stays the module's instructions, and a snapshot taken from
records loads into a build that runs the bytes in place, on another chip,
with other pointer sizes.

**Instead.** A compiler to a denser form (registers, superinstructions that
drop records): faster on paper, but positions would no longer map back, and
snapshots and fuel would depend on the build.

**Amended by decision 16 (2026-11-21).** What this decision is for stays:
fuel is the module's instructions, and positions are the module's, in every
build. How it holds changed: the register loop's records stand for several
instructions each, and it stops only where its frame is the stack
machine's (a segment's start); fuel is charged by segments, and the loop in
place counts the rest of one exactly. Positions convert there, and anywhere
else the loop in place runs.

## 3. Code is a cache

**Decided.** A function's records are made at its first call and dropped by
CLOCK when memory is short; a call into a function without records stops
the fast loop like a TLB miss; functions on a call stack keep theirs.
Memory of programs comes before code.

**Why.** Only code that runs takes RAM (14–36% less in the wasm-rtos tests),
and a board without room for all of it still runs fast (Mac CoreMark 2045
with a 1-byte cache against 973 in place).

**Instead.** All records at load, or none (the module in place): what came
before, two to three times slower on boards that could not hold them all.

## 4. Memory in one block while RAM has room

**Decided.** With a pager a memory stays in one block, reached by one bounds
check, while the host's RAM budget has room for all of it; it leaves RAM
whole when RAM is short and goes on paged; it goes back into one block when
RAM has room again (`wm_memory_block_out`, `wm_memory_block_in`).

**Why.** The paged path costs on every access: about 10% on the Mac
(CoreMark 2343 against 2595). As an OS keeps huge pages and splits them
under pressure, programs that fit pay nothing.

**Instead.** Every memory paged once there is a pager: what came before.

## 6. Frames come from a pool; a block is frames in a row

**Decided and built (2026-11-12).**

### Problem

Frames of paged memories are allocated one by one from the heap, among
everything else, and cut it into pieces. On an ESP32 with a page store,
after a sleeping program's memory was paged, the heap had 163 KB free but
no piece larger than 59 KB, so its memory of 64 KB could not go back into
one block: `wm_memory_block_in` asks the heap for one piece and the heap had
none. Decision 4 then only works where the heap happens to allow it.

### Decision

As an OS manages physical memory: a fixed pool of frames, and a huge page
as frames in a row.

- **The pool.** The host gives the engine one region for frames,
  `wm_set_frame_pool(memory, frames)`, at the start. With a pool, every
  frame of a memory with a pager comes from it, never from the heap. The
  kernel makes it from the page store's RAM budget (`ram_frames`, already
  the number of frames it keeps in RAM, plus the few a store writing in the
  background may have on their way out: `os_page_ram_bytes`), or takes a
  region the platform names (`OsPageStore.ram`: external RAM, for one).
- **One way to a block.** A memory with a pager is made paged and goes into
  one block at once when the pager lets it (`wm_memory_block_in`): making a
  block and putting a memory back into one are the same code.
- **A block is a run.** A memory in one block is its frames in the pool,
  one after another in order; `data` points at the first. No heap
  allocation is needed to make a block or to grow one.
- **Frames move.** The engine knows every pointer to a frame (the memory's
  frame table, the TLB), so it can copy a frame to another place in the
  pool and point there. To make a block or put a memory back into one, it
  finds a window of the pool with room and moves the frames in the way to
  free places outside it. Putting a memory back into one block moves its
  own frames into place, reads those in storage, and needs no storage at
  all when they are in RAM: no write to the card, no heap.
- **Without a pool** nothing changes: frames and blocks from the heap, as
  now.

### What may not move

- A frame pinned by the host (a transfer in the background) or being read
  or written in the background.
- The frames and the block of a memory in use: the memory of an instance
  whose function is on a call stack of any runtime that is running or
  suspended in a host function. The engine finds them as it finds the
  functions whose code it may not drop (decision 3). Both loops read the
  memory's address again after every host call and `memory.grow`, so a
  memory may move between calls.
- A pointer from `wm_memory_pointer` holds only until frames move: a host
  that keeps one while anything may make frames pins the range. The kernel
  pins a block for a transfer in the background too (today it pins only a
  paged memory, as a block never moved).

### Costs

- The pool is RAM set aside at the start. It is the RAM budget the host
  gives the pager already, now a real region instead of a count.
- Moving a frame is a copy of 4 KiB, between slices or in a host function,
  only when a block is wanted and the pool has no run for it.
- The engine keeps, for each frame of the pool, which memory and index use
  it (two words per frame: 320 B for 40 frames on a 32-bit chip).

### Instead

- **Write out, then collapse:** when the heap has no piece, send the frames
  to storage, free them, ask again and read them back. Costs a write and a
  read of the whole memory each time, and still depends on how the heap
  happens to be cut.
- **Leave it:** blocks only where the heap allows; on an ESP32 that is
  rarely after paging.

### Checks

- Engine, `test/pool.c`: frames of three memories in turn in the pool, and
  one of them still goes into one block, every byte of the three where it
  was; frames pinned all over the pool keep a memory paged until unpinned;
  while a program is in a host function its frames do not move under the
  host's pointer, and between calls they do; a program goes into one block
  between two fuel slices and ends with the same result; a block grows in
  place, or goes to storage and grows paged; freed, the whole pool is one
  block again. Each of the three rules (memory in use, pins, frame table
  pointed at the new place) checked by breaking it: the test fails.
- Kernel: `page_block` with the pool (the sleeper's memory back into one
  block through the pool, no heap); `page_store` with background writes
  (the pool has room for frames on their way out). Every kernel test with
  the pool wherever it sets a RAM budget.
- Mac CoreMark with a pager: paged 2350, one block from the heap 2595, one
  block from the pool 2605.
- ESP32 (SD card store, 24 frames of RAM, programs of one 64 KiB page): the
  sleeper's block went to the card when the worker needed RAM (197 ms) and
  its memory came back as one block once the worker had ended (912 ms),
  both results right. Before the pool it never came back: the heap had no
  64 KiB piece left.
- On an ESP32 without external RAM the pool takes the largest piece of
  byte-addressable RAM: with 24 frames (96 KiB) 64 KiB of it was left, in
  pieces of 16 KiB at most, too small for a value stack of 16 KiB. A board
  sets its budget by what else it runs (16 to 20 frames there), or gives
  the pool external RAM (`OsPageStore.ram` in wasm-rtos).

## 7. An instance and a module keep only the memory they use

**Decided and built (2026-11-15).**

### Problem

An instance made a function object (`WmFunc`, 40 bytes on ESP32) for every
function of its module, imports included, though a linked import calls its
target and never uses its own. The tour program has 23 imports: 920 bytes
of every process went to nothing. The module's arrays (types, imports,
exports, the side table and the rest) grow by doubling while it loads and
stayed that size, a quarter empty on average. On the Uno the test program
could no longer make its instance: 482 bytes were free, and the C library
keeps 128 of them for the stack.

### Decision

- **Function objects for what needs one.** `own_funcs` holds the module's
  own functions, then a stub for each function import nothing was linked
  to (it traps until `dylink.0` links it). A linked import takes no room.
  Code that turned a function into its index by its place in `own_funcs`
  (snapshots, `dylink.0`) goes through `funcs` instead.
- **Arrays trimmed once loaded.** Loading still grows them by doubling,
  which keeps moves and holes few while the count is unknown; when the
  module is loaded each is reallocated to its elements.

### Why

Both are memory every program pays and nothing uses, on every platform.
The heap after loading is what the device has for programs.

### Instead

Counting each section first and allocating exactly: imports of four kinds
share one section, so it needs a second pass over it, and the side table's
size is known only after validation. Trimming once is one place for all.

### Measured

Module after loading, 64-bit build:

| Program | Before | After | Change |
|---|---:|---:|---:|
| tour | 42 568 B | 31 376 B | −26% |
| Arduino sketch test | 44 636 B | 36 220 B | −19% |
| CoreMark | 10 376 B | 6 248 B | −40% |

Every process of the tour program is 920 bytes smaller on an ESP32. The
Uno test program runs again: 305 bytes free after its instance,
`fib(10)` in 31 ms as before; flash +570 bytes.

## 8. The fast loop does what other interpreters do

**Decided and built (2026-11-15).**

### Problem

The fast loop had several costs that mature interpreters avoid, on every
processor:

- A helper for the rare bulk memory instructions took the address of the
  loop's stack pointer (`misc(..., &sp)`). A variable whose address is
  taken is hard to keep in a register: on Xtensa the stack pointer lived in
  memory and every change of it was a store.
- The top of the stack was in a register and in its slot, written twice.
- `call_indirect` compared signatures byte by byte, through a function call
  in the loop; and every function object held a copy of its signature.
- Byte and 16-bit loads and stores, all over C code with `char` and
  `short`, went through one handler for every access with a table of sizes.
- Global access worked out the global's width each time; C programs touch
  `__stack_pointer` in most functions.

### Decision

- **`misc` returns the stack**, as the numeric helpers do.
- **The top of the stack in a register** (`tos`), as in wasm3 (`_r0`) and
  HotSpot's interpreter: its slot is written only when the stack goes to
  memory (`FAST_SPILL`: a call, a helper, a branch that moves values, a
  stop). The stack in memory at those points is laid out as before:
  snapshots and the loop in place are unchanged.
- **Canonical types**, as wasm3 and V8: equal types of a module are one
  (`WmType.canon`, `WM_TYPE`), a function points to its type, and
  `call_indirect` compares pointers; only a host's or another module's
  function needs its signature compared.
- **Handlers of their own** for `i32.load8_s/u`, `i32.load16_s/u`,
  `i32.store8`, `i32.store16`, as for `i32.load` and `i32.store` (wasm3,
  WAMR); and for `global.get`/`global.set` of one-slot globals.

### Why

Each is the usual way and each removes work rather than moving it. Speed
is the same on every chip for the same reason: fewer loads and stores per
instruction.

### Instead

- **Not reloading the instance and memory after a call** within one
  module: a call may grow memory, so the memory must be read again after
  it, as in wasm3; what is left to save is a load or two, the cost of the
  test.
- **Taking `bytes` and `fuel_on` out of the loop's state** to free a
  register on Xtensa: the fuel test then reads the runtime in every
  handler, and the loop grew by 44%.

### Measured

CoreMark:

| Machine | Before | After | Change |
|---|---:|---:|---:|
| ESP32 (GCC -O2) | 12.03 | 15.49 | +28.8% |
| Mac | 2587 | 2988 | +15.5% |
| Mac, built as for chips | 2503 | 3065 | +22% |

The ESP32 has 544 bytes less heap. The first two steps, against the
loop before the decision:

| Steps | ESP32 | Mac | Mac, as for chips |
|---|---:|---:|---:|
| `misc` returns the stack | +6.6% | ±0 | +1.3% |
| and the top of the stack in a register | +6.1% | +7.6% | +14.7% |

So the register cost the ESP32 0.5%: on Xtensa the compiler keeps `tos`
in memory, too few registers. The rest of the decision gave the ESP32
the remaining +21%.

The Black Pill (STM32F411, Cortex-M4, GCC -O2), measured after decisions
8 to 12 together, against the engine before them: CoreMark 5.86 → 7.13
(+21.7%), where wasm3 makes 6.20 on it.

## 9. The instructions are described once

**Decided and built (2026-11-15).**

### Problem

A predecoded record was written in four places: its kind (`WM_F_*`), the
fast loop's table of handlers, the predecoder's choice of record for an
opcode, and its handler. The i32 operations with records of their own were
written up to three times: in the shared `op_i32` the loop in place runs,
in the fast loop's handler, and in the fused handlers that end in a branch.
Forgetting one place was not an error the compiler could see.

### Decision

- **One list, `source/wm_ops.def`**: a line per record in the order of the
  kinds, of five sorts (a record; an i32 access with its type; an i32
  operation with its expression; a fused record; a fused one ending in a
  branch, only with `WM_FUSE`). The kinds, the handler table and the
  predecoder's choice are made from it by defining the sorts needed and
  including it, the usual way of a C list of instructions.
- **Each i32 operation's expression once**, as an always-inlined function
  (`i32_add(a, b)`) made from its line: `op_i32`, the fast handlers and the
  fused compares call it.
- **Handlers stay written by hand**: calls, branches, accesses and the
  fused runs each do their own work with the stack and the operands.

### Why

A list of instructions in one file is how interpreters in C keep their
tables in step, and it needs nothing but the preprocessor: no tool in the
build, nothing generated to keep in the repository for the boards' builds.

### Instead

- **Generating both loops from one description** of every instruction's
  body: worth it for hundreds of instructions and several tiers; here about
  eighty records, and a generator would have to know two stacks (the top
  in a register in one loop, in memory in the other). A tool in the build
  and generated files would cost more than they save.
- **The list as a macro taking a macro** instead of a file included: no
  `#if` inside it, and records only built with `WM_FUSE` need one.
- **Sign extension back to shifts**, for the 0.6% the ESP32 lost with the
  analyzer's change: +0.9% there, but −2.4% on a Mac
  ([experiments](experiments.md#sign-extension-shifts-or-a-switch)).

### Measured

| | Before | After | Change |
|---|---:|---:|---:|
| ESP32 CoreMark, GCC -O2 | 15.40 | 15.42 | ±0 |
| ESP32 CoreMark, GCC -Os | 13.65 | 13.77 | +0.9% |
| Mac CoreMark | 2833 | 2865 | ±0 (noise) |
| Mac CoreMark, built as for chips | 2978 | 3011 | ±0 (noise) |
| AVR flash | 35 584 B | 35 588 B | +4 B |

The fast loop's machine code is the same on a Mac (clang -O2). On Xtensa
(GCC 14.2 -O2) `run_fast` is 3 instructions and 3 bytes of padding
shorter and `op_i32` 6 instructions shorter; the rest moved. CoreMark ran
the same 41 963 863 173 instructions; the ESP32's heap is the same.

## 10. The engine is fuzzed, and against itself

**Decided and built (2026-11-15).**

### Problem

Every byte a program, a page store or an SD card hands the engine comes
from outside it: a module to load and run, a snapshot to go on from. The
spec suite checks what the standard says a module does; nothing checks
what the engine does with bytes nobody wrote on purpose. And with two
loops, fused records, the top of the stack in a register and snapshots,
a wrong answer can come without a crash, where no sanitizer sees it.

### Decision

Four libFuzzer targets in `test/fuzz/`, built with the address sanitizer
(and the undefined behaviour one where it does not stop predecoding), as
wasm3 and WAMR are fuzzed in OSS-Fuzz:

- **`fuzz_load`**: any bytes through `wm_module_load`.
- **`fuzz_run`**: a module loaded, instantiated with every import made for
  it (functions that return zeros, memories, tables and globals of the
  types it asks for), its start function and every exported function run
  with a budget of fuel.
- **`fuzz_diff`**: the same module run three ways, which must agree on
  every result, trap, fuel spent, global and byte of memory: predecoded
  in one slice of fuel; in place; predecoded in small slices with a
  snapshot written and read back at the first stop. This is the engine
  fuzzed against itself, as wasmtime fuzzes engines against each other.
- **`fuzz_snapshot`**: any bytes through `wm_snapshot_read` into a known
  program stopped in the middle, which then goes on.

No allocation over 16 MiB succeeds while fuzzing, so a module that asks
for 4 GiB of memory meets a failed allocation, as on a board, and not the
fuzzer's limit. `fuzz_run` and `fuzz_diff` are also built as for chips
(fused runs) and with every memory paged in small frames.

Inputs start from the spec suite's modules and the engine's own test
programs; the fuzzer mutates them from there. `tools/fuzz.sh` runs a
target locally; CI runs each for a minute on every change. Every bug found
is fixed with its input kept in `test/fuzz/regress/`, which `check.sh`
runs every time.

### Why

Mature engines are fuzzed continuously; most of their memory bugs are
found that way. Two loops that must agree are a free oracle: a difference
is a bug in one of them, found without knowing the right answer.

### Instead

- **Generating valid modules** (`wasm-smith`): reaches deeper into the
  interpreter than mutated bytes, but needs Rust in the build. Later, if
  mutation stops finding anything.
- **OSS-Fuzz now**: it runs fuzzers around the clock for free, but takes
  an application and a project people use. Later.

### Found

| Target | What | Now |
|---|---|---|
| `fuzz_load` | a type's count of values past the section's end: counted anyway, read past the module | fixed |
| `fuzz_run` | an export name longer than what was left: compared at its length | fixed |
| `fuzz_diff` | the fuel left after a trap differs between the loops: neither writes it back there | not defined (`wm.h`); compared only without a trap |
| `fuzz_snapshot` | a frame between instructions passed, and the loop in place read past its arrays | [decision 11](#11-a-snapshot-is-checked-as-a-module-is) |

### Measured

Each target for 2 to 5 minutes on a Mac, in every build, with nothing
left: `fuzz_load` 6.2 million inputs, `fuzz_run` 11 million, `fuzz_diff`
5.1 million (as for chips 2.2, paged 1.6), `fuzz_snapshot` 255 000. The
corpora reach 97% of the fast loop's lines (`fuzz_run`), 85% of the loop
in place and 76% of the snapshot code (`fuzz_diff`), 94% of the loader.

## 11. A snapshot is checked as a module is

**Decided and built (2026-11-15).**

### Problem

Fuzzing snapshots (decision 10) found two things. A snapshot's positions
were checked only roughly: an offset inside its function's body, a side
table index no larger than the table, frames inside the stack. One that
passed could stand between two instructions, with a side table entry of
another place or a stack of the wrong height, and the loop in place then
read past its arrays. And a reference on the value stack was written as
the host address it is: read into another instance of the module (a
program swapped out and back, or moved to another device) it pointed at
the old instance's function, freed by then.

### Decision

- **Each frame is checked against its function**, where the module is
  validated (`WM_HAS_VALIDATION`): the function's body is validated again
  up to the frame's position, which gives what the stack holds there. The
  position must be the start of a reachable instruction, its side table
  index the one there, and its stack exactly as high as validation says.
  A caller's position must follow a call of the function above it (or of
  a function of the type a `call_indirect` names), and that function's
  frame start where the call's arguments are. The entry function's frame
  starts at the call's base. All of it before memory, globals or tables
  are touched: a snapshot that does not fit changes nothing of them.
- **References on the stack are written as references**, as globals and
  tables already are: a function as its index, in every build; the types
  of the stack's slots come from the same validation, run only for
  modules that can have references there (C programs cannot).
- **A CRC-32 of the whole stream** at its end, against a card or a cable
  that changed a byte; the snapshot format's version goes to 2. A version
  1 snapshot does not load.
- Without `WM_HAS_VALIDATION` (the Uno, trusted builds) a snapshot is
  trusted as the module is: no checks beyond the CRC, no code for them.

### Why

A snapshot is a program's state from outside the engine, as a module is
its code: an SD card, a page store, another device. The loop runs both
without checking what validation checked once. The checks are made when
a snapshot is read, never while the program runs: the loops are the same.

### Instead

- **Trusting snapshots, with a CRC only**, as checkpoint tools for
  processes do: a corrupted card is caught, a snapshot made to break the
  engine is not, and moving programs between devices needs exactly that.
- **Keeping the stack's types in the snapshot**: larger snapshots, and
  still to be checked against the code.

### Measured

| | Before | After |
|---|---:|---:|
| ESP32 flash, loader and snapshots (GCC -O2) | 19 420 B | 22 371 B (+2 951) |
| Black Pill flash, the same (GCC -O2) | 18 000 B | 20 040 B (+2 040) |
| Uno test program flash | 35 604 B | 35 512 B (snapshots not linked) |
| A funcref on the stack, read into a fresh instance | use after free | the fresh instance's function |

`test/refs.c` checks references and that a snapshot changed in a byte, a
position, a side table index or a frame is refused, in both loops;
`fuzz_snapshot` ran 5 minutes on the checks with the CRC skipped, and
`fuzz_diff` writes and reads a snapshot in every run.

## 12. What runs is counted, and speed is guarded by counts

**Decided and built (2026-11-16).**

### Problem

What to make faster was chosen from what the code contains, not from what
runs: `local.get` is a quarter of CoreMark's instructions, but how often
each record and each pair of records runs was not known. And speed was
measured by hand, on boards and a Mac, before a pull request: a change that
cost a few percent elsewhere could get in unseen.

### Decision

- **`WM_PROFILE`**, a build flag off by default (no code without it): the
  fast loop counts each record by kind and each pair in a row, the loop in
  place each opcode; at exit the counts go to a file, and
  `tools/profile.py` adds files up and prints them. As wasm3 counts its
  operations (`d_m3EnableOpProfiling`) and CPython its instructions
  (`--enable-pystats`).
- **Speed in CI by instructions, not time**: a short CoreMark (a clock
  that moves 5 s a call, so the same run each time) under cachegrind;
  machine instructions per WebAssembly instruction, plain and as for chips,
  against the pull request's base built by the same compiler, as SQLite
  (speedtest1) and rustc-perf measure. The AVR test program's flash the
  same way. Over 2% worse fails, unless the pull request has the label
  `slower-ok`.
- CoreMark comes from its sources and a bare port at pinned commits
  (`tools/coremark.sh`), built for WebAssembly 2.0: nothing of it is kept
  in the repository.

### Why

Time on a shared runner moves by ±10%; counts of instructions move by
about 0.1% and say the same thing about the loop's work. Comparing with the
base in the same job needs no stored numbers that would differ by compiler.

### Instead

- **Time in CI**: noise larger than the changes to catch.
- **A stored baseline of counts**: it depends on the runner's compiler
  version, and goes stale with each upgrade.
- **The boards in CI**: they stay on a desk; their numbers are measured by
  hand before a change that touches the loops, as before.

### Measured

CoreMark as for chips with `WM_PROFILE`: 20.8 million records ran for
32.9 million instructions, 41.8% of them fused. The commonest pairs of
plain records: `local_tee1 → const16` 2.4%, `const16 → shr_u` 1.8%,
`i32_store → local_get1` 1.5%. Without the flag the machine code of every
build is the same as before (Mac clang, Xtensa and ARM GCC).


## 13. Hot code is written for people, and checked by its machine code

**Decided (2026-11-16).**

### Problem

The loops are where speed lives, so they collect tricks: the top of the
stack in a register, fused runs, handlers generated from lists. Each one
was measured, and each one makes the code harder to read. More are coming:
fused records chosen by profile, and perhaps a loop with operands inside
its records, a register machine, as wasm3 is (its operations name their
operands as slots, the top of the stack in `_r0`). Without rules the loops
would end up fast and unreadable.

### Decision

- **Fast loops as variants**: a loop with operands in its records would
  be a fast loop of its own, in files of its own, chosen by a macro
  (`WM_FAST_LOOP`), as WAMR chooses its classic or fast interpreter; both
  share `wm_ops.def`, the operations, memory access and the code cache,
  and `fuzz_diff` compares all of them. Whether to build one is a decision
  of its own: it must still count fuel by instruction and stop at any of
  them (decisions 1 and 2), and its records then hold several.

### Why

Speed and clarity part ways only where nothing checks the clever code
against the plain one. With a reference loop, a fuzzer that compares them
and a hash that proves a rewrite changed nothing, the fast code can be as
clever as it needs and still be learned from the plain one.

### Instead

- **One loop only, as fast as it can be**: nothing simple to read or to
  compare against.
- **A generator of the loops**: see decision 9.

## 14. Operands in records, as overlays on them

**Decided and built (2026-11-16).**

**Replaced by decision 16 (2026-11-21).** The register loop names its
operands directly and leaves out the moves without forms; the forms and
fused records went with the stack loop. What follows is how they were.

### Problem

After decision 13's fused records, 39% of what CoreMark runs (as for
chips) is moving values: `local.get`, `local.set`, `local.tee`,
constants. A register machine names its operands in its instructions
(wasm3: slots and `_r0`) and does no moving of its own; but its
instructions are several WebAssembly instructions each, which breaks
fuel by the instruction and stopping at any of them (decisions 1 and 2).

### Decision

- **Forms of an i32 instruction**: its operands from the records before
  it, a local or a constant, and its result into a `local.set` after it.
  A form is a fused record: the handler of the first record of the
  sequence, the records after it kept as they are. So fuel stays exact
  (the form runs only with fuel for the whole sequence, else only the
  first instruction), and between dispatches the stack is what the stack
  machine has: snapshots, their format and moving them between builds
  and chips are as before.
- **Named by the sequence**: `get_get_add` is `local.get a; local.get b;
  i32.add`, `get_const_add_set` adds a constant into a local. The forms
  fused so far (`get_get_add`, `get_const_add`, `const_add`, `add_set`,
  …) are forms of this one rule.
- **Shapes**, each one macro: `GET_GET`, `GET_CONST`, `CONST`, `GET`
  (operand B a local), `SET` (the result into a local), and the
  three-address `GET_GET_SET` and `GET_CONST_SET`. A form is a line of
  `wm_ops.def` naming itself, its shape and its instruction; its handler
  and its pattern for the predecoder come from that line. The predecoder
  gives a record the longest form that matches.
- **Only forms the profile asks for**: a form that runs too seldom costs
  room in the loop, and on ESP32 the loop runs from flash through its
  cache. Forms with traps (division, memory) are not made; a memory
  access in a form would leave it to the plain records when not in one
  block, as `get_load` does.

### Why

The gain of a register machine is in doing the moving inside the
operation. As overlays, the forms get that gain and keep everything the
engine is for: exact fuel, stops anywhere, portable snapshots, the loop in
place as the reference, Uno untouched.

### Instead

- **Register code of its own, with maps back to the stack machine**
  (as V8's and HotSpot's interpreters deoptimize): fuel and snapshots
  kept, but two copies of every function's code in RAM and maps for every
  stop.
- **Register code as wasm3 has it**: no way back to an instruction;
  breaks decisions 1 and 2.
- **Every shape of every instruction** (wasm3 has some 500 operations):
  the loop too large for a cache of flash.

### Costs

A value cannot stay in a processor register from one form to the next
(only `tos` does); a deep expression is fused in parts, as forms are
straight sequences from their first record. Each form is room in the
loop.

### Measured

Of 63 forms tried (nine instructions in seven shapes), 18 run 0.1% or
more of the records of CoreMark or of the kernel's test programs; the
others were left out.

| | Before (decision 13) | After |
|---|---:|---:|
| CoreMark records run, as for chips | 19.5 million | 18.1 million (−7.2%), 55% fused |
| CoreMark records run, plain | 23.4 million | 22.0 million (−6.0%) |
| ESP32 CoreMark, -O2 | 15.86 | 16.44 (+3.7%) |
| ESP32 CoreMark, -Os | 13.88 | 14.09 (+1.5%) |
| Black Pill CoreMark | 7.40 | 8.05 (+8.8%) |
| Mac CoreMark, as for chips | 3091 | 3154 (+2.0%) |
| Mac CoreMark, plain | 2985 | 2968 (within noise) |

The risk, a loop too large for ESP32's cache of flash, measured with the
kernel's board checks against main (before decision 13): 19 of 19 pass,
CoreMark in the system 14.75 → 15.86, 500 round trips through a queue
97 → 56 ms, `fib(24)` 231 → 233 ms, 19 programs at once in both. The
queue's gain is more than the forms explain (it runs little of them):
the layout of code in flash, most likely.

Found on the way: a record that writes a local without touching the stack
must write `tos` too when the local is the slot under an empty stack
(`FAST_SET_LOCAL`); the spec suite hung on a loop that showed it.

**Later (2026-11-20).** Eleven more fused records by the same rule, for
moves and what takes them next (experiments.md): records run −12.4%,
ESP32 +7.7%, Black Pill +11.0%, Mac +7.5%; board checks 19 of 19.

## 15. Records in storage the processor reads, RAM for the hot ones

**Decided and built (2026-11-20).**

### Problem

A program's records take about twice its bytes again in RAM: CoreMark is
7.8 KB of `.wasm` and 16.2 KB of records. The code cache (decision 3)
keeps only what runs, but what it drops is made again at the next call:
the function is validated again for its side table entries and
predecoded, and while there is no room the module runs in place, two to
three times slower. Every start of a program predecodes every function
once to learn whether it can (277 µs for CoreMark on a Mac). Most boards
have far more flash than RAM (Black Pill 512 KB to 128 KB), and some have
PSRAM: both are read by the processor as memory.

### Decision

- **A code image**: every function's records of a module, written once
  (`wm_code_image_write`, through a write callback as snapshots are), in
  pieces, one function in RAM at a time. A header holds a format version,
  the build's tag, the module's CRC-32 and an index of functions (offset
  and cells; none for a function that runs in place).
- **The build's tag**: records hold handlers as offsets from the first
  one, branches as distances, and no pointers, so an image is valid
  anywhere in memory but only for the build that wrote it. The tag is a
  CRC-32 of the handlers' offsets, the predecoding flags and the format;
  an image of another build is refused, and the module goes on as today
  (the host writes a new image), as Android remakes its `.oat` files
  after an update of the runtime. The image is the records, then where
  each function starts, then a trailer with the header's fields and the
  CRC, so it is written in one pass, as a ZIP file's directory comes
  last.
- **Mapped** (`wm_code_image_map`): the host gives the image where the
  processor reads it, internal flash or PSRAM. A function without records
  in RAM runs from the image: no stop, no allocation, nothing made
  again. While the cache has room a function called again is copied to
  RAM (the hot ones, as ESP-IDF puts hot code in IRAM and AXFS copies hot
  pages); CLOCK drops the copy back to the image, never to nothing. The
  fast loop is the same: it reads records through `code->fast`, wherever
  that points (its machine code is unchanged, by sha, on a Mac and on
  Xtensa). A function that found no RAM even after CLOCK dropped others
  stays in the image until the host trims the cache
  (`wm_code_cache_trim`): letting the hand send such functions back to be
  copied in made them stop the loop again and again when RAM was short
  (ESP32 15.88 against 16.02).
- **Checked as a snapshot is** (decision 11): the tag and the CRC always;
  with `WM_HAS_VALIDATION` each function's records are made once more at
  `wm_code_image_map` and compared, one function in RAM at a time, so a
  broken or changed image is refused before anything runs from it. A
  record is a jump into the loop: it is never trusted unchecked.
- **Several places, by priority, are the host's**: the engine takes one
  image a module; which storage holds it, by priority as frames' stores
  are (kernel decision 10), is the kernel's.

### Why

- On the boards, records from flash cost little and RAM costs a lot:
  CoreMark −3.1% on an ESP32, −5.7% on a Black Pill, with the 16.2 KB of
  records out of RAM. A function dropped from RAM costs a few percent, not
  a factor of two or three.
- A program starts and a dropped function comes back without validating
  and predecoding again.
- Nothing changes in the loops, the records, fuel or snapshots.

### Instead

- **Records always in flash, never copied**: the most RAM saved, but the
  3–6% lost even when RAM has room for them (decision 4 keeps memory in
  one block while RAM has room for the same reason).
- **Images on storage the processor cannot read (an SD card)**, records
  read into RAM at a miss: cheaper than validating and predecoding again,
  but the module's bytes are still in RAM for loading, and checking each
  piece read costs what making it costs. Programs' bytes on such storage
  are a decision of their own, with the loader.
- **Trusting images with a CRC only**: what decision 11 rejected for
  snapshots; a record holds the handler it jumps to.
- **Images made on a computer** (as WAMR's AOT files): only for the build
  that will run them, which the computer would have to know; the device
  that runs them makes them.

### Checks

- `test/image.c`: calls from the image and copied in, through a host
  function that empties the cache, in slices of fuel through snapshots,
  and a snapshot taken running from the image gone on in an instance
  without it; an image misaligned, cut, of another module or build, and
  every word changed with its CRC made again, all refused (with
  validation). Built plain, as for chips, without validation and without
  predecoding.
- The spec suite with every module's image mapped (`WM_SPEC_IMAGE`):
  every function from the image, and copied in through a cache of one
  byte. 1243 modules, all mapped.
- Fuzzing: `fuzz_image` maps the fuzzer's bytes as the image of the
  snapshot program and runs it (CRC not checked there): plain, as for
  chips and paged, 16 million runs, nothing found.
- `test/image.c` also found that the CLOCK hand, moving to the next
  module, kept its place in the last one: modules after the first with no
  more functions were never visited, their records never dropped. Fixed.

### Measured

CoreMark, 16 220 bytes of records; on the ESP32 (-O2) the image is in an
app partition mapped as data, on the Black Pill in its last flash sector:

| | ESP32 | Black Pill | Records in RAM |
|---|---:|---:|---:|
| In RAM, no image | 16.55 | 8.08 | 16 220 B |
| From the image, no RAM for records | 16.02 (−3.2%) | 7.61 (−5.8%) | 0 |
| The image, copied into RAM | 16.55 | 8.07 | 16 220 B |
| A code cache of one byte, no image | 8.55 (−48%) | 4.46 (−45%) | 4 456 B |
| A code cache of one byte, the image | 16.28 (−1.6%) | 7.94 (−1.7%) | 4 456 B |

Starting the program (map and instantiate) on the ESP32: 32 ms without an
image (instantiating predecodes every function once); with an image 36 ms
with validation (every function made again and compared, and the CRCs),
4 ms without. On the Black Pill 68 ms without an image, 75 ms with one,
validated. Writing the image to flash: 128 ms on the ESP32, 401 ms on the
Black Pill (a byte at a time). The Uno's flash is the same
(35 512 bytes): predecoding is not built there.

## 16. Operands in slots fixed by depth, in records that overlay the stack's

**Decided and built (2026-11-21).** It replaces the stack loop and its forms (decision 14).

### Problem

After the forms (decision 14) and the moves fused with what takes them
next (experiments.md, 2026-11-20), CoreMark as for chips runs 15.9
million records for 32.9 million instructions, 2.07 a dispatch. About
31% of the records still compute nothing:

| Records that only move values or mark blocks | Share of records |
|---|---:|
| `local.get`, `local.tee`, `local.set`, constants, alone | 12.2% |
| `nop` runs (`block`, `loop`, `end`, `nop`) | 7.4% |
| Fused moves: `set_get`, `get_get`, `set_get_get`, `get_tee`, … | 11.6% |

Each fused record by the profile is a handler more in a loop that runs
from ESP32's cache of flash, and each takes one sequence only. The
operand stack itself costs on every record: `sp` moves, and `tos` is
written back whenever a record needs the slot under it.

A register machine does no moving of its own: Shi, Casey, Ertl and Gregg
(*Virtual machine showdown: stack versus registers*, 2005/2008) translated
JVM stack code to registers and ran 47% fewer instructions in 32% less
time; WAMR's fast interpreter gives operands as offsets of slots in the
frame and leaves out most `local.get`s; wasm3 names slots and `_r0`.

### Decision

- **The stack in slots fixed by its depth.** Validation knows the
  operand stack's height at every instruction; the predecoder gives each
  value the slot of its depth (after the locals), so the record of
  `i32.add` at depth 3 reads slots 1 and 2 and writes slot 1. No `sp` at
  run time. At every record boundary the frame's slots are exactly what
  the stack machine's stack holds there, so snapshots, their format,
  stopping anywhere and moving between builds stay as they are (decision
  2 and 11): what changes is how a record finds its operands, not where
  they are.
- **Copy propagation over the overlays.** As forms are (decision 14), a
  register record is the first record of a sequence, the records after it
  kept as they are. An operand that is a local or a constant is named
  directly (`L3`, `#5`), not copied to a slot first; the `local.get`,
  `local.set` and constants it absorbed are overlaid, still there for a
  stop or a short budget of fuel (then only the first record runs, as
  now). Fuel stays exact: a sequence runs only with fuel for all of it.
- **Operand kinds by shape, not by every combination.** A handler per
  operation and shape (`slot, slot`, `slot, local`, `local, const`, …) as
  wasm3 has them; the shapes made are the ones the profile asks for
  (decision 13), the others reading operands through one general
  decoder. Markers (`nop` runs) with no stack effect are skipped by the
  record before them, which carries the fuel they cost.
- **A loop of its own.** The register loop is a variant of the fast loop
  chosen by `WM_FAST_LOOP` (decision 13); the loop in place stays the
  reference and the stack loop stays for builds and boards where it wins.

### Why

- Fuel, stops at any instruction and portable snapshots are what the
  engine is for; with slots fixed by depth they cost nothing, because the
  frame at a record boundary is the stack machine's state, not a map of
  it (decision 14 rejected maps).
- The moves and the stack pointer are the work left that every processor
  sees. The fused moves took 12.4% of the records for +7.7% on the ESP32;
  half of the 31% left would be about +10% there, the bar below.
- Records grow (operands in each), but decision 15 lets a board keep them
  in flash, and RAM holds the hot ones.

### Instead

- **More fused records by the profile**: done first (2026-11-20), the
  baseline this decision must beat: eleven records took 12.4% of the
  records, ESP32 +7.7%, Black Pill +11.0%. What is left is spread over
  more sequences, each a handler more.
- **Register code with maps back to the stack machine** (V8, HotSpot):
  rejected in decision 14; two copies of every function and maps for
  every stop.
- **Stack caching in more registers** (Ertl's dynamic stack caching, a
  second `tos`): each handler in several states, the loop several times
  larger; on Xtensa `tos` alone cost 0.5%.

### Risks

- The loop larger for ESP32's cache of flash: the kernel's board checks
  (a queue of 500 exchanges) are the guard, as for decision 14.
- Records with operands are larger: RAM for the code cache up, until a
  board maps code images.
- `tos` goes: on the Mac it gave 7.6%; slots fixed by depth must make that
  up first.

### How it is decided

An experiment first, kept out of `main` until it wins, against the build
with the fused moves (ESP32 17.83, Black Pill 8.96, Mac as for chips
3342): the register loop
for i32 arithmetic, comparisons, branches, loads and stores, locals and
constants, every other instruction through the stack records. Kept only
if CoreMark gains at least 10% on the ESP32 and the Black Pill, loses on
no machine (the Mac too), the board checks pass, and the Uno does not
change. Either way it goes into experiments.md with its numbers.

### Measured: the prototype

A prototype (experiments.md, *A register loop, as a prototype*) is above
the bar on every machine: CoreMark +16.2% on a Mac, +17.3% on an ESP32
(-Os +35.8%), +12.4% on a Black Pill, against the fused moves; records
6% smaller. It is an upper bound: fuel one a record, no snapshots,
memory in one block only.

### What the exact version needs

- **Fuel by the instruction, charged by the segment.** A segment runs
  from a label, a call or a branch to the next; the translator knows how
  many instructions it holds, and its first record takes them all, as
  fuel metering by basic blocks does (wasm-instrument's gas, wasmtime's
  fuel at block heads). With too little fuel for the whole segment the
  call goes on in the loop in place from the segment's first instruction,
  where the frame is the stack machine's, and stops exactly where the
  fuel ends. One check a segment instead of one a record.
- **Stops only where the frame is the stack machine's.** Fuel (in place,
  above), a yield after a host function and a call into a function
  without records come at calls or labels, which flush every pending
  value. So snapshots stay as they are, taken there.
- **Paged memory.** A TLB miss inside a segment has values pending:
  either each access record keeps the list of what is pending there (a
  small deopt map, as V8 keeps for its stops), or a paged memory runs on
  the stack loop. The second needs both loops in the firmware and code
  dropped when a memory leaves its block.
- **Positions of traps** for traces: the translator run again for the
  function that trapped, to find the instruction of the record.

### Measured: built

Against the stack loop with the fused moves (main before it), the same
CoreMark:

| | Stack loop | Register loop |
|---|---:|---:|
| ESP32 -O2 | 17.83 | 23.72 (+33%) |
| ESP32 -Os | 15.40 | 20.22 (+31%) |
| Black Pill | 8.96 | 11.49 (+28%) |
| Mac, no fuel | 3390 | 3882 (+14.5%) |
| Mac, slices of 10 000 (the kernel's) | 3337 | 3638 (+9.0%) |
| CoreMark's records | 16 220 B | 17 028 B |
| The loop's machine code, Xtensa -O2 | 11 772 B | 6 608 B |
| Uno flash | 35 512 B | 35 512 B |

The kernel's board checks on the ESP32, 19 of 19: CoreMark in the system
17.51 → 22.10, `fib(24)` 225 → 158 ms, 500 round trips through a queue
50 → 50 ms, programs at once 19 → 18. The one program fewer: about 600
bytes more a program, of records (a call and a branch hold their top and
targets) and of tails; the next step is records of branches without the
cells they do not need.

Fuel: CoreMark counts the same 32 876 269 instructions as the stack loop in
slices of 7, 1000 and 10 000. The spec suite in every build (paged and
swapped too), the wasm-rtos kernel's 86 tests (paged too), snapshots
between builds and `test/fuel.c` pass.

### Checks

The ones every loop has: the spec suite in every build, `test/fuel.c`
(fuel exact at every instruction), snapshots between builds and loops
(taken in the register loop, read back in place), `fuzz_diff` comparing
the register loop with the loop in place, the kernel's tests.

## 17. Frames written ahead of need, between runs

**Decided and built (2026-11-21).**

### Problem

When RAM is short, the kernel takes the block of a task that sleeps out
of RAM whole (`wm_memory_block_out`): every frame of it written there and
then, while the task that needs the room waits, and with it the whole
system. A memory of two pages is 32 frames: 13 ms through a compressed
store on an ESP32 (421 µs a frame), and tens of milliseconds to an SD
card. The time to write them was there before, while nothing ran.

### Decision

- **`wm_memory_clean(memory, &written)`** writes one more frame to the
  pager's storage and keeps it in RAM, for the host to call between runs,
  one frame at a time, as Linux writes dirty pages back ahead of need:
  - for a memory in one block, the next frame not copied since the memory
    last could change, the copies made in order from the first frame;
  - for a paged memory, the next dirty frame, which is clean then (out of
    the TLB, so the next store marks it dirty again);
  - a frame all zero is not written; its slot goes (decision of 2026-11-21
    on frames of zeros).
- **A memory in one block keeps no marks of its own stores**, so it counts
  what may change it, `changes`: a call into its instance (`wm_call`), a
  call from one instance into another's function (in both loops), a run
  resumed (every instance with a frame on the stack), a host write
  (`wm_memory_write`, `fill`, `copy`, `pointer`), growing, a snapshot
  restored into it, going back into one block. The copies hold while
  `changes` is what it was when they were made; then `wm_memory_block_out`
  writes only the frames past them, often none.
- `wm_memory_data`'s pointer is for reading: a host that writes a memory
  with a pager goes through the functions that count.

### Why

Linux's flusher threads and kswapd write dirty pages before the memory
is needed, so that reclaim finds clean pages it can drop at once; macOS
and Windows (the modified page writer) do the same. Here the kernel knows
when a task will not run for a while, which no counter of touches can
tell, and it has idle time between the tasks' wakings.

Counting changes instead of marking frames keeps a memory in one block at
full speed: one compare more per call between functions (two loads of
instances already at hand), nothing per access.

### Checks

`test/clean.c`: a block copied ahead leaves RAM with no write and reads
back as it was; half copied, only the rest is written; after a run of its
code, its code called from another instance, a host write, growing it, a
host pointer into it, or a run resumed after the copies were made, it is
written again and reads back as changed. Taking out any one of the counts
in a call, a call between instances (each loop) or a resume makes its
check fail. A paged memory's dirty frames come out clean once each, leave
RAM with no write, and a store marks one dirty again. Frames of 256 B,
4 KiB and 64 KiB, and the loop in place.

## 18. Records in an area of their own, moved together when it has holes

**Proposed (2026-11-22).**

### Problem

On a Black Pill (STM32F411, 128 KiB of RAM) the system checks' CoreMark
ends with "exhaustion: out of memory" while the board has room for it.
Measured with the allocator wrapped (the board's `malloc`, `realloc` and
`calloc` reporting what they refuse):

| | bytes |
|---|---:|
| heap at the start of the checks | 110 592 |
| free after CoreMark is loaded (memory 64 KiB, stack 8 KiB, module, kernel) | 31 692 |
| CoreMark's records, all of them | about 15 300 |
| refused: `realloc` to 4 096 for a function's records | |
| free at that moment, in pieces | 9 896 |

The memory is there, in holes. Every allocation of the engine shares one
heap: the program's memory (one block of 64 KiB), its stack, the module,
the records of each function, a function's tail (what the loop in place
needs inside a segment), and the translator's work: its state, its
arrays, and the records it grows by doubling (`realloc` 1, 2, 4 KiB).
Records live short and come and go in any order (the code cache drops
them by CLOCK and makes them again), between blocks that live long, so
the heap ends in pieces none of which takes the next function. Dropping
more code does not help: a dropped function leaves a hole where it was.

Before the register loop the same CoreMark ran on this board (2026-11-12);
its translation now takes more at once (decision 16).

### Decision

**1. An area of the engine's own for records** (`wm_code.c`).

- **Chunks.** The area is a list of chunks, each from the code allocator
  (`wm_set_code_allocator`, or the engine's), with a header of 16 bytes
  (24 with 64-bit pointers): next, size, top, live. Records of one
  function lie in one chunk. A new chunk takes what the request needs,
  at least half of what the area holds already and at least 256 bytes:
  chunks stay few, as a vector grows, and the area does not become small
  pieces among the heap's again (a chunk cut to each function would).
- **Only what is needed stays.** The unused top of a chunk is given back
  (`realloc` down) once it is more than a quarter of the area and more
  than 256 bytes, and all of it at once when the heap is short (memory
  before code, below): room the area holds back never keeps memory from
  anything else.
- **A function's records are a span**: its `WmCode` (`fast`, `own`,
  `fast_cells`) already says where and how long; no header per span.
- **Allocation is a bump** at a chunk's top: the last chunk first, then
  any with room at its top.
- **Dropping a function leaves a hole**, counted per chunk (`dead`).
- **Compaction** when a request finds no top with room but the area has
  holes enough: the spans of each chunk slide down over the holes
  (`memmove`), in address order (the codes of all modules sorted by
  `fast`), and each moved function's `fast` and `own` are set to its new
  place. A function pinned (on a stack: `pin_stacks`, and the one being
  made) does not move; spans after it slide up to it. Spans may also move
  into an earlier chunk with room, so the last ones empty.
- **Empty chunks go back** to the allocator at once; a chunk is cut to its
  top (`realloc` down) only when it has no pinned span: an allocator may answer a smaller size with a new address
  (the kernel's is its own), and then every span of the chunk is moved
  with it, which only unpinned spans may be.
- **Records need nothing changed when they move**: handlers are offsets
  from the first, branches relative, calls by function index
  (`inst->funcs`), so a function runs wherever its records are (a code
  image already runs them from flash, decision 15).

What points into records and how each stays right:

| Holder | Kept right by |
|---|---|
| `WmCode.fast`, `own` | compaction sets them |
| a frame's return (`WmFrame.pc`) | its function is pinned (on the stack) |
| a stopped run (`rt->saved.pc`) | `saved.func` pinned while suspended |
| the function calling a host (`rt->caller`) and the nested callers | pinned while `rt->nesting` |
| the loop's own `ip` | only inside a run, whose function is on the stack |
| a code image (`mapped`) | not in the area: never moves |
| tails (`WmTailEntry`) | cell indices, not addresses |
| the profile (`WM_PROFILE`) | counts by record kind |
| writing or checking a code image (`wm_code_image_write`, `_verify`) | reads a function's records right after making them, with no request to the area between |

- **Pinning counts.** A function's `pinned` becomes a count: the area
  compacts from inside code that pinned the stacks already (making a
  function, giving the heap room), and an inner unpin must not unpin the
  outer.
- **A mode that moves always** (`WM_CODE_MOVE_ALWAYS`, tests only): every
  request to the area moves every unpinned span to a new chunk and fills
  the old place with a pattern, so a pointer into records kept anywhere
  they may move fails at once under AddressSanitizer, not on a board a
  week later (the classic Mac OS's bug of dangling pointers into blocks
  that moved).

**2. Translation straight into the area, at a chunk's top.** The
translator writes cells at the top of the chunk with the most room; when
that runs out it asks the area for more, which may compact (its own
growing span moves too: the translator takes its `cells` back from the
area after every request) or take a new chunk of twice what it has
written (one copy). At the end the span is cut to its count. No `realloc`
chain in the shared heap, and no second pass.

**3. Tails** (already measured on the board, part of this work): a
translation only for a tail keeps the last 256 cells in a ring (1 KiB;
it reads back no more than the last record, its cells are let go), and
making a tail drops other code and tries again when the heap refuses it,
as records do.

**4. Memory before code.** `wm_code_drop_one`, which the memory calls
when the heap refuses a frame or a block, gives the heap memory back now,
not a hole in the area: it drops by CLOCK until a chunk empties (or the
last chunk can be cut by what was asked), compacts, and frees it. 1 when
the heap got something back, 0 when nothing could go.

**5. Accounting stays**: `wm_code_cache_bytes` counts the records as now;
`wm_code_area_bytes` (new) the chunks, holes and tops included;
`wm_code_cache_limit` limits the records.

### Why

- Records are what an engine can move cheaply: no pointers inside, one
  owner, the code on the stacks known. This is how mature code caches
  keep their memory whole: V8 compacts its code space (with relocation
  information, which records here do not need), HotSpot keeps compiled
  code in a heap of its own and flushes the cold; the Memory Manager of
  the classic Mac OS compacted relocatable blocks behind handles, and
  zsmalloc compacts zram's pages in Linux. `WmCode` is the handle.
- Short-lived blocks apart from long-lived ones is the rule that keeps a
  heap whole; the program's memory and stack, which live as long as the
  program, stay in the shared heap, the code that comes and goes leaves
  it.
- Nothing changes while a program runs: the same records, the same loop.
  The cost is a `memmove` when a request would otherwise fail.

### Instead

- **A better allocator in the port (TLSF, size classes).** Less
  fragmentation in general, but short and long lives still mix in one
  heap; and the engine must work on the allocator a board has.
- **Counting the records first, then translating into an exact span.**
  No compaction, but the translation twice; and a span of the exact size
  still needs a hole that large.
- **A fixed region for code.** Simple, but its room sits idle when there
  is little code and is missing when there is much; the program's memory
  could not have it back.
- **Running a function in place when its records find no room.** A
  guarantee for code larger than RAM altogether, slower for that
  function: worth having, as its own decision (19), after this one.
- **Smaller cells.** Saves room everywhere, costs speed in the loop.

### Costs

- Flash: the area and compaction, an estimated 1–2 KiB on Xtensa and
  Cortex-M (measured with the work); nothing on AVR (no predecoding).
- RAM: 16 bytes a chunk; a top not yet used in the last chunk, given back
  when the heap needs it.
- Time: a compaction moves at most the area's live records (15 KiB for
  CoreMark: about 0.1 ms on a Black Pill); translation as now.

### Checks

- `test/area.c`, under AddressSanitizer:
  - holes: functions filling chunks, every other dropped, a function
    larger than any hole and smaller than their sum is made, by
    compaction, in no more memory;
  - a function on the stack keeps its address while a host function it
    called makes another module's code and compacts (its records' address
    before and after the import), and the run goes on;
  - a translation that outgrows its chunk while it runs (chunks of 256
    bytes) is moved by the compaction it asked for and ends right;
  - memory before code: `memory.grow` by more than the heap has is done
    once chunks are freed, and the area is smaller after;
  - an allocator that answers every smaller size with a new address: a
    chunk with a pinned span is not cut, one without is, its spans moved;
  - `wm_code_cache_bytes`, `wm_code_area_bytes` and the heap agree after
    each step; everything given back at the end.
- The spec tests with a code cache of almost nothing and chunks of 256
  bytes (records dropped, made and moved all the time), in the fast loop,
  paged and swapped; fuel exact at every slicing (`fuel (as on chips)`);
  the snapshot tests; the fuzzers' finds.
- The loop's machine code unchanged (its hash, as `quick.sh` checks).
- Boards: the Black Pill's system checks all pass, CoreMark in them
  included; ESP32 19/19, programs at once not fewer than 18, CoreMark not
  lower; Mac CoreMark not lower.

### Work, all of it

| # | What | Where |
|---|---|---|
| 1 | The area: chunks, bump, holes, compaction, freeing, `wm_code_area_bytes` | `wm_code.c`, `wm_internal.h`, `wm.h` |
| 2 | Translation straight into the area | `wm_fast.c` |
| 3 | Tails: the ring and the room (done in the branch) | `wm_fast.c` |
| 4 | Memory before code gives the heap memory | `wm_code.c`, `wm_memory.c` |
| 5 | Code images copied into RAM go into the area | `wm_code.c` |
| 6 | `test/area.c`, spec runs under pressure in `check.sh` and CI | tests, tools |
| 7 | Boards, `docs/experiments.md` with the numbers, README, CHANGELOG | |

## 19. WASI without files in the interpreter

**Decided and built (2026-11-22).** Part of the operating system's
decision 15 (each layer holds what is its own).

### Problem

WASI preview 1 is a standard for WebAssembly programs, not for one
operating system, yet its calls lived in the kernel: the layouts of
`iovec`, `subscription` and `event`, the error numbers, both namespaces,
the ENOSYS answer for calls a build leaves out, about 400 lines. Anyone
embedding the interpreter without the kernel (a mini OS of the
interpreter and the devices, a board with no scheduler) had none of it,
so a program built with a WASI C library did not even link there.

### Decision

- **`source/wm_wasi.c` and `wm_wasi.h`**: the calls that need no file
  system: `clock_res_get`, `clock_time_get`, `sched_yield`,
  `poll_oneoff` (clocks sleep, file subscriptions are ready at once),
  `fd_write` to the standard streams, `fd_read` of an empty standard
  input, `fd_fdstat_get`, `fd_close`, `fd_seek`, `fd_prestat_*`,
  `args_*`, `environ_*` (none), `random_get`, `proc_exit`. Both
  namespaces, `wasi_snapshot_preview1` and `wasi_unstable`.
- **What the calls mean on a device is the host's**, in a `WmWasiHost`
  of plain functions: the clocks, sleeping and yielding the caller (a
  host with tasks blocks only the task; a host without waits there),
  where output goes and what writing another fd answers, the arguments,
  random bytes (NULL: a small generator of its own, not for secrets), and
  the trap `proc_exit` ends with.
- **`wm_wasi_resolve_absent`**: any other WASI call links, made to the
  type the program declares, and returns ENOSYS, so a program that only
  might call it still loads.
- A host with files answers the file calls itself first and asks this
  module for the rest, as the kernel does.
- Memory goes through `wm_memory_read`, `wm_memory_write` and
  `wm_memory_pointer`, so the calls work in a paged memory too. A range
  outside the memory answers what it always did: EFAULT, or a trap for
  the calls that always trapped.

### Why

Every engine that runs WASI programs keeps the standard's part apart
from what a platform gives it: wasm3's `m3_api_wasi.c` and WAMR's
`libc-wasi` sit beside the interpreter, and the host only supplies the
clock, the output and the files. Here the kernel was the only host, so
the line was never drawn.

The calls answer byte for byte what the kernel answered: the same
checks in the same order, the same errors, the same generator.

### Checks

`test/wasi.c`, the module alone with a host of a few functions, in a
memory of one block and an always paged one: both buffers of an
`fd_write` and the count, another fd answering the host's errno, a bad
buffer writing nothing; `clock_time_get` through `wasi_unstable`, a
clock that is not there, a result past the memory; arguments; random
bytes, and past the memory a trap; `poll_oneoff` on one clock sleeping
5 ms; `proc_exit` ending with the host's trap and its code; two file
calls nobody answers giving ENOSYS. The kernel's suite runs through it
unchanged (1734 checks).

## 20. A heap of the engine's own: TLSF, and code from the other end

**Decided (2026-11-22).** The user: «сделаем щас… как лучше правильно в
целом по скорости, стандартам и как делают другие».

### Problem

On the Black Pill, CoreMark in the system runs out of memory with enough
of it free: 3 to 12 KB free in a 110 KB heap, in pieces smaller than the
2.6 KB chunk the code area asks for (docs/experiments.md, "Records in an
area of their own"). The C library's allocator mixes what never moves
(programs' memory, stacks, the kernel's objects) with what the engine can
move (records, decision 18) and with short-lived buffers, so the holes
the code area leaves are taken by blocks that stay, and the area cannot
grow even after it compacts. Its time per call is not bounded either,
and it differs on every platform (newlib, ESP-IDF, glibc, Emscripten).

### Decision

- **`source/wm_heap.c`, `wm_heap.h`**: an allocator over one block of
  memory the host gives (`wm_heap_new(memory, bytes)`), the same on every
  platform, used through the allocators the engine already takes
  (`wm_set_allocator`, `wm_set_code_allocator`). Optional: a host that
  keeps its own allocator changes nothing.
- **TLSF** (two-level segregated fit): free blocks in lists by size, a
  first level by power of two and 16 classes in each, found through two
  bitmaps; allocation and freeing in constant time, a block split on
  allocation and merged with free neighbours on freeing (boundary tags).
  Good fit: a request takes a block of its class or the next one up.
- **Code from the other end.** Allocations that the engine can move (the
  code area's chunks, through `wm_heap_code_allocator`) are cut from the
  top of the highest free block that fits; everything else from the
  bottom of the block TLSF finds. What moves gathers at the top, what
  stays at the bottom, and the area's compaction then frees one piece at
  the boundary instead of holes between blocks that stay. Finding the
  highest block walks the free lists: chunks are few and large, so this
  is rare; ordinary allocations stay constant time.
- `realloc` grows into a free neighbour and shrinks in place, splitting
  off the rest; otherwise it moves, from the same end.
- `wm_heap_stats`: bytes free, the largest free block, bytes used, for
  hosts and tests.
- One thread at a time, as the engine; interrupt handlers do not allocate.

### Why

TLSF (Masmano, Ripoll, Crespo, Real, 2004) is the allocator real-time
systems use where time per call must be bounded and fragmentation low:
NuttX offers it as its heap, Zephyr's sys_heap is a near relative
(buckets by power of two, constant time), and WAMR's runtime has its own
heap for the same reasons; FreeRTOS's heap_4 is first fit
with merging, slower and more fragmented. Measured studies give TLSF
fragmentation as low as the best general allocators' (Doug Lea's) at a
fraction of their worst case time.

Keeping what moves apart from what stays is how compacting systems avoid
holes: managed runtimes put movable objects in their own spaces, and the
two-ended heap of many embedded systems grows fixed data from one end and
transient data from the other.

### Instead

- **A fixed region for code**: simple, but its size is a guess: too
  small and code is dropped, too large and programs lose memory.
- **Pages of one size for everything** (frames, as Linux gives memory):
  no external fragmentation at all, but stacks and chunks would need
  rework; after 1.0, on top of this heap.
- **Running from bytecode when records do not fit**: keeps calls from
  failing but slow; it stays the fallback when memory is short in fact.

### Checks

`test/heap.c`: blocks of many sizes allocated, freed in random order and
merged back to one; `realloc` in place and moving, contents kept; code
allocations above all others; the Black Pill's pattern (programs, stacks,
chunks) leaves the free memory in one piece after the area compacts.
Boards: the Black Pill with the system's memory from `wm_heap`, CoreMark
in it. Larger tests later (fuzzing the allocator, every platform).

### Work, all of it

| # | What | Where |
|---|---|---|
| 1 | This decision | docs |
| 2 | `wm_heap.c/.h`, TLSF, high end, stats, allocator adapters | source |
| 3 | `test/heap.c`, `check.sh`, API list | test, tools |
| 4 | The kernel takes code from the high end when the heap is in use | wasm-rtos |
| 5 | Black Pill on `wm_heap`, CoreMark measured, experiments.md | port |


## 21. A function runs in place by itself: when its records find no room, and when the host asks

**Decided (2026-11-23).** The user asked for the second case: «чтобы
если задача была типа не важной или idle подобной ее можно было чисто
так выполнять», with one API the same on every board, the Uno included,
changeable while the program runs.

### Problem

1. **A call fails for want of records.** On the Black Pill with
   `wm_heap` at 104 KB (decision 20, docs/experiments.md "The engine's
   heap on the Black Pill"), CoreMark is predecoded at load, and during
   the run a function's records find no room once the program's 64 KB
   memory, its 8 KB stack and the other functions' records are in. The
   code cache drops what it can (`wm_code_drop_one`, on every allocation
   path already), but the code left belongs to the functions on the call
   stack, so `wm_code_load` returns "exhaustion" and the call fails. The
   choice between the register loop and the loop in place is made per
   module at load, not per function when room runs out.
2. **Every task's code costs the same.** A task of no importance (a
   kernel's idle task, a background job) makes records like any other:
   it takes memory from the code cache and time to translate, and can
   push out the records of tasks that matter.

### Decision

**1. A function whose records find no room runs in place, by itself.**
`wm_code_load` failing with "exhaustion" is no longer the call's end:
the function runs in the loop in place, over the module's bytes, with
the side table entries of that function only (`wm_code_side`), while the
other functions keep their records. The two loops already meet inside
one function (`mixed`: fuel ending inside a segment, a page still being
read, a snapshot); this adds the whole function as the unit. A call out
of it goes to the register loop when the callee has records, and back.
Only when even the side table entries find no room does the call fail.

**2. One bit on the runtime: whether its calls may make records.**

```c
/*
 * Whether calls on this runtime may make records (decision 21); 1 by
 * default. With 0 they use the records other runtimes made and run the
 * rest in place, taking no memory and no time from the others for code.
 * The same results and fuel either way. Can change at any time, also
 * from a host function or between slices of a suspended call; takes
 * effect at the next call of a function without records. Does nothing
 * in builds without predecoding, where everything runs in place.
 */
void wm_set_makes_code(WmRuntime* runtime, int makes);
```

The bit is read in one place, where a function without records is about
to get them (`wm_code_load`): there, "not allowed" and "no room" take
the same branch to the loop in place, except that "not allowed" never
drops others' code to make room. The name may change before the API
list is frozen (the user: «оставим как есть пока»).

**3. Back to records on resume (second step).** A function running in
place when the bit turns to 1 keeps running in place until it returns;
a task whose `main` is an endless loop would stay slow. On resume after
a slice, the engine moves the stopped function to its records when the
bit is 1 and they fit, with the position mapping snapshots already use
(`to_record`, wm_snapshot.c). Same fuel, same results.

**4. The kernel: idle does not make code.** One line where the
scheduler starts a slice (sched.c, beside `wm_set_fuel`):

```c
wm_set_makes_code(task->wasm_runtime, task->priority > OS_TASK_PRIORITY_IDLE);
```

There it follows every change of priority by itself: `os_task_set_priority`,
priority inherited through a mutex (an idle task holding a mutex a high
task waits for gets records while it holds it, which is what inheritance
is for), and a restored snapshot.

**Uno.** `WM_PREDECODE 0`: the same function with an empty body; the
kernel's line is the same. Nothing else changes there.

### Why

Engines with two tiers run each function in one of them and move
between them: the JVM and .NET run a method interpreted until it earns
compiled code, can be told to stay interpreted (`-Xint`, per method in
.NET), and move a running method between tiers in the middle (on-stack
replacement, as JavaScript engines do too). Our register loop is the
upper tier; the loop in place is the lower one, which also needs almost
no memory. What is new here is only who decides: memory (case 1) and
the host (case 2), with mechanism in the engine and policy in the
kernel, as everywhere else.

### Instead

- **A mode with three values** (fast / shared / in place, with a getter):
  "fast" is just the default, "always in place" is only for tests, which
  have the build without predecoding; the host knows what it set.
- **No API: the kernel gives the idle task a code allocator that refuses**:
  the engine answers a refusal by dropping others' code
  (`wm_code_drop_one`), the opposite of what is wanted; it must know
  "not allowed" from "no room".
- **Per module at load, as now**: one large function forces the whole
  module in place (Black Pill at 94 KB: 2.52 for all of CoreMark).
- **A budget of bytes per runtime**: wider, but needs counting records
  per runtime while they are shared between them; only 0 or "as memory
  allows" is needed now.

### Checks

- The same module in the three ways (records, every function in place
  by the bit, records refused at random by a test allocator) gives the
  same results and **the same fuel to the instruction**, also with a
  snapshot in the middle restored the other way; the spec tests run with
  records refused (`check.sh`).
- With the bit 0, `wm_code_cache_bytes()` does not grow and others'
  records stay.
- A call whose records find no room goes on in place (test allocator;
  Black Pill CoreMark at 104 KB, measured).
- Step 3: a task whose bit turns to 1 in the middle of an endless loop
  speeds up, the fuel the same.
- The Uno builds the same kernel line; flash grows by no more than a few
  bytes (AVR size check).

### Open

- Frames: the loop in place and the register loop must agree on a
  frame at a call between them; `mixed` does so inside one function, to
  check for calls both ways before building.
- How much the side table entries of one function take, against its
  records (to measure: CoreMark, the largest functions).

### As built

- A function in place by itself keeps its side table in its tail
  (`wm_reg_side`), without the translator's entries; they are made into
  the same tail when part of it later runs inside the register loop, so
  frames pointing into its side table stay valid. A function without
  branches gets one empty entry, so such a frame never has `st` NULL.
- The frames answer the open question: the register loop's slots are the
  stack machine's (decision 16), so a call between the loops needs no
  conversion; a return reads its caller's frame (`st` NULL: the register
  loop) and goes on in that loop. One test more per return in the
  register loop: Mac CoreMark ±0 (0.333 against 0.336 ns per
  instruction, within the runs' spread).
- A call from a function in place to one without records stops where
  making room is safe (as the register loop does, `wm_code_stop`), and
  there it gets them or runs in place too.
- `memory.grow` and the misc instructions in the loop in place now name
  their function as the caller (`WM_TRACKS_CALLERS`), as the register
  loop does: the cache could otherwise let its side table go meanwhile.
- Uno: flash 35 644 B against 35 688 B before, RAM the same.
- Checks: `test/inplace.c` (the three ways, sliced, snapshots changing
  the setting in turn, a loop that never calls moving to its records);
  spec with `-DWM_SPEC_IN_PLACE=1` and `=2`, also paged with code always
  moved, in `check.sh` (ASan only: UBSan's interpreter predecodes nothing).

### Work, all of it

| # | What | Where |
|---|---|---|
| 1 | This decision | docs |
| 2 | Function in place when records find no room; calls between the loops | source |
| 3 | `wm_set_makes_code`, the bit in `WmRuntime`, the API list | source, docs |
| 4 | Tests: three ways the same, fuel, refusing allocator, spec with refusals | test, tools |
| 5 | Back to records on resume | source, test |
| 6 | The kernel's line, a kernel test with an idle task | wasm-rtos, tests |
| 7 | Black Pill CoreMark at 104 KB, ESP32 unchanged, experiments.md | port |

### Later (2026-12-04): no room at load is the function's too

The case "Instead" turned down came back by another door. Predecoding
a module makes every function's records once at load to see that they
can be made (`wm_fast_predecode`), and "exhaustion" there set the
module's result: the whole module ran in place for good. On an ESP32
an Arduino sketch (Adafruit ST7735 graphicstest) asks for 128 KiB of
memory, made in frames when the heap has no such block; the heap left
had no 22 KB run for `printf_core`'s records, so every function ran in
place: 1.37 µs an instruction against 0.05 in CoreMark.

- **"Exhaustion" at load marks the function, not the module**
  (`WmCode.unchecked`, a byte in padding on 32 and 64 bits, not there
  without `WM_PREDECODE`); the module stays predecoded. Other errors at
  load still settle the module: they are about the module or the
  build, not the heap of the moment.
- **Its side table entries stay in the module's table**, counted from
  the function's first as `wm_code_side` gives them: its tail points
  there (`wm_reg_tail_free` leaves them), and its records are made from
  them. So it runs in place, and its records are tried at a call, with
  no heap for entries and no validating again: on that ESP32 the heap
  left had 10 KB in one piece, and making them again needed 16 KB. The
  module's table is kept only when a function is marked, as a module in
  place keeps it.
- **At a call** its records are made as for any function the cache let
  go; if they cannot be, for any reason, the call goes on in place as
  in point 1 (`wm_code_load` answers "exhaustion" for it).
- **Refused there too, it runs in place for good**, as HotSpot leaves a
  method it could not compile (`unchecked` 2). Trying at every call
  translated `printf_core` almost to its end and gave it up, 16 times
  at the start of graphicstest on an ESP32: 3.3 s. Waiting for memory
  to come back instead was measured and turned down: the engine frees
  something thousands of times a run, so "freed since" tried every
  time; "the code cache gave a chunk back" tried twice (1.2 s) for a
  counter and a test at every call. A function that did not fit at
  load nor at a call is too large for this heap; the others keep point
  1's way. graphicstest to its end 30.7 → 27.3 s, its wasm 10.7 → 7.5
  s; +4 bytes on a Cortex-M4.

Measured on an ESP32 (graphicstest, the time of the first fill and the
example to its end):

| | First fill | Example, about |
|---|---:|---:|
| Before | 321 ms | 52 s |
| Now | 133 ms | 28 s |
| Before, with a compressed page store | 329 ms | 76 s |
| Now, with it | 147 ms | 34 s |

A loop of fills alone: 1.37 µs → 0.18 µs an instruction. Board checks
27/27, CoreMark 22.37 (22.35 before). Size: Cortex-M4 -Os +152 B,
Xtensa -O2 +324 B, AVR the same (37 428 B). Check: `test/inplace.c`,
a module loaded with records refused runs predecoded, its functions in
place while refused (whole, in slices through snapshots, one without
branches), from their records once they fit: the same results and fuel.

## 22. One description of WebAssembly's instructions

**Decided (2026-11-23).** The user: «пусть все опкоды и тд все что
касается wasm операндов и тд будет в одном файле defs так же проще искать
а не бегать по файлам», and the firmware smaller, the code clearer, not
slower.

### Problem

What the engine knows about an instruction is written in six places, each
its own way: the validator's switch (`wm_module.c`), a table of 128 bare
numbers (`wm_numeric`), the loop in place's dispatch and switch, the
translator's `step()` and its switch (`wm_fast.c`), the shared helpers'
switches (`op_i32`, `op_i64`, `op_float`: 82 cases), and constant
expressions (`wm_instance.c`). Two `.def` files hold parts: the i32
operations (`wm_ops.def`) and the register loop's records
(`wm_records.def`). Adding or checking an instruction means visiting all
of them; reading the immediates of one is written four times. The
numeric instructions' types were 128 bare numbers, the accesses' two
tables of 23 more.

### Decision

**One file, `source/wm_defs.def`**, in parts, included with the
kinds a reader needs defined (X-macros, as now):

1. **WebAssembly's instructions**, one line each, in opcode order:
   `WM_OP(0x6A, I32_ADD, i32_add, NONE, I32_I32__I32, a + b)`: opcode,
   names, what immediates follow, the signature (operands, results), and
   for the i32 instructions both loops share, the expression. The `0xFC`
   instructions the same way (`WM_OP_FC`). What `wm_ops.def` holds now
   becomes this part's last column.
2. **The register loop's records** (what `wm_records.def` holds now),
   after it: the engine's own instructions, made from the first part.

**Made from it**, replacing what is written by hand:

- `WM_OP_*` and `WM_FC_*`: every opcode by name, used where instructions
  are read (the validator, both loops, the translator, constant
  expressions): `case WM_OP_END`, not `case 0x0B`.
- `wm_numeric` (the numeric instructions' types) and the two access
  tables (the validator's, the shared helpers'), from the lines.
- The translator's choice of records for i32 accesses, from their list.
- The profile's names (`tools/profile.py`).

**Not changed:** the two loops' hot code. Their dispatch is made from the
same lines, but each handler stays what it is now; their machine code is
checked against the last commit's (decision 13, `SHA=1`) and must not move
unless a measurement says it is faster.

### Why

The engines that last describe their instruction set once: WABT
(`opcode.def`: opcode, names, signature, immediates), V8
(`wasm-opcodes.h`, `FOREACH_*_OPCODE` with signatures), SpiderMonkey
(`WasmConstants.h`, `FOR_EACH_*`), WAMR (its opcode tables). One line per
instruction makes the instruction set readable as a list, and the
compiler checks what a person used to check by eye.

### Instead

- **Only moving the two `.def` files into one**: easier to find, but the
  six places stay; little gained.
- **Generating C from a script**: the user wants no tools on the computer,
  and X-macros need none.
- **One reader of immediates for the validator, `step()` and the loop in
  place**: each reads them for its own end (checking, counting cells,
  running), so one reader would branch on what it is for; left as is.
- **The validator's simple instructions through a signature**: they are
  already (numeric through `wm_numeric`, accesses through their table);
  what stays written out is control, locals, calls and tables, as in
  every engine.
- **The loops' handlers made from the table too**: their hot code is tuned
  by profile (decisions 13, 14); a generic handler would be slower.

### Checks

spec in every mode `check.sh` runs; the loops' machine code unchanged
(Mac, Xtensa); flash on AVR, M4, Xtensa against main; CoreMark on a Mac,
ESP32 and Black Pill against main. Kept only if smaller and not slower.

### As built

- 184 opcodes and 18 after `0xFC`, each once (checked: no gaps from 0x28
  to 0x3E and 0x45 to 0xC4, no repeats); the generated tables equal the
  numbers they replace byte for byte.
- Offsets into the tables use unsigned bases (`WM_FIRST_ACCESS`,
  `WM_FIRST_NUMERIC`): with the signed enum the Mac compiler laid the
  loop out differently. The loops' machine code is the same as before on
  the Mac and Xtensa; Uno flash the same to the byte (35 644 B).
- Records of i32 accesses take the instructions' names (`I32_LOAD8_S`).
- Flash does not shrink: the validator was table driven already. What is
  gained is reading: one list, names instead of numbers.

### Work, all of it

| # | What | Where |
|---|---|---|
| 1 | This decision | docs |
| 2 | `wm_defs.def`: every instruction (MVP and 2.0 without SIMD), signatures, immediates; `wm_ops.def` and `wm_records.def` folded in | source |
| 3 | `wm_numeric` from it | source |
| 4 | One reader of immediates for the validator, `step()`, the loop in place, constant expressions | source |
| 5 | The validator's simple instructions through the signature | source |
| 6 | Names for the profile and traces | source |
| 7 | Sizes (AVR, M4, Xtensa), CoreMark on three machines, loops' machine code, spec; experiments.md | test, docs |

## 23. Linkers outside the engine: modules read and linked through `wm.h`, linked instances in one snapshot

**Decided and built (2026-11-27)**, with four more functions than on
paper (see "Built" below). The user: «dylink из репо вытеснить и сделать
не по def а как .h… чтобы можно было сделать похожий например свой
механизм при желании», «мне нужно максимально элегантное решение». With
wasm-rtos decision 16 (loaders), which takes dylink out of the kernel too.

### Problem

1. **dylink.0 is in the engine, and only it can be.** `wm_dylink.c` (975
   lines) includes `wm_internal.h`: it reads `m->imports` and
   `m->exports`, finds its custom section in `module->bytes`, binds a
   function import by overwriting the instance's stub (`*stub = *found`)
   and writes `table->elems`. None of that is in `wm.h`, so no other way
   of making a program out of modules can be written beside it. Yet
   dylink.0 is not WebAssembly's standard but a convention of the tools
   (WebAssembly/tool-conventions, `DynamicLinking.md`).
2. **`wm.h` promises a function it does not have.** `WmResolver`'s comment
   says an unresolved function import traps "until
   wm_instance_link_function binds it"; there is no such function.
3. **A snapshot is of one instance.** `wm_snapshot.c` refuses a call of
   another instance on the stack, a reference to another instance's
   function, and anything but one instance: a program linked from
   modules cannot be saved, swapped out as its state or put to deep
   sleep.

Size and speed are not the problem: `wm_dylink.c` is 6630 bytes on a
Cortex-M4 (`-O2`), only in builds that link it, and runs only while a
program loads; calls between modules go straight in, as within one.

### Decision

**1. Reading a module**, named after WebAssembly's JS API
(`Module.imports`, `Module.exports`, `Module.customSections`) and
wasm-c-api (`wasm_module_imports`, `wasm_module_exports`). Each returns
how many there are and fills `out` when `index` is below that:

```c
typedef struct WmExternType {
    const char* module; uint32_t module_length;   /* imports only */
    const char* name;   uint32_t name_length;
    uint8_t kind;                                 /* WM_EXTERN_* */
    uint32_t index;                               /* in its kind's index space */
    /* func: the signature; table, memory: limits; global: type, mutable */
    ...
} WmExternType;

uint32_t wm_module_imports(const WmModule* module, uint32_t index, WmExternType* out);
uint32_t wm_module_exports(const WmModule* module, uint32_t index, WmExternType* out);
uint32_t wm_module_custom_sections(const WmModule* module, const char* name, uint32_t name_length,
                                   uint32_t index, const uint8_t** bytes, uint32_t* size);
```

`wm_module_import_type` stays (1.0 names are only added).

**2. Linking late**, what a linker of modules that call each other needs
(an import can only be bound once the other module is instantiated):

```c
/* Binds a function import left unresolved; its type must match. Calls go straight in. */
WmResult wm_instance_link_function(WmInstance* instance, uint32_t import_index, WmFunc* func);
uint32_t wm_table_size(const WmTable* table);
WmFunc*  wm_table_get(const WmTable* table, uint32_t index);
WmResult wm_table_set(WmTable* table, uint32_t index, WmFunc* func);
```

`wm_instance_link_function` is what the resolver's comment already
promises; it does what dylink does to the stub now, behind a type check.
The table's three are JS API's `Table.length`, `get`, `set`.

**3. A snapshot is of the program's instance and every instance linked to
it.** `wm_snapshot_write` and `wm_snapshot_read` keep their signatures;
what "the instance" covers grows. The engine finds the group itself,
from the instance it is given: the instances its bound function imports
belong to, and those its tables' functions belong to, depth first in
import order, then table order. Nobody hands it a list.

- Shared memories and tables are written once; each instance's own
  globals, tables and dropped segments as now.
- Frames and function references are (instance in the group, function):
  calls between modules on the stack and other modules' functions in a
  table are saved.
- On reading, the same walk over the instances given must find as many,
  each of a module with the hash written (already in the header):
  otherwise `wm_snapshot_invalid`, before anything changes.
- The header's version goes up to 3; the old version is refused
  (`wm_snapshot_invalid`): 1.0 is not tagged, no snapshot of it is kept
  anywhere, and reading both would be two readers for one format.
- A host function in a table or on the stack is written as the first
  function import bound to it. Version 2 wrote it as null, so such a
  program trapped after it was read back.

A linker then writes nothing for snapshots. Its host builds the same
instances again, as the kernel does now for one: instantiated with no
runtime, started unless the memory was kept apart (back from swap, where
nothing runs), and reads the snapshot over them, which replaces whatever
their start functions wrote.
That holds for a linker that builds the same group from the same modules
and keeps its state in WebAssembly's objects (memories, tables, globals),
not in C variables of its own.

**4. dylink.0 leaves the engine.** `wm_dylink.c` and `wm_dylink.h` move
to their own repository (wasm-rtos-dylink, wasm-rtos decision 16),
rewritten on `wm.h` and `wm_heap.h` only, following DynamicLinking.md as
now. Their names leave `docs/api-1.0.txt`; 1.0 is not tagged yet.

### Why

- WebAssembly's specification leaves linking to the embedder
  (`instantiate(module, imports)`); in the browser, Emscripten implements
  dylink.0 in JavaScript on the JS API, and V8 knows nothing of it. The
  engine should hold the standard and let conventions live beside it, as
  WASI does (decision 19).
- Linux's dynamic linker is not in the kernel either (`ld.so`, named by
  `PT_INTERP`; `dyld` on macOS): the kernel loads, a program links.
- Saving a group by rebuilding it and laying the state over it is how
  CRIU restores processes; not running start functions again is what
  Wizer does for snapshots of initialised modules. WebAssembly has no
  standard for snapshots: ours stays ours, and says so.

### Instead

- **dylink stays, behind `OS_HAS_DYLINK`**: one way to link, in the
  engine, unsaved. What we have.
- **The linker hands the engine a list of its instances** (and a recipe
  to rebuild them): the engine can find them from the links, and a list
  is one more thing every linker gets wrong.
- **A mode in which no WebAssembly code runs, for restoring**: not
  needed; building without running is already how instances are made.
- **A loader in WebAssembly** (a `dylink.wasm` linking through calls of
  the host): possible later through the same functions given to programs
  as handles, with a rule for who may call them. Not for 1.0.
- **The Component Model**: the standard way to compose modules, too
  heavy for these boards now; a loader of its own later, the engine
  unchanged.

### Steps

| # | What | Where |
|---|---|---|
| 1 | `wm_module_imports`, `wm_module_exports`, `wm_module_custom_sections`; test | source, test |
| 2 | `wm_instance_link_function`, `wm_table_size/get/set`; the resolver's comment true | source, test |
| 3 | Snapshots of linked instances: the walk, (instance, function), version; old snapshots read | source, test |
| 4 | `wm_dylink` out, to wasm-rtos-dylink on `wm.h`; its tests with it | source, docs, CI |
| 5 | `api-1.0.txt`, internals, README, CHANGELOG | docs |

### Built

- Rewriting dylink.0 on `wm.h` showed what a linker needs besides what was
  on paper: **`wm_module_memories` and `wm_module_tables`** (a program
  defines its memory without exporting it, so imports and exports do not
  say it is there), **`wm_func_equal`** (an import bound late is a copy of
  its target, and C needs `&f` to be one value whichever module takes
  it), **`wm_global_set`** (the GOT is filled once every module is in;
  `Global.value` in the JS API), and **`wm_allocate`** (a linker's memory
  goes through the engine's allocator, so a kernel counts it per task).
- `wm_instance_link_function` refuses a target that is itself an import
  still unlinked: binding to it would copy a stub.
- The group is found from the copies, the tables and the globals, breadth
  first; nothing needed a list from the linker, nor a mode in which code
  does not run.
- Checked: `test/link.c` (reading, linking, tables; 4 builds),
  `test/group.c` (a call stopped with frames in two modules that call each
  other, five fuel points, a host function in a table, a group that
  differs refused; 5 builds), the kernel's tests, and wasm-rtos-dylink's
  test, which fails with the snapshots of version 2. Machine code of the
  loops unchanged (Mac, Xtensa); Uno (`WM_TINY`) 28330 bytes as before.

## 24. A kept memory may be the one a module imports

**Decided and built (2026-11-27).** The user: «да делай своп» — a task of a
loader (wasm-rtos decision 17) leaves RAM as any task does.

### Problem

A swapped-out task comes back on the memory kept apart from it:
`wm_instantiate_with_memory` gives a new instance the memory of the old
one, writes no data segments into it (its bytes are there already) and
runs no start function. It takes only a memory the module defines. A
program linked from modules has one memory that its program defines and
its libraries import (dylink.0): the program can be rebuilt on it, but a
library cannot. Instantiated as new, a library writes its active data
segments into the memory again, over the values the program left there,
and the state read back afterwards (a state snapshot leaves the memory
as it is) does not repair them.

### Decision

**`wm_instantiate_with_memory` takes a kept memory the module imports,
too.** The signature stays:

```c
WmResult wm_instantiate_with_memory(WmInstance** out, WmModule* module, WmMemory* memory,
                                    WmResolver resolver, void* context);
```

- A module that **defines** its memory takes it, as now: the instance
  owns it and `wm_instance_detach_memory` gives it back.
- A module that **imports** its memory has it bound to that import: the
  resolver is not asked for it, the import's limits and page size are
  checked as any import's, and the memory stays the caller's
  (`wm_instance_detach_memory` gives NULL, as for any import).
- Either way **no active data segment is written** (each counts as
  dropped, as now) and no start function runs. Element segments are
  written as now: tables are rebuilt and the state read over them.

One rule for both: a memory given here has its bytes already.

### Why

- A linker rebuilds the same instances after a swap as after a snapshot
  (decision 23): the program on its own memory, each library on the
  memory it imports. With one function for "this memory has its bytes",
  a linker needs nothing else to come back from swap.
- The memory a module imports is still one memory: which module defines
  it says who frees it, not whether its bytes are there.

### Instead

- **A flag on `wm_instantiate`** ("no data segments"): one more parameter
  of the call every host makes, for what only a kept memory needs.
- **A function of its own for imported memories**: two names for one
  idea.
- **The linker saving its libraries' data and writing it back**: copies
  the memory the MMU just paged out, and every linker would write it.

### Steps

| # | What | Where |
|---|---|---|
| 1 | `wm_instantiate_with_memory` binds a kept memory to the memory import, no data segments, no start | source |
| 2 | Test: a library rebuilt on a kept memory leaves its data as the program left it; limits checked; detach gives NULL | test |
| 3 | `wm.h` comment, CHANGELOG | docs |

### Built

As on paper. Checked: `test/kept.c` in three builds; `tools/check.sh` in
full (the spec suite, the kernel's tests also paged); wasm-rtos-dylink's
test, where a linked task swapped out inside a library comes back and
ends as a run that never left, and fails when the libraries' data
segments are written again; on the boards, a linked task swapped out
inside the library and back (ESP32, Black Pill). The loops' machine code
is the same (Mac, Xtensa); `WM_TINY` 28386 bytes, 56 more (the import
binding, run when a module is instantiated).

## 25. A store owns what a process makes

**Decided and built (2026-11-28).** The user, after a shared
module charged to a task that was gone: «я хочу сделать правильней»,
«сначала продумай архитектуру наилучшим образом … можем ли мы переделать
архитектуру эту к стандарту», and on this paper: «лучше сразу нормально
делай» (built directly, measured as it is built, no sketch first).

### Problem

The engine has no notion of a process, so whoever holds a group of
objects decides alone who frees what, and each did it its own way:

| What | Who frees it now |
|---|---|
| A module | the caller, after every instance of it; a shared one by a count of its own: the kernel's programs (`module_users`, kernel decision 9), dylink's libraries (`users`, `DylinkOptions.release`, wasm-rtos-dylink decision 2) |
| A memory | the instance that defines it (`owns_memory`); kept apart for swap it belongs to nobody (`wm_instance_detach_memory`, decision 24) until a new instance takes it |
| Tables, globals shared between instances | the linker: `owns_memory`, `owns_table` and a list of globals in dylink.c, instances freed first |
| An instance that failed after its imports were linked | "stays as long as the tables it is in" |
| Host functions | the kernel, never (shared by every task) |
| Interpreter memory charged to a task | the kernel: a global "account now" switched in six places (`OS_HEAP_ENTER`), an account pointer in a header before every allocation |

Each rule is right where it stands; together they are six rules for one
question, and where two of them meet, a hole: a shared module is charged
to the task that parsed it, and freed after that task is gone the
kernel writes into the freed task (AddressSanitizer; kernel decision 9
since 2026-11-13, dylink decision 2 since today). The same lack of a
process is why a program importing a memory a loader made cannot swap
out (kernel decision 17: nobody owns the memory to keep it apart), and
why the kernel cannot hold a task to a memory limit: it can only count,
and only with `OS_HAS_MEMORY_ACCOUNTING`.

### Decision

**A store, as in wasm-c-api (`wasm_store_t`): the owner of everything a
process makes.** A task of the kernel is one store; a linker builds its
instances in the store it is given.

```c
typedef struct WmStore WmStore;
WmStore* wm_store_new(void* host);          /* host: the owner's, given back to the allocator */
void wm_store_free(WmStore* store);         /* everything in it, in the order the engine needs */
void* wm_store_host(const WmStore* store);
```

1. **Objects made in a store belong to it**: instances, memories, tables,
   globals, runtimes, and modules loaded for it alone. New functions take
   the store first, as wasm-c-api's do (`wasm_instance_new(store, ...)`):
   `wm_instance_new`, `wm_memory_new`, `wm_table_new`, `wm_global_new`,
   `wm_runtime_new`, `wm_module_load` (item 8). Freeing
   the store frees them all: no order to keep, no flags of who owns a
   memory or a table. An instance that failed stays in the store until it
   goes. One object can still be freed alone (`wm_instance_free` and the
   others work on an object of a store), which wasm-c-api does not allow:
   a library unloaded from a running program (ABI 1.9 later) and a long
   task that makes and drops instances need it.
2. **A module loaded with no store is the engine's**, shared by any
   number of stores, as wasm-c-api shares one (`wasm_module_share`,
   `wasm_module_obtain`). It counts its instances, and tells its owner
   when the last one goes:
   ```c
   void wm_module_on_unused(WmModule* module, void (*unused)(void* context, WmModule* module), void* context);
   ```
   The owner (a program of the kernel, a library of the loader) frees it
   or keeps it then. This is the one count the engine keeps: instances
   point to their module and a module to nothing, so it has no cycles.
   It replaces the kernel's `module_users` and dylink's `users` and
   `release`.
3. **The host is asked before a store's memory or table grows**, as the
   pager's `reserve` is asked before frames are promised: how much a
   program may have is the host's policy, not the engine's.
   `wm_set_store_growing(growing)`: before a memory or a table of a store
   is made or grows (`memory.grow`, `table.grow`, an instance's own, the
   host's `wm_memory_grow`), `growing(host, store, kind, bytes)` is told
   what the store's memories and tables would then hold, walked from its
   objects (a handful: nothing is kept that could drift). No: `memory.grow`
   and `table.grow` give -1, an instance or memory is not made. That is
   what a program can grow by while it runs; what an instance takes
   besides is fixed by its module when it is made, and a creation that
   finds no room fails alone already. Nothing is counted for it, so it
   holds in every build, AVR too.
4. **A store counts every byte of its objects only when asked to**
   (`WM_STORE_BYTES=1`, for a host that reports them):
   `wm_store_bytes(store)` and the most it has held. What is the engine's
   (its modules, the code cache, host functions, WASI's functions) is
   charged to no store. Each allocation then carries the store it is
   charged to and its size in a header, taken from the object it is for,
   and a store outlives what is charged to it, so nothing is ever charged
   to a store that is gone. Off by default: the header is 8 bytes of every
   allocation on the boards.
5. **Swap: a store gives back all but its memories.**
   `wm_store_release(store)` frees its instances, tables, globals,
   runtimes and the modules loaded for it, and keeps its memories with
   their frames and slots. A new instance is made in the same store on
   one of them (`wm_instance_new_with_memory`, decision 24's rules: no
   data segments written, no start function), found with
   `wm_store_memory(store, index)`. The memory never belongs to nobody,
   so a memory a loader made swaps out like a program's own.
6. **Snapshots do not change.** They are still of an instance and those
   linked to it, found by their links (decision 23), in the same format:
   a store is not written into them and is not needed to read one back.
7. **Host functions stay the engine's**, made once and shared by every
   store. wasm-c-api makes them per store (`wasm_func_new(store, ...)`);
   here that would cost each task its imports again in RAM.
8. **One model: every instance, memory, table, global and runtime is made
   in a store**, the store first as wasm-c-api's functions take it:
   `wm_instance_new(&i, store, module, ...)`, `wm_memory_new(store, ...)`,
   `wm_runtime_new(store, ...)`, `wm_module_load(&m, store, ...)` (NULL:
   the engine's). The functions without a store go before 1.0 is tagged:
   `wm_instantiate`, `wm_instantiate_with_memory`,
   `wm_instance_detach_memory`, `wm_memory_new_paged`, and the old
   `wm_memory_new`, `wm_table_new`, `wm_global_new`, `wm_runtime_new`,
   `wm_module_load` without a store. The user: «надо все переводить на
   лучшее так понятней и релиза еще не было лучше мы релизнем хорошую
   версию чем непонятную со старыми фишками которые понятно только нам».

What stays outside wasm-c-api, as extensions: fuel, runtimes that stop
and go on, snapshots, paging, code images, an instance on a memory kept
from another, objects freed alone, host functions of the engine. A
`wasm.h` of wasm-c-api's own names can sit on `wm.h` later, in a file of
its own that a build carries only when it calls it (a decision of its
own).

### Why

- One owner for everything a process has: each of the six rules above
  becomes "it is the store's", and the hole cannot happen rather than
  being patched.
- The standard's model where it fits these boards, its names where we
  add functions: a store, a shared module, objects made in a store.
- A limit per task is what "one program does not take the system down"
  needs for memory, and the host decides it: the engine asks, as it asks
  the pager, and knows from its objects what the store holds.
- Nothing on the hot path changes: calls, fuel, memory access and the
  code cache are as they are; only making and freeing objects do.

### Instead

- **A count on every object** (a memory, a table, a function, an
  instance): a table holds an instance's functions and the instance its
  table, a cycle that is never freed, which is every dylink.0 process; it
  does not fix charging either.
- **Charge shared modules to no task in the kernel** (about 20 lines):
  fixes the hole, and leaves the other five rules, the swap of a
  loader's memory and the missing limit.
- **The limit as a number of every byte in the store, the header always
  on** (built first): about 300 bytes more a task on the boards (8 bytes
  of each of some 26 allocations), every allocation paying for a count
  only a report needs, and the policy in the engine, not the host.
- **Counting each object's bytes by hand** (no header): some 50 places to
  keep right, a wrong one silently off; for 200 bytes a task.
- **A store freed only whole**, as wasm-c-api's: no library could be
  unloaded from a running program, and a long task that makes instances
  would grow.
- **A store as one block of RAM** (an arena): fewer pieces in the heap,
  but memories and tables grow and objects are freed alone. Possible
  later inside a store, nothing in the API changes.
- **The store in snapshots, as the list of instances**: decision 23 found
  them by their links so that no linker has to hand a list; the format
  stays.
- **All of wasm-c-api now** (`wasm_*_vec_t`, `wasm_valtype_t` objects,
  copies of every reference): many small allocations, too much for an
  ATmega328P. Later, as a layer.

### Cost

- RAM: a store (about 32 bytes), and a store pointer and a link in each
  object of one (8 bytes on 32-bit, a handful of objects per task), a
  store pointer in each table. With `WM_STORE_BYTES` the header too.
- Code: an estimate of 400 to 800 bytes; `WM_TINY` (28386 bytes now)
  measured before and after.
- 1.0's promise, "names are only added", is broken once, before 1.0 is
  tagged (as decision 23 took dylink's names out): every host of the
  engine moves (the kernel, dylink, wasm-rtos-hw, the examples, the site's
  copy of the kernel).

### Steps

| # | What | Where |
|---|---|---|
| 1 | Measured as built: `WM_TINY`, Cortex-M4, lines that go in the kernel and dylink; this paper corrected by what is found | source, measured |
| 2 | `WmStore`, objects in a store, freed with it or alone | `wm_instance.c`, `wm_memory.c`, `wm.h` |
| 3 | Modules of the engine: the count of instances, `wm_module_on_unused` | `wm_module.c` |
| 4 | Bytes and limit of a store; the allocator told the store | `wm_heap.c`, `wm.h` |
| 5 | `wm_store_release`, `wm_store_memory`, `wm_instance_new_with_memory` | `wm_instance.c` |
| 6 | Tests: everything of a store freed in any order (ASan); a failed instance; a module's last instance tells its owner, in any store; limits refused as the heap's are; swap through release, also of an imported memory; old functions unchanged; each rule broken on purpose fails | `test/` |
| 7 | Kernel decision 18, dylink decision 3 on it; the boards (ESP32, Black Pill, Uno) | other repositories |

### Built

With what building and measuring it found:

- **Built first with the count always on and a limit on it**
  (`wm_store_limit`), then changed (items 3 and 4 above): measured on the
  boards, a task paid about 300 bytes for a count only a report reads,
  and the limit was the engine's policy. The engine now asks the host,
  and counts only with `WM_STORE_BYTES=1`.
- **Counting, when on: each allocation is charged to the store of the
  object it is for**, given by that object (`wm_store_calloc(store,
  ...)`), and kept in a header with its size, so growing or freeing it
  later charges the same store whatever runs then. Only loading a module
  for a store charges a store without an object at hand (`wm_charge`,
  set for that load alone). A store freed with bytes still charged to it
  (a linker's records not freed yet) is kept until the last of them goes.
- **Asking**: in `wm_memory_new` and `wm_memory_grow`, in `grow_table`
  (`table.grow` and `wm_table_grow`), and before an instance's own tables
  and memory are made; a table knows its store for it. Restoring a
  snapshot's table sizes is not asked: it puts back what was allowed.
  Refused growth drops no code: it is not the heap's.
- **Tables and globals made alone in a store** are nodes around the
  object, flagged in its padding: those an instance embeds grow by the
  store pointer only.
- **The module's count is of instances, not of holders**: a host that
  keeps a pointer to a module of the engine with no instance of it (the
  kernel between parsing and instantiating) asks for it again after an
  instance of it failed (kernel decision 18).
- `wm_instance_detach_memory` gives NULL for an instance of a store: its
  memory is the store's.
- **One model in every build, the Uno's too**: first built with the
  functions of 1.0 beside stores, and then without stores in `WM_TINY`
  (`WM_HAS_STORES=0`); both went, for one model everywhere. The walk of a
  store for the host is linked only into a build that calls
  `wm_set_store_growing`.

### Checks

- `tools/check.sh` passes whole: the spec suite (27437) in every build it
  has, swapping, snapshots between builds, the code cache and images, the
  kernel's 92 tests, also with every memory paged.
- `test/store.c`, 37 checks, with AddressSanitizer, with UBSan, without
  predecoding, with every memory paged, with every byte counted
  (`WM_STORE_BYTES=1`, its byte checks only there): a program and a library that imports its
  memory, a table, a global, a second memory and a runtime in one store,
  freed in one call, the heap as before; a module of the engine charged
  to no store, one loaded for the store charged to it; a start function
  that traps leaves its instance in the store, which frees it; a module's
  owner told once, after the last instance in either of two stores; the
  host told the store's memory and table bytes, refusing an instance as a
  full heap would, then memory.grow and table.grow (-1), allowing one
  element more, no code dropped, the other store growing, an instance of
  no store never asked; released, a store keeps its memory,
  and a program and its library made again on it go on from what it held;
  another store's memory refused; a linker's record keeps a freed store
  until it goes.
- Size: `WM_TINY` on an ATmega328P 29256 bytes of the budget's 30720,
  870 more than before stores (28386): the lists and the count of a
  module's instances in every build, as one model asks. The engine on a
  Cortex-M4 (`-Os`, all objects whole) about 1.4 KiB more. The hot loops
  are untouched; growing a memory or a table asks a pointer first.
- ESP32 as built now (growth asked, no header), the same board: 24 of 24,
  nothing leaked, 18 programs at once as before stores; with the card, a
  task linked with its library 29768 bytes of heap and the second 26704,
  28 more than before stores (29740, 26676; 30236 and 27104 with the
  header); 500 round trips 95 ms (88 before stores, 113 with the header:
  where the code lies in the flash cache, no work more a message).
- Black Pill as built now: the same 21 of 22 (CoreMark does not fit,
  before stores too), nothing leaked; a task with CoreMark's module 96
  bytes more than before stores (26776 free after it, 26872 before,
  26592 with the header); 500 round trips 74 ms as before; 10 programs at
  once (9 before: where the last creation fails moved, not a gain).
  As first built, with the header on every allocation:
- ESP32 (esp32dev), the kernel's board checks before and after, on the
  same board: 24 of 24 both, nothing leaked. A task takes about 340 bytes
  more of heap (the header before each allocation, the store): 17
  programs at once where 18 fitted. 500 round trips through queues 88 ms
  before, 113 after, every run the same; with `WM_STORE_BYTES=0` 95 ms
  and 18 programs. No allocation is made per message (about 8000 in the
  whole run of the checks, before and after alike on a computer), so the
  time is where the code lies in the 32 KiB flash cache, which moved the
  same exchange from 45 to 89 ms before when the interpreter's loop grew;
  CoreMark 21.40 before, 21.94 after.
- Black Pill (STM32F411, the engine's heap of 104 KiB), before and after:
  the same 21 of 22 (CoreMark does not fit, before as after); fib(24)
  318 ms both, 500 round trips 74 and 75 ms; 9 programs at once both; a
  task with CoreMark's module 280 bytes more.
- What a task costs, measured on a computer with the same heap (TLSF, an
  arena of 104 KiB) and the board checks' program: 12288 bytes before,
  12888 after, 12440 with `WM_STORE_BYTES=0`; 26 allocations live in a
  task (25 before: the store). The header is 16 bytes on 64-bit, 8 on the
  boards, and the heap takes for each block what it took before plus the
  header, no more: the cost is the header times the allocations a task
  keeps, about 2.5 percent on the boards. 8 tasks fit the arena before,
  7 after. Fewer, larger allocations would lower it, and the heap's own
  overhead with it.

## 26. The host's frames, and a call that waits for memory

**Decided and built (2026-11-30).** For wasm-rtos decision 19: a task
that finds no room is to wait, never to end, and making room must not
itself need room the heap has not.

### Problem

- The kernel wrote and read a task's state through a buffer of a frame's
  size from the heap. With the heap nearly full, which is when it swaps a
  task out to make room, there was none (the Black Pill: `malloc 4096`
  refused, 2280 bytes free), and nothing gave way for it.
- A call stopped by fuel inside a segment needs its function's tail to
  go on in place; a call of a function without records needs records or
  its side table. When the heap refused them, the call ended with
  "exhaustion": a running program ended for want of memory.
- Writing a snapshot of a task waiting in the register loop needs its
  function's tail too; a refused one came back as
  `wm_snapshot_invalid`, so the host could not tell it from a snapshot
  that does not fit.

### Decision

- **`wm_frame_get` and `wm_frame_put`**: a zeroed frame for the host,
  made as a memory's frame is (decision 6): from the frame pool or the
  heap, the pager making room when there is none, the code cache when
  there is no pool. It counts in `wm_pager_resident` until it is given
  back; in the pool it is never moved, as a block's frames are not. The
  loop that makes room is one function, shared with memories' frames.
- **`wm_memory_wait`**: where a call needs heap for its code and the
  heap refuses after the code cache gave what it could, the call stays
  suspended where it stood (at the segment's SEG, or at the callee's
  start, the outermost call's function too) and returns `wm_memory_wait`, an "exhaustion:" to a host that
  does not wait. `wm_resume` tries again: by then a slice with fuel
  enough needs no tail. (Decision 28: a stop inside a segment short of
  heap ends the slice there instead.)
- A snapshot's position whose tail cannot be made says why: the heap's
  refusal, not `wm_snapshot_invalid`. (Decision 28: positions need no
  heap now.)
- **A memory access short of heap for a frame waits too**: in the register
  loop (through the TLB or its shared access) and in place, the access
  stays where it stood (in place its fuel given back) and the call
  returns `wm_memory_wait`; resumed, the access runs again.
- **The function a loop runs keeps its code while an access makes a
  frame**: the loops name it the caller (`rt->caller`, which the code
  cache pins) before every access through the memory's functions, as
  they did before a host call or `memory.grow`; the ring of frames in RAM
  gives up code for its growth as a frame does.

### Why

Making room has to work when the heap is full: that is when it is
needed. A frame from the pager makes room as programs' frames do, and a
call that waits keeps the program's state, which the host may swap out,
instead of ending it.

### Built

As on paper. Checked with the kernel's `task_swap`: the engine's heap
held to 28 limits, a task left alone beside a sleeper coming back; on
`main` 2 sleepers ended (their tail at a fuel stop refused) and 7 waited,
now none ends, all 28 come back, 6 wait where even swapping the other out
found no room (its tail needs 1592 bytes, 1464 were free). `tools/check.sh`
whole: spec 27437, kernel tests 92 plain and paged.
- Found on the Black Pill (it hung) and made again on a computer with its
  heap (TLSF, 104 KiB, the kernel's allocations in it too, cut by blocks of
  512 bytes): with frames from the heap, an access that made a frame let
  the heap give up code, the records and the tail of the function running
  among them; the loop went on in freed records (on `main` too: a trap
  "unreachable" in a function without one). With the caller named, and
  the access waiting where no frame could be made, the task waits, and
  ends as it would have once there is room.
- `test/short.c`: the engine's heap held with no room, the pager finding
  none, every frame out but the first; a call of 64-bit accesses across
  frames waits, its function keeps its records, it waits again when
  resumed short, and with room it ends with the result and the fuel of a
  call that never stopped; in the register loop and in place. Broken on
  purpose: without the caller named, AddressSanitizer finds the loop in
  freed records; trapping instead of waiting, the call ends. A call short
  of heap for its function's code at its very start waits there too (it
  ended: a task at its first call); resumed with room, it runs whole.
  The kernel's `task_swap` checks a task's first call.
- The loops' cost (machine instructions of CoreMark on a Mac): the same
  as `main` in the register loop and paged; in place too once the waits
  are marked unlikely and the start of an access is found out of the
  loop's way (`WM_COLD`): without that the compiler gave the loop in
  place 10% more.

## 27. A runtime's stack grows as calls need

**Decided and built (2026-11-30).** The user: «давай попробуем стек с
ростом замеры сделаем», then «доделай растущий стек».

### Problem

`wm_runtime_new` made the whole value stack and every frame at once: the
kernel's tasks 8 KiB and 128 frames, about 10 KiB each, used or not. They
use little: in the kernel's 92 tests (6981 runtimes) the stack's peak is
276 bytes at the median, 328 at the 99th percentile, 1044 at most (a
recursion on purpose); CoreMark 292 bytes, 5 calls deep. A C program's
large locals are in its linear memory (its own stack there), which is
paged and swaps out; the interpreter's stack holds scalars only.

### Decision

- **Small first, doubled as calls need.** A runtime's stack starts at
  `WM_STACK_START` bytes (512) and its frames at a 32nd of that (16);
  `stack_bytes` and `max_frames` are what they may grow to. A call short
  of room grows them, twice as large each time, within the limits; past
  them the call stack is exhausted where it was before, so programs see
  the same depths, fuel and snapshots.
- **The register loop pays nothing.** A call there already checks the
  frames and the stack; short of either it stops at the callee's start
  (`wm_stack_stop`, as for code it lacks), and `wm_execute` grows them
  and goes on. A call made inside the loop, a function and a pointer
  moved through it, made the compiler keep `fp` and `sp` out of
  registers in the whole loop (decision 8): CoreMark ran 4% more
  instructions. The loop in place, slower and rarer, grows them where it
  stands, its `fp` and `sp` through `rt->saved`.
- **What moves**: the stack is copied to a new block, and the pointers
  into it the runtime keeps move with it: the frames', the saved
  call's, `rt->sp`. `wm_call` and `wm_resume` keep the call's base as a
  slot's index. A call a host function makes does not grow the stack
  (the host's pointers into it would go stale); the frames, which
  nothing points into across a call, may grow there too.
- **Short of heap**, a call that has to grow waits where it stood
  (`wm_memory_wait`, decision 26), it does not end.
- **A snapshot** read back grows the stack and the frames to its call's.
- **Its peak** is the interpreter's to know: the stack is filled with
  `WM_STACK_FILL` where nothing was written yet, also where it grows, and
  `wm_runtime_stack_peak` finds the highest byte written. `wm_runtime_stack`
  is the stack as it is now: a host keeps places in it as offsets.
- **AVR**: `WM_STACK_START` 0, the whole stack at once and no growing
  built in: stacks there are small and the Uno's flash is short (growing
  cost 1.3 to 1.6 KB there).

### Why

A task's stack was most of what it cost; the boards hold twice the
programs. Doubling, the stack copied whole, makes growing rare and its
cost a copy; a stack grown in pieces would allocate and free in a loop
when a call goes back and forth across a piece's edge.

### Instead

- **Frames inside the value stack**: one array less, but the
  frame's layout changes, and with it snapshots, the loop in place and
  the code cache's pins.
- **Paging the stack** (decision 6's frames): the top is touched by every
  instruction; a translation per access would slow all code.
- **Shrinking it again**: it goes whole when the task swaps out.

### Built

- Kernel (wasm-rtos): `wasm_stack_base` goes (it went stale when the
  stack moved: a wait's result was written into the freed block); the
  stack is asked of the interpreter where it is needed. The fill and the
  scan for the peak go to the interpreter. `OsTaskMemoryUsage` has
  `stack_limit_bytes`, what the stack may grow to; `stack_bytes` is what
  it has.
- CoreMark, machine instructions on a Mac (`/usr/bin/time -l`,
  `WM_BENCH_CLOCK_STEP=5000`, the same run each time): 221.5 and 219.9
  million on `main`, 220.9 and 219.9 with this; the loop in place
  (`WM_PREDECODE=0`) 759.0 against 776.8 (+2.3%).
- AVR (`tools/avr-size.sh`): 35992 bytes of flash and 28960 for
  `WM_TINY` (35908 and 28816 on `main`, the waits of decision 26 in
  them), RAM 188 as before.
- ESP32, the board checks with the default 8 KiB stacks: 21 programs at
  once where 10 fitted (19.9 KB a task, now 9.9 KB); with the 2 KiB the
  checks give, 21 where 18. CoreMark 21.1 to 21.8 against 22.2: the
  register loop's machine code is the same byte for byte with growing
  built in or not, no stack grew during it, and two stores added to
  `wm_runtime_new` moved it from 21.10 to 21.77; where the code lies in
  the flash cache, as decision 5 leaves it.
- Black Pill: CoreMark runs (11.05), out of memory before; 11 programs at
  once where 5 fitted with 8 KiB stacks; fib(24) 316 ms (319), 500 round
  trips 72 ms (74).
- Tests: the kernel's 92 plain and paged; `task_stack` checks a task's
  stack starting small and growing within its limit, the size it was
  given read from `stack_limit_bytes`; `task_swap`'s room in bytes, not
  in parts of a task that now costs a third as much.
- With decision 26, on the boards: ESP32 26 of 26, nothing leaked;
  CoreMark 22.43, fib(24) 165 ms, 21 programs at once with the 8 KiB
  default. Black Pill 24 of 24, nothing leaked: CoreMark 11.03, 11
  programs at once, a task short of heap coming back from swap waits and
  ends, the other swapped out for it (it hung before decision 26 named
  the running function before an access that made a frame).

## 28. The places of a function's records in a map after them

**Decided and built (2026-12-01).** Found reviewing decisions 26 and 27
before 1.0: the user, «плата зависала мне такое нельзя допустить в
версии 1.0», chose this of the ways considered, and that a stop short of
heap ends the slice early rather than waits.

### Problem

The register loop stops only where its frame is the stack machine's (a
segment's start, a call, a return). Saying where that is in the module
(its offset, side table entries and stack top) took the function's tail,
made by translating the function a second time, at the stop: when fuel
ended inside a segment, for a snapshot, and so when the kernel swapped a
task out to make room. That translation needs heap of its own: 3.6 KB at
least even for a small function (a window of 256 cells, 128 pending
values, the heights and labels), 10.7 KB for CoreMark's largest, 56 KB
for programs of 200 KB and more. A stop needed most heap when there was
least.

The kernel's `task_swap`, a receiver waiting for ever beside a sleeper,
the heap held from 0 to 12 KB free in steps of 256 bytes: at 0 to 512
bytes and again at 2816 to 4096 bytes the sleeper waited for ever, and
swapping the receiver out failed too (its snapshot needed its tail).
Nothing was left to give memory up: on a board, no task ran again. At
768 to 2560 bytes and from 4352 bytes on it ran.

### Decision

- **The translator writes the places after the records**, in the same
  span of the code area: they come and go with the records (decision 3),
  are moved with them (decision 18), and are in a code image with them,
  in the storage the processor reads (decision 15). Reading them needs
  no heap: a stop says where it is, a snapshot is written, a task swaps
  out, with no translation.
- **The map**: bytes, four to a cell from its low end. The count of
  places and of checkpoints; a checkpoint per 16 places (its place's
  offset from the body, cell and side table entries, and where it starts
  in what follows, 16 bits each), for a search by halves; then each
  place as LEB128 steps from the one before (a checkpoint's from itself):
  offset (doubled, plus 1 for a call or return), cell, side table
  entries, and the stack's top. The last cell is the count of records.
  A function's records and map are at most 0x7FFF cells, as records were.
- **The tail is the side table alone** (`wm_reg_side`): only running part
  of a function in place needs it. `wm_reg_tail`, `wm_reg_entry`,
  `wm_reg_at_cell` and `wm_reg_segment` go; `wm_place_at_cell` and
  `wm_place_near` read the map.
- **The loop in place inside a function of the register loop** keeps the
  next place (`near`): it reads the map again only after a branch, not at
  every instruction.
- **A stop inside a segment short of heap for the side table** ends the
  slice there, its fuel left (`wm_fuel_exhausted`): a slice with fuel
  enough runs the segment whole and needs none. The point the slice ends
  at moves only then, and only to the segment's start.

### Why

What a stop needs to say where it is, is known when the records are
made; keeping it with them costs bytes once, where making it again cost
a translation's heap at the worst time. Places by checkpoints and steps
take half or less of what fixed entries would, and a search stays one
of halves; side table entries kept with each place spare walking the
function at each slice (a tenth of a slice, docs/experiments.md).

### Instead

- **The offset and top in `SEG`** (docs/experiments.md, "A segment's
  offset and top in its record"): records of three cells, the queue of
  500 round trips 66 ms against 50; and calls and returns would need
  them too.
- **Fixed entries** (16 bits each of offset, cell, side table entries
  and top): 21 to 28% of the records against 13 to 17%.
- **Steps without checkpoints**: reading from the start at each slice
  cost CoreMark 32% more instructions.
- **Translating again with a small scratch from a frame**
  (`wm_frame_get`): the translation needs the function's side table and
  its validation's arrays, which grow with the function.
- **Stopping only at loops and calls**, fuel owed to the next slice:
  smaller maps and fewer checks, but a slice no longer ends at an exact
  instruction, and builds would stop at different points (decision 1).
  Left for after 1.0.

### Built

- Records with their maps, `wm-bench` on a Mac: CoreMark 18 052 bytes of
  code besides the module against 15 396 (+17%); the tail they replace
  was 16 bytes a place (8.7 KB for CoreMark, 36.7 KB for a 277 KB
  program) once made, and its making 3.6 to 56 KB at a stop.
- Speed, machine instructions of CoreMark on a Mac (`/usr/bin/time -l`,
  `WM_BENCH_CLOCK_STEP=5000`): in slices of 10 000 (the kernel's) 222.9
  million against 220.8 (+0.97%); without fuel 206.9 against 206.4
  (+0.2%, the translation). First built, reading the map at every
  instruction of the loop in place: +32%; walking the function for the
  side table entries: +2.9%.
- The kernel's `task_swap` as above: the sleeper waits for ever only with
  0 bytes free, where nothing can be swapped out either (wasm-rtos
  decision 19: a running task short of heap swaps a task left alone out
  first). Where even that fails is left to the kernel's policy.
- `tools/check.sh` whole: the analyzer, spec 27437, the kernel's tests
  92 plain, paged and sanitized, snapshots between builds.
- ESP32, the board checks: 27 of 27, nothing leaked; CoreMark 22.80
  (22.43), 22 programs at once (21), fib(24) 168 to 170 ms (165), code
  images with their maps written and mapped.
- Black Pill, the board checks: 25 of 25, nothing leaked. Against the
  same checks without this: CoreMark 10.87 (11.05), fib(24) 320 ms
  (316), 500 round trips 74 ms (73), 11 programs at once with 5616 bytes
  left (920: the tails no longer kept). On a Mac with the code cache held
  to 16 KB, where the maps no longer all fit, +0.6% machine instructions
  (+0.7% with no limit): the rest of the Black Pill's 1.6% is where the
  code lies in flash (decision 5).
- The kernel's case of a task waiting for ever does not come about on
  the boards' checks, without this either (their programs' records are
  in a code image, or their tasks mostly sleep); the kernel's
  `task_swap` on a computer, its heap held exactly, is what shows it.

## 29. The register loop is there once a host adds it

**Decided and built (2026-12-02).** The project's rule for its parts (as
wasm-rtos decision 20): no build option chooses a part; a host adds what
it uses by a call, and a build carries only that.

### Problem

`WM_PREDECODE` built the register loop (decision 16), its translation and
the code cache (decision 3) into every engine where labels can be values,
and every module whose first instance had the memory ran on it. On a
Cortex-M4 a host that only runs programs was 105.5 KB of flash, 37.4 KB of
it the loop (17.8), the translator (14.4), the cache (3.5) and what they
use: a board with little flash, or a host that wants the smallest engine
over speed, had to rebuild with `WM_PREDECODE=0`, one more build of the
engine per board.

The choice was already made at run time, per module: a module runs
predecoded only when `wm_module_predecode` worked for it before its first
instance (`WM_RUNS_FAST`); otherwise its functions run in place, and every
path into the loop is behind that test. What kept the loop in every build
was only that those paths named its functions.

### Decision

- **`wm_fast_add()`** sets `wm_fast`, a table of the loop's functions the
  rest of the engine calls: the module's predecoding, the loop itself, a
  function's records and side table, the places of its map, a snapshot's
  position, the handlers, a module leaving the cache, a function's records
  given up for room, and a page fault of the loop. Only `wm_fast_add`
  names the table: a host that does not call it links none of them.
- **Settled before the first instance**: `wm_module_predecode` asks the
  table when there is one; without it the module runs in place for good
  (`wm_module_predecoded`: "the register loop is not added"), so a module
  never changes how it runs while an instance of it runs. Added later, the
  loop serves modules instantiated after.
- **Every other path is behind `WM_RUNS_FAST`**, true only for a module
  the table predecoded: they call through `wm_fast` with no test of it.
  The memory paths that ask the cache for room (`wm_code_drop_one`) and a
  code image's mapping test it: without the loop there is no cache, and a
  code image is refused.
- `WM_PREDECODE` stays, as the subsets of the language do: whether the
  engine can have the loop at all (labels as values, RAM: not on AVR,
  where `wm_fast_add` answers unsupported).
- The loop itself is the same code: only its entries from the loop in
  place, at a segment's boundary, a call or a return, are through a
  pointer.

### Why

- Flash only for what a host uses, with one build: a host chooses speed
  by a call, the same `.wasm` runs either way, and snapshots move between
  the two (positions are the module's instructions, decision 13).
- The test was already there: no new state, no new path.

### Instead

- **A pointer per call site, or weak symbols**: weak symbols depend on the
  compiler and linker; one table is one place to read.
- **The loop's results handled behind the table too** (`wm_execute`'s
  handling of what the loop returned, and running part of a function of
  the loop in place): 2.3 KB more off a host without the loop, for a
  rework of `wm_execute`. Not now.

### Built

- Cortex-M4, -O2, a host that only runs programs: 105.5 to 70.6 KB of
  flash without `wm_fast_add` (68.0 with `WM_PREDECODE=0`); with it 105.9
  (the table and the calls through it).
- Speed with the loop the same (CoreMark on a Mac: 3258 before, 3290
  after, three runs each, within their spread). Without it, in place:
  CoreMark 834 against 868 built with `WM_PREDECODE=0` (three runs each,
  about 4%, near the spread of a Mac's clock); the check for running part
  of a function of the loop, taken out on a copy, changed nothing (817).
- Every test and tool of the engine adds it in `main`, so they run as
  before.

## 30. Paging is there once a host adds it

**Decided and built (2026-12-02).** The user chose this of three ways
(the others: the kernel adds paging always, or `WM_FRAME_SIZE` stays the
only switch): «вариант 1, делай».

### Problem

With `WM_FRAME_SIZE` not 0 every engine had paging: a memory the heap had
no block for was made in frames anywhere in it, a pager could move frames
to storage, a pool could hold them. On a Cortex-M4 a host that only runs
programs, without the register loop (decision 29), was 70.6 KB of flash,
7.3 KB of it paging; 63.4 KB with `WM_FRAME_SIZE=0`, under the 64 KiB of
the smallest boards' flash, but one more build of the engine.

Paging is not only for swap: on a heap cut up into pieces (an ESP32's) it
is what lets a memory larger than the largest free block be made at all.
A host without it gets a memory in one block or none.

### Decision

- **`wm_paging_add()`** sets `wm_paging`, the table of the memory
  functions' paged halves: making a memory (one block without a pager, if
  the heap has one, else frames), freeing it, growing it, its bytes in
  RAM, a pointer into it, reading, writing and filling it, a byte of it,
  and pinning its frames. Each memory function does its one-block part
  itself and calls the table for the rest; only `wm_paging_add` names the
  table.
- **A pager and a frame pool add it** (`wm_set_pager`, `wm_set_frame_pool`):
  they mean frames. The kernel's page store sets both, so a kernel host
  that adds a store has paging with no call of its own.
- **Without it**: a memory is one block, as with `WM_FRAME_SIZE=0`; no
  memory is ever paged, so every path the table serves (taken only for a
  paged memory, or one with a pager's marks) is never taken. Added later,
  memories made before stay blocks until they grow, then may be paged.
  It is never taken away.
- `WM_FRAME_SIZE` stays: the frame size, and 0 for an engine that cannot
  have paging (AVR), where `wm_paging_add` answers unsupported.
- The loops are the same: an access to a paged memory was already off
  their fast path (the TLB in the register loop, the memory functions in
  the loop in place).

### Why

- Flash only for what a host uses, one build, the same `.wasm`: with
  neither the register loop nor paging the kernel's smallest host is
  64.9 KB, under 64 KiB.
- The test was there: a memory is paged or it is not (`data`).

### Instead

- **The kernel adds paging in `os_init`**: no change for any host, and no
  flash saved for kernel hosts; only a host of the engine alone would win.
- **The rest out too**: the loop in place's paged accesses, the TLB the
  runtime points to (196 bytes of RAM) and the strings: 1.5 KB more for a
  rework of the loops' access paths. Not now.

### Built

- Cortex-M4, -O2, a host that only runs programs, no register loop: 70.6
  to 64.9 KB of flash (63.4 with `WM_FRAME_SIZE=0`).
- Speed the same with both added (CoreMark on a Mac, three runs each:
  3233 before, 3244 after).
- Every test and tool of the engine, and every kernel test, adds it with
  the register loop, so they run as before; a spec run adds neither. Of
  the kernel's tests without it only `guest_buffer_frames` failed: its heap
  has no block for the program's memory, which is the case paging is for.

### Later (2026-12-04): every access of a paged memory goes through the TLB

The register loop's own loads and stores of `i32` find a paged memory's
frame in the TLB (decision 4's 10%); the other accesses (bytes and
halves, `i64`, the ones without a record of their own, `r_access`) and
every access of the loop in place went through the memory functions each
time (`paged_access`: `wm_memory_read` and a copy), and never filled the
TLB. Arduino code is full of them: on an ESP32 a sketch's memory (128
KiB, no such block) is paged, and its `digitalWrite` took 10.45 µs
where a memory in one block took 5.95.

`paged_access` now looks in the TLB first and fills it once on a miss
(`wm_page_fill`: `wm_page_fault`, as a record's fault does, for a frame
that needs no reading); what the TLB cannot hold (unaligned, across
frames, an uncached space) and a frame in the pager's storage or being
read go on through the memory functions, as before: a first version that
filled those too started a read the loop in place then waited for at
once (the kernel's `page_store` test, sanitized, caught it). The loops
are not touched but for passing the runtime's TLB.

| A paged memory | Before | After |
|---|---:|---:|
| Computer, a sketch's `digitalWrite`, host instructions | 1213 million | 868 million |
| Computer, a byte of `SPI.transfer` | 711 million | 462 million |
| ESP32, `digitalWrite` / `digitalRead` / an SPI byte | 10.45 / 9.15 / 5.9 µs | 9.55 / 8.65 / 5.5 µs |

A memory in one block is not touched: CoreMark on a computer the same
(6.49 host instructions a fuel unit), on an ESP32 from flash 19.97 →
20.27 (with the loop in IRAM 22.37 → 21.95, its layout; decision 5).
`wm_exec.c` and `wm_memory.c`: Cortex-M4 +312 bytes, Xtensa +262; AVR has no paging.

## 31. Whoever keeps code images is told of every module

**Decided and built (2026-12-02).** The user, on whether a loader's
libraries get code images: «а 1 работает для любых OsLoad мы же делали
так чтобы можно было хоть в dylink хоть потом с нашей собственной либы
это грузить»; then «делай».

### Problem

A code image (decision 15) is mapped into a module before its first
instance, by whoever keeps images: the kernel's code stores. The kernel
did so where it parsed a module itself (a program's, a task's own). A
loader parses its libraries with `wm_module_load` and the kernel never
saw them: dylink.0 libraries ran without images, two to three times
slower once the code cache let their records go, and so would those of
any loader after it.

### Decision

- **`wm_set_code_images(const WmCodeImages*)`**: `loaded` is called for
  each module `wm_module_load` loads, once parsed, with its bytes, before
  any instance: the place to map an image or note that one is wanted;
  `freed` for each module `wm_module_free` frees, before its records go.
  Whoever loads the module, a host, a loader or a library of its own, it
  is told the same.
- **The engine only tells**: which storage, which image, when to write one
  stay the host's, as with the pager (`WmPager`): the engine asks, the
  host decides. NULL (the default): no one is told.
- A module that fails to load is not told of, so neither is its freeing
  noticed by anyone who kept it.

### Why

- One rule for every module instead of one call to remember in each
  loader: the gap came from a loader not knowing of the kernel's.
- The engine already holds each module's bytes and size, and every load
  and free goes through it.
- Cold paths only: a pointer read when a module is loaded or freed.

### Instead

- **A kernel call for loaders** (`os_module_load` in place of
  `wm_module_load`): each loader, now and later, would have to know of it.
- **The kernel looks where it calls loaders**: a loader may load a library
  at any time (back from swap, a library from a file), not only in `build`.

### Built

- `test/image.c`: told of a module loaded, with its bytes; its image mapped
  then runs it with no records in RAM; told of it freed; not told of a
  module that did not load, nor of anything with none set.
- The kernel (wasm-rtos decision 11, "Every module"): `code_store` and
  wasm-rtos-dylink's test, where a linked task's library now gets its image
  as the program does.

## 32. Extended constant expressions

**Decided and built (2026-12-03).** Found by running a program built as
any C program is, with the WASI SDK, as a position-independent
executable: its C library, `libc.so`, did not load. The user, on the
order of work: «делай как считаешь правильней».

### Problem

A constant expression (a global's initial value, a data or element
segment's offset) was one instruction: a constant, `ref.null`,
`ref.func`, or `global.get` of an imported global. Wasm 3.0 adds the
extended constant expressions: `i32.add`, `i32.sub`, `i32.mul`,
`i64.add`, `i64.sub`, `i64.mul` over those. Position-independent code
uses them: a library's second data segment is placed at
`__memory_base` plus its offset,

```wat
(data $.data (i32.add (global.get $__memory_base) (i32.const 202736)) "...")
```

and the WASI SDK builds its `libc.so` so (`-mextended-const`). The engine
refused it, "constant expression required": no position-independent
program with the C library loaded, on any loader.

### Decision

- **Loading** checks a constant expression by a count of values: each
  operation takes two values of its type and leaves one of it, and the
  expression leaves one of the type expected, so in a valid expression
  every value and every operation is of that type. Each is checked so,
  the count never goes below two for an operation, ends at one, and is at
  most `WM_CONST_DEPTH` (8): a deeper expression is refused as
  unsupported. `global.get` still reads only immutable imported globals,
  as in 2.0 (the extended constant expressions do not change that).
- **Instantiating** computes it on a stack of values: 64 bits, or 32 where
  the build has neither i64 nor f64 (`WM_TINY`); i32 results wrapped to 32
  bits.
- **Without validation** the expression is skipped to its end, as the
  single instruction was; an element's expression is skipped by the
  computing itself, which gives where it ends.

### Why

- It is the standard (Wasm 3.0), and what compilers emit for
  position-independent code: without it, `dylink.0` works only for
  modules built without a C library.
- Values are computed on a stack, as the standard defines them; checking
  needs only their count, since one type runs through the whole
  expression. A depth of 8 covers what compilers emit (two) and the
  official tests (three).

### Instead

- **Only `global.get` plus a constant** (what compilers emit): less code,
  but not the standard, and the next compiler's form fails again.
- **A flag** (`WM_HAS_EXTENDED_CONST`): one more build to check, for a few
  hundred bytes that every position-independent module needs.

### Costs

- AVR (`tools/avr-size.sh`): the whole standard 36060 to 36964 bytes of
  flash, 2.5% (64-bit arithmetic is long on an 8-bit chip; the pull
  request carries `slower-ok`, decision 12); `WM_TINY`, the Uno's, 29028
  to 29288. RAM unchanged. Cortex-M4 at -O2: 320 bytes.
- Instantiating: 8 values on the C stack while an expression is computed.

### Checks

- The official tests of the proposal (WebAssembly/extended-const,
  `global`, `data`, `elem`): 287 pass, 79 failed before. CI takes them at
  a fixed commit beside the 2.0 suite, so every configuration that runs
  the suite runs them (`extended-const-*.json`).
- The 2.0 suite: 27437 checks pass, in every configuration of
  `tools/check.sh`.
- wasm-rtos-dylink: a library built with `-mextended-const`, and a program
  with the WASI SDK's `libc.so`, run (its decision 6).

## 33. A call within an instance needs no object of the function

**Decided and built (2026-12-03), boards not yet run.** Found measuring WASI as a .wasm
module (wasm-rtos decision 21): what an instance costs is mostly an
object for each of its functions. The user: «да делай замер и бумагу».

### Problem

An instance makes a `WmFunc` for every function of its module
(`make_own_funcs`, `own_funcs`): its instance, code, type, slots, 24
bytes on a Cortex-M4, and a pointer to it in `funcs`, 4 more. Every
call goes through it (`callee = inst->funcs[index]`), and a frame keeps
the caller's (`WmFrame.func`), from which a return gets its instance
and code back, as snapshots and traces do.

Most of these objects are never used as objects. A call within an
instance only needs the callee's code and slots, which are its module's,
and the instance it is already in. An object is needed only where a
function leaves its instance: an export, a table element, `ref.func`.
Measured on a copy with a flag set at each call (2026-12-03):

| Module | Functions | Called in its test | Exported | In tables | Objects now, a Cortex-M4 |
|---|---|---|---|---|---|
| `arduino_core` (wasm-rtos-tests) | 133 | 87 | 1 | 23 | 3192 B |
| `arduino_neopixel` | 109 | 66 | 1 | 17 | 2616 B |
| `fs_tar_read` | 94 | 64 | 1 | 5 | 2256 B |
| `fs_readdir` | 86 | 51 | 1 | 4 | 2064 B |
| `proc_spawn_argv` | 63 | 30 | 1 | 4 | 1512 B |
| `task_output` | 57 | 28 | 1 | 4 | 1368 B |
| wasi-sdk `libc.so` (dylink) | 1284 | 43 | 1188 | 33 | 30816 B |

Each instance pays it: every task, every process of a program (the
module is shared, the objects are not), every library in every program
that links it (wasm-rtos-dylink), and again after each swap.

### Decision

**A function has an object in an instance only where it leaves it.**

- **A call to a function of the same instance** takes what it needs
  from the module: its code (`m->codes`), its slots (in `WmCode`, next
  to its locals'), and stays in the instance it is in. In the register
  loop the predecoded record says it already (a call of an own function
  is a record of its own, chosen when predecoded): no work at run time.
  In place, the index says it (`index >= m->func_imports`), one
  comparison.
- **A call to an import** goes through `inst->funcs[index]` as now: a
  host function, or another instance's object, whose instance the call
  moves into.
- **Objects made the first time a function is a value**
  (`wm_instance_func`): an element of a table (an active segment when
  the instance is made, `table.init`), `ref.func`, a global's initial
  value, an export asked for (`wm_instance_export`), the start function.
  It is kept in `funcs` and given again: a function is one value however
  it was reached, as WebAssembly says of a function instance. Short of
  heap the instruction traps ("exhaustion"), as `table.grow` may.
- **A frame keeps the caller's instance and code** (`WmFrame.inst`,
  `WmFrame.code`) instead of its function object: a return takes them
  back with two loads instead of three, and the call writes the
  instance, one store more. So do a suspended call (`saved`), a host
  function's caller and a trap's place. A frame is 4 bytes larger on a
  Cortex-M4: a task starts with 16 (`WM_STACK_START` / 32), 64 bytes.
- **What the loops load of an instance** (its bytes, its memory and
  size) is loaded again only when a call moves to another one, and in
  place when a return does; the register loop's return loads it always,
  as before: a test there cost every record an instruction on x86, the
  compiler no longer giving each its own dispatch.
- **Snapshots** number functions across the group as now, an index in
  its instance: a frame's number is its instance's base plus its index,
  from its code (`code - m->codes`). A frame running another instance's
  code through an import was numbered by that import before; now by
  the function in its own instance, which the group holds. The format
  does not change: a snapshot written before loads after (an import's
  number gives its target's code and instance).
- **Code images** written before are refused (the build's tag counts
  the records and their handlers) and written again.
- **`wm_trace`** gives an instance and an index (`WmTraceFrame`) instead
  of function objects, and `wm_func_name` names a module's function by
  its index. The kernel's trace (`os.c`) changes with it. The engine has
  no release yet: the old form goes.

What it saves, a Cortex-M4, each instance: 24 bytes for each function
that does not leave it. The table's programs: `arduino_core` 3192 to
576 bytes, `task_output` 1368 to 120; `libc.so` in each program that
links it 30816 to under 2 KB (its table's 33, the exports the program
imports, 43 in its test). `funcs`, 4 bytes a function, stays.

### Why

- **RAM where it is shortest, for everything**: a task, a process, a
  library and a module of services all pay it, and a library the most:
  with objects only where functions leave, a large library (a C library,
  graphics) costs a program what it uses of it.
- **No work in the hot loop**: the register loop decides when it
  predecodes; in place, one comparison more.
- **The engines that compile WebAssembly do the same**: a call within a
  module passes the instance along, and an object for a function is made
  only when it is referenced (it is in a table, exported).

### Instead

- **Objects made at the first call**: a check for a missing object on
  every call in both loops, an allocation inside the loop, and it saves
  only what is never called (`arduino_core` 46 functions of 133, here
  all but 24).
- **One object per function for the whole module, shared by its
  instances**: saves only where a module has several instances; a
  frame must keep the instance anyway.
- **As now**: a program of 50 to 130 functions pays 1.2 to 3.2 KB of
  objects in each task, a C library linked dynamically 30 KB in each
  program.

### Built

- `WmCode` keeps its type's slots; the running function is its code and
  instance everywhere a `WmFunc` stood for it: frames, a suspended call,
  a host function's caller, a trap, the code cache's pins, the memory's
  users. `wm_instance_func` makes an object the first time a function is
  a value; `own_funcs` goes, an instance keeps only its imports' stubs.
- The register loop: a record of its own for a call within the
  instance (`R_CALL_OWN`, the index among the module's own functions).
  The loop in place: `call` compares the index with the imports.
- `wm_trace` gives `WmTraceFrame` (module, index), `wm_func_name` takes
  them; `wm_instance_export` takes the instance unqualified, as it may
  make the export's object. The kernel's trace (`os.c`) changes with it.
- Found on the way, there before: a snapshot read short of heap where
  its frames are checked (`walk`) said "does not fit" instead of
  "exhaustion", so a task coming back from swap ended instead of waiting
  (the kernel's `task_swap`, its limits moved by this change).

### Checks

- `tools/check.sh`, all of it: the spec suite (27724 passed), every
  build of it (predecoded, in place, swapped, paged, code moved, images,
  32-bit, as on chips), snapshots between builds, linking and kept
  memories under AddressSanitizer, the fuzz finds; the kernel's tests
  with its trace changed, 92 plain, 92 paged, 90 sanitized.
  wasm-rtos-dylink's test, 94 (89 with UBSan).
- An instance, measured on a computer (64-bit, the program's memory
  aside): `arduino_core` 6064 bytes less, `fs_tar_read` 4880,
  `task_output` 2880; a module of 48 functions (WASI as a .wasm,
  wasm-rtos decision 21) 3360 to 800.
- Speed on a computer, best of several: fib(35) in place 132 to 127 ms,
  predecoded 133 to 124; through `call_indirect` the same. CoreMark in
  place 815 and 812 to 925 and 927 (+13%: the instance's loads stay
  where they were), predecoded 3565 to 3572.
- Flash: AVR, the Uno's build (`WM_TINY`) 29288 to 29858 bytes (+570:
  the objects made when needed, errors carried out of segments), the
  full build 36964 to about 37230. A Uno program saves 14 bytes of RAM a
  function (`WmFunc` on AVR) that is never a value.
- `test/funcs.c` (in `check.sh`, both loops, AddressSanitizer): an
  export asked for twice is one object and nothing is made the second
  time, a table's element and `ref.func` of it the same object, `ref.func`
  of a function never a value makes one once, a call within the
  instance; every byte back. Broken on purpose (objects not kept): four
  of its eight checks fail.
- ESP32 (esp32dev), the kernel's board checks, the same board, code
  images in the store as at main (the first run after a build writes
  them again: its heap and queue numbers are those of code still in
  RAM): 27 of 27 both, nothing leaked. CoreMark 22.87 to 22.85, fib(24)
  168 to 160 ms, 500 round trips through queues 33 and 34 ms; 23
  programs at once took 215512 bytes of heap, now 208276 (315 bytes less
  each); a task swapped out frees 15260 bytes, 15524 before. On the way:
  the instance compared at every call in the register loop, CoreMark
  22.46; a call within the instance straight in and the return testing
  for a change, 22.96 and fib 156 ms, but 3.9 percent more instructions
  on x86 in CI's count; as built, +0.75 there.
- Black Pill (STM32F411, the engine's heap of 104 KiB), main then this,
  the same board: 25 of 25 both, nothing leaked. CoreMark 10.91 to
  11.18, fib(24) 319 to 307 ms, 500 round trips 70 ms both; 12 programs
  at once where 11 fitted (8655 bytes of heap each, 8933 before); a task
  swapped out frees 15280 bytes, 15544 before.
- The Uno: its build measured (above), the board not run.

### Steps

| # | What | Where | Status |
|---|---|---|---|
| 1 | The paper (this), the measurements | docs | done |
| 2 | Frames with instance and code, calls of own functions from the module, objects where functions leave; spec tests, snapshots, speed on the Mac | source | done |
| 3 | `wm_trace`, `wm_func_name`; the kernel's trace | `wm_instance.c`, wasm-rtos `os.c` | done |
| 4 | Snapshots: frames by instance and index, the format unchanged (an old snapshot loads) | `wm_snapshot.c` | done |
| 5 | Tests of their own: an export asked for twice is one object, a table's element and `ref.func` the same one; the objects an instance makes counted | `test/funcs.c` | done |
| 6 | Boards: ESP32, Black Pill, speed and the heap of a task; the Uno's size | board tests | to do |

## 34. A host may count its functions' calls

**Decided and built (2026-12-04).** Found running an Arduino display
library unmodified on an ESP32: a screen fill took seconds, and nothing
said where. The user: «делай сначала профилировщик».

### Problem

A program that is slow on a board can be slow in its own code, in the
host functions it calls (the kernel, a driver, the board's port), or in
how often it calls them. The engine counted none of it on a board:
`WM_PROFILE` is a desktop build that counts records for tuning the loops,
and fuel counts instructions per task, not where they go.

### Decision

- **Counted host functions**: `wm_set_profile(&profile)`, with the
  host's clock (`now`, in its own units: processor cycles). Host functions
  made after it are made counted: their block starts with the host's
  function and user, the profile and two counts, and the function's object
  calls through one more function that reads the clock before and after.
  `wm_host_function_counts(func, &calls, &time)` reads them. Time in wasm
  that a host function calls back into counts as its own.
- **The loops are not touched**: a counted function is one call deeper;
  nothing is tested per instruction or per call. A host that never calls
  `wm_set_profile` links none of it (as decision 29's register loop).
  `wm_set_profile(NULL)` stops counting the functions made next; those
  made counted stay so, and are freed as such.
- **Where a suspended call stands**: `wm_frames(runtime, out, max)`, the
  functions it is in, innermost first, as `wm_trace` gives a trap's
  (`WmTraceFrame`, decision 33): a host samples where programs spend their
  instructions by reading it when a slice ends.

### Why

- Measured on the board, not guessed: the kernel's profile (wasm-rtos
  decision 22) on an ESP32 drawing to an ST7735 found 74.5 us in each
  call of the bus and a third of the program's time in the Arduino core's
  own `SPIClass::device()`, which no guess had named.
- Zero cost where it is not wanted, as every part added by a call.

### Instead

- **A test per host call in both loops** (a counter when a profile is
  set): every program pays a branch at every host call.
- **The host wraps its functions itself**: three makers (the kernel's
  tables, the devices', WASI's) would each need it, and the vm's own
  WASI could not.
- **Sampling only**: says where wasm is, not how long a host function
  takes or how often it is called.

### Checks

- `test/profile.c` (both loops, AddressSanitizer): a function made before
  the profile counts nothing, one made under it counts 1000 calls of 10
  units each; a call stopped by fuel stands in `inner` called from `run`,
  named from the name section, and nowhere once it ends; a counted and a
  plain function freed after the profile went. Broken on purpose (calls
  not counted): it fails.

## 35. A system is a list of parts

**Decided (2026-12-05), the engine's part built.** Before 1.0 the user
wanted every piece to be one that can be put in or left out, native or a
`.wasm`, "like Lego bricks", and did not like a function to call for each
(«мне просто идея функции add не нравится»). Weighed: calls, build
flags, linker sections, weak symbols, a WIT world, a manifest, services
as tasks. Chosen: a list of parts — «реально лучше чем add».

### Problem

Every piece a host could add had a call of its own (`wm_fast_add`,
`wm_paging_add`, `wm_set_allocator`, the kernel's and the devices' many
more), spread over a host's start; and every host found its imports with
a resolver of its own, comparing names by hand. The kernel had tables of
host functions with signatures, the devices calls of the same shape, the
Uno's example `name_is`: one thing, done in four places.

### Decision

- **A part** is a constant structure whose first field is its kind
  (`WmPart`, a pointer to the `WmPartKind`); a part with nothing more to
  say is the kind alone (`wm_fast`). The kind attaches it (`kind->attach`,
  given the structure) and may detach it, so the code that attaches knows
  no kind but the list, and a kind no list names is not linked. The kind
  is a pointer, not a nested structure, so an initializer needs no second
  braces: `{ &hw_pin, "led", 2, HW_GPIO_CAN_OUTPUT, 0 }`, the same in C
  and in C++ (checked with clang, gcc for Xtensa, AVR and ARM under
  `-Wall -Wextra -Werror`).
- **First the list was of one structure for every part, `{ kind, what,
  name, a, b }`, written by macros (`HW_PIN(...)`, `OS_CLOCK(...)`).** The
  user turned that down before 1.0: «я хотел и от макросов таких
  отказаться так же никто не делает». Ports and devices are typed
  structures, as drivers are in kernels; the fields have names, and the
  list is pointers to them. Nothing is copied: a part stays while it is
  attached (`static const`, in flash).
- **A host gives one list**: `wm_parts_attach(parts, count)`, pointers to
  parts. In order; on an error the parts that call attached are detached
  again, the last first, and `wm_part_failed()` names the part. A list may
  hold a list (`WmPartList`): a board, a set of libraries.
- **Later**: `wm_part_attach` and `wm_part_detach` while the engine runs;
  what is attached later is seen by modules instantiated after it.
  `wm_parts_detach_all` at shutdown, the last first.
- **The engine's parts**: `wm_fast`, `wm_paging`, `WmAllocatorPart`
  (first in a list: what was made before would be freed by another
  allocator; kind `wm_allocator` or `wm_code_allocator`), `WmHeapPart`
  (the engine's own heap in memory the host names, both allocators, first
  in a list), `WmProfile`, `WmPager`, `WmFramePool`, `WmCodeImages`,
  `WmStoreLimit`.
- **Host imports**: tables (`WmHostImports`, kind `wm_host_imports` or
  `wm_host_imports_first`) of `{ name, signature, function }` under a
  module name, or with a `find` for several names and versions; asked in
  the order attached, the first that has a name links it, and a `find` is
  asked once more with `absent` after all found none (WASI: ENOSYS). Each
  function is made once from its signature and shared by every module
  (`wm_host_function_shared`), kept while a table is attached. A host
  links by them with `wm_host_imports_resolve` (the module as its
  context), or calls `wm_host_import_find` from a resolver of its own.
- **The kernel and the devices** give kinds of their own on top (objects,
  ports, buses, pins, file systems, loaders, `.wasm` providers): the same
  list, one type, defined here because the engine is the lowest layer and
  runs without them (the Uno).

### Cost

- Nothing per call: parts are attached once, imports bound when a module
  is instantiated, and a call to a bound import is direct, as before.
- Flash: the list and the parts are constants; RAM: one record per
  attaching call and one per table (two pointers), none per part.
- A resolver that falls back to the tables inside `wm_instance_new` cost
  the Uno 22 bytes in every build; the host names
  `wm_host_imports_resolve` instead, and a build that does not carries
  none of it (the Uno: 29966 bytes, as before).

### One model

The functions that became parts (`wm_fast_add`, `wm_paging_add`,
`wm_set_allocator`, `wm_set_code_allocator`, `wm_set_profile`,
`wm_set_pager`, `wm_set_frame_pool`, `wm_set_code_images`,
`wm_set_store_growing`, `wm_heap_use`) left the public headers once every host listed parts
(the kernel, the devices, the tests, the examples, the boards): the
user chose one model for 1.0 over keeping them as a lower layer. They
stay inside the engine, where the kinds call them.

## 36. The compiler is asked what it can do, never named

**Decided (2026-12-10).** The user wants every brick of the system bound
to no platform and to no compiler: what a compiler adds is used where it
says it has it, and the engine is still built by any C compiler.

### Problem

The engine called GNU C's builtins with no other way: counting bits
(`__builtin_clz`, `ctz`, `popcount`) in the numeric instructions, copies
(`__builtin_memcpy`), branch hints (`__builtin_expect`), attributes
(`noinline`, `always_inline`, `cold`, `unused`, `fallthrough`). A
compiler without them could not build it; where they were tested, the
test was the compiler's name (`__GNUC__`), which says nothing of what it
has.

### Decision

- **One place**, the section *The compiler* of `wm_config.h`, asks the
  compiler: `WM_HAS_BUILTIN(name)` (`__has_builtin`; GNU C from before it
  has every builtin used here) and `WM_HAS_ATTRIBUTE(name)`
  (`__has_attribute`). The rest of the engine uses only what that section
  defines: `WM_LIKELY`, `WM_UNLIKELY`, `WM_NOINLINE`, `WM_COLD`,
  `WM_ALWAYS_INLINE`, `WM_FALLTHROUGH`.
- **Each has a plain C fallback**: the bare condition, nothing; the bit
  counts are loops (`wm_exec.c`, `wm_heap.c`).
- **Copies are the standard `memcpy`**, which every C compiler has and
  expands in place. First they were `__builtin_memcpy`, kept inline even
  under `-fno-builtin`; the user found the macro for it no clearer, and no
  build of ours turns builtins off. The machine code on the chips is the
  same; on a Mac, clang orders one load of the loop in place differently.
- **Plain C where it says the same**: the function a header defines for
  every file is `static inline`, so a file that does not call it is no
  warning (no `unused` attribute); a compile-time check is
  `_Static_assert`, not an array of size -1.
- **The standard is named**: every build is `-std=c11`, the standard the
  engine is written in, where it was `-std=gnu99`, which it no longer was
  (`_Static_assert`). GNU C is still used where the compiler has it
  (computed goto). The tools that read a clock ask for POSIX themselves
  (`_POSIX_C_SOURCE`). The machine code on the chips is the same; on a
  Mac, clang gives the translator one instruction less.
- **The bit counts with builtins are macros**: a function around a
  builtin, even inlined, changed the registers of the numeric
  instructions around it (Mac clang -O2, Xtensa GCC -Os), one instruction
  less on one, three more on the other; a macro gives the compiler the
  same text as before.
- **Computed goto** is the one part of GNU C no test can ask for, so the
  dialect decides it (`__GNUC__`, defined by every compiler that speaks
  it); a switch elsewhere.
- **A build may set any of them**, `WM_HAS_BUILTIN` and
  `WM_HAS_ATTRIBUTE` included: `tools/check.sh` builds the engine as
  standard C alone (`-std=c11 -pedantic-errors`, both 0, no computed goto)
  and runs the spec suite and the heap's test on it.

### Measured

The objects of every source, code and data, compared byte for byte
before and after: the same in 10 builds — Mac clang -O2, -O1 with
checks, -O2 with a switch; Xtensa GCC 14.2 -O2 and -Os; ARM GCC 12.3
Cortex-M4 -O2; RISC-V GCC 14.2 -O2; AVR GCC 7.3 -Os for an ATmega328P,
with `WM_TINY`, and an ATmega2560 with inline operations and computed
goto. Standard C alone: spec suite 27 724 passed, 0 failed (with ASan and
UBSan).

## 37. Errors: one set of codes for every brick

**Decided and built (2026-12-10).** The user asked why every brick had
errors of its own, and for the way the best systems do it.

### Problem

Four kinds of error for one system, and conversions between them:

| Brick | Gives | How the next one reads it |
|---|---|---|
| engine | `WmResult`: a static string, its kind first (`"trap: integer divide by zero"`), 109 texts | its own code and the kernel compare the start of the text (`strncmp(r, "exhaustion", 10)`, about 20 places) |
| devices | `HwStatus`: 34 values, the kernel's among them (`QUEUE_NOT_FOUND`, `MUTEX_NOT_FOUND`, `TASK_DEAD`) | a part's result is made a string again (`HW_PART_ERROR`) |
| kernel | `OsStatus`, a `typedef` of `HwStatus` | `hw_abi_error` maps it to a program's code; `HW_STATUS_BUSY` is `EBUSY` in one place and `EINUSE` in another |
| programs | `-WR_E…`: 24 codes, frozen with ABI 1.8 | — |

The texts cost flash and, on AVR, RAM (`WM_TERSE_ERRORS` keeps only the
kind: 2.3 KB of flash and 2 186 bytes of RAM on an Uno); the kind of an
error is found by comparing strings; a lower brick holds the names of an
upper one. Programs alone had the right model: one flat set of codes,
each with one meaning.

### Decision

- **One set of codes, in the lowest brick**: `wm.h` defines `WM_E…`,
  positive numbers, the same as the programs' `WR_E…` for the 24 they
  share (`WM_ENOMEM 4`, `WM_ENOTFOUND 6`, `WM_ETIMEOUT 7`…), and a few
  only hosts see: `WM_EUNLINKABLE`, `WM_EINPROGRESS`, `WM_EROFS`,
  `WM_EIO`. Fixed numbers, not the C library's `<errno.h>`, whose
  numbers differ from one library to another: snapshots and the ABI are
  the same on every device.
- **Every call of every brick returns `int`**: 0, or a negative code.
  `WmResult`, `HwStatus` and `OsStatus` go. A call that has a count or a
  value to give returns it, positive.
- **Codes mean one thing each, and say what kind of failure, not of
  which object**: `-WM_EBADH`, not "mutex not found"; the call says it
  was a mutex. A directory's end is `-WM_ENOTFOUND`, as programs have
  always been told; a loader's "not mine" is `OS_NOT_MINE`, positive, no
  failure.
- **Every string that carried a reason became one**: the kernel's last
  error keeps the code and the reason (its text only for the one detail
  made at run time, which imports are missing); a device that did not
  come back from deep sleep and a task lost on restoring the system give a
  reason, not a text; streams that failed give their own status, not a
  string compared by address.
- **The engine's kinds are codes too**: a module malformed or invalid is
  `-WM_EBADPROGRAM`; unlinkable `-WM_EUNLINKABLE`; a trap `-WM_ETRAPPED`;
  out of memory or of call stack (the standard's exhaustion)
  `-WM_ENOMEM`; not built or not listed `-WM_EUNSUPPORTED`. The spec suite
  checks only these kinds.
- **A call that stopped is no failure**: out of fuel, yielded, waiting
  for a frame or for memory return a positive value (`WM_STOP_FUEL`,
  `WM_STOP_YIELD`, `WM_STOP_PAGE`, `WM_STOP_MEMORY`), to go on with
  `wm_resume`: 0 done, above 0 stopped, below 0 failed. They were strings
  told apart by their address.
- **The exact cause apart from the code**: `wm_fail(code, reason)` keeps
  the reason and returns `-code`; `wm_last_reason()` says which rule a
  module broke, why a call trapped or why a part was refused
  (`WM_REASON_INTEGER_DIVIDE_BY_ZERO`), as a signal's code says why a
  process stopped. The engine runs on one thread at a time, so one value
  is kept, as `errno` is. A trap in the loops keeps only the reason, a
  small constant; the code is made from it where the call ends.
- **Each brick its own reasons, one mechanism**: a reason is a 16-bit
  number, and each brick owns a range of them (the engine from 0, the
  devices from 0x1000, the kernel from 0x2000, dylink from 0x3000), its
  list in a file of its own; the engine knows none but its own.
- **Texts are parts**: each brick has one listing its reasons' texts
  (`wm_error_texts`, `hw_error_texts`, `os_error_texts`, `dylink_error_texts`:
  a table and its first reason), and `wm_reason_text(reason)` looks in
  those attached; not listed, no byte of text, and a cause prints as its
  number. `WM_TERSE_ERRORS` and `HW_PART_ERROR` go.
- **Programs see what they saw**: `hw_abi_error` becomes `-code` for the
  24 shared codes; the host-only ones map as before (`WM_EROFS` to
  `WR_EUNSUPPORTED`, a handle's object not found to `WR_EBADH`).

### Devices' and kernel's statuses to codes

| `HwStatus` / `OsStatus` | Code | Programs see |
|---|---|---|
| `OK` | 0 | 0 |
| `ERROR` (one use) | `WM_EIO` | `WR_EINVAL` |
| `INVALID_ARGUMENT`, `NOT_WAITING` | `WM_EINVAL` | `WR_EINVAL` |
| `OUT_OF_MEMORY` | `WM_ENOMEM` | `WR_ENOMEM` |
| `WASM_ERROR` | `WM_EBADPROGRAM` | `WR_EBADPROGRAM` |
| `TASK_DEAD` | `WM_EDEAD` | `WR_EDEAD` |
| `TASK_`, `QUEUE_`, `MUTEX_`, `SEMAPHORE_`, `EVENT_GROUP_`, `TIMER_NOT_FOUND` | `WM_EBADH` | `WR_EBADH` |
| `FILE_NOT_FOUND` | `WM_ENOTFOUND` | `WR_ENOTFOUND` |
| `BUFFER_TOO_SMALL` | `WM_ETOOLONG` | `WR_ETOOLONG` |
| `UNSUPPORTED` | `WM_EUNSUPPORTED` | `WR_EUNSUPPORTED` |
| `READ_ONLY` | `WM_EROFS` | `WR_EUNSUPPORTED` |
| `OUT_OF_BOUNDS` | `WM_EFAULT` | `WR_EFAULT` |
| `QUEUE_FULL`, `SEMAPHORE_FULL` | `WM_EFULL` | `WR_EFULL` |
| `QUEUE_EMPTY` | `WM_EEMPTY` | `WR_EEMPTY` |
| `TIMEOUT` | `WM_ETIMEOUT` | `WR_ETIMEOUT` |
| `BUSY` of the devices (taken by another) | `WM_EINUSE` | `WR_EINUSE` where a device is opened, `WR_EBUSY` elsewhere, as before |
| `BUSY` of the kernel (a task or store busy, a wait cancelled by a suspension) | `WM_EBUSY` | `WR_EBUSY` |
| `NOT_OWNER` | `WM_ENOTOWNER` | `WR_ENOTOWNER` |
| `ABORTED` | `WM_EABORTED` | `WR_EABORTED` |
| `LIMIT_REACHED` | `WM_ELIMIT` | `WR_ELIMIT` |
| `NOT_A_DIRECTORY`, `IS_A_DIRECTORY` | `WM_ENOTDIR`, `WM_EISDIR` | the same |
| `NACK`, `BUS_ERROR` | `WM_ENACK`, `WM_EBUS` | the same |
| `END_OF_DIRECTORY` | `WM_ENOTFOUND` | `WR_ENOTFOUND`, as before |
| `PENDING` | `WM_EINPROGRESS` | — (never reaches a program) |
| `NO_READY_TASKS` | `WM_EEMPTY` (nothing to run) | — |

### Why

One flat set of negative codes for every layer, each code with one
meaning, the detail kept apart and the texts in a table of their own, is
how operating systems in C report errors, large and embedded alike:

- **Every call returns 0 or a negative code**, from the scheduler to the
  drivers, with fixed numbers of the system's own rather than a C
  library's; pointers that may fail carry the code in place of the
  pointer.
- **The detail beside the code**: a process stopped by a fault gets the
  signal and, apart from it, the cause (an integer division by zero);
  a fatal error of an embedded kernel comes with a reason code; a file
  call that failed leaves the last error of the process to ask for.
- **Texts apart**: a function or a table turns a code into words, which
  a system may leave out or translate.
- **Codes per object** (a queue's "full", a semaphore's "full") are found
  only in small real-time kernels; codes with a subsystem packed into
  their bits in one desktop system; one system that grew two sets of
  errors from two kernels still converts between them.

WASI defines its errors the same way, and it is the programs' model
already. Comparing a number is cheaper than comparing a string, and a
build that wants no text carries none.

### Instead

- **Strings, as now**: the kind found by comparing text; flash and RAM
  for every message; a lower brick naming an upper one's objects.
- **Named string constants, compared by their address** (the engine's
  first form; an interpreter of WebAssembly does so): no table and the
  text at hand, but every text always in flash and, on AVR, in RAM; an
  address cannot reach a program through the ABI nor a snapshot, so
  programs would still need numbers and a conversion; no `switch` on it.
  Ours had lost even the names: literals compared by their first words.
- **The C library's `errno` values**: they differ between libraries, so
  the same program would get other numbers on another board.
- **A code per object and cause** (`QUEUE_NOT_FOUND`): grows with every
  object, and says what the call already says.
- **The cause inside the code** (kind in the high bits, cause in the low):
  every comparison has to mask; codes stop being the programs' codes.

- **Each brick's reasons in a list of its own** (`wm_reasons.def`,
  `hw_reasons.def`, `os_reasons.def`, `dylink_reasons.def`), the line
  giving name, code and text once; the enum, the code of each and the
  texts are made from it. A failure is `WM_FAIL(name)` (`HW_FAIL`,
  `OS_FAIL`, `DYLINK_FAIL`).
- **A trap in a loop is one cold call**: `TRAP_WITH(reason)` calls
  `trapped_with`, which notes where for the trace and fails with the
  reason; nothing is shared between the places. The reasons' codes are a
  table in flash. A host function's trap (`wm_trap`) keeps its reason with
  its code, taken when the function returns.

### Measured

| | Before | After |
|---|---:|---:|
| Uno, `WM_TINY` (`tools/avr-size.sh`), flash | 29 970 B | 30 500 B |
| Uno, the whole standard, flash | 37 446 B | 38 156 B |
| Uno, static RAM | 194 B | 78 B |
| ATmega2560 mini OS (examples), flash | 50 938 B | 51 648 B |
| ATmega2560 mini OS, static RAM | 1 478 B | 1 194 B |

On AVR every text was in RAM; now a build carries none unless it lists a
table of texts. The flash grew by a call at each of the places that fail
outside the loops.

The loops' functions, bytes (GCC 14.2 and 12.3, `-ffunction-sections`):

| | `run_fast` before | after | `wm_execute` before | after |
|---|---:|---:|---:|---:|
| Xtensa -O2 | 9 544 | 9 538 | 7 522 | 7 648 |
| Xtensa -Os | 8 205 | 8 065 | 5 957 | 5 817 |
| ARM Cortex-M4 -O2 | 14 284 | 14 542 | 10 328 | 10 316 |
| RISC-V -O2 | 18 514 | 18 242 | 13 764 | 13 828 |

Speed, each pair flashed one after the other, fresh firmware both:

| | Before | After |
|---|---:|---:|
| Mac CoreMark, instructions retired (fixed work, least of 5) | 220.11 M | 220.27 M (+0.07%) |
| ESP32 CoreMark (twice each) | 18.12, 18.12 | 18.43, 18.43 (+1.7%) |
| ESP32 queue, 500 round trips | 46, 42 ms | 29, 30 ms |
| Black Pill CoreMark | 11.19 | 10.97 (−2.0%) |
| Black Pill fib(24), queue | 303 ms, 59 ms | 301–305 ms, 58–59 ms |

The work is the same (the Mac's count). On the Black Pill ARM GCC 12 gives
`run_fast` other registers: the loop's state in high ones, 156 loads and
many adds in their 32-bit forms. Four causes were tried and were not it
(the traps' exits, the runtime's new field, the reason stored without a
call, `to_integer` specialised again; experiments). The user kept the
change for the clearer code.

Checks: the spec suite 27 724 passed, 0 failed (also as standard C
alone); the kernel's tests 94, paged 94, with ASan and UBSan 92, all
passed; dylink's four builds; the examples, 24, and the mini OS for AVR;
the ABI's check (1.8, unchanged).

## 38. The allocator is a part only; a list's order does not matter

**Decided and built (2026-12-10).** The user asked to turn settings into
parts (`WM_HAS_ALLOCATOR` was next) and to end the rule that some parts
must come first in a list.

### Problem

- Two mechanisms chose the engine's allocator: the setting
  `WM_HAS_ALLOCATOR` (0 on AVR, by the platform's name) and the part
  `WmAllocatorPart` / `WmHeapPart`. Built with 0, the part attached and
  did nothing: the host's allocator was silently not used.
- An allocator had to be first in a list, and the check for it was not
  exact: it refused an allocator after any other part, yet let one in
  after the host had already allocated (a store made before the list),
  whose blocks the new allocator would then free.
- Parts that allocate when they attach (host import tables, drivers,
  mounts, page stores, loaders) depended on where the allocator was
  listed.

### Decision

- **One path**: every allocation goes through one pointer, set to the C
  library's allocator (a `WmAllocator` over `realloc` and `free`) until a
  host lists its own. `WM_HAS_ALLOCATOR` and its `__AVR__` default are gone,
  and `WM_STORE_BYTES` no longer needs it.
- **The exact check**: the C library's allocator notes that it gave
  memory; an allocator part is refused once it did, or once another
  allocator is set (`ALLOCATOR_COMES_FIRST`). A block is always freed by
  the allocator that made it.
- **Order does not matter**: a kind marked `first` (allocators: `wm_allocator`,
  `wm_code_allocator`, `wm_heap`) is attached before the other parts of
  the same call, wherever it is listed, lists inside lists too. A call
  attaches in two passes, each in the list's order; an error undoes both,
  and detaching goes the other way. Nothing in `wm_part.c` knows a kind
  but the list.

### Why

An allocator can only be chosen before the first allocation, so it was in
effect chosen at start; the setting duplicated that and took the choice
from the host. Whether the code goes through a pointer is a cost of the
engine, not a feature a host turns on. The order of a list is a rule a
host had to know and that nothing checked; the kind knows it comes first,
so the list does it.

### Instead

- **Keep the setting, refuse the part when it is 0** (as paging with
  `WM_FRAME_SIZE 0`): no cost anywhere, but two mechanisms and a switch per
  build. The user preferred one path.
- **The allocator chosen when linking** (a host defines the function, the
  library's default in its own archive member): 0 bytes, but it works only
  when the engine is linked from an archive, and the allocator is no
  longer in the list.
- **Sort by kind in the host's list** (allocators first by rule): what was
  there; a rule a host must know.

### Measured

| | Before | After |
|---|---:|---:|
| Uno `WM_TINY` (`tools/avr-size.sh`), flash / static RAM | 30 500 / 78 | 30 702 / 82 |
| The engine's code, ARM Cortex-M4 -O2 | 97 485 | 97 473 |
| Xtensa -O2 | 108 275 | 108 194 |
| RISC-V -Os | 97 381 | 97 431 |
| `wm_part.c`, ARM -O2 | 906 | 1 058 |

On the Uno the cost is the layer itself: four functions over one pointer
(192 bytes) and calls GCC no longer shortens (it knows `calloc` gives
zeros, not what the wrappers give), less the C library's `calloc`. Each
`WmPartKind` grows by its padding, 4 bytes on 32 bits. `attach` is cold
(`WM_COLD`): inlined into both calls it was 316 bytes more. The Uno's
budget is 30 720 bytes: 18 are left.

Black Pill (`blackpill-os-nano`, the board's checks, its heap as `WmHeapPart`),
each flashed fresh one after the other:

| | Before | After |
|---|---:|---:|
| Flash (text) | 199 444 | 199 652 |
| CoreMark | 11.02 | 11.02 |
| fib(24), queue 500 round trips | 305 ms, 58 ms | 305 ms, 58 ms |
| Checks | 25/25 | 25/25 |

ESP32 (`esp32dev-test-nano`, the C library's allocator, no allocator
listed), CoreMark over five code layouts (`PAD_LIB` 0, 16, 32, 48, 64):

| | Before | After |
|---|---|---|
| CoreMark | 18.64, 18.64, 18.43, 18.21, 18.21 | 18.64, 18.64, 18.65, 18.64, 18.64 |
| fib(24) | 162 ms | 161 ms |
| Checks | 27/27 | 27/27 |

The queue test moved from 30 to 53 ms in one build; it moves several times
over with the layout alone.

Checks: the spec suite 27 724 passed, 0 failed; parts (the new checks
broken once each, they fail); the kernel's tests 94, paged 94, ASan and
UBSan 92; dylink's four builds; hw's builds and simple host.

## 39. Traces always: names found when asked, traps noted on their cold exits

**Decided and built (2026-12-11).** Next in turning settings into parts:
`WM_HAS_TRACE`.

### Problem

- `WM_HAS_TRACE` was a setting chosen by the platform's name (0 on AVR),
  and on the Uno it cost 416 bytes of flash: 166 in the loader, which
  noted where the name section was in every module (8 bytes of RAM per
  module), and 250 in the loop, where each `TRAP(e)` wrote where it was
  in place.
- A part was no answer: noting where a trap was is three stores on the
  trap's own exit; a pointer to a part costs as much as they do, and the
  names need no pointer at all.

### Decision

- **No setting**: a runtime always notes where its last trap was;
  `wm_trace` always answers.
- **Names when asked**: `wm_func_name` finds the name section itself
  (`wm_module_custom_sections`), so the loader notes nothing and a module
  keeps no field for it. A host that never asks for a name links none of
  it. The loader still reads every custom section's name, as the standard
  requires.
- **Traps noted on cold exits only**: a `TRAP(e)` calls the cold
  `trapped_at`, a trap of the loop's own its cold `trapped_with` as before;
  no place writes the notes itself. A reason is passed as 16 bits.

### Why

The trace's cost was in how it was written, not in what it does: the
notes were copied into the loop's places, and the loader did work a name
lookup can do when asked. Written once, the trace costs about what the
setting that left it out saved, and one engine behaves the same on every
board.

### Instead

- **A part `wm_traces`**: a pointer on the trap's exit, null-checked, and
  the runtime's three fields kept anyway; no less code than the stores.
- **One function for every trap** (`TRAP_WITH` as
  `trapped_at(..., wm_fail_with(reason))`): the smallest everywhere (Uno
  30 680), but ESP32 CoreMark 18.64 -> 17.11 on all five layouts: the call
  of `wm_fail_with`, not cold, keeps each place in the loop's way.
- **That, with `wm_fail_with` cold**: ESP32 18.60, Uno 30 594, but every
  failure path of the engine moves: ARM +643 bytes, RISC-V +191.
- **`trapped_with` calling `trapped_at`** with a 32-bit reason: as fast,
  but the Uno at 30 746 bytes, over its budget; the 16-bit reason and the
  stores written in `trapped_with` bring it to 30 696.

### Measured

| | Before (`WM_HAS_TRACE` 0 on AVR, 1 elsewhere) | After (always) |
|---|---:|---:|
| Uno `WM_TINY` (`tools/avr-size.sh`), flash / static RAM | 30 702 / 82 | 30 696 / 82 |
| ATmega2560, full engine | 38 700 (no trace) | 38 822 |
| The engine's code, ARM Cortex-M4 -O2 | 97 621 | 97 433 |
| Xtensa -O2 | 108 397 | 108 242 |
| RISC-V -O2 | 129 011 | 129 069 |
| clang -O2 (Mac) | 151 522 | 151 459 |

Black Pill (`blackpill-os-nano`, the board's checks), flashed fresh,
the branch twice around main:

| | Before | After |
|---|---:|---:|
| Flash (text) | 199 652 | 199 468 |
| CoreMark | 28 211 ms (11.02) | 28 259 ms (11.00) |
| fib(24), queue 500 round trips | 305 ms, 59 ms | 305 ms, 58 ms |
| Checks | 25/25 | 25/25 |

ESP32 (`esp32dev-test-nano`), CoreMark alone over five code layouts
(`PAD_LIB` 0, 16, 32, 48, 64): 18.64 on each, before and after; the
board's checks 27/27, CoreMark among them 18.43 and 18.42, fib(24) 161 and
160 ms.

The Uno's budget (30 720 bytes) has 24 left. A module is 8 bytes of RAM
smaller. `test/profile.c` checks `wm_trace` for a trap in the loop and
one in a host function, with names; it fails when either note is broken.

## 40. A board's set is the user's: `wm_options.h`, one default for every processor

**Decided and built (2026-12-11).** The settings without platform names,
and the Uno's flash found in code.

### Problem

- Defaults were chosen by the platform's name (`__AVR__`, `__XTENSA__`,
  `ESP_PLATFORM`): inline numeric functions, dispatch, fusing, tables in
  flash, the stack and frame sizes, `WM_IRAM`. A board's needs were the
  library's choice, and a board the sources do not name got none of them.
- `WM_TINY` was a preset for one chip.
- The Uno had 24 bytes left of its 30 720, and the test program of 656
  bytes could not load on a real Uno: the most heap a module took while
  loading was twice what it kept (1 149 bytes against 585).

### Decision

- **`wm_options.h`**: the engine includes it when it is on the include
  path (`__has_include`); a board's set is the user's file, or `-D`.
  Every option has one default, the same on every processor; no platform
  is named in the sources. An AVR's set, as the size checks build it, is
  `tools/avr/wm_options.h`; a sketch's is in wasm-rtos-examples.
- **`WM_TINY`, `WM_IRAM` and `WM_PROGRAM_IN_FLASH` are gone**, and each
  stops the build saying what to set: the three `WM_HAS_...`, `WM_HOT`
  for where the loop goes, `WM_RD8` for how a program in flash is read.
- **`WM_SMALL_PROGRAMS`**, named by what it does: programs below 64 KiB,
  the side table in 16 bits a field. A block being read (`Control`) now
  keeps its numbers in the same widths (`wm_side_t`, `wm_count_t`): 38
  bytes on AVR, 22 now; a program whose slots pass the width is refused
  (`WM_REASON_PROGRAM_TOO_BIG`).
- **The stack of blocks grows by 4**, not by doubling: nesting is shallow,
  and a doubled stack sat unused through the load.
- **`WM_FUSE` is 1 everywhere** by default, as on every chip; it was 0 by
  the names of desktop processors, which now set it themselves. The checks,
  the fuzzers and CI build the unfused loop as the variant, where they
  built the fused one.
- **What a build leaves out is not read further**: without reference types
  their instructions fail at once, in the body and in `0xFC`; without i64
  a signed LEB is read in 32 bits.

### Why

A setting named by a platform hides what it does and helps no board the
sources do not know. One default and a file of the user's make every board
the same to the engine. The Uno's bytes came from work a small build does
not need, so every other build's code stays as it was.

### Instead

- Presets per board in the library: the boards' sets are the user's.
- One exit for an instance's failures: Uno +40 bytes
  ([experiments.md](experiments.md#one-exit-for-an-instances-failures)).
- Growing the side table by half, not doubling: it needs a capacity in
  every array `append` grows, where now the count alone says when to grow
  (decision 7).
- Counting first: decision 7.

### Measured

Objects compared byte for byte against `main`, each compiler with the set
that gives what `main` chose for it (`WM_INLINE_OPS 0` and `WM_IMM` inline
for Xtensa, `WM_FUSE 0` for clang): ARM, RISC-V, Xtensa and clang differ
only in `wm_module.o`, by the stack of blocks growing by 4 (with it as
before, all 16 objects are identical); AVR with `tools/avr/wm_options.h`
identical before the Uno's changes.

| | `main` | After |
|---|---:|---:|
| Uno, no validation, i64 or reference types (`tools/avr-size.sh`), flash / static RAM | 30 696 / 82 | 29 902 / 82 |
| ATmega328P, full engine | 38 496 | 38 150 |
| `wm_module.o`, ARM Cortex-M4 -O2 | 14 121 | 14 109 |
| Xtensa -O2 | 15 643 | 15 639 |
| RISC-V -O2 | 19 143 | 19 135 |
| clang -O2 (Mac) | 31 971 | 31 947 |

On a real Uno (Arduino core and `Serial`, the engine with the Uno's set),
a test program of 656 bytes: on `main` the firmware is 32 660 bytes of
32 256 and does not fit, and without the changes to loading the module is
refused for memory. After: it loads, the most heap taken while loading
1 061 bytes, and runs fib(15) in 321 ms, a loop of 20 000 in 3 841 ms,
a bubble sort of 64 bytes four times in 3 117 ms and a CRC-32 of 64 bytes
in 135 ms, the same results as on a computer. The spec suite passes in the
Uno's set and with `WM_SMALL_PROGRAMS` 1 and validation on (27 724 of
27 724).

On the boards, flashed fresh: the Black Pill's checks 25/25 twice, CoreMark
11.00 as on `main` (decision 39), fib(24) 304 ms, 500 queue round trips in
58 ms. The ESP32's checks 27/27 with its set in a `wm_options.h` (inline
operations off, immediates inline, the loop in IRAM as `WM_HOT`, what
`main` chose for Xtensa and `WM_IRAM` gave), CoreMark alone 18.64 on each
of five code layouts.

## 41. What stack a program needs, found from its code

**Decided and built (2026-12-11).**

### Problem

A host gives `wm_runtime_new` a stack and frames without knowing what a
program needs: a guess too small is a call that runs out in the middle of
the program's work, one too large is RAM held for nothing where the stack
is made whole at once, and the limit a growing stack (decision 27) may
reach. A program whose calls have no bound (recursion) is found only when
it runs out. A test sketch gave 256 bytes and 16 frames to a program that
needs 48 and none.

### Decision

- **`wm_module_stack_need(module, export, &stack_bytes, &frames)`** gives
  exactly what `wm_runtime_new` needs to call the export: 4 bytes or a
  frame less runs out. Each function of the module is validated again,
  noting its calls and the stack's height at each; the needs are then
  raised along the calls until they stop changing. Both loops use the same
  stack and frames, and a slot is 4 bytes on every processor, so the
  numbers hold in every build.
- **No bound is `-WM_ELIMIT`** (`WM_REASON_STACK_UNBOUNDED`): calls that
  can come back to a function on their path, or reach a call through a
  table the host can fill (imported, exported, or filled from a global).
  A table only the module fills holds the functions its segments name, and
  a call through it may reach any of them of its type. An export that
  reaches none of these keeps its bound, whatever else the module has.
- **A host function** takes the room of its arguments or results; what it
  calls back runs in a call of its own and is not counted.
- **The validator tells a hook of each call** (a function pointer in its
  state, NULL when loading), so the analysis is one function the linker
  drops when a host does not call it. On a board too small for it (an
  Uno, 3.4 KB) the host gives its numbers as before.

### Why

The numbers come from the program itself, are the same everywhere and are
exact, so a small board holds what a program uses and nothing more, and a
program that has no bound is known before it runs.

### Instead

- **Measuring the peak** (`wm_runtime_stack_peak`, decision 27): it
  depends on the run's inputs, and a path not taken is not counted.
- **A table of needs in the program's custom section, or numbers from a
  tool on a computer**: a step run before the board; the engine finds the
  same numbers from the code on the board.
- **The analysis linked into the loader**: 3.4 KB on AVR in every
  firmware; a hook is 70 bytes.
- **A cost per level of recursion** (a bound for a given depth): not yet
  needed.

### Measured

Objects against `main`: `wm_exec*` identical on clang, ARM, RISC-V and
Xtensa; only `wm_module.o` (the hook and the analysis) and `wm_error.o`
(the new reason) differ. With `-ffunction-sections`, ARM Cortex-M4 -O2:
the loader +104 bytes (`read_code` 5 308 -> 5 420, `read_codes` -8, the
hook 96), the analysis 1 388 bytes when called.

| | `main` | After |
|---|---:|---:|
| Uno, no validation, i64 or reference types (`tools/avr-size.sh`) | 29 902 | 29 972 |
| ATmega328P, full engine | 38 150 | 38 340 |

The needs: CoreMark 308 bytes and 5 frames; the
examples' simple programs 36 to 384 bytes; programs using `printf` have no
bound (the C library's `fflush` and `frexp` recurse).

On a real Uno with the prototype (the analysis linked in a test build),
the test program without its recursion: 256 bytes and 16 frames before,
48 and 0 exactly; free RAM at the end 267 -> 634 bytes, 44 bytes fails,
the time the same (7 095 ms). Black Pill, flashed fresh in turns (`main`,
this, `main`): CoreMark 11.00 / 11.01 / 11.00, fib(24) 304 / 305 / 304
ms, checks 25/25 each. ESP32 (the prototype, the same loop byte for
byte): CoreMark 18.64 on each of five code layouts before and after,
checks 27/27, flash +68 bytes.

## 42. Records counted at load, made at their size

**Decided and built (2026-12-12).** Less heap while a module's code is
made.

### Problem

Predecoding a module checks that every function's records can be made
(`wm_fast_predecode`, decision 21): each was made in the code area and let
go. Records were written from a guess, half a cell per byte of the body,
and grown by doubling while the old chunk still lived; the median is 0.66
cells a byte, the largest 1.41. For a 40 KB program with `printf`
(`printf_core`, 8.7 KB of body, 22.3 KB of records) the check held 52.8 KB
of chunks for them, beside the translator's work and the module's whole
side table: about 113 KB above what the module keeps. A Black Pill with
74 KB free (70.8 KB in one piece) ran `printf_core` in place for good in
the first such program; an ESP32 from its ninth.

### Decision

- **The check counts**: the translator runs with its cells in its ring
  (as when it finds a place), the places, the map and the branches'
  targets as when it makes them, so the same errors are found; nothing is
  taken from the code area.
- **`WmCode.cells`**: the records' size, counted at load or when last
  made; a function's records are then made at that size at once. 16 bits
  in the structure's padding on 32 and 64 bits; not there without
  `WM_PREDECODE`.
- No record is made more often than before: once at the check (counted
  now), once at the first call.

### Measured

A 40 KB program with `printf` (tour.wasm), computer: what the first
instance takes above what it keeps, 113 KB -> 62 KB. Copies of it, each
its own module, whose `printf_core` passes the check: Black Pill 0 -> 2,
ESP32 8 -> 15; whose `printf_core` gets its records at its call (22 304
bytes, exactly): Black Pill 0 -> 2, ESP32 12. Making them at a call is now
the limit: 75 to 85 KB for those 22 KB (the function's side table entries,
heights, labels, places and fixups beside the records). Board checks: Black Pill 25/25,
CoreMark 11.00 and 11.00, fib(24) 304 and 303 ms, least free heap during
CoreMark 8 888 -> 9 104 bytes; ESP32 27/27, CoreMark 18.43 and 18.63 (a
layout's spread), fib(24) 163 ms both.

## 43. A function's records made with nothing grown

**Decided and built (2026-12-12).** Counted first, then made at their size,
as decision 42 did for the records themselves, for everything else making
them takes.

### Problem

Making a function's records at its call (decision 21) took, beside the
records, its side table entries made again and the translator's arrays,
and three of them grew by doubling while the old copy lived: the entries,
the places of the map and the branches to fix. For `printf_core` (8.7 KB of
body, 22.3 KB of records) that was 77.4 KB at once. It was the limit after
decision 42: a Black Pill made those records in 2 copies of a 40 KB program
with `printf`, an ESP32 in 12.

### Decision

- **Each array made once, at a size the code gives**:
  - the function's side table entries: as many as at load (the count the
    module keeps for each function), so validating it again fills a table
    of that size (`side_room`);
  - the branches to fix: at most one for each branch target, which the
    translator's first pass over the body counts already;
  - the places of the map: one starts each segment (at a label or after
    what ends one), one stands at each call and return and at the end; the
    same first pass counts them.
- **Nothing grows**: more than counted is a bug, refused as
  `FUNCTION_TOO_LARGE`, not grown into.
- Only with the register loop (`WM_PREDECODE`): the loop in place has no
  translator, and its side table is made at load as before.

### Instead

- **The counts kept with each function** (a field for the places): 4 bytes
  a function on 32 bits; the first pass gives a bound as good.
- **Sizes of the module's arrays from the sections' counts** (the binary
  format gives them): measured, the doubling of those arrays is about 90
  bytes of an Uno's peak at load and 2 to 3% of larger programs'; decision
  7 stands.
- **Not keeping the module's side table at load** (the register loop makes
  each function's again when it needs them): the module is 22 KB lighter
  between loading and its first instance, but no more programs get their
  records at a call (Black Pill 2 and 2, or 0 as the heap happened to lie;
  ESP32 12 and 14); set aside.

### Measured

`printf_core`'s records made at its call, computer: 77.4 KB -> 64.8 KB at
once (records 22.3, entries 8.9, heights 8.9, places 12.4, fixups 7.1,
labels 3.6). Copies of the 40 KB program, each its own module, whose
`printf_core` gets its records at its call: Black Pill 2 -> 4, ESP32
12 -> 16. Board checks: Black Pill 25/25, CoreMark 11.00 and 11.01, fib(24)
303 ms both, least free heap during CoreMark 9 104 -> 10 616 bytes; ESP32
27/27, CoreMark 18.63 and 18.62, fib(24) 163 ms both. Uno flash 29 972 as
before.

## 44. Shared engine state is a structure

**Proposed.** The engine shares a TLB, execution and paging dispatch,
a list of runtimes, an allocation charge and an error reason across its
files. Put them in `WmEngine` and use its fields directly. The existing
host API uses a single instance.

The code cache and area, pager and frame pool, dispatch metadata, part
and import registries, and profiles hold their own state in structures.
Keep resources that can be linked independently in separate objects.
Putting the optional store limit callback in the growth check's
structure increased Uno RAM by two bytes. The callback slot stays separate.

### Measured

The AVR Uno size build is 29,972 bytes of flash and 82 bytes of static RAM
before and after. The full host check passed, including 27,724 spec checks,
portable snapshots, fuzz regressions and kernel tests. A short Mac
CoreMark run using the bench steady clock executed 24,771,468 Wasm
instructions in both builds. The median was 9 ms for each over eight
runs, at millisecond timer resolution. The ESP32 and
Black Pill firmware sizes are in the kernel's decision 25. Board run
times are pending.

## 45. The loader carries the store that owns its allocations

**Proposed.** The loader passes its store when it allocates a module,
tables or validation scratch space. The allocator keeps the original
charge when it resizes an existing block. A host allocator can allocate
engine memory during a load without that memory becoming the module's
charge. Scratch allocations for later validation are engine allocations.

### Measured

The host store test passed with and without byte accounting. The new
callback case fails on the former engine. The spec suite with accounting
passed 27,724 checks. The AVR Uno build used 29,976 bytes of flash
(previously 29,972) and 82 bytes of static RAM, unchanged. Board timings
are pending.

## 46. The allocator owns its selection and first-use state

**Proposed.** Keep the selected resize operation and the default heap's
first-use flag together in `WmAllocatorState`. The flag needs only one
byte. The allocator part still checks that selection happens before
the default allocator is used and before another allocator is installed.

### Measured

On the Uno size build, flash went from 29,976 to 29,970 bytes and static
RAM from 82 to 80 bytes. The host parts, heap and store tests passed
with ASan and UBSan, including store tests with accounting on and off.
Board timings are pending.

## 47. The engine owns its allocator state

**Proposed.** Put `WmAllocatorState` in `WmEngine`. One helper resizes
memory against that state. A zero-initialized state uses the C heap.
The allocator part still has to be selected before any default heap request
and before another part selects an allocator. The existing API still uses
one engine, and reallocation keeps the original store charge.

### Measured

Initializing the operation pointer to the default allocator placed engine
state in initialized storage. Use a NULL default and keep the dispatch
in one function to avoid duplicating the fallback at its callers.

| Size build | Flash before → after | Static RAM before → after |
|---|---:|---:|
| Uno | 29,970 → 29,964 bytes | 80 → 81 bytes |
| ESP32 test firmware | 453,504 → 453,464 bytes | 32,036 → 32,028 bytes |
| Black Pill test firmware | 207,864 → 207,832 bytes | 121,144 → 121,144 bytes |

The Uno RAM byte needs review. Board timings are pending.

## 48. A store uses its engine's allocator

**Proposed.** In builds that count allocations, each store names the
engine that allocates it and its charged blocks. The allocation header
already holds the store, so growing or freeing a block needs no new
per-block field. A store uses its allocator directly for its own
allocation and therefore does not need an allocation header itself.
The public constructor uses the default engine. The internal constructor
allows tests to select another engine. With accounting off, there is no
per-block ownership and the default allocator remains in use.

### Measured

The store tests passed with accounting on and off under ASan and UBSan.
A second engine's allocator handled allocation, resize, and deferred
release of a store's last block. The four focused kernel tests passed.
Uno remains at 29,964 bytes flash and 81 bytes static RAM. Board run
times are pending.

## 49. Part registration has an explicit owner

**Proposed.** Store the attached list and the failed part in the engine's
registry. Pass that engine through nested lists and rollback and to
`WmPartKind.attach` and `WmPartKind.detach`. The registration records
are allocated and freed by the same engine. The first pass installs
the allocator. The registry then reserves its record before the second
pass, so a failed record allocation cannot start an ordinary part
that has no detach callback. If the second pass fails, the unused record
is freed before unwinding the first pass. Parts without detach remain
installed if a subsequent callback fails.

The existing public registration entry points select the default engine.
The internal entry points can use another engine with parts that support
that owner. Kernel, device, linker and other shared implementations
accept the new signature. Their resource ownership will move separately.

### Checks

VM, kernel, device and linker sources passed the C11 syntax and
function-pointer type checks. Runtime tests and size measurements are
deferred until the structures are migrated.

## 50. Code image notifications follow the module's engine

**Proposed.** A code image part installs its observer on the selected
engine. Module loading and freeing find that observer through the store
owner where available; modules without an engine-bearing store use the
default engine. Detaching an older observer leaves a newer replacement
installed. A parse failure releases the loader's allocations without
sending an observer a free notification for an unpublished module.

### Checks

C11 compilation checks passed with normal settings and with byte
accounting and predecoding disabled. The image test now covers two
engine observers and notifications after a failed load. Runtime tests
and board measurements are deferred until the structures are migrated.

## 51. Each engine resolves imports through its own registry

**Proposed.** Move the tables and shared host functions to the engine.
Resolve by the importing module's store owner when it is explicit.
A custom table finder receives the same engine so it can construct
or reuse a function in the correct registry. The default API still uses
the default engine when there is no store owner. Each registry keeps
its allocation and the lifetime of its shared functions. Detaching
its last table releases its cache only after its clients are gone.
WASI and the kernel's service state still use the default instance.

### Checks

C11 syntax and callback types were checked. The parts test now covers
two engines with different targets under one import name, custom
lookup, and retention of the default cache after the second engine
detaches. Runtime tests and board measurements are deferred.

## 52. Host-call profiling follows the function's engine

**Proposed.** Each engine has its own selected profile and counted call
entry. The engine is already known when a host function is created or
freed. Use it also for internal counter queries, keeping the public
query on the default engine. The counted function's extra storage remains
in front of the function, so WmFunc and uncounted blocks do not grow.

Detaching a profile stops profiling new functions. Its callback must
still be alive while previously counted functions can call it. Keep the
counted entry so those functions can still be identified and freed.
This change is limited to host-call profiling.

### Checks

C11 syntax checks passed with normal settings and with predecoding
and byte accounting disabled. The profile test now covers per-engine
selection and freeing a counted function after detaching its profile.
Runtime tests and board measurements are deferred.

## 53. The engine allocator can carry a context

The allocator state can select an internal descriptor containing a resize
callback and its context. The existing public allocator part still uses
its original callback. Both selections go through the same startup check.
The descriptor and context live until all their allocations are freed.
This adds no per-block metadata and prepares the TLSF heap to receive its
owner explicitly.

### Measured

The standalone Uno size build uses 30,124 bytes of flash, up 22 bytes,
with static RAM unchanged at 89 bytes. The flash cost was accepted.
C11 syntax checks passed with store accounting on and with accounting
and predecoding off. Runtime and physical board tests are deferred.

## 54. An attached TLSF heap belongs to its engine

Put the allocator descriptor in the attached heap's arena and bind it
to the engine supplied to the part. Check the engine's allocator before
initializing the arena so a repeated attachment cannot reset live heap
metadata. The default engine's helpers obtain their heap through its
allocator state. The shared code cache still uses the default heap's
high end, and attaching a heap to another engine leaves that cache alone.

### Checks

The Uno size build still uses 30,124 bytes of flash and 89 bytes of
static RAM. On the Mac host the descriptor costs 16 bytes per attached
heap. A standalone heap retains its 56-byte fixed header. No block
header changed. C11 syntax checks passed with and without accounting
and predecoding. The heap regression for two arenas, repeat attachment
and high-end code allocation compiled. Runtime and board tests are
deferred.

## 55. Code-cache state belongs to the engine

Keep the module list, CLOCK position, byte count, limit and allocator
together in the engine when predecoding is built. The allocator part
configures the engine that receives it. The current execution path and
shared code area still use the default engine. A code allocator part
cannot replace that area's allocator while it holds chunks, so their
resize and free calls keep using the same allocator.

### Checks

The Uno size build is unchanged at 30,124 bytes of flash and 89 bytes
of static RAM. C11 checks passed with byte accounting and area checks,
and with byte accounting and predecoding disabled. The area regression
covers an allocator attached to another engine and a rejected allocator
replacement while chunks are live. Runtime and board tests are deferred.

## 56. Translated code chunks belong to their engine

Keep the chunk list and the span being written in the engine's code
area. Pass that engine through translation, allocation, compaction and
release. Room-making uses the same engine's cache and runtime list.
The public execution and code image paths still select the default
engine. An allocator part cannot switch a live area to another
allocator. Neither chunk nor span headers grow.

### Checks

The standalone Uno build is unchanged at 30,124 bytes of flash and
89 bytes of static RAM. C11 syntax checks passed in the checking and
minimal configurations. The area and image tests linked. The new area
case covers two simultaneous translations, a resize through the second
allocator and an independent release. Runtime and board tests are deferred.

## 57. A runtime follows its store's engine

A runtime's store already determines the owner of its stack and
frames. Use that engine for the runtime list and TLB as well, without
adding a field to the runtime. Resolve the owner before unlinking the
runtime from its store. Configurations without store accounting continue
to use the default engine.

With store accounting and paging or predecoding built, the guest
execution entry temporarily refuses runtimes from other engines.
Paging still invalidates the default TLB, and predecoded dispatch and
module eviction still use the default engine. Remove the guard once
those paths follow their owners.

### Checks

C11 syntax checks passed in three configurations, and the sanitizer
build of the store test linked. Its new case checks two runtime lists,
the TLB selection, buffer growth and release through the original
allocator, and refusal to enter the shared guest execution path. The
Uno size build is unchanged at 30,124 bytes of flash and 89 bytes of
static RAM. Runtime and board tests are deferred.

## 58. Address spaces follow the memory's engine

Address space numbers belong to the engine that owns the TLB using
them. The memory finds that engine through its store. A frame move
or eviction invalidates the owner's entry. Freeing a memory resolves
its engine before unlinking it from the store, then invalidates its
entries and returns its address space number to that engine.

### Checks

The store test fills two TLBs with the same address space number,
frees one memory and checks both TLBs and reuse of the released number.
The interpreter object is byte-identical before and after the change
with Clang on Mac and GCC for ARM, Xtensa, RISC-V and AVR. The standalone
Uno size build uses 30,124 bytes of flash and 89 bytes of static RAM
before and after the change.

For the three affected objects (memory, paging and runtime) at `-Os`,
the sum of text and initialized data changes by −52 bytes on ARM and
−60 on Xtensa with `WM_STORE_BYTES=0`. With accounting enabled, the
changes are 0 and −36 bytes respectively. Static RAM is unchanged for
one engine. The 64-byte bitmap for 4 KiB frames moves from initialized
data into the engine's zero-initialized state.

## 59. Paging dispatch follows the memory's engine

Attaching the paging part selects the table in that engine. Memory
operations, page faults and snapshots use the table selected by the
memory's store. Builds that page all memory select that table as soon
as a store is made. A memory without a pager can still fall back from
a block to frames through its own allocator.

The pager, frame pool and code eviction are still supplied by the
default engine. Another engine can allocate and grow paged memory
without borrowing that pager or evicting records from the default
cache. The pager and pool parts reject attachment to another engine
until their state follows the caller.

### Checks

The store test makes two engines with heaps that can allocate frames
but cannot supply a contiguous block. It attaches paging to one,
checks that the default pager receives no reservation, and grows and
accesses memory across a frame boundary. The new checks fail with the
previous dispatch and pass with accounting in normal and always-paged
builds under ASan and UBSan. With default settings the interpreter
object is identical with Mac Clang and GCC for ARM, Xtensa and RISC-V.
The AVR disassembly and code relocations are also identical. The
standalone Uno build stays at 30,124 bytes of flash and 89 bytes of
static RAM.

At `-Os`, the six affected objects (paging, memory, stores, parts,
snapshots and execution) use 32 more text bytes on ARM and 21 more on
Xtensa with accounting off. With accounting on, the increases are
244 and 176 bytes respectively. Initialized data and static RAM in
these objects are unchanged. These are object sizes before linking
a board image.

## 60. Pager state, the frame pool and CLOCK belong to the engine

Each engine owns its pager descriptor, resident count, frame errors,
memory list, frame pool and CLOCK ring. Frame operations resolve their
engine through the memory's store. Destruction passes the owner through
after the memory has been unlinked, so a completed transfer and the last
ring entry are still handled by the right engine. Pool metadata and ring
entries use the engine allocator without a store charge. Existing public
host-frame and pager queries use the default engine.

An active memory or borrowed frame keeps the pager in place. An occupied
pool cannot be replaced or removed. A failed pool allocation leaves the
previous pool in place. Bulk shutdown follows destruction of memories
and return of borrowed frames.

### Checks

A store test attaches two pagers and pools, evicts and reloads a frame,
and releases one engine while the other continues using its pool and
backing store. Redirecting the CLOCK ring to the default engine in a
temporary build breaks the test. Full `tools/check.sh` passed with the
architecture branch of the kernel. The paged differential fuzzer ran
424,178 inputs without failure. The default interpreter object was
identical with Clang and GCC for ARM, Xtensa, RISC-V and AVR.

| Build | Flash before / after | Static RAM before / after |
|---|---:|---:|
| Uno size test | 30,124 / 30,124 bytes | 89 / 89 bytes |
| Black Pill `blackpill-os-nano` | 208,808 / 209,424 bytes | 121,136 / 121,136 bytes |
| ESP32 `esp32dev-test-nano` | 453,980 / 454,476 bytes | 32,028 / 32,028 bytes |

The Black Pill and ESP32 figures are from linked builds with the
existing board flags. Firmware execution and timing still need a run
on hardware. MMU engines reserve space for the three state structures
even if no pager or pool is installed. The frame tables and CLOCK
entries are allocated on demand.

## 61. A module's store selects the fast part and code cache

The module already belongs to its loading store, or to the default
engine when it was loaded without one. The first instance selects that
engine's fast part. Predecoding, loading or serializing records, and
cache eviction use the module's engine. On free, the module captures its
engine before unlinking from the store and removes its records and cache
registration from that engine. Allocation retries for modules and frames
give back records from the engine supplying the memory.

A module can be instantiated in multiple stores of its engine. Guest
execution still uses the default engine's dispatch. Scratch allocations
for revalidation and translation still use the default allocator.

### Checks

The optimized store test keeps live translated records in both engines.
It evicts a function from one engine, translates it again, then frees
the store. Redirecting eviction to the default engine in a temporary
build breaks the test. Full `tools/check.sh` passed with the architecture
branch of the kernel, and the paged differential fuzzer ran 442,482
inputs without failure. The default register-loop instruction bytes
match on GCC for ARM, Xtensa and RISC-V. The Uno size build uses
30,124 bytes of flash and 89 bytes of static RAM.

| Linked build | Flash before / after | Static RAM before / after |
|---|---:|---:|
| Black Pill `blackpill-os-nano` | 209,424 / 209,376 bytes | 121,136 / 121,136 bytes |
| ESP32 `esp32dev-test-nano` | 454,476 / 454,496 bytes | 32,028 / 32,028 bytes |

The comparison starts from the pager migration in decision 60. The
boards were built with their existing flags. Execution on hardware
was not measured.

## 62. Uncharged code allocations remember their engine

Revalidation, stack analysis, translation, fallback side tables and
code images allocate through the module's engine. These allocations
stay outside the store's accounting, including the tails kept by the
code cache. Initial parsing still charges the loading store.

With accounting enabled, the existing allocation header holds either
the charged store or the engine. A size of `SIZE_MAX` selects the
engine, since a block of that size cannot fit alongside the header.
Resize and free recover the owner from the header. No field is added
to the header, and builds without accounting keep their existing
allocation path.

### Checks

The optimized store test refuses all allocations in the default
engine while the alternate engine revalidates and translates a module,
analyzes its stack and writes a code image. Scratch does not raise the
store's peak. The test also resizes and frees an uncharged block with
the generic API. Restoring the default allocation for the translator's
first buffer in a temporary build breaks the test. The interpreter
object is byte-identical with Clang and GCC for ARM, Xtensa, RISC-V
and AVR. Full `tools/check.sh` passed with the architecture branch
of the kernel. The paged differential fuzzer ran 359,565 inputs
without failure.

| Linked build | Flash before / after | Static RAM before / after |
|---|---:|---:|
| Uno size test | 30,124 / 30,124 bytes | 89 / 89 bytes |
| Black Pill `blackpill-os-nano` | 209,376 / 209,384 bytes | 121,136 / 121,136 bytes |
| ESP32 `esp32dev-test-nano` | 454,496 / 454,508 bytes | 32,028 / 32,028 bytes |

These are build sizes with the existing board flags. Hardware timing
was not measured.

## 63. Guest execution follows the runtime's engine

The interpreter dispatches through the runtime's fast table on entry,
after a stop, and when it switches between the two loops. Guest
function calls remain within the engine so that its cache pins their
records and its TLB holds the memory's address spaces. The host entry,
import binding and instruction paths reject foreign guest functions,
including references placed in a table by the host. An instance also
rejects a foreign linear memory import. Host functions can be shared.

Snapshots use the same engine for their function positions and
scratch allocations. A group must belong to the runtime's engine.
Snapshots can still be read into an equivalent group in another
engine, since their serialized format is unchanged. The legacy
last-reason query and optional instruction counters still use shared
state.

### Checks

One engine executes in place while the other alone has the fast part.
Both stop inside linked modules on their fuel budgets and resume to
the same result. The alternate engine also writes a snapshot that both engines can restore and resume. The test
runs with forced paging and, separately, without the register loop.
Removing the fast loop's cross-engine check in a temporary build
breaks the indirect-call regression. Full `tools/check.sh` passed
with the architecture branch of the kernel. The paged differential
fuzzer ran 295,542 inputs without failure.

| Build | Flash before / after | Static RAM before / after |
|---|---:|---:|
| Uno size test | 30,124 / 30,126 bytes | 89 / 89 bytes |
| Black Pill `blackpill-os-nano` | 209,384 / 209,480 bytes | 121,136 / 121,136 bytes |
| ESP32 `esp32dev-test-nano` | 454,508 / 454,584 bytes | 32,028 / 32,028 bytes |

The board sizes use their existing flags. The images were linked,
with hardware execution and timing still pending.

## 64. Store limits and WASI state follow their engine

Growth uses the policy of the store's engine. WASI function records
and the fallback generator belong to that engine when store ownership
is enabled. The existing public calls select the default engine, and
WASI callers with an explicit engine can release its cache separately.
The standalone Uno keeps the default growth callback in storage that
the linker can omit when there is no policy.

A part callback can attach more parts before it returns. A failed
outer attach unwinds the registry entries created by those calls,
including their detachable resources, and retains the original failed
part and reason. Permanent parts still have their existing lifetime.

The store and WASI tests exercise separate policies and caches. The
part test fails after attaching a child and checks that the child was
removed and that the failure belongs to the parent.

## 65. The engine whose objects failed keeps the reason

A failure keeps its reason in the engine of the object that failed: the
store's engine for a module, an instance, a memory, a table or a
runtime, and the given engine for parts, shared host functions and
WASI's records. `wm_fail_in` and `wm_last_reason_in` take the engine, so
a part's callback, which is handed its engine, fails there. `wm_fail`
and `wm_last_reason` keep the default engine's reason, as before.

The engine's failure sites name the engine they have at hand
(`WM_FAIL_IN`). Only with `WM_STORE_BYTES` can an object belong to
another engine; without it the macro is the old `WM_FAIL`, and the
code is the same. The numeric helpers of the loops know no runtime and
are on the instruction path: with `WM_STORE_BYTES` they put the reason
in their trap value, below every code, and only the loops' numeric
branch fails with it in the runtime's engine. A host function's own
result goes back as it is. A trap a host function asks for
(`wm_trap`) takes its reason from the runtime's engine and fails there
when the function returns. A module's reader carries its engine with
`WM_STORE_BYTES`.

Considered: a pointer to the engine at work, set and restored around
every call on an engine's objects, so that `wm_fail` without an engine
would land in it. It is one more piece of shared state for every call,
wrong for calls on several threads, and every entry point would have to
set it. Passing the engine to every failure costs an argument at about
two hundred places on the boards that have one engine; the macro keeps
that cost out of builds without `WM_STORE_BYTES`.

Not covered: a brick's callback that fails with `wm_fail` on another
engine (the kernel's pager, dylink's resolver, the hardware's parts)
keeps its reason in the default engine; such a callback moves to
`wm_fail_in` with the engine it is handed.

Measured: with `WM_STORE_BYTES` off, the AVR objects are the same but
for `wm_error.o` (+32 bytes: the two new functions, each in its own
section, linked only when used) and renamed local symbols. ARM and
Xtensa (GCC -O2) differ by operand order in a few comparisons and by
`walk` taking the engine: +20 and +11 bytes of text over all objects.
`test/errors.c` runs two engines: traps of the numeric helpers, memory
and loading, a host function that calls the other engine and then
fails (by its return and by `wm_trap`), host results of -1000 and
`INT_MIN` through both loops, and a failed attach rolled back.

## 66. A module belongs to an engine

A module now records its engine when `WM_STORE_BYTES` is on: its
store's, or the engine it was loaded in to be shared
(`wm_module_load_in`). Every place that needs a module's engine asks one
function for it: allocation while loading and revalidating, failure
reasons, the import tables a program's imports are found in, the fast
part and the code cache. A store's module and the shared module of the
default engine behave as before; `wm_module_load` with no store is still
the default engine's. `wm_store_engine` tells a host which engine a
store belongs to, so a loader of shared libraries can keep a module of
each in each engine.

The WebAssembly specification has no engine: a module is a static value
and instantiation takes a store. The host APIs we follow tie a module to
an engine and let any store of that engine instantiate it; objects of
one store do not meet another store's. A module of another engine is
refused when instantiated, with a reason, not a fault.

Without `WM_STORE_BYTES` there is one engine, the module has no field
and the function returns the default engine, so the code is the same;
`wm_module_load_in` refuses another engine there
(`WM_REASON_ENGINE_NEEDS_STORE_BYTES`).

Considered: a store inside each engine to hold its shared modules
(no field in the module, but a second kind of store, and the default
engine changed), and loading a library into each process's store (no
sharing between processes). The field is one pointer in builds that
can have several engines.

Measured: without `WM_STORE_BYTES` the AVR objects are the same but for
`wm_module_load_in` and `wm_store_engine`, each in its own section, and
one byte more in the table of reasons' codes. ARM and Xtensa (GCC -O2)
keep loading in a function of its own behind `wm_module_load`: 4 and
about 20 bytes more. `test/store.c` loads a module shared in a second
engine with the default allocator refusing, instantiates it in two
stores of that engine, has a store of the default engine refuse it,
finds its imports in its engine's tables, and frees it after its last
store; finding imports through the store, or loading into the default
engine, makes it fail.

A linker builds a process in the engine of its program: `wm_module_engine`
says which, and `wm_store_new_in` makes a store there (outside the
engine it was internal). Without `WM_STORE_BYTES` it makes stores of the
default engine only, and refuses another with the same reason as
`wm_module_load_in`.

## 67. Engines made and freed by the host

A host makes another engine with `wm_engine_new` (with `WM_STORE_BYTES`)
and attaches its parts with `wm_parts_attach_in`: its allocators, its
tables of imports, the register loop. `wm_engine_free` frees it under
one contract.

Everything that refers to an engine is one of three kinds:

| Kind | What | At `wm_engine_free` |
|---|---|---|
| The host's | stores, with what they hold (instances, memories, tables, globals, runtimes and the calls in progress on them, modules loaded in them); modules shared in it, and what a linker keeps of them | refused: `-WM_EBUSY`, `WM_REASON_ENGINE_IN_USE` in that engine, nothing freed |
| The engine's own | WASI's functions, shared host functions, the code cache and area (empty once no module lives) | freed |
| Its parts | allocators, tables of imports, the loop, a pager, a pool, profiles, images | detached, the others first, allocators last |

The engine counts its stores and modules; while either is not 0, it is
refused before anything is touched, so a refusal leaves the engine as it
was and nothing points to a freed engine. Then WASI's and the shared
host functions go (they need the engine's allocator), then the parts in
the reverse of their order, then the engine, which is allocated in the
default engine's memory. The default engine is never freed
(`-WM_EINVAL`, `WM_REASON_DEFAULT_ENGINE_STAYS`), whoever asks. A store
freed with bytes still charged counts until its last block goes. WASI
leaves the engine a pointer to its own release the first time it makes
a function, so a build without WASI links none of it.

A part's detach callback can also refuse after those checks. Shutdown
returns its error and keeps the engine alive. A retry skips the callbacks
already completed in the current attachment record, including nested
lists, and starts with the one that refused. A host can read the reason
and resolve the refusal, then calls `wm_engine_free` again. It cannot
resume using the engine after shutdown has started. Detach callbacks
must leave a refused part safe to retry.

A linker keeps a module of each library in each engine, and frees it
when its last instance goes or when a build that found it ends without
one (wasm-rtos-dylink decisions 8, 9): once every process of an engine
is freed, nothing of the engine is left in its cache, and the engine
can be freed. A device table of imports (`hw_driver_imports`) takes the
functions it bound in the engine with it when it is detached.

Considered: freeing an engine with what it holds, as freeing a store
frees its objects. The host's modules and stores are referred to by
others (a linker's cache, a kernel's tasks) that the engine does not
know, so it would leave them dangling; refusing makes the host free them
in the order it knows. A count of every block allocated would also see
what the engine makes for itself; the two counts say what the host
still owns.

Measured: without `WM_STORE_BYTES` the AVR objects are the same but
for the new functions, each in its own section, and two reasons'
codes. `test/engines.c` uses `wm.h` and `wm_wasi.h` alone: two engines,
each with its allocators counted and its table of imports, a module
shared in each, a store and a runtime each; the second refused while
its store, then its module, lives, still running; freed, every byte back
to its allocator, while the first goes on and makes a new process; a new
engine made after, and one with a shared host function and no table.
Not refusing, not freeing WASI's or the shared functions, or freeing the
default engine each make it fail.

The shutdown retry test refuses once in a nested list and once during
the detach pass for parts that attach first. It detects both ignoring a
refusal and rerunning completed callbacks. The full check passed and
the Uno budget build used the same 30,128 bytes of flash as before.

### The host's one system stays on the default engine

Some parts set what a host has once for every engine: the kernel's
state, a device's port, the drivers' registry, a loader's settings, the
texts of reasons. Attached to another engine, such a part changed the
default engine's world, and that engine's detach (at its free) undid it
for all; its callback also failed in the default engine, so the other
engine kept a stale reason. A kind marks this with `default_engine`;
`attach` refuses it in any other engine before its callback runs, with
`WM_REASON_PART_DEFAULT_ENGINE_ONLY` in that engine, and
`wm_part_failed_in` names the part. Without `WM_STORE_BYTES` there is no
other engine and the check is not compiled.

Considered: a check at the top of each upper brick's callbacks (about
forty of them, one helper per brick), and separate kernel and port
contexts per engine. The first repeats one rule in three bricks; the
second is a multi-host design nobody needs yet. One byte in the kind,
one test in the engine.

An engine's last table of imports detached while a store or a module of
it lives no longer frees the shared host functions their instances
call: they stay, found again by a table attached later, and go when the
last table goes with nothing alive or the engine is freed.

## 68. Objects: a kind names its methods, native or .wasm

A part whose kind names methods is an object (`WmObject`): its kind,
then a table of calls, one per method in the kind's order, NULL for a
method it lacks where its kind allows that. Every call has one form,
`int64_t call(const WmObject* self, uint32_t method, const uint32_t*
args)`: arguments in cells as a host function takes them (i32 and f32
one each, i64 and f64 two, low half first), read only, and the answer
returned: an i32 sign-extended, an i64 as it is, a float's bits. An
error is a negative answer where the kind says so (a negative i32; an
i64 where any 32-bit value is an answer), and a call that cannot be made
(a trap) answers its negative `WM_E` code the same way, so a caller has
one value to look at. A structure with data of its own puts the object
first, as a part does.

`wm_object_wasm` makes an object of a .wasm instance: method i is the
export named `methods[i].name`, of `methods[i].signature`, or NULL when
the module exports no such name, so a method a kind may lack is absent
the same way in a native and a .wasm object, and the kind's attach,
which checks the methods it needs, refuses both the same way. One
function stands for every method, told which by its index; the object
keeps its own table of calls (NULL where nothing is bound), so it stays
where it is made. Its calls run on a runtime that is the object's alone,
to their end: a stop (a frame read in the background, a yield) is
resumed at once, and a runtime with fuel is refused, as its calls could
not end. An export of another type is refused (`-WM_EUNLINKABLE`); the
object is then zeros. It allocates nothing. Finding an export by name
without failing is one function of the engine (`wm_instance_find_export`),
which `wm_instance_export` uses too.

Why: a device's port of an upper brick was a structure of function
pointers with a context, written once per kind with its own types; a
.wasm port needed an adapter of its own per kind (one function per
method, a binding structure) to turn its exports into those pointers.
With one form of call, the kind says what its methods are once, the
adapter is one function in the engine for every kind, and a part that
does not fit a board's flash runs as a .wasm module of the same kind,
from any storage, chosen by the host. A kind's methods are only ever
added at the end, so what was made for fewer still finds the first
ones where they were.

Considered: keeping typed pointers per kind and generating a .wasm
adapter per kind (an adapter per kind, the duplication this removes);
a context pointer beside each call (the object is the context: a
structure that needs data puts the object first); arguments as
`WmValue`s (twice the bytes on 32-bit chips, a tag nobody reads); a
class hierarchy (a kind is the interface; nothing more is inherited);
a mark of optional methods in `WmMethod` (the kind's attach already
checks what it needs, for native objects too); one constant table of
calls for every .wasm object (a method it lacks could then not be NULL);
several results for an answer and an error (an i64 answer says both,
and signatures stay those of host functions); the answer written back
into the slots and 0 or a failure returned (the first form: a store and
a load more on every call, and two values for the caller to look at);
typed pointers per method with a .wasm adapter per signature (arguments
in registers, but a type for every method and an adapter for every
signature); a fixed number of arguments in registers (one type, but a
second path for a method with more). The arguments are as host functions
and `wm_call` take them. Arguments that point to memory (buffers) are
decision 69.

Measured (objects of each target, `-O2`, `-Os` on AVR, against main):
the devices' gpio, ADC, DAC, PWM and counter ports with their driver
file are 14,312 → 14,172 bytes on Cortex-M4, 16,948 → 16,832 on Xtensa,
19,764 → 19,614 on RISC-V (with the answer in slots: 14,292, 16,940,
19,750); `wm_object.c` is 444 / 556 / 568 / 998 bytes (Cortex-M4,
Xtensa, RISC-V, AVR), linked only when a .wasm object is made. The
Uno budget build is 30,130 → 30,080 bytes (the shared export lookup). On
the ATmega2560 mini OS, whose port is gpio alone, +178 bytes of flash
(32-bit cells on an 8-bit chip; +192 with the answer in slots) and +20
bytes of RAM (constants live in RAM there: the method names, three
bytes in each kind). On an ESP32 (240 MHz), a program's pin write, the
whole path (a task of the kernel, the devices' call, the driver, a
native port), 100,000 in a row over three layouts: 2.40–2.42 µs with
the typed port, 2.44–2.45 µs with an object; with the answer in slots,
2.54 µs through a helper of the driver's file and 2.45–2.46 µs with it
inline. What is left is the arguments in memory: the driver's write is
38 Xtensa instructions against 33, two stores of the cells, the index of
the method and the table of calls. On a Black Pill (Cortex-M4, 100 MHz)
the same write is 4.17–4.18 µs with the typed port and 4.28 µs with an
object; its 25 checks pass on both, CoreMark 10.94 and 10.96. The
ESP32's 27 checks pass on both trees; CoreMark is the same (18.65), and
the engine's files the checks run are the same machine code. The cost
is taken for one form of call, native and .wasm alike.
`test/objects.c` drives one client through a native and a .wasm object
of the same kind (with a yield inside a call), checks a method not
exported (NULL, and the kind's attach takes or refuses it as a native
one) and the refusals; a device brick's test does the same through its
driver.

## 69. Buffers: a method takes the caller's bytes

A method's signature names bytes of the caller's with `b` (the method
reads them) or `B` (it may write them too). In a native object's cells
each is the pointer, in `WM_POINTER_CELLS` cells (one on a 32-bit chip,
two on a 64-bit host; `wm_args_pointer` and `wm_args_set_pointer` read
and write it), then its length in bytes. The method has them only while
it runs.

A .wasm object's export sees each buffer as an address in its memory and
a length (`i32, i32`), as the Component Model's canonical ABI passes a
list of bytes. The object keeps one area of the module's memory, got and
grown through the module's `cabi_realloc` (the canonical ABI's export,
`i(iiii)`: old address, old size, alignment, new size); before a call
each buffer's bytes are copied there (8-aligned, one after another), and
after it a `B`'s bytes are copied back. A `B`'s bytes are copied in too,
so what the method does not write stays as the caller had it, the same
as with a native method. The copies go through `wm_memory_write` and
`wm_memory_read`, so a module whose memory is in frames works the same.
A module whose methods take buffers and that has no memory or no
`cabi_realloc` is refused when the object is made
(`WM_REASON_OBJECT_NO_REALLOC`, `-WM_EUNLINKABLE`); a `cabi_realloc`
that answers 0 fails the call (`WM_REASON_OBJECT_AREA`, `-WM_ENOMEM`).
The area is grown only when a call needs more than it has, and kept for
the object's life, so the module's allocator is called once per new size
and nothing is freed per call.

Why: a serial port's write, a bus's transfer, a file's read take bytes;
without buffers such kinds could not be objects, and a part that takes
bytes could not run as a .wasm module. A pointer into the caller's
memory means nothing to a module, which reaches only its own: the bytes
must be copied into its memory, and the module itself must say where
(its allocator owns it), which is what `cabi_realloc` is for in the
canonical ABI. A native method takes the caller's pointer as it is, with
no copy.

Considered: a pointer in one cell (no 64-bit host); a fixed region the
module exports by a name of our own (outside every standard, and its
size fixed by the module); calling `cabi_realloc` on every call and no
area kept (an allocation per call, and the module's allocator never
told the bytes are free); copying a `B` only out (a native method would
see the caller's bytes and a .wasm one zeros or old ones); growing the
area at each buffer during the copy, one pass fewer (no smaller: 969
against 957 bytes on Cortex-M4, 2,599 against 2,437 on AVR; see
experiments). Strings, lists of other types and nested pointers are not
kinds' arguments: a bus's operations take flat bytes.

Measured (`-Os`, against decision 68): `wm_object.c` is 408 → 957 bytes
on Cortex-M4, 500 → 1,129 on Xtensa, 546 → 1,261 on RISC-V, 998 → 2,437
on AVR, linked only when a .wasm object is made. The devices' uart, its
port now an object, is 2,726 → 2,713 bytes on Cortex-M4, 3,400 → 3,415
on Xtensa, 3,846 → 3,870 on RISC-V and 5,693 → 5,972 on AVR (the
answer in 64 bits and the cells on an 8-bit chip). A native method's
call is the same as in decision 68.

`test/objects.c` drives one client through a native and a .wasm object
of a kind with `b` and `B`: bytes read, written, both, none, the area
grown once and kept, and a module without `cabi_realloc` refused; each
copy removed on purpose fails it. A device brick's test does the same
with a serial port through its driver.

## 70. Handles: a method takes an object of the host's

A method's signature names an object of the host's (a module, a store)
with `h`, or with `H` at its last use (the host is done with it after
the call). In a native object's cells it is the pointer, in
`WM_POINTER_CELLS` cells as a buffer's (decision 69), NULL for none.

A .wasm object's export sees an `i32`: the object's number in a table
the .wasm object keeps, from 1 (0 for NULL). The same object of the
host's has the same number until its `H`; after that call the number is
free and goes to the next one, as a file descriptor is. A number is a
key the module may keep across calls, never an address: it cannot reach
the host's memory through it. The table is allocated in the runtime's
engine when the first handle comes and doubled when full;
`wm_object_wasm_free` frees it and zeros the object. A call whose table
cannot grow fails (`-WM_ENOMEM`).

The first kind with handles is the code images' (decision 31):
`WmCodeImages`, a structure of two function pointers and a context, is
now an object of kind `wm_code_images`, `loaded(module, bytes)`
`v(hb)` and `freed(module)` `v(H)`, both needed (a native object
without them is refused, `WM_REASON_OBJECT_METHOD_MISSING`). A .wasm
module can now be told of modules and keep what it knows of each by
number. The bytes of `loaded` live as long as the module, so a native
object may keep them until `freed`; a .wasm one gets a copy.

Why: the host's parts take the host's objects (a loader a store and a
module, code images a module, a pager a memory). A pointer means nothing
in a module's memory, and given as a number it would let a module name
any address. With a table the module holds only what it was given, and a
number it returns can be looked up and refused when wrong. Turning a
number back into the object, for a module that calls the host with one,
comes with the engine's functions as imports, its first user.

Considered: the pointer cut to 32 bits (no 64-bit host, and an address
in the module's hands); a number for a call only (the module could not
know a module again at `freed`); a fixed table in the object (a limit
nobody can choose well; code images see every module loaded); a table
per kind of object (one table is enough while no number is turned back;
a type per entry comes with that step); keeping `WmCodeImages` and
adding handles with no kind that uses them (nothing to test them on).

A method whose arguments are numbers alone (a bit per method, set when
the object is made) passes the caller's cells to its export as they are,
with no walk over its signature.

Measured (`-Os`, against decision 69): `wm_object.c` 957 → 1,285 bytes
on Cortex-M4, 1,129 → 1,524 on Xtensa, 1,261 → 1,695 on RISC-V,
2,437 → 3,393 on AVR, linked only when a .wasm object is made. A .wasm
object's call of numbers alone (`add(1)`, a million on the computer,
`-O2`): 19–20 ns before buffers, 22 ns with decision 69's walks, 24 ns
with handles walked too, 18–20 ns with the bit. The
calls of code images, now an object's, are `wm_module.c` +12 bytes
(Cortex-M4, Xtensa), +10 (RISC-V), +112 (AVR), and the kind's check of
its methods in `wm_part.c` +56 / +68 / +70 / +68; the kernel's code
images +20 / +12 / +30. The Uno budget build, which has no code images,
is 30,082 → 30,162 bytes: the two calls with their arguments in cells.
One function for both calls was larger on AVR (+80 more).

`test/objects.c` attaches code images made of a .wasm module: modules
loaded get numbers 1 and 2, the first freed frees 1, the next takes it,
the module keeps each one's size by number, and all freed leaves none;
`wm_object_wasm_free` leaves zeros. A native one without its methods is
refused. `test/image.c` runs the code images' tests through a native
object.

## 71. Paging keeps only what is in RAM; the pager places frames

A paged memory's bookkeeping grows with what it holds in RAM, not with
its size.

- **Frames in RAM in a table of their own.** The per-frame arrays
  `frames`, `marks` and `ring_place` are one open-addressing table of the
  frames in RAM (`WmFrameEntry`: frame, index, ring place, marks;
  Fibonacci hash, linear probing, entries moved back on delete, at most
  3/4 full, freed when empty). A block's pins are counted in
  `block_pins`, placed after `copied`, so the 32-bit layout of
  `WmMemory` up to `changes` and the interpreter's code are as before.
- **The pager names a frame by memory and index.** `write`, `read`,
  `drop`, `read_start`, `finish` and `write_start` take
  `(memory, index)`; where a frame's copy goes is the pager's. `write`
  replaces the copy a frame had; when it fails, that copy stays.
  `wm_memory_frame_slot` is gone; `wm_memory_frame_unstore` stays.
- **The engine keeps a bit per frame**, `copies`: whether the pager
  holds a copy, so an untouched frame reads as zeros without asking it,
  and a memory that goes drops exactly the copies there are.

The kernel keeps its slots in a table of runs of 64 frames stored
(wasm-rtos decision 28).

Why: a memory's 4 KiB frames cost 14 bytes each on a 32-bit chip
(pointer, marks, slot, ring place) whether touched or not, about 229 KB
for 64 MiB, so a large memory needed RAM for what it was not using. A
backing that computes where a frame goes (a file or a card region per
memory) needs no table at all, which is what a chip of 2 KiB needs; a
log-structured store keeps its own map, sized by what it stores.

Considered: the slot kept by the engine, in the table of frames in RAM
and for frames stored (the pager's API unchanged; but every backing pays
an entry per stored frame, and one that computes places could not do
without it); a slot per frame kept as before (the size grows with the
memory); in the kernel, one hash entry per stored frame (measured below:
32 bytes a frame on the computer, 6 times the arrays when all is
stored).

Measured (on the computer, 64-bit, 4 KiB frames, through the kernel's
page store: every byte in use on the heap, engine and kernel, frames in
RAM subtracted; `measure3.c` in the experiment), before / after:

| pages | frames | untouched | 64 frames in RAM | all stored |
|---:|---:|---:|---:|---:|
| 1 | 16 | 496 / 1,024 | 752 / 2,048 | 496 / 1,024 |
| 16 | 256 | 5,888 / 1,184 | 6,912 / 5,280 | 5,888 / 1,184 |
| 256 | 4,096 | 100,480 / 19,824 | 101,504 / 23,920 | 100,480 / 19,824 |
| 1,024 | 16,384 | 360,576 / 80,112 | 361,600 / 84,208 | 360,576 / 80,112 |

Of that, the engine keeps the bit per frame (2 KiB for 64 MiB) and the
frames in RAM; the rest is the kernel's slots, made when frames are
reserved (wasm-rtos decision 28), so a frame leaves RAM with no heap. A
pager that computes where a frame goes pays only the engine's part
(2,672 bytes for 64 MiB untouched). A small memory costs more (1,024
against 496 bytes: runs of 64 slots and a table of 16 entries).

Machine code: `wm_exec`, `wm_runtime`, `wm_instance`, `wm_snapshot`,
`wm_store` the same as before on Cortex-M4, Xtensa and RISC-V (GCC,
`-Os`); `wm_paging` 7,090 → 7,426 bytes on Cortex-M4, 7,337 → 7,759 on
Xtensa, 9,358 → 9,910 on RISC-V, 15,800 → 18,760 (`-O2`, clang).
The Uno budget build is 30,162 of 30,720 bytes, unchanged (no paging).
CoreMark on the computer, three runs each, base / after: plain 4783,
4791, 4840 / 4770, 4794, 4845; paged 4159, 4187, 4195 / 4196, 4236,
4195. The full check (spec suite, fuzz finds, kernel tests plain, paged
and with sanitizers) is the same as before. Black Pill, the kernel's
board checks: 25 of 25 as before; CoreMark 11.00 in 28,248 ms before,
28,251 after; fib(24), queues, sleeps and slices the same; a task
swapped out needs 13,912 bytes of heap to come back, 14,440 before.
ESP32: 27 of 27 as before; CoreMark 18.65 in 22,028 ms before, 18.64
in 22,033 after; slices 804 a second before, 797 after (within the
ESP32's layout noise); a task swapped out needs 14,640 bytes to come
back, 15,224 before; free heap at start 24 bytes less.

Paging speed (a memory whose every touch takes a frame out and brings
one back; a store that copies a fixed frame and keeps nothing): Black
Pill, 20,000 touches over 64 frames with 8 in RAM, 9.27 s before, 9.38 s
after (+1.2%); computer, 400,000 touches over 1,024 frames with 32 in
RAM and a store in RAM, 72 ms before, 91 ms after. The difference is the
table's lookups (about 8 a fault, one before each step that had the
frame's array entry); the computer's figure is the engine and kernel
alone with nothing else in a fault, a real store's write and read come
on top. That cost was accepted, for every board, the Uno included: the
RAM paging keeps for a large memory falls by a factor of 4 to 130, and
a real store's write and read take far longer than the lookups.

Tests: `test/unstore.c` checks the copy through the pager's own table;
the test pagers keep copies by memory and index (`test/test.h`). Setting
the copy bit was turned off once (swap, unstore and clean fail), and the
kernel's lookup pointed at the wrong run once (five kernel paging tests
fail).

## 72. One loop: a tape of segments

**Built**; since decision 73 the tape is one of two loops · 2026-12-24.
Replaces the two loops (2, 3, 14, 15, 16, 28 and what of 8 and 13 is about
them). How it works:
[internals.md](internals.md#the-tape); the way there:
[experiments.md](experiments.md#a-tape-of-segments).

A module is translated whole when it loads, into segments of at most 32
instructions; between two the state is WebAssembly's. One loop runs it on
every board. The register loop, the loop in place, the code cache, its area
and code images are gone.

**Why.** For a real-time system a stop matters more than speed. The
register loop translated at a function's first call and, stopped inside a
segment, handed over to the loop in place; two loops had to agree in fuel,
stops and snapshots.

**What is lost.**

- **RAM.** The whole tape is in RAM while the module is loaded: it is not
  dropped when memory runs short, and does not run from flash. The loop in
  place needed no RAM for code but its side table.
- **An Uno.** 47,486 bytes of flash of the 32,256 there are, 30,162 before.
- **Limits**: 4,000 slots of locals (50,000 before), 250 slots of
  parameters, a function of 256 KB, a tape of a million words, a stack of
  65,520 words.
- **Snapshots** have a new format (4); older ones are refused. Builds with
  another `WM_SEGMENT` do not read each other's.
- **API**: `wm_fast`, `wm_code_cache_*`, `wm_code_area_bytes`,
  `wm_code_allocator`, `wm_heap_code_allocator`, `wm_module_predecoded`,
  `wm_set_makes_code`, `wm_code_images`, `wm_code_image_*`.

**Measured.** CoreMark, the whole engine before and after.

A computer, time (CoreMark a second, two runs):

| | No fuel | Slices of 1,000 | Slices of 37 |
|---|---:|---:|---:|
| Register loop | 5,096, 5,129 | 3,240, 3,172 | 428, 446 |
| Tape | 3,355, 3,394 | 2,990, 2,996 | 1,608, 1,623 |

An emulated Cortex-M4, `-O2`, millions of estimated cycles (no waits of
flash; a board is not measured with the whole engine yet):

| | Load | Whole | Slices of 1,000 | Slices of 37 |
|---|---:|---:|---:|---:|
| Register loop | 1.17 | 119.5 | 189.6 | 1,864 |
| In place | 1.14 | 433.7 | 437.9 | 546.4 |
| Tape | 2.70 | 117.9 | 123.6 | 269.9 |
| Tape, `WM_UNROLL=0` | 2.70 | 343.1 | 348.7 | 495.2 |

The bench's whole image there: 93,920 bytes with the register loop, 55,680
in place, 74,376 the tape, 66,984 with `WM_UNROLL=0`. Peak heap: 54,936,
22,432 and 38,824 bytes.

**Checked.** The spec suite, 27,724 of 27,724, in 14 builds under
AddressSanitizer and UBSan. 23,000 random programs against the loops
before: the same results, traps, fuel and memory. Calls of imports were
first counted twice, which those programs, having none, could not show;
`test/slices.c` now holds the fuel the loop in place counted.

**Open.** The boards, the kernel (it uses the API that is gone), an Uno, a
tape in flash, segments cut by time.

## 73. Two loops, each a part

**Decided.** The loop programs run in is a part a host lists: `wm_loop_tape`
or `wm_loop_place`; one not listed is not linked. A module keeps the loop it
was loaded with; with both listed, modules of both run in one engine and call
one another. Results, fuel and snapshots are the same in both, and a program
stopped in one goes on in the other, on any chip.

- **The tape** (decision 72, its words now written as bytes: `wm_tape_code.h`)
  is shorter than the WebAssembly it is made of, so it can lie over it
  (`wm_module_load_over`). It is for boards with flash and RAM to spare.
- **In place** the module's own bytes run, from flash or wherever they lie.
  Beside them there are a few numbers a function and a table of where branches
  go. It is for an Uno and other small boards.

`WmLoop` is what a loop gives the rest of the engine: a function to prepare a
module, one to run a fiber, and what only it knows of a place. Everything
else is there once: the stack of calls, fuel, calls out of an instance, traps,
memory, 64-bit numbers and floats, host functions, snapshots.

**Why.** Neither loop alone is right everywhere: the tape's translator does
not fit an Uno, and in place a program runs four to five times slower. Two
engines side by side meant every change twice. The whole way here:
[two-loops.md](two-loops.md); what was tried and lost, with its numbers:
[experiments.md](experiments.md#from-one-tape-to-two-loops).

**Against the two loops before**, the register loop with its cache and the one
in place. Better:

- **Stops.** Stopped after every 37 instructions, CoreMark took 15.5 times as
  long as in one go; on the tape twice (a Black Pill, decision 72's tape).
  Nothing is translated while a program runs, where a slice of 1,000
  instructions could take 21.5 ms. A stop can be asked for from an interrupt.
- **Speed.** CoreMark under the kernel: 14.57 to 19.44 on an ESP32, 11.00 to
  12.00 on a Black Pill.
- **RAM.** CoreMark took 22.8 KB besides its memory, 11.5 on the tape.
- **One loop in a firmware.** The register loop needed the one in place beside
  it: the Black Pill's checks were 214 KB and are 203 with the tape.

Worse:

- **A tape is in RAM** as long as its module is loaded; images of code in flash
  are gone. From flash without RAM a program runs in place, 3.5 to 4 times
  slower on those boards.
- **A module is translated whole** as it loads. A large one of which little
  runs can take more RAM than when only that was decoded.
- **Limits** are narrower (below), snapshots of before are refused, and an
  AVR's full set is 5.8% larger.

The same: snapshots that go from loop to loop and from chip to chip, calls as
deep in both loops, and the speed in place (3% more over nine programs than
the engine before built without its register loop, two of them 9% less).

**A place** in a snapshot is an offset in a function's bytes, the instruction
it goes on with. The tape can stand only where a segment begins; a function
another loop stopped elsewhere is made once more with a segment there. When
the code lies over the module's bytes these are read again from where the
host says (`wm_module_set_source`), a function at a time.

**A stop from outside.** `wm_ask_stop` may be called from an interrupt or
another core. The tape sees it at the next segment, for nothing: the table its
operations are found by is exchanged. In place it is seen between two bites of
fuel. Both within 32 instructions; memory in bulk stops between pieces of 256
bytes. Not stopped inside of: `memory.grow`, the table instructions, the
zeroing of a function's locals.

**`WM_MORE`.** A host function that takes long does a piece a call; between two
the program can be stopped, saved and moved.

**`wm_answer`.** A host function may stop the program before it has its results
(a wait). Where they go was the host's to remember, as an offset in the stack;
but a frame of over 250 slots had six more in the tape than in place, so a
program saved waiting in the one and gone on in the other got its answer in
another value's slot. Now the runtime keeps the slot, and a snapshot carries
it. Found by the kernel's test of a whole system going from loop to loop;
`test/slices.c` moves a program that waits so, above such a frame and in it.

**The same depth.** In the loops before calls went equally deep. In these, as
first built, they did not, 575 on the tape against 383 in place of a small
function in 4 KB: a program could work on one board and exhaust its stack on
the next. Now every loop lays the stack out alike. A frame is the
parameters, the locals and the most operands the function has, and in a frame
of over 250 slots six more, which the tape needs; a call takes two words, one
into another instance seven, on every chip, whatever its loop has to say there.
It costs the tape 4 bytes of stack a call and no time, and snapshots lost what
they did to leave a loop's own slots out. `test/depth.c` has the numbers, the
same in both loops, with modules in both, and with pointers of 32 and 64 bits.
Considered: the tape taking one word and counting two; one more load a call,
and another number where frames of both loops are on one stack.

How often a host's functions may call back in, one inside of another, is
`WM_NESTED_CALLS`, 255: the count of them is a byte.

**Programs of any size.** What loads in one loop loads in the other, else it
could not go there; and nothing the loops before ran may be lost. Of 51
programs of 300 KB to 26 MB they loaded (compilers, language runtimes,
parsers), the tape refused 23 and in place 7: a call said in 20 bits where to
come back to, so there was no code past 1 MB; and a jump on the tape is told
in 16, so a function's code was at most 32 to 64 KB there. Now a call on the
tape has a word for the place, as it takes two anyway, and in place a caller's
place is from its function's start. A way too far for 16 bits goes by a jump
of 32: a comparison becomes its opposite and leaps over that. All 51 load in
both. The limits are the same for both, and checked in one place: 65,535
functions, and as many imports; a function of 1 MB, of 250 slots of parameters
and a frame of 4,000.

It costs nothing: CoreMark takes 102.1 M cycles on an emulated Cortex-M4 where
it took 102.5, and other programs' code is the same to the byte. Finding how
short each jump can be is a loop of its own over the lengths now, where every
operation was looked at again each time, so a module loads 7% faster, with a
quarter less memory for it. `test/large.c` runs such programs, one with a
function whose jumps of every kind are far, whole, in slices and from loop to
loop; with every jump made far on purpose the spec suite, the tests and the
fuzzers passed too. Considered: far jumps said in 16 bits by way of a piece in
between, which has to be found a place; and the place in a program divided by
four, which is 4 MB and code with holes.

**Whose memory it is.** All that loading a module takes is charged to the
store it is loaded for, what its loop makes of the code included: of
CoreMark's 11.4 KB in the tape 9.6 were in nobody's account.

**One NaN.** Every operation that gives a NaN gives the same one, so results
are the same to the bit on every chip.

**Measured.** An emulated Cortex-M4, `-O2`, estimated cycles, nine programs;
geometric mean of speed against decision 72's tape in words:

| | Speed | Engine's flash, `-O2` / `-Os` | Heap, CoreMark, less its memory |
|---|---:|---:|---:|
| Tape | 1.38 | 63.9 / 51.9 KB | 11.9 KB, 2.9 KB over the module's bytes |
| In place | 0.30 | 38.1 / 31.7 KB | 7.2 KB |
| Both listed | | 77.8 / 63.0 KB | |

An Uno, in place, without validation, i64, reference types and snapshots
(`WM_HAS_SNAPSHOTS 0`): 30,548 bytes of 30,720, 126 bytes of static RAM. An
AVR's full set but for snapshots is larger than with decision 71's loop in
place, 41,084 bytes against 38,836: stops asked for, memory in bulk in pieces,
calls out of an instance that every loop shares.

On a computer (arm64), CoreMark in slices of 10,000: 5.62 machine instructions
each on the tape, 7.39 with the register loop before.

**Checked.** The spec suite, 27,724 of 27,724, and the engine's tests in the
tape, in place, and with modules in both by turns (`tools/loops.sh`).
`test/slices.c` moves every call at every instruction from loop to loop;
`test/group.c` a program and its library through all sixteen mixes. The
fuzzer runs random modules in both loops and compares them. The kernel's 93
tests pass in each loop; nine programs that wait in every way a program can
went 73 times from a system with the one to a system with the other.

**A paged memory in a snapshot** was read a byte at a time, each through the
pager's tables, and what a program had never touched too: saving and loading
a program of 384 KB of memory 12,108 times took 46 s where one block took 3.8.
Now it is read a frame at a time and an untouched frame is passed over: 4.2 s,
the same bytes. That a frame could not come back from storage was not told,
and zeros were saved for it; the snapshot fails now (`test/swap.c`).

**Open.** A snapshot from the tape holds the whole frame of the innermost
function, slots nothing is in too, so the same state is not the same bytes in
both. In place a function has at most 65,534 branches, of a table each. On 64
bits a reference on the stack is as wide as a pointer, so with them calls go
less deep there. A call a host's function makes back in has only the room the
stack has grown to.

**On boards.** A Black Pill (STM32F411, 100 MHz), under the kernel, `-O2`:
CoreMark 12.00 on the tape and 3.04 in place, 11.00 with the register loop
before; fib(24) 284, 963 and 304 ms. An ESP32 (240 MHz, code from flash, one
layout, so a few percent say nothing): 19.44, 5.52 and 14.57; 165, 517 and
194 ms. Before programs could be of any size the Black Pill had 12.25 and
3.08, 276 and 929 ms: the frequent operations are the same instructions, but
begin elsewhere in the flash's lines.

**Real programs.** A C compiler of 24 MB, an assembler, a linker and an object
copier, built as WebAssembly, run in both loops and give the same files as in
another runtime, to the byte: 529 million instructions for a small program,
0.5 s on the tape and 2.1 in place on a computer. The compiler went 60 times
from loop to loop on the way, for the same result.
