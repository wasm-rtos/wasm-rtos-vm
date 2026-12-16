# How wasm-rtos-vm works

For people who change the engine. Using it needs only the
[README](../README.md). Why it is so: [decisions.md](decisions.md); what
was tried and not kept: [experiments.md](experiments.md).

## Files

Each file opens with its topic. What a host uses is in `include/`; the
engine is `source/`, whose files share `source/wm_internal.h`, in sections
that name the files behind them, and how a build is made (its settings,
the platform's attributes) in `source/wm_config.h`. Nothing in `source/`
is a host's to include.

| File | Topic |
|---|---|
| `include/wm.h` | what a host uses |
| `wm_config.h` | how a build is made: optional parts, speed against size, errors, flash on AVR |
| `wm_internal.h` | the structures and functions the engine's files share |
| `wm_defs.def` | every instruction, described once (decision 22) |
| `wm_module.c` | decoding and validating a module, and what it says of itself (imports, exports, names, the stack its calls need) |
| `wm_instance.c` | instances and the objects they share: host functions, globals, tables |
| `wm_runtime.c` | runtimes: a call's stack and frames, fuel, calling and resuming, the trace of a trap |
| `wm_part.c` | parts: what is attached, lists of parts, the engine's own parts |
| `wm_host_import.c` | host import tables: functions made once from a signature and shared, finding a program's imports |
| `wm_store.c` | stores: the owner of what a process makes, and the engine's allocations charged to it |
| `wm_memory.c` | linear memory: made, grown, read and written; one block, or through paging |
| `wm_paging.c` | paged memory: frames, the TLB, the pager, taking frames out of RAM (linked when `wm_paging` is listed) |
| `wm_exec.c` | running code: what both loops share, and the call between them |
| `wm_exec_inplace.c.h` | the loop over the module's own bytes |
| `wm_exec_fast.c.h` | the register loop over predecoded records |
| `wm_translate.c` | predecoding: a function written as records, and whether a module runs on them |
| `wm_code.c` | the code cache and its area |
| `wm_code_image.c` | code images: a module's records written once, mapped where they lie |
| `wm_snapshot.c` | snapshots of a suspended call |
| `wm_heap.c`, `include/wm_heap.h` | a heap of the engine's own (TLSF) |
| `wm_wasi.c`, `include/wm_wasi.h` | WASI without files |

## Engine state

The host API uses one engine, `wm_engine`. The interpreter, loader and
memory code use its fields directly for the TLB, runtime list, last
error reason and installed operation tables.
`WmFast` and `WmPaging` supply operations selected by parts.

The engine owns its part registry. Attach and detach pass the selected
engine to their callbacks, including for nested lists and rollback. The
public entry points select the default engine. Components whose own
state is still shared use that engine until they are migrated.

The import registry and its shared functions belong to the engine.
Modules with an engine-bearing store look up imports there. The code
cache, code area and paging keep their own state structures. The engine also
owns the host-call profile selection. Counters are stored with each
counted host function. Instruction counters remain separate.
The engine's allocator state holds its selected resize operation and a
flag for whether the default heap has been used. A NULL operation selects
the C heap.
They are separate so an omitted part can still leave its data out of the
firmware. For example, the store limit's host callback remains separate
from the growth check that is called by memory and table growth, so a
host without the limit does not have to link the callback slot.

## Loading

The loader carries the store for its allocations. A shared module uses
a NULL store. With byte accounting, each store uses its engine's
allocator. A resize or free uses the block's original store, even after
the store has been released.
An independent allocation made by a host callback during loading uses
its own store, if any.


Loading decodes and validates the whole module once and builds a side
table with the target of every branch, so execution never searches the
code. Nothing is compiled: the module's bytes stay as they are and are run
from where they were loaded. Values live in 32-bit slots (i64 and f64 take
two), which keeps stacks small on 8- and 32-bit chips.

Without validation (`WM_HAS_VALIDATION=0`) the same pass still builds the
side table, but trusts the program: type, alignment and other validity
checks are left out, so an invalid program can misbehave. Checks that keep
the engine's own arrays in bounds stay.

## Two loops

What they share (traps, immediates, stack slots, memory accesses, numeric
and bulk instructions) is `source/wm_exec.c`, which includes the two loops
so the three are one unit for the compiler.

- **In place** (`wm_execute`, `source/wm_exec_inplace.c.h`): runs the
  module's bytes with the side table. Every build has it; on AVR it is the
  only one.
- **Predecoded** (`run_fast`, `source/wm_exec_fast.c.h`, with
  `WM_PREDECODE`, the default where labels can be values): the register
  loop (decision 16). A function is translated (`source/wm_translate.c`) into
  records of 32-bit cells whose operands are slots of the frame:
  parameters and locals, then the operand stack at slots fixed by its
  depth, which validation knows at every instruction
  (`wm_code_heights`). There is no stack pointer while it runs. The first
  cell holds the handler (an offset from the first handler) and a 16-bit
  operand, usually the slot the result goes to. A module whose operands
  do not fit runs in place.

The translator keeps a `local.get`, a constant or a result as what it is
until something needs it in its slot (copy propagation within a block):
`local.get a; i32.const 4; i32.add; local.set b` is one record,
`b = a + 4`. `block`, `loop`, `end` and `nop` have no records; an i32
compare and the `br_if` or `if` on it are one record. Everything else
runs as on the stack, on the slots below the record's top, through the
helpers both loops share. At a label, a call and a branch every value is
in its slot, so there the frame is the stack machine's.

Every instruction is described once in `source/wm_defs.def` (decision
22): WebAssembly's, one line each in opcode order with its types, then
the records. The i32 instructions and accesses both loops run are lists
there (decision 9), and the register records of i32 operations (a slot
and a slot, or a slot and a constant) and of compares with branches are
made from them.

Records do not follow instructions one to one (decision 2 as amended by
16). The register loop stops only where the frame is the stack machine's:
at a segment's start (below), or at a function's first instruction. There
a position converts both ways (`wm_fast_position`, the records' map). Anywhere
else, as a snapshot from another build may stop, the loop in place runs
that function until the register loop can take over again.

Nothing is called from inside the predecoded loop for the rare cases: on
Xtensa a call anywhere in the handlers costs the whole loop its registers.
A TLB miss and a call into a function without records are exceptions: the
loop stops, `wm_execute` deals with them and resumes, and the record runs
again (a miss) or the callee starts (code).

### The loop in place inside a predecoded function

The translator writes, after a function's records, a map of the places
the register loop can take over at (segment starts, and calls and
returns, which put every value in its slot first), each with its offset,
record, side table position and stack top (decision 28); a stop reads it
with no heap. `wm_reg_side` makes, once a function needs it, its side
table entries, made again from validation and numbered from 0: what the
loop in place needs to run part of it. It goes with the function's
records. The loop in place runs until the fuel ends or a place comes,
and hands over; short of heap for the side table, a slice ends at the
segment's start instead.

## The code cache

Records are a cache (`source/wm_code.c`). When the first instance is made
every function is predecoded once, to know the module can be, and the side
table is freed. A function's records are then made at its first call and
dropped by CLOCK when memory for records runs out, when the cache is over
`wm_code_cache_limit`, or on `wm_code_cache_trim`. To make them again the
function is validated once more for its side table entries
(`wm_code_side`), which are dropped right after.

A call marks its function used; the hand clears marks and drops a function
it finds unmarked. Functions on a call stack are never dropped: every
runtime's frames, where a suspended one stopped, and the callers of host
functions that called back in (`rt->caller`, and a `WmNest` chain on the C
stack for nested `wm_call`). Room is made only outside the fast loop, where
all of that is written down.

Memory comes before code: when the heap refuses a frame of a program's
memory or its tables, records go first, one function at a time, and only
then does the allocation fail (with a pager, its own choice of a frame to
store comes first). `memory.grow`, `memory.init`, `memory.copy` and
`memory.fill` note the running function in `rt->caller` too, as they may
make frames from inside the fast loop.

With a code image mapped (decision 15, `wm_code_image_map`), a function
without records copies them from the image instead of being validated and
predecoded again; when no RAM can be had, even after dropping others, its
records stay where they are in the image (`WmCode.mapped`: nothing to free,
not counted). The hand passes such functions by, as they hold no RAM;
`wm_code_cache_trim` lets them go, so their next call copies them in if
there is room by then. The image is the records of every function, then
the cell each one starts at, then a trailer of eight words: magic,
version, the build's tag, the module's CRC-32 and size, the count of
functions, the image's size and its CRC-32. The tag is a CRC-32 of the
handlers' offsets and the flags predecoding follows; with validation,
mapping makes each function's records again and compares them.

Only called functions take RAM:

| Program | All records | Records made |
|---|---|---|
| CoreMark | 16.8 KB | 16.8 KB |
| C program with WASI stdio | 7.2 KB | 4.6 KB |
| Arduino sketch (wasm-rtos test) | 81.8 KB | 69.5 KB |

A cache too small for the program still beats running in place: Mac
CoreMark 2619 with every record, 2045 with a 1-byte cache (only the
functions on the stack keep records), 973 in place.

## Fuel

One unit of fuel is one WebAssembly instruction of the module. The
interpreter counts it itself: programs are not rewritten or instrumented,
so any `.wasm` from any compiler is counted the same way.

Fuel is charged by segments. A segment runs from a label, a call's return
or a branch's way on to the next such place, so all its instructions run
when its first one does; the translator counts them into the segment's
`SEG` record. A branch charges the segment it lands on and steps past its
`SEG`; a call charges the callee's first segment, a return the caller's
segment after the call; only a fall into a label runs a `SEG` record. One
check a segment, not one an instruction, as fuel metering by basic blocks
does.

With too little fuel for a whole segment, the register loop stops at its
start (`wm_fuel_short`) and the loop in place counts what is left, one
instruction at a time, and stops exactly where the fuel ends. The next
slice goes on there, in place, until the register loop can take over. So
a stop is always between two instructions, the same ones in every build,
and `goto suspend` writes the whole state into `rt->saved`, as plain
data. With fuel off the counter still runs from its top.

Only the outermost call stops (`rt->nesting == 1`): a host function's own
calls back into the program run to the end, as the host's C stack cannot
be suspended.

## Snapshots

A position is an offset in the module and a side table index; functions are
indices; nothing holds a host address. So a snapshot from one build and
chip loads into another: a 64-bit build with records and a 32-bit one
running in place agree. Loading a snapshot of a predecoded module makes the
records once every frame is on the runtime, so making some cannot drop
others the snapshot stopped in; a frame that stopped at a segment's start
goes on in the register loop, the top one anywhere else in the loop in
place (`rt->saved.inplace`). A program waiting for a frame of paged memory
stopped inside a segment: there the function is translated again to put
what was pending into its slots (`wm_reg_stack_at`), and the loop in place
goes on with the access, so a snapshot can be taken while it waits. The width of references matters only to
modules that can have them on the value stack, where a function reference
is written as its index, as in globals and tables.

Reading a snapshot, each frame's function is validated again up to the
frame's position (`wm_code_stack`): that says what the stack holds there,
so the frames are checked against their code and each other (decision 11),
and the slots with references are found, before memory, globals or tables
change. A branch lands on its block's `end`, so a frame may stand on one
the code before it never reaches; there the stack is the block's and its
results. A CRC-32 ends the stream; fuzzing builds
(`FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION`) skip comparing it.

A state snapshot (`wm_snapshot_write_state`) is all of it but the memory's
bytes, for a program swapped out with its memory left to the pager: the
memory stays in the instance's store (`wm_store_release` frees everything
else), and a new instance of the module takes it back
(`wm_instance_new_with_memory`, no data segments, no start function) before
the state loads.

## Paged memory

A memory the heap has no block for is paged instead, in frames of
`WM_FRAME_SIZE` bytes. With a pager a memory is paged too, unless the pager
lets it stay in one block (its `block` callback, from the RAM it has to
spare): then all its frames count as in RAM and are reserved in storage,
and `wm_memory_block_out` sends it to storage whole (frames still all zero
need no copy; a dirty frame of zeros taken out of RAM is untouched again,
with no write and no slot, as Linux keeps no copy of a page of zeros;
frames `wm_memory_clean` copied ahead since the memory last could change
are not written again: decision 17) and lets it go on paged. `wm_memory_block_in` makes a paged
memory one block again when RAM has room: frames in RAM are copied, those
in storage read back, and their RAM and slots go (as the kernel of an OS
collapses small pages into a huge one).

With a frame pool (`WmFramePool`, decision 6 in
[decisions.md](decisions.md)) frames of memories with a pager come from a
region set aside at the start, never from the heap, and a block is the
memory's frames in a row in the pool. To make one, the engine picks a
window of the pool that holds nothing that may not move (another block, a
pinned or busy frame, a frame of a memory a call in progress uses), swaps
frames out of the way and the memory's own into place, and reads or zeroes
the rest: no heap and, for frames in RAM, no storage. It keeps for each
frame of the pool which memory and index use it, and moving one updates
that memory's frame table and drops its TLB entry. That keeps the fast path for every
program that fits (Mac CoreMark with a pager: 2343 paged, 2595 in one
block). A memory in one block is accessed as ever, by a bounds check. A paged one goes through a TLB
shared by its engine's memories (each has an address space number from
that engine in the key), with 16 entries by default; a miss stops the fast loop and `wm_execute` makes or
loads the frame. An access that crosses frames is done through the memory
functions and the loop steps past it.

## Linked instances

A host links modules itself (decision 23; wasm-rtos-dylink does
`dylink.0` this way). `wm_instance_link_function` makes a function import
a copy of its target `WmFunc`, so a call into another module is a call into
its code, fuel and stops work across modules, and the table entries made of
the import see it. A snapshot finds the instances linked to the one it is
given from those copies and from the functions in tables and globals,
numbers their functions one after another, and writes what they share
once.

## ESP32

A user who puts the interpreter loop in IRAM (`WM_HOT` as `IRAM_ATTR`) has
about 10 KB of heap less.
Code runs from flash through a 32 KB cache, and with the loop in IRAM a
kernel that switches programs often has the cache to itself: on a classic
ESP32 with wasm-rtos, 500 round trips between two programs through a queue
take 27 ms with it and 52 ms without. A program that runs alone gains
nothing (CoreMark 12.97 against 12.96).

Numeric helpers are not inlined on Xtensa (`WM_INLINE_OPS`), where a
compact loop leaves the flash cache room for the kernel.
