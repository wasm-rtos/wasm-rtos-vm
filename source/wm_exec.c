/*
 * What the loop (wm_run.c) leaves to others, as it is rare: accesses of
 * paged memory and at a memory's end, memory and tables in bulk, references,
 * calls of the host and of other instances; and reading immediates.
 */
#include "wm_internal.h"

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "wasm-rtos-vm needs a little-endian target"
#endif

int wm_table_init(WmInstance* inst, uint32_t segment, WmTable* table, uint32_t dst, uint32_t src, uint32_t count);

/* Immediates of a validated module: no checks needed. Most fit in one byte, so that case comes first. */
WM_NOINLINE uint32_t wm_leb_u32_long(const uint8_t** p)
{
    uint32_t value = 0;
    uint8_t shift = 0;
    uint8_t byte;
    do
    {
        byte = WM_RD8((*p)++);
        if (shift < 32u)
            value |= (uint32_t)(byte & 0x7Fu) << shift;
        shift += 7u;
    } while (byte & 0x80u);
    return value;
}

uint64_t wm_leb_s64(const uint8_t** p)
{
    /* Without i64 no value needs more than 32 bits: read it in 32, as a small chip shifts 64 bits slowly. */
    if (!WM_HAS_I64)
        return (uint64_t)(int64_t)(int32_t)wm_leb_s32_long(p);
    uint64_t value = 0;
    uint8_t shift = 0;
    uint8_t byte;
    do
    {
        byte = WM_RD8((*p)++);
        if (shift < 64u)
            value |= (uint64_t)(byte & 0x7Fu) << shift;
        shift += 7u;
    } while (byte & 0x80u);
    if (shift < 64u && (byte & 0x40u))
        value |= ~(uint64_t)0 << shift;
    return value;
}

/* i32.const in 32-bit arithmetic: no 64-bit work on 32- and 8-bit chips. */
WM_NOINLINE uint32_t wm_leb_s32_long(const uint8_t** p)
{
    uint32_t value = 0;
    uint8_t shift = 0;
    uint8_t byte;
    do
    {
        byte = WM_RD8((*p)++);
        if (shift < 32u)
            value |= (uint32_t)(byte & 0x7Fu) << shift;
        shift += 7u;
    } while (byte & 0x80u);
    if (shift < 32u && (byte & 0x40u))
        value |= ~(uint32_t)0 << shift;
    return value;
}

/* ---- Memory ---- */

#if WM_HAS_MMU
/* The host address of size bytes at ea of a paged memory, through the TLB, or NULL (as the fast loop's). */
static WM_ALWAYS_INLINE uint8_t* tlb_host(const WmTlb* tlb, uint32_t ea, uint32_t size, uint32_t space, int store)
{
    const WmTlbEntry* e = &tlb->entries[(ea >> WM_FRAME_LOG2) & (WM_TLB_ENTRIES - 1u)];
    uint32_t want = (ea & (WM_FRAME_MASK | (size - 1u))) | (space << 3);
    return (store ? e->wtag : e->tag) == want ? (uint8_t*)((uintptr_t)ea + e->addend) : NULL;
}

/*
 * What R, of a memory function, means to the program: short of heap for a
 * frame it waits and tries again (decision 26), its call being the outermost.
 */
static int wait_for_heap(const WmFiber* f, int r) { return r == -WM_ENOMEM && f == &f->rt->first ? WM_STOP_MEMORY : r; }
#endif

