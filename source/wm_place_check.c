/*
 * A function checked as WebAssembly says, for the loop in place: the types on
 * the operand stack at every instruction, and on the way the side table, a line
 * for every branch. The same reading, up to a place and keeping nothing, says
 * what is on the stack there (wm_place_stand).
 */
#include "wm_place.h"

#define UNKNOWN 0x00
/*
 * Where the program is trusted, every value takes one slot and no snapshot asks which are references, types say nothing: only how high the
 * stack is counts. Then no types are kept, every type popped is UNKNOWN, and val_count and height stay unused.
 */
#define TYPES (WM_HAS_VALIDATION || ANY_WIDE || (WM_HAS_REF_TYPES && WM_HAS_SNAPSHOTS))

/* An invalid program: refused with validation, trusted without it. */
#if WM_HAS_VALIDATION
#define REJECT(c, NAME) refuse(c, WM_REASON_##NAME)
#else
#define REJECT(c, NAME) ((void)0)
#endif
#define FAIL(c, NAME) refuse(c, WM_REASON_##NAME)

/* The numeric instructions' types, from their lines in wm_defs.def. */
const uint8_t WM_ROM wm_numeric[128] = {
#define WM_WASM_NUM(OP, NAME, name, OPERAND, ARITY, RESULT) \
    [(OP) - WM_OP_I32_EQZ] = WM_NUM_##OPERAND | ((ARITY) == 2 ? WM_NUM_BINARY : 0u) | (WM_NUM_##RESULT << 3),
#include "wm_defs.def"
};
static const uint8_t WM_ROM VALUE_TYPES[4] = {WM_I32, WM_I64, WM_F32, WM_F64};
/* Memory accesses 0x28-0x3E: bits 0-1 the natural alignment, 2-3 the value's type, 4 a store. */
static const uint8_t WM_ROM ACCESS_TYPES[WM_OP_I64_STORE32 - WM_OP_I32_LOAD + 1] = {
#define WM_WASM_ACCESS(OP, NAME, name, VALUE, SIZE, STORE, SIGNED) [(OP) - WM_OP_I32_LOAD] = (SIZE) | (WM_NUM_##VALUE << 2) | ((STORE) << 4),
#include "wm_defs.def"
};

/* The last entry of a list of entries that wait for a block's end, linked through pc; and the most entries a function has. */
#define NO_ENTRY 0xFFFFu

typedef struct Block
{
    const uint8_t* params;
    const uint8_t* results;
    wm_count_t param_count;
    wm_count_t result_count;
    wm_place_t loop_pc;
    /* Operands under it, and their slots. */
    uint16_t height;
    uint16_t slots;
    uint16_t loop_st;
    /* Entries waiting for its end; an if's, for its else. */
    uint16_t pending;
    uint16_t if_entry;
    uint8_t kind;
    uint8_t dead;
} Block;

/* Whether what is found is kept: else a function is only looked at again (wm_place_stand). */
#if WM_HAS_SNAPSHOTS
#define KEPT(c) ((c)->made != NULL)
#else
#define KEPT(c) 1
#endif

typedef struct Check
{
    const WmModule* m;
    WmReader* r;
    const WmDeclared* said;
    /* Types of the operands and of the locals; blocks, the innermost at top. */
    uint8_t* vals;
    Block* blocks;
    Block* top;
    uint8_t* locals;
    wm_count_t val_count, val_room, block_count, block_room, local_count;
    wm_count_t slots, max_slots;
    /* The side table and this function's first entry; NULL: checked again, nothing is kept. st: its entries so far. */
    WmPlaceCode* made;
    wm_count_t side_room;
    wm_count_t st;
    /* Checking again: up to here (NULL: all), and whether that was reached; the slots its frame has after the parameters (WM_NEAR), and all under the operands; who is told of calls. */
    const uint8_t* stop;
    uint8_t stopped;
    uint8_t near;
    uint32_t frame;
    WmCallNote* calls;
    void* context;
    int said_so;
} Check;

static WM_NOINLINE void refuse(Check* c, uint8_t reason) { wm_read_fail(c->r, reason); }
static uint32_t number(Check* c) { return wm_read_leb(c->r, 32u, 0); }
static int is_ref(uint8_t t) { return WM_HAS_REF_TYPES && (t == WM_FUNCREF || t == WM_EXTERNREF); }

