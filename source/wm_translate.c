/*
 * Predecoding: each function written once more as cells, records of the
 * register loop (decision 16), each for one or several instructions. A
 * record's first cell is its handler (an offset from the first handler) and
 * a 16-bit operand; what does not fit follows in cells of its own. Branches hold
 * their target as a distance in cells and the slots to keep and drop. Rare
 * instructions keep their bytes and run through the same helpers as in
 * place. A module whose operands do not fit is not predecoded.
 *
 * Fuel is charged by segments, and the loop stops only at a segment's
 * start, whose place the map after the records converts to the module's
 * (decision 28): fuel and snapshots stay those of the module's instructions.
 */
#include "wm_internal.h"

#include <stdlib.h>

#if WM_PREDECODE

static void skip_block_type(const uint8_t** p)
{
    if (WM_RD8(*p) >= 0x40u && WM_RD8(*p) < 0x80u)
        ++*p;
    else
        wm_leb_s64(p);
}

/* The i32 memory accesses of wm_defs.def: their offset fits a record's operand. */
static int fast_access(uint8_t op)
{
    switch (op)
    {
#define WM_RECORD_ACCESS(NAME, name, OP, TYPE, KIND)                                                                  \
    case OP: return 1;
#include "wm_defs.def"
        default: return 0;
    }
}

/* Whether a constant fits a record's signed 16-bit operand. */
static int fits16(int64_t value)
{
    return value >= -32768 && value <= 32767;
}

/* Slots of local index: 1 unless the function has locals that take more. */
static uint32_t local_width(const WmCode* code, uint32_t index)
{
    return code->local_offsets ? code->local_offsets[index + 1u] - code->local_offsets[index] : 1u;
}

/*
 * One instruction at p: where the next one starts, the cells its record
 * takes and the side table entries it owns. The cells follow from the
 * bytes alone, so positions convert both ways.
 */
static const uint8_t* step(const WmCode* code, const uint8_t* p, uint32_t* cells, uint32_t* sides)
{
    uint8_t op = WM_RD8(p++);
    *sides = 0;
    *cells = 1;
    if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S)
        return p;
    switch (op)
    {
        case WM_OP_BLOCK:
        case WM_OP_LOOP: skip_block_type(&p); break;
        case WM_OP_IF:
            skip_block_type(&p);
            *sides = 1;
            break;
        case WM_OP_ELSE: *sides = 1; break;
        case WM_OP_BR:
        case WM_OP_BR_IF:
            wm_leb_u32(&p);
            *cells = 2, *sides = 1;
            break;
        case WM_OP_BR_TABLE:
        {
            uint32_t count = wm_leb_u32(&p);
            for (uint32_t i = 0; i <= count; ++i)
                wm_leb_u32(&p);
            *cells = 1u + 2u * (count + 1u), *sides = count + 1u;
            break;
        }
        case WM_OP_CALL:
        case WM_OP_GLOBAL_GET:
        case WM_OP_GLOBAL_SET:
        case WM_OP_TABLE_GET:
        case WM_OP_TABLE_SET:
        case WM_OP_REF_FUNC: wm_leb_u32(&p); break;
        case WM_OP_CALL_INDIRECT:
            wm_leb_u32(&p);
            wm_leb_u32(&p);
            *cells = 2;
            break;
        case WM_OP_DROP:
        case WM_OP_SELECT: *sides = 1; break;
        case WM_OP_SELECT_T:
        {
            uint32_t count = wm_leb_u32(&p);
            p += count;
            break;
        }
        case WM_OP_LOCAL_GET:
        case WM_OP_LOCAL_SET:
        case WM_OP_LOCAL_TEE:
            *cells = local_width(code, wm_leb_u32(&p)) == 1u ? 1u : 2u;
            break;
        case WM_OP_MEMORY_SIZE:
        case WM_OP_MEMORY_GROW:
        case WM_OP_REF_NULL: ++p; break;
        case WM_OP_I32_CONST:
            *cells = fits16((int64_t)wm_leb_s64(&p)) ? 1u : 2u;
            break;
        case WM_OP_I64_CONST:
            wm_leb_s64(&p);
            *cells = 3;
            break;
        case WM_OP_F32_CONST:
        {
            uint32_t bits = 0;
            for (uint32_t i = 0; i < 4u; ++i)
                bits |= (uint32_t)WM_RD8(p + i) << (8u * i);
            p += 4;
            *cells = fits16((int32_t)bits) ? 1u : 2u;
            break;
        }
        case WM_OP_F64_CONST:
            p += 8;
            *cells = 3;
            break;
        case WM_OP_PREFIX_FC:
        {
            uint32_t sub = wm_leb_u32(&p);
            if (sub <= WM_FC_I64_TRUNC_SAT_F64_U)
                break;
            /* The rest keep their immediates in the module: a record of the opcode and where they are. */
            *cells = 2;
            switch (sub)
            {
                case WM_FC_MEMORY_INIT: wm_leb_u32(&p); ++p; break;
                case WM_FC_MEMORY_COPY: p += 2; break;
                case WM_FC_MEMORY_FILL: ++p; break;
                case WM_FC_TABLE_INIT:
                case WM_FC_TABLE_COPY: wm_leb_u32(&p); wm_leb_u32(&p); break;
                default: wm_leb_u32(&p);
            }
            break;
        }
        default:
            if (op >= WM_OP_I32_LOAD && op <= WM_OP_I64_STORE32)
            {
                uint32_t offset;
                wm_leb_u32(&p);
                offset = wm_leb_u32(&p);
                *cells = fast_access(op) && offset <= 0xFFFFu ? 1u : 2u;
            }
    }
    return p;
}

#define E_DOES_NOT_FIT(engine) WM_FAIL_IN(engine, OPERAND_TOO_LARGE_TO_PREDECODE)

static int is_branch(uint8_t op)
{
    return op == WM_OP_IF || op == WM_OP_ELSE || op == WM_OP_BR || op == WM_OP_BR_IF || op == WM_OP_BR_TABLE;
}

typedef struct RegFind RegFind;
static int reg_translate(WmEngine* engine, WmModule* m, WmCode* code, const WmSide* side, RegFind* find, int keep);

int wm_predecode(WmEngine* engine, WmModule* m, WmCode* code, const WmSide* side, int keep)
{
    return reg_translate(engine, m, code, side, NULL, keep);
}

/*
 * The register loop stops only at a segment's SEG: its instruction, and the
 * side table entries before it, from the records' map (no heap).
 * -WM_EMISMATCH for any other place.
 */
int wm_fast_position(const WmModule* m, const WmCode* code, const WmCell* ip, uint32_t* offset, uint32_t* side)
{
    WmPlace place;
    if (!ip || (ip->u32 & 0xFFFFu) != wm_fast_handlers()[WM_R_SEG] ||
        !wm_place_at_cell(m, code, (uint32_t)(ip - code->records), &place, NULL))
        return WM_FAIL_IN(wm_engine_of_module(m), SNAPSHOT_MISMATCH);
    *offset = place.offset;
    *side = code->side + place.sides;
    return 0;
}


#endif

#if WM_PREDECODE
/*
 * A function translated for the register loop (decision 16). Operands are
 * frame slots (fp-relative: parameters and locals, then the stack at B +
 * depth); a value that is only a local or a constant stays that until
 * something needs it in its slot (copy propagation within a block). Every
 * instruction not done here runs as on the stack, on the slots below the
 * record's top, so the frame at a label, a call or a branch is the stack
 * machine's. Fuel is charged by segment (SEG), exactly; a stop inside a
 * segment goes on in the loop in place (WmTail), and snapshots are taken
 * at the stack machine's positions.
 */
