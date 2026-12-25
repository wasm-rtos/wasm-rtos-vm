/*
 * Snapshots: the state of a suspended call, written so that any build of
 * the engine can go on from it, on any chip, with any loop. A place is an
 * offset in a function's bytes: the instruction it goes on with; functions
 * are indices; everything is little-endian and holds no host address.
 *
 * A snapshot is of the instance given and every instance linked to it
 * (decision 23), its group: those whose functions its function imports
 * bind to or its tables and globals hold, and theirs, breadth first in
 * import order. The memories, tables and mutable globals they use, their
 * own and imported, are written once each, in the order the group meets
 * them. Functions are numbered across the group, instance by instance, as
 * each numbers its own (imports first).
 *
 *   header   magic "WMS1", version, reference slots,
 *            the instances and the hash of each one's module,
 *            the memories and each one's page size and pages, stack slots,
 *            frames, fuel kept, and where the results of the host function
 *            called last go (wm_answer; 0xFFFFFFFF: nowhere in use)
 *   frames   outermost first: function, place, first slot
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
 * as wide. C programs have none. Which slots hold them the tape does not
 * say: the module's functions are translated again, looking (WmLook).
 *
 * A snapshot is checked (decision 11): each frame must have been called by
 * the operation its caller stands after, and start where that one's
 * arguments are.
 */
#include "wm_internal.h"

#include <stdlib.h>

#if WM_HAS_SNAPSHOTS

#define WM_SNAPSHOT_MAGIC 0x31534D57u /* "WMS1" */
#define WM_SNAPSHOT_VERSION 5u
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
uint32_t wm_module_hash(WmModule* m)
{
    /* Found once and kept: every swap asks for it, and the bytes may have code over them later. */
    if (!m->hash)
    {
        uint32_t hash = 2166136261u;
        for (uint32_t i = 0; i < m->size; ++i)
            hash = (hash ^ WM_RD8(m->bytes + i)) * 16777619u;
        m->hash = hash;
    }
    return m->hash;
}