/* Twice the room when count has reached it. */
static WM_NOINLINE int grown(Check* c, void* array, wm_count_t count, wm_count_t* room, uint8_t first, uint8_t size)
{
    void** at = (void**)array;
    void* more;
    wm_count_t want = *room ? (wm_count_t)(*room * 2u) : first;
    if (count < *room)
        return 1;
    if (!(more = wm_module_realloc(c->m, *at, (size_t)want * size)))
    {
        FAIL(c, OUT_OF_MEMORY);
        return 0;
    }
    *at = more;
    *room = want;
    return 1;
}

static WM_NOINLINE void push(Check* c, uint8_t type)
{
    if (is_ref(type) && KEPT(c))
        ((WmModule*)(uintptr_t)c->m)->stack_refs = 1;
    if (TYPES)
    {
        if (c->r->error || !grown(c, &c->vals, c->val_count, &c->val_room, 8u, 1))
            return;
        c->vals[c->val_count++] = type;
    }
    c->slots = (wm_count_t)(c->slots + SLOTS_OF(type));
    if (c->slots > c->max_slots)
        c->max_slots = c->slots;
    if (c->slots > WM_FRAME_MOST)
        FAIL(c, FUNCTION_TOO_LARGE);
}

static WM_NOINLINE uint8_t pop(Check* c)
{
    const Block* b = c->top;
    uint8_t type = UNKNOWN;
    WM_ASSERT(b); /* a function is a block itself */
    if (TYPES ? c->val_count == b->height : c->slots == b->slots)
    {
        if (!b->dead)
            REJECT(c, TYPE_MISMATCH);
        return UNKNOWN;
    }
    if (TYPES)
        type = c->vals[--c->val_count];
    c->slots = (wm_count_t)(c->slots - SLOTS_OF(type));
    return type;
}

static WM_NOINLINE uint8_t pop_as(Check* c, uint8_t expected)
{
    uint8_t type = pop(c);
    if (type != expected && type != UNKNOWN && expected != UNKNOWN)
        REJECT(c, TYPE_MISMATCH);
    return type;
}

static void pop_all(Check* c, const uint8_t* types, uint32_t count)
{
    while (count-- > 0)
        pop_as(c, WM_RD8(types + count));
}

static void push_all(Check* c, const uint8_t* types, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        push(c, WM_RD8(types + i));
}

static WM_NOINLINE void die(Check* c)
{
    Block* b = c->top;
    WM_ASSERT(b);
    c->val_count = b->height;
    c->slots = b->slots;
    b->dead = 1;
}

/* A block begins; its parameters are popped and pushed again as its own. */
static Block* open_block(Check* c, uint8_t kind, const Block* type)
{
    Block* b;
    pop_all(c, type->params, type->param_count);
    if (c->r->error || !grown(c, &c->blocks, c->block_count, &c->block_room, 4u, sizeof(Block)))
        return NULL;
    c->top = b = &c->blocks[c->block_count++];
    *b = *type;
    b->kind = kind;
    b->dead = 0;
    b->height = (uint16_t)c->val_count;
    b->slots = (uint16_t)c->slots;
    b->pending = b->if_entry = NO_ENTRY;
    push_all(c, b->params, b->param_count);
    return b;
}

static WM_NOINLINE WmSide* entry(Check* c, wm_count_t st) { return &c->made->side[c->made->side_count - c->st + st]; }

/* One more entry of the side table: its number in the function, or NO_ENTRY with the error set. */
static WM_NOINLINE uint16_t new_entry(Check* c, wm_count_t keep)
{
    WmSide* e;
    if (c->st >= NO_ENTRY - 1u)
        FAIL(c, FUNCTION_TOO_LARGE);
    if (c->r->error)
        return NO_ENTRY;
    if (KEPT(c))
    {
        if (!grown(c, &c->made->side, c->made->side_count, &c->side_room, 16u, sizeof(WmSide)))
            return NO_ENTRY;
        e = &c->made->side[c->made->side_count++];
        memset(e, 0, sizeof(*e));
        e->keep = (uint16_t)keep;
    }
    return (uint16_t)c->st++;
}

static WM_NOINLINE void lead(Check* c, wm_count_t st, uint32_t pc, wm_count_t to)
{
    if (KEPT(c))
    {
        WmSide* e = entry(c, st);
        e->pc = (wm_place_t)pc;
        e->st = (uint16_t)to;
    }
}