enum
{
    P_SLOT,
    P_LOCAL,
    P_CONST
};

typedef struct
{
    uint8_t kind;
    uint32_t value;
    /* Where the stack machine keeps it. */
    uint32_t slot;
} RegValue;

typedef struct
{
    WmCell* cells;
    WmEngine* engine;
    uint32_t count, capacity;
    RegValue pend[WM_REG_PENDING];
    uint32_t pending;
    /* The cell of the last record written and the slot its result went to, or UINT32_MAX. */
    uint32_t last;
    uint32_t last_slot;
    uint8_t last_kind;
    uint8_t kind;
    /* The cells are not kept: translated only to count them, or to find a place (RegFind). */
    uint8_t scratch;
    /* Translated only to find a place: no places, no map. */
    uint8_t finding;
    /* The places the register loop is entered at, in order, for the records' map. */
    WmTailEntry* places;
    uint32_t place_count, place_capacity;
    /* Cells to reserve at first: about what the body's bytes become. */
    uint32_t hint;
    uint32_t base;
    const uint16_t* handlers;
    int error;
} RegOut;

typedef struct
{
    uint32_t cell;
    uint32_t head;
    uint32_t pc;
    /* The distance goes into the head's operand (it fits: a function has at most 0x7FFF cells). */
    uint8_t in_head;
} RegFixup;

/*
 * A translation only to find a place (RegFind) keeps the last cells only, in
 * a ring: it reads back no more than the last record, and its cells are
 * let go anyway. The indices stay those of the records.
 */
#define REG_WINDOW 256u
#define REG_CELL(o, i) ((o)->cells[(o)->scratch ? ((i) & (REG_WINDOW - 1u)) : (i)])

static void reg_put(RegOut* o, uint32_t value)
{
    if (o->error)
        return;
    if (o->scratch)
    {
        if (!o->cells && !(o->cells = (WmCell*)wm_engine_malloc(o->engine, REG_WINDOW * sizeof(WmCell))))
        {
            o->error = E_MEMORY_IN(o->engine);
            return;
        }
        REG_CELL(o, o->count).u32 = value;
        ++o->count;
        return;
    }
    if (o->count == o->capacity)
    {
        /* Records are written straight into the code area (decision 18): first as many as the body suggests. */
        uint32_t capacity = o->capacity ? o->capacity * 2u : o->hint;
        WmCell* grown;
        if (capacity > 0x8000u)
            capacity = 0x8000u;
        if (capacity <= o->capacity)
        {
            o->error = E_DOES_NOT_FIT(o->engine);
            return;
        }
        grown = o->cells ? wm_area_grow(o->engine, capacity) : wm_area_begin(o->engine, capacity);
        if (!grown)
        {
            o->error = E_MEMORY_IN(o->engine);
            return;
        }
        o->cells = grown;
        o->capacity = capacity;
    }
    o->cells[o->count++].u32 = value;
}

static void reg_push(RegOut* o, uint8_t kind, uint32_t value, uint32_t slot);

static void reg_head(RegOut* o, uint8_t kind, uint32_t operand)
{
    if (operand > 0xFFFFu)
        o->error = WM_FAIL_IN(o->engine, OPERAND_TOO_LARGE);
    reg_put(o, (uint32_t)o->handlers[kind] | (operand << 16));
    o->last = UINT32_MAX;
    o->kind = kind;
}

/* The record just written made the value now on top, in its slot: a local.set after it can retarget it. */
static void reg_made(RegOut* o, uint32_t head, uint32_t slot)
{
    reg_push(o, P_SLOT, slot, slot);
    o->last = head;
    o->last_slot = slot;
    o->last_kind = o->kind;
}

/*
 * When the condition on top is what the last record compared, that record
 * goes and the branch compares instead: its kind, taken when the compare
 * holds (negate: when it does not), and the compare's operands; 0 if not.
 */
static int reg_fused_compare(RegOut* o, int negate, uint8_t* kind, uint32_t* operands)
{
    static const uint8_t compares[][3] = {
        /* compare as a slot pair, as slot and constant, its negation's index */
        {WM_R_SS_EQZ, WM_R_SC_EQZ, 0xFF}, {WM_R_SS_EQ, WM_R_SC_EQ, 2},     {WM_R_SS_NE, WM_R_SC_NE, 1},
        {WM_R_SS_LT_S, WM_R_SC_LT_S, 9},  {WM_R_SS_LT_U, WM_R_SC_LT_U, 10}, {WM_R_SS_GT_S, WM_R_SC_GT_S, 7},
        {WM_R_SS_GT_U, WM_R_SC_GT_U, 8},  {WM_R_SS_LE_S, WM_R_SC_LE_S, 5}, {WM_R_SS_LE_U, WM_R_SC_LE_U, 6},
        {WM_R_SS_GE_S, WM_R_SC_GE_S, 3},  {WM_R_SS_GE_U, WM_R_SC_GE_U, 4},
    };
    static const uint8_t branches[][2] = {
        {WM_R_BRIF_SS_EQZ, WM_R_BRIF_SC_EQZ},   {WM_R_BRIF_SS_EQ, WM_R_BRIF_SC_EQ},
        {WM_R_BRIF_SS_NE, WM_R_BRIF_SC_NE},     {WM_R_BRIF_SS_LT_S, WM_R_BRIF_SC_LT_S},
        {WM_R_BRIF_SS_LT_U, WM_R_BRIF_SC_LT_U}, {WM_R_BRIF_SS_GT_S, WM_R_BRIF_SC_GT_S},
        {WM_R_BRIF_SS_GT_U, WM_R_BRIF_SC_GT_U}, {WM_R_BRIF_SS_LE_S, WM_R_BRIF_SC_LE_S},
        {WM_R_BRIF_SS_LE_U, WM_R_BRIF_SC_LE_U}, {WM_R_BRIF_SS_GE_S, WM_R_BRIF_SC_GE_S},
        {WM_R_BRIF_SS_GE_U, WM_R_BRIF_SC_GE_U},
    };
    RegValue top;
    if (!o->pending || o->last == UINT32_MAX)
        return 0;
    top = o->pend[o->pending - 1u];
    if (top.kind != P_SLOT || top.slot != o->last_slot)
        return 0;
    for (uint32_t i = 0; i < sizeof(compares) / sizeof(compares[0]); ++i)
        for (uint32_t shape = 0; shape < 2u; ++shape)
            if (compares[i][shape] == o->last_kind)
            {
                uint32_t c = i;
                *operands = REG_CELL(o, o->last + 1u).u32;
                if (negate)
                {
                    if (i == 0)
                    {
                        /* eqz a fails: a is not 0. */
                        c = 2, shape = 1;
                        *operands &= 0xFFFFu;
                    }
                    else
                        c = compares[i][2];
                }
                *kind = branches[c][shape];
                /* The compare's record goes: the branch is written in its place. */
                o->count = o->last;
                o->last = UINT32_MAX;
                --o->pending;
                return 1;
            }
    return 0;
}

static void reg_mov(RegOut* o, uint32_t to, const RegValue* v)
{
    if (v->kind == P_CONST)
    {
        reg_head(o, WM_R_MOVC, to);
        reg_put(o, v->value);
    }
    else if (v->value != to)
    {
        reg_head(o, WM_R_MOV, to);
        reg_put(o, v->value);
    }
}

