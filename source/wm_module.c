/*
 * Decoding and validation: everything a module needs before it can run;
 * then what a module says of itself (imports, exports, custom sections,
 * function names, the stack its calls need).
 *
 * Errors are sticky: the reader keeps the first one, reads after it give
 * zeros, and the code checks once per section or instruction instead of
 * after every read. Indices are still checked before they are used.
 */
#include "wm_internal.h"

#include <stdlib.h>

#define UNKNOWN 0x00
/* Locals beyond this make a module too big for this interpreter. */
#define MAX_LOCALS 50000u

#define E_EOF WM_REASON_UNEXPECTED_END
#define E_LONG WM_REASON_INTEGER_TOO_LONG
#define E_LARGE WM_REASON_INTEGER_TOO_LARGE
#define E_MISMATCH WM_REASON_TYPE_MISMATCH
#define E_FLOAT WM_REASON_NO_FLOAT
#define E_I64 WM_REASON_NO_I64
#define E_REFS WM_REASON_NO_REF_TYPES
#define E_UNKNOWN_FUNC WM_REASON_UNKNOWN_FUNCTION
#define E_UNKNOWN_TYPE WM_REASON_UNKNOWN_TYPE
#define E_UNKNOWN_TABLE WM_REASON_UNKNOWN_TABLE
#define E_UNKNOWN_MEMORY WM_REASON_UNKNOWN_MEMORY
#define E_UNKNOWN_GLOBAL WM_REASON_UNKNOWN_GLOBAL
#define E_MEMORY_SIZE WM_REASON_MEMORY_SIZE_TOO_LARGE

typedef struct Reader
{
    const uint8_t* p;
    const uint8_t* end;
    int error;
#if WM_STORE_BYTES
    /* The engine of the module read, which keeps the reason of a failure. */
    WmEngine* engine;
#endif
} Reader;

/* A reader's engine: set wherever a reader is made; only WM_STORE_BYTES has one other than the default. */
#if WM_STORE_BYTES
#define READER(p, end, e) {(p), (end), 0, (e)}
#define READER_ENGINE(r) ((r)->engine)
#define READER_IN(r, e) ((r)->engine = (e))
#else
#define READER(p, end, e) {(p), (end), 0}
#define READER_ENGINE(r) (&wm_engine)
#define READER_IN(r, e) ((void)(e))
#endif

/* The first failure of a read: its reason kept (wm_fail_with) only then, so code and reason agree. */
static void fail(Reader* r, uint32_t reason)
{
    if (!r->error && reason)
        r->error = wm_fail_with_in(READER_ENGINE(r), reason);
}

/* The first failure of a read, made elsewhere already (a part read on its own, a build's limit). */
static void fail_as(Reader* r, int error)
{
    if (!r->error)
        r->error = error;
}

/* An invalid program: refused with validation, trusted without it. */
#if WM_HAS_VALIDATION
#define REJECT(r, error) fail((r), (error))
#else
#define REJECT(r, error) ((void)0)
#endif

static uint8_t read_u8(Reader* r)
{
    if (r->p >= r->end)
    {
        fail(r, E_EOF);
        return 0;
    }
    return WM_RD8(r->p++);
}

/*
 * A LEB128 number of the given bits, signed or not: its low 32 bits, sign
 * extended. The encoding is checked in full, also for 33 and 64 bits.
 */
static uint32_t read_leb(Reader* r, uint8_t bits, uint8_t is_signed)
{
    uint32_t value = 0;
    uint8_t max = (uint8_t)((bits + 6u) / 7u);
    for (uint8_t i = 0; i < max; ++i)
    {
        uint8_t byte = read_u8(r);
        uint8_t shift = (uint8_t)(7u * i);
        if (r->error)
            return 0;
        if (shift < 32u)
            value |= (uint32_t)(byte & 0x7Fu) << shift;
        if (byte & 0x80u)
            continue;
        if (i == max - 1u)
        {
            /* The bits past the number must be zero, or copy the sign. */
            uint8_t used = (uint8_t)(bits - shift);
            uint8_t mask = (uint8_t)(0x7Fu & ~((1u << used) - 1u));
            uint8_t want = (is_signed && ((byte >> (used - 1u)) & 1u)) ? mask : 0;
            if ((byte & mask) != want)
                REJECT(r, E_LARGE);
        }
        if (is_signed && (byte & 0x40u) && shift + 7u < 32u)
            value |= ~(uint32_t)0 << (shift + 7u);
        return value;
    }
    fail(r, E_LONG);
    return 0;
}

static uint32_t read_u32(Reader* r) { return read_leb(r, 32u, 0); }

static const uint8_t* skip(Reader* r, uint32_t count)
{
    const uint8_t* start = r->p;
    if ((uint32_t)(r->end - r->p) < count)
    {
        fail(r, E_EOF);
        r->p = r->end;
        return start;
    }
    r->p += count;
    return start;
}

static int valid_utf8(const uint8_t* s, uint32_t length)
{
    uint32_t i = 0;
    while (i < length)
    {
        uint8_t c = WM_RD8(s + i);
        uint8_t extra;
        uint32_t code;
        if (c < 0x80u)
        {
            ++i;
            continue;
        }
        if (c >= 0xC2u && c <= 0xDFu)
            extra = 1, code = c & 0x1Fu;
        else if (c >= 0xE0u && c <= 0xEFu)
            extra = 2, code = c & 0x0Fu;
        else if (c >= 0xF0u && c <= 0xF4u)
            extra = 3, code = c & 0x07u;
        else
            return 0;
        if (length - i <= extra)
            return 0;
        for (uint8_t k = 1; k <= extra; ++k)
        {
            uint8_t next = WM_RD8(s + i + k);
            if ((next & 0xC0u) != 0x80u)
                return 0;
            code = (code << 6) | (next & 0x3Fu);
        }
        /* Overlong forms, surrogates and code points past U+10FFFF. */
        if ((extra == 2u && code < 0x800u) || (extra == 3u && (code < 0x10000u || code > 0x10FFFFu)) ||
            (code >= 0xD800u && code <= 0xDFFFu))
            return 0;
        i += extra + 1u;
    }
    return 1;
}

static const uint8_t* read_name(Reader* r, uint32_t* length)
{
    const uint8_t* name;
    *length = read_u32(r);
    name = skip(r, *length);
    /* Past the section's end: no name to compare or print. */
    if (r->error)
        *length = 0;
    if (WM_HAS_VALIDATION && !r->error && !valid_utf8(name, *length))
        REJECT(r, WM_REASON_UTF8_ENCODING);
    return name;
}

static int is_ref(uint8_t t) { return t == WM_FUNCREF || t == WM_EXTERNREF; }
static int is_float(uint8_t t) { return t == WM_F32 || t == WM_F64; }

static int is_value_type(uint8_t t) { return (t >= WM_F64 && t <= WM_I32) || is_ref(t); }

/* Why a value type cannot be used in this build (a reason), or 0. */
static uint32_t unsupported(uint8_t t)
{
    if (!WM_HAS_FLOAT && is_float(t))
        return E_FLOAT;
    if (!WM_HAS_I64 && t == WM_I64)
        return E_I64;
    if (!WM_HAS_REF_TYPES && is_ref(t))
        return E_REFS;
    return 0;
}

uint32_t wm_type_slots(uint8_t type)
{
    if (type == WM_I64 || type == WM_F64)
        return 2u;
    return is_ref(type) ? WM_REF_SLOTS : 1u;
}

static uint32_t slots_of(const uint8_t* types, uint32_t count)
{
    uint32_t slots = 0;
    for (uint32_t i = 0; i < count; ++i)
        slots += wm_type_slots(WM_RD8(types + i));
    return slots;
}

int wm_types_equal(const uint8_t* a, uint32_t a_count, const uint8_t* b, uint32_t b_count)
{
    if (a_count != b_count)
        return 0;
    for (uint32_t i = 0; i < a_count; ++i)
        if (WM_RD8(a + i) != WM_RD8(b + i))
            return 0;
    return 1;
}

int wm_bytes_equal(const uint8_t* program, uint32_t program_count, const uint8_t* ram, uint32_t ram_count)
{
    if (program_count != ram_count)
        return 0;
    for (uint32_t i = 0; i < program_count; ++i)
        if (WM_RD8(program + i) != ram[i])
            return 0;
    return 1;
}

int wm_func_has_type(const WmFunc* f, const WmType* t)
{
    const WmType* own = f->type;
    if (own == t)
        return 1;
    /* A host function's types are in RAM, a program's where its bytes are. */
    if (!f->instance)
        return wm_bytes_equal(t->params, t->param_count, own->params, own->param_count) &&
               wm_bytes_equal(t->results, t->result_count, own->results, own->result_count);
    return wm_types_equal(own->params, own->param_count, t->params, t->param_count) &&
           wm_types_equal(own->results, own->result_count, t->results, t->result_count);
}

/* A value type; float types are refused when floating point is not built in. */
static uint8_t check_value_type(Reader* r, uint8_t t)
{
    if (!is_value_type(t))
        REJECT(r, WM_REASON_VALUE_TYPE);
    else
        fail(r, unsupported(t));
    return t;
}


static uint8_t read_ref_type(Reader* r)
{
    uint8_t t = read_u8(r);
    if (!is_ref(t))
        REJECT(r, WM_REASON_REFERENCE_TYPE);
    return t;
}

static void read_limits(Reader* r, WmLimits* limits, uint32_t bound, uint32_t too_big)
{
    uint8_t flags = read_u8(r);
    /* Bit 3: a page size follows (memories only, custom page sizes). */
    uint8_t paged = too_big != 0 && (flags & 8u);
    if ((flags & (uint8_t)~(paged ? 9u : 1u)) != 0)
        REJECT(r, E_LARGE);
    limits->has_max = flags & 1u;
    limits->min = read_u32(r);
    limits->max = limits->has_max ? read_u32(r) : 0;
    limits->page_log2 = 16;
    if (paged)
    {
        uint32_t log2 = read_u32(r);
        if (log2 != 0 && log2 != 16u)
            fail(r, WM_REASON_CUSTOM_PAGE_SIZE);
        limits->page_log2 = (uint8_t)log2;
        if (log2 == 0)
            bound = 0xFFFFFFFFu;
    }
    if (limits->min > bound || limits->max > bound)
        REJECT(r, too_big);
    if (limits->has_max && limits->min > limits->max)
        REJECT(r, WM_REASON_SIZE_MINIMUM_ABOVE_MAXIMUM);
}

