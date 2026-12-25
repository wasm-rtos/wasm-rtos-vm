# Changelog

## Unreleased

- **Two loops, each a part** (decision 73): a host lists `wm_loop_tape` or
  `wm_loop_place`, and no module loads without one (`WM_REASON_NO_LOOP`). A
  program stopped in one goes on in the other; snapshots have a new format.
  New: `wm_ask_stop`, `wm_module_load_over`, `wm_module_set_source`,
  `WM_MORE`, `WM_HAS_SNAPSHOTS`, and `wm_answer`: where the results of a host
  function go that stopped the program before it had them, in any loop. The
  stack holds return addresses too: `wm_runtime_new` with `max_frames` 0
  gives values and calls one room, and calls go as deep in every loop and on
  every chip. A module's code is charged to its store. `WM_NESTED_CALLS`: how
  often a host's functions may call back in, one inside of another. Limits,
  the same in both loops: 65,535 functions, and as many imports; a function
  of 1 MB, 250 slots of parameters and a frame of 4,000.

- **Snapshots of paged memory**: read a frame at a time, not a byte, and a
  frame never touched is passed over: ten times faster for a program that
  uses little of its memory. A frame that cannot come back from the pager's
  storage fails the snapshot; it was written as zeros.

- **Paging keeps only what is in RAM; the pager places frames**
  (decision 71): a paged memory's frames in RAM are in a table of their
  own, not arrays as long as the memory. `WmPager`'s `write`, `read`,
  `drop`, `read_start`, `finish` and `write_start` take the frame's
  `(memory, index)` instead of a slot; where its copy goes is the
  pager's. The engine keeps a bit per frame (the pager has a copy).
  `wm_memory_frame_slot` is gone. A memory of 64 MiB keeps 2,672
  bytes in the engine instead of 360,576; with the kernel's slots,
  80,112 (computer).

- **Handles** (decision 70): an object of the host's is `h` in a method's
  signature, `H` at its last use, a pointer in `WM_POINTER_CELLS` cells;
  a .wasm object passes it as a number from 1, the same until its `H`,
  in a table `wm_object_wasm_free` frees. Code images are an object of
  kind `wm_code_images` (`WM_CODE_LOADED` `v(hb)`, `WM_CODE_FREED`
  `v(H)`); `WmCodeImages` is gone.

- **Buffers** (decision 69): a method's signature names the caller's
  bytes with `b` (read) or `B` (read and written), a pointer in
  `WM_POINTER_CELLS` cells (`wm_args_pointer`, `wm_args_set_pointer`)
  and a length. A .wasm object copies them into an area of the module's
  memory got through its `cabi_realloc`, and a `B`'s back; a module
  without it is refused (`WM_REASON_OBJECT_NO_REALLOC`).