/* Every pending value into its slot: the frame is the stack machine's. */
static void reg_flush(RegOut* o)
{
    for (uint32_t i = 0; i < o->pending; ++i)
        reg_mov(o, o->pend[i].slot, &o->pend[i]);
    o->pending = 0;
    o->last = UINT32_MAX;
}

/* Pending reads of local slot, before it is written: into their slots. */
static void reg_before_write(RegOut* o, uint32_t slot)
{
    for (uint32_t i = 0; i < o->pending; ++i)
        if (o->pend[i].kind == P_LOCAL && o->pend[i].value == slot)
        {
            reg_mov(o, o->pend[i].slot, &o->pend[i]);
            o->pend[i].kind = P_SLOT;
            o->pend[i].value = o->pend[i].slot;
            o->last = UINT32_MAX;
        }
}

/* The value k from the top (0 the top) of a stack h slots high, all of them one slot. */
static RegValue reg_peek(const RegOut* o, uint32_t h, uint32_t k)
{
    RegValue v;
    if (k < o->pending)
        return o->pend[o->pending - 1u - k];
    v.kind = P_SLOT;
    v.slot = v.value = o->base + h - 1u - k;
    return v;
}

static void reg_push(RegOut* o, uint8_t kind, uint32_t value, uint32_t slot)
{
    if (o->pending == sizeof(o->pend) / sizeof(o->pend[0]))
        reg_flush(o);
    o->pend[o->pending].kind = kind;
    o->pend[o->pending].value = value;
    o->pend[o->pending].slot = slot;
    ++o->pending;
}

/* Drop n values (one slot each) from the top. */
static void reg_pop(RegOut* o, uint32_t n) { o->pending = n < o->pending ? o->pending - n : 0; }

/* An operand that must be in a slot: a constant goes into its own slot first. */
static uint32_t reg_slot(RegOut* o, RegValue v)
{
    if (v.kind == P_CONST)
    {
        reg_mov(o, v.slot, &v);
        o->last = UINT32_MAX;
        return v.slot;
    }
    return v.value;
}

static int reg_i32(uint8_t op, uint8_t* ss, uint8_t* sc, uint8_t* arity)
{
    switch (op)
    {
#define WM_RECORD_I32(NAME, name, OP, ARITY, EXPR)                                                                    \
    case OP: *ss = WM_R_SS_##NAME, *sc = WM_R_SC_##NAME, *arity = (ARITY); return 1;
#include "wm_defs.def"
        default: return 0;
    }
}

static int reg_commutes(uint8_t op)
{
    return op == WM_OP_I32_EQ || op == WM_OP_I32_NE || op == WM_OP_I32_ADD || op == WM_OP_I32_MUL || op == WM_OP_I32_AND || op == WM_OP_I32_OR || op == WM_OP_I32_XOR;
}

/* A place the register loop can be entered from the stack machine's frame: its offset in the module and its record. */
static void reg_entry(RegOut* o, uint32_t offset, uint32_t cell, uint32_t charge, uint32_t sides, uint32_t top)
{
    if (o->finding || o->error)
        return;
    if (sides > 0xFFFFu)
    {
        o->error = WM_FAIL_IN(o->engine, FUNCTION_TOO_LARGE);
        return;
    }
    /* Made for as many as the function can have (reg_translate): more is a bug. */
    if (o->place_count == o->place_capacity)
    {
        o->error = WM_FAIL_IN(o->engine, FUNCTION_TOO_LARGE);
        return;
    }
    o->places[o->place_count].offset = offset;
    o->places[o->place_count].cell = cell;
    o->places[o->place_count].sides = (uint16_t)sides;
    o->places[o->place_count].top = (uint16_t)top;
    o->places[o->place_count++].charge = (uint8_t)charge;
}

/*
 * The records' map (decision 28): the places, written after the records in
 * their own cells, so that they come and go with them (and are in a code
 * image with them) and a stop needs no heap to say where it is. Bytes, four
 * to a cell from its low end: the count of places and of checkpoints (16
 * bits each); a checkpoint per 16 places, for a search by halves: its
 * place's offset from the body, cell and side table entries before it, and
 * where it starts in what follows (16 bits each); then each place as
 * LEB128 numbers: its offset's step from the one before (doubled, plus 1
 * for a call or return), its cell's and side table entries' steps, the
 * stack's top. A checkpoint's
 * place steps from itself. The last cell is the count of records.
 */
#define REG_MAP_EVERY 16u

static void map_byte(RegOut* o, uint32_t* word, uint32_t* at, uint32_t byte)
{
    *word |= (byte & 0xFFu) << (8u * (*at & 3u));
    if ((++*at & 3u) == 0)
    {
        reg_put(o, *word);
        *word = 0;
    }
}

static uint32_t map_leb(RegOut* o, uint32_t* word, uint32_t* at, uint32_t value)
{
    uint32_t n = 0;
    do
    {
        if (o)
            map_byte(o, word, at, (value & 0x7Fu) | (value >= 0x80u ? 0x80u : 0u));
        value >>= 7;
        ++n;
    } while (value);
    return n;
}

static void map_u16(RegOut* o, uint32_t* word, uint32_t* at, uint32_t value)
{
    map_byte(o, word, at, value);
    map_byte(o, word, at, value >> 8);
}

/* One place, stepped from the one before, or from itself at a checkpoint; its bytes (o NULL: counted only). */
static uint32_t map_place(RegOut* o, uint32_t* word, uint32_t* at, const WmTailEntry* e, uint32_t i)
{
    const WmTailEntry* from = i % REG_MAP_EVERY ? e - 1 : e;
    return map_leb(o, word, at, ((e->offset - from->offset) << 1) | e->charge) +
           map_leb(o, word, at, e->cell - from->cell) + map_leb(o, word, at, (uint32_t)(e->sides - from->sides)) +
           map_leb(o, word, at, e->top);
}

static void reg_map(RegOut* o, uint32_t body)
{
    uint32_t records = o->count, checkpoints = (o->place_count + REG_MAP_EVERY - 1u) / REG_MAP_EVERY;
    uint32_t word = 0, at = 0, stream = 0;
    if (!o->place_count || o->place_count > 0xFFFFu || o->places[o->place_count - 1u].offset - body > 0xFFFFu)
    {
        o->error = WM_FAIL_IN(o->engine, FUNCTION_TOO_LARGE);
        return;
    }
    map_u16(o, &word, &at, o->place_count);
    map_u16(o, &word, &at, checkpoints);
    for (uint32_t i = 0; i < o->place_count; ++i)
    {
        const WmTailEntry* e = &o->places[i];
        if (i % REG_MAP_EVERY == 0)
        {
            if (stream > 0xFFFFu)
            {
                o->error = WM_FAIL_IN(o->engine, FUNCTION_TOO_LARGE);
                return;
            }
            map_u16(o, &word, &at, e->offset - body);
            map_u16(o, &word, &at, e->cell);
            map_u16(o, &word, &at, e->sides);
            map_u16(o, &word, &at, stream);
        }
        stream += map_place(NULL, NULL, NULL, e, i);
    }
    for (uint32_t i = 0; i < o->place_count; ++i)
        map_place(o, &word, &at, &o->places[i], i);
    if (at & 3u)
        reg_put(o, word);
    reg_put(o, records);
}