static const uint8_t* label_types(const Block* b, uint32_t* count)
{
    *count = b->kind == WM_OP_LOOP ? b->param_count : b->result_count;
    return b->kind == WM_OP_LOOP ? b->params : b->results;
}

static Block* label(Check* c, uint32_t depth)
{
    if (depth < c->block_count)
        return c->top - depth;
    FAIL(c, UNKNOWN_LABEL);
    return NULL;
}

/* A branch to b, with so many slots in use as it is taken. */
static void branch(Check* c, Block* b, wm_count_t slots_now)
{
    WmSide* e;
    uint32_t count;
    wm_count_t keep = 0;
    const uint8_t* types = label_types(b, &count);
    uint16_t st;
    for (uint32_t i = 0; i < count; ++i)
        keep = (wm_count_t)(keep + SLOTS_OF(WM_RD8(types + i)));
    st = new_entry(c, keep);
    if (st == NO_ENTRY || !KEPT(c))
        return;
    e = entry(c, st);
    keep = (wm_count_t)(keep + b->slots);
    e->drop = (uint16_t)(slots_now >= keep ? slots_now - keep : 0);
    e->pc = b->loop_pc;
    e->st = b->loop_st;
    if (b->kind != WM_OP_LOOP)
    {
        e->pc = b->pending;
        b->pending = st;
    }
}

/* A block type: no values, one value type, or a function type by index. */
static void read_block_type(Check* c, Block* out)
{
    WmReader* r = c->r;
    uint32_t index;
    memset(out, 0, sizeof(*out));
    if (r->p < r->end && WM_RD8(r->p) == 0x40u)
    {
        ++r->p;
        return;
    }
    if (r->p < r->end && WM_RD8(r->p) >= 0x40u && WM_RD8(r->p) < 0x80u)
    {
        out->results = r->p;
        out->result_count = 1;
        (void)wm_read_value_type(r);
        return;
    }
    index = wm_read_leb(r, 33u, 1);
    if (r->error)
        return;
    if (index >= c->m->type_count)
    {
        FAIL(c, UNKNOWN_TYPE);
        return;
    }
    out->params = c->m->types[index].params;
    out->param_count = c->m->types[index].param_count;
    out->results = c->m->types[index].results;
    out->result_count = c->m->types[index].result_count;
}

static void need_memory(Check* c)
{
    if (!c->m->memory_count)
        FAIL(c, UNKNOWN_MEMORY);
}

static void read_zero(Check* c)
{
    if (wm_read_u8(c->r) != 0)
        REJECT(c, ZERO_BYTE_EXPECTED);
}

/* A numeric instruction by its wm_numeric byte: its operands popped, its result pushed. */
static void numeric(Check* c, uint8_t d)
{
    uint8_t operand = TYPES ? WM_ROM8(VALUE_TYPES + (d & 3u)) : UNKNOWN;
    if ((!WM_HAS_FLOAT && (d & 2u || d >> 4 & 1u)) || (!WM_HAS_I64 && ((d & 3u) == WM_NUM_I64 || (d >> 3 & 3u) == WM_NUM_I64)))
    {
        refuse(c, !WM_HAS_FLOAT && (d & 2u || d >> 4 & 1u) ? WM_REASON_NO_FLOAT : WM_REASON_NO_I64);
        return;
    }
    if (d & WM_NUM_BINARY)
        pop_as(c, operand);
    if (!TYPES)
        return; /* one goes, one comes */
    pop_as(c, operand);
    push(c, WM_ROM8(VALUE_TYPES + (d >> 3 & 3u)));
}

/* A type this build may not have: its reason when it does not. */
static uint8_t supported(Check* c, uint8_t type)
{
    if (!WM_HAS_FLOAT && (type == WM_F32 || type == WM_F64))
        FAIL(c, NO_FLOAT);
    if (!WM_HAS_I64 && type == WM_I64)
        FAIL(c, NO_I64);
    if (!WM_HAS_REF_TYPES && is_ref(type))
        FAIL(c, NO_REF_TYPES);
    return type;
}

static uint8_t read_table(Check* c)
{
    uint32_t table = number(c);
    if (table < c->m->table_count)
        return c->m->tables[table].type;
    FAIL(c, UNKNOWN_TABLE);
    return UNKNOWN;
}

static uint32_t read_func(Check* c)
{
    uint32_t index = number(c);
    if (index >= c->m->func_count)
        FAIL(c, UNKNOWN_FUNCTION);
    return c->r->error ? 0 : index;
}

