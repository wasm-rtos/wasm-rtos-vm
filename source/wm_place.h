/*
 * What the loop in place keeps of a module beside its bytes: a few numbers a
 * function and, for every branch, where it goes (the side table). Made as the
 * functions are checked (wm_place_check.c), used by wm_loop_place.c.
 */
#ifndef WM_PLACE_H
#define WM_PLACE_H
#include "wm_internal.h"

/*
 * One branch-like instruction's entry, in the order of the instructions of a
 * function: where execution goes when it is taken (pc an offset in the
 * module's bytes, st the entry there, from the function's first), and how the
 * operand stack changes: the top keep slots stay, the drop slots under them
 * go. drop and untyped select use keep for the size of their operand.
 */
typedef struct WmSide
{
    wm_place_t pc;
    uint16_t st;
    uint16_t keep;
    uint16_t drop;
} WmSide;

typedef struct WmPlaceFunc
{
    /* Its first instruction and its final end, offsets in the module's bytes; m->entries has where its bytes begin, its locals first. */
    wm_place_t body;
    wm_place_t end;
    wm_place_t side;
    uint16_t param_slots;
    uint16_t result_slots;
    uint16_t local_slots; /* and WM_NEAR before them, in a frame that has those */
    uint16_t max_stack;
    /* The slot of each local, times two, and 1 when it takes two; NULL when each takes one and they lie in a row. */
    uint16_t* locals;
} WmPlaceFunc;

typedef struct WmPlaceCode
{
    WmPlaceFunc* funcs;
    WmSide* side;
    wm_count_t side_count;
} WmPlaceCode;
#define WM_PLACE_OF(m) ((WmPlaceCode*)(m)->made)

/* A type that takes more than a slot: none in a build without 64-bit types whose references are as wide as a slot. */
#define ANY_WIDE (WM_TWO_SLOTS || WM_REF_SLOTS > 1u)
#define SLOTS_OF(TYPE) ((uint8_t)(ANY_WIDE ? wm_type_slots(TYPE) : 1u))
/*
 * Whether a local's slot may be another than its number: where a value takes two, and in a large frame, for its near slots. A build of
 * neither, whose values all take one and which writes no snapshots, leaves those out: only how deep such a function calls itself tells.
 */
#define MAPPED (ANY_WIDE || WM_HAS_SNAPSHOTS)
#define LOCALS_OF(FN) (MAPPED ? (FN)->locals : NULL)

/* Beside a return address, and in a fiber that stopped: the function, and its side table entry at that place. */
#define WM_BESIDE(func, st) ((uint32_t)(func) << 16 | (st))

/* A numeric instruction (0x45-0xC4): bits 0-1 its operands' type, 2 that there are two, 3-4 its result's type. */
extern const uint8_t WM_ROM wm_numeric[128];
enum { WM_NUM_I32, WM_NUM_I64, WM_NUM_F32, WM_NUM_F64, WM_NUM_BINARY = 4, WM_NUM_WIDE = 1 << 3 };

/* The functions of the code section, from its first body on. */
int wm_place_check(WmModule* m, WmReader* r, const WmDeclared* said);

/* What is on the stack of function func (of the module's own) at offset pc of the module, checked again up to there. */
typedef struct WmPlaceStand
{
    /* Its entry in the side table, from the function's first; the slots in use, from the frame's start. */
    uint32_t st;
    uint32_t slots;
} WmPlaceStand;
/* refs, not NULL: told of the function references there. calls, not NULL: told of the calls (all of the function with pc WM_NONE). */
int wm_place_stand(const WmModule* m, uint32_t func, uint32_t pc, WmPlaceStand* out, WmRefNote* refs, WmCallNote* calls, void* context);
#endif
