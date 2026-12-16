/*
 * Snapshots: the state of a suspended call, written so that any build of
 * the engine can go on from it, on any chip. Positions are offsets in the
 * module's bytes and side table indices, which depend on the module alone;
 * functions are indices; everything is little-endian and holds no host
 * address.
 *
 * A snapshot is of the instance given and every instance linked to it
 * (decision 23), its group: those whose functions its function imports
 * bind to or its tables and globals hold, and theirs, breadth first in
 * import order. The memories, tables and mutable globals they use, their
 * own and imported, are written once each, in the order the group meets
 * them. Functions are numbered across the group, instance by instance, as
 * each numbers its own (imports first).
 *
 *   header   magic "WMS1", version, reference slots, the instances and the
 *            hash of each one's module, the memories and each one's page
 *            size and pages, stack slots, frames
 *   call     the suspended call: entry function, base, depth, and where it
 *            stands (function, offset, side index, frame and stack slots)
 *   frames   the calls below it, outermost first
 *   stack    the used slots
 *   memories each: runs of (zero bytes, data bytes, data); or, for a state
 *            snapshot that leaves the memory where it is, one run of
 *            (0xFFFFFFFF, 0xFFFFFFFF)
 *   globals  the mutable globals
 *   tables   the tables: size, then each element
 *   dropped  each instance's: one byte per element segment, then per data
 *            segment
 *   crc      CRC-32 of all of the above
 *
 * A function reference on the value stack is written as its number plus
 * one (0 for null), in the first of its slots, as in globals and tables; a
 * host function by the first function import bound to it; an externref as
 * the host's value. References change the stack's layout: a
 * module that can have them there loads only into a build with references
 * as wide. C programs have none.
 *
 * Where the module is validated, so is a snapshot (decision 11): each frame
 * against what its function's code holds at its position.
 */
#include "wm_internal.h"

#include <stdlib.h>

#define WM_SNAPSHOT_MAGIC 0x31534D57u /* "WMS1" */
#define WM_SNAPSHOT_VERSION 3u
/* Zero runs shorter than this are written as data. */
#define MIN_ZERO_RUN 32u


typedef struct Stream
{
    WmSnapshotWrite write;
    WmSnapshotRead read;
    void* context;
    int error;
    uint32_t crc;
} Stream;