/* Loader state beyond the module itself. */
typedef struct Loader
{
    WmModule* m;
    /* The store charged during loading, NULL when uncharged. */
    WmStore* store;
    /* Functions that ref.func may name: those in exports, elements and globals. */
    uint8_t* declared;
    uint32_t declared_count;
    uint32_t defined_funcs;
    uint8_t has_data_count;
    uint32_t data_count;
    /* Validating a function again (wm_code_side, wm_code_stack): the module is known valid. */
    uint8_t again;
    WmCode scratch;
} Loader;

/*
 * What loading allocates: charged to the store; for a module shared in its
 * engine (no store) or revalidated, the module's engine's, uncharged.
 */
#if WM_STORE_BYTES
#define LOADER_MALLOC(l, size)                                                                                 \
    ((l)->store ? wm_store_malloc((l)->store, (size)) : wm_engine_malloc(wm_engine_of_module((l)->m), (size)))
#define LOADER_CALLOC(l, count, size)                                                                          \
    ((l)->store ? wm_store_calloc((l)->store, (count), (size))                                                 \
                : wm_engine_calloc(wm_engine_of_module((l)->m), (count), (size)))
#else
#define LOADER_MALLOC(l, size) wm_store_malloc((l)->store, (size))
#define LOADER_CALLOC(l, count, size) wm_store_calloc((l)->store, (count), (size))
#endif

static inline void* loader_resize(Loader* l, void* ptr, size_t size)
{
#if WM_STORE_BYTES
    if (l->again || !l->store)
        return wm_engine_realloc(wm_engine_of_module(l->m), ptr, size);
#endif
    return wm_store_realloc(l->store, ptr, size);
}

/* A new zeroed element at the end of *array, or NULL with the error set. */
static void* append(Reader* r, Loader* l, void* array, uint32_t* count, size_t size)
{
    void** at = (void**)array;
    uint32_t n = *count;
    uint8_t* grown = (uint8_t*)*at;
    if (r->error)
        return NULL;
    /* Room for 4, then twice as much each time it is full: few moves, few holes in a small heap. */
    if (n == 0 || (n >= 4u && (n & (n - 1u)) == 0))
    {
        grown = (uint8_t*)loader_resize(l, *at, (size_t)(n ? n * 2u : 4u) * size);
        if (!grown)
        {
            fail(r, WM_REASON_OUT_OF_MEMORY);
            return NULL;
        }
        *at = grown;
    }
    grown += (size_t)(*count)++ * size;
    memset(grown, 0, size);
    return grown;
}


static void declare(Loader* l, Reader* r, uint32_t func)
{
    if (!WM_HAS_VALIDATION)
        return;
    if (!l->declared)
    {
        l->declared_count = l->m->func_count;
        l->declared = (uint8_t*)LOADER_CALLOC(l, l->declared_count / 8u + 1u, 1);
        if (!l->declared)
        {
            fail(r, WM_REASON_OUT_OF_MEMORY);
            return;
        }
    }
    if (func < l->declared_count)
        l->declared[func / 8u] |= (uint8_t)(1u << (func % 8u));
}

static int is_declared(const Loader* l, uint32_t func)
{
    if (l->again)
        return 1;
    return l->declared && func < l->declared_count && (l->declared[func / 8u] & (1u << (func % 8u)));
}

static uint32_t read_func_index(Loader* l, Reader* r)
{
    uint32_t func = read_u32(r);
    if (func >= l->m->func_count)
        fail(r, E_UNKNOWN_FUNC);
    return func;
}

/*
 * A constant expression of one value of type expected: constants,
 * ref.null, ref.func, global.get of an immutable import, and i32 and i64
 * add, sub and mul over them (extended constant expressions, Wasm 3.0).
 */
static const uint8_t* read_const(Loader* l, Reader* r, uint8_t expected)
{
    WmModule* m = l->m;
    const uint8_t* start = r->p;
#if !WM_HAS_VALIDATION
    /* Trusted: its instructions skipped to the end. */
    for (uint8_t op; !r->error && (op = read_u8(r)) != WM_OP_END;)
    {
        if (op == WM_OP_F32_CONST || op == WM_OP_F64_CONST)
            skip(r, op == WM_OP_F32_CONST ? 4u : 8u);
        else if (op == WM_OP_REF_NULL)
            read_u8(r);
        else if (op < WM_OP_I32_ADD)
            read_leb(r, 64u, 1);
    }
    (void)m, (void)expected;
    return start;
#else
    /*
     * Every operation takes two values of its type and leaves one of it, and the result is of the type
     * expected: so in a valid expression every value and every operation is of that type, and a count of
     * the values on the stack is all the checking needs.
     */
    uint32_t depth = 0;
    for (;;)
    {
        uint8_t op = read_u8(r), type = UNKNOWN, operation = 0;
        if (r->error || op == WM_OP_END)
            break;
        switch (op)
        {
            case WM_OP_I32_CONST: read_leb(r, 32u, 1); type = WM_I32; break;
            case WM_OP_I64_CONST: read_leb(r, 64u, 1); type = WM_I64; break;
            case WM_OP_F32_CONST: skip(r, 4u); type = WM_F32; break;
            case WM_OP_F64_CONST: skip(r, 8u); type = WM_F64; break;
            case WM_OP_REF_NULL: type = read_ref_type(r); break;
            case WM_OP_REF_FUNC: declare(l, r, read_func_index(l, r)); type = WM_FUNCREF; break;
            case WM_OP_GLOBAL_GET:
            {
                uint32_t global = read_u32(r);
                if (global >= m->global_imports)
                    fail(r, E_UNKNOWN_GLOBAL);
                else if (m->globals[global].mutable_)
                    fail(r, WM_REASON_CONSTANT_EXPRESSION_REQUIRED);
                else
                    type = m->globals[global].type;
                break;
            }
            case WM_OP_I32_ADD: case WM_OP_I32_SUB: case WM_OP_I32_MUL:
            case WM_OP_I64_ADD: case WM_OP_I64_SUB: case WM_OP_I64_MUL:
                type = op < WM_OP_I64_ADD ? WM_I32 : WM_I64;
                operation = 1;
                break;
            default: fail(r, WM_REASON_CONSTANT_EXPRESSION_REQUIRED);
        }
        if (r->error)
            break;
        if (type != expected || (operation && depth < 2u))
            fail(r, E_MISMATCH);
        else if (operation)
            --depth;
        else if (depth == WM_CONST_DEPTH)
            fail(r, WM_REASON_CONSTANT_EXPRESSION_TOO_DEEP);
        else
            ++depth;
    }
    if (!r->error && depth != 1u)
        fail(r, E_MISMATCH);
    return start;
#endif
}

/* The numeric instructions' types (wm_internal.h, WM_NUM_*), from their lines in wm_defs.def. */
const uint8_t WM_ROM wm_numeric[128] = {
#define WM_WASM_NUM(OP, NAME, name, OPERAND, ARITY, RESULT)                                                    \
    [(OP) - WM_OP_I32_EQZ] = WM_NUM_##OPERAND | ((ARITY) == 2 ? WM_NUM_BINARY : 0u) | (WM_NUM_##RESULT << 3),
#include "wm_defs.def"
};

/* ---- Function bodies ---- */

/* A block being read: its numbers fit the side table's fields (WM_SIDE_MAX: none), so it is as small. */
typedef struct Control
{
    uint8_t kind;
    uint8_t unreachable;
    wm_side_t height;
    wm_side_t slots;
    const uint8_t* params;
    const uint8_t* results;
    wm_count_t param_count;
    wm_count_t result_count;
    /* Side entries waiting for this block's end, linked through their pc. */
    wm_side_t pending;
    wm_side_t if_entry;
    wm_side_t loop_pc;
    wm_side_t loop_st;
} Control;

typedef struct Validator
{
    Loader* l;
    WmModule* m;
    Reader* r;
    uint8_t* vals;
    uint32_t val_count;
    uint32_t val_capacity;
    Control* ctls;
    uint32_t ctl_count;
    uint32_t ctl_capacity;
    uint32_t slots;
    uint32_t max_slots;
    uint8_t* locals;
    uint32_t local_count;
    /* Validating again up to stop (wm_code_stack): stopped there, prev the instruction before it. */
    const uint8_t* stop;
    const uint8_t* prev;
    uint8_t stopped;
    /* Validating a function again: the entries its table was made for (their count is known), 0: grown as they come. */
    uint32_t side_room;
    /* Told of each call (wm_module_stack_need): the function called (WM_NONE through a table) and its type. */
    void (*note)(struct Validator* v, uint32_t func, uint32_t type);
    struct StackCall* calls;
    uint32_t call_count;
#if WM_PREDECODE
    /* The stack's height in slots before each instruction, in their order; 0xFFFF where unreachable. */
    uint16_t* heights;
    uint32_t height_count;
#endif
} Validator;

static void push(Validator* v, uint8_t type)
{
    fail(v->r, unsupported(type));
    if (v->r->error)
        return;
    if (v->val_count == v->val_capacity)
    {
        uint32_t capacity = v->val_capacity ? v->val_capacity * 2u : 8u;
        uint8_t* grown = (uint8_t*)loader_resize(v->l, v->vals, capacity);
        if (!grown)
        {
            fail(v->r, WM_REASON_OUT_OF_MEMORY);
            return;
        }
        v->vals = grown;
        v->val_capacity = capacity;
    }
    if (is_ref(type))
        v->m->stack_refs = 1;
    v->vals[v->val_count++] = type;
    v->slots += wm_type_slots(type);
    if (v->slots > v->max_slots)
        v->max_slots = v->slots;
}

static uint8_t pop(Validator* v)
{
    Control* c = &v->ctls[v->ctl_count - 1u];
    uint8_t type;
    if (v->val_count == c->height)
    {
        if (!c->unreachable)
            REJECT(v->r, E_MISMATCH);
        return UNKNOWN;
    }
    type = v->vals[--v->val_count];
    v->slots -= wm_type_slots(type);
    return type;
}