- **An import's signature in one place**: `wm_module_import_signature`
  writes a function import's type as a host function's signature
  (`"i(iI)"`); WASI's absent functions use it, and so does a host that
  answers imports it does not know (the kernel's ABI), instead of a copy
  each.

- **Objects** (decision 68): `WmPartKind.methods` and `method_count`
  name a kind's methods (`WmMethod`); a part of such a kind is a
  `WmObject` whose calls read their arguments from cells and return
  their answer (`WmMethodCall`, `wm_object_call`). `wm_object_wasm`
  makes one of a .wasm instance's exports (`WmWasmObject`, up to `WM_OBJECT_METHODS`),
  attached and called as a native one; a method it does not export is
  NULL, as in a native object that lacks it. Every kind's initializer is
  designated (`.name =`, `.attach =`), so a field added at the end
  needs no change elsewhere.

- **Parts of the host's one system stay on the default engine**
  (decision 67). `WmPartKind.default_engine` marks a kind that sets what
  the host has once for every engine (a kernel, a device's port, a
  loader's settings, the texts of reasons); another engine refuses it
  before its callback runs, with `WM_REASON_PART_DEFAULT_ENGINE_ONLY` in
  that engine. `wm_part_failed_in` names an engine's failed part.
  `wm_reason_texts` is such a kind. Every kind's initializer now gives
  both fields.

- **Shared host functions outlive their last table while used**: with
  `WM_STORE_BYTES`, detaching an engine's last table of imports while a
  store or a module of it lives keeps the shared functions their
  instances call; the engine's shutdown frees them. Before, they were
  freed under a live instance.

- **`wm_part_detach_in(engine, NULL)` is refused** (`PART_NOT_ALONE`)
  instead of matching a list's record and reading through NULL.

- **Engines made and freed by the host** (decision 67): `wm_engine_new`,
  `wm_engine_free`, and `wm_parts_attach_in`, `wm_part_attach_in`,
  `wm_part_detach_in`. An engine is refused while a store or a module of
  it lives; then its own functions go, its parts are detached and it is
  freed. A part that refuses to detach stops shutdown. A retry resumes
  with that part. The default engine is never freed.

- **A module knows its engine** (decision 66). `wm_module_load_in` loads
  a module shared in a given engine, and `wm_store_engine` says a store's.
  Allocation, failure reasons, imports and the code cache use the module's
  engine. `wm_module_engine` says a module's engine and `wm_store_new_in`
  makes a store in a given one. Without `WM_STORE_BYTES` the AVR objects are unchanged but for
  the two new functions and one reason.

- **Each engine keeps the reason of its own failures** (decision 65).
  `wm_fail_in` and `wm_last_reason_in` take the engine; `wm_fail` and
  `wm_last_reason` stay the default engine's. Without `WM_STORE_BYTES`
  the AVR objects are unchanged but for the two new functions.

- **Store limits and WASI state follow their engine** (decision 64).
  Failed attachment also unwinds parts installed by nested calls.

- **Wasm calls, resumption and snapshots use the runtime's engine**
  (decision 63). Guest functions and linear memory cannot be used
  across engines.

- **Validation and translation scratch use the module's allocator**
  (decision 62). Uncharged allocations retain their engine when grown
  or freed.

- **Modules use their engine's fast part and code cache** (decision 61).
  Code loading, eviction, code images and module cleanup use that owner.

- **Pager state, frame pools and CLOCK rings belong to their engine**
  (decision 60). An individual detach returns `-WM_EBUSY` while the
  pager or pool is in use.

- **Paging dispatch follows the memory's engine** (decision 59).
  The default interpreter machine code and the standalone Uno size
  build are unchanged.

- **Address spaces and TLB invalidation follow the memory's engine**
  (decision 58). With accounting off, the affected objects use 52
  fewer bytes of text and initialized data on ARM and 60 fewer on
  Xtensa. Static RAM and the standalone Uno size build are unchanged.

- **Runtime registration and TLB selection follow the store's engine**
  (decision 57). The standalone Uno size build is unchanged.

- **Translated code chunks belong to their engine** (decision 56).
  The standalone Uno size build is unchanged.

- **Code-cache state belongs to the engine** (decision 55). The
  standalone Uno size build is unchanged.

- **Each attached TLSF heap belongs to its engine** (decision 54).
  The standalone Uno size build is unchanged.

- **Engine allocators can carry an internal context** (decision 53).
  The public allocator part is unchanged. Uno size build: flash +22
  bytes, static RAM unchanged.

- **Host-call profile selection belongs to the engine** (decision 52).
  Uncounted function objects keep their previous size.

- **Host import tables and shared functions belong to their engine**
  (decision 51). Custom table finders receive the engine selecting
  the import.

- **Code image notifications follow the module's engine** (decision 50).
  A failed parse frees the loader's allocations without notifying the
  code image observer.

- **Part registration belongs to the engine** (decision 49). Part
  callbacks receive `WmEngine*` before the part pointer, and existing
  public attach and detach calls select the default engine.

- **Stores use their engine's allocator** with byte accounting (decision
  48). Generic resize and free use the block's original owner. The Uno
  size build is unchanged.

- **The engine owns its allocator state** (decision 47). Test build
  flash: Uno −6 bytes, ESP32 −40, Black Pill −32. Static RAM: Uno +1
  byte, ESP32 −8, Black Pill unchanged.

- **Allocator state in one structure** (decision 46). Uno size build:
  flash −6 bytes, static RAM −2 bytes.

- **Module loads account to their own store** (decision 45). Allocations
  made independently by a host callback during a load are charged to
  their own owner. Uno size build: flash +4 bytes, static RAM unchanged.

- **Engine state in structures**: shared fields in `WmEngine`, with
  separate state for caches, paging, registries and profiling (decision
  44). Uno size build: 29,972 bytes flash and 82 bytes static RAM, as before.

- **WASI's functions in the engine's memory**: the calls `wm_wasi_resolve`
  makes are allocated through the engine's allocator (`wm_allocate`, a
  listed `WmAllocatorPart` or `wm_heap`) instead of the C library's, and
  their signatures read by `wm_signature`, as every host function's.
  `wm_wasi.c` ARM -80 bytes, Xtensa -91.