/* CRC-32 (the polynomial of zlib and Ethernet), half a byte at a time: a table of 64 bytes. */
static const uint32_t WM_ROM crc_nibbles[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

uint32_t wm_crc32(uint32_t crc, const void* data, uint32_t size)
{
    const uint8_t* p = (const uint8_t*)data;
    for (uint32_t i = 0; i < size; ++i)
    {
        crc = WM_ROM32(&crc_nibbles[(crc ^ p[i]) & 15u]) ^ (crc >> 4);
        crc = WM_ROM32(&crc_nibbles[(crc ^ (p[i] >> 4)) & 15u]) ^ (crc >> 4);
    }
    return crc;
}

static void crc_add(Stream* s, const void* data, uint32_t size) { s->crc = wm_crc32(s->crc, data, size); }

static void put(Stream* s, const void* data, uint32_t size)
{
    if (!s->error && size)
    {
        crc_add(s, data, size);
        s->error = s->write(s->context, data, size);
    }
}

static void put32(Stream* s, uint32_t value)
{
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    put(s, bytes, 4);
}

static void put64(Stream* s, uint64_t value)
{
    put32(s, (uint32_t)value);
    put32(s, (uint32_t)(value >> 32));
}

static void get(Stream* s, void* data, uint32_t size)
{
    if (!s->error && size)
        s->error = s->read(s->context, data, size);
    if (s->error)
        memset(data, 0, size);
    else
        crc_add(s, data, size);
}

static uint32_t get32(Stream* s)
{
    uint8_t b[4];
    get(s, b, 4);
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static uint64_t get64(Stream* s)
{
    uint64_t low = get32(s);
    return low | ((uint64_t)get32(s) << 32);
}

/* FNV-1a of the module's bytes: a snapshot loads only into the module it came from. */
static uint32_t module_hash(const WmModule* m)
{
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < m->size; ++i)
        hash = (hash ^ WM_RD8(m->bytes + i)) * 16777619u;
    return hash;
}

/* A function object of this instance by its index, or WM_NONE: one of its own (decision 33), or an import's. */
static uint32_t func_index(const WmInstance* inst, const WmFunc* f)
{
    const WmModule* m = inst->module;
    if (f->instance == inst && f->code)
    {
        uint32_t k = m->func_imports + (uint32_t)(f->code - m->codes);
        if (k < m->func_count && inst->funcs[k] == f)
            return k;
    }
    for (uint32_t i = 0; i < m->func_imports; ++i)
        if (inst->funcs[i] == f)
            return i;
    return WM_NONE;
}

/* The type of a function that runs, its code in its instance. */
static const WmType* code_type(const WmCode* code, const WmInstance* inst)
{
    const WmModule* m = inst->module;
    return WM_TYPE(m, m->func_types[m->func_imports + (uint32_t)(code - m->codes)]);
}

/* The instance a snapshot is of and those linked to it, and what they use (once each). */
typedef struct Group
{
    WmInstance** insts;
    uint32_t count;
    /* The number of each instance's first function across the group. */
    uint32_t* bases;
    WmMemory** memories;
    uint32_t memory_count;
    WmTable** tables;
    uint32_t table_count;
    /* Mutable only. */
    WmGlobal** globals;
    uint32_t global_count;
    uint8_t stack_refs;
} Group;

/* Adds item to the list unless it is there: 0 when out of memory. */
static int add(WmEngine* engine, void*** list, uint32_t* count, void* item)
{
    void** more;
    for (uint32_t i = 0; i < *count; ++i)
        if ((*list)[i] == item)
            return 1;
    if (!(more = (void**)wm_engine_realloc(engine, *list, ((size_t)*count + 1u) * sizeof(void*))))
        return 0;
    more[(*count)++] = item;
    *list = more;
    return 1;
}

static void group_free(Group* g)
{
    wm_free(g->insts), wm_free(g->bases), wm_free(g->memories), wm_free(g->tables), wm_free(g->globals);
}

/* The instance of a function reference, to the group. */
static int add_ref(WmEngine* engine, Group* g, uint8_t type, uintptr_t ref)
{
    const WmFunc* f = (const WmFunc*)ref;
    return type != WM_FUNCREF || !f || !f->instance || add(engine, (void***)&g->insts, &g->count, f->instance);
}

/* The group of inst, the same for the same links: what a snapshot is written of and read into. */
static int group_make(Group* g, WmInstance* inst)
{
    WmEngine* engine = wm_engine_of_store(inst->owned.store);
    int ok = add(engine, (void***)&g->insts, &g->count, inst);
    for (uint32_t i = 0; ok && i < g->count; ++i)
    {
        WmInstance* in = g->insts[i];
        const WmModule* m = in->module;
        if (wm_engine_of_store(in->owned.store) != engine)
        {
            group_free(g);
            return WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        }
        for (uint32_t k = 0; ok && k < m->func_imports; ++k)
            ok = add_ref(engine, g, WM_FUNCREF, (uintptr_t)in->funcs[k]);
        for (uint32_t k = 0; ok && k < m->table_count; ++k)
        {
            WmTable* t = in->tables[k];
            ok = add(engine, (void***)&g->tables, &g->table_count, t);
            for (uint32_t e = 0; ok && e < t->size; ++e)
                ok = add_ref(engine, g, t->type, t->elems[e]);
        }
        for (uint32_t k = 0; ok && k < m->global_count; ++k)
        {
            WmGlobal* gl = in->globals[k];
            if (gl->mutable_)
                ok = add(engine, (void***)&g->globals, &g->global_count, gl) && add_ref(engine, g, gl->type, (uintptr_t)gl->value);
        }
        if (ok && in->memory)
            ok = add(engine, (void***)&g->memories, &g->memory_count, in->memory);
        g->stack_refs |= m->stack_refs;
    }
    if (ok && (g->bases = (uint32_t*)wm_engine_malloc(engine, (size_t)g->count * sizeof(uint32_t))) != NULL)
        for (uint32_t i = 0, base = 0; i < g->count; base += g->insts[i++]->module->func_count)
            g->bases[i] = base;
    if (!ok || !g->bases)
    {
        group_free(g);
        return E_MEMORY_IN(engine);
    }
    return 0;
}

/* A function's number across the group, or WM_NONE: the instance that holds its object, else (a host's) an import bound to it. */
static uint32_t group_index(const Group* g, const WmFunc* f)
{
    for (uint32_t i = 0; i < g->count; ++i)
    {
        uint32_t index = func_index(g->insts[i], f);
        if (index != WM_NONE)
            return g->bases[i] + index;
    }
    for (uint32_t i = 0; f && !f->instance && i < g->count; ++i)
        for (uint32_t k = 0; k < g->insts[i]->module->func_imports; ++k)
            if (g->insts[i]->funcs[k] == f)
                return g->bases[i] + k;
    return WM_NONE;
}

/* The function of that number, its object made if it has none yet (decision 33): -WM_EMISMATCH past the group. */
/* A group's engine: its instances' (group_make checks they share one). */
static WmEngine* group_engine(const Group* g) { return wm_engine_of_store(g->insts[0]->owned.store); }

static int group_func(const Group* g, uint32_t number, WmFunc** out)
{
    for (uint32_t i = 0; i < g->count; ++i)
        if (number - g->bases[i] < g->insts[i]->module->func_count)
            return (*out = wm_instance_func(g->insts[i], number - g->bases[i])) ? 0 : E_MEMORY_IN(group_engine(g));
    return WM_FAIL_IN(group_engine(g), SNAPSHOT_MISMATCH);
}

/* The number of a function that runs, its code in its instance: its own index there; WM_NONE outside the group. */
static uint32_t group_number(const Group* g, const WmCode* code, const WmInstance* inst)
{
    for (uint32_t i = 0; i < g->count; ++i)
        if (g->insts[i] == inst)
            return g->bases[i] + inst->module->func_imports + (uint32_t)(code - inst->module->codes);
    return WM_NONE;
}

/*
 * The function a frame of that number runs, its code and instance: an own
 * function of an instance of the group; or (snapshots written before
 * decision 33) an import bound to code, which runs in its instance.
 */
static int group_code_at(const Group* g, uint32_t number, WmCode** code, WmInstance** inst)
{
    for (uint32_t i = 0; i < g->count; ++i)
    {
        WmInstance* in = g->insts[i];
        const WmModule* m = in->module;
        uint32_t k = number - g->bases[i];
        if (k >= m->func_count)
            continue;
        if (k >= m->func_imports)
        {
            *code = &m->codes[k - m->func_imports];
            *inst = in;
            return 1;
        }
        if (!in->funcs[k]->code)
            return 0;
        *code = in->funcs[k]->code;
        *inst = in->funcs[k]->instance;
        return 1;
    }
    return 0;
}

/* A frame as a snapshot has it: the function it runs, the offset and side table index it stands at, its first slot. */
typedef struct Place
{
    WmCode* code;
    WmInstance* inst;
    uint32_t offset;
    uint32_t side;
    uint32_t fp;
} Place;

static int place_of(const WmRuntime* rt, WmCode* code, WmInstance* inst, const uint8_t* pc, const WmSide* st,
                         const uint32_t* fp, int inplace, Place* out)
{
    const WmModule* m = inst->module;
    out->code = code;
    out->inst = inst;
    out->fp = (uint32_t)(fp - rt->stack);
#if WM_PREDECODE
    /*
     * Stopped in the loop in place in a function of the register loop, or a
     * frame of a function running in place by itself (decision 21, st not
     * NULL): its own side table, from 0.
     */
    if (inplace || (st && WM_RUNS_FAST(m)))
    {
        out->offset = (uint32_t)(pc - m->bytes);
        out->side = code->side + (uint32_t)(st - code->tail->side);
        return 0;
    }
#else
    (void)inplace;
#endif
#if WM_PREDECODE
    /* A predecoded position is a record (its function on a stack keeps them): written as the instruction it stands for. */
    if (WM_RUNS_FAST(m))
        return wm_engine_of_module(m)->fast->position(m, code, (const WmCell*)(const void*)pc,
                                                               &out->offset, &out->side);
#endif
    out->offset = (uint32_t)(pc - m->bytes);
    out->side = (uint32_t)(st - m->side);
    return 0;
}

static void put_place(Stream* s, const Group* g, const Place* p)
{
    put32(s, group_number(g, p->code, p->inst));
    put32(s, p->offset);
    put32(s, p->side);
    put32(s, p->fp);
}

/* Marks the function references among count values of types from slot on; 0, or WM_NONE past the end. */
static uint32_t mark_refs(const uint8_t* types, uint32_t count, uint32_t slot, uint32_t end, uint8_t* refs)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        uint8_t type = types[i];
        uint32_t width = wm_type_slots(type);
        if (slot + width > end)
            return WM_NONE;
        if (type == WM_FUNCREF)
            refs[slot] = 1;
        slot += width;
    }
    return slot;
}