static uint8_t pop_expect(Validator* v, uint8_t expected)
{
    uint8_t actual;
    fail(v->r, unsupported(expected));
    actual = pop(v);
    if (actual != expected && actual != UNKNOWN && expected != UNKNOWN)
        REJECT(v->r, E_MISMATCH);
    return actual;
}

static void pop_types(Validator* v, const uint8_t* types, uint32_t count)
{
    while (count-- > 0)
        pop_expect(v, WM_RD8(types + count));
}

static void push_types(Validator* v, const uint8_t* types, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        push(v, WM_RD8(types + i));
}

static void set_unreachable(Validator* v)
{
    Control* c = &v->ctls[v->ctl_count - 1u];
    v->val_count = c->height;
    v->slots = c->slots;
    c->unreachable = 1;
}

static Control* push_control(Validator* v, uint8_t kind, const uint8_t* params, uint32_t param_count,
                             const uint8_t* results, uint32_t result_count)
{
    Control* c;
    pop_types(v, params, param_count);
    if (v->r->error)
        return NULL;
    if (v->ctl_count == v->ctl_capacity)
    {
        /* Four blocks more at a time: nesting is shallow, and a doubled stack would sit unused through the load. */
        uint32_t capacity = v->ctl_capacity + 4u;
        Control* grown = (Control*)loader_resize(v->l, v->ctls, capacity * sizeof(Control));
        if (!grown)
        {
            fail(v->r, WM_REASON_OUT_OF_MEMORY);
            return NULL;
        }
        v->ctls = grown;
        v->ctl_capacity = capacity;
    }
    c = &v->ctls[v->ctl_count++];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    /* Below 64 KiB a value takes a byte of code at least, but a slot count may pass the fields' width. */
    if (WM_SMALL_PROGRAMS && v->slots >= WM_SIDE_MAX)
        fail(v->r, WM_REASON_PROGRAM_TOO_BIG);
    c->height = v->val_count;
    c->slots = v->slots;
    c->params = params;
    c->param_count = param_count;
    c->results = results;
    c->result_count = result_count;
    c->pending = WM_SIDE_MAX;
    c->if_entry = WM_SIDE_MAX;
    push_types(v, params, param_count);
    return c;
}

/* A new side entry: its index, or WM_NONE with the error set. */
static uint32_t new_side(Validator* v, uint32_t keep)
{
    WmSide* e;
    /* Entries, offsets and stack sizes must fit the side table's fields. */
    if (v->m->side_count >= WM_SIDE_MAX - 1u || keep >= WM_SIDE_MAX)
        fail(v->r, WM_REASON_PROGRAM_TOO_BIG);
    if (!WM_PREDECODE || !v->side_room)
        e = (WmSide*)append(v->r, v->l, &v->m->side, &v->m->side_count, sizeof(WmSide));
    else if (v->m->side_count < v->side_room)
        e = (WmSide*)memset(&v->m->side[v->m->side_count++], 0, sizeof(WmSide));
    else
        e = NULL, fail(v->r, WM_REASON_PROGRAM_TOO_BIG);
    if (!e)
        return WM_NONE;
    e->keep = keep;
    return v->m->side_count - 1u;
}

static void patch(WmModule* m, wm_side_t head, uint32_t pc, uint32_t st)
{
    while (head != WM_SIDE_MAX)
    {
        wm_side_t next = m->side[head].pc;
        m->side[head].pc = (wm_side_t)pc;
        m->side[head].st = (wm_side_t)st;
        head = next;
    }
}

static const uint8_t* label_types(const Control* c, uint32_t* count)
{
    if (c->kind == WM_LOOP)
    {
        *count = c->param_count;
        return c->params;
    }
    *count = c->result_count;
    return c->results;
}

/* The block a branch of this depth leaves, or NULL with the error set. */
static Control* label(Validator* v, uint32_t depth)
{
    if (depth >= v->ctl_count)
    {
        fail(v->r, WM_REASON_UNKNOWN_LABEL);
        return NULL;
    }
    return &v->ctls[v->ctl_count - 1u - depth];
}

/* A branch's side entry, from the operand stack as it is before the branch's own pops. */
static void branch_entry(Validator* v, Control* c, uint32_t slots_now)
{
    uint32_t count;
    const uint8_t* types = label_types(c, &count);
    uint32_t keep = slots_of(types, count);
    uint32_t index = new_side(v, keep);
    WmSide* e;
    if (index == WM_NONE)
        return;
    e = &v->m->side[index];
    e->drop = slots_now >= keep + c->slots ? slots_now - keep - c->slots : 0;
    if (c->kind == WM_LOOP)
    {
        e->pc = c->loop_pc;
        e->st = c->loop_st;
    }
    else
    {
        e->pc = c->pending;
        c->pending = index;
    }
}

/* A block type: no values, one value type, or a function type by index. */
static void read_block_type(Validator* v, Control* out)
{
    Reader* r = v->r;
    uint8_t first;
    uint32_t index;
    out->params = out->results = NULL;
    out->param_count = out->result_count = 0;
    if (r->p >= r->end)
    {
        fail(r, E_EOF);
        return;
    }
    first = WM_RD8(r->p);
    if (first == 0x40u)
    {
        ++r->p;
        return;
    }
    if (first >= 0x40u && first < 0x80u)
    {
        out->results = r->p;
        out->result_count = 1;
        check_value_type(r, read_u8(r));
        return;
    }
    index = read_leb(r, 33u, 1);
    if (index >= v->m->type_count)
    {
        fail(r, E_UNKNOWN_TYPE);
        return;
    }
    out->params = v->m->types[index].params;
    out->param_count = v->m->types[index].param_count;
    out->results = v->m->types[index].results;
    out->result_count = v->m->types[index].result_count;
}

static void need_memory(Validator* v)
{
    if (v->m->memory_count == 0)
        fail(v->r, E_UNKNOWN_MEMORY);
}

static void read_zero(Reader* r)
{
    if (read_u8(r) != 0)
        REJECT(r, WM_REASON_ZERO_BYTE_EXPECTED);
}


static const uint8_t WM_ROM VALUE_TYPES[4] = {WM_I32, WM_I64, WM_F32, WM_F64};

/*
 * Memory accesses 0x28-0x3E: bits 0-1 the natural alignment, bits 2-3 the
 * value type (as in wm_numeric), bit 4 a store.
 */