/* A function object of this instance by its index, or WM_NONE: one of its own (decision 33), or an import's. */
static uint32_t func_index(const WmInstance* inst, const WmFunc* f)
{
    const WmModule* m = inst->module;
    for (uint32_t i = 0; i < m->func_count; ++i)
        if (inst->funcs[i] == f)
            return i;
    return WM_NONE;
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

/* A frame: the function it runs, where in the function's bytes and in its code it stands (NOT_BEGUN: at its start), its first slot. */
typedef struct Place
{
    WmInstance* inst;
    uint32_t func;
    uint32_t place;
    uint32_t at;
    uint32_t fp;
    /* Its slots that may be in use. */
    uint32_t slots;
    /* Called from another instance, to come back to (read). */
    int crossed;
    /* As its loop goes on from there (read). */
    WmStand stand;
} Place;

/* The place of a function that has not begun. */
#define NOT_BEGUN 0xFFFFFFFFu
/* The most fuel a stop leaves unspent: less than a loop's next step costs. */
#define KEPT_MOST 63u

static uint32_t params_of(const Place* p) { return WM_TYPE(p->inst->module, p->inst->module->func_types[p->func])->param_slots; }
/* What a frame has, once it is known where it stands. */
static void frame_of(Place* p)
{
    const WmModule* m = p->inst->module;
    p->slots = p->place == NOT_BEGUN ? params_of(p) : m->loop->frame(m, p->at);
}

/* The call a caller stands after, as its loop tells it. */
typedef struct Before
{
    uint32_t at;
    WmCalling call;
} Before;

static int before(void* context, const WmCalling* call)
{
    Before* b = (Before*)context;
    b->call = *call;
    return call->after == b->at;
}

/* 1: it went into callee, whose frame begins base slots above the caller's own (callee->crossed is set); 0: it did not; or a failure. */
static int called(const Place* caller, Place* callee, uint32_t base)
{
    WmInstance* in = caller->inst;
    const WmModule* m = in->module;
    const WmModule* of = callee->inst->module;
    Before b = {caller->at, {0, 0, 0, 0}};
    int found = m->loop->calls(m, caller->at, before, &b);
    if (found != 1 || b.call.base != base)
        return found < 0 ? found : 0;
    callee->crossed = callee->inst != in;
    if (b.call.func == WM_NONE)
    {
        const WmType* t = &m->types[b.call.type];
        const WmType* u = WM_TYPE(of, of->func_types[callee->func]);
        return t == u || (wm_types_equal(t->params, t->param_count, u->params, u->param_count) &&
                          wm_types_equal(t->results, t->result_count, u->results, u->result_count));
    }
    if (b.call.func < m->func_imports)
    {
        const WmFunc* f = in->funcs[b.call.func];
        callee->crossed = 1;
        return !f->host && f->instance == callee->inst && f->index == callee->func;
    }
    return !callee->crossed && b.call.func == callee->func;
}

/* ---- Function references on the stack ---- */

typedef struct Refs
{
    const Place* places;
    uint32_t count;
    uint32_t slots;
    /* One for each slot of the stack: a reference begins there. */
    uint8_t* marks;
    /* The frame asked about. */
    uint32_t now;
} Refs;

/* Told of a frame's slot: marked in every frame that stands at the same place. */
static void saw(void* context, uint32_t slot)
{
    Refs* r = (Refs*)context;
    const Place* at = &r->places[r->now];
    for (uint32_t i = r->now; i < r->count; ++i)
    {
        const Place* p = &r->places[i];
        uint32_t end = i + 1u < r->count ? p[1].fp : r->slots;
        if (p->inst->module != at->inst->module || p->func != at->func || p->place != at->place)
            continue;
        if (slot == WM_NONE)
            memset(r->marks + p->fp, 0, end - p->fp);
        else if (p->fp + slot + WM_REF_SLOTS <= end)
            r->marks[p->fp + slot] = 1;
    }
}

/* Marks where function references begin on the stack of these frames, outermost first. */
static int find_refs(Refs* r)
{
    const Place* last = &r->places[r->count - 1u];
    const WmModule* m = last->inst->module;
    for (r->now = 0; r->now < r->count; ++r->now)
    {
        const Place* p = &r->places[r->now];
        const WmModule* of = p->inst->module;
        int seen = !of->stack_refs || p->place == NOT_BEGUN, result;
        for (uint32_t k = 0; !seen && k < r->now; ++k)
            seen = r->places[k].func == p->func && r->places[k].place == p->place && r->places[k].inst->module == of;
        if (!seen && (result = of->loop->refs(of, p->func, p->place, saw, r)))
            return result;
    }
    if (last->place == NOT_BEGUN)
    {
        /* Not begun: its parameters. */
        const WmType* t = WM_TYPE(m, m->func_types[last->func]);
        for (uint32_t i = 0, slot = last->fp; i < t->param_count; slot += wm_type_slots(WM_RD8(t->params + i++)))
            r->marks[slot] = WM_RD8(t->params + i) == WM_FUNCREF;
    }
    return 0;
}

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

/*
 * A memory's bytes in their order, a piece at a time: the one block, or a frame. A frame never touched is zeros and is not made; one in
 * the pager's storage comes to RAM.
 */
typedef struct Bytes
{
    WmMemory* memory;
    /* Those from FROM to TO, NULL for zeros. */
    const uint8_t* piece;
    wm_size from;
    wm_size to;
    int error;
} Bytes;

static void find_piece(Bytes* b, wm_size at)
{
    b->piece = b->memory->data;
    b->from = 0;
    b->to = WM_MEMORY_SIZE(b->memory);
#if WM_HAS_MMU
    if (!b->memory->data)
    {
        WmEngine* engine = wm_engine_of_store(b->memory->owned.store);
        int untouched;
        b->piece = engine->paging->peek(b->memory, (uint32_t)(at >> WM_FRAME_LOG2), &untouched);
        b->from = at >> WM_FRAME_LOG2 << WM_FRAME_LOG2;
        if (b->to - b->from > WM_FRAME)
            b->to = b->from + WM_FRAME;
        if (!b->piece && !untouched)
            b->error = engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(engine);
    }
#endif
    (void)at;
}

/* Where the zeros from AT on end, at END at the latest. */
static wm_size zeros_to(Bytes* b, wm_size at, wm_size end)
{
    while (at < end)
    {
        const uint8_t *p, *last;
        if (at < b->from || at >= b->to)
            find_piece(b, at);
        if (!b->piece)
        {
            at = b->to;
            continue;
        }
        p = b->piece + (at - b->from);
        last = b->piece + ((end < b->to ? end : b->to) - b->from);
        while (p != last && !*p)
            ++p;
        at = b->from + (wm_size)(p - b->piece);
        if (p != last)
            return at;
    }
    return end;
}

/* Where the data from AT on ends: before the next MIN_ZERO_RUN zeros in a row, or before those up to SIZE. */
static wm_size data_to(Bytes* b, wm_size at, wm_size size)
{
    wm_size end = at;
    for (; at < size && at - end < MIN_ZERO_RUN; ++at)
    {
        if (at < b->from || at >= b->to)
            find_piece(b, at);
        if (b->piece && b->piece[at - b->from])
            end = at + 1u;
    }
    return end;
}

static int snapshot_write(const WmRuntime* rt, const WmInstance* inst, WmSnapshotWrite write, void* context,
                               int with_memory)
{
    WmEngine* engine = wm_engine_of_store(rt->owned.store);
    const WmFiber* f = &rt->first;
    uint32_t stack_slots, depth = 0;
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
    if (!rt->suspended)
    {
        group_free(&g);
        return WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_NOT_SUSPENDED);
    }
    for (WmWalk w = wm_walk(rt, f); wm_walk_out(&w);)
        ++depth;
    places = (Place*)wm_engine_malloc(engine, ((size_t)depth + 1u) * sizeof(Place));
    if (!places)
        result = E_MEMORY_IN(engine);
    else
    {
        WmWalk w = wm_walk(rt, f);
        uint32_t fp = f->fp, i = depth;
        for (;;)
        {
            Place* p = &places[i];
            uint32_t k = 0;
            while (k < g.count && g.insts[k] != w.in)
                ++k;
            if (k == g.count)
                result = WM_FAIL_IN(engine, CALL_OF_UNLINKED_INSTANCE);
            p->inst = w.in;
            p->func = wm_func_of(w.in->module, w.pos);
            p->at = w.pos;
            p->fp = fp;
            /* A caller stands after its call; the innermost before a segment, or its function has not begun. */
            if (i == depth && !f->at_seg && w.pos == WM_ENTRY(w.in->module, p->func))
                p->place = NOT_BEGUN;
            else if (!result && ((i == depth && !f->at_seg && !w.in->module->loop->beside) || !w.in->module->loop->tell(w.in->module, w.pos, &p->place)))
                result = WM_FAIL_IN(engine, SNAPSHOT_NOT_SUSPENDED);
            if (!result)
            {
                frame_of(p);
                /* What a loop had on its way there is nothing of the program's. */
                if (p->slots > WM_FRAME_NEAR)
                    memset(rt->stack + fp + params_of(p), 0, WM_NEAR * sizeof(uint32_t));
            }
            if (!i--)
                break;
            wm_walk_out(&w);
            fp -= w.base;
        }
    }
    /* A loop that knows how much is in use says so. */
    stack_slots = result ? 0 : places[depth].fp + places[depth].slots;
    if (!result && places[depth].place != NOT_BEGUN && f->in->module->loop->beside)
        stack_slots = f->sp;
    if (!result && g.stack_refs)
    {
        if (!(refs = (uint8_t*)wm_engine_calloc(engine, stack_slots + 1u, 1)))
            result = E_MEMORY_IN(engine);
        else
        {
            Refs r = {places, depth + 1u, stack_slots, refs, 0};
            result = find_refs(&r);
        }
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
        put32(&s, wm_module_hash(g.insts[i]->module));
    put32(&s, g.memory_count);
    for (uint32_t i = 0; i < g.memory_count; ++i)
    {
        put32(&s, g.memories[i]->page_log2);
        put32(&s, g.memories[i]->pages);
    }
    {
        const Place* p = &places[depth];
        put32(&s, stack_slots);
        put32(&s, depth + 1u);
        put32(&s, rt->kept);
        put32(&s, p->place != NOT_BEGUN && rt->answer >= p->fp && rt->answer < stack_slots ? rt->answer : WM_NONE);
    }
    for (uint32_t i = 0; i <= depth; ++i)
    {
        const Place* p = &places[i];
        uint32_t k = 0;
        while (g.insts[k] != p->inst)
            ++k;
        put32(&s, g.bases[k] + p->func);
        put32(&s, p->place);
        put32(&s, p->fp);
    }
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
    wm_free(places);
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
        {
            const wm_size size = WM_MEMORY_SIZE(memory);
            Bytes b = {memory, NULL, 0, 0, 0};
            wm_size at = 0;
            while (at < size && !s.error)
            {
                wm_size zeros = zeros_to(&b, at, size) - at;
                wm_size end;
                if (zeros < MIN_ZERO_RUN && at + zeros < size)
                    zeros = 0;
                at += zeros;
                end = data_to(&b, at, size);
                if ((s.error = b.error))
                    break;
                put32(&s, (uint32_t)zeros);
                put32(&s, (uint32_t)(end - at));
#if WM_HAS_MMU
                if (!memory->data)
                {
                    /* Through a buffer: the host may need RAM while it writes, and take the frame. */
                    uint8_t chunk[64];
                    for (wm_size k = at; k < end && !s.error;)
                    {
                        const uint32_t n = end - k < sizeof(chunk) ? (uint32_t)(end - k) : (uint32_t)sizeof(chunk);
                        const int failed = wm_memory_read(memory, (uint32_t)k, chunk, n);
                        put(&s, chunk, n);
                        if (failed)
                            s.error = failed;
                        k += n;
                    }
                    b.from = b.to = 0;
                }
                else
#endif
                    put(&s, memory->data + at, (uint32_t)(end - at));
                at = end;
            }
        }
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
    WmFiber* f = &rt->first;
    uint32_t* pages = NULL;
    uint32_t stack_slots = 0, given, count, kept_fuel, answer, need = 0, back = 0;
    int result = 0;
    Place* places;
    uint8_t* refs = NULL;

    if (get32(s) != WM_SNAPSHOT_MAGIC || get32(s) != WM_SNAPSHOT_VERSION || get32(s) != (g->stack_refs ? WM_REF_SLOTS : 0u) ||
        get32(s) != g->count)
        return s->error ? s->error : -WM_EMISMATCH;
    for (uint32_t i = 0; i < g->count; ++i)
        if (get32(s) != wm_module_hash(g->insts[i]->module))
            return s->error ? s->error : -WM_EMISMATCH;
    if (get32(s) != g->memory_count)
        return s->error ? s->error : -WM_EMISMATCH;
    if (!(pages = (uint32_t*)wm_engine_malloc(engine, ((size_t)g->memory_count + 1u) * sizeof(uint32_t))))
        return E_MEMORY_IN(engine);
    for (uint32_t i = 0; !result && i < g->memory_count; ++i)
    {
        const WmMemory* memory = g->memories[i];
        uint32_t page_log2 = get32(s);
        pages[i] = get32(s);
        if (!s->error && (memory->page_log2 != page_log2 || pages[i] < memory->pages ||
                          (memory->max_pages != WM_NONE && pages[i] > memory->max_pages)))
            result = WM_FAIL_IN(wm_runtime_engine(rt), SNAPSHOT_MISMATCH);
    }
    given = get32(s);
    count = get32(s);
    kept_fuel = get32(s);
    answer = get32(s);
    if (!result)
        result = s->error;
    if (!result && (!count || count > rt->limit || given > rt->limit || kept_fuel > KEPT_MOST))
        result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
    if (result)
    {
        wm_free(pages);
        return result;
    }

    /* The frames, then the stack: checked before anything of the instances changes. */
    places = (Place*)wm_engine_malloc(engine, (size_t)count * sizeof(Place));
    if (!places)
    {
        wm_free(pages);
        return E_MEMORY_IN(engine);
    }
    for (uint32_t i = 0; !result && i < count; ++i)
    {
        Place* p = &places[i];
        uint32_t number = get32(s), k = 0, room;
        WmModule* m;
        int right;
        p->place = get32(s);
        p->fp = get32(s);
        if ((result = s->error))
            break;
        while (k < g->count && number - g->bases[k] >= g->insts[k]->module->func_count)
            ++k;
        result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        if (k == g->count || number - g->bases[k] < g->insts[k]->module->func_imports || p->fp > given)
            break;
        p->inst = g->insts[k];
        p->func = number - g->bases[k];
        m = p->inst->module;
        p->at = WM_ENTRY(m, p->func);
        memset(&p->stand, 0, sizeof(p->stand));
        if (p->place != NOT_BEGUN)
        {
            if ((result = m->loop->find(m, p->func, p->place, i + 1u == count, &p->stand)))
                break;
            p->at = p->stand.pos;
        }
        p->crossed = 0;
        right = i ? (p->fp < p[-1].fp ? 0 : called(p - 1, p, p->fp - p[-1].fp)) : !p->fp;
        if (right <= 0 || (i + 1u < count && p->place == NOT_BEGUN))
        {
            result = right < 0 ? right : WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
            break;
        }
        /* The room its call made sure of as it began: its frame, and return addresses down to it. */
        back += !i ? 0 : p->crossed ? WM_CROSSED : WM_CALLED;
        frame_of(p);
        room = p->fp + m->loop->frame(m, p->at) + WM_CROSSED + back;
        if (room > need)
            need = room;
        result = 0;
    }
    if (!result)
    {
        const Place* p = &places[count - 1u];
        /* Slots that nothing is in yet need not be there. */
        stack_slots = p->fp + p->slots;
        if (given > stack_slots || given < p->fp || (answer != WM_NONE && (p->place == NOT_BEGUN || answer >= given || answer < p->fp)))
            result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
        else
            result = wm_stack_room(rt, need);
    }
    if (!result && g->stack_refs)
    {
        if (!(refs = (uint8_t*)wm_engine_calloc(engine, stack_slots + 1u, 1)))
            result = E_MEMORY_IN(engine);
        else
        {
            Refs r = {places, count, stack_slots, refs, 0};
            result = find_refs(&r);
        }
    }
    for (uint32_t i = 0; !result && i < stack_slots; ++i)
        rt->stack[i] = i < given ? get32(s) : 0;
    if (!result)
        result = s->error;
    /* Function references back from their numbers. */
    for (uint32_t i = 0; !result && refs && i < stack_slots; ++i)
        if (refs[i])
        {
            uintptr_t ref;
            for (uint32_t k = 1; k < WM_REF_SLOTS; ++k)
                if (rt->stack[i + k])
                    result = WM_FAIL_IN(engine, SNAPSHOT_MISMATCH);
            if (!result && !(result = get_ref_index(g, WM_FUNCREF, rt->stack[i], &ref)))
                memcpy(&rt->stack[i], &ref, sizeof(ref));
            i += WM_REF_SLOTS - 1u;
        }
    if (!result)
    {
        const Place* p = &places[count - 1u];
        uint32_t rp = rt->slots;
        for (uint32_t i = 1; i < count; ++i)
        {
            const Place *to = &places[i], *by = to - 1;
            uint32_t base = to->fp - by->fp;
            uint32_t* a = rt->stack + (rp -= to->crossed ? WM_CROSSED : WM_CALLED);
            a[0] = to->crossed ? WM_BACK : by->at;
            a[1] = base;
            if (to->crossed)
            {
                memcpy(a + 2, &by->inst, sizeof(WmInstance*));
                a[4] = by->at, a[5] = by->stand.beside, a[6] = by->stand.slots;
            }
            else if (by->inst->module->loop->beside)
                a[0] = WM_WAY(by->at - WM_ENTRY(by->inst->module, by->func), base), a[1] = by->stand.beside;
        }
        f->in = p->inst;
        f->rt = rt;
        f->v = rt->stack;
        f->cap = (uint16_t)rt->slots;
        f->rp = (uint16_t)rp;
        f->fp = (uint16_t)p->fp;
        f->pos = (wm_place_t)p->at;
        f->at_seg = p->place != NOT_BEGUN && !p->inst->module->loop->beside;
        f->beside = p->place == NOT_BEGUN ? p->func : p->stand.beside;
        f->sp = (uint16_t)(p->place == NOT_BEGUN ? WM_TO_BEGIN : p->fp + p->stand.slots);
        WM_SAY(f->requested, 0);
        rt->kept = (uint8_t)kept_fuel;
        rt->answer = answer == WM_NONE ? 0 : (uint16_t)answer;
        /* The call's function: its object, as the host called it. */
        rt->entry = wm_instance_func(places[0].inst, places[0].func);
        if (!rt->entry)
            result = E_MEMORY_IN(engine);
    }
    wm_free(places);
    wm_free(refs);
    for (uint32_t i = 0; !result && i < g->memory_count; ++i)
    {
        WmMemory* memory = g->memories[i];
        if (pages[i] != memory->pages && wm_memory_grow(memory, pages[i] - memory->pages) == WM_NONE)
            result = E_MEMORY_IN(engine);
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
                        return E_MEMORY_IN(engine);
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
                return E_MEMORY_IN(engine);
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
    rt->trapped.in = NULL;
    rt->suspended = 1;
    return 0;
}

int wm_snapshot_read(WmRuntime* rt, WmInstance* inst, WmSnapshotRead read, void* context)
{
    Stream s = {NULL, read, context, 0, 0xFFFFFFFFu};
    Group g;
    int result;
    if (rt->suspended || rt->nesting)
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

#else

int wm_snapshot_write(const WmRuntime* rt, const WmInstance* inst, WmSnapshotWrite write, void* context)
{
    (void)inst, (void)write, (void)context;
    return WM_FAIL_IN(wm_runtime_engine(rt), NO_SNAPSHOTS);
}
int wm_snapshot_write_state(const WmRuntime* rt, const WmInstance* inst, WmSnapshotWrite write, void* context)
{
    return wm_snapshot_write(rt, inst, write, context);
}
int wm_snapshot_read(WmRuntime* rt, WmInstance* inst, WmSnapshotRead read, void* context)
{
    (void)inst, (void)read, (void)context;
    return WM_FAIL_IN(wm_runtime_engine(rt), NO_SNAPSHOTS);
}
#endif