/* Whether call index in inst goes into the frame callee: its own function, or an import bound to that code. */
static int calls(const WmInstance* inst, uint32_t index, const Place* callee)
{
    const WmModule* m = inst->module;
    if (index >= m->func_count)
        return 0;
    if (index >= m->func_imports)
        return callee->inst == inst && callee->code == &m->codes[index - m->func_imports];
    return inst->funcs[index]->code == callee->code && inst->funcs[index]->instance == callee->inst;
}

/* Two types of the group's modules (in their bytes) the same. */
static int same_type(const WmType* a, const WmType* b)
{
    return a == b || (wm_types_equal(a->params, a->param_count, b->params, b->param_count) &&
                      wm_types_equal(a->results, a->result_count, b->results, b->result_count));
}

/*
 * The frames, outermost first, with what validation says each holds at
 * its position. With check set: each position the start of a reachable
 * instruction with its own side table entry; a caller's position just
 * after a call of the function above it, whose frame starts where the
 * call's arguments are; the outermost frame at base; the stack exactly
 * as high as the innermost frame's code says. With refs (one byte a
 * slot, zeroed), where function references start on the stack.
 */
static int walk(WmEngine* engine, const Place* places, uint32_t count, uint32_t base, uint32_t stack_slots, int check,
                uint8_t* refs)
{
    int result = 0;
    WmCodeStack at;
    WmCodeStack before;
    memset(&at, 0, sizeof(at));
    memset(&before, 0, sizeof(before));
    if (check && (!count || places[0].fp != base))
        return WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
    for (uint32_t k = 0; k < count && !result; ++k)
    {
        const Place* p = &places[k];
        const WmCode* code = p->code;
        /* The code's module and its function there (decision 23: a frame may run another module's code). */
        const WmModule* m = p->inst->module;
        uint32_t index = (uint32_t)(code - m->codes);
        const uint8_t* operands;
        uint32_t operand_count;
        uint32_t operand_slots;
        uint32_t end = stack_slots;
        /* A recursion repeats its frames: what the last one found stays. */
        if (k == 0 || code != places[k - 1u].code || p->offset != places[k - 1u].offset)
        {
            wm_free(at.types), wm_free(at.locals), wm_free(before.types), wm_free(before.locals);
            memset(&before, 0, sizeof(before));
            if ((result = wm_code_stack(m, index, p->offset, &at)))
            {
                memset(&at, 0, sizeof(at));
                break;
            }
            if (k + 1u < count && (at.prev == WM_NONE || (result = wm_code_stack(m, index, at.prev, &before))))
            {
                /* Short of heap it says so (the task waits, wasm-rtos decision 19); a caller not at a call is invalid. */
                memset(&before, 0, sizeof(before));
                if (!result)
                    result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
                break;
            }
        }
        if (check && at.side != p->side)
            result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        operands = at.types;
        operand_count = at.count;
        operand_slots = at.slots;
        if (k + 1u < count)
        {
            /* A caller: what it held before its call, the call's arguments (and call_indirect's index) aside. */
            const Place* next = &places[k + 1u];
            const uint8_t* call = m->bytes + at.prev + 1;
            uint8_t op = WM_RD8(call - 1);
            /* call's function index, or call_indirect's type index. */
            uint32_t index = op == WM_OP_CALL || op == WM_OP_CALL_INDIRECT ? wm_leb_u32(&call) : 0;
            const WmType* next_type = code_type(next->code, next->inst);
            uint32_t args = next_type->param_count + (op == WM_OP_CALL_INDIRECT);
            uint32_t arg_slots = next->code->param_slots + (op == WM_OP_CALL_INDIRECT);
            if (op != WM_OP_CALL && op != WM_OP_CALL_INDIRECT)
                result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
            else if (check && op == WM_OP_CALL && !calls(p->inst, index, next))
                result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
            else if (check && op == WM_OP_CALL_INDIRECT && !same_type(next_type, &m->types[index]))
                result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
            else if (before.count < args || before.slots < arg_slots)
                result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
            operands = before.types;
            operand_count = before.count - args;
            operand_slots = before.slots - arg_slots;
            end = next->fp;
            if (check && next->fp != p->fp + code->param_slots + code->local_slots + operand_slots)
                result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        }
        else if (check && stack_slots != p->fp + code->param_slots + code->local_slots + operand_slots)
            result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        if (!result && refs)
        {
            uint32_t slot = mark_refs(at.locals, at.local_count, p->fp, end, refs);
            if (slot == WM_NONE || mark_refs(operands, operand_count, slot, end, refs) == WM_NONE)
                result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        }
    }
    wm_free(at.types), wm_free(at.locals), wm_free(before.types), wm_free(before.locals);
    return result;
}