static const uint8_t WM_ROM ACCESS_TYPES[WM_OP_I64_STORE32 - WM_OP_I32_LOAD + 1] = {
#define WM_WASM_ACCESS(OP, NAME, name, VALUE, SIZE, STORE, SIGNED)                                            \
    [(OP) - WM_OP_I32_LOAD] = (SIZE) | (WM_NUM_##VALUE << 2) | ((STORE) << 4),
#include "wm_defs.def"
};

/* A numeric instruction by its wm_numeric byte: pop its operands, push its result. */
static void apply_numeric(Validator* v, uint8_t d)
{
    uint8_t operand = WM_ROM8(VALUE_TYPES + (d & 3u));
    if (d & WM_NUM_BINARY)
        pop_expect(v, operand);
    pop_expect(v, operand);
    push(v, WM_ROM8(VALUE_TYPES + ((d >> 3) & 3u)));
}

static uint32_t read_table_index(Validator* v)
{
    uint32_t table = read_u32(v->r);
    if (table >= v->m->table_count)
    {
        fail(v->r, E_UNKNOWN_TABLE);
        return WM_NONE;
    }
    return table;
}

static uint8_t table_type(Validator* v, uint32_t table) { return table == WM_NONE ? UNKNOWN : v->m->tables[table].type; }

static void validate_misc(Validator* v)
{
    WmModule* m = v->m;
    Loader* l = v->l;
    Reader* r = v->r;
    uint32_t op = read_u32(r);
    uint32_t a;
    uint32_t b;
    uint8_t three = 1;
    if (!WM_HAS_REF_TYPES && op >= 12u)
    {
        fail(r, E_REFS);
        return;
    }
    if (op <= 7u)
    {
        apply_numeric(v, (uint8_t)(((op & 2u) ? WM_NUM_F64 : WM_NUM_F32) | (op >= 4u ? WM_NUM_WIDE : 0)));
        return;
    }
    switch (op)
    {
        case WM_FC_MEMORY_INIT:
        case WM_FC_DATA_DROP:
            a = read_u32(r);
            if (op == 8u)
            {
                read_zero(r);
                need_memory(v);
            }
            if (!l->has_data_count)
                REJECT(r, WM_REASON_DATA_COUNT_REQUIRED);
            if (a >= l->data_count)
                fail(r, WM_REASON_UNKNOWN_DATA_SEGMENT);
            three = op == 8u;
            break;
        case WM_FC_MEMORY_COPY:
            read_zero(r);
            /* fall through */
        case WM_FC_MEMORY_FILL:
            read_zero(r);
            need_memory(v);
            break;
        case WM_FC_TABLE_INIT:
        case WM_FC_ELEM_DROP:
            a = read_u32(r);
            b = op == 12u ? read_table_index(v) : WM_NONE;
            if (a >= m->elem_count)
                fail(r, WM_REASON_UNKNOWN_ELEM_SEGMENT);
            else if (op == 12u && b != WM_NONE && m->elems[a].type != m->tables[b].type)
                REJECT(r, E_MISMATCH);
            three = op == 12u;
            break;
        case WM_FC_TABLE_COPY:
            a = read_table_index(v);
            b = read_table_index(v);
            if (table_type(v, a) != table_type(v, b))
                REJECT(r, E_MISMATCH);
            break;
        case WM_FC_TABLE_GROW:
            a = read_table_index(v);
            pop_expect(v, WM_I32);
            pop_expect(v, table_type(v, a));
            push(v, WM_I32);
            return;
        case WM_FC_TABLE_SIZE:
            read_table_index(v);
            push(v, WM_I32);
            return;
        case WM_FC_TABLE_FILL:
            a = read_table_index(v);
            pop_expect(v, WM_I32);
            pop_expect(v, table_type(v, a));
            pop_expect(v, WM_I32);
            return;
        default: fail(r, WM_REASON_ILLEGAL_OPCODE); return;
    }
    /* The copy, fill and init forms take three i32s. */
    if (three)
    {
        pop_expect(v, WM_I32);
        pop_expect(v, WM_I32);
        pop_expect(v, WM_I32);
    }
}

/* A call: the function called (WM_NONE: any of type, through a table) and the stack's height before its arguments go. */
typedef struct StackCall
{
    uint32_t func;
    uint32_t type;
    uint32_t height;
} StackCall;

static void note_call(Validator* v, uint32_t func, uint32_t type)
{
    StackCall* c = (StackCall*)append(v->r, v->l, &v->calls, &v->call_count, sizeof(StackCall));
    if (c)
        c->func = func, c->type = type, c->height = v->slots;
}

static void validate_body(Validator* v, const WmType* type, WmCode* code)
{
    uint32_t called = WM_NONE;
    WmModule* m = v->m;
    Reader* r = v->r;
    const uint8_t* base = m->bytes;

    push_control(v, WM_FUNCTION, NULL, 0, type->results, type->result_count);
    while (v->ctl_count > 0 && !r->error)
    {
        const uint8_t* at = r->p;
        uint8_t op;
        Control* c = &v->ctls[v->ctl_count - 1u];
        uint32_t index;
#if WM_PREDECODE
        if (v->heights)
            v->heights[v->height_count++] = c->unreachable || v->slots > 0xFFFEu ? 0xFFFFu : (uint16_t)v->slots;
#endif
        if (v->stop)
        {
            if (at == v->stop)
            {
                /*
                 * A branch lands on its block's end, reached or not by the code
                 * before it: there the stack is the block's and its results.
                 */
                if (WM_RD8(at) == WM_OP_END)
                {
                    v->val_count = c->height;
                    v->slots = c->slots;
                    push_types(v, c->results, c->result_count);
                    v->stopped = !r->error;
                }
                else
                    v->stopped = !c->unreachable;
                return;
            }
            if (at > v->stop)
                return;
            v->prev = at;
        }
        op = read_u8(r);
        if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S)
        {
            apply_numeric(v, WM_ROM8(wm_numeric + (op - WM_FIRST_NUMERIC)));
            continue;
        }
        if (op >= WM_OP_I32_LOAD && op <= WM_OP_I64_STORE32)
        {
            uint8_t d = WM_ROM8(ACCESS_TYPES + (op - WM_FIRST_ACCESS));
            uint8_t value = WM_ROM8(VALUE_TYPES + ((d >> 2) & 3u));
            if (read_u32(r) > (d & 3u))
                REJECT(r, WM_REASON_ALIGNMENT_LARGER_THAN_NATURAL);
            read_u32(r);
            need_memory(v);
            if (d & 0x10u)
                pop_expect(v, value);
            pop_expect(v, WM_I32);
            if (!(d & 0x10u))
                push(v, value);
            continue;
        }
        if (!WM_HAS_REF_TYPES && (op == WM_OP_TABLE_GET || op == WM_OP_TABLE_SET || (op >= WM_OP_REF_NULL && op <= WM_OP_REF_FUNC)))
        {
            fail(r, E_REFS);
            continue;
        }
        switch (op)
        {
            case WM_OP_UNREACHABLE: set_unreachable(v); break;
            case WM_OP_NOP: break;
            case WM_OP_BLOCK:
            case WM_OP_LOOP:
            case WM_OP_IF:
            {
                Control block;
                read_block_type(v, &block);
                if (op == WM_IF)
                    pop_expect(v, WM_I32);
                c = push_control(v, op, block.params, block.param_count, block.results, block.result_count);
                if (!c)
                    break;
                c->loop_pc = (uint32_t)(r->p - base);
                c->loop_st = m->side_count;
                if (op == WM_IF)
                    c->if_entry = new_side(v, 0);
                break;
            }
            case WM_OP_ELSE:
                if (c->kind != WM_IF)
                {
                    fail(r, WM_REASON_ELSE_WITHOUT_IF);
                    break;
                }
                pop_types(v, c->results, c->result_count);
                if (v->val_count != c->height)
                    REJECT(r, E_MISMATCH);
                index = new_side(v, 0);
                if (index == WM_NONE)
                    break;
                /* The false way in starts after the else and its own entry. */
                m->side[c->if_entry].pc = (uint32_t)(r->p - base);
                m->side[c->if_entry].st = m->side_count;
                m->side[index].pc = c->pending;
                c->pending = index;
                c->if_entry = WM_SIDE_MAX;
                c->kind = WM_ELSE;
                c->unreachable = 0;
                v->val_count = c->height;
                v->slots = c->slots;
                push_types(v, c->params, c->param_count);
                break;
            case WM_OP_END:
            {
                Control done = *c;
                uint32_t target = (uint32_t)(at - base);
                if (done.kind == WM_IF && !wm_types_equal(done.params, done.param_count, done.results, done.result_count))
                    REJECT(r, E_MISMATCH);
                pop_types(v, done.results, done.result_count);
                if (v->val_count != done.height)
                    REJECT(r, E_MISMATCH);
                if (done.if_entry != WM_SIDE_MAX)
                {
                    m->side[done.if_entry].pc = target;
                    m->side[done.if_entry].st = m->side_count;
                }
                patch(m, done.pending, target, m->side_count);
                --v->ctl_count;
                if (v->ctl_count > 0)
                    push_types(v, done.results, done.result_count);
                else
                    code->end = at;
                break;
            }
            case WM_OP_BR:
            case WM_OP_BR_IF:
            {
                uint32_t count;
                const uint8_t* types;
                Control* target = label(v, read_u32(r));
                if (op == WM_OP_BR_IF)
                    pop_expect(v, WM_I32);
                if (!target)
                    break;
                branch_entry(v, target, v->slots);
                types = label_types(target, &count);
                pop_types(v, types, count);
                if (op == WM_OP_BR)
                    set_unreachable(v);
                else
                    push_types(v, types, count);
                break;
            }
            case WM_OP_BR_TABLE:
            {
                uint32_t count = read_u32(r);
                uint32_t arity = WM_NONE;
                uint32_t slots_now;
                pop_expect(v, WM_I32);
                slots_now = v->slots;
                /* One side entry per label, the default last. */
                for (uint32_t i = 0; i <= count && !r->error; ++i)
                {
                    Control* target = label(v, read_u32(r));
                    uint32_t n;
                    const uint8_t* types;
                    if (!target)
                        break;
                    branch_entry(v, target, slots_now);
                    types = label_types(target, &n);
#if WM_HAS_VALIDATION
                    {
                        uint8_t popped[64];
                        if (arity != WM_NONE && n != arity)
                            REJECT(r, E_MISMATCH);
                        arity = n;
                        if (n > sizeof(popped))
                        {
                            REJECT(r, WM_REASON_TOO_MANY_BRANCH_VALUES);
                            break;
                        }
                        /* Check against the stack, then put back what was there. */
                        for (uint32_t k = n; k-- > 0;)
                        {
                            popped[k] = pop(v);
                            if (popped[k] != WM_RD8(types + k) && popped[k] != UNKNOWN)
                                REJECT(r, E_MISMATCH);
                        }
                        for (uint32_t k = 0; k < n; ++k)
                            push(v, popped[k]);
                    }
#else
                    (void)types, (void)arity;
#endif
                }
                set_unreachable(v);
                break;
            }
            case WM_OP_RETURN:
                pop_types(v, type->results, type->result_count);
                set_unreachable(v);
                break;
            case WM_OP_CALL:
            case WM_OP_CALL_INDIRECT:
            {
                const WmType* callee;
                if (op == WM_OP_CALL)
                {
                    index = read_func_index(v->l, r);
                    if (r->error)
                        break;
                    called = index;
                    index = m->func_types[index];
                }
                else
                {
                    uint32_t table;
                    index = read_u32(r);
                    table = read_table_index(v);
                    if (index >= m->type_count)
                        fail(r, E_UNKNOWN_TYPE);
                    if (table_type(v, table) != WM_FUNCREF)
                        REJECT(r, E_MISMATCH);
                    if (r->error)
                        break;
                    pop_expect(v, WM_I32);
                }
                callee = &m->types[index];
                if (v->note)
                    v->note(v, op == WM_OP_CALL ? called : WM_NONE, index);
                pop_types(v, callee->params, callee->param_count);
                push_types(v, callee->results, callee->result_count);
                break;
            }
            case WM_OP_DROP:
                new_side(v, wm_type_slots(pop(v)));
                break;
            case WM_OP_SELECT:
            case WM_OP_SELECT_T:
            {
                uint8_t t1, t2;
                if (op == WM_OP_SELECT_T)
                {
                    if (read_u32(r) != 1u)
                        REJECT(r, WM_REASON_INVALID_RESULT_ARITY);
                    t1 = check_value_type(r, read_u8(r));
                    pop_expect(v, WM_I32);
                    pop_expect(v, t1);
                    pop_expect(v, t1);
                    push(v, t1);
                    break;
                }
                pop_expect(v, WM_I32);
                t1 = pop(v);
                t2 = pop(v);
                if (is_ref(t1) || is_ref(t2) || (t1 != t2 && t1 != UNKNOWN && t2 != UNKNOWN))
                    REJECT(r, E_MISMATCH);
                t1 = t1 == UNKNOWN ? t2 : t1;
                new_side(v, wm_type_slots(t1));
                push(v, t1);
                break;
            }
            case WM_OP_LOCAL_GET:
            case WM_OP_LOCAL_SET:
            case WM_OP_LOCAL_TEE:
            {
                uint8_t t;
                index = read_u32(r);
                if (index >= v->local_count)
                {
                    fail(r, WM_REASON_UNKNOWN_LOCAL);
                    break;
                }
                t = v->locals[index];
                if (op != WM_OP_LOCAL_GET)
                    pop_expect(v, t);
                if (op != WM_OP_LOCAL_SET)
                    push(v, t);
                break;
            }
            case WM_OP_GLOBAL_GET:
            case WM_OP_GLOBAL_SET:
                index = read_u32(r);
                if (index >= m->global_count)
                {
                    fail(r, E_UNKNOWN_GLOBAL);
                    break;
                }
                if (op == WM_OP_GLOBAL_GET)
                    push(v, m->globals[index].type);
                else if (!m->globals[index].mutable_)
                    REJECT(r, WM_REASON_GLOBAL_IS_IMMUTABLE);
                else
                    pop_expect(v, m->globals[index].type);
                break;
            case WM_OP_TABLE_GET:
            case WM_OP_TABLE_SET:
            {
                uint8_t t = table_type(v, read_table_index(v));
                if (op == WM_OP_TABLE_SET)
                    pop_expect(v, t);
                pop_expect(v, WM_I32);
                if (op == WM_OP_TABLE_GET)
                    push(v, t);
                break;
            }
            case WM_OP_MEMORY_SIZE:
            case WM_OP_MEMORY_GROW:
                read_zero(r);
                need_memory(v);
                if (op == WM_OP_MEMORY_GROW)
                    pop_expect(v, WM_I32);
                push(v, WM_I32);
                break;
            case WM_OP_I32_CONST: read_leb(r, 32u, 1); push(v, WM_I32); break;
            case WM_OP_I64_CONST: read_leb(r, 64u, 1); push(v, WM_I64); break;
            case WM_OP_F32_CONST: skip(r, 4u); push(v, WM_F32); break;
            case WM_OP_F64_CONST: skip(r, 8u); push(v, WM_F64); break;
            case WM_OP_REF_NULL: push(v, read_ref_type(r)); break;
            case WM_OP_REF_IS_NULL:
            {
                uint8_t t = pop(v);
                if (t != UNKNOWN && !is_ref(t))
                    REJECT(r, E_MISMATCH);
                push(v, WM_I32);
                break;
            }
            case WM_OP_REF_FUNC:
                index = read_func_index(v->l, r);
                if (!r->error && !is_declared(v->l, index))
                    REJECT(r, WM_REASON_UNDECLARED_FUNCTION_REFERENCE);
                push(v, WM_FUNCREF);
                break;
            case WM_OP_PREFIX_FC: validate_misc(v); break;
            default: fail(r, WM_REASON_ILLEGAL_OPCODE);
        }
    }
    if (r->p != r->end)
        REJECT(r, WM_REASON_SECTION_SIZE_MISMATCH);
    code->max_stack = v->max_slots;
}

