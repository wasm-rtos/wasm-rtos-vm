/*
 * How this build of the engine is made: which parts it has, speed against
 * size, the attributes its code is built with, how errors read. Each setting
 * has its default here, chosen by the platform; a build changes one with -D
 * (the README lists them). The engine's files include it through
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
/* WM_SMALL_SIZES forces the 32-bit form, to test it on a 64-bit computer. */
#if UINTPTR_MAX > 0xFFFFFFFFu && !defined(WM_SMALL_SIZES)
typedef uint64_t wm_size;
#define WM_PAGE_LIMIT 65536u
#else
typedef uint32_t wm_size;
#define WM_PAGE_LIMIT 65535u
#endif
#ifndef WM_MAX_PAGES
#define WM_MAX_PAGES WM_PAGE_LIMIT
#endif

/* ---- What the engine has: optional parts, checks, traces, the allocator ------------------------------------------ */

/*
 * WM_TINY: the smallest engine that runs most programs, for chips like an
 * Uno's (32 KiB of flash): modules checked before they reach the chip (no
 * validation), no 64-bit integers, no references. 28 KiB on an ATmega328P
 * against 35 KiB. Each setting it implies can still be given.
 */
#ifdef WM_TINY
#ifndef WM_HAS_VALIDATION
#define WM_HAS_VALIDATION 0
#endif
#ifndef WM_HAS_I64
#define WM_HAS_I64 0
#endif
#ifndef WM_HAS_REF_TYPES
#define WM_HAS_REF_TYPES 0
#endif
#endif

/*
 * Floating point: 1 computes f32 and f64 with the compiler's float and
 * double, which must be IEEE 754 binary32 and binary64. 0 rejects modules
 * that use them. The default is 1 where double has 64 bits (not on AVR).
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
 * module as the standard requires. Without it the same pass still builds
 * the side table, but the program is trusted: type, alignment and other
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
 * Traces (WM_HAS_TRACE, off on AVR): after a trap the runtime tells the
 * functions it was in, and functions have the names of the module's name
 * section. It costs no time: the trap's own exit notes where it was.
 */
#ifndef WM_HAS_TRACE
#ifdef __AVR__
#define WM_HAS_TRACE 0
#else
#define WM_HAS_TRACE 1
#endif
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
 * Allocation through the host's allocator (WM_HAS_ALLOCATOR, off on AVR,
 * where wm_set_allocator does nothing): otherwise the C library's.
 */
#ifndef WM_HAS_ALLOCATOR
#ifdef __AVR__
#define WM_HAS_ALLOCATOR 0
#else
#define WM_HAS_ALLOCATOR 1
#endif
#endif
/*
 * WM_STORE_BYTES (wm.h): a store counts every byte allocated for its
 * objects (decision 25), for a host that reports them: each allocation then
 * carries the store it is charged to and its size, in a header before it,
 * so freeing it, or growing it, charges the same store whatever is being
 * done when. Needs a host allocator (not on AVR).
 */
#if WM_STORE_BYTES && !WM_HAS_ALLOCATOR
#error "WM_STORE_BYTES needs WM_HAS_ALLOCATOR"
#endif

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

/* Copies the compiler expands in place, even where memcpy is not taken as its own (-ffreestanding, -fno-builtin). */
#if WM_HAS_BUILTIN(__builtin_memcpy)
#define WM_MEMCPY __builtin_memcpy
#else
#define WM_MEMCPY memcpy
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
/* A slow path the compiler keeps out of the loops' way: their registers stay theirs. */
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
/* A function a file may leave unused (one defined in a header). */
#if WM_HAS_ATTRIBUTE(unused)
#define WM_UNUSED __attribute__((unused))
#else
#define WM_UNUSED
#endif
/* Before a case whose code runs into the next one. */
#if WM_HAS_ATTRIBUTE(fallthrough)
#define WM_FALLTHROUGH __attribute__((fallthrough))
#else
#define WM_FALLTHROUGH
#endif

/* ---- Speed against size, and the attributes the code is built with ----------------------------------------------- */