/* A position read back, checked roughly against the module and the stack; walk checks the rest. */
static int get_place(Stream* s, const Group* g, Place* out, uint32_t stack_slots)
{
    const WmModule* m;
    uint32_t index = get32(s);
    out->offset = get32(s);
    out->side = get32(s);
    out->fp = get32(s);
    if (s->error)
        return s->error;
    if (!group_code_at(g, index, &out->code, &out->inst))
        return WM_FAIL_IN(group_engine(g), SNAPSHOT_MISMATCH);
    m = out->inst->module;
    if (out->offset >= m->size || out->code->body > m->bytes + out->offset ||
        out->code->end < m->bytes + out->offset || out->side > m->side_count || out->fp > stack_slots)
        return WM_FAIL_IN(group_engine(g), SNAPSHOT_MISMATCH);
    return 0;
}

static void set_place(WmRuntime* rt, const Place* p, WmCode** code, WmInstance** inst, const uint8_t** pc,
                      const WmSide** st, uint32_t** fp)
{
    const WmModule* m = p->inst->module;
    *code = p->code;
    *inst = p->inst;
    *fp = rt->stack + p->fp;
    *pc = m->bytes + p->offset;
    /* A predecoded module keeps only the count of its side table: to_record makes the position a record. */
    *st = m->side ? m->side + p->side : NULL;
}

#if WM_PREDECODE
/*
 * A position in a predecoded function, read as its instruction: now its
 * record. The records are made here, once every frame is on the runtime,
 * so that making some cannot drop others the snapshot stopped in.
 */
static int to_record(WmCode* code, WmInstance* inst, const uint8_t** pc, const WmSide** st, uint8_t* inplace,
                          int makes_code)
{
    WmModule* m = inst->module;
    const WmFast* fast = wm_engine_of_module(m)->fast;
    int result = 0;
    if (!WM_RUNS_FAST(m))
        return 0;
    if (code->records || makes_code)
        result = fast->load(m, code);
    if (!(code->records || makes_code) || result == -WM_ENOMEM)
    {
        /* Without records (decision 21): the function runs in place by itself, here too. */
        WmTail* tail;
        if ((result = fast->side(m, code, &tail)))
            return result;
        *st = tail->side + fast->sides_before(m, code, (uint32_t)(*pc - m->bytes));
        if (inplace)
            *inplace = 2;
        return 0;
    }
    if (result)
        return result;
    {
        /* A segment's start is its SEG; anywhere else (the top frame only) the loop in place goes on. */
        WmTail* tail;
        WmPlace e;
        uint32_t offset = (uint32_t)(*pc - m->bytes);
        if (fast->place_near(m, code, offset, &e, NULL) && !e.charge)
        {
            *pc = (const uint8_t*)(const void*)(code->records + e.cell);
            *st = NULL;
            return 0;
        }
        if (!inplace)
            return WM_FAIL_IN(wm_engine_of_store(inst->owned.store), SNAPSHOT_MISMATCH);
        if ((result = fast->side(m, code, &tail)))
            return result;
        *st = tail->side + fast->sides_before(m, code, offset);
        *inplace = 1;
        return 0;
    }
}
#endif