static void read_code(Loader* l, Reader* r, uint32_t index, Validator* v)
{
    WmModule* m = l->m;
    /* Again: the function's own WmCode stays as it is. */
    WmCode* code = l->again ? &l->scratch : &m->codes[index];
    const WmType* type = &m->types[m->func_types[m->func_imports + index]];
    uint32_t size = read_u32(r);
    uint32_t groups;
    uint32_t total = type->param_count;
    uint32_t slots = 0;
    uint8_t identity = 1;
    Reader body;
    Reader scan;

    body.p = skip(r, size);
    body.end = r->p;
    body.error = r->error;
    READER_IN(&body, READER_ENGINE(r));

    /* Count the locals first, then fill their types. */
    groups = read_u32(&body);
    scan = body;
    for (uint32_t g = 0; g < groups && !scan.error; ++g)
    {
        uint32_t count = read_u32(&scan);
        check_value_type(&scan, read_u8(&scan));
        if (count > MAX_LOCALS - total)
            fail(&scan, WM_REASON_TOO_MANY_LOCALS);
        else
            total += count;
    }
    if (scan.error)
    {
        fail_as(r, scan.error);
        return;
    }
    uint8_t* locals = (uint8_t*)loader_resize(l, v->locals, total + 1u);
    if (!locals)
    {
        fail(r, WM_REASON_OUT_OF_MEMORY);
        return;
    }
    v->locals = locals;
    v->local_count = total;
    for (uint32_t i = 0; i < type->param_count; ++i)
        v->locals[i] = WM_RD8(type->params + i);
    total = type->param_count;
    for (uint32_t g = 0; g < groups; ++g)
    {
        uint32_t count = read_u32(&body);
        memset(v->locals + total, read_u8(&body), count);
        total += count;
    }
    for (uint32_t i = 0; i < total; ++i)
    {
        if (is_ref(v->locals[i]))
            m->stack_refs = 1;
        slots += wm_type_slots(v->locals[i]);
        if (wm_type_slots(v->locals[i]) != 1u)
            identity = 0;
    }
    code->local_count = total;
    code->local_slots = slots - type->param_slots;
    code->param_slots = (uint16_t)type->param_slots;
    code->result_slots = (uint16_t)type->result_slots;
    code->body = body.p;
    code->side = m->side_count;
    if (l->again)
        identity = 1;
    if (!identity)
    {
        uint32_t offset = 0;
        code->local_offsets = (uint32_t*)LOADER_MALLOC(l, ((size_t)total + 1u) * sizeof(uint32_t));
        if (!code->local_offsets)
        {
            fail(r, WM_REASON_OUT_OF_MEMORY);
            return;
        }
        for (uint32_t i = 0; i < total; ++i)
        {
            code->local_offsets[i] = offset;
            offset += wm_type_slots(v->locals[i]);
        }
        code->local_offsets[total] = offset;
    }
    v->r = &body;
    v->val_count = 0;
    v->ctl_count = 0;
    v->slots = 0;
    v->max_slots = 0;
    validate_body(v, type, code);
    fail_as(r, body.error);
}

/* ---- Sections ---- */

static void read_types(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmType* t;
        if (read_u8(r) != 0x60u)
            REJECT(r, WM_REASON_INTEGER_TOO_LONG);
        t = (WmType*)append(r, l, &m->types, &m->type_count, sizeof(WmType));
        if (!t)
            return;
        for (uint8_t results = 0; results < 2u; ++results)
        {
            uint32_t n = read_u32(r), slots;
            const uint8_t* types = r->p;
            for (uint32_t k = 0; k < n && !r->error; ++k)
                check_value_type(r, read_u8(r));
            /* A count past the section's end: its types were never there to count. */
            if (r->error)
                return;
            /*
             * A function's slots fit the 16 bits its WmFunc and WmCode keep them in, checked in every build:
             * WebAssembly sets no limit (JavaScript's is 1000 values).
             */
            if ((slots = slots_of(types, n)) > WM_MAX_SLOTS)
            {
                fail(r, WM_REASON_TOO_MANY_SLOTS);
                return;
            }
            if (results)
                t->results = types, t->result_count = n, t->result_slots = slots;
            else
                t->params = types, t->param_count = n, t->param_slots = slots;
            for (uint32_t k = 0; k < n; ++k)
                if (is_ref(WM_RD8(types + k)))
                    m->stack_refs = 1;
        }
        t->canon = (wm_count_t)(m->type_count - 1u);
        for (uint32_t k = 0; k + 1u < m->type_count; ++k)
            if (wm_types_equal(m->types[k].params, m->types[k].param_count, t->params, t->param_count) &&
                wm_types_equal(m->types[k].results, m->types[k].result_count, t->results, t->result_count))
            {
                t->canon = (wm_count_t)k;
                break;
            }
    }
}

static void read_table_type(Reader* r, WmTableType* t)
{
    t->type = read_ref_type(r);
    read_limits(r, &t->limits, 0xFFFFFFFFu, 0);
}

static void read_global_type(Reader* r, WmGlobalType* g)
{
    g->type = check_value_type(r, read_u8(r));
    g->mutable_ = read_u8(r);
    if (g->mutable_ > 1u)
        REJECT(r, WM_REASON_MUTABILITY);
}

static void add_memory(WmModule* m, Reader* r)
{
    if (m->memory_count++ > 0)
        REJECT(r, WM_REASON_MULTIPLE_MEMORIES);
    read_limits(r, &m->memory, 65536u, E_MEMORY_SIZE);
}

static void add_function(Loader* l, Reader* r, uint32_t type)
{
    WmModule* m = l->m;
    uint32_t* slot;
    if (type >= m->type_count)
        fail(r, E_UNKNOWN_TYPE);
    slot = (uint32_t*)append(r, l, &m->func_types, &m->func_count, sizeof(uint32_t));
    if (slot)
        *slot = type;
}

static void read_imports(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmImport* imp = (WmImport*)append(r, l, &m->imports, &m->import_count, sizeof(WmImport));
        if (!imp)
            return;
        imp->module = read_name(r, &imp->module_length);
        imp->name = read_name(r, &imp->name_length);
        imp->kind = read_u8(r);
        switch (imp->kind)
        {
            case WM_EXTERN_FUNC:
                imp->index = m->func_count;
                add_function(l, r, read_u32(r));
                ++m->func_imports;
                break;
            case WM_EXTERN_TABLE:
            {
                WmTableType* t;
                imp->index = m->table_count;
                t = (WmTableType*)append(r, l, &m->tables, &m->table_count, sizeof(WmTableType));
                if (t)
                    read_table_type(r, t);
                ++m->table_imports;
                break;
            }
            case WM_EXTERN_MEMORY:
                imp->index = m->memory_count;
                add_memory(m, r);
                ++m->memory_imports;
                break;
            case WM_EXTERN_GLOBAL:
            {
                WmGlobalType* g;
                imp->index = m->global_count;
                g = (WmGlobalType*)append(r, l, &m->globals, &m->global_count, sizeof(WmGlobalType));
                if (g)
                    read_global_type(r, g);
                ++m->global_imports;
                break;
            }
            default: fail(r, WM_REASON_IMPORT_KIND);
        }
    }
}

static void read_functions(Loader* l, Reader* r)
{
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
        add_function(l, r, read_u32(r));
    l->defined_funcs = count;
}

static void read_tables(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmTableType* t = (WmTableType*)append(r, l, &m->tables, &m->table_count, sizeof(WmTableType));
        if (t)
            read_table_type(r, t);
    }
}

static void read_memories(Loader* l, Reader* r)
{
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
        add_memory(l->m, r);
}

static void read_globals(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmGlobalType* g = (WmGlobalType*)append(r, l, &m->globals, &m->global_count, sizeof(WmGlobalType));
        if (!g)
            return;
        read_global_type(r, g);
        g->init = read_const(l, r, g->type);
    }
}

