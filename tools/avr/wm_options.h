/*
 * The engine's set for an AVR (an Uno's ATmega328P: 32 KiB of flash, 2 KiB
 * of RAM), as the engine's own size checks build it (tools/avr-size.sh);
 * an Uno's budget adds WM_HAS_VALIDATION, WM_HAS_I64 and WM_HAS_REF_TYPES 0
 * (tools/check.sh). wasm-rtos-examples builds its mini OS for an AVR with
 * the same set.
 */
#include <avr/pgmspace.h>

/* Small programs, memory in one block, a stack given whole, one handler for all forms of an operation, a switch. */
#define WM_SMALL_PROGRAMS 1
#define WM_FRAME_SIZE 0
#define WM_STACK_START 0u
#define WM_UNROLL 0
/* No snapshots: a loop carries its part of them where they are built. */
#define WM_HAS_SNAPSHOTS 0
/* Tables in flash, read as flash is. */
#define WM_ROM PROGMEM
#define WM_ROM8(p) pgm_read_byte(p)
#define WM_ROM32(p) pgm_read_dword(p)
