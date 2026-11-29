# wasm-rtos-vm

**A WebAssembly interpreter you can stop at any instruction, move to
another chip and continue.** It runs the full WebAssembly 2.0 standard on
microcontrollers down to an 8-bit Arduino Uno, and it is the engine of
[wasm-rtos](https://github.com/wasm-rtos/wasm-rtos).

```c
wm_set_fuel(rt, 10000);                 /* run 10000 instructions */
WmResult r = wm_call(rt, main_func, NULL, NULL);
while (r == wm_fuel_exhausted)          /* stopped between two instructions */
{
    save_or_run_something_else();       /* the state is plain data: snapshot it, swap it out */
    wm_set_fuel(rt, 10000);
    r = wm_resume(rt, NULL);
}
```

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
- **Memory larger than RAM.** A software MMU pages programs' memory in
  frames (4 KiB by default) and a pager of the host's moves them to an SD
  card, SPI RAM, FRAM or flash and back, in the background if it can. A
  program sees nothing but time.
- **Code as a cache.** A function is decoded for the fast loop at its first
  call, and the decoded form is dropped again when memory runs short, so
  only the code that runs takes RAM, and a board too small for all of it
  still runs fast. Written once to flash or PSRAM as a code image, the
  decoded code runs from there with no RAM at all (CoreMark 3% slower on
  an ESP32), and RAM holds copies of the hot functions only.
- **Small.** On an ATmega328P (Uno): 34.9 KB of flash and 184 B of static
  RAM for the whole standard; less without the parts a program does not
  need. Values live in 32-bit slots, so stacks stay small on 8- and 32-bit
  chips.

How these work inside: [docs/internals.md](docs/internals.md).

## Status

- WebAssembly 2.0 without SIMD: the official test suite (tag `wg-2.0`)
  passes, 27437 checks, also under AddressSanitizer and UBSan.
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

Add the files of `source/` to your project; there is nothing to configure
or generate:

```sh
cc -std=gnu99 -O2 your_main.c source/*.c -lm
```

On Arduino and ESP-IDF build the engine's files with `-fjump-tables
-ftree-switch-conversion` (their default turns the interpreter's `switch`
into a chain of comparisons; about 20% faster).

### Options

Defaults are chosen per processor; set any of them with `-D`.

| Option | Default | Effect |
|---|---|---|
| `WM_TINY` | off | the smallest engine for chips like an Uno's: `WM_HAS_VALIDATION`, `WM_HAS_I64` and `WM_HAS_REF_TYPES` 0 unless given |
| `WM_HAS_FLOAT` | 1 where `double` has 64 bits (not AVR) | f32 and f64; 0 refuses modules that use them |
| `WM_HAS_I64` | 1 | 64-bit integers |
| `WM_HAS_REF_TYPES` | 1 | reference types and table instructions (`call_indirect` stays) |
| `WM_HAS_VALIDATION` | 1 | check modules as the standard requires; 0 trusts them (smaller, faster to load) |
| `WM_HAS_TRACE` | 1 (0 on AVR) | after a trap, the functions it was in, with names (`wm_trace`) |
| `WM_HAS_ALLOCATOR` | 1 (0 on AVR) | allocations through `wm_set_allocator` |
| `WM_PREDECODE` | 1 where labels can be values (not AVR) | the register loop: 2–3 times faster than in place, costs RAM for decoded code |
| `WM_FRAME_SIZE` | 4096 (0 on AVR) | frame size of paged memory, a power of two from 256 to 65536; 0: memory always in one block, no paging built in |
| `WM_TERSE_ERRORS` | 0 (1 on AVR) | errors keep only their kind (`"trap:"`), saving RAM for strings |
| `WM_IRAM` | off | ESP32: the interpreter loop in IRAM (see [docs/internals.md](docs/internals.md#esp32)) |
| `WM_MAX_PAGES` | 65536 (65535 with 32-bit pointers) | a memory grows no further than this many 64 KiB pages |

A module that needs a part left out is refused when it loads, with an
`unsupported:` error.

Flash and static RAM on AVR (ATmega328P, `tools/avr-size.sh`):

| Build | Flash | RAM |
|---|---|---|
| WebAssembly 2.0 | 34.8 KB | 184 B |
| without i64 and reference types | 31.3 KB | 184 B |
| without validation | 31.2 KB | 184 B |
| `WM_TINY`: without validation, i64 and reference types | 27.7 KB | 184 B |

## Example

A host function, an exported function called in slices of fuel:

```c
#include <stdio.h>
#include <string.h>
#include "wm.h"

static WmResult print(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    printf("%u\n", slots[0]);             /* arguments in slots[0..] */
    return NULL;                          /* NULL: no trap */
}

static WmFunc* g_print;

static WmResult resolve(void* context, const char* module, uint32_t module_length, const char* name,
                        uint32_t name_length, uint8_t kind, WmExtern* out)
{
    if (kind == WM_EXTERN_FUNC && name_length == 5 && !memcmp(name, "print", 5))
        out->as.func = g_print;
    out->kind = kind;
    return NULL;
}

int run(const uint8_t* bytes, uint32_t size)
{
    static const uint8_t i32[] = {WM_I32};
    WmModule* module;
    WmInstance* instance;
    WmExtern count;
    WmResult r;
    uint32_t n = 5;

    g_print = wm_host_function_new(i32, 1, NULL, 0, print, NULL);
    WmStore* store = wm_store_new(NULL);                    /* what the program makes is the store's */
    WmRuntime* rt = wm_runtime_new(store, 8 * 1024, 64);    /* 8 KiB value stack, 64 calls deep */
    if ((r = wm_module_load(&module, store, bytes, size)) ||
        (r = wm_instance_new(&instance, store, module, rt, resolve, NULL)) ||
        (r = wm_instance_export(instance, "count", 5, &count)))
        return printf("%s\n", r), 1;

    wm_set_fuel(rt, 10);
    r = wm_call(rt, count.as.func, &n, NULL);
    while (r == wm_fuel_exhausted)
    {
        wm_set_fuel(rt, 10);
        r = wm_resume(rt, NULL);
    }
    return r != NULL;
}
```

More examples, each built and run in CI: hosts calling programs, host
functions, two programs sharing the processor by fuel, a WASI program with
`printf`, in
[wasm-rtos-examples](https://github.com/wasm-rtos/wasm-rtos-examples).

## The calls a host uses

`wm.h` describes every call; these are the ones a host needs:

| | |
|---|---|
| `wm_store_new`, `wm_store_free` | what a program makes (instances, memory, tables), freed in one call |
| `wm_module_load`, `wm_module_free` | a module from its bytes, which stay where they are (flash, a file in memory) |
| `wm_instance_new`, `wm_instance_export`, `wm_instance_free` | an instance; its imports from the host's resolver |
| `wm_host_function_new` | a C function a program imports |
| `wm_runtime_new` | the stack a program runs on |
| `wm_call`, `wm_resume` | call an export; go on after a stop |
| `wm_set_fuel` | how many instructions it may run before it stops (`wm_fuel_exhausted`) |
| `wm_yield` | from a host function: stop the program here, to go on later |
| `wm_snapshot_write`, `wm_snapshot_read` | save a stopped program, continue it elsewhere |
| `wm_memory_read`, `wm_memory_write` | a program's memory, for host functions |
| `wm_set_pager` | memory larger than RAM: frames to the host's storage and back |
| `wm_wasi_*` (`wm_wasi.h`) | WASI programs: the host says what clocks, sleep and output are |

Errors are static strings that start with their kind: `"malformed:"`,
`"invalid:"`, `"unlinkable:"`, `"trap:"`, `"exhaustion:"` or
`"unsupported:"`; `NULL` is success. Hosts that link modules themselves
(as [wasm-rtos-dylink](https://github.com/wasm-rtos/wasm-rtos-dylink)
does) find those calls in `wm.h` too.

## Tests

[docs/testing.md](docs/testing.md): the spec suite, fuel, snapshots
between builds, swapping, the code cache and the wasm-rtos kernel's tests,
all run by `tools/check.sh`.

## License

Public domain (see `LICENSE`).