static void read_exports(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmExport* e = (WmExport*)append(r, l, &m->exports, &m->export_count, sizeof(WmExport));
        uint32_t limit;
        if (!e)
            return;
        e->name = read_name(r, &e->name_length);
        e->kind = read_u8(r);
        e->index = read_u32(r);
        switch (e->kind)
        {
            case WM_EXTERN_FUNC:
                limit = m->func_count;
                declare(l, r, e->index);
                break;
            case WM_EXTERN_TABLE: limit = m->table_count; break;
            case WM_EXTERN_MEMORY: limit = m->memory_count; break;
            case WM_EXTERN_GLOBAL: limit = m->global_count; break;
            default: fail(r, WM_REASON_EXPORT_KIND); return;
        }
        if (e->index >= limit)
        {
            static const uint8_t unknown[] = {WM_REASON_UNKNOWN_FUNCTION, WM_REASON_UNKNOWN_TABLE, WM_REASON_UNKNOWN_MEMORY,
                                              WM_REASON_UNKNOWN_GLOBAL};
            fail(r, unknown[e->kind]);
        }
        for (uint32_t k = 0; WM_HAS_VALIDATION && k + 1u < m->export_count; ++k)
            if (wm_types_equal(m->exports[k].name, m->exports[k].name_length, e->name, e->name_length))
                REJECT(r, WM_REASON_DUPLICATE_EXPORT_NAME);
    }
}

static void read_start(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    m->start = read_func_index(l, r);
    if (!r->error)
    {
        const WmType* t = &m->types[m->func_types[m->start]];
        if (t->param_count || t->result_count)
            REJECT(r, WM_REASON_START_FUNCTION);
    }
}

static void read_elems(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmElemSegment* s = (WmElemSegment*)append(r, l, &m->elems, &m->elem_count, sizeof(WmElemSegment));
        uint32_t flags;
        if (!s)
            return;
        flags = read_u32(r);
        if (flags > 7u)
        {
            fail(r, WM_REASON_ELEMENTS_SEGMENT_KIND);
            return;
        }
        /* Bit 0: passive or declarative; bit 1: explicit table (active) or declarative; bit 2: expressions. */
        s->mode = (flags & 1u) ? ((flags & 2u) ? WM_SEGMENT_DECLARATIVE : WM_SEGMENT_PASSIVE) : WM_SEGMENT_ACTIVE;
        s->expressions = (uint8_t)((flags & 4u) != 0);
        s->type = WM_FUNCREF;
        if (s->mode == WM_SEGMENT_ACTIVE)
        {
            if (flags & 2u)
                s->table = read_u32(r);
            if (s->table >= m->table_count)
            {
                fail(r, E_UNKNOWN_TABLE);
                return;
            }
            s->offset = read_const(l, r, WM_I32);
        }
        /* An element kind (0: funcref) or a reference type. */
        if (flags & 3u)
        {
            if (s->expressions)
                s->type = read_ref_type(r);
            else if (read_u8(r) != 0)
                REJECT(r, WM_REASON_ELEMENT_KIND);
        }
        s->count = read_u32(r);
        s->items = r->p;
        for (uint32_t k = 0; k < s->count && !r->error; ++k)
        {
            if (s->expressions)
                read_const(l, r, s->type);
            else
                declare(l, r, read_func_index(l, r));
        }
        if (s->mode == WM_SEGMENT_ACTIVE && m->tables[s->table].type != s->type)
            REJECT(r, E_MISMATCH);
    }
}

static void read_codes(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    Validator v;
    if (count != l->defined_funcs)
    {
        fail(r, WM_REASON_FUNCTION_AND_CODE_LENGTHS);
        return;
    }
    m->codes = (WmCode*)LOADER_CALLOC(l, count + 1u, sizeof(WmCode));
    if (!m->codes)
    {
        fail(r, WM_REASON_OUT_OF_MEMORY);
        return;
    }
    memset(&v, 0, sizeof(v));
    v.l = l;
    v.m = m;
    m->code_entries = r->p;
    for (uint32_t i = 0; i < count && !r->error; ++i)
        read_code(l, r, i, &v);
    wm_free(v.vals);
    wm_free(v.ctls);
    wm_free(v.locals);
}

static void read_datas(Loader* l, Reader* r)
{
    WmModule* m = l->m;
    uint32_t count = read_u32(r);
    if (l->has_data_count && count != l->data_count)
        REJECT(r, WM_REASON_DATA_COUNT_AND_DATA_LENGTHS);
    for (uint32_t i = 0; i < count && !r->error; ++i)
    {
        WmDataSegment* s = (WmDataSegment*)append(r, l, &m->datas, &m->data_count, sizeof(WmDataSegment));
        uint32_t flags;
        if (!s)
            return;
        flags = read_u32(r);
        if (flags > 2u)
            fail(r, WM_REASON_DATA_SEGMENT_KIND);
        s->mode = flags == 1u ? WM_SEGMENT_PASSIVE : WM_SEGMENT_ACTIVE;
        if (s->mode == WM_SEGMENT_ACTIVE)
        {
            if ((flags == 2u ? read_u32(r) : 0) >= m->memory_count)
                fail(r, E_UNKNOWN_MEMORY);
            s->offset = read_const(l, r, WM_I32);
        }
        s->size = read_u32(r);
        s->data = skip(r, s->size);
    }
}

/* Where each known section may appear: 1 type ... 12 data count, between element and code. */
static const uint8_t WM_ROM SECTION_ORDER[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 10};

typedef void (*SectionReader)(Loader* l, Reader* r);

static void read_data_count(Loader* l, Reader* r)
{
    l->has_data_count = 1;
    l->data_count = read_u32(r);
}

static void read_custom(Loader* l, Reader* r)
{
    uint32_t length;
    (void)l;
    (void)read_name(r, &length);
    r->p = r->end;
}

static const SectionReader SECTIONS[] = {read_custom,  read_types,   read_imports, read_functions, read_tables,
                                         read_memories, read_globals, read_exports, read_start,     read_elems,
                                         read_codes,   read_datas,   read_data_count};

static int load(Loader* l)
{
    WmModule* m = l->m;
    WmEngine* engine = wm_engine_of_module(m);
    Reader r = READER(m->bytes, m->bytes + m->size, engine);
    uint8_t last = 0;
    uint8_t has_codes = 0;
    static const uint8_t header[8] = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

    if (m->size < 4u || !wm_bytes_equal(m->bytes, 4u, header, 4u))
        return WM_FAIL_IN(engine, MAGIC_HEADER);
    if (m->size < 8u || !wm_bytes_equal(m->bytes + 4, 4u, header + 4, 4u))
        return WM_FAIL_IN(engine, UNKNOWN_BINARY_VERSION);
    r.p += 8;
    while (r.p < r.end && !r.error)
    {
        uint8_t id = read_u8(&r);
        uint32_t size = read_u32(&r);
        Reader section;
        if (r.error)
            break;
        if ((uint32_t)(r.end - r.p) < size)
            return WM_FAIL_IN(engine, LENGTH_OUT_OF_BOUNDS);
        section.p = r.p;
        section.end = r.p + size;
        section.error = 0;
        READER_IN(&section, engine);
        r.p += size;
        if (id >= sizeof(SECTION_ORDER))
            return WM_FAIL_IN(engine, SECTION_ID);
        if (id != 0)
        {
            uint8_t order = WM_ROM8(SECTION_ORDER + id);
            if (order <= last)
                return WM_FAIL_IN(engine, UNEXPECTED_CONTENT);
            last = order;
        }
        has_codes |= id == 10u;
        SECTIONS[id](l, &section);
        if (!section.error && section.p != section.end)
            REJECT(&section, WM_REASON_SECTION_SIZE_MISMATCH);
        fail_as(&r, section.error);
    }
    if (!has_codes && l->defined_funcs != 0)
        fail(&r, WM_REASON_FUNCTION_AND_CODE_LENGTHS);
    if (l->has_data_count && l->data_count != m->data_count)
        REJECT(&r, WM_REASON_DATA_COUNT_AND_DATA_LENGTHS);
    return r.error;
}

/* Arrays grow by doubling while the module loads (append); once it is loaded each keeps only its elements. */
static void trim(void* array, uint32_t count, size_t size)
{
    void** at = (void**)array;
    void* fit;
    if (!*at || !count)
        return;
    fit = wm_realloc(*at, (size_t)count * size);
    if (fit)
        *at = fit;
}

static void free_module(WmModule* m);

/* A module of store, or with store NULL one shared in engine (store's engine when it has one). */
static int load_module(WmModule** out, WmEngine* engine, WmStore* store, const uint8_t* bytes, uint32_t size)
{
    int result;
    *out = NULL;
    if (size >= WM_SIDE_MAX)
        return WM_FAIL_IN(engine, PROGRAM_TOO_BIG);
    Loader l = {.store = store};
#if WM_STORE_BYTES
    l.m = (WmModule*)(store ? wm_store_calloc(store, 1, sizeof(WmModule)) : wm_engine_calloc(engine, 1, sizeof(WmModule)));
    if (l.m)
    {
        l.m->engine = engine;
        ++engine->modules;
    }
#else
    l.m = (WmModule*)wm_store_calloc(store, 1, sizeof(WmModule));
#endif
    if (!l.m)
        return E_MEMORY_IN(engine);
    l.m->bytes = bytes;
    l.m->size = size;
    l.m->start = WM_NONE;
    result = load(&l);
    wm_free(l.declared);
    if (result)
    {
        free_module(l.m);
        return result;
    }
    trim(&l.m->types, l.m->type_count, sizeof(WmType));
    trim(&l.m->imports, l.m->import_count, sizeof(WmImport));
    trim(&l.m->func_types, l.m->func_count, sizeof(uint32_t));
    trim(&l.m->tables, l.m->table_count, sizeof(WmTableType));
    trim(&l.m->globals, l.m->global_count, sizeof(WmGlobalType));
    trim(&l.m->exports, l.m->export_count, sizeof(WmExport));
    trim(&l.m->elems, l.m->elem_count, sizeof(WmElemSegment));
    trim(&l.m->datas, l.m->data_count, sizeof(WmDataSegment));
    trim(&l.m->side, l.m->side_count, sizeof(WmSide));
    *out = l.m;
    return 0;
}