/* The instructions after 0xFC. */
static void misc(Check* c)
{
    const WmModule* m = c->m;
    uint32_t op = number(c), a;
    uint8_t t, three = 1;
    if (op <= 7u)
    {
        numeric(c, (uint8_t)((op & 2u ? WM_NUM_F64 : WM_NUM_F32) | (op >= 4u ? WM_NUM_WIDE : 0)));
        return;
    }
    if (!WM_HAS_REF_TYPES && op >= WM_FC_TABLE_INIT)
    {
        FAIL(c, NO_REF_TYPES);
        return;
    }
    switch (op)
    {
        case WM_FC_MEMORY_INIT:
        case WM_FC_DATA_DROP:
            a = number(c);
            if (op == WM_FC_MEMORY_INIT)
            {
                read_zero(c);
                need_memory(c);
            }
            if (!c->said->has_data_count)
                REJECT(c, DATA_COUNT_REQUIRED);
            if (a >= c->said->data_count)
                FAIL(c, UNKNOWN_DATA_SEGMENT);
            three = op == WM_FC_MEMORY_INIT;
            break;
        case WM_FC_MEMORY_COPY:
            read_zero(c);
            /* fall through */
        case WM_FC_MEMORY_FILL:
            read_zero(c);
            need_memory(c);
            break;
        case WM_FC_TABLE_INIT:
        case WM_FC_ELEM_DROP:
            a = number(c);
            three = op == WM_FC_TABLE_INIT;
            t = three ? read_table(c) : UNKNOWN;
            if (a >= m->elem_count)
                FAIL(c, UNKNOWN_ELEM_SEGMENT);
            else if (three && !c->r->error && m->elems[a].type != t)
                REJECT(c, TYPE_MISMATCH);
            break;
        case WM_FC_TABLE_COPY:
            t = read_table(c);
            if (t != read_table(c))
                REJECT(c, TYPE_MISMATCH);
            break;
        case WM_FC_TABLE_GROW:
            t = read_table(c);
            pop_as(c, WM_I32);
            pop_as(c, t);
            push(c, WM_I32);
            return;
        case WM_FC_TABLE_SIZE:
            (void)read_table(c);
            push(c, WM_I32);
            return;
        case WM_FC_TABLE_FILL:
            t = read_table(c);
            pop_as(c, WM_I32);
            pop_as(c, t);
            pop_as(c, WM_I32);
            return;
        default: FAIL(c, ILLEGAL_OPCODE); return;
    }
    /* The copy, fill and init forms take three i32s. */
    for (; three && three <= 3u; ++three)
        pop_as(c, WM_I32);
}

/* The labels of a br_table: an entry each, the default last. */
static void branches(Check* c)
{
    uint32_t count = number(c), arity = WM_NONE, slots_now;
    pop_as(c, WM_I32);
    slots_now = c->slots;
    for (uint32_t i = 0; i <= count && !c->r->error; ++i)
    {
        Block* to = label(c, number(c));
        uint32_t n;
        if (!to)
            break;
        branch(c, to, slots_now);
        if (WM_HAS_VALIDATION)
        {
            const uint8_t* types = label_types(to, &n);
            /* Checked against the stack, which stays as it was: what lies above a block's floor, any type below it where no code comes. */
            const Block* b = c->top;
            if (arity != WM_NONE && n != arity)
                REJECT(c, TYPE_MISMATCH);
            arity = n;
            for (uint32_t k = 0; k < n; ++k)
            {
                uint8_t want = WM_RD8(types + n - 1u - k);
                if (c->val_count - b->height <= k)
                {
                    if (!b->dead)
                        REJECT(c, TYPE_MISMATCH);
                    break;
                }
                if (c->vals[c->val_count - 1u - k] != want && c->vals[c->val_count - 1u - k] != UNKNOWN)
                    REJECT(c, TYPE_MISMATCH);
            }
        }
    }
    die(c);
}

