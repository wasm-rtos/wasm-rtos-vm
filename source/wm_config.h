/*
 * How this build of the engine is made: which parts it has, speed against
 * size, the attributes its code is built with, how errors read. Each setting
 * has one default here, the same on every platform; a build changes one
 * with -D or in its own wm_options.h, read first when the include path has
 * one (the README lists them). The engine's files include it through
 * wm_internal.h; nothing here is the host's (that is wm.h).
 */
#ifndef WM_CONFIG_H
#define WM_CONFIG_H

#include "../include/wm.h"

#include <stddef.h>
#include <stdint.h>

/* ---- Sizes of memories ------------------------------------------------------------------------------------------- */

/* An implementation limit: memories bigger than this grow no further (memory.grow returns -1). */
/*
 * Sizes of memories: 64-bit where pointers are, otherwise 32-bit, which
 * caps a memory one page short of 4 GiB.
 */
/* WM_SMALL_SIZES 1 forces the 32-bit form, to test it on a 64-bit computer. */
#ifndef WM_SMALL_SIZES
#define WM_SMALL_SIZES 0
#endif
#if UINTPTR_MAX > 0xFFFFFFFFu && !WM_SMALL_SIZES
typedef uint64_t wm_size;
#define WM_PAGE_LIMIT 65536u
#else
typedef uint32_t wm_size;
#define WM_PAGE_LIMIT 65535u
#endif
#ifndef WM_MAX_PAGES
#define WM_MAX_PAGES WM_PAGE_LIMIT
#endif
/*
 * WM_SMALL_PROGRAMS 1: programs below 64 KiB, whose counts
 * then take 16 bits, half the RAM (a chip with 2 KiB of it).
 */
#ifndef WM_SMALL_PROGRAMS
#define WM_SMALL_PROGRAMS 0
#endif

/* ---- What the engine has: optional parts, checks, traces, the allocator ------------------------------------------ */

#ifdef WM_TINY
#error "WM_TINY is gone: set WM_HAS_VALIDATION, WM_HAS_I64 and WM_HAS_REF_TYPES to 0 (tools/avr/wm_options.h is an AVR set)"
#endif
#ifdef WM_PROGRAM_IN_FLASH
#error "WM_PROGRAM_IN_FLASH is gone: define WM_RD8(p) as your chip reads its flash (pgm_read_byte(p) on an AVR)"
#endif
#ifdef WM_IRAM
#error "WM_IRAM is gone: define WM_HOT as the attribute that puts the loop in fast RAM (IRAM_ATTR on an ESP32)"
#endif

/*
 * Floating point: 1 computes f32 and f64 with the compiler's float and
 * double, which must be IEEE 754 binary32 and binary64. 0 rejects modules
 * that use them. The default is 1 where double has 64 bits.
 */
#ifndef WM_HAS_FLOAT
#if defined(__SIZEOF_DOUBLE__) && __SIZEOF_DOUBLE__ != 8
#define WM_HAS_FLOAT 0
#else
#define WM_HAS_FLOAT 1
#endif
#endif

/*
 * Validation (WM_HAS_VALIDATION, on by default): loading checks the whole
 * module as the standard requires. Without it the same pass still makes
 * the tape, but the program is trusted: type, alignment and other
 * validity checks are left out, and an invalid program can misbehave.
 * Checks that keep the engine's own arrays in bounds stay.
 */
#ifndef WM_HAS_VALIDATION
#define WM_HAS_VALIDATION 1
#endif

/* Values a constant expression may hold at once (extended constant expressions); a deeper one is refused. */
#ifndef WM_CONST_DEPTH
#define WM_CONST_DEPTH 8u
#endif

/*
 * What must hold (WM_ASSERT): checked in the test builds (WM_CHECKS=1) and
 * known to the static analyzer; nothing in the others, so it costs a chip
 * neither time nor flash.
 */
#ifndef WM_CHECKS
#define WM_CHECKS 0
#endif
#if WM_CHECKS || defined(__clang_analyzer__)
#include <assert.h>
#define WM_ASSERT(x) assert(x)
#else
#define WM_ASSERT(x) ((void)0)
#endif

