/*
 * The code a module runs: its functions as operations of a register machine, in bytes, short enough to lie where the
 * WebAssembly was. An operation is its number and then
 *
 *   A B C          slots of the frame, a byte each: C = op(A, B)
 *   lo hi          a number or a jump's way, signed, 16 bits; a jump's from where it is written
 *
 * A way too far for that is a JMP_FAR's, of 32 bits: a comparison then jumps past one when it does not hold.
 *
 * The code is made of segments of up to WM_SEGMENT instructions with one way in. Where a segment begins there is its
 * cost in fuel (0: not a place of the program's, a PAY has it), after a SEG when the operation before may fall into it.
 */
#ifndef WM_CODE_H
#define WM_CODE_H
#include "wm_tape.h"
/* Numbers the words (wm_tape.h) do not have, or that mean another thing there. */
enum {
    OP_WIDE = 101 /* k A C lit32 */, OP_WIDE_BR /* k A lit32 way */, OP_LIT32 /* C lit32 */, OP_LDW /* k A C offset32 */, OP_LIT2S /* C lit16 */,
    OP_F32 = 106 /* add sub mul div, A B C */, OP_F32C = 110 /* eq ne lt gt le ge */,
    OP_ENTER_FAR = 119 /* params, zeros 16, frame 16 */, OP_CALL_FAR /* base 16, function 16 */, OP_RET_FAR /* slots, from 16 */,
    OP_LD2 = 124 /* A offset C */, OP_ST2, OP_EXTS2 /* A C */, OP_EXTU2,
    OP_ALU2I = 200 /* A number C, 64 bits: K_ADD to K_SHL, then K_SHRU */,
    OP_IF_ZERO8 = 97 /* A, way in 8 bits */, OP_IF_NONZERO8, OP_JMP8, OP_ADDI2 = 100 /* A number: A = A + number */, OP_CALL8 = OP_NOP /* base, function in 8 bits */,
    OP_SPARE = OP_EDGE /* fuel: so much must be left, for a PAY to come */,
    OP_JMP_FAR = 218 /* way in 32 bits */, OP_BRTAB_FAR /* as BRTAB, its ways in 32 bits */,
    OP_PAY = 96
};
#define WM_ALU2I(K) ((K) == K_SHRU ? 7 : (K))
/* Numbers at any address, low byte first: in bytes, which a compiler makes one read where the chip has it (memcpy may stay a call). */
static inline uint32_t rd16(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8; }
static inline uint32_t rd32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void wr16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static inline void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
/* Code on its way out: TO its place, N bytes made, PUT of them there; the rest is held until the reader is past their place. */
/*
 * The operations of one function in their order, from its ENTER on: wm_code_walk where the function AT is in begins, wm_code_next to each.
 * SEG: the cost of the segment that begins after the operation, 0 for none; PLACE: where that is in the function's bytes.
 * The map of places: for each cost that is not 0 how far it is from the one before, LEB; in the order of the code.
 */
typedef struct WmCodeWalk { const WmModule* m; uint32_t at, before, next, end, seg, place; const uint8_t* map; } WmCodeWalk;
WmCodeWalk wm_code_walk(const WmModule* m, uint32_t at);
int wm_code_next(WmCodeWalk* w);
/* The place of the segment whose cost is at AT; 0: none is there. The segment of FUNC that begins at PLACE, or 0. */
int wm_place_of(const WmModule* m, uint32_t at, uint32_t* place);
uint32_t wm_seg_of(const WmModule* m, uint32_t func, uint32_t place);
/* Where the function (as made there) that AT is in begins; the slots of its frame. */
uint32_t wm_entry_at(const WmModule* m, uint32_t at);
uint32_t wm_frame_slots(const WmModule* m, uint32_t entry);
/* FUNC made again with a segment that begins at PLACE, where a program of another loop stands: for that one frame, the others keep theirs. */
int wm_code_again(WmModule* m, uint32_t func, uint32_t place);
/* The function a place in the code is in. */
uint32_t wm_func_at(const WmModule* m, uint32_t at);
typedef struct WmSink { const WmModule* m; uint8_t *to, *held; uint32_t n, put, cap, held_cap; uint8_t over; uint8_t* map; uint32_t map_n, map_cap; } WmSink;
int wm_sink_begin(WmSink* k);
int wm_sink_put(WmSink* k, const uint8_t* read);
int wm_sink_end(WmSink* k, const uint8_t* end);
int wm_pack(const WmTape* t, uint32_t from, WmSink* sink);
#endif
