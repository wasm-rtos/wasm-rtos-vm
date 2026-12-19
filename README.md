# wasm-rtos-vm

**A WebAssembly interpreter you can stop at any instruction, move to
another chip and continue.** It runs the full WebAssembly 2.0 standard on
microcontrollers down to an 8-bit Arduino Uno, and it is the engine of
[wasm-rtos](https://github.com/wasm-rtos/wasm-rtos).

## What makes it different

- **The interpreter counts the work itself.** One unit of fuel is one
  WebAssembly instruction of the module. Programs are not rewritten or
  instrumented on a computer first: any `.wasm` from any compiler is
  counted, and the same program uses the same fuel on every device.
- **Every instruction boundary is a safe point.** A call stops when the
  fuel runs out, when a host function asks (`wm_yield`), or when memory it
  touches is still on its way from storage. Everything about the stopped
  program is plain data in the runtime: no host stack, no native state.
- **Portable snapshots.** A stopped program is saved by its position in the
  module, not by host addresses: it continues in another build, on another
  chip, with other pointer sizes (`wm_snapshot_write`, `wm_snapshot_read`).
- **Memory larger than RAM.** With paging listed (`wm_paging`, or a
  pager; without it, about 6 KB less flash on a Cortex-M4 and every memory
  in one block), a software MMU pages programs' memory in
  frames (4 KiB by default) and a pager of the host's moves them to an SD
  card, SPI RAM, FRAM or flash and back, in the background if it can. A
  program sees nothing but time.
- **Code as a cache.** With the fast loop listed (`wm_fast`;
  a host that does not list it carries none of it, about 37 KB of flash on
  a Cortex-M4, and runs every module in place), a function is decoded for
  it at its first call, and the decoded form is dropped again when memory runs short, so
  only the code that runs takes RAM, and a board too small for all of it
  still runs fast. Written once to flash or PSRAM as a code image, the
  decoded code runs from there with no RAM at all (CoreMark 3% slower on
  an ESP32), and RAM holds copies of the hot functions only.
- **Built from parts.** A host lists what it is made of: the fast loop,
  paging, tables of host functions, lists inside lists (a board, a set of
  libraries); what no list names is not linked. Host functions are listed
  by module, name and signature and made once for every module.
- **Small.** On an ATmega328P (Uno): 38.2 KB of flash and 82 B of static
  RAM for the whole standard; less without the parts a program does not
  need. Values live in 32-bit slots, so stacks stay small on 8- and 32-bit
  chips.

How these work inside: [docs/internals.md](docs/internals.md).

## Status

- WebAssembly 2.0 without SIMD: the official test suite (tag `wg-2.0`)
  passes, 27437 checks, also under AddressSanitizer and UBSan. From 3.0:
  extended constant expressions (their official tests) and custom page
  sizes.
- Runs on AVR (Arduino Uno), ARM Cortex-M (STM32F411), ESP32, desktop
  computers and in the browser (Emscripten).
- Modules read and linked by the host (`wm_module_imports`,
  `wm_instance_link_function`...), and snapshots of linked instances: a
  host's own way of making a program out of modules, such as `dylink.0`
  shared libraries ([wasm-rtos-dylink](https://github.com/wasm-rtos/wasm-rtos-dylink)).
- Optional WASI preview 1 without files (`wm_wasi.h`): programs built with
  a WASI C library run; the host says what the clocks, sleeping and output
  are.

## Building

Two folders: `include/` is all a host includes (`wm.h`, and `wm_wasi.h`,
`wm_heap.h` when it uses them); `source/` is the engine itself, built and
never included. Add them to your project; there is nothing to configure or
generate:

```sh
cc -std=c11 -O2 -I include your_main.c source/*.c -lm
```

The engine is C11, and any C11 compiler builds it: builtins and
attributes are used where the compiler has them, and the interpreter's
dispatch by computed goto where it speaks GNU C (a `switch` elsewhere).

On Arduino and ESP-IDF build the engine's files with `-fjump-tables
-ftree-switch-conversion` (their default turns the interpreter's `switch`
into a chain of comparisons; about 20% faster).

### Options

Every option has one default, the same on every processor. Set any of
them with `-D`, or in a file `wm_options.h` on the include path, which the
engine includes when it is there: a board's set is the user's own
([tools/avr/wm_options.h](tools/avr/wm_options.h) is an AVR's, as the size
checks build it).

| Option | Default | Effect |
|---|---|---|
| `WM_HAS_FLOAT` | 1 where `double` has 64 bits | f32 and f64; 0 refuses modules that use them |
| `WM_HAS_I64` | 1 | 64-bit integers |
| `WM_HAS_REF_TYPES` | 1 | reference types and table instructions (`call_indirect` stays) |
| `WM_HAS_VALIDATION` | 1 | check modules as the standard requires; 0 trusts them (smaller, faster to load) |
| `WM_SMALL_PROGRAMS` | 0 | 1: programs below 64 KiB, the side table and a block's counts in 16 bits a field, half the RAM |
| `WM_PREDECODE` | as `WM_COMPUTED_GOTO` | the register loop can be listed (`wm_fast`): 2–3 times faster than in place, costs RAM for decoded code; linked only when listed |
| `WM_COMPUTED_GOTO` | 1 where the compiler speaks GNU C | dispatch by computed goto; 0: a `switch`, smaller |
| `WM_INLINE_OPS` | 1 | numeric functions built into the loop; 0: one copy of each, smaller, and a compact loop where code runs through a small cache |
| `WM_FUSE` | 1 | the loop in place fuses the commonest pairs: faster on microcontrollers, 0 faster where branch prediction makes dispatch cheap |
| `WM_HOT` | empty | an attribute for the interpreter's loop (a section in fast RAM, say) |
| `WM_IMM` | empty | how a short immediate is read: `WM_ALWAYS_INLINE` where calls cost much |
| `WM_ROM`, `WM_ROM8`, `WM_ROM32`, `WM_RD8` | plain | where tables are placed and how they and a module's bytes are read (flash plain loads cannot reach) |
| `WM_STACK_START` | 512 | bytes a runtime's stack starts at (its frames at a 32nd), doubled as calls need up to what it was given; 0: all of it at once, no growing built in |
| `WM_FRAME_SIZE` | 4096 | frame size of paged memory, a power of two from 256 to 65536, when paging is listed (`wm_paging`, linked only then); 0: memory always in one block, no paging built in |
| `WM_MAX_PAGES` | 65536 (65535 with 32-bit pointers) | a memory grows no further than this many 64 KiB pages |
| `WM_TLB_ENTRIES` | 16 | entries of the TLB that caches paged memories' frames, a power of two |
| `WM_HEAP_MAX_LOG2` | 32; 24 with 32-bit `size_t`, 16 with 16-bit | the sizes `wm_heap` handles, up to 2^this bytes |
| `WM_HEAP_ALIGN_LOG2` | 3 | `wm_heap`'s blocks aligned to 2^this bytes (1 or 2 on AVR) |
| `WM_HEAP_SL_LOG2` | 4 | `wm_heap`'s size classes per power of two, as a power of two; fewer, a smaller control |
| `WM_CODE_SLACK` | 64 | 32-bit cells a chunk of the code area keeps unused at its top before they go back |
| `WM_REG_PENDING` | 128 | values a translation keeps pending before it writes them to their slots |

A module that needs a part left out is refused when it loads, with
`-WM_EUNSUPPORTED`.

Flash and static RAM on AVR (ATmega328P, `tools/avr-size.sh` with its set; 1 KB is 1000 bytes):

| Build | Flash | RAM |
|---|---|---|
| WebAssembly 2.0, extended constant expressions | 38.2 KB | 82 B |
| without i64 and reference types | 33.2 KB | 82 B |
| without validation | 34.6 KB | 82 B |
| without validation, i64 and reference types (an Uno's) | 29.9 KB | 82 B |

Errors carry no text unless `wm_error_texts` is listed (decision 37): a
build that lists it has the engine's texts in flash (and, on AVR, in RAM).

## Examples

Hosts and programs on the interpreter alone, each built and run in CI, are
in [wasm-rtos-examples](https://github.com/wasm-rtos/wasm-rtos-examples):
[loading a module and calling it](https://github.com/wasm-rtos/wasm-rtos-examples/tree/main/vm/hello),
[a program calling the host](https://github.com/wasm-rtos/wasm-rtos-examples/tree/main/vm/host-call),
[two programs sharing the processor by fuel](https://github.com/wasm-rtos/wasm-rtos-examples/tree/main/vm/slices),
[a WASI program with `printf`](https://github.com/wasm-rtos/wasm-rtos-examples/tree/main/vm/wasi).

## API reference

What a host calls to run programs, with every type, constant and
structure it needs. `wm.h` and `wm_wasi.h` describe each call in detail,
and also hold what only a kernel or a linker of modules uses (a store's
byte count, swapping a whole program out, many stores' bookkeeping, the
code cache's tuning, reading a module's imports one by one).

### Results and types

```c
/* Every call that can fail returns an int: 0 done, -WM_E... failed (why: wm_last_reason()), */
/* and a call of a program WM_STOP_... when it stopped, to go on with wm_resume (decision 37). */
#define WM_EINVAL        2      /* failures: one set for every brick of wasm-rtos, the programs' WR_E... numbers */
#define WM_ENOMEM        4      /* out of memory or of call stack */
#define WM_EUNSUPPORTED 13      /* not in this build, not listed, or not in this state */
#define WM_EBADPROGRAM  15      /* a module malformed or invalid */
#define WM_EMISMATCH    19      /* a snapshot or code image of another module or build */
#define WM_ETRAPPED     20      /* a program's call trapped */
#define WM_EUNLINKABLE  25      /* a module's imports cannot be linked */
/* ... the rest in wm.h: WM_EFAULT to WM_EIO */

#define WM_STOP_FUEL     1      /* a call stopped: out of fuel */
#define WM_STOP_YIELD    2      /* a host function yielded */
#define WM_STOP_PAGE     3      /* a frame of its memory is on its way; wm_resume once loaded */
#define WM_STOP_MEMORY   4      /* no heap for its code; wm_resume once there may be */

int         wm_fail(int code, uint32_t reason);   /* keeps reason, returns -code: how every brick fails */
uint32_t    wm_last_reason(void);                 /* why the last call failed: WM_REASON_... (wm_reasons.def) */
int         wm_fail_in(WmEngine* engine, int code, uint32_t reason);  /* the same in an engine: a part's callbacks */
WmEngine*   wm_engine_new(void);              /* another engine, empty (WM_STORE_BYTES; decision 67) */
int         wm_engine_free(WmEngine* engine); /* refuses live stores or modules; retry a part's shutdown error */
uint32_t    wm_last_reason_in(const WmEngine* engine);                /* the reason an engine keeps (decision 65) */
const char* wm_reason_text(uint32_t reason);      /* "" unless a table of texts is listed */
typedef struct WmReasonTexts { WmPart part; uint32_t first; uint32_t count; const char* const* texts; } WmReasonTexts;
extern const WmReasonTexts wm_error_texts;        /* the engine's texts: "trap: integer divide by zero" */

#define WM_I32       0x7F       /* value types, as in a module's bytes */
#define WM_I64       0x7E
#define WM_F32       0x7D
#define WM_F64       0x7C
#define WM_FUNCREF   0x70
#define WM_EXTERNREF 0x6F

#define WM_EXTERN_FUNC   0      /* what an import or export is */
#define WM_EXTERN_TABLE  1
#define WM_EXTERN_MEMORY 2
#define WM_EXTERN_GLOBAL 3

typedef struct WmExtern
{
    uint8_t kind;               /* WM_EXTERN_* */
    union
    {
        WmFunc* func;
        WmTable* table;
        WmMemory* memory;
        WmGlobal* global;
    } as;
} WmExtern;

uint32_t wm_type_slots(uint8_t type);   /* 32-bit slots a value takes: 2 for i64 and f64 */
```

### Stores

```c
WmStore* wm_store_new(void* host);         /* what a program makes: instances, memories, tables, globals */
void     wm_store_free(WmStore* store);    /* all of it, in whatever order it was made */
void*    wm_store_host(const WmStore* store);
WmEngine* wm_store_engine(const WmStore* store);   /* its engine; the default one for NULL (decision 66) */
WmStore* wm_store_new_in(WmEngine* engine, void* host);   /* in engine; another than the default needs WM_STORE_BYTES */

/* Asked before a store's memory or table is made or grows: what they would then hold. 0 refuses. */
typedef int (*WmStoreGrowing)(void* host, WmStore* store, uint8_t kind, size_t bytes);
typedef struct WmStoreLimit { WmPart part; WmStoreGrowing growing; } WmStoreLimit;   /* part wm_store_limit */
```

### Modules and instances

```c
/* In store; store NULL: the engine's, shared by any instance. bytes must outlive the module. */
int      wm_module_load(WmModule** out, WmStore* store, const uint8_t* bytes, uint32_t size);
/* Shared in engine: any store of that engine instantiates it, another engine's refuses (decision 66). */
int      wm_module_load_in(WmEngine* engine, WmModule** out, const uint8_t* bytes, uint32_t size);
WmEngine* wm_module_engine(const WmModule* module);   /* its store's, or the one it is shared in */
void     wm_module_free(WmModule* module);
/* The type a function import declares, for a resolver that makes the function: 0 when it is not one. */
int      wm_module_import_type(const WmModule* module, const char* name,
                               const uint8_t** params, uint32_t* param_count,
                               const uint8_t** results, uint32_t* result_count);
/* The same as a host function's signature ("i(iI)"), for a function made to its type: 0 when it has none. */
int      wm_module_import_signature(const WmModule* module, const char* name, char signature[24]);
/* The stack (bytes) and frames calls from an export need, for wm_runtime_new: -WM_ELIMIT when unbounded (recursion). */
int      wm_module_stack_need(const WmModule* module, const char* name, uint32_t length,
                              uint32_t* stack_bytes, uint32_t* frames);
/* A custom section by name (index: the n-th of that name): the count of them. */
uint32_t wm_module_custom_sections(const WmModule* module, const char* name, uint32_t name_length,
                                   uint32_t index, const uint8_t** bytes, uint32_t* size);

/* Finds what an import binds to: set out->kind and out->as; an error fails the instantiation. */
typedef int (*WmResolver)(void* context, const char* module, uint32_t module_length,
                               const char* name, uint32_t name_length, uint8_t kind, WmExtern* out);
int       wm_instance_new(WmInstance** out, WmStore* store, WmModule* module, WmRuntime* runtime,
                          WmResolver resolver, void* context);   /* runtime NULL: start later */
int       wm_instance_start(WmInstance* instance, WmRuntime* runtime);
void      wm_instance_free(WmInstance* instance);
int       wm_instance_export(WmInstance* instance, const char* name, uint32_t length, WmExtern* out);
WmMemory* wm_instance_memory(const WmInstance* instance);
```

### Parts

```c
static const WmHostImport functions[] = { { "led", "v(i)", led }, { "millis", "i()", millis } };
static const WmHostImports env = { &wm_host_imports, "env", functions, WM_COUNT(functions), NULL };
static const WmPart* const parts[] = { &wm_fast, &wm_paging, &env.part };

wm_parts_attach(parts, WM_COUNT(parts));   /* in order, allocators first; an error undoes the call's parts */
wm_instance_new(&inst, store, module, rt, wm_host_imports_resolve, module);
```

```c
/* A part: a constant structure whose first field is its kind; nothing is copied, it stays while attached. */
typedef const struct WmPartKind* WmPart;
typedef struct WmEngine WmEngine;   /* the default one, and those of wm_engine_new */
typedef struct WmPartKind {
    const char* name;
    int (*attach)(WmEngine*, const WmPart*);
    int (*detach)(WmEngine*, const WmPart*);   /* NULL: stays until wm_parts_detach_all */
    uint8_t first;                  /* 1: before the other parts of a call, wherever listed (allocators) */
    uint8_t default_engine;         /* 1: the host's once for every engine (a kernel, a port): another refuses it */
    uint8_t method_count;           /* an interface: its methods, in the order of an object's calls (below) */
    const WmMethod* methods;
} WmPartKind;
typedef struct WmMethod { const char* name; const char* signature; } WmMethod;   /* signature as a host function's */

int            wm_parts_attach(const WmPart* const* parts, uint32_t count);
int            wm_part_attach(const WmPart* part);    /* later: seen by modules instantiated after it */
int            wm_part_detach(const WmPart* part);    /* one attached alone, whose kind can detach */
void           wm_parts_detach_all(void);             /* the last first */
const WmPart*  wm_part_failed(void);                  /* the part whose attach failed; (*part)->name its kind */
/* The same for another engine (wm_engine_new): its own allocators, imports, loop; detached when it is freed. */
int            wm_parts_attach_in(WmEngine* engine, const WmPart* const* parts, uint32_t count);
int            wm_part_attach_in(WmEngine* engine, const WmPart* part);
int            wm_part_detach_in(WmEngine* engine, const WmPart* part);
const WmPart*  wm_part_failed_in(const WmEngine* engine);

extern const WmPart wm_fast, wm_paging;               /* the register loop, paging: kinds alone */
typedef struct WmPartList { WmPart part; const WmPart* const* parts; uint32_t count; } WmPartList;   /* wm_part_list */
typedef struct WmAllocatorPart { WmPart part; WmAllocator allocator; } WmAllocatorPart;  /* wm_allocator, wm_code_allocator */
typedef struct WmHeapPart { WmPart part; void* memory; size_t bytes; } WmHeapPart;       /* wm_heap (wm_heap.h) */

/* Host functions: signature "r(pp)", r and p one of i (i32), I (i64), f (f32), F (f64), v (no result). */
typedef struct WmHostImport  { const char* name; const char* signature; WmHostFunction function; } WmHostImport;
typedef struct WmHostImports { WmPart part; const char* module; const WmHostImport* functions; uint32_t count;
                               WmHostImportFind find; } WmHostImports;   /* wm_host_imports, or _first: asked first */
int      wm_host_import_find(const WmModule* program, const char* module, uint32_t module_length,
                             const char* name, uint32_t name_length, WmFunc** out);
int      wm_host_imports_resolve(void* program, const char* module, uint32_t module_length, const char* name,
                                 uint32_t name_length, uint8_t kind, WmExtern* out);
int      wm_host_function_shared(const char* signature, WmHostFunction function, WmFunc** out);
/* The same in the engine a find callback is handed. */
int      wm_host_function_shared_in(WmEngine* engine, const char* signature, WmHostFunction function, WmFunc** out);
```

### Objects

A part whose kind names methods is an object: native functions, or a
.wasm module's exports, attached the same way and called the same way.
A device's port is one.

```c
/* Arguments in cells (i32, f32 one each; i64, f64 two, low half first). Returns the answer: an i32
   sign-extended, an i64 as it is, a float's bits; a negative one is an error where the kind says so, and a
   call that cannot be made (a trap) answers its negative WM_E code. */
typedef int64_t (*WmMethodCall)(const WmObject* self, uint32_t method, const uint32_t* args);
typedef struct WmObject { WmPart part; const WmMethodCall* calls; } WmObject;   /* one per method, NULL: lacks it */
static inline int64_t wm_object_call(const WmObject* object, uint32_t method, const uint32_t* args);

/* Bytes of the caller's: b (read) or B (read and written) in a signature, the pointer in WM_POINTER_CELLS
   cells, then the length. The method has them only while it runs. An object of the host's: h, or H at its
   last use; its pointer in WM_POINTER_CELLS cells, NULL for none. */
#define WM_POINTER_CELLS ((sizeof(void*) + 3u) / 4u)
static inline void* wm_args_pointer(const uint32_t* args);
static inline void wm_args_set_pointer(uint32_t* args, const void* pointer);

/* A .wasm object: method i is instance's export methods[i].name, of its signature (a buffer as address and
   length, i32 i32; a handle as a number, i32), NULL when not exported. Its calls run to their end on runtime
   (no fuel). Buffers are copied into an area of the module's memory got through its cabi_realloc (i(iiii)),
   a B's back after the call; without it, refused. A host's object is a number from 1, the same until its H,
   kept in a table wm_object_wasm_free frees. It stays where it is made; the instance and runtime stay the
   host's. */
#define WM_OBJECT_METHODS 8u   /* methods a .wasm object binds */
typedef struct WmWasmObject { WmObject object; WmRuntime* runtime; WmMethodCall calls[WM_OBJECT_METHODS];
                              WmFunc* funcs[WM_OBJECT_METHODS]; WmMemory* memory; WmFunc* realloc;
                              uint32_t area, area_bytes; struct WmWasmObject* self; const void** handles; uint32_t handle_count;
                              uint32_t walked; } WmWasmObject;
int wm_object_wasm(WmWasmObject* object, const WmPartKind* kind, WmInstance* instance, WmRuntime* runtime);
void wm_object_wasm_free(WmWasmObject* object);
```

### Host functions, globals, tables

```c
/* Arguments in slots[0..], results written there; memory is the calling instance's (NULL without one). */
typedef int (*WmHostFunction)(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory);
WmFunc*  wm_host_function_new(const uint8_t* params, uint32_t param_count,
                              const uint8_t* results, uint32_t result_count,
                              WmHostFunction function, void* user);   /* NULL: no memory, or over 32767 values */
void     wm_host_function_free(WmFunc* func);
void     wm_func_type(const WmFunc* func, const uint8_t** params, uint32_t* param_count,
                      const uint8_t** results, uint32_t* result_count);

WmGlobal* wm_global_new(WmStore* store, uint8_t type, uint8_t mutable_, uint64_t value);
void      wm_global_free(WmGlobal* global);
uint8_t   wm_global_type(const WmGlobal* global);
uint64_t  wm_global_get(const WmGlobal* global);
void      wm_global_set(WmGlobal* global, uint64_t value);

WmTable* wm_table_new(WmStore* store, uint8_t type, uint32_t size, uint32_t max);
void     wm_table_free(WmTable* table);
uint32_t wm_table_grow(WmTable* table, uint32_t delta);   /* the old size, or 0xFFFFFFFF */
uint32_t wm_table_size(const WmTable* table);
WmFunc*  wm_table_get(const WmTable* table, uint32_t index);
int      wm_table_set(WmTable* table, uint32_t index, WmFunc* func);
```

### Calls, fuel and stops

```c
/* stack_bytes and max_frames are what it may grow to: it starts at WM_STACK_START and grows as calls need */
WmRuntime* wm_runtime_new(WmStore* store, uint32_t stack_bytes, uint32_t max_frames);
void       wm_runtime_free(WmRuntime* runtime);
uint8_t*   wm_runtime_stack(const WmRuntime* runtime, uint32_t* bytes);   /* the stack now; it moves when it grows */
uint32_t   wm_runtime_stack_peak(const WmRuntime* runtime);               /* the most bytes of it calls have written */

int      wm_call(WmRuntime* runtime, WmFunc* func, const uint32_t* args, uint32_t* results);
int      wm_resume(WmRuntime* runtime, uint32_t* results);   /* go on after a stop */
int      wm_is_suspended(const WmRuntime* runtime);

void     wm_set_fuel(WmRuntime* runtime, uint32_t fuel);     /* instructions until the call stops */
void     wm_disable_fuel(WmRuntime* runtime);
uint32_t wm_get_fuel(const WmRuntime* runtime);
int      wm_is_fuel_enabled(const WmRuntime* runtime);

int      wm_yield(WmRuntime* runtime);                       /* from a host function: stop after it */
int      wm_trap(WmRuntime* runtime, int trap);               /* from a host function: trap after it (a failure, wm_fail) */


uint32_t    wm_trace(const WmRuntime* runtime, WmTraceFrame* out, uint32_t max);   /* after a trap: module, index */
const char* wm_func_name(const WmModule* module, uint32_t index, uint32_t* length);
uint32_t    wm_frames(const WmRuntime* runtime, WmTraceFrame* out, uint32_t max); /* a suspended call: module, index */
typedef struct WmProfile { WmPart part; void* context; uint32_t (*now)(void* context); } WmProfile;   /* wm_profile */
int         wm_host_function_counts(const WmFunc* func, uint32_t* calls, uint64_t* time);
```

### Snapshots

```c
typedef int (*WmSnapshotWrite)(void* context, const void* data, uint32_t size);
typedef int (*WmSnapshotRead)(void* context, void* data, uint32_t size);
/* A stopped program, saved by its place in the module: it goes on in another build, on another chip. */
int      wm_snapshot_write(const WmRuntime* runtime, const WmInstance* instance,
                           WmSnapshotWrite write, void* context);
int      wm_snapshot_read(WmRuntime* runtime, WmInstance* instance, WmSnapshotRead read, void* context);
extern const char wm_snapshot_invalid[];   /* not a snapshot of this module */
```

### Memory

```c
WmMemory* wm_memory_new(WmStore* store, uint32_t pages, uint32_t max_pages, uint8_t page_log2);   /* 16: 64 KiB pages */
void      wm_memory_free(WmMemory* memory);
uint32_t  wm_memory_grow(WmMemory* memory, uint32_t delta);         /* the old size, or 0xFFFFFFFF */
uint8_t*  wm_memory_data(const WmMemory* memory, uint32_t* size);   /* NULL when paged */
int       wm_memory_read(WmMemory* memory, uint32_t address, void* out, uint32_t length);
int       wm_memory_write(WmMemory* memory, uint32_t address, const void* data, uint32_t length);
int       wm_memory_pointer(WmMemory* memory, uint32_t address, uint32_t length, uint8_t** out);
int       wm_memory_pin(WmMemory* memory, uint32_t address, uint32_t length, int delta);  /* kept in RAM, for DMA */
```

### Memory larger than RAM

```c
/* The host's storage for frames (SD card, SPI RAM, flash). Set before memories are made. */
typedef struct WmPager
{
    WmPart part;   /* wm_pager */
    void* context;
    int (*reserve)(void* context, int32_t frames);       /* room for that many more in storage: nonzero yes */
    int (*room)(void* context, int again);               /* a frame comes into RAM: take one out first */
    /* a frame is named by its memory and index; where its copy goes is the pager's */
    int (*write)(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame);   /* in place of its copy */
    int (*read)(void* context, WmMemory* memory, uint32_t index, uint8_t* frame);
    void     (*drop)(void* context, WmMemory* memory, uint32_t index);                    /* its copy is not needed */
    /* optional, for storage that works in the background (DMA): */
    int (*read_start)(void* context, WmMemory* memory, uint32_t index, uint8_t* frame);
    int (*finish)(void* context, WmMemory* memory, uint32_t index);
    int (*write_start)(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame);
    /* optional: whether a memory may stay in one block (more frames in RAM at once) */
    int (*block)(void* context, uint32_t frames);
} WmPager;

/* Frames from one region set aside (not listed: from the heap), listed with the pager: they never cut up
 * the heap, and a memory in one block is its frames in a row there. */
typedef struct WmFramePool { WmPart part; uint8_t* memory; uint32_t frames; } WmFramePool;   /* wm_frame_pool */
uint32_t wm_frame_size(void);                                  /* bytes of a frame, 4096 unless built otherwise */
int      wm_pager_hand(WmMemory** memory, uint32_t* index);   /* the next frame to take out (CLOCK) */
int      wm_memory_frame_take(WmMemory* memory, uint32_t index);
void     wm_memory_frame_loaded(WmMemory* memory, uint32_t index, int      result);   /* a read_start ended */
void     wm_memory_frame_stored(WmMemory* memory, uint32_t index, int      result);   /* a write_start ended */
/* A frame for the host (a program's state on its way to storage), made as programs' are: the pager makes room. */
uint8_t* wm_frame_get(void);
void     wm_frame_put(uint8_t* frame);
```

### Allocation and code in flash

```c
typedef void* (*WmAllocator)(void* ptr, size_t size);   /* realloc; size 0 frees */
/* WmAllocatorPart, anywhere in a list, before anything is allocated: every allocation of the engine from the host's heap (wm_code_allocator: code);
 * WmHeapPart: the engine's own heap in memory the host gives, both allocators (wm_heap.h) */
void   wm_code_cache_limit(size_t bytes);               /* RAM for decoded code; 0: as much as memory allows */

/* Code images: a module's decoded code written once to storage the processor reads (flash, PSRAM), then run from there. */
int      wm_code_image_write(WmModule* module, WmSnapshotWrite write, void* context);
int      wm_code_image_map(WmModule* module, const void* image, uint32_t size);   /* 4-byte aligned */
extern const char wm_code_image_invalid[];   /* another module or build, or damaged: write a new one */
/* Whoever keeps images is told of every module loaded (map or note it) and freed (forget it); not listed: none.
   An object of kind wm_code_images: loaded(module, bytes) v(hb), freed(module) v(H), both needed. The bytes
   live as long as the module. */
enum { WM_CODE_LOADED, WM_CODE_FREED };
```

### WASI without files (`wm_wasi.h`)

```c
typedef struct WmWasiHost
{
    void* context;
    uint64_t (*now_ns)(void* context, uint32_t clock);       /* 0 realtime, 1 monotonic, 2 and 3 CPU time */
    uint64_t resolution_ns;                                  /* 0: 1 ms */
    void     (*sleep_ms)(void* context, WmRuntime* runtime, uint32_t ms);   /* may stop the call (wm_yield) */
    void     (*yield)(void* context, WmRuntime* runtime);                   /* may be NULL */
    uint32_t (*write)(void* context, WmRuntime* runtime, uint32_t fd, const void* data, uint32_t length);
    uint32_t (*args)(void* context, WmRuntime* runtime, const char* const** out_argv);   /* argv[0] its name */
    void     (*random)(void* context, void* out, uint32_t length);   /* NULL: not for secrets */
    int (*exit)(void* context, WmRuntime* runtime, uint32_t code);   /* proc_exit: the trap that ends it */
} WmWasiHost;

/* In the resolver: the WASI call an import names (*out NULL when it is not one). */
int      wm_wasi_resolve(const WmWasiHost* host, const char* module, uint32_t module_length,
                         const char* name, uint32_t name_length, WmFunc** out);
/* A WASI call nothing answered: a function that returns ENOSYS, so the program still loads. */
int      wm_wasi_resolve_absent(const WmModule* program, const char* module, uint32_t module_length,
                                const char* name, WmFunc** out);
void     wm_wasi_free(void);   /* the functions both made, given back */
/* The same in a given engine: a find callback's, with WM_STORE_BYTES. */
int      wm_wasi_resolve_in(WmEngine* engine, const WmWasiHost* host, const char* module, uint32_t module_length,
                            const char* name, uint32_t name_length, WmFunc** out);
void     wm_wasi_free_in(WmEngine* engine);
```

Clocks, `poll_oneoff` on clocks, `sched_yield`, the standard streams,
arguments, environment (none), random bytes and `proc_exit`, in both
`wasi_snapshot_preview1` and `wasi_unstable`. A host with files answers the
file calls first.

`docs/api-1.0.txt` lists every public name at 1.0; `tools/check-api.py`
checks that they are only added.

## Tests

[docs/testing.md](docs/testing.md): the spec suite, fuel, snapshots
between builds, swapping, the code cache and the wasm-rtos kernel's tests,
all run by `tools/check.sh`.

## License

Public domain (see `LICENSE`).