/*
 * Optional parts, on unless turned off: i64 values (WM_HAS_I64) and reference
 * types with the table instructions (WM_HAS_REF_TYPES; call_indirect stays).
 * Modules that need a part left out are refused when they load.
 */
#ifndef WM_HAS_I64
#define WM_HAS_I64 1
#endif
#ifndef WM_HAS_REF_TYPES
#define WM_HAS_REF_TYPES 1
#endif
/*
 * WM_STORE_BYTES (wm.h): a store counts every byte allocated for its
 * objects (decision 25), for a host that reports them: each allocation then
 * carries the store it is charged to and its size, in a header before it,
 * so freeing it, or growing it, charges the same store whatever is being
 * done when.
 */

/* ---- The compiler: asked what it can do, never named ------------------------------------------------------------- */

/*
 * The engine is standard C. What a compiler adds (a builtin, an attribute)
 * is used where the compiler says it has it, and each use has a plain C
 * fallback, so any C compiler builds the engine. GNU C from before
 * __has_builtin (gcc 9 and older) has every builtin used here. A build may
 * set these itself, as one that tries the fallbacks does.
 */
#ifndef WM_HAS_BUILTIN
#if defined(__has_builtin)
#define WM_HAS_BUILTIN(name) __has_builtin(name)
#elif defined(__GNUC__)
#define WM_HAS_BUILTIN(name) 1
#else
#define WM_HAS_BUILTIN(name) 0
#endif
#endif
#ifndef WM_HAS_ATTRIBUTE
#if defined(__has_attribute)
#define WM_HAS_ATTRIBUTE(name) __has_attribute(name)
#else
#define WM_HAS_ATTRIBUTE(name) 0
#endif
#endif

/* A test that almost always holds, or rarely: the code of the rare case is kept out of the way. */
#if WM_HAS_BUILTIN(__builtin_expect)
#define WM_LIKELY(x) __builtin_expect((x), 1)
#define WM_UNLIKELY(x) __builtin_expect((x), 0)
#else
#define WM_LIKELY(x) (x)
#define WM_UNLIKELY(x) (x)
#endif
#if WM_HAS_ATTRIBUTE(noinline)
#define WM_NOINLINE __attribute__((noinline))
#else
#define WM_NOINLINE
#endif
/* A slow path the compiler keeps out of the loop's way: their registers stay theirs. */
#if WM_HAS_ATTRIBUTE(noinline) && WM_HAS_ATTRIBUTE(cold)
#define WM_COLD __attribute__((noinline, cold))
#else
#define WM_COLD WM_NOINLINE
#endif
#if WM_HAS_ATTRIBUTE(always_inline)
#define WM_ALWAYS_INLINE inline __attribute__((always_inline))
#else
#define WM_ALWAYS_INLINE inline
#endif
/*
 * Snapshots (wm_snapshot_write and its kin) and the bound on a program's stack (wm_module_stack_need): the loops carry what these ask
 * them, linked with a loop even where a host calls neither. 0 leaves it out, and the calls answer WM_REASON_NO_SNAPSHOTS.
 */
#ifndef WM_HAS_SNAPSHOTS
#define WM_HAS_SNAPSHOTS 1
#endif

/* ---- Speed against size, and the attributes the code is built with ----------------------------------------------- */

/*
 * Speed against size. WM_UNROLL 0 is for the smallest build: no computed
 * goto, and in place immediates and memory are read a byte at a time.
 */
#ifndef WM_UNROLL
#define WM_UNROLL 1
#endif
/* The interpreter's loop: an attribute that puts it where code runs fastest (empty: where the linker puts it). */
#ifndef WM_HOT
#define WM_HOT
#endif
/*
 * Computed goto for the interpreter's dispatch, where labels can be values:
 * a part of GNU C no test can ask for, so the dialect is (a switch
 * elsewhere). 0 makes the loop a switch, smaller where code size counts
 * more than dispatch (an Uno's AVR).
 */
