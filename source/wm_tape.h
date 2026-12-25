/*
 * The tape: a module's functions translated once (wm_translate.c) into 32-bit
 * words for a register machine, and run by one loop (wm_run.c). It is the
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

#include <stddef.h>
#include <stdint.h>

/* A segment is at most so many WebAssembly instructions: how long a stop waits; not over 60. */
#ifndef WM_SEGMENT
#define WM_SEGMENT 32
#endif
/* A SEG: its cost in 6 bits, then its place. Slots after the parameters of a frame of over 250, for what is on its way from or to the far ones. */
enum { WM_SEG_COST = 63, WM_SEG_AT = 14, WM_NEAR = 6, WM_WIDE = 0x8000 /* with the frame an ENTER asks for: it has near slots, after the parameters */ };
enum { WM_LINE = 16 }; /* words; no operation crosses from one line to the next */

/* A word's place on the tape, and a count of a module's things: 16 bits with WM_SMALL_PROGRAMS. */
#if WM_SMALL_PROGRAMS
typedef uint16_t wm_place_t;
#define WM_TAPE_MOST 0xFFFFul
#else
typedef uint32_t wm_place_t;
#define WM_TAPE_MOST (1ul << 20) /* a return address: 20 bits */
#endif

typedef struct WmTape
{
    uint32_t* words;
    uint8_t* costs;
    wm_place_t n, cap;
} WmTape;

/*
 * One coroutine: frames grow up from v, return addresses down from its end.
 * A return address is place << 12 | slots between the frames. Into another
 * instance there are two: the first leads to its WM_BACK, and after the
 * second comes the caller's instance, in WM_REF_SLOTS words. A call that a
 * host function makes has a fiber above its caller's; the caller's place and
 * instance lie under it, after WM_HOSTED.
 */
typedef struct WmFiber
{
    struct WmInstance* in;
    struct WmRuntime* rt;
    uint32_t* v;
    uint16_t cap, fp, rp;
    wm_place_t pos;  /* next operation */
    uint32_t bank; /* fuel not used */
    int status;    /* WM_STOP_..., WM_RAN, WM_TRAPS + a reason, or a failure's code */
    uint32_t more;
    const uint8_t* code;
    uint8_t at_seg; /* pos is a segment's cost, not paid */
    WM_SHARED(const void*) table; WM_SHARED(const void*) stops; /* the loop's operations, and what is put there to stop it */
    WM_SHARED(uint8_t) requested; /* stop at the next segment: set by a timer, cleared outside of the loop */
} WmFiber;
enum { WM_RAN = 15, WM_TRAPS = 16, WM_HOSTED = 0xFFF };
#define WM_ENDED(status) ((status) < 0 || (status) >= WM_RAN)
#define WM_TRAP_OF(name) (WM_TRAPS + (int)WM_REASON_##name)
#define WM_CROSSED (2u + WM_REF_SLOTS) /* return words of a call into another instance, or from the host: room above any frame */

/*
 * Operations. 0..95: C = alu(low 5 bits, fp[A], y), y by the form: fp[B], the
 * signed byte B, or the next word. A comparison with bit 7 set jumps instead:
 * the word after it is a JMP, run when it holds and skipped when not.
 */
enum {
    K_ADD, K_SUB, K_MUL, K_AND, K_OR, K_XOR, K_SHL, K_SHRS, K_SHRU, K_ROTL, K_ROTR, K_CLZ, K_CTZ, K_POPCNT, K_EXT8, K_EXT16,
    K_EQ, K_NE, K_LTS, K_GES, K_LTU, K_GEU, K_GTS, K_LES, K_GTU, K_LEU, /* k ^ 1: the opposite */
    K_Y, K_EXT32, K_DIVS, K_DIVU, K_REMS, K_REMU,
    F_IMM = 32, F_LIT = 64, F_BR = 128,
    OP_MASK8 = 116, OP_EXTU8, OP_EXTU16,
    OP_IF_ZERO = 122, OP_IF_NONZERO,
    OP_LOAD_WRITE = 96, /* the load's kind in the low bits; the move after it can still be entered alone */
    OP_SEG = 128, /* cost << 8 | the instruction it begins with, from its function's body << 14; 0 there: in the middle of a jump */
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
static inline unsigned wm_tape_cost(const WmTape* t, uint32_t at) { return t->costs[at / 2] >> (at & 1 ? 4 : 0) & 15u; }
#endif