/* funcref: the function's number plus one, 0 for null; externref as it is. WM_NONE: not the group's. */
static uint64_t put_ref_index(const Group* g, uint8_t type, uintptr_t ref)
{
    uint32_t index;
    if (type != WM_FUNCREF || ref == 0)
        return (uint64_t)ref;
    index = group_index(g, (const WmFunc*)ref);
    return index == WM_NONE ? WM_NONE : (uint64_t)index + 1u;
}

static int get_ref_index(const Group* g, uint8_t type, uint64_t value, uintptr_t* out)
{
    WmFunc* f;
    int result;
    if (type != WM_FUNCREF || value == 0)
    {
        *out = (uintptr_t)value;
        return 0;
    }
    if (value > 0xFFFFFFFFu)
        return WM_FAIL_IN(group_engine(g), SNAPSHOT_MISMATCH);
    if ((result = group_func(g, (uint32_t)(value - 1u), &f)))
        return result;
    *out = (uintptr_t)f;
    return 0;
}

/* The memory section of a state snapshot: the memory stays where it is. */
#define KEPT_MEMORY 0xFFFFFFFFu

static int snapshot_write(const WmRuntime* rt, const WmInstance* inst, WmSnapshotWrite write, void* context,
                               int with_memory)
{
    WmEngine* engine = wm_engine_of_store(rt->owned.store);
    const WmSuspended* saved = &rt->saved;
    uint32_t stack_slots;
    Stream s = {write, NULL, context, 0, 0xFFFFFFFFu};
    Group g;
    Place* places;
    uint8_t* refs = NULL;
    int result = 0;

    if (engine != wm_engine_of_store(inst->owned.store))
        return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
    memset(&g, 0, sizeof(g));
    if ((result = group_make(&g, (WmInstance*)(uintptr_t)inst)))
        return result;
    if (!rt->suspended || saved->entry_depth != 0 || group_index(&g, saved->entry) == WM_NONE)
    {
        group_free(&g);
        return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_NOT_SUSPENDED);
    }
    stack_slots = (uint32_t)(saved->sp - rt->stack);
#if WM_PREDECODE
    /* Stopped at a segment of the register loop: where its stack's top is, the records' map says. */
    if (!saved->inplace && saved->pc && WM_RUNS_FAST(saved->inst->module))
    {
        const WmCode* code = saved->code;
        const WmCell* ip = (const WmCell*)(const void*)saved->pc;
        WmPlace e;
        if ((ip->u32 & 0xFFFFu) == engine->fast->handlers()[WM_R_SEG] &&
            engine->fast->place_at_cell(saved->inst->module, code, (uint32_t)(ip - code->records), &e, NULL))
            stack_slots = (uint32_t)(saved->fp + e.top - rt->stack);
    }