/* An access the loop does not make itself: SIZE bytes at ADDR + OFF, from V or to it. 0, a stop before any effect, or a trap. */
int wm_access(WmFiber* f, uint32_t addr, uint32_t off, unsigned size, int write, uint32_t* v)
{
    WmMemory* m = f->in->memory;
    wm_size all = WM_MEMORY_SIZE(m);
    size_t ea;
    if (off > all || wm_out_of_bounds(addr, off + size, all))
        return WM_TRAP_OF(OUT_OF_BOUNDS_MEMORY_ACCESS);
    ea = (size_t)addr + (size_t)off;
    if (!WM_HAS_MMU || m->data)
    {
        uint8_t *to = (uint8_t*)v, *from = m->data + ea;
        if (write)
            to = from, from = (uint8_t*)v;
        for (; size; --size)
            *to++ = *from++;
        return 0;
    }
#if WM_HAS_MMU
    /* Filled on a miss and looked up again, once. */
    for (int filled = 0;; filled = 1)
    {
        uint8_t* host = tlb_host(f->rt->tlb, (uint32_t)ea, size, m->space, write);
        int r;
        if (host)
        {
            if (write)
                memcpy(host, v, size);
            else
                memcpy(v, host, size);
            return 0;
        }
        if (filled)
            break;
        r = wm_engine_of_store(m->owned.store)->paging->fault(f->rt->tlb, m, addr, off, size, write);
        /* Only the outermost call waits; one a host function made goes on through the memory functions, which do. */
        if (r == WM_STOP_EMULATE || (r == WM_STOP_PAGE && f != &f->rt->first))
            break;
        if (r)
            return wait_for_heap(f, r);
    }
    return wait_for_heap(f, write ? wm_memory_write(m, (uint32_t)ea, v, size) : wm_memory_read(m, (uint32_t)ea, v, size));
#else
    return WM_TRAP_OF(OUT_OF_BOUNDS_MEMORY_ACCESS);
#endif
}

/*
 * memory.init (from the segment's LEN bytes at FROM), memory.copy, memory.fill:
 * to A[0], from A[1], A[2] bytes: a piece at a time, what is left kept in A,
 * so a stop asked for goes on from there. What it costs is paid once,
 * whatever the pieces.
 */
enum { PIECE = 256 };
static int bulk(WmFiber* f, uint32_t* a, unsigned op, const uint8_t* from, uint32_t len)
{
    WmMemory* m = f->in->memory;
    wm_size size = WM_MEMORY_SIZE(m);
    uint8_t down = op == WM_FC_MEMORY_COPY && a[0] > a[1]; /* over itself upwards: from its end */
    if (wm_out_of_bounds(a[0], a[2], size) || (op != WM_FC_MEMORY_FILL && wm_out_of_bounds(a[1], a[2], op == WM_FC_MEMORY_INIT ? len : size)))
        return WM_TRAP_OF(OUT_OF_BOUNDS_MEMORY_ACCESS);
    WM_MEMORY_CHANGES(m);
    while (a[2])
    {
        /* All in bounds: as wide as an address of the chip. */
        size_t left = (size_t)a[2], to = (size_t)a[0], at = (size_t)a[1];
        uint16_t k = left < PIECE ? (uint16_t)left : PIECE;
#if WM_HAS_MMU
        if (op == WM_FC_MEMORY_COPY && !m->data)
        {
            /* Within one chunk of wm_memory_copy and one frame written: done whole or not at all, as it may overlap itself. */
            uint32_t edge = (uint32_t)(down ? (to + left - 1u) % WM_FRAME + 1u : WM_FRAME - to % WM_FRAME);
            k = k < 64u ? k : 64u;
            k = k < edge ? k : (uint16_t)edge;
        }
        else if (op == WM_FC_MEMORY_INIT && k > 32u)
            k = 32u;
#endif
        left -= k;
        if (down)
            to += left, at += left;
        if (!WM_HAS_MMU || m->data)
        {
            uint8_t* d = m->data + to;
            if (op == WM_FC_MEMORY_FILL)
                memset(d, (int)(uint8_t)at, k);
            else if (op == WM_FC_MEMORY_COPY)
                memmove(d, m->data + at, k);
            else
                for (uint16_t i = 0; i < k; ++i)
                    d[i] = WM_RD8(from + at + i);
        }
#if WM_HAS_MMU
        else
        {
            uint8_t bytes[32];
            int r;
            if (op == WM_FC_MEMORY_FILL)
                r = wm_memory_fill(m, (uint32_t)to, (uint8_t)at, k);
            else if (op == WM_FC_MEMORY_COPY)
                r = wm_memory_copy(m, (uint32_t)to, (uint32_t)at, k);
            else
            {
                for (uint16_t i = 0; i < k; ++i)
                    bytes[i] = WM_RD8(from + at + i);
                r = wm_memory_write(m, (uint32_t)to, bytes, k);
            }
            if (r)
                return wait_for_heap(f, r);
        }
#endif
        a[2] = (uint32_t)left;
        if (!down)
        {
            a[0] = (uint32_t)(to + k);
            if (op != WM_FC_MEMORY_FILL)
                a[1] = (uint32_t)(at + k);
        }
        if (left && WM_SEEN(f->requested))
            return WM_STOP_YIELD;
    }
    return 0;
}