- **Every setting in `wm_config.h`**: the heap's (`WM_HEAP_MAX_LOG2`,
  `WM_HEAP_ALIGN_LOG2`, `WM_HEAP_SL_LOG2`), the code area's
  (`WM_CODE_SLACK`, `WM_CODE_MOVE_ALWAYS`), the translator's
  (`WM_REG_PENDING`) and `WM_TLB_ENTRIES` moved there word for word; a
  build with `WM_PREDECODE` 1 and `WM_COMPUTED_GOTO` 0 now stops with an
  `#error`. The machine code is the same byte for byte.

- **One TLB**: the list of TLBs for programs on several threads is gone
  (`wm_tlb_init`, its links, its first-use flag). No host could make a
  second one, and the engine runs on one thread at a time; every runtime
  uses the TLB the engine has, empty as zeroed memory. Each runtime still
  points at its TLB, so the loops' machine code is the same byte for
  byte. Paging -180 bytes of code on ARM, -176 on Xtensa; Black Pill
  firmware -128 bytes of flash, -8 of RAM.

- **A function's records made with nothing grown** (decision 43): its side
  table entries, the map's places and the branches to fix are counted
  from its code and made once at that size. `printf_core`'s records at its
  call: 77.4 KB -> 64.8 KB at once; copies of a 40 KB program with
  `printf` predecoded at the call: Black Pill 2 -> 4, ESP32 12 -> 16. Speed
  the same, Uno the same.

- **Records counted at load, made at their size** (decision 42): the
  check that a predecoded module's functions can be made counts their
  records instead of making them, and a function's records are made at
  their counted size at once, not grown by doubling. A 40 KB program with
  `printf`: 113 KB -> 62 KB above what it keeps while its first instance
  is made; copies with `printf_core` predecoded at its call: Black Pill
  0 -> 2, ESP32 12. Speed the same.

- **What stack a program needs** (decision 41): `wm_module_stack_need`
  gives the stack bytes and frames an export needs, exactly what
  `wm_runtime_new` must be given, or `-WM_ELIMIT` when its calls have no
  bound (recursion, or a table the host can fill). The analysis is linked
  only when called (ARM 1 388 bytes); the loader +104 bytes on ARM, Uno
  (no validation, i64 or reference types) +70 bytes.

- **A board's set is the user's, in `wm_options.h`** (decision 40): the
  engine includes `wm_options.h` when it is on the include path; every
  option has one default, the same on every processor, and no platform is
  named in the sources. `WM_TINY`, `WM_IRAM` and `WM_PROGRAM_IN_FLASH` are
  gone, and each stops the build saying what to set instead (`WM_HAS_...`,
  `WM_HOT`, `WM_RD8`). New `WM_SMALL_PROGRAMS`: programs below 64 KiB, the side table
  and a block's counts in 16 bits. An AVR's set is in
  `tools/avr/wm_options.h`. Uno (no validation, i64 or reference types):
  flash 30 696 to 29 902 bytes in code alone, the most memory a module
  takes while it loads 1 149 to 1 061 bytes.

- **Traces always** (decision 39): `WM_HAS_TRACE` is gone; `wm_trace`
  always tells where a trap was, on every board. `wm_func_name` finds the
  name section when asked, so the loader notes nothing and a module keeps
  8 bytes less; traps are noted on their cold exits only. Uno (`WM_TINY`):
  flash -6 bytes, now with traces.

- **The allocator is a part only; a list's order does not matter** (decision
  38): `WM_HAS_ALLOCATOR` is gone, every allocation goes through one
  pointer, the C library's until a host lists `WmAllocatorPart` or
  `WmHeapPart`, anywhere in its list. A kind marked `first` (the new last
  field of `WmPartKind`) attaches before the other parts of its call; an
  allocator is refused once anything was allocated, exactly. Uno
  (`WM_TINY`): flash +202 bytes, RAM +4.