#endif
    places = (Place*)wm_engine_malloc(engine, ((size_t)rt->depth + 1u) * sizeof(Place));
    if (!places)
        result = E_MEMORY_IN(wm_runtime_engine(rt));
    for (uint32_t i = 0; !result && i <= rt->depth; ++i)
    {
        const WmFrame* f = &rt->frames[i];
        if (group_number(&g, i == rt->depth ? saved->code : f->code, i == rt->depth ? saved->inst : f->inst) == WM_NONE)
            result = WM_FAIL_IN(wm_runtime_engine(rt), CALL_OF_UNLINKED_INSTANCE);
        else if (i == rt->depth)
            result = place_of(rt, saved->code, saved->inst, saved->pc, saved->st, saved->fp, saved->inplace, &places[i]);
        else
            result = place_of(rt, f->code, f->inst, f->pc, f->st, f->fp, 0, &places[i]);
    }
    /* Function references on the stack become numbers: where they are, the code says. */
    if (!result && g.stack_refs)
    {
        if (!(refs = (uint8_t*)wm_engine_calloc(engine, stack_slots + 1u, 1)))
            result = E_MEMORY_IN(wm_runtime_engine(rt));
        else
            result = walk(wm_runtime_engine(rt), places, rt->depth + 1u, (uint32_t)(saved->base - rt->stack), stack_slots, 0, refs);
    }
    if (result)
    {
        wm_free(places);
        wm_free(refs);
        group_free(&g);
        return result;
    }

    put32(&s, WM_SNAPSHOT_MAGIC);
    put32(&s, WM_SNAPSHOT_VERSION);
    /* The stack's layout depends on the width of references only where they can be on it. */
    put32(&s, g.stack_refs ? WM_REF_SLOTS : 0u);
    put32(&s, g.count);
    for (uint32_t i = 0; i < g.count; ++i)
        put32(&s, module_hash(g.insts[i]->module));
    put32(&s, g.memory_count);
    for (uint32_t i = 0; i < g.memory_count; ++i)
    {
        put32(&s, g.memories[i]->page_log2);
        put32(&s, g.memories[i]->pages);
    }
    put32(&s, stack_slots);
    put32(&s, rt->depth);

    put32(&s, group_index(&g, saved->entry));
    put32(&s, (uint32_t)(saved->base - rt->stack));
    put_place(&s, &g, &places[rt->depth]);
    for (uint32_t i = 0; i < rt->depth; ++i)
        put_place(&s, &g, &places[i]);
    wm_free(places);
    for (uint32_t i = 0; i < stack_slots; ++i)
    {
        if (refs && refs[i])
        {
            uintptr_t ref = 0;
            uint64_t index;
            memcpy(&ref, &rt->stack[i], sizeof(ref) < WM_REF_SLOTS * 4u ? sizeof(ref) : WM_REF_SLOTS * 4u);
            index = put_ref_index(&g, WM_FUNCREF, ref);
            if (index == WM_NONE)
                s.error = WM_FAIL_IN(wm_runtime_engine(rt), UNLINKED_FUNCTION_ON_STACK);
            put32(&s, (uint32_t)index);
            for (uint32_t k = 1; k < WM_REF_SLOTS; ++k)
                put32(&s, 0);
            i += WM_REF_SLOTS - 1u;
            continue;
        }
        put32(&s, rt->stack[i]);
    }
    wm_free(refs);

    for (uint32_t i = 0; i < g.memory_count; ++i)
    {
        WmMemory* memory = g.memories[i];
        if (!with_memory && WM_MEMORY_SIZE(memory))
        {
            put32(&s, KEPT_MEMORY);
            put32(&s, KEPT_MEMORY);
            continue;
        }
#if WM_HAS_MMU
#define MEMORY_BYTE(AT) (data ? data[AT] : byte(memory, (uint32_t)(AT)))
#else
#define MEMORY_BYTE(AT) (data[AT])
#endif
        {
            const uint8_t* data = memory->data;
#if WM_HAS_MMU
            uint8_t (*byte)(WmMemory*, uint32_t) = data ? NULL : wm_engine_of_store(memory->owned.store)->paging->byte;
#endif
            wm_size size = WM_MEMORY_SIZE(memory);
            wm_size at = 0;
            while (at < size)
            {
                wm_size zeros = at;
                wm_size end;
                while (zeros < size && MEMORY_BYTE(zeros) == 0)
                    ++zeros;
                zeros -= at;
                if (zeros < MIN_ZERO_RUN && at + zeros < size)
                    zeros = 0;
                at += zeros;
                /* Data up to the next long run of zeros. */
                end = at;
                while (end < size)
                {
                    wm_size run = end;
                    while (run < size && MEMORY_BYTE(run) == 0 && run - end < MIN_ZERO_RUN)
                        ++run;
                    if (run - end >= MIN_ZERO_RUN || run == size)
                        break;
                    end = run + 1u;
                }
                put32(&s, (uint32_t)zeros);
                put32(&s, (uint32_t)(end - at));
#if WM_HAS_MMU
                if (!data)
                {
                    /* Paged: through a buffer, the same bytes as from one block. */
                    uint8_t chunk[64];
                    for (wm_size k = at; k < end;)
                    {
                        uint32_t n = end - k < sizeof(chunk) ? (uint32_t)(end - k) : (uint32_t)sizeof(chunk);
                        wm_memory_read(memory, (uint32_t)k, chunk, n);
                        put(&s, chunk, n);
                        k += n;
                    }
                }
                else
#endif
                    put(&s, data + at, (uint32_t)(end - at));
                at = end;
            }
        }
#undef MEMORY_BYTE
    }

    for (uint32_t i = 0; i < g.global_count; ++i)
    {
        const WmGlobal* gl = g.globals[i];
        uint64_t value = gl->value;
        if (gl->type == WM_FUNCREF || gl->type == WM_EXTERNREF)
            value = put_ref_index(&g, gl->type, (uintptr_t)gl->value);
        if (value == WM_NONE && gl->type == WM_FUNCREF)
            s.error = WM_FAIL_IN(wm_runtime_engine(rt), UNLINKED_FUNCTION_IN_GLOBAL);
        put64(&s, value);
    }
    for (uint32_t i = 0; i < g.table_count; ++i)
    {
        const WmTable* t = g.tables[i];
        put32(&s, t->size);
        for (uint32_t k = 0; k < t->size; ++k)
        {
            uint64_t value = put_ref_index(&g, t->type, t->elems[k]);
            if (value == WM_NONE && t->type == WM_FUNCREF)
                s.error = WM_FAIL_IN(wm_runtime_engine(rt), UNLINKED_FUNCTION_IN_TABLE);
            put64(&s, value);
        }
    }
    for (uint32_t i = 0; i < g.count; ++i)
    {
        put(&s, g.insts[i]->elem_dropped, g.insts[i]->module->elem_count);
        put(&s, g.insts[i]->data_dropped, g.insts[i]->module->data_count);
    }
    put32(&s, ~s.crc);
    group_free(&g);
    return s.error;
}

int wm_snapshot_write(const WmRuntime* rt, const WmInstance* inst, WmSnapshotWrite write, void* context)
{
    return snapshot_write(rt, inst, write, context, 1);
}

int wm_snapshot_write_state(const WmRuntime* rt, const WmInstance* inst, WmSnapshotWrite write, void* context)
{
    return snapshot_write(rt, inst, write, context, 0);
}

/*
 * The header, the frames and the stack, checked before anything of the
 * group changes; then the rest, read straight into it.
 */