static void call(Check* c, uint8_t op)
{
    const WmModule* m = c->m;
    WmCalling told = {0, 0, WM_NONE, 0};
    const WmType* callee;
    if (op == WM_OP_CALL)
    {
        told.func = read_func(c);
        told.type = m->func_types[told.func];
    }
    else
    {
        uint8_t t;
        told.type = number(c);
        t = read_table(c);
        if (told.type >= m->type_count)
            FAIL(c, UNKNOWN_TYPE);
        if (t != WM_FUNCREF)
            REJECT(c, TYPE_MISMATCH);
        if (!c->r->error)
            pop_as(c, WM_I32);
    }
    if (c->r->error)
        return;
    callee = &m->types[told.type];
    if (!KEPT(c) && c->calls)
    {
        told.after = (uint32_t)(c->r->p - m->bytes);
        told.base = c->frame + c->slots - callee->param_slots;
        told.type = callee->canon;
        c->said_so = c->calls(c->context, &told);
    }
    pop_all(c, callee->params, callee->param_count);
    push_all(c, callee->results, callee->result_count);
}

static void variable(Check* c, uint8_t op)
{
    const WmModule* m = c->m;
    uint32_t index = number(c);
    uint8_t type;
    if (op >= WM_OP_GLOBAL_GET)
    {
        if (index >= m->global_count)
        {
            FAIL(c, UNKNOWN_GLOBAL);
            return;
        }
        if (op == WM_OP_GLOBAL_SET && !m->globals[index].mutable_)
            REJECT(c, GLOBAL_IS_IMMUTABLE);
        type = m->globals[index].type;
    }
    else if (index >= c->local_count)
    {
        FAIL(c, UNKNOWN_LOCAL);
        return;
    }
    else
        type = TYPES ? c->locals[index] : UNKNOWN;
    if (op != WM_OP_LOCAL_GET && op != WM_OP_GLOBAL_GET)
        pop_as(c, type);
    if (op != WM_OP_LOCAL_SET && op != WM_OP_GLOBAL_SET)
        push(c, type);
}

/* A block's end: what waited for it leads here. */
static void close_block(Check* c, const uint8_t* at)
{
    Block b = *c->top;
    uint32_t here = (uint32_t)(at - c->m->bytes);
    if (b.kind == WM_OP_IF && !wm_types_equal(b.params, b.param_count, b.results, b.result_count))
        REJECT(c, TYPE_MISMATCH);
    pop_all(c, b.results, b.result_count);
    if (c->val_count != b.height)
        REJECT(c, TYPE_MISMATCH);
    if (b.if_entry != NO_ENTRY)
        lead(c, b.if_entry, here, c->st);
    while (KEPT(c) && b.pending != NO_ENTRY)
    {
        uint16_t next = (uint16_t)entry(c, b.pending)->pc;
        lead(c, b.pending, here, c->st);
        b.pending = next;
    }
    --c->top;
    if (--c->block_count)
        push_all(c, b.results, b.result_count);
}