/* Memory of programs before code (decision 3): with no room for a module, predecoded code goes first. */
static int load_in(WmModule** out, WmEngine* engine, WmStore* store, const uint8_t* bytes, uint32_t size)
{
    int result;
    while ((result = load_module(out, engine, store, bytes, size)) && result == -WM_ENOMEM &&
           wm_code_drop_one_in(engine))
        ;
    if (!result)
    {
        wm_store_link(store, WM_LIST(modules), &(*out)->owned);
        if (engine->code_images)
        {
            uint32_t args[2u * WM_POINTER_CELLS + 1u];
            wm_args_set_pointer(args, *out);
            wm_args_set_pointer(args + WM_POINTER_CELLS, bytes);
            args[2u * WM_POINTER_CELLS] = size;
            (void)wm_object_call(engine->code_images, WM_CODE_LOADED, args);
        }
    }
    return result;
}

int wm_module_load(WmModule** out, WmStore* store, const uint8_t* bytes, uint32_t size)
{
    return load_in(out, wm_engine_of_store(store), store, bytes, size);
}

WmEngine* wm_module_engine(const WmModule* module) { return wm_engine_of_module(module); }

/* Without WM_STORE_BYTES only the default engine: its shared modules, as wm_module_load without a store. */
int wm_module_load_in(WmEngine* engine, WmModule** out, const uint8_t* bytes, uint32_t size)
{
    if (WM_STORE_BYTES)
        return load_in(out, engine, NULL, bytes, size);
    if (engine != &wm_engine)
    {
        *out = NULL;
        return wm_fail_in(engine, WM_EUNSUPPORTED, WM_REASON_ENGINE_NEEDS_STORE_BYTES);
    }
    return wm_module_load(out, NULL, bytes, size);
}

void wm_module_on_unused(WmModule* m, void (*unused)(void* context, WmModule* module), void* context)
{
    m->unused = unused;
    m->unused_context = context;
}

uint32_t wm_module_instance_count(const WmModule* m) { return m->instance_count; }

void wm_module_instance_gone(WmModule* m)
{
    if (m->unused)
        m->unused(m->unused_context, m);
}

void wm_module_free(WmModule* m)
{
    if (!m)
        return;
    WmEngine* engine = wm_engine_of_module(m);
    if (engine->code_images)
    {
        uint32_t args[WM_POINTER_CELLS];
        wm_args_set_pointer(args, m);
        (void)wm_object_call(engine->code_images, WM_CODE_FREED, args);
    }
    wm_store_unlink(&m->owned, WM_LIST(modules));
#if WM_PREDECODE
    if (WM_RUNS_FAST(m))
        engine->fast->remove_module(engine, m);
#endif
    free_module(m);
}

/* Release the parser's allocations, including for a module that never finished loading. */
static void free_module(WmModule* m)
{
#if WM_STORE_BYTES
    --m->engine->modules;
#endif
    if (m->codes)
        for (uint32_t i = 0; i < m->func_count - m->func_imports; ++i)
            wm_free(m->codes[i].local_offsets);
    wm_free(m->types);
    wm_free(m->imports);
    wm_free(m->func_types);
    wm_free(m->codes);
    wm_free(m->tables);
    wm_free(m->globals);
    wm_free(m->exports);
    wm_free(m->elems);
    wm_free(m->datas);
    wm_free(m->side);
    wm_free(m);
}

int wm_module_predecoded(const WmModule* m)
{
#if WM_PREDECODE
    if (!m->predecode_tried)
        return WM_FAIL_IN(wm_engine_of_module(m), NOT_PREDECODED_BEFORE_INSTANCE);
    return m->predecode_result;
#else
    return WM_FAIL_IN(wm_engine_of_module(m), NO_PREDECODING);
#endif
}

uint32_t wm_module_code_bytes(const WmModule* m)
{
    size_t bytes;
    if (!m)
        return 0;
    bytes = m->side ? (size_t)m->side_count * sizeof(WmSide) : 0u;
    if (m->codes)
        for (uint32_t i = 0; i < m->func_count - m->func_imports; ++i)
        {
            const WmCode* c = &m->codes[i];
            if (c->local_offsets)
                bytes += ((size_t)c->local_count + 1u) * sizeof(uint32_t);
            if (c->records && !c->mapped)
                bytes += (size_t)c->record_cells * sizeof(WmCell);
        }
    return (uint32_t)bytes;
}

/*
 * Function index (of the module's own) validated once more against a copy
 * of the module whose side table starts empty, up to stop if not NULL,
 * noting the stack's height before each instruction in heights if not NULL.
 * The copy's side table and the validator's arrays are the caller's.
 */
static int validate_again(const WmModule* m, uint32_t index, const uint8_t* stop, uint16_t* heights,
                               WmModule* shadow, Validator* v)
{
    Loader l;
    Reader r;
    uint32_t entries = 0;
    /* Its entries are as many as at load: with the register loop their table is made at that size at once (decision 43). */
    if (WM_PREDECODE)
    {
        uint32_t defined = m->func_count - m->func_imports;
        entries = (index + 1u < defined ? m->codes[index + 1u].side : m->side_count) - m->codes[index].side;
    }
    *shadow = *m;
    memset(&l, 0, sizeof(l));
    memset(v, 0, sizeof(*v));
    shadow->side = NULL;
    shadow->side_count = 0;
    if (entries && !(shadow->side = (WmSide*)wm_engine_malloc(wm_engine_of_module(m), (size_t)entries * sizeof(WmSide))))
        return WM_FAIL_IN(wm_engine_of_module(m), OUT_OF_MEMORY);
    v->side_room = entries;
    l.m = shadow;
    l.again = 1;
    l.has_data_count = 1;
    l.data_count = m->data_count;
    v->l = &l;
    v->m = shadow;
    v->stop = stop;
#if WM_PREDECODE
    v->heights = heights;
#else
    (void)heights;
#endif
    r.p = m->code_entries;
    r.end = m->bytes + m->size;
    r.error = 0;
    READER_IN(&r, wm_engine_of_module(m));
    for (uint32_t i = 0; i < index && !r.error; ++i)
        skip(&r, read_u32(&r));
    read_code(&l, &r, index, v);
    /* The loader and reader were this call's: only the validator's arrays go back. */
    v->l = NULL;
    v->r = NULL;
    return r.error;
}

#if WM_PREDECODE
/* The stack's height before each instruction of function index (of the module's own), in their order. */
int wm_code_heights(const WmModule* m, uint32_t index, uint16_t* heights)
{
    WmModule shadow;
    Validator v;
    int result = validate_again(m, index, NULL, heights, &shadow, &v);
    wm_free(v.vals);
    wm_free(v.ctls);
    wm_free(v.locals);
    wm_free(shadow.side);
    return result;
}
#endif

#if WM_PREDECODE
/*
 * One function's side table entries, made again. *out (wm_free) holds
 * them, NULL when the function has none.
 */
int wm_code_side(const WmModule* m, uint32_t index, WmSide** out)
{
    WmModule shadow;
    Validator v;
    int result = validate_again(m, index, NULL, NULL, &shadow, &v);
    wm_free(v.vals);
    wm_free(v.ctls);
    wm_free(v.locals);
    if (result)
    {
        wm_free(shadow.side);
        shadow.side = NULL;
    }
    *out = shadow.side;
    return result;
}
#endif

/*
 * What function index (of the module's own) holds at the instruction that
 * starts at offset in the module: validated again up to it. NULL, or
 * -WM_EMISMATCH when no reachable instruction starts there.
 */
int wm_code_stack(const WmModule* m, uint32_t index, uint32_t offset, WmCodeStack* out)
{
    WmModule shadow;
    Validator v;
    int result;
    memset(out, 0, sizeof(*out));
    if (index >= m->func_count - m->func_imports || offset >= m->size)
        return WM_FAIL_IN(wm_engine_of_module(m), SNAPSHOT_MISMATCH);
    result = validate_again(m, index, m->bytes + offset, NULL, &shadow, &v);
    wm_free(shadow.side);
    wm_free(v.ctls);
    if (!result && !v.stopped)
        result = WM_FAIL_IN(wm_engine_of_module(m), SNAPSHOT_MISMATCH);
    if (result)
    {
        wm_free(v.vals);
        wm_free(v.locals);
        return result;
    }
    out->side = m->codes[index].side + shadow.side_count;
    out->prev = v.prev ? (uint32_t)(v.prev - m->bytes) : WM_NONE;
    out->types = v.vals;
    out->count = v.val_count;
    out->slots = v.slots;
    out->locals = v.locals;
    out->local_count = v.local_count;
    return 0;
}

/* What an import or export of this kind and index is (decision 23). */
static void extern_type(const WmModule* m, uint8_t kind, uint32_t index, WmExternType* out)
{
    const WmLimits* limits = NULL;
    out->kind = kind;
    out->index = index;
    switch (kind)
    {
    case WM_EXTERN_FUNC:
    {
        const WmType* t = &m->types[m->func_types[index]];
        out->params = t->params;
        out->results = t->results;
        out->param_count = t->param_count;
        out->result_count = t->result_count;
        break;
    }
    case WM_EXTERN_TABLE:
        out->type = m->tables[index].type;
        limits = &m->tables[index].limits;
        break;
    case WM_EXTERN_MEMORY:
        limits = &m->memory;
        out->page_log2 = m->memory.page_log2;
        break;
    default:
        out->type = m->globals[index].type;
        out->mutable_ = m->globals[index].mutable_;
        break;
    }
    if (limits)
    {
        out->min = limits->min;
        out->max = limits->max;
        out->has_max = limits->has_max;
    }
}

int wm_module_import_type(const WmModule* m, const char* name, const uint8_t** params, uint32_t* param_count,
                          const uint8_t** results, uint32_t* result_count)
{
    for (uint32_t i = 0; i < m->import_count; ++i)
    {
        const WmImport* imp = &m->imports[i];
        if (imp->kind == WM_EXTERN_FUNC && (const char*)imp->name == name)
        {
            const WmType* t = &m->types[m->func_types[imp->index]];
            *params = t->params;
            *param_count = t->param_count;
            *results = t->results;
            *result_count = t->result_count;
            return 1;
        }
    }
    return 0;
}