/* A branch's target, and the record it lands on once written. */
typedef struct
{
    uint32_t pc;
    uint32_t cell;
} RegLabel;

static int label_order(const void* a, const void* b)
{
    uint32_t x = ((const RegLabel*)a)->pc, y = ((const RegLabel*)b)->pc;
    return x < y ? -1 : x > y;
}

static const RegLabel* reg_label(const RegLabel* labels, uint32_t count, uint32_t pc)
{
    uint32_t low = 0, high = count;
    while (low < high)
    {
        uint32_t mid = low + (high - low) / 2u;
        if (labels[mid].pc < pc)
            low = mid + 1u;
        else
            high = mid;
    }
    return low < count && labels[low].pc == pc ? &labels[low] : NULL;
}

/* Where a record of a memory access stands: its instruction, the stack's height and what was pending there. */
struct RegFind
{
    uint32_t cell;
    int found;
    uint32_t offset, height, pending;
    RegValue pend[WM_REG_PENDING];
    /* What was pending before an access, while looking for it: kept here, not on the stack. */
    RegValue before[WM_REG_PENDING];
};

/*
 * keep 0: the records are counted, not kept (code->cells), with the same
 * checks; a function's records are then made at that size at once.
 */
static int reg_translate(WmEngine* engine, WmModule* m, WmCode* code, const WmSide* side, RegFind* find, int keep)
{
    uint32_t index = (uint32_t)(code - m->codes);
    const WmType* type = &m->types[m->func_types[m->func_imports + index]];
    uint32_t frame_base = type->param_slots + code->local_slots;
    uint16_t* heights = NULL;
    RegLabel* labels = NULL;
    uint32_t instructions = 0, label_count = 0, next_label = 0, ordinal = 0;
    RegFixup* fixups = NULL;
    uint32_t fixup_count = 0, fixup_capacity = 0, ends = 0, calls = 0;
    RegOut* o = (RegOut*)wm_engine_calloc(engine, 1, sizeof(RegOut));
    const WmSide* st = side;
    const uint8_t* p;
    int dead = 0;
    /* Segments: from a label, a call's return or a branch's way on to the next; fuel is charged by them. */
    uint32_t seg_cell = UINT32_MAX, seg_count = 0;
    int need_seg = 1;
    int error;
    if (!o)
        return E_MEMORY_IN(engine);
    o->engine = engine;
    o->handlers = wm_fast_handlers();
    o->last = UINT32_MAX;
    o->base = frame_base;
    o->scratch = !keep;
    o->finding = find != NULL;
    /* Their count when known; else about half a cell per byte of the body (0.66 at the median), and they grow. */
    o->hint = code->cells ? code->cells : (uint32_t)(code->end - code->body) / 2u + 16u;
    if (!o->handlers)
        o->error = WM_FAIL_IN(engine, HANDLERS_TOO_FAR_APART);
    /*
     * The instructions, and the labels: where branches land, so the frame
     * there must be the stack machine's. What ends a segment and what is a
     * place of the map are counted too: the arrays below are made at their
     * size at once, none grows (decision 43).
     */
    for (p = code->body; !o->error && p <= code->end; ++instructions)
    {
        uint32_t n, sides;
        uint8_t op = WM_RD8(p);
        p = step(code, p, &n, &sides);
        if (is_branch(op))
            label_count += sides;
        ends += op == WM_OP_UNREACHABLE || op == WM_OP_IF || op == WM_OP_ELSE || (op >= WM_OP_BR && op <= WM_OP_CALL_INDIRECT);
        calls += op >= WM_OP_RETURN && op <= WM_OP_CALL_INDIRECT;
    }
    /* A fixup for each branch's target at most. */
    fixup_capacity = label_count;
    heights = (uint16_t*)wm_engine_malloc(engine, ((size_t)instructions + 1u) * sizeof(uint16_t));
    labels = (RegLabel*)wm_engine_malloc(engine, ((size_t)label_count + 1u) * sizeof(RegLabel));
    if (!o->error && (!heights || !labels))
        o->error = E_MEMORY_IN(engine);
    label_count = 0;
    for (p = code->body; !o->error && p <= code->end;)
    {
        uint32_t n, sides;
        uint8_t op = WM_RD8(p);
        p = step(code, p, &n, &sides);
        for (uint32_t i = 0; is_branch(op) && i < sides; ++i)
            labels[label_count].pc = st[i].pc, labels[label_count++].cell = UINT32_MAX;
        st += sides;
    }
    st = side;
    if (!o->error && label_count)
    {
        uint32_t kept = 1;
        qsort(labels, label_count, sizeof(RegLabel), label_order);
        for (uint32_t i = 1; i < label_count; ++i)
            if (labels[i].pc != labels[kept - 1u].pc)
                labels[kept++] = labels[i];
        label_count = kept;
    }
    /* A place starts each segment (at a label or after what ends one) and stands at each call and return, and the end. */
    if (!o->error && !o->finding)
    {
        o->place_capacity = label_count + ends + calls + 2u;
        if (!(o->places = (WmTailEntry*)wm_engine_malloc(engine, (size_t)o->place_capacity * sizeof(WmTailEntry))))
            o->error = E_MEMORY_IN(engine);
    }
    if (!o->error && fixup_capacity && !(fixups = (RegFixup*)wm_engine_malloc(engine, (size_t)fixup_capacity * sizeof(RegFixup))))
        o->error = E_MEMORY_IN(engine);
    if (!o->error)
        o->error = wm_code_heights(m, index, heights);
    if (!o->error && frame_base + code->max_stack > 0xFFF0u)
        o->error = WM_FAIL_IN(engine, FRAME_TOO_LARGE);
#define FIXUP_AT(PC, IN_HEAD)                                                                                  \
    do                                                                                                         \
    {                                                                                                          \
        if (fixup_count == fixup_capacity)                                                                     \
        {                                                                                                      \
            o->error = WM_FAIL_IN(engine, FUNCTION_TOO_LARGE);                                                 \
            break;                                                                                             \
        }                                                                                                      \
        fixups[fixup_count].cell = (IN_HEAD) ? head_cell : o->count;                                            \
        fixups[fixup_count].head = head_cell;                                                                  \
        fixups[fixup_count].in_head = (IN_HEAD);                                                               \
        fixups[fixup_count++].pc = (PC);                                                                       \
        if (!(IN_HEAD))                                                                                        \
            reg_put(o, 0);                                                                                    \
    } while (0)
#define FIXUP(PC) FIXUP_AT(PC, 0)
#define FIXUP_HEAD(PC) FIXUP_AT(PC, 1)
    for (p = code->body; !o->error && p <= code->end;)
    {
        const uint8_t* start = p;
        uint32_t pc = (uint32_t)(p - m->bytes);
        uint32_t h = heights[ordinal++];
        int is_label;
        uint32_t at_cell;
        uint8_t op = WM_RD8(p++);
        uint32_t cells, sides, head_cell, hn;
        const uint8_t* next = step(code, start, &cells, &sides);
        const WmSide* mine = st;
        uint32_t top;
        st += sides;
        while (next_label < label_count && labels[next_label].pc < pc)
            ++next_label;
        is_label = next_label < label_count && labels[next_label].pc == pc;
        if (h == 0xFFFFu && op != WM_OP_ELSE && op != WM_OP_END)
        {
            dead = 1;
            if (is_label)
                labels[next_label].cell = o->count;
            p = next;
            continue;
        }
        if (is_label && !dead)
            reg_flush(o);
        at_cell = o->count;
        if (is_label)
            labels[next_label].cell = at_cell;
        hn = next <= code->end ? heights[ordinal] : 0u;
        /* An else or end after code that cannot be reached: branches arrive with the height after it. */
        if (h == 0xFFFFu)
            h = start == code->end ? type->result_slots : hn;
        top = frame_base + h;
        if (is_label || need_seg)
        {
            if (seg_cell != UINT32_MAX)
            {
                if (seg_count > 0xFFFFu)
                    o->error = WM_FAIL_IN(engine, SEGMENT_TOO_LONG);
                if (!o->scratch)
                    o->cells[seg_cell].u32 = (o->cells[seg_cell].u32 & 0xFFFFu) | (seg_count << 16);
            }
            reg_flush(o);
            seg_cell = o->count;
            seg_count = 0;
            need_seg = 0;
            reg_entry(o, (uint32_t)(start - m->bytes), seg_cell, 0, (uint32_t)(mine - side), top);
            /* Its offset and top are the map's: the record is only the fuel. */
            reg_head(o, WM_R_SEG, 0);
        }
        ++seg_count;
        head_cell = o->count;
        if (op == WM_OP_ELSE || op == WM_OP_END)
        {
            if (!dead || op == WM_OP_ELSE)
                reg_flush(o);
            if (op == WM_OP_ELSE && !dead)
            {
                head_cell = o->count;
                reg_head(o, WM_R_JUMP, 0);
                FIXUP_HEAD(mine[0].pc);
            }
            if (start == code->end)
            {
                reg_entry(o, (uint32_t)(start - m->bytes), at_cell, 1, (uint32_t)(mine - side), top);
                reg_head(o, WM_R_RETURN, frame_base + type->result_slots);
            }
            else if (op == WM_OP_ELSE && is_label)
                labels[next_label].cell = o->count;
            dead = 0;
            o->pending = 0;
            o->last = UINT32_MAX;
            need_seg |= op == WM_OP_ELSE;
            p = next;
            continue;
        }
        dead = 0;
        switch (op)
        {
            case WM_OP_UNREACHABLE:
                reg_flush(o);
                reg_head(o, WM_R_UNREACHABLE, 0);
                break;
            case WM_OP_NOP:
            case WM_OP_BLOCK:
            case WM_OP_LOOP: break;
            case WM_OP_BR:
                reg_flush(o);
                head_cell = o->count;
                if (!mine[0].keep || !mine[0].drop)
                {
                    reg_head(o, WM_R_BR0, 0);
                    FIXUP_HEAD(mine[0].pc);
                    break;
                }
                reg_head(o, WM_R_BR, top);
                FIXUP(mine[0].pc);
                reg_put(o, mine[0].keep | (mine[0].drop << 16));
                break;
            /* if branches past its body when the condition is 0, br_if to its label when it is not. */
            case WM_OP_IF:
            case WM_OP_BR_IF:
            {
                RegValue c;
                uint32_t cs, operands;
                uint8_t kind;
                int is_if = op == WM_OP_IF;
                /* br_if moves values only when some are kept and some dropped: else the short records. */
                int moves = !is_if && mine[0].keep && mine[0].drop;
                if (!moves && reg_fused_compare(o, is_if, &kind, &operands))
                {
                    reg_flush(o);
                    head_cell = o->count;
                    reg_head(o, kind, 0);
                    reg_put(o, operands);
                    FIXUP_HEAD(mine[0].pc);
                    break;
                }
                c = reg_peek(o, h, 0);
                reg_pop(o, 1);
                cs = reg_slot(o, c);
                reg_flush(o);
                head_cell = o->count;
                reg_head(o, is_if ? WM_R_BR_UNLESS : moves ? WM_R_BR_IF : WM_R_BR_IF0, cs);
                FIXUP(mine[0].pc);
                if (moves)
                {
                    reg_put(o, mine[0].keep | (mine[0].drop << 16));
                    reg_put(o, top - 1u);
                }
                break;
            }
            case WM_OP_BR_TABLE:
            {
                RegValue c = reg_peek(o, h, 0);
                uint32_t cs;
                reg_pop(o, 1);
                cs = reg_slot(o, c);
                reg_flush(o);
                head_cell = o->count;
                reg_head(o, WM_R_BR_TABLE, cs);
                reg_put(o, sides - 1u);
                reg_put(o, top - 1u);
                for (uint32_t i = 0; i < sides; ++i)
                {
                    FIXUP(mine[i].pc);
                    reg_put(o, mine[i].keep | (mine[i].drop << 16));
                }
                break;
            }
            case WM_OP_RETURN:
                reg_entry(o, (uint32_t)(start - m->bytes), at_cell, 1, (uint32_t)(mine - side), top);
                reg_flush(o);
                reg_head(o, WM_R_RETURN, top);
                break;
            case WM_OP_CALL:
            {
                uint32_t index = wm_leb_u32(&p);
                reg_entry(o, (uint32_t)(start - m->bytes), at_cell, 1, (uint32_t)(mine - side), top);
                reg_flush(o);
                /* Within the instance a call needs no object (decision 33): the record names the code. */
                if (index >= m->func_imports)
                    reg_head(o, WM_R_CALL_OWN, index - m->func_imports);
                else
                    reg_head(o, WM_R_CALL, index);
                reg_put(o, top);
                break;
            }
            case WM_OP_CALL_INDIRECT:
            {
                uint32_t t = wm_leb_u32(&p);
                reg_entry(o, (uint32_t)(start - m->bytes), at_cell, 1, (uint32_t)(mine - side), top);
                reg_flush(o);
                reg_head(o, WM_R_CALL_INDIRECT, m->types[t].canon);
                reg_put(o, wm_leb_u32(&p));
                reg_put(o, top);
                break;
            }
            case WM_OP_DROP:
                if (o->pending && h - hn == 1u)
                    reg_pop(o, 1);
                else
                    reg_flush(o);
                break;
            case WM_OP_SELECT:
            case WM_OP_SELECT_T:
                if (h - hn == 2u)
                {
                    RegValue c = reg_peek(o, h, 0), b = reg_peek(o, h, 1), a = reg_peek(o, h, 2);
                    uint32_t cs, bs, as;
                    reg_pop(o, 3);
                    cs = reg_slot(o, c), bs = reg_slot(o, b), as = reg_slot(o, a);
                    head_cell = o->count;
                    reg_head(o, WM_R_SELECT1, frame_base + hn - 1u);
                    reg_put(o, as | (bs << 16));
                    reg_put(o, cs);
                    reg_made(o, head_cell, frame_base + hn - 1u);
                }
                else
                {
                    reg_flush(o);
                    reg_head(o, WM_R_SELECT, h - hn - 1u);
                    reg_put(o, top);
                }
                break;
            case WM_OP_LOCAL_GET:
            case WM_OP_LOCAL_SET:
            case WM_OP_LOCAL_TEE:
            {
                uint32_t local = wm_leb_u32(&p);
                uint32_t slot = code->local_offsets ? code->local_offsets[local] : local;
                uint32_t width = local_width(code, local);
                if (width != 1u)
                {
                    reg_flush(o);
                    reg_head(o, op == WM_OP_LOCAL_GET ? WM_R_LOCAL_GET_W : WM_R_LOCAL_SET_W, slot);
                    /* get: to the top; set and tee: from the values below it (tee leaves them there). */
                    reg_put(o, width);
                    reg_put(o, top);
                    break;
                }
                if (op == WM_OP_LOCAL_GET)
                {
                    reg_push(o, P_LOCAL, slot, top);
                    o->last = UINT32_MAX;
                    break;
                }
                {
                    RegValue v = reg_peek(o, h, 0);
                    int was_pending = o->pending > 0;
                    if (v.kind == P_LOCAL && v.value == slot)
                    {
                        if (op == WM_OP_LOCAL_SET)
                            reg_pop(o, 1);
                        break;
                    }
                    reg_pop(o, 1);
                    /* The record that made the value writes the local instead, when nothing pending reads it. */
                    if (was_pending && v.kind == P_SLOT && o->last != UINT32_MAX && o->last_slot == v.slot)
                    {
                        int read = 0;
                        for (uint32_t i = 0; i < o->pending; ++i)
                            read |= o->pend[i].kind == P_LOCAL && o->pend[i].value == slot;
                        if (!read)
                        {
                            REG_CELL(o, o->last).u32 = (REG_CELL(o, o->last).u32 & 0xFFFFu) | (slot << 16);
                            o->last = UINT32_MAX;
                            if (op == WM_OP_LOCAL_TEE)
                                reg_push(o, P_LOCAL, slot, v.slot);
                            break;
                        }
                    }
                    reg_before_write(o, slot);
                    reg_mov(o, slot, &v);
                    o->last = UINT32_MAX;
                    if (op == WM_OP_LOCAL_TEE)
                        reg_push(o, P_LOCAL, slot, v.slot);
                }
                break;
            }
            case WM_OP_GLOBAL_GET:
            case WM_OP_GLOBAL_SET:
            {
                uint32_t g = wm_leb_u32(&p);
                if (wm_type_slots(m->globals[g].type) == 1u)
                {
                    if (op == WM_OP_GLOBAL_GET)
                    {
                        reg_head(o, WM_R_GLOBAL_GET1, top);
                        reg_put(o, g);
                        reg_made(o, head_cell, top);
                    }
                    else
                    {
                        RegValue v = reg_peek(o, h, 0);
                        uint32_t vs;
                        reg_pop(o, 1);
                        vs = reg_slot(o, v);
                        reg_head(o, WM_R_GLOBAL_SET1, g);
                        reg_put(o, vs);
                    }
                    break;
                }
                reg_flush(o);
                reg_head(o, op == WM_OP_GLOBAL_GET ? WM_R_GLOBAL_GET : WM_R_GLOBAL_SET, g);
                reg_put(o, top);
                break;
            }
            case WM_OP_TABLE_GET:
            case WM_OP_TABLE_SET:
                reg_flush(o);
                reg_head(o, op == WM_OP_TABLE_GET ? WM_R_TABLE_GET : WM_R_TABLE_SET, wm_leb_u32(&p));
                reg_put(o, top);
                break;
            case WM_OP_MEMORY_SIZE:
                reg_flush(o);
                ++p;
                reg_head(o, WM_R_MEMORY_SIZE, top);
                break;
            case WM_OP_MEMORY_GROW:
                reg_flush(o);
                ++p;
                reg_head(o, WM_R_MEMORY_GROW, top - 1u);
                break;
            case WM_OP_I32_CONST:
            {
                int64_t c = (int64_t)wm_leb_s64(&p);
                reg_push(o, P_CONST, (uint32_t)c, top);
                o->last = UINT32_MAX;
                break;
            }
            case WM_OP_F32_CONST:
            {
                uint32_t bits = 0;
                for (uint32_t i = 0; i < 4u; ++i)
                    bits |= (uint32_t)WM_RD8(p + i) << (8u * i);
                reg_push(o, P_CONST, bits, top);
                o->last = UINT32_MAX;
                break;
            }
            case WM_OP_I64_CONST:
            case WM_OP_F64_CONST:
            {
                uint64_t bits = 0;
                if (op == WM_OP_I64_CONST)
                    bits = wm_leb_s64(&p);
                else
                    for (uint32_t i = 0; i < 8u; ++i)
                        bits |= (uint64_t)WM_RD8(p + i) << (8u * i);
                reg_flush(o);
                reg_head(o, WM_R_MOVC64, top);
                reg_put(o, (uint32_t)bits);
                reg_put(o, (uint32_t)(bits >> 32));
                break;
            }
            case WM_OP_REF_NULL:
            case WM_OP_REF_IS_NULL:
            case WM_OP_REF_FUNC:
                reg_flush(o);
                reg_head(o, op == WM_OP_REF_NULL ? WM_R_REF_NULL : op == WM_OP_REF_IS_NULL ? WM_R_REF_IS_NULL : WM_R_REF_FUNC,
                         op == WM_OP_REF_FUNC ? wm_leb_u32(&p) : 0u);
                reg_put(o, top);
                break;
            case WM_OP_PREFIX_FC:
            {
                uint32_t sub = wm_leb_u32(&p);
                reg_flush(o);
                if (sub <= WM_FC_I64_TRUNC_SAT_F64_U)
                {
                    reg_head(o, WM_R_SAT, sub);
                    reg_put(o, top);
                }
                else
                {
                    reg_head(o, WM_R_MISC, sub);
                    reg_put(o, (uint32_t)(p - m->bytes));
                    reg_put(o, top);
                }
                break;
            }
            default:
            {
                uint8_t ss, sc, arity;
                if (op >= WM_OP_I32_LOAD && op <= WM_OP_I64_STORE32)
                {
                    uint32_t offset;
                    uint8_t load = 0, store = 0;
                    uint32_t before_pending = o->pending;
                    if (find && !find->found)
                        memcpy(find->before, o->pend, o->pending * sizeof(RegValue));
                    wm_leb_u32(&p);
                    offset = wm_leb_u32(&p);
                    switch (op)
                    {
#define WM_ACCESS_LOAD(NAME) load = WM_R_##NAME
#define WM_ACCESS_STORE(NAME) store = WM_R_##NAME
#define WM_RECORD_ACCESS(NAME, name, OP, TYPE, KIND)                                                                  \
    case OP: WM_ACCESS_##KIND(NAME); break;
#include "wm_defs.def"
#undef WM_ACCESS_LOAD
#undef WM_ACCESS_STORE
                        default: break;
                    }
                    if (load && offset <= 0xFFFFu)
                    {
                        RegValue a = reg_peek(o, h, 0);
                        uint32_t as;
                        reg_pop(o, 1);
                        as = reg_slot(o, a);
                        head_cell = o->count;
                        reg_head(o, load, top - 1u);
                        reg_put(o, as | (offset << 16));
                        reg_made(o, head_cell, top - 1u);
                    }
                    else if (store && offset <= 0xFFFFu)
                    {
                        RegValue v = reg_peek(o, h, 0), a = reg_peek(o, h, 1);
                        uint32_t vs, as;
                        reg_pop(o, 2);
                        vs = reg_slot(o, v), as = reg_slot(o, a);
                        head_cell = o->count;
                        reg_head(o, store, offset);
                        reg_put(o, as | (vs << 16));
                        o->last = UINT32_MAX;
                    }
                    else
                    {
                        reg_flush(o);
                        reg_head(o, offset <= 0xFFFFu ? WM_R_ACCESS : WM_R_ACCESS_FAR, op);
                        if (offset <= 0xFFFFu)
                            reg_put(o, top | (offset << 16));
                        else
                        {
                            reg_put(o, top);
                            reg_put(o, offset);
                        }
                    }
                    if (find && !find->found && (load || store) && offset <= 0xFFFFu && head_cell == find->cell)
                    {
                        find->found = 1;
                        find->offset = (uint32_t)(start - m->bytes);
                        find->height = h;
                        find->pending = before_pending;
                        memcpy(find->pend, find->before, before_pending * sizeof(RegValue));
                    }
                }
                else if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S && reg_i32(op, &ss, &sc, &arity))
                {
                    RegValue b = reg_peek(o, h, 0), a = arity == 2u ? reg_peek(o, h, 1) : b;
                    uint32_t d = frame_base + hn - 1u;
                    reg_pop(o, arity);
                    if (arity == 2u && a.kind == P_CONST && b.kind != P_CONST && reg_commutes(op))
                    {
                        RegValue t = a;
                        a = b, b = t;
                    }
                    if (arity == 2u && b.kind == P_CONST && fits16((int32_t)b.value))
                    {
                        uint32_t as = reg_slot(o, a);
                        head_cell = o->count;
                        reg_head(o, sc, d);
                        reg_put(o, as | (b.value << 16));
                    }
                    else
                    {
                        uint32_t as = reg_slot(o, a), bs = arity == 2u ? reg_slot(o, b) : as;
                        head_cell = o->count;
                        reg_head(o, ss, d);
                        reg_put(o, as | (bs << 16));
                    }
                    reg_made(o, head_cell, d);
                }
                else if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S)
                {
                    reg_flush(o);
                    reg_head(o, WM_R_NUMERIC, op);
                    reg_put(o, top);
                }
                else
                    o->error = WM_FAIL_IN(engine, INSTRUCTION_NOT_KNOWN);
            }
        }
        /* What ends a segment: the next instruction starts one. */
        need_seg |= op == WM_OP_UNREACHABLE || op == WM_OP_IF || (op >= WM_OP_BR && op <= WM_OP_CALL_INDIRECT);
        p = next;
    }