static void body(Check* c, const WmType* type)
{
    WmReader* r = c->r;
    Block whole = {.results = type->results, .result_count = type->result_count};
    (void)open_block(c, WM_OP_END, &whole);
    while (c->block_count && !r->error && (KEPT(c) || !c->said_so))
    {
        const uint8_t* at = r->p;
        Block* b = c->top;
        Block inner;
        uint8_t op, t;
        if (!KEPT(c) && c->stop && at >= c->stop)
        {
            /* A branch lands on its block's end, reached or not by the code before it: there the stack is the block's and its results. */
            c->stopped = at == c->stop && (!b->dead || WM_RD8(at) == WM_OP_END);
            if (c->stopped && WM_RD8(at) == WM_OP_END)
            {
                c->val_count = b->height;
                c->slots = b->slots;
                push_all(c, b->results, b->result_count);
            }
            return;
        }
        op = wm_read_u8(r);
        if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S)
        {
            numeric(c, WM_ROM8(wm_numeric + (op - WM_FIRST_NUMERIC)));
            continue;
        }
        if (op >= WM_OP_I32_LOAD && op <= WM_OP_I64_STORE32)
        {
            uint8_t d = WM_ROM8(ACCESS_TYPES + (op - WM_FIRST_ACCESS));
            t = supported(c, WM_ROM8(VALUE_TYPES + (d >> 2 & 3u)));
            if (number(c) > (d & 3u))
                REJECT(c, ALIGNMENT_LARGER_THAN_NATURAL);
            (void)number(c);
            need_memory(c);
            if (d & 0x10u)
                pop_as(c, t);
            pop_as(c, WM_I32);
            if (!(d & 0x10u))
                push(c, t);
            continue;
        }
        if (!WM_HAS_REF_TYPES && (op == WM_OP_TABLE_GET || op == WM_OP_TABLE_SET || (op >= WM_OP_REF_NULL && op <= WM_OP_REF_FUNC)))
        {
            FAIL(c, NO_REF_TYPES);
            continue;
        }
        switch (op)
        {
            case WM_OP_UNREACHABLE: die(c); break;
            case WM_OP_NOP: break;
            case WM_OP_BLOCK:
            case WM_OP_LOOP:
            case WM_OP_IF:
                read_block_type(c, &inner);
                if (op == WM_OP_IF)
                    pop_as(c, WM_I32);
                if (!(b = open_block(c, op, &inner)))
                    break;
                b->loop_pc = (wm_place_t)(r->p - c->m->bytes);
                b->loop_st = (uint16_t)c->st;
                if (op == WM_OP_IF)
                    b->if_entry = new_entry(c, 0);
                break;
            case WM_OP_ELSE:
            {
                uint16_t st;
                if (b->kind != WM_OP_IF)
                {
                    FAIL(c, ELSE_WITHOUT_IF);
                    break;
                }
                pop_all(c, b->results, b->result_count);
                if (c->val_count != b->height)
                    REJECT(c, TYPE_MISMATCH);
                if ((st = new_entry(c, 0)) == NO_ENTRY)
                    break;
                /* The false way in starts after the else and its own entry. */
                lead(c, b->if_entry, (uint32_t)(r->p - c->m->bytes), c->st);
                lead(c, st, b->pending, 0);
                b->pending = st;
                b->if_entry = NO_ENTRY;
                b->kind = WM_OP_ELSE;
                b->dead = 0;
                c->val_count = b->height;
                c->slots = b->slots;
                push_all(c, b->params, b->param_count);
                break;
            }
            case WM_OP_END: close_block(c, at); break;
            case WM_OP_BR:
            case WM_OP_BR_IF:
            {
                uint32_t count;
                const uint8_t* types;
                b = label(c, number(c));
                if (op == WM_OP_BR_IF)
                    pop_as(c, WM_I32);
                if (!b)
                    break;
                branch(c, b, c->slots);
                types = label_types(b, &count);
                pop_all(c, types, count);
                if (op == WM_OP_BR)
                    die(c);
                else
                    push_all(c, types, count);
                break;
            }
            case WM_OP_BR_TABLE: branches(c); break;
            case WM_OP_RETURN:
                pop_all(c, type->results, type->result_count);
                die(c);
                break;
            case WM_OP_CALL:
            case WM_OP_CALL_INDIRECT: call(c, op); break;
            case WM_OP_DROP: (void)new_entry(c, SLOTS_OF(pop(c))); break;
            case WM_OP_SELECT:
                pop_as(c, WM_I32);
                t = pop(c);
                {
                    uint8_t u = pop(c);
                    if (is_ref(t) || is_ref(u) || (t != u && t != UNKNOWN && u != UNKNOWN))
                        REJECT(c, TYPE_MISMATCH);
                    t = t == UNKNOWN ? u : t;
                }
                (void)new_entry(c, SLOTS_OF(t));
                push(c, t);
                break;
            case WM_OP_SELECT_T:
                if (number(c) != 1u)
                    REJECT(c, INVALID_RESULT_ARITY);
                t = wm_read_value_type(r);
                pop_as(c, WM_I32);
                pop_as(c, t);
                pop_as(c, t);
                push(c, t);
                break;
            case WM_OP_LOCAL_GET:
            case WM_OP_LOCAL_SET:
            case WM_OP_LOCAL_TEE:
            case WM_OP_GLOBAL_GET:
            case WM_OP_GLOBAL_SET: variable(c, op); break;
            case WM_OP_TABLE_GET:
                t = read_table(c);
                pop_as(c, WM_I32);
                push(c, t);
                break;
            case WM_OP_TABLE_SET:
                t = read_table(c);
                pop_as(c, t);
                pop_as(c, WM_I32);
                break;
            case WM_OP_MEMORY_SIZE:
            case WM_OP_MEMORY_GROW:
                read_zero(c);
                need_memory(c);
                if (op == WM_OP_MEMORY_GROW)
                    pop_as(c, WM_I32);
                push(c, WM_I32);
                break;
            case WM_OP_I32_CONST:
                (void)wm_read_leb(r, 32u, 1);
                push(c, WM_I32);
                break;
            case WM_OP_I64_CONST:
                (void)wm_read_leb(r, 64u, 1);
                push(c, supported(c, WM_I64));
                break;
            case WM_OP_F32_CONST:
            case WM_OP_F64_CONST:
                for (t = op == WM_OP_F32_CONST ? 4u : 8u; t; --t)
                    (void)wm_read_u8(r);
                push(c, supported(c, op == WM_OP_F32_CONST ? WM_F32 : WM_F64));
                break;
            case WM_OP_REF_NULL:
                t = wm_read_u8(r);
                if (!is_ref(t))
                    FAIL(c, REFERENCE_TYPE);
                push(c, t);
                break;
            case WM_OP_REF_IS_NULL:
                t = pop(c);
                if (t != UNKNOWN && !is_ref(t))
                    REJECT(c, TYPE_MISMATCH);
                push(c, WM_I32);
                break;
            case WM_OP_REF_FUNC:
            {
                uint32_t f = read_func(c);
                if (KEPT(c) && !c->r->error && !(c->said->bits && c->said->bits[f / 8u] & 1u << f % 8u))
                    REJECT(c, UNDECLARED_FUNCTION_REFERENCE);
                push(c, WM_FUNCREF);
                break;
            }
            case WM_OP_PREFIX_FC: misc(c); break;
            default: FAIL(c, ILLEGAL_OPCODE);
        }
    }
    if ((KEPT(c) || !c->said_so) && r->p != r->end)
        REJECT(c, SECTION_SIZE_MISMATCH);
}