- **One set of error codes for every brick** (decision 37): every call returns
  an int, 0 or `-WM_E...` (the programs' `WR_E...` numbers), and a call of a
  program a positive `WM_STOP_...` when it stopped; why in `wm_last_reason()`.
  `WmResult` strings, the stop strings and `WM_TERSE_ERRORS` are gone; the
  texts are a part, `wm_error_texts`, and a build that lists none carries no
  text (Uno: static RAM 194 to 78 bytes, flash +500).

- **Any C compiler builds the engine** (decision 36): what a compiler adds
  (builtins, attributes) is asked for in one place of `wm_config.h` and
  used where it has it, with a plain C fallback for each; only computed
  goto still depends on GNU C. The machine code is the same as before on
  clang, and GCC for Xtensa, ARM, RISC-V and AVR. `tools/check.sh` runs
  the spec suite on standard C alone.

- **Paging not listed is not linked**: the interpreter's TLB misses go
  through `wm_paging_ops` (`fault`, `fault_in_ram`) like every other paged
  access, so a build that does not list `wm_paging` carries none of its
  frames, ring or loading, as decision 30 promised. A minimal engine on a
  Cortex-M: 37 308 → 35 836 bytes of flash, 40 bytes less RAM; on AVR with
  frames built in 44 588 → 41 022. The loops' instructions are the same.

- **Parts** (decision 35): a host lists what it is made of — a constant
  structure per part whose first field is its kind (`WmPart`), the list
  pointers to them, the same in C and C++, no macros —
  `wm_parts_attach(parts, count)` with `wm_fast`, `wm_paging`,
  `WmAllocatorPart`, `WmHeapPart`, `WmProfile`, `WmPager`, `WmFramePool`,
  `WmCodeImages`, `WmStoreLimit`, tables of host functions
  (`WmHostImports`) and lists of parts (`WmPartList`); each part's kind
  attaches it, so what no list names is not linked. Nothing is copied: a
  part stays while attached. An error undoes what its call attached and
  names the part (`wm_part_failed`); parts attached later
  (`wm_part_attach`) are seen by modules instantiated after them;
  `wm_parts_detach_all` at shutdown. Host functions are listed by module,
  name and signature, made once and shared (`wm_host_function_shared`),
  and found for a module by `wm_host_import_find` or the resolver
  `wm_host_imports_resolve`. The calls they replace (`wm_fast_add`,
  `wm_paging_add`, `wm_set_allocator`, `wm_set_code_allocator`,
  `wm_set_profile`, `wm_set_pager`, `wm_set_frame_pool`,
  `wm_set_code_images`, `wm_set_store_growing`, `wm_heap_use`) are no
  longer public: one model. The Uno: 29970 bytes (+4).

- **One reader of a module's numbers**: a function's name for a trace
  (`wm_func_name`) is read with the module's own reader, every bound
  checked as before; the second LEB128 reader it had is gone.

- **One topic per file** (code moved word for word, no change in
  behavior; the loops' machine code the same on Mac and Xtensa):
  `wm_instance.c` keeps instances and the objects they share; runtimes (a
  call's stack and frames, fuel, calling and resuming, the trace of a
  trap) moved to `wm_runtime.c`, the engine's allocations and what a store
  is charged to `wm_store.c`. Code images moved from `wm_code.c` to
  `wm_code_image.c`; whether a module runs predecoded
  (`wm_fast_predecode`, `wm_module_predecode`) from `wm_module.c` to
  `wm_translate.c`; what a module says of itself — an import's type
  (`wm_module_import_type`) and a function's name (`wm_func_name`) — to
  `wm_module.c`. Uno 14 bytes larger (calls between files), within its
  budget.

- **What a host includes, apart** (the paths change, nothing else): `wm.h`,
  `wm_wasi.h` and `wm_heap.h` moved to `include/`, which is all a host
  adds to its include path (`-I include`); `source/` is the engine, built
  and never included, its own headers (`wm_internal.h`, `wm_config.h`,
  `wm_defs.def`) with it. A host that included `source/wm.h` includes
  `include/wm.h`.

- **Paging in a file of its own, and fewer conditions in the middle of the
  code** (no change in behavior): `wm_paging.c` holds paged memory (frames,
  the TLB, the pager, taking frames out of RAM) under one `WM_HAS_MMU`,
  with its stubs for builds without it; `wm_memory.c` keeps memory itself
  (210 lines), reaching paging only through `wm_paging` at its seams, and
  `wm_memory_pin` joined the other memory functions there. Conditions that
  repeated the one around them (`#if WM_PREDECODE` inside `#if
  WM_PREDECODE`, an `#if !WM_PREDECODE` there that never compiled) and two
  blocks of one condition in a row are gone: 21 lines, the same object
  code in every build. The section headings of `wm_internal.h` and
  `wm_config.h` have their space back. ESP32 firmware 12 bytes larger
  (two files' alignment), RAM the same; without paging the same size.

- **The engine's shared header, readable** (no change in the code built:
  every object file the same): how a build is made (its settings, the
  platform's attributes, how errors read) moved from `wm_internal.h` to
  `wm_config.h`; `wm_internal.h` keeps the structures and the functions
  the files offer each other, in sections that name the files behind them,
  with the few declarations that were at its end under their topics.
  `docs/internals.md` opens with a table of the files and their topics.

- **Every access of a paged memory goes through the TLB** (decision 30,
  later): the accesses without a record of their own in the register loop
  (bytes, halves, `i64`) and every access of the loop in place looked a
  paged memory's frame up through the memory functions each time; they
  now use the TLB and fill it on a miss. An Arduino sketch on an ESP32
  (its memory paged): host instructions of a `digitalWrite` 1213 -> 868
  million for a million calls on a computer.

- **No room at load slows one function, not its module** (decision 21,
  later): a function whose records find no room while the module is
  predecoded runs in place by itself, from side table entries the module
  keeps for it, until they fit; the module stays predecoded. Before, the
  whole module ran in place for good: an Arduino sketch on an ESP32 short
  of heap, 1.37 µs an instruction against 0.18 now. Refused at a call
  too, such a function runs in place for good instead of translating
  again at every call (an Arduino example on an ESP32: 30.7 → 27.3 s).

- **A host may count its functions' calls** (decision 34): host functions
  made after `wm_set_profile` count their calls and the time in them on the
  host's clock (`wm_host_function_counts`); `wm_frames` names the functions
  a suspended call stands in, for sampling where programs spend their
  instructions. The loops are not touched, and a host that never profiles
  links none of it.

- **A call within an instance needs no object of the function** (decision
  33): a function has an object in its instance only once it is a value
  (a table's element, `ref.func`, an export, the start function), made
  then and given again; a call within the instance takes the callee's code
  from the module, and the loops load an instance's bytes and memory again
  only when a call or return moves to another. An instance takes 24 bytes
  less on a Cortex-M4 (14 on AVR) for each function that is never a value:
  a program of 133 functions about 2.6 KB, a C library linked dynamically
  (1284 functions) about 29 KB in each program. CoreMark in place +13% on
  a computer, predecoded the same. `wm_trace` gives a module and an index
  (`WmTraceFrame`), `wm_func_name` takes them; `wm_instance_export` takes
  the instance unqualified. A snapshot read short of heap while its frames
  are checked now says "exhaustion" instead of "does not fit".

- **Extended constant expressions** (decision 32, Wasm 3.0): `i32.add`,
  `i32.sub`, `i32.mul` and their i64 forms in a global's initial value and
  a segment's offset, which position-independent code uses
  (`__memory_base` plus an offset; the WASI SDK's `libc.so`). The
  proposal's official tests run with the 2.0 suite.
- **Whoever keeps code images is told of every module** (decision 31):
  `wm_set_code_images` sets calls for each module `wm_module_load` loads
  and `wm_module_free` frees, whoever loads it, so a loader's libraries get
  images as programs do.
- **Paging is there once a host adds it** (decision 30): `wm_paging_add()`,
  or a pager (`wm_set_pager`) or a frame pool, which add it. Without it a
  memory is one block from the heap, or is not made (and memory.grow fails
  where no larger block is), and paging is not linked (Cortex-M4, a host
  that only runs programs, with neither paging nor the register loop: 64.9
  KB of flash, from 105.5). A host whose heap may be cut up (the frames
  let a memory live anywhere in it) adds the one call.
- **The register loop is there once a host adds it** (decision 29):
  `wm_fast_add()`, called at start, before modules are instantiated; a
  module whose first instance comes before it, or a host that never calls
  it, runs in place, and the loop, its translation and the code cache are
  not linked (Cortex-M4, a host that only runs programs: 105.5 to 70.6 KB
  of flash; with it, 0.4 KB more than before). A host that wants the
  speed it had adds the one call. `wm_module_predecoded` says why a module
  runs in place; `wm_code_image_map` refuses without the loop.
- **4 KB less flash with paging**: a frame never touched read through
  `wm_memory_read` is zeros filled in place, not copied from a constant
  frame of zeros kept in flash (Cortex-M4: 127.2 to 123.1 KB for a host
  that only runs programs).
- **The places of a function's records in a map after them** (decision
  28): where the register loop stopped (offset, side table position,
  stack top) is read with no heap, so a stop, a snapshot and a task's
  swap-out need none; before, they translated the function again (3.6 to
  56 KB of heap, when the heap was short). Records take 13 to 17% more
  (CoreMark 15.4 to 18.1 KB, in a code image too); the tail once made
  (8.7 KB for CoreMark) is now its side table alone. Short of heap for
  that, a slice ends at the segment's start. CoreMark in the kernel's
  slices +1% machine instructions.
- **A runtime's stack grows as calls need** (decision 27): it starts at
  `WM_STACK_START` bytes (512; 0 on AVR, all at once) and doubles up to
  what `wm_runtime_new` was given; past that the call stack is exhausted
  as before. `wm_runtime_stack` is the stack as it is now (it moves when
  it grows); `wm_runtime_stack_peak` is new. A kernel task costs about
  9.5 KB less: twice the programs on the boards.
- **`wm_frame_get`, `wm_frame_put` and `wm_memory_wait`** (decision 26): a
  frame for the host made as programs' frames are, the pager making room
  for it; a call that finds no heap for its code waits, suspended where
  it stood (at its very start too), instead of ending, and so does a memory access short of heap
  for a frame.
- **Fixed**: with frames from the heap, an access that made a frame could
  let the heap give up the running function's code, and the loop went on
  in freed records; the loops now name the function they run before such
  an access, as before a host call.
- **Fixed**: on 64-bit hosts a span of the code area could start where its
  header (an owner pointer) was not aligned, after a span of an odd number
  of cells; spans are now a whole number of pointer-sized steps (no change
  where a pointer fits a cell: 32-bit and smaller chips). `tools/check.sh`
  stops at undefined behavior and runs the kernel's tests sanitized too.
- **Fixed**: `wm_memory_read` and `wm_memory_write` of 0 bytes called
  `memcpy` with the caller's pointer, which may be NULL then (undefined
  behavior, caught by UBSan where the C library marks `memcpy` nonnull).
- **Stores** (decision 25), as wasm-c-api's, and one model of ownership:
  every instance, memory, table, global and runtime is made in a store
  (`wm_store_new`), the store first: `wm_instance_new(&i, store, ...)`,
  `wm_memory_new(store, ...)`, `wm_table_new(store, ...)`,
  `wm_global_new(store, ...)`, `wm_runtime_new(store, ...)`,
  `wm_module_load(&m, store, ...)` (NULL: the engine's, shared), and goes
  with it (`wm_store_free`) in any order, or alone. **Gone before 1.0 is
  tagged**: `wm_instantiate`, `wm_instantiate_with_memory`,
  `wm_instance_detach_memory`, `wm_memory_new_paged`, and the functions
  above without a store. The host is asked before a store's memory or table is made or
  grows (`wm_set_store_growing`) and decides how much a program may have;
  with `WM_STORE_BYTES=1` a store counts every byte (`wm_store_bytes`).
  `wm_store_release` keeps only its memories,
  for instances made again on them (`wm_instance_new_with_memory`). A
  module of the engine counts its instances and tells its owner of the
  last (`wm_module_on_unused`). The functions of 1.0 are unchanged.
- **A kept memory the module imports** (decision 24):
  `wm_instantiate_with_memory` binds a memory kept apart to a module's
  memory import too (the resolver is not asked for it; it stays the
  caller's), writing no data segments and running no start function, so
  a linker's libraries come back from swap on the program's memory.
- **Modules read and linked through `wm.h`** (decision 23), named after
  WebAssembly's JS API: `wm_module_imports`, `wm_module_exports` and
  `wm_module_custom_sections` (`WmExternType`); `wm_instance_link_function`
  binds a function import left unresolved, as `WmResolver`'s comment
  promised; `wm_table_size`, `wm_table_get`, `wm_table_set`. A host can
  link modules of its own format without the engine's internals.
- **Snapshots of linked instances** (decision 23): a snapshot is of the
  instance given and every instance linked to it, with calls between
  them on the stack, and the memories, tables and mutable globals they
  use (imported ones too) written once each. The format is version 3;
  version 2 is refused. A host function in a table or on the stack is
  kept; version 2 wrote it as null.

- **WASI without files** (decision 19): `wm_wasi.h` answers the WASI
  preview 1 calls that need no file system for any host, through a
  `WmWasiHost` of plain functions; every other WASI call links and
  returns ENOSYS. Moved from the wasm-rtos kernel, which now uses it.
- **The public API at 1.0** in `docs/api-1.0.txt`, checked by
  `tools/check-api.py` in CI: names are only added.
- **The translator's state is in the heap, not on the C stack**: it took
  6 400 bytes of stack on a Cortex-M4, which on an STM32 with STM32duino
  (1 KiB of stack above the heap) overwrote the heap when it was nearly
  full and hung the board; now 240 bytes. CI keeps every function under
  1 KiB of stack.
- **Frames written ahead of need** (decision 17): `wm_memory_clean`
  writes one more frame of a memory to storage between runs and keeps it
  in RAM, so a memory in one block later leaves RAM with no write (a
  count of what may change it says whether the copies hold), and a paged
  memory's dirty frames come out clean.
- **A frame of zeros is not stored**: a dirty frame all zero that leaves
  RAM is untouched again, with no write and its slot given back (a
  program's memory measured 31% to 87% frames of zeros).
- **Shorter records**: branches that move no values hold their distance in
  their head; i64 and f64 constants are one record; other accesses two
  cells. CoreMark's records 17.0 to 15.3 KB, below the stack loop's.
- **A module that finds no room** drops predecoded code first and tries
  again, as frames and tables did (decision 3).
- **The register loop** (decision 16) in place of the stack loop: frame
  slots as operands, the stack at slots fixed by its depth, moves taken
  into operands, no records for block markers, compares with their
  branches. Fuel charged by segments, exact by the instruction (the loop
  in place counts the rest of a short one); snapshots as before. CoreMark
  ESP32 +33% (-Os +31%), Black Pill +28%, Mac +14.5% (+9% in the
  kernel's slices); the loop's code on Xtensa
  11.8 KB to 6.6 KB. The stack loop's forms and fused records (decision
  14) go with it; `WM_NOP_RUNS` is gone, `WM_FUSE` is the loop in place's.
- **Moves fused with what takes them next**: eleven records chosen by the
  profile (a local set, got or teed together with the add, shift, load,
  store, compare or branch after it). CoreMark records run −12.4%; ESP32
  +7.7% (-Os +8.2%), Black Pill +11.0%, Mac +7.5%.
- **Code images** (decision 15): a module's decoded code written once to
  flash or PSRAM (`wm_code_image_write`) and mapped from there
  (`wm_code_image_map`). The code cache copies the hot functions into RAM
  and drops them back to the image; a function without room runs from the
  image. CoreMark from the image with no RAM for code: ESP32 16.02 (16.55
  in RAM), Black Pill 7.61 (8.08); with a code cache of one byte 16.28 and
  7.94, against 8.55 and 4.46 without an image. Checked like a snapshot: the build's tag and a CRC, and with
  validation every function's records made again and compared.
- **Fixed**: the code cache's CLOCK hand skipped every module after the
  first that had no more functions than it, so their records were never
  dropped.
- **The paged path faster**: an addend in each TLB entry, as QEMU has,
  and the fused loads working on paged memories too. CoreMark with every
  memory paged +6.1% on ESP32, +4.6% on a Mac; memory in one block +0.7%
  on ESP32, +0.4% on a Black Pill.
- **Forms** (decision 14): an i32 instruction with its operands in the
  records before it, a local or a constant, and its result into a local,
  in one dispatch, fuel and snapshots exact as before. 18 forms chosen by
  the profile. CoreMark on ESP32 +3.7%, on a Black Pill +8.8%, in the
  system on ESP32 +7.5% with the
  previous change; the kernel's queue round trips 97 → 56 ms.
- **Fused records chosen by the profile**, made from `wm_ops.def`:
  `local.tee` with a constant, `local.get` with an 8- or 16-bit load, a
  constant with `shl` or `shr_u`. CoreMark +2.9% on ESP32, +3.8% on a
  Black Pill, +4.3% on a Mac. The loop in place's short i32 paths come
  from the list too.
- **Rules for the hot code** (decision 13), and checkpoints for testing:
  `tools/quick.sh` after an edit, `check.sh` after a step, the boards
  and a pull request after a piece of work.
- **What runs, counted** (decision 12): a `WM_PROFILE` build counts every
  record and pair of records the fast loop runs and every opcode run in
  place; `tools/profile.py` prints them. CI compares the speed (machine
  instructions per WebAssembly instruction of a short CoreMark under
  cachegrind) and the AVR test program's flash with a pull request's base, and fails past
  2% worse.
- **Snapshots are checked as modules are** (decision 11): reading one
  validates each frame's function again up to the frame's position, and
  refuses a frame between instructions, with another side table entry or
  a stack of the wrong height, before anything of the instance changes.
  A function reference on the stack is written as its index: it no longer
  points into the instance it was taken from (that was a use after free
  in a fresh instance). A CRC-32 ends every snapshot. **The snapshot
  format is now version 2**: version 1 snapshots do not load.
- **Fuzzing** (decision 10): libFuzzer targets for the loader, running a
  module, snapshots, and the engine against itself (predecoded, in place
  and in slices with a snapshot must agree); `tools/fuzz.sh`, a minute of
  each in CI. It found two reads past the end of a module in the loader,
  fixed. After a call that trapped the fuel left is not defined.
- **The instructions described once** (decision 9): the predecoded records
  and the i32 operations both loops run are lines of `source/wm_ops.def`,
  from which their kinds, the handler table, the predecoder's choice and
  the operations themselves are made. Speed unchanged (ESP32 -Os +0.9%).
- **A faster fast loop** (decision 8): the top of the stack in a register,
  canonical types with `call_indirect` comparing pointers, handlers of
  their own for byte and 16-bit loads and stores and for one-slot globals,
  and the stack pointer kept in a register on Xtensa. CoreMark +28.8% on
  ESP32, +15.5% on a Mac; a function object is 12 bytes smaller on 32-bit
  chips.
- **Less memory for every instance and module** (decision 7): function
  objects only for a module's own functions and its unlinked imports, and
  the module's arrays trimmed to their elements once it is loaded. The
  tour program's module is 26% smaller and each of its processes 920 bytes
  smaller on ESP32; the Uno test program runs again.

## 1.0.0 — 2026-11-13

The first release: the WebAssembly interpreter wasm-rtos runs programs on.

- **An interpreter that can stop anywhere.** Programs run for a budget of
  fuel (`wm_set_fuel`) and stop at any instruction; a running program is
  saved and restored (`wm_snapshot_*`) as a stream that names functions and
  memory, not host addresses, so it goes on in another build or on another
  machine.
- **Predecoded code as a cache.** Functions are decoded into records packed
  in 32-bit cells when first called; the code cache drops them when memory
  is short, and a build can run the bytecode in place instead.
- **Paged memory.** Linear memory in frames (`WM_FRAME_SIZE`, 4 KiB by
  default) behind a TLB, with a pager the host gives: frames leave RAM and
  come back on touch, read and written in the background while the program
  waits or goes on, chosen by a CLOCK hand. A memory stays one block, at
  full speed, while RAM has room, leaves whole and comes back whole; frames
  come from a pool set aside so they never cut up the heap. A frame's slot
  can be read and forgotten (`wm_memory_frame_slot`,
  `wm_memory_frame_unstore`) for hosts with several stores.
- **State snapshots** of an instance apart from its memory, for swapping a
  program out.
- **`dylink.0`** programs and shared libraries, each process with its own
  library data.
- **Build options** for small chips: no i64, no floats, no reference types,
  no validation, no predecoding, memory always one block.
- Checked by `tools/check.sh` in CI: the spec tests in every build, paged,
  swapped and with three frames of RAM; snapshots between builds; the
  kernel's tests.

Decisions: [`docs/decisions.md`](docs/decisions.md).