/* ---- Tables ---- */

static uint32_t grow_table(WmTable* t, uint32_t delta, uintptr_t init)
{
    uint32_t old = t->size;
    uint32_t size = old + delta;
    uintptr_t* elems;
    if (delta > 10000000u || size > 10000000u || (t->max != WM_NONE && size > t->max))
        return WM_NONE;
    /* The store's host says how much its programs may have (decision 25). */
    if (!wm_store_may_grow(t->store, WM_EXTERN_TABLE, (size_t)delta * sizeof(uintptr_t)))
        return WM_NONE;
    elems = (uintptr_t*)wm_realloc(t->elems, ((size_t)size + 1u) * sizeof(uintptr_t));
    if (!elems)
        return WM_NONE;
    for (uint32_t i = old; i < size; ++i)
        elems[i] = init;
    t->elems = elems;
    t->size = size;
    return old;
}

uint32_t wm_table_grow(WmTable* table, uint32_t delta) { return grow_table(table, delta, 0); }

#if WM_HAS_REF_TYPES
static uintptr_t get_ref(const uint32_t* p)
{
    uintptr_t r;
    memcpy(&r, p, sizeof(r));
    return r;
}

static void put_ref(uint32_t* p, uintptr_t r) { memcpy(p, &r, sizeof(r)); }
#endif

/* A rare instruction: its operands and its result from A on, IMM its immediates (the second in the high half). */
int wm_cold(WmFiber* f, unsigned op, uint32_t* a, uint32_t imm)
{
    WmInstance* inst = f->in;
    uint32_t k = imm & 0xFFFFu;
#if WM_HAS_REF_TYPES
    WmTable* t;
#endif
    switch (op)
    {
        case WM_OP_MEMORY_SIZE: *a = inst->memory->pages; return 0;
        case WM_OP_MEMORY_GROW: *a = wm_memory_grow(inst->memory, *a); return 0;
        case WM_FC_MEMORY_INIT:
        {
            const WmDataSegment* s = &inst->module->datas[k];
            return bulk(f, a, op, s->data, inst->data_dropped[k] ? 0 : s->size);
        }
        case WM_FC_MEMORY_COPY:
        case WM_FC_MEMORY_FILL: return bulk(f, a, op, NULL, 0);
        case WM_FC_DATA_DROP: inst->data_dropped[k] = 1; return 0;
#if WM_HAS_REF_TYPES
        case WM_OP_REF_FUNC:
        {
            WmFunc* fn = wm_instance_func(inst, k);
            if (!fn)
                return E_MEMORY_IN(wm_engine_of_store(inst->owned.store));
            put_ref(a, (uintptr_t)fn);
            return 0;
        }
        case WM_FC_ELEM_DROP: inst->elem_dropped[k] = 1; return 0;
        case WM_FC_TABLE_INIT: return wm_table_init(inst, k, inst->tables[imm >> 16], a[0], a[1], a[2]);
        case WM_OP_TABLE_GET:
            t = inst->tables[k];
            if (*a >= t->size)
                break;
            put_ref(a, t->elems[*a]);
            return 0;
        case WM_OP_TABLE_SET:
            t = inst->tables[k];
            if (*a >= t->size)
                break;
            t->elems[*a] = get_ref(a + 1);
            return 0;
        case WM_FC_TABLE_COPY:
        {
            const WmTable* from = inst->tables[imm >> 16];
            t = inst->tables[k];
            if (wm_out_of_bounds(a[1], a[2], from->size) || wm_out_of_bounds(a[0], a[2], t->size))
                break;
            memmove(t->elems + a[0], from->elems + a[1], (size_t)a[2] * sizeof(uintptr_t));
            return 0;
        }
        case WM_FC_TABLE_GROW: *a = grow_table(inst->tables[k], a[WM_REF_SLOTS], get_ref(a)); return 0;
        case WM_FC_TABLE_SIZE: *a = inst->tables[k]->size; return 0;
        case WM_FC_TABLE_FILL:
        {
            uint32_t n = a[1u + WM_REF_SLOTS];
            t = inst->tables[k];
            if (wm_out_of_bounds(a[0], n, t->size))
                break;
            for (uint32_t i = 0; i < n; ++i)
                t->elems[a[0] + i] = get_ref(a + 1);
            return 0;
        }
#endif
        default: return WM_TRAP_OF(ILLEGAL_INSTRUCTION);
    }
    return WM_TRAP_OF(OUT_OF_BOUNDS_TABLE_ACCESS);
}