#undef FIXUP
#undef FIXUP_HEAD
#undef FIXUP_AT
    if (seg_cell != UINT32_MAX && !o->error && !o->scratch)
        o->cells[seg_cell].u32 = (o->cells[seg_cell].u32 & 0xFFFFu) | ((seg_count > 0xFFFFu ? 0xFFFFu : seg_count) << 16);
    for (uint32_t i = 0; !o->error && !o->finding && i < fixup_count; ++i)
    {
        const RegLabel* l = reg_label(labels, label_count, fixups[i].pc);
        if (!l || l->cell == UINT32_MAX)
            o->error = WM_FAIL_IN(engine, BRANCH_CANNOT_BE_PLACED);
        else if (o->scratch)
            continue;
        else if (fixups[i].in_head)
            o->cells[fixups[i].cell].u32 = (o->cells[fixups[i].cell].u32 & 0xFFFFu) |
                                          ((uint32_t)(uint16_t)(int16_t)((int32_t)l->cell - (int32_t)fixups[i].head) << 16);
        else
            o->cells[fixups[i].cell].s32 = (int32_t)l->cell - (int32_t)fixups[i].head;
    }
    if (!o->error && !o->finding)
        reg_map(o, (uint32_t)(code->body - m->bytes));
    if (!o->error && o->count > 0x7FFFu)
        o->error = E_DOES_NOT_FIT(engine);
    if (!o->error && !o->finding)
        code->cells = (uint16_t)o->count;
    if (!o->error && !o->scratch && o->count)
    {
        /* The cells were written in the code area: they become the records, cut to their size. */
        code->own = wm_area_end(engine, code, o->count);
        code->record_cells = (uint16_t)o->count;
        code->mapped = 0;
        o->cells = NULL;
    }
    if (o->scratch)
        wm_free(o->cells);
    else if (o->cells)
        wm_area_cancel(engine);
    wm_free(o->places);
    wm_free(fixups);
    wm_free(heights);
    wm_free(labels);
    error = o->error;
    wm_free(o);
    return error;
}