uint32_t wm_module_imports(const WmModule* m, uint32_t index, WmExternType* out)
{
    if (out && index < m->import_count)
    {
        const WmImport* imp = &m->imports[index];
        memset(out, 0, sizeof(*out));
        out->module = (const char*)imp->module;
        out->module_length = imp->module_length;
        out->name = (const char*)imp->name;
        out->name_length = imp->name_length;
        extern_type(m, imp->kind, imp->index, out);
    }
    return m->import_count;
}

uint32_t wm_module_exports(const WmModule* m, uint32_t index, WmExternType* out)
{
    if (out && index < m->export_count)
    {
        const WmExport* exp = &m->exports[index];
        memset(out, 0, sizeof(*out));
        out->name = (const char*)exp->name;
        out->name_length = exp->name_length;
        extern_type(m, exp->kind, exp->index, out);
    }
    return m->export_count;
}

/* A memory or table by its index, named by its import when it is one. */
static uint32_t defined(const WmModule* m, uint8_t kind, uint32_t index, WmExternType* out)
{
    uint32_t count = kind == WM_EXTERN_MEMORY ? m->memory_count : m->table_count;
    if (!out || index >= count)
        return count;
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < m->import_count; ++i)
        if (m->imports[i].kind == kind && m->imports[i].index == index)
        {
            out->module = (const char*)m->imports[i].module;
            out->module_length = m->imports[i].module_length;
            out->name = (const char*)m->imports[i].name;
            out->name_length = m->imports[i].name_length;
        }
    extern_type(m, kind, index, out);
    return count;
}

uint32_t wm_module_memories(const WmModule* m, uint32_t index, WmExternType* out)
{
    return defined(m, WM_EXTERN_MEMORY, index, out);
}

uint32_t wm_module_tables(const WmModule* m, uint32_t index, WmExternType* out)
{
    return defined(m, WM_EXTERN_TABLE, index, out);
}

/* The module was read once already: its sections are whole. */
uint32_t wm_module_custom_sections(const WmModule* m, const char* name, uint32_t name_length, uint32_t index,
                                   const uint8_t** bytes, uint32_t* size)
{
    Reader r = READER(m->bytes + 8, m->bytes + m->size, wm_engine_of_module(m));
    uint32_t count = 0;
    while (r.p < r.end && !r.error)
    {
        uint8_t id = read_u8(&r);
        Reader section;
        uint32_t length;
        const uint8_t* own;
        length = read_u32(&r);
        section.p = skip(&r, length);
        section.end = r.p;
        section.error = 0;
        READER_IN(&section, READER_ENGINE(&r));
        if (r.error || id != 0u)
            continue;
        own = read_name(&section, &length);
        if (section.error || !wm_bytes_equal(own, length, (const uint8_t*)name, name_length))
            continue;
        if (count++ == index)
        {
            *bytes = section.p;
            *size = (uint32_t)(section.end - section.p);
        }
    }
    return count;
}

/* Custom sections are not validated: the name section is read with every bound checked. */
const char* wm_func_name(const WmModule* m, uint32_t index, uint32_t* length)
{
    const uint8_t* names;
    uint32_t size;
    Reader r = READER(NULL, NULL, NULL);
    if (!m || !wm_module_custom_sections(m, "name", 4u, 0, &names, &size))
        return NULL;
    r.p = names;
    r.end = names + size;
    READER_IN(&r, wm_engine_of_module(m));
    while (r.p < r.end)
    {
        uint8_t id = read_u8(&r);
        uint32_t size = read_u32(&r);
        /* The subsection on its own, so nothing is read past it. */
        Reader sub = READER(r.p, NULL, READER_ENGINE(&r));
        sub.end = skip(&r, size) + size;
        if (r.error)
            return NULL;
        /* Subsection 1: the function names, by index. */
        if (id == 1u)
        {
            uint32_t count = read_u32(&sub);
            while (count-- && !sub.error)
            {
                uint32_t i = read_u32(&sub);
                uint32_t n = read_u32(&sub);
                const char* name = (const char*)skip(&sub, n);
                if (!sub.error && i == index)
                {
                    *length = n;
                    return name;
                }
            }
            return NULL;
        }
    }
    return NULL;
}

/*
 * How deep the calls from export name can go: the stack's bytes and the
 * frames a runtime needs for them (wm_runtime_new), over every path of
 * calls; a call through a table may reach any function of its type, a host
 * function takes its arguments' or results' room (what it calls back is
 * not counted). -WM_ELIMIT when they have no bound: calls can come back to
 * a function on their path, or go through a table the host can fill (one
 * imported or exported, or filled from a global). The functions are
 * validated again, once each.
 */
int wm_module_stack_need(const WmModule* m, const char* name, uint32_t length, uint32_t* stack_bytes,
                         uint32_t* frames)
{
    uint32_t root = WM_NONE;
    uint32_t* first;
    uint32_t* need;
    uint32_t* depth;
    uint32_t* base;
    uint8_t* in_table;
    uint8_t* open;
    uint8_t any_in_table = 0;
    WmModule shadow;
    Validator v;
    Loader l;
    Reader r;
    int result;
    uint32_t before = 0;
    int converged = 0;

    for (uint32_t i = 0; i < m->export_count; ++i)
        if (m->exports[i].kind == WM_EXTERN_FUNC &&
            wm_bytes_equal(m->exports[i].name, m->exports[i].name_length, (const uint8_t*)name, length))
            root = m->exports[i].index;
    if (root == WM_NONE)
        return WM_FAIL_IN(wm_engine_of_module(m), UNKNOWN_EXPORT);
    /* For every function, imports first: its first call, then what it needs (slots from its frame's start, frames). */
    first = (uint32_t*)wm_engine_calloc(wm_engine_of_module(m), m->func_count + 1u, 4u * sizeof(uint32_t) + 2u);
    if (!first)
        return WM_FAIL_IN(wm_engine_of_module(m), OUT_OF_MEMORY);
    need = first + m->func_count + 1u;
    depth = need + m->func_count;
    base = depth + m->func_count;
    /* What a table can hold: the functions its segments name; one the host can write (imported or exported) anything. */
    in_table = (uint8_t*)(base + m->func_count + 1u);
    /* Reaches a call through such a table: no bound. */
    open = in_table + m->func_count + 1u;
    for (uint32_t i = 0; i < m->export_count; ++i)
        if (m->exports[i].kind == WM_EXTERN_TABLE)
            any_in_table = 1;
    if (m->table_imports)
        any_in_table = 1;
    for (uint32_t i = 0; i < m->elem_count; ++i)
    {
        const uint8_t* p = m->elems[i].items;
        for (uint32_t k = 0; k < m->elems[i].count; ++k)
        {
            uint32_t f = WM_NONE;
            if (!m->elems[i].expressions)
                f = wm_leb_u32(&p);
            else if (WM_RD8(p) == WM_OP_REF_FUNC)
            {
                ++p;
                f = wm_leb_u32(&p);
                ++p;
            }
            else if (WM_RD8(p) == WM_OP_REF_NULL)
                p += 3;
            else
            {
                /* Not a constant function: from a global the host made. */
                any_in_table = 1;
                break;
            }
            if (f < m->func_count)
                in_table[f] = 1;
        }
    }
    for (uint32_t f = 0; f < m->func_imports; ++f)
    {
        const WmType* t = WM_TYPE(m, m->func_types[f]);
        need[f] = t->param_slots > t->result_slots ? t->param_slots : t->result_slots;
    }

    /* Each function of the module's own validated again: its frame's top, and its calls. */
    shadow = *m;
    shadow.side = NULL;
    shadow.side_count = 0;
    memset(&l, 0, sizeof(l));
    memset(&v, 0, sizeof(v));
    l.m = &shadow;
    l.again = 1;
    v.note = note_call;
    l.has_data_count = 1;
    l.data_count = m->data_count;
    v.l = &l;
    v.m = &shadow;
    r.p = m->code_entries;
    r.end = m->bytes + m->size;
    r.error = 0;
    READER_IN(&r, wm_engine_of_module(m));
    for (uint32_t f = m->func_imports; f < m->func_count && !r.error; ++f)
    {
        first[f] = v.call_count;
        read_code(&l, &r, f - m->func_imports, &v);
        /* Its operands start above its parameters and locals. */
        base[f] = l.scratch.param_slots + l.scratch.local_slots;
        need[f] = base[f] + l.scratch.max_stack;
        wm_free(shadow.side);
        shadow.side = NULL;
        shadow.side_count = 0;
    }
    first[m->func_count] = v.call_count;
    result = r.error;
    wm_free(v.vals);
    wm_free(v.ctls);
    wm_free(v.locals);

    /*
     * Raised along the calls until nothing changes: a call puts the callee's
     * frame where its arguments are, the height there less them. Every call
     * adds a frame, so frames still growing after twice as many rounds as
     * there are functions come round a loop of calls.
     */
    for (uint32_t round = 0; !result && round < 2u * m->func_count + 1u; ++round)
    {
        int changed = 0;
        if (round == m->func_count)
            before = depth[root];
        for (uint32_t f = m->func_imports; f < m->func_count; ++f)
        {
            for (uint32_t c = first[f]; c < first[f + 1u]; ++c)
            {
                const StackCall* call = &v.calls[c];
                if (call->func == WM_NONE && any_in_table && !open[f])
                    open[f] = 1, changed = 1;
                for (uint32_t g = 0; g < m->func_count; ++g)
                {
                    const WmType* t = WM_TYPE(m, m->func_types[g]);
                    uint32_t at;
                    if (call->func != WM_NONE ? g != call->func : !in_table[g] || t != WM_TYPE(m, call->type))
                        continue;
                    at = base[f] + call->height - t->param_slots + need[g];
                    if (at > need[f])
                        need[f] = at, changed = 1;
                    if (g >= m->func_imports && depth[g] + 1u > depth[f])
                        depth[f] = depth[g] + 1u, changed = 1;
                    if (open[g] && !open[f])
                        open[f] = 1, changed = 1;
                }
            }
        }
        if (!changed)
        {
            converged = 1;
            break;
        }
    }
    if (!result && ((!converged && depth[root] != before) || open[root]))
        result = WM_FAIL_IN(wm_engine_of_module(m), STACK_UNBOUNDED);
    if (!result)
    {
        *stack_bytes = 4u * need[root];
        *frames = depth[root];
    }
    wm_free(v.calls);
    wm_free(first);
    return result;
}
