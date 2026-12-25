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
| `wm_loop_tape.c` | the tape's loop, and the loop as a part (decision 73) |
| `wm_tape_translate.c`, `wm_tape_pack.c`, `wm_tape_code.c` | a function checked and translated into words, these written as bytes, and the bytes read back |
| `wm_tape.h`, `wm_tape_code.h` | the words, segments and frames; the bytes |
| `wm_loop_place.c` | the loop in place, and the loop as a part |
| `wm_place_check.c`, `wm_place.h` | a function checked, and the table of where its branches go |
| `wm_num.c`, `wm_num.h` | integer and float operations, for every loop |
| `wm_exec.c` | what the loops call for: memory accesses across frames, memory and tables in bulk, calls out of the module |
| `wm_snapshot.c` | snapshots of a suspended call |
| `wm_heap.c`, `include/wm_heap.h` | a heap of the engine's own (TLSF) |
| `wm_wasi.c`, `include/wm_wasi.h` | WASI without files |

## Engine state

The host API uses one engine, `wm_engine`. The interpreter, loader and
memory code use its fields directly for the TLB, runtime list, last
error reason and installed operation tables.
`WmPaging` supplies the operations of a part.

The engine owns its part registry. Attach and detach pass the selected
engine to their callbacks, including for nested lists and rollback. The
public entry points select the default engine. Components whose own
state is still shared use that engine until they are migrated.

The import registry and its shared functions belong to the engine.
Modules with an engine-bearing store look up imports there. Paging
keeps its own state structure. The engine also
owns the host-call profile selection. Counters are stored with each
counted host function.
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


Loading checks the whole module once, in one pass, and gives its functions
to the loop it is loaded for (`WmLoop`, `prepare`): the tape translates each
there and then, the loop in place makes a table of its branches. Nothing is
translated while a program runs. Only a snapshot made in another loop can ask
for one function once more, with a segment where the program stands
(`wm_code_again`).

The module's bytes stay where they were loaded from, for its data, names and
snapshots. Loaded with `wm_module_load_over`, the tape lies over its
functions; a snapshot that needs one reads it from what
`wm_module_set_source` gave.
Values live in 32-bit slots (i64 and f64 take two), which keeps stacks
small on 8- and 32-bit chips.

Without validation (`WM_HAS_VALIDATION=0`) the same pass prepares the code but
trusts the program: type, alignment and other validity checks are
left out, so an invalid program can misbehave. Checks that keep the
engine's own arrays in bounds stay.

## The tape

A module runs in the loop it was loaded for (`WmLoop`, decision 73): the
tape, below, or in place, where the module's own bytes are the code, the
operand stack is in memory with a stack pointer, and `WmSide` says for each
branch where it goes and which values stay.

The tape is code for a register machine: an operation and the slots of its
operands and result, parameters and locals first, then the operand stack at
slots fixed by its depth. There is no stack pointer.

It is made of **segments**: at most `WM_SEGMENT` (32) WebAssembly
instructions in a row with one way in. Between two segments the
state is exactly WebAssembly's: every local and operand in its slot, every
caller at its place. Inside of one the translator keeps a `local.get`, a
constant or a result as what it is until something needs it in its slot:
`local.get a; i32.const 4; i32.add; local.set b` is one operation, `b = a + 4`.

A function is translated into 32-bit words first (`source/wm_tape.h`), one
function at a time, and these are written as bytes, which is what runs
(`source/wm_tape_code.h`): the operation, a byte for each slot, numbers and
jumps of 8 or 16 bits, far jumps of 32. Where a segment begins stands its cost
in fuel. Where in the function's bytes that is says a map beside the code,
mostly a byte a segment. The code is mostly shorter than the WebAssembly it is
made of, so it can be written over that while it is read; if it turns out
longer, it moves to a block of its own.

Memory in bulk and calls of imports begin segments of their own. Long ones
go in pieces, what is left kept in their operands' slots.

What a module may not have is the same in every loop, so what loads on one
board loads on another: over 65,535 functions, or as many imports; a function
of over 1 MB, 250 slots of parameters or a frame of 4,000 slots.

Without computed goto (`WM_COMPUTED_GOTO=0`) both loops are a `switch`, about
3 KB smaller on a Cortex-M4: CoreMark takes 122 M cycles there on the tape where
it takes 102, and 897 in place where it takes 422 (emulated).

## Calls

A `WmFiber` is one call of the host: frames grow up from the start of the
runtime's stack, return addresses down from its end. When they meet, the
stack is doubled, up to what `wm_runtime_new` was given; with no heap for
that the outermost call stops with `WM_STOP_MEMORY` and tries again when
resumed. A host function that calls back in gets a fiber above its
caller's, on the C stack.

The runtime keeps the slot the results of the host function called last go
in (`wm_answer`). One that stopped the program before it has them needs no
more: the host writes them there before the program goes on. A snapshot
carries it, and as every loop lays a frame out alike it is right in the one
the program goes on in.

## Fuel

One unit of fuel is one WebAssembly instruction of the module. The
interpreter counts it itself: programs are not rewritten or instrumented,
so any `.wasm` from any compiler is counted the same way.

The tape pays by segments: one check on entry. One that cannot be paid is not
begun, and what is left (`kept`) is given back with the next slice. In place
fuel is taken 32 at a time and counted down by the instruction. So the fuel
used is the same in every build and for every slicing.

A stop asked for from outside (`wm_ask_stop`) is seen at the next
segment, or between two bites of fuel. A segment is limited in instructions, not in time: on a Black Pill
that wait is up to 11.5 us in CoreMark, 185 us in a segment full of
software `f64.sqrt` and `f64.div`.

Only the outermost call stops (`rt->first`): a host function's own
calls back into the program run to the end, as the host's C stack cannot
be suspended.

## Snapshots

A frame is written as its function's number, the offset in its bytes of the
instruction it goes on with, and its first slot; no host address and nothing
of a loop is in a snapshot. The header holds the format's version, the width
of references and the modules' hashes: a snapshot loads into any build that
agrees on them, on any chip, in any loop.

Reading one, each frame's loop is asked where it goes on from that offset and
which call stands before it, before memory, globals or tables change. Where a
module can have references on its stack, the loop reads the function once more
to learn which slots hold them;
a function reference is written as its index. A CRC-32 ends the stream;
fuzzing builds (`FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION`) skip comparing
it.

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
that engine in the key), with 16 entries by default; a miss leaves the
loop's fast path for `wm_access`, which makes or loads the frame, and which
also does an access that crosses frames.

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

Measured with the loops before decision 72, not yet with the tape.

A user who puts the interpreter loop in IRAM (`WM_HOT` as `IRAM_ATTR`) has
about 10 KB of heap less.
Code runs from flash through a 32 KB cache, and with the loop in IRAM a
kernel that switches programs often has the cache to itself: on a classic
ESP32 with wasm-rtos, 500 round trips between two programs through a queue
take 27 ms with it and 52 ms without. A program that runs alone gains
nothing (CoreMark 12.97 against 12.96).