/* Side table entries owned by the instructions of code before offset (in the module). */
uint32_t wm_reg_sides_before(const WmModule* m, const WmCode* code, uint32_t offset)
{
    uint32_t count = 0;
    for (const uint8_t* p = code->body; p <= code->end && (uint32_t)(p - m->bytes) < offset;)
    {
        uint32_t cells, sides;
        p = step(code, p, &cells, &sides);
        count += sides;
    }
    return count;
}

/* The function's side table entries, from 0, in its tail. */
static int reg_side_make(WmModule* m, WmCode* code)
{
    WmEngine* engine = wm_engine_of_module(m);
    WmTail* tail = (WmTail*)wm_engine_calloc(engine, 1, sizeof(WmTail));
    int result;
    if (!tail)
        return E_MEMORY_IN(wm_engine_of_module(m));
    /* Its entries kept in the module's table (wm_fast_predecode): used there. */
    if (code->unchecked)
        tail->side = m->side + code->side;
    else if ((result = wm_code_side(m, (uint32_t)(code - m->codes), &tail->side)))
    {
        wm_free(tail);
        return result;
    }
    /* A function without branches has no entries: one all the same, so a frame in place never has st NULL (a caller of the register loop). */
    if (!tail->side && !(tail->side = (WmSide*)wm_engine_calloc(engine, 1, sizeof(WmSide))))
    {
        wm_free(tail);
        return E_MEMORY_IN(wm_engine_of_module(m));
    }
    code->tail = tail;
    return 0;
}