/*
 * Speed against size. WM_INLINE_OPS builds the per-type numeric functions
 * into the interpreter loop. Not on AVR, where one copy is smaller, nor on
 * Xtensa: there code runs from flash through a small cache, and a compact
 * loop leaves room for the kernel's code (programs that talk through the
 * kernel ran 1.7 times faster; CoreMark lost 1%). A port can set WM_HOT to
 * put the interpreter in fast memory (IRAM on ESP32).
 */
#ifndef WM_INLINE_OPS
#if defined(__AVR__) || defined(__XTENSA__)
#define WM_INLINE_OPS 0
#else
#define WM_INLINE_OPS 1
#endif
#endif
#if !defined(WM_HOT) && defined(ESP_PLATFORM) && defined(WM_IRAM)
#define WM_HOT __attribute__((section(".iram1.wm")))
#endif
#ifndef WM_HOT
#define WM_HOT
#endif
/*
 * Short immediates are read in the instruction's own code where calls cost
 * much (Xtensa); elsewhere the compiler decides, which measured faster.
 */
#ifndef WM_IMM
#if defined(__XTENSA__)
#define WM_IMM WM_ALWAYS_INLINE
#else
#define WM_IMM
#endif
#endif
/*
 * The loop in place fusing the commonest instruction pairs saves a dispatch
 * but costs a test: a gain on microcontrollers, a loss where branch
 * prediction makes dispatch cheap (desktop and server processors), so it
 * is off there.
 */
#ifndef WM_FUSE
#if defined(__x86_64__) || defined(__i386__) || defined(__aarch64__)
#define WM_FUSE 0
#else
#define WM_FUSE 1
#endif
#endif
/*
 * WM_PROFILE: count what runs, for tools/profile.py (a desktop build, off
 * by default): every record by kind and every pair of records in a row in
 * the fast loop (and the opcodes its shared numeric and access records
 * run), every opcode in the loop in place. At exit the counts go
 * to the file WM_PROFILE_FILE names, the process id after it, if it is set.
 */
#ifndef WM_PROFILE
#define WM_PROFILE 0
#endif
/*
 * Computed goto for the interpreter's dispatch, where labels can be values:
 * a part of GNU C no test can ask for, so the dialect is (a switch elsewhere).
 */
#ifndef WM_COMPUTED_GOTO
#if defined(__GNUC__) && !defined(__AVR__)
#define WM_COMPUTED_GOTO 1
#else
#define WM_COMPUTED_GOTO 0
#endif
#endif
#if WM_INLINE_OPS
#define WM_OP static WM_ALWAYS_INLINE
#else
#define WM_OP static WM_NOINLINE
#endif

/* ---- How errors read --------------------------------------------------------------------------------------------- */

/*
 * Error messages. Terse errors (the default on AVR, where string constants
 * take RAM) keep only the kind: "trap", "invalid" and so on.
 */
#ifndef WM_TERSE_ERRORS
#ifdef __AVR__
#define WM_TERSE_ERRORS 1
#else
#define WM_TERSE_ERRORS 0
#endif
#endif

#if WM_TERSE_ERRORS
extern const char wm_error_malformed[];
extern const char wm_error_invalid[];
extern const char wm_error_unlinkable[];
extern const char wm_error_trap[];
extern const char wm_error_exhaustion[];
extern const char wm_error_unsupported[];
#define WM_ERR_MALFORMED(text) wm_error_malformed
#define WM_ERR_INVALID(text) wm_error_invalid
#define WM_ERR_UNLINKABLE(text) wm_error_unlinkable
#define WM_ERR_TRAP(text) wm_error_trap
#define WM_ERR_EXHAUSTION(text) wm_error_exhaustion
#define WM_ERR_UNSUPPORTED(text) wm_error_unsupported
#else
#define WM_ERR_MALFORMED(text) text
#define WM_ERR_INVALID(text) text
#define WM_ERR_UNLINKABLE(text) text
#define WM_ERR_TRAP(text) text
#define WM_ERR_EXHAUSTION(text) text
#define WM_ERR_UNSUPPORTED(text) text
#endif
/* The heap had no room: the one error every part of the engine gives for it. */
#define E_MEMORY WM_ERR_EXHAUSTION("exhaustion: out of memory")