/* ---- Calls out of the instance: f->pos is where they come back to ---- */

/*
 * FN, not a function of the instance's own, with its arguments BASE slots
 * above the frame. A host function is called here: 0, WM_STOP_YIELD (done,
 * and the program stops after it), another stop (not done, called again with
 * the same slots when the program goes on), or a trap. Another instance's:
 * WM_INTO, the fiber at its start; every frame leaves room for the way back,
 * whose last two words the caller's loop has written where they will be.
 */
int wm_call_out(WmFiber* f, const WmFunc* fn, uint32_t base)
{
    uint32_t* a = f->v + f->fp + base;
    WmRuntime* rt = f->rt;
    int r;
    if (fn->host)
    {
        rt->sp = a + (fn->param_slots > fn->result_slots ? fn->param_slots : fn->result_slots);
        rt->top = f->v + f->rp;
        rt->answer = (uint16_t)(a - rt->stack);
        rt->host_trap = 0;
        rt->yielding = 0;
        do
            r = fn->host(rt, fn->user, a, f->in->memory);
        while (r == WM_MORE && !(f == &rt->first && WM_SEEN(f->requested))); /* only the outermost call stops */
        if (!r)
            r = wm_host_trapped(rt);
        if (r)
            return r;
        rt->trapped.in = NULL;
        /* A call a host function made does not stop: the program does, when that host function returns. */
        if (!rt->yielding || f != &rt->first)
            return 0;
        rt->yielding = 0;
        return WM_STOP_YIELD;
    }
    if (!fn->entry)
        return WM_TRAP_OF(UNLINKED_IMPORT);
    if (wm_engine_of_store(fn->instance->owned.store) != wm_runtime_engine(rt))
        return WM_TRAP_OF(CALL_ENGINE_MISMATCH);
    f->rp = (uint16_t)(f->rp - WM_CROSSED);
    a = f->v + f->rp;
    a[0] = WM_BACK;
    a[1] = base;
    memcpy(a + 2, &f->in, sizeof(f->in));
    a[4] = f->pos;
    a[5] = f->beside;
    a[6] = base + fn->result_slots;
    f->fp = (uint16_t)(f->fp + base);
    wm_begin(f, fn);
    return WM_INTO;
}

/* The loop has taken the first WM_CALLED words, as at any return: f stands at WM_BACK in its caller's frame. */
void wm_cross_back(WmFiber* f)
{
    const uint32_t* a = f->v + f->rp;
    memcpy(&f->in, a, sizeof(f->in));
    f->pos = (wm_place_t)a[2];
    f->beside = a[3];
    f->sp = (uint16_t)(f->fp + a[4]);
    f->at_seg = 1;
    f->rp = (uint16_t)(f->rp + WM_CROSSED - WM_CALLED);
}

/* f is to begin function fn, of an instance, in the frame it is at. */
void wm_begin(WmFiber* f, const WmFunc* fn)
{
    f->in = fn->instance;
    f->pos = (wm_place_t)fn->entry;
    f->beside = fn->index;
    f->sp = WM_TO_BEGIN;
    f->at_seg = 0;
}