int wm_reg_side(WmModule* m, WmCode* code, WmTail** out)
{
    int result = 0;
    ++code->pinned;
    /* The heap refused: again while the code cache can let something go, as wm_code_make does for records. */
    while (!code->tail && (result = reg_side_make(m, code)) && result == -WM_ENOMEM && wm_code_drop_one_in(wm_engine_of_module(m)))
        ;
    --code->pinned;
    *out = code->tail;
    return result;
}

void wm_reg_tail_free(WmCode* code)
{
    if (!code->tail)
        return;
    /* Entries in the module's table are the module's. */
    if (!code->unchecked)
        wm_free(code->tail->side);
    wm_free(code->tail);
    code->tail = NULL;
}

/* Reading the records' map (reg_map): byte at of the cells after the records. */
static uint32_t place_byte(const WmCell* map, uint32_t at) { return (map[at >> 2].u32 >> (8u * (at & 3u))) & 0xFFu; }

static uint32_t place_u16(const WmCell* map, uint32_t at) { return place_byte(map, at) | place_byte(map, at + 1u) << 8; }

static uint32_t place_leb(const WmCell* map, uint32_t* at)
{
    uint32_t value = 0, byte, shift = 0;
    do
    {
        byte = place_byte(map, (*at)++);
        value |= (byte & 0x7Fu) << shift;
        shift += 7;
    } while (byte & 0x80u);
    return value;
}

/* Where a reading of the map stands: the next place's number and its first byte. */
typedef struct
{
    const WmCell* map;
    uint32_t count, i, at;
} PlaceRead;

/* The next place into out (which holds the one before it, unless it starts a checkpoint): 0 past the last. */
static int place_next(const WmModule* m, const WmCode* code, PlaceRead* r, WmPlace* out)
{
    uint32_t step;
    if (r->i == r->count)
        return 0;
    if (r->i % REG_MAP_EVERY == 0)
    {
        uint32_t c = 4u + 8u * (r->i / REG_MAP_EVERY);
        out->offset = (uint32_t)(code->body - m->bytes) + place_u16(r->map, c);
        out->cell = place_u16(r->map, c + 2u);
        out->sides = place_u16(r->map, c + 4u);
    }
    ++r->i;
    step = place_leb(r->map, &r->at);
    out->offset += step >> 1;
    out->charge = (uint8_t)(step & 1u);
    out->cell += place_leb(r->map, &r->at);
    out->sides += place_leb(r->map, &r->at);
    out->top = place_leb(r->map, &r->at);
    return 1;
}