/* A function from its locals on: their types, and where its instructions begin. */
static void function(Check* c, const WmType* type, WmPlaceFunc* f)
{
    WmReader* r = c->r;
    WmReader scan;
    uint32_t groups = number(c), total = type->param_count, k = 0;
    wm_count_t slots = type->param_slots;
    uint8_t wide = 0;
    /* The locals are counted first, then their types are put down. */
    scan = *r;
    for (uint32_t g = 0; g < groups && !r->error; ++g)
    {
        uint32_t count = number(c);
        uint8_t t = wm_read_value_type(r);
        if (count > WM_FRAME_MOST || (slots = (wm_count_t)(slots + (wm_count_t)count * SLOTS_OF(t))) > WM_FRAME_MOST)
            FAIL(c, TOO_MANY_LOCALS);
        total += count;
    }
    if (type->param_slots > WM_FRAME_NEAR)
        FAIL(c, FRAME_TOO_LARGE);
    if (r->error)
        return;
    c->local_count = (wm_count_t)total;
    if (TYPES)
    {
        uint8_t* locals = (uint8_t*)wm_module_realloc(c->m, c->locals, total + 1u);
        if (!locals)
        {
            FAIL(c, OUT_OF_MEMORY);
            return;
        }
        c->locals = locals;
        for (; k < type->param_count; ++k)
            locals[k] = WM_RD8(type->params + k);
        for (uint32_t g = 0; g < groups; ++g)
        {
            uint32_t count = wm_read_leb(&scan, 32u, 0);
            memset(locals + k, wm_read_u8(&scan), count);
            k += count;
        }
        for (k = 0; k < total; ++k)
        {
            wide |= SLOTS_OF(locals[k]) != 1u;
            if (is_ref(locals[k]) && KEPT(c))
                ((WmModule*)(uintptr_t)c->m)->stack_refs = 1;
        }
    }
    c->frame = slots + c->near;
    c->val_count = c->block_count = c->slots = c->max_slots = c->st = 0;
    if (f)
    {
        f->body = (wm_place_t)(r->p - c->m->bytes);
        f->side = (wm_place_t)c->made->side_count;
        f->param_slots = (uint16_t)type->param_slots;
        f->result_slots = (uint16_t)type->result_slots;
    }
    body(c, type);
    if (f)
    {
        const uint8_t near = MAPPED && slots + c->max_slots > WM_FRAME_NEAR ? WM_NEAR : 0;
        f->end = (wm_place_t)(r->p - c->m->bytes - 1);
        f->local_slots = (uint16_t)(near + slots - type->param_slots);
        f->max_stack = (uint16_t)c->max_slots;
        if (near + slots + c->max_slots > WM_FRAME_MOST)
            FAIL(c, FUNCTION_TOO_LARGE);
        if (MAPPED && total && (wide || near))
        {
            uint16_t at = 0;
            if (!(f->locals = (uint16_t*)wm_module_malloc(c->m, total * sizeof(uint16_t))))
            {
                FAIL(c, OUT_OF_MEMORY);
                return;
            }
            WM_ASSERT(c->locals);
            for (k = 0; k < total; ++k)
            {
                const uint8_t n = SLOTS_OF(c->locals[k]);
                if (k == type->param_count)
                    at = (uint16_t)(at + near);
                f->locals[k] = (uint16_t)(at << 1 | (n - 1u));
                at = (uint16_t)(at + n);
            }
        }
    }
}