#ifndef WM_COMPUTED_GOTO
#if defined(__GNUC__)
#define WM_COMPUTED_GOTO WM_UNROLL
#else
#define WM_COMPUTED_GOTO 0
#endif
#endif
/*
 * WM_COPY(TO, FROM, N): memcpy of a few bytes, N a number, that is not a call where the compiler can say so: some boards' flags keep
 * memcpy a call (-fno-builtin-memcpy), which costs more than the rest of an instruction.
 */
#if WM_HAS_BUILTIN(__builtin_memcpy)
#define WM_COPY(TO, FROM, N) ((void)__builtin_memcpy(TO, FROM, N))
#else
#define WM_COPY(TO, FROM, N) ((void)memcpy(TO, FROM, N))
#endif
/* ---- Reading what plain loads cannot reach ----------------------------------------------------------------------- */

/*
 * Read-only tables: WM_ROM places one (empty: with the other constants),
 * WM_ROM8 and WM_ROM32 read from it. A chip whose flash plain loads cannot
 * read (an AVR) places them in flash and reads them its own way.
 */
#ifndef WM_ROM
#define WM_ROM
#endif
#ifndef WM_ROM8
#define WM_ROM8(p) (*(p))
#endif
#ifndef WM_ROM32
#define WM_ROM32(p) (*(p))
#endif
/*
 * Every read of a module's bytes, so a program can stay where plain loads
 * cannot reach (an AVR's flash); names handed to resolvers are there too.
 */
#ifndef WM_RD8
#define WM_RD8(p) (*(const uint8_t*)(p))
#endif

/* ---- The engine's own heap (wm_heap.c, decision 20) -------------------------------------------------------------- */

#ifndef WM_HEAP_MAX_LOG2
/* 4 GiB, 16 MiB on 32-bit chips, 32 KiB where size_t has 16 bits (AVR). */
#define WM_HEAP_MAX_LOG2 (sizeof(size_t) > 4 ? 32 : sizeof(size_t) > 2 ? 24 : 16)
#endif

/* Blocks aligned to 2^WM_HEAP_ALIGN_LOG2 bytes: 8 for doubles and i64; 1 or 2 on AVR, which aligns nothing. */
#ifndef WM_HEAP_ALIGN_LOG2
#define WM_HEAP_ALIGN_LOG2 3
#endif
/* 2^WM_HEAP_SL_LOG2 classes per power of two: 16, or fewer for a smaller control on small chips. */
#ifndef WM_HEAP_SL_LOG2
#define WM_HEAP_SL_LOG2 4
#endif

/* ---- References -------------------------------------------------------------------------------------------------- */

/* Slots of a reference: as wide as a pointer. */
#ifndef WM_REF_SLOTS
#define WM_REF_SLOTS ((uint32_t)((sizeof(uintptr_t) + 3u) / 4u))
#endif

/* ---- Paged memory and runtimes' stacks --------------------------------------------------------------------------- */

/*
 * Paged memory: a memory the heap has no block for is paged instead, in
 * frames of WM_FRAME_SIZE bytes, a power of two from 256 to 65536 (4096 by
 * default); with a pager every memory is, and frames go to storage and
 * back. WM_FRAME_SIZE 0 (a chip with little RAM) leaves a memory always in one
 * block, one frame as large as the memory: no paging is built in at all
 * (WM_HAS_MMU follows from it). WM_MEMORY_ALWAYS_PAGED pages every memory,
 * for tests.
 */
#ifdef WM_HAS_MMU
#error "WM_HAS_MMU is set by WM_FRAME_SIZE now: 0 for memory in one block, or the frame size in bytes"
#endif
#ifndef WM_FRAME_SIZE
#define WM_FRAME_SIZE 4096
#endif
/*
 * A runtime's stack starts at this many bytes, doubled when a call needs
 * more, up to what wm_runtime_new was given (decision 27). 0: all of it
 * from the start.
 */