static int snapshot_read(WmRuntime* rt, Group* g, Stream* s)
{
    WmEngine* engine = wm_engine_of_store(rt->owned.store);
    WmSuspended* saved = &rt->saved;
    uint32_t* pages = NULL;
    uint32_t stack_slots, depth, entry, base;
    WmFunc* entry_func = NULL;
    int result = 0;
    Place* places;
    uint8_t* refs = NULL;

    if (get32(s) != WM_SNAPSHOT_MAGIC || get32(s) != WM_SNAPSHOT_VERSION || get32(s) != (g->stack_refs ? WM_REF_SLOTS : 0u) ||
        get32(s) != g->count)
        return s->error ? s->error : -WM_EMISMATCH;
    for (uint32_t i = 0; i < g->count; ++i)
        if (get32(s) != module_hash(g->insts[i]->module))
            return s->error ? s->error : -WM_EMISMATCH;
    if (get32(s) != g->memory_count)
        return s->error ? s->error : -WM_EMISMATCH;
    if (!(pages = (uint32_t*)wm_engine_malloc(engine, ((size_t)g->memory_count + 1u) * sizeof(uint32_t))))
        return E_MEMORY_IN(wm_runtime_engine(rt));
    for (uint32_t i = 0; !result && i < g->memory_count; ++i)
    {
        const WmMemory* memory = g->memories[i];
        uint32_t page_log2 = get32(s);
        pages[i] = get32(s);
        if (!s->error && (memory->page_log2 != page_log2 || pages[i] < memory->pages ||
                          (memory->max_pages != WM_NONE && pages[i] > memory->max_pages)))
            result = WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
    }
    stack_slots = get32(s);
    depth = get32(s);
    entry = get32(s);
    base = get32(s);
    if (!result)
        result = s->error;
    /* The call's function: its object, as the host called it. */
    if (!result)
        result = group_func(g, entry, &entry_func);
    if (!result && (stack_slots > rt->stack_limit || depth > rt->frames_limit || base > stack_slots ||
                    !entry_func->code))
        result = WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
    if (result)
    {
        wm_free(pages);
        return result;
    }

    /* The frames, outermost first, then the stack: checked before anything of the instances changes. */
    places = (Place*)wm_engine_malloc(engine, ((size_t)depth + 1u) * sizeof(Place));
    if (!places)
    {
        wm_free(pages);
        return E_MEMORY_IN(wm_runtime_engine(rt));
    }
    result = get_place(s, g, &places[depth], stack_slots);
    for (uint32_t i = 0; !result && i < depth; ++i)
        result = get_place(s, g, &places[i], stack_slots);
    /*
     * The stack and the frames as large as the call's (decision 27), and as
     * each of its functions may still use: room a call checks for as it
     * enters (its locals and its operands' most), which a stack read back
     * small has not.
     */
    if (!result)
    {
        size_t need = stack_slots;
        for (uint32_t i = 0; i <= depth; ++i)
        {
            const WmCode* code = places[i].code;
            size_t top = (size_t)places[i].fp + code->param_slots + code->local_slots + code->max_stack;
            if (top > need)
                need = top;
        }
        if (depth > rt->max_frames || need > (size_t)(rt->stack_end - rt->stack))
            result = wm_stack_room(rt, need, depth);
    }
    for (uint32_t i = 0; !result && i < stack_slots; ++i)
        rt->stack[i] = get32(s);
    if (!result)
        result = s->error;
    if (!result && WM_HAS_VALIDATION &&
        (places[0].code != entry_func->code || places[0].inst != entry_func->instance))
        result = WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
    if (!result && g->stack_refs && !(refs = (uint8_t*)wm_engine_calloc(engine, stack_slots + 1u, 1)))
        result = E_MEMORY_IN(wm_runtime_engine(rt));
    if (!result && (WM_HAS_VALIDATION || refs))
        result = walk(wm_runtime_engine(rt), places, depth + 1u, base, stack_slots, WM_HAS_VALIDATION, refs);
    /* Function references back from their numbers. */
    for (uint32_t i = 0; !result && refs && i < stack_slots; ++i)
        if (refs[i])
        {
            uintptr_t ref;
            for (uint32_t k = 1; k < WM_REF_SLOTS; ++k)
                if (rt->stack[i + k])
                    result = WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
            if (!result && !(result = get_ref_index(g, WM_FUNCREF, rt->stack[i], &ref)))
                memcpy(&rt->stack[i], &ref, sizeof(ref) < WM_REF_SLOTS * 4u ? sizeof(ref) : WM_REF_SLOTS * 4u);
            i += WM_REF_SLOTS - 1u;
        }
    if (!result)
    {
        saved->entry = entry_func;
        saved->base = rt->stack + base;
        saved->entry_depth = 0;
        saved->sp = rt->stack + stack_slots;
        set_place(rt, &places[depth], &saved->code, &saved->inst, &saved->pc, &saved->st, &saved->fp);
        for (uint32_t i = 0; i < depth; ++i)
        {
            WmFrame* f = &rt->frames[i];
            set_place(rt, &places[i], &f->code, &f->inst, &f->pc, &f->st, &f->fp);
        }
    }
    wm_free(places);
    wm_free(refs);
    for (uint32_t i = 0; !result && i < g->memory_count; ++i)
    {
        WmMemory* memory = g->memories[i];
        if (pages[i] != memory->pages && wm_memory_grow(memory, pages[i] - memory->pages) == WM_NONE)
            result = E_MEMORY_IN(wm_runtime_engine(rt));
    }
    wm_free(pages);
    if (result)
        return result;

    for (uint32_t i = 0; i < g->memory_count; ++i)
    {
        WmMemory* memory = g->memories[i];
        wm_size size = WM_MEMORY_SIZE(memory);
        wm_size at = 0;
        uint32_t zeros, length;
        int kept;
        if (!size)
            continue;
        zeros = get32(s);
        length = get32(s);
        /* A state snapshot: the memory is the one it was taken with, kept where it is. */
        kept = zeros == KEPT_MEMORY && length == KEPT_MEMORY;
        if (!kept)
        {
            WM_MEMORY_CHANGES(memory);
#if WM_HAS_MMU
            if (!memory->data)
                wm_memory_fill(memory, 0, 0, (uint32_t)size);
            else
#endif
                memset(memory->data, 0, (size_t)size);
        }
        while (!kept && at < size && !s->error)
        {
            if (at)
            {
                zeros = get32(s);
                length = get32(s);
            }
            if (s->error || zeros > size - at || length > size - at - zeros)
                return s->error ? s->error : -WM_EMISMATCH;
            at += zeros;
#if WM_HAS_MMU
            if (!memory->data)
            {
                uint8_t chunk[64];
                for (uint32_t k = 0; k < length;)
                {
                    uint32_t n = length - k < sizeof(chunk) ? length - k : (uint32_t)sizeof(chunk);
                    get(s, chunk, n);
                    if (wm_memory_write(memory, (uint32_t)at + k, chunk, n))
                        return E_MEMORY_IN(wm_runtime_engine(rt));
                    k += n;
                }
            }
            else
#endif
                get(s, memory->data + at, length);
            at += length;
            if (zeros == 0 && length == 0)
                return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
        }
    }

    for (uint32_t i = 0; i < g->global_count; ++i)
    {
        WmGlobal* gl = g->globals[i];
        uint64_t value = get64(s);
        if (gl->type == WM_FUNCREF || gl->type == WM_EXTERNREF)
        {
            uintptr_t ref;
            if ((result = get_ref_index(g, gl->type, value, &ref)))
                return result;
            value = (uint64_t)ref;
        }
        gl->value = value;
    }
    for (uint32_t i = 0; i < g->table_count; ++i)
    {
        WmTable* t = g->tables[i];
        uint32_t size = get32(s);
        if (s->error)
            return s->error;
        if (size != t->size)
        {
            uintptr_t* elems;
            if (size < t->size || (t->max != WM_NONE && size > t->max) || size > 10000000u)
                return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
            elems = (uintptr_t*)wm_realloc(t->elems, ((size_t)size + 1u) * sizeof(uintptr_t));
            if (!elems)
                return E_MEMORY_IN(wm_runtime_engine(rt));
            t->elems = elems;
            t->size = size;
        }
        for (uint32_t k = 0; k < size; ++k)
            if ((result = get_ref_index(g, t->type, get64(s), &t->elems[k])))
                return result;
    }
    for (uint32_t i = 0; i < g->count; ++i)
    {
        get(s, g->insts[i]->elem_dropped, g->insts[i]->module->elem_count);
        get(s, g->insts[i]->data_dropped, g->insts[i]->module->data_count);
    }
    {
        uint32_t crc = ~s->crc;
        /* Fuzzing builds skip it, as is the custom, so mutated snapshots reach the checks above. */
#ifndef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
        if (get32(s) != crc && !s->error)
            return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
#else
        (void)crc;
        (void)get32(s);
#endif
    }
    if (s->error)
        return s->error;
    for (uint32_t i = 0; i < g->count; ++i)
        g->insts[i]->started = 1;
    rt->depth = depth;
    rt->sp = saved->sp;
    rt->suspended = 1;
#if WM_PREDECODE
    saved->inplace = 0;
    result = to_record(saved->code, saved->inst, &saved->pc, &saved->st, &saved->inplace, rt->makes_code);
    for (uint32_t i = 0; !result && i < depth; ++i)
        result = to_record(rt->frames[i].code, rt->frames[i].inst, &rt->frames[i].pc, &rt->frames[i].st, NULL,
                           rt->makes_code);
    if (result)
    {
        rt->depth = 0;
        rt->sp = rt->stack;
        rt->suspended = 0;
        return result;
    }
#endif
    return 0;
}

int wm_snapshot_read(WmRuntime* rt, WmInstance* inst, WmSnapshotRead read, void* context)
{
    Stream s = {NULL, read, context, 0, 0xFFFFFFFFu};
    Group g;
    int result;
    if (rt->suspended || rt->depth || rt->nesting)
        return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_RUNTIME_NOT_RUNNING);
    if (wm_engine_of_store(rt->owned.store) != wm_engine_of_store(inst->owned.store))
        return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
    memset(&g, 0, sizeof(g));
    if ((result = group_make(&g, inst)))
        return result;
    result = snapshot_read(rt, &g, &s);
    group_free(&g);
    return result;
}