/* ---- Tables and programs in flash (AVR) -------------------------------------------------------------------------- */

/* Read-only tables: in flash on AVR, read with WM_ROM8 and WM_ROM32. */
#ifdef __AVR__
#include <avr/pgmspace.h>
#define WM_ROM PROGMEM
#define WM_ROM8(p) pgm_read_byte(p)
#define WM_ROM32(p) pgm_read_dword(p)
#else
#define WM_ROM
#define WM_ROM8(p) (*(p))
#define WM_ROM32(p) (*(p))
#endif

/* All reads of module bytes go through this, so code can later live where plain loads cannot reach. */
#if defined(__AVR__) && defined(WM_PROGRAM_IN_FLASH)
/* The program's bytes in flash (PROGMEM): names handed to resolvers are in flash too. */
#define WM_RD8(p) pgm_read_byte(p)
#else
#define WM_RD8(p) (*(const uint8_t*)(p))
#endif

/* ---- References -------------------------------------------------------------------------------------------------- */

/* Slots of a reference: as wide as a pointer. */
#ifndef WM_REF_SLOTS
#define WM_REF_SLOTS ((uint32_t)((sizeof(uintptr_t) + 3u) / 4u))
#endif

/* ---- Predecoded code, paged memory and runtimes' stacks ---------------------------------------------------------- */

/*
 * Predecoding (WM_PREDECODE): at its first call a function is also written
 * as cells (the code cache, wm_code.c), one record per WebAssembly instruction: the address of the code
 * that runs it, then its immediates decoded and its branch targets
 * resolved. Records match instructions one to one, so fuel and snapshot
 * positions stay those of the module's own instructions. It needs labels
 * as values, and RAM: off on AVR.
 */
/*
 * Paged memory: a memory the heap has no block for is paged instead, in
 * frames of WM_FRAME_SIZE bytes, a power of two from 256 to 65536 (4096 by
 * default); with a pager every memory is, and frames go to storage and
 * back. WM_FRAME_SIZE 0 (the default on AVR) leaves a memory always in one
 * block, one frame as large as the memory: no paging is built in at all
 * (WM_HAS_MMU follows from it). WM_MEMORY_ALWAYS_PAGED pages every memory,
 * for tests.
 */
#ifdef WM_HAS_MMU
#error "WM_HAS_MMU is set by WM_FRAME_SIZE now: 0 for memory in one block, or the frame size in bytes"
#endif
#ifndef WM_FRAME_SIZE
#ifdef __AVR__
#define WM_FRAME_SIZE 0
#else
#define WM_FRAME_SIZE 4096
#endif
#endif
/*
 * A runtime's stack starts at this many bytes and its frames at a
 * thirty-second of that, each doubled when a call needs more, up to what
 * wm_runtime_new was given (decision 27). 0: all of it from the start, and
 * no growing built in (AVR, where stacks are small and flash is short).
 */
#ifndef WM_STACK_START
#ifdef __AVR__
#define WM_STACK_START 0u
#else
#define WM_STACK_START 512u
#endif
#endif
/* What every runtime's stack is filled with where nothing was written yet: its peak is the highest byte that is not. */
#define WM_STACK_FILL 0xA5u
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
#ifndef WM_MEMORY_ALWAYS_PAGED
#define WM_MEMORY_ALWAYS_PAGED 0
#endif

#ifndef WM_PREDECODE
#if WM_COMPUTED_GOTO && !defined(__AVR__)
#define WM_PREDECODE 1
#else
#define WM_PREDECODE 0
#endif
#endif
/*
 * The engine knows every runtime and, while calls are in progress, the
 * functions that called host functions: the code cache (decision 3) and
 * the frame pool (decision 6) leave alone what those calls use.
 */
#define WM_TRACKS_CALLERS (WM_PREDECODE || WM_HAS_MMU)

#endif