/*
 * The first place whose cell (by_cell) or offset is at least key: 1, or 0
 * when there is none. By halves over the checkpoints, then in steps from
 * the last one below key; r goes on after it.
 */
static int place_seek(const WmModule* m, const WmCode* code, int by_cell, uint32_t key, PlaceRead* r, WmPlace* out)
{
    uint32_t checkpoints, body = (uint32_t)(code->body - m->bytes), low = 0, high;
    r->map = code->records + code->records[code->record_cells - 1u].u32;
    r->count = place_u16(r->map, 0);
    high = checkpoints = place_u16(r->map, 2);
    while (low < high)
    {
        uint32_t mid = low + (high - low) / 2u, c = 4u + 8u * mid;
        if ((by_cell ? place_u16(r->map, c + 2u) : body + place_u16(r->map, c)) < key)
            low = mid + 1u;
        else
            high = mid;
    }
    low = low ? low - 1u : 0;
    r->i = low * REG_MAP_EVERY;
    r->at = 4u + 8u * checkpoints + place_u16(r->map, 4u + 8u * low + 6u);
    /* From a checkpoint, which sets all that steps. */
    out->offset = out->cell = out->sides = 0;
    while (place_next(m, code, r, out))
        if ((by_cell ? out->cell : out->offset) >= key)
            return 1;
    return 0;
}

/* The place after out into next (offset UINT32_MAX: none), r at out. */
static void place_after(const WmModule* m, const WmCode* code, PlaceRead* r, const WmPlace* out, WmPlace* next)
{
    *next = *out;
    if (!place_next(m, code, r, next))
        next->offset = UINT32_MAX;
}

int wm_place_at_cell(const WmModule* m, const WmCode* code, uint32_t cell, WmPlace* out, WmPlace* next)
{
    PlaceRead r;
    if (!place_seek(m, code, 1, cell, &r, out))
        return 0;
    /* A segment's SEG: a call or return at its first instruction comes after it. */
    while (out->cell == cell && out->charge)
        if (!place_next(m, code, &r, out))
            return 0;
    if (out->cell != cell)
        return 0;
    if (next)
        place_after(m, code, &r, out, next);
    return 1;
}

int wm_place_near(const WmModule* m, const WmCode* code, uint32_t offset, WmPlace* out, WmPlace* next)
{
    PlaceRead r;
    WmPlace at;
    if (!place_seek(m, code, 0, offset, &r, &at))
    {
        if (next)
            next->offset = UINT32_MAX;
        return 0;
    }
    if (at.offset == offset)
    {
        *out = at;
        if (next)
            place_after(m, code, &r, &at, next);
        return 1;
    }
    if (next)
        *next = at;
    return 0;
}

/*
 * The stack machine's frame at the access whose record is at cell: what was
 * pending there goes into its slots, and the access's offset and the
 * stack's top (fp-relative) come back. The function is translated again.
 */
static int reg_stack_at(WmModule* m, WmCode* code, uint32_t cell, uint32_t* fp, uint32_t* offset, uint32_t* top)
{
    WmEngine* engine = wm_engine_of_module(m);
    RegFind* find = (RegFind*)wm_engine_calloc(engine, 1, sizeof(RegFind));
    int result;
    uint32_t index = (uint32_t)(code - m->codes);
    const WmType* type = &m->types[m->func_types[m->func_imports + index]];
    if (!find)
        return E_MEMORY_IN(wm_engine_of_module(m));
    find->cell = cell;
    result = reg_translate(engine, m, code, code->tail->side, find, 0);
    if (!result && !find->found)
        result = WM_FAIL_IN(wm_engine_of_module(m), NO_ACCESS_AT_STOP);
    if (!result)
    {
        for (uint32_t i = 0; i < find->pending; ++i)
            if (find->pend[i].kind != P_SLOT)
                fp[find->pend[i].slot] = find->pend[i].kind == P_CONST ? find->pend[i].value : fp[find->pend[i].value];
        *offset = find->offset;
        *top = type->param_slots + code->local_slots + find->height;
    }
    wm_free(find);
    return result;
}

int wm_reg_stack_at(WmModule* m, WmCode* code, uint32_t cell, uint32_t* fp, uint32_t* offset, uint32_t* top)
{
    int result;
    ++code->pinned;
    while ((result = reg_stack_at(m, code, cell, fp, offset, top)) && result == -WM_ENOMEM &&
           wm_code_drop_one_in(wm_engine_of_module(m)))
        ;
    --code->pinned;
    return result;
}


/*
 * Predecoding only speeds the module up. Whether every function can be
 * predecoded is found when the first instance has its memory: each one is
 * translated once, its records counted and not kept (code->cells; other
 * modules' records go if there is no room for the translation), and the
 * side table goes too. The records the module then
 * runs on are made at each function's first call, from its side table
 * entries made again (wm_code_side), and come and go with the code cache
 * (wm_code.c). A module that cannot be predecoded, or without the memory to
 * try, runs in place. Reached through the module's engine (decision 29).
 */
void wm_fast_predecode(WmModule* m)
{
    int predecoded = 0;
    uint32_t defined = m->func_count - m->func_imports;
    if (m->predecode_tried)
        return;
    m->predecode_tried = 1;
    /* A code image was made from these functions: they can be (wm_code_image_map checked it). */
    for (uint32_t i = 0; !predecoded && !m->image && i < defined; ++i)
    {
        predecoded = wm_code_make(m, &m->codes[i], m->side + m->codes[i].side, 0);
        /* No room for its records now: the function's, not the module's; it runs in place while they find none (decision 21). */
        if (predecoded == -WM_ENOMEM)
            m->codes[i].unchecked = 1, predecoded = 0;
    }
    m->predecode_result = predecoded;
    if (!predecoded)
    {
        /*
         * Records are made again from the function's entries, made again too
         * (wm_code_side): only their count stays. A function without room
         * for its records keeps its entries here instead, counted from its
         * own first as wm_code_side gives them, so it runs in place, and its
         * records are made, with no heap for them (decision 21).
         */
        int kept = 0;
        for (uint32_t i = 0; i < defined; ++i)
            if (m->codes[i].unchecked)
            {
                uint32_t end = i + 1u < defined ? m->codes[i + 1u].side : m->side_count;
                for (uint32_t s = m->codes[i].side; s < end; ++s)
                    m->side[s].st = (wm_side_t)(m->side[s].st - m->codes[i].side);
                kept = 1;
            }
        if (!kept)
        {
            wm_free(m->side);
            m->side = NULL;
        }
        wm_code_add_module(m);
    }
}

/* Settled once, before the first instance: predecoded when the register loop was added by then, in place for good if not. */
void wm_module_predecode(WmModule* m)
{
    const WmFast* fast = wm_engine_of_module(m)->fast;
    if (fast)
        fast->predecode(m);
    else if (!m->predecode_tried)
    {
        m->predecode_tried = 1;
        m->predecode_result = WM_FAIL_IN(wm_engine_of_module(m), FAST_NOT_LISTED);
    }
}

#endif