#ifndef WM_STACK_START
#define WM_STACK_START 512u
#endif
/* What every runtime's stack is filled with where nothing was written yet: its peak is the highest byte that is not. */
#define WM_STACK_FILL 0xA5u
#define WM_STACK_GROWS (WM_STACK_START != 0u)
/*
 * How many calls may be in progress on a runtime at once: the host's, and
 * those its functions make back into the program, one inside of another. Each
 * runs the loop once more on C's stack, some 350 bytes on a Cortex-M4; one
 * too many is an exhausted call stack to the program. At most 255.
 */
#ifndef WM_NESTED_CALLS
#define WM_NESTED_CALLS 255
#endif
#if WM_NESTED_CALLS < 1 || WM_NESTED_CALLS > 255
#error "WM_NESTED_CALLS is 1 to 255"
#endif
#if WM_FRAME_SIZE == 0
#define WM_HAS_MMU 0
#else
#define WM_HAS_MMU 1
#if WM_FRAME_SIZE == 256
#define WM_FRAME_LOG2 8u
#elif WM_FRAME_SIZE == 512
#define WM_FRAME_LOG2 9u
#elif WM_FRAME_SIZE == 1024
#define WM_FRAME_LOG2 10u
#elif WM_FRAME_SIZE == 2048
#define WM_FRAME_LOG2 11u
#elif WM_FRAME_SIZE == 4096
#define WM_FRAME_LOG2 12u
#elif WM_FRAME_SIZE == 8192
#define WM_FRAME_LOG2 13u
#elif WM_FRAME_SIZE == 16384
#define WM_FRAME_LOG2 14u
#elif WM_FRAME_SIZE == 32768
#define WM_FRAME_LOG2 15u
#elif WM_FRAME_SIZE == 65536
#define WM_FRAME_LOG2 16u
#else
#error "WM_FRAME_SIZE is 0 or a power of two from 256 to 65536"
#endif
#endif
/* Entries of the TLB that caches paged memories' frames (wm_paging.c), a power of two. */
#ifndef WM_TLB_ENTRIES
#define WM_TLB_ENTRIES 16u
#endif
#ifndef WM_MEMORY_ALWAYS_PAGED
#define WM_MEMORY_ALWAYS_PAGED 0
#endif

/* Values of two slots, 64 bits: i64 and f64, and references where a pointer is as wide. */
#if WM_HAS_I64 || WM_HAS_FLOAT || (WM_HAS_REF_TYPES && UINTPTR_MAX > 0xFFFFFFFFu)
#define WM_TWO_SLOTS 1
#else
#define WM_TWO_SLOTS 0
#endif

/* ---- What another core or an interrupt writes --------------------------------------------------------------------- */

/*
 * WM_SHARED(T): a T that an interrupt or another core writes while the loop reads it; WM_SEEN(X) reads it at the cost of a plain read;
 * WM_ORDER(): what was written before it is seen before what is read after it. C11's atomics where pointers need no lock for them; else
 * volatile, good for interrupts of the same core.
 */
#if !defined(__STDC_NO_ATOMICS__) && __STDC_VERSION__ >= 201112L
#include <stdatomic.h>
#endif
#if defined(ATOMIC_POINTER_LOCK_FREE) && ATOMIC_POINTER_LOCK_FREE == 2 && ATOMIC_CHAR_LOCK_FREE == 2
#define WM_SHARED(T) _Atomic(T)
#define WM_SEEN(X) atomic_load_explicit(&(X), memory_order_relaxed)
#define WM_SAY(X, V) atomic_store_explicit(&(X), (V), memory_order_relaxed)
#define WM_ORDER() atomic_thread_fence(memory_order_seq_cst)
#else
#define WM_SHARED(T) T volatile
#define WM_SEEN(X) (X)
#define WM_SAY(X, V) ((void)((X) = (V)))
#define WM_ORDER() ((void)0)
#endif

/* ---- Settings that must agree ------------------------------------------------------------------------------------ */

#if WM_COMPUTED_GOTO && !WM_UNROLL
#error "WM_UNROLL 0 is a build without computed goto: set WM_COMPUTED_GOTO 0, or WM_UNROLL 1"
#endif

#endif
