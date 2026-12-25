/*
 * The tape: a module's functions translated once (wm_tape_translate.c) into 32-bit
 * words for a register machine, and run by one loop (wm_loop_tape.c). It is the
 * same on every chip with references as wide.
 *
 *   op | A << 8 | B << 16 | C << 24       A, B: operands, C: the result's slot
 *
 * The tape is made of segments: up to WM_SEGMENT WebAssembly instructions in a
 * row, with one way in. A segment begins with a SEG word: its cost in fuel,
 * paid on entry, and the instruction it begins with. Between two segments the
 * machine is exactly WebAssembly's: every local and operand in its slot, every
 * caller at its place. So a stop asked for by a timer, a move to another board
 * and a snapshot need nothing but what is there.
 *
 * Inside of a segment values may be folded. Every word has a cost of 4 bits
 * beside the tape: how many instructions end with it (15: not an operation, a
 * literal of the one before). Short of a segment's cost, the operations that
 * fit run from a short window that ends in EDGE: the same words, the same loop.
 *
 * What may take long or wait (memory in bulk, a call of an import) begins a
 * segment of its own and keeps what is left of it in its operands' slots.
 */
#ifndef WM_TAPE_H
#define WM_TAPE_H

#include "wm_internal.h"

/* A segment is at most so many WebAssembly instructions: how long a stop waits; not over 60. */
#ifndef WM_SEGMENT
#define WM_SEGMENT 32
#endif
/* A SEG: its cost in 6 bits, then its place, as how far it is from the one before that has one, and 1 more. */
enum { WM_SEG_COST = 63, WM_SEG_AT = 14 };
enum { WM_LINE = 16 }; /* words; no operation crosses from one line to the next */
/* The words of one function: a jump says which in 24 bits, an OP_IF_ZERO in 20, so one of more than WM_WORDS_NEAR has none of those. */
#define WM_WORDS_MOST (WM_SMALL_PROGRAMS ? 0xFFF0ul : 0xFFFFF0ul)
#define WM_WORDS_NEAR (WM_SMALL_PROGRAMS ? 0xFFF0ul : 0xFFFF0ul)

typedef struct WmTape
{
    uint32_t* words;
    uint8_t* costs;
    wm_place_t n, cap;
} WmTape;

/*
 * Operations. 0..95: C = alu(low 5 bits, fp[A], y), y by the form: fp[B], the
 * signed byte B, or the next word. A comparison with bit 7 set jumps instead:
 * the word after it is a JMP, run when it holds and skipped when not.
 */
enum {
    F_IMM = 32, F_LIT = 64, F_BR = 128,
    OP_MASK8 = 116, OP_EXTU8, OP_EXTU16,
    OP_IF_ZERO = 122, OP_IF_NONZERO,
    OP_LOAD_WRITE = 96, /* the load's kind in the low bits; the move after it can still be entered alone */
    OP_SEG = 128, /* cost << 8 | the instruction it begins with (WM_SEG_AT) << 14; 0 there: in the middle of a jump */
    OP_NOP, OP_JMP /* target << 8 */, OP_BRTAB /* A: index, B|C: count; its JMPs follow */,
    OP_CALL /* argbase << 8, entry */, OP_CALLI /* A: index, B|C: type; argbase | table << 12 */,
    OP_ENTER /* A: params, B|C: slots to zero; frame | type + 1 << 16; then SEG */, OP_RET /* A: slots, B|C: from */, OP_BACK,
    OP_TRAP, OP_EDGE, OP_GGET, OP_GSET /* A|B: which of its own globals */, OP_SEL /* C = cond ? A : B; cond */,
    OP_COLD /* A|C: base of what it takes and gives, B: the WebAssembly opcode; its immediates */, OP_FN /* C = fn(A, B); the WebAssembly opcode */,
    OP_PORT = 158 /* base << 8, import; then SEG */,
    OP_LD = 160, OP_LD8S, OP_LD8U, OP_LD16S, OP_LD16U, OP_ST, OP_ST8, OP_ST16, /* C at [A] + B */
    OP_LDF = 168, /* the same, the offset in the next word */
    OP_MOV2 = 186, OP_GGET2, OP_GSET2, OP_SEL2, OP_LIT2 /* C, then two words */, OP_MEMX /* as LDF, opcode in B */,
    OP_FAR = 192, /* A|B: far slot, C: near one; + 1: to the far one, + 2: two slots, + 4: an imported global */
    OP_ALU2 = 224 /* 64 bits: C = alu(low 5 bits, A, B) */
};

/* Whether the segment ends with this operation. */
static inline int wm_op_ends(uint8_t op)
{
    return op == OP_IF_ZERO || op == OP_IF_NONZERO || op == OP_PORT || (op >= OP_SEG && op != OP_NOP && op <= OP_TRAP) ||
           (op & 128 && (op & 31) >= K_EQ && (op & 31) <= K_LEU && op < OP_ALU2);
}
/* What the loop keeps of a module: its code (wm_tape_code.h). */
typedef struct WmTapeCode
{
    uint8_t* code;        /* what runs */
    uint32_t code_size;
    uint8_t code_over;    /* the code lies over the module's own bytes, in code_room of them */
    uint32_t code_room;
    uint8_t* places;      /* where its segments are in the .wasm (WmCodeWalk) */
    uint32_t places_size;
    struct WmAgain { uint32_t at, func; }* again; /* functions made once more, after the others (wm_code_again) */
    uint32_t again_count;
} WmTapeCode;
#define WM_TAPE_OF(m) ((WmTapeCode*)(m)->made)
static inline unsigned wm_tape_cost(const WmTape* t, uint32_t at) { return t->costs[at / 2] >> (at & 1 ? 4 : 0) & 15u; }

/* Room for cap words, or no more than that: 0 when there is no memory. */
int wm_tape_room(WmTape* t, const WmModule* m, uint32_t cap);
/*
 * Where a segment of func begins, at place in its bytes: slot, of the frame, holds a
 * function reference. First WM_NONE for the slot: what was told of the
 * segment before is void, as a function may be made twice.
 */
typedef void WmLook(void* context, const WmModule* m, uint32_t func, uint32_t place, uint32_t slot);
/* How wm_tape_translate goes: all functions into the module's code (all 0), or one. */
typedef struct WmMaking
{
    /* One function alone, its number among the own plus one, with a segment beginning at cut (wm_code_again). */
    uint32_t only;
    uint32_t cut;
    /* Who looks what is on the stack at each segment (a snapshot): nothing is made then. */
    WmLook* look;
    void* context;
} WmMaking;
int wm_tape_translate(WmModule* m, WmReader* r, const WmDeclared* said, const WmMaking* making);
#endif