int wm_place_check(WmModule* m, WmReader* r, const WmDeclared* said)
{
    WmEngine* engine = wm_engine_of_module(m);
    uint16_t count = (uint16_t)(m->func_count - m->func_imports);
    Check c;
    memset(&c, 0, sizeof(c));
    c.m = m;
    c.said = said;
    c.made = WM_PLACE_OF(m);
    /* A return address says where in the module's bytes. */
    if (m->func_count > 0x7FFFu || (!WM_SMALL_PROGRAMS && (size_t)(r->end - m->bytes) > WM_PLACE_MOST))
        return r->error = wm_fail_with_in(engine, WM_REASON_PROGRAM_TOO_BIG);
    if (!(m->entries = (wm_place_t*)wm_module_malloc(m, (count + 1u) * sizeof(wm_place_t))) ||
        !(c.made->funcs = (WmPlaceFunc*)wm_module_calloc(m, count + 1u, sizeof(WmPlaceFunc))))
        return r->error = E_MEMORY_IN(engine);
    for (uint16_t i = 0; i < count && !r->error; ++i)
    {
        uint32_t size = wm_read_leb(r, 32u, 0);
        WmReader one = *r;
        if (!r->error && size > (uint32_t)(r->end - r->p))
            wm_read_fail(r, WM_REASON_UNEXPECTED_END);
        if (r->error)
            break;
        one.end = r->p + size;
        m->entries[i] = (wm_place_t)(r->p - m->bytes);
        c.r = &one;
        function(&c, &m->types[m->func_types[m->func_imports + i]], &c.made->funcs[i]);
        r->p += size;
        r->error = one.error;
    }
    wm_free(c.vals);
    wm_free(c.blocks);
    wm_free(c.locals);
    if (!r->error && c.made->side_count)
    {
        WmSide* fit = (WmSide*)wm_module_realloc(m, c.made->side, (size_t)c.made->side_count * sizeof(WmSide));
        c.made->side = fit ? fit : c.made->side;
    }
    return r->error;
}

#if WM_HAS_SNAPSHOTS
int wm_place_stand(const WmModule* m, uint32_t func, uint32_t pc, WmPlaceStand* out, WmRefNote* refs, WmCallNote* calls, void* context)
{
    const WmPlaceFunc* fn = &WM_PLACE_OF(m)->funcs[func - m->func_imports];
    WmDeclared said = {NULL, 1, m->data_count};
    WmReader r;
    Check c;
    int result;
    memset(&r, 0, sizeof(r));
    r.p = m->bytes + WM_ENTRY(m, func);
    r.end = m->bytes + fn->end + 1u;
#if WM_STORE_BYTES
    r.engine = m->engine;
#endif
    memset(&c, 0, sizeof(c));
    c.m = m;
    c.r = &r;
    c.said = &said;
    c.stop = pc == WM_NONE ? NULL : m->bytes + pc;
    c.near = fn->param_slots + fn->local_slots + fn->max_stack > WM_FRAME_NEAR ? WM_NEAR : 0;
    c.calls = calls;
    c.context = context;
    function(&c, &m->types[m->func_types[func]], NULL);
    result = r.error ? r.error : c.said_so;
    if (!result && c.stop && !c.stopped)
        result = WM_FAIL_IN(wm_engine_of_module(m), SNAPSHOT_MISMATCH);
    if (!result && out)
        out->st = c.st, out->slots = c.frame + c.slots;
    if (TYPES && !result && refs)
    {
        uint32_t slot = 0;
        WM_ASSERT(c.locals && (c.vals || !c.val_count));
        refs(context, WM_NONE);
        for (uint32_t i = 0; i < c.local_count + c.val_count; ++i)
        {
            uint8_t t = i < c.local_count ? c.locals[i] : c.vals[i - c.local_count];
            if (i == m->types[m->func_types[func]].param_count)
                slot += c.near;
            if (t == WM_FUNCREF)
                refs(context, slot);
            slot += SLOTS_OF(t);
        }
    }
    wm_free(c.vals);
    wm_free(c.blocks);
    wm_free(c.locals);
    return result;
}
#endif
