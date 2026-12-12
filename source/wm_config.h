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

/* The user's choices, when they have a file of them. */
#if defined(__has_include)
#if __has_include("wm_options.h")
#include "wm_options.h"
#endif
#endif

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
 * WM_SMALL_PROGRAMS 1: programs below 64 KiB, whose side table and counts
 * then take 16 bits a field, half the RAM (a chip with 2 KiB of it).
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
/* Before a case whose code runs into the next one. */
#if WM_HAS_ATTRIBUTE(fallthrough)
#define WM_FALLTHROUGH __attribute__((fallthrough))
#else
#define WM_FALLTHROUGH
#endif

/* ---- Speed against size, and the attributes the code is built with ----------------------------------------------- */

/*
 * Speed against size. WM_INLINE_OPS 1 builds the per-type numeric
 * functions into the interpreter loop; 0 keeps one copy of each, smaller,
 * and better where code runs from flash through a small cache (a compact
 * loop leaves the cache room for the kernel's code: programs that talk
 * through the kernel ran 1.7 times faster on an ESP32, CoreMark lost 1%).
 */
#ifndef WM_INLINE_OPS
#define WM_INLINE_OPS 1
#endif
/* The interpreter's loop: an attribute that puts it where code runs fastest (empty: where the linker puts it). */
#ifndef WM_HOT
#define WM_HOT
#endif
/*
 * How a short immediate is read: empty lets the compiler decide, which
 * measured fastest where calls are cheap; WM_ALWAYS_INLINE reads it in the
 * instruction's own code, faster where calls cost much (an ESP32's Xtensa).
 */
#ifndef WM_IMM
#define WM_IMM
#endif
/*
 * The loop in place fusing the commonest instruction pairs saves a dispatch
 * but costs a test: a gain on microcontrollers, a loss where branch
 * prediction makes dispatch cheap (desktop and server processors), which
 * set it to 0.
 */
#ifndef WM_FUSE
#define WM_FUSE 1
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
 * a part of GNU C no test can ask for, so the dialect is (a switch
 * elsewhere). 0 makes the loop a switch, smaller where code size counts
 * more than dispatch (an Uno's AVR).
 */
#ifndef WM_COMPUTED_GOTO
#if defined(__GNUC__)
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

/* ---- Predecoded code, paged memory and runtimes' stacks ---------------------------------------------------------- */

/*
 * Predecoding (WM_PREDECODE): at its first call a function is also written
 * as cells (the code cache, wm_code.c), records of the register loop
 * (decision 16): the code that runs each, its operands' slots, its branch
 * targets resolved. A record stands for one or several instructions; fuel
 * is charged by segments, and where the loop stops its place converts to
 * the module's (decision 28), so fuel and snapshot positions stay those of
 * the module's own instructions. It needs labels as values
 * (WM_COMPUTED_GOTO), and RAM.
 */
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
 * A runtime's stack starts at this many bytes and its frames at a
 * thirty-second of that, each doubled when a call needs more, up to what
 * wm_runtime_new was given (decision 27). 0: all of it from the start, and
 * no growing built in (where stacks are small and flash is short).
 */
#ifndef WM_STACK_START
#define WM_STACK_START 512u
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
/* Entries of the TLB that caches paged memories' frames (wm_paging.c), a power of two. */
#ifndef WM_TLB_ENTRIES
#define WM_TLB_ENTRIES 16u
#endif
#ifndef WM_MEMORY_ALWAYS_PAGED
#define WM_MEMORY_ALWAYS_PAGED 0
#endif

#ifndef WM_PREDECODE
#if WM_COMPUTED_GOTO
#define WM_PREDECODE 1
#else
#define WM_PREDECODE 0
#endif
#endif
/* The code area (wm_code.c, decision 18); WM_CODE_MOVE_ALWAYS 1 moves records at every chance, for tests. */
#ifndef WM_CODE_SLACK
/* Cells a chunk keeps unused at its top before they go back (256 bytes). */
#define WM_CODE_SLACK 64u
#endif
#ifndef WM_CODE_MOVE_ALWAYS
#define WM_CODE_MOVE_ALWAYS 0
#endif
/*
 * Values a translation keeps pending (copy propagation) before it writes
 * them to their slots: past this many it writes the oldest; few blocks
 * of real code keep more.
 */
#ifndef WM_REG_PENDING
#define WM_REG_PENDING 128u
#endif

/*
 * The engine knows every runtime and, while calls are in progress, the
 * functions that called host functions: the code cache (decision 3) and
 * the frame pool (decision 6) leave alone what those calls use.
 */
#define WM_TRACKS_CALLERS (WM_PREDECODE || WM_HAS_MMU)

/* ---- Settings that must agree ------------------------------------------------------------------------------------ */

#if WM_PREDECODE && !WM_COMPUTED_GOTO
#error "WM_PREDECODE needs labels as values: set WM_COMPUTED_GOTO 1, or WM_PREDECODE 0"
#endif

#endif
