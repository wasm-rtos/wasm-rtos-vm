/*
 * TLSF, two-level segregated fit (decision 20; Masmano, Ripoll, Crespo,
 * Real, "TLSF: a new dynamic memory allocator for real-time systems",
 * 2004). Free blocks sit in lists by size: a first level by power of two,
 * SL classes in each, two bitmaps say which lists have blocks, so finding
 * one is a couple of bit scans. Every block starts with a header: the
 * block before it in memory (valid while that one is free) and its size,
 * whose low bits say whether it is free, whether the one before is, and
 * whether it was cut from the top. A free block holds its list links where
 * its data would be. The last block of the heap is a sentinel of size 0
 * that is never free.
 */
#include "../include/wm_heap.h"

#include <stdint.h>
#include <string.h>

#include "../include/wm.h"
#include "wm_internal.h"

enum
{
    ALIGN_LOG2 = WM_HEAP_ALIGN_LOG2,
    ALIGN = 1 << ALIGN_LOG2,
    SL_LOG2 = WM_HEAP_SL_LOG2,
    SL_COUNT = 1 << SL_LOG2,
    FL_SHIFT = SL_LOG2 + ALIGN_LOG2, /* sizes below 2^FL_SHIFT are all in the first level, by ALIGN */
    FL_COUNT = WM_HEAP_MAX_LOG2 - FL_SHIFT + 1,
    FREE = 1,
    PREV_FREE = 2,
    HIGH = 4,
    FLAGS = 7
};

typedef struct Block
{
    struct Block* prev_phys;
    size_t size; /* bytes after this header, with FLAGS in the low bits */
    /* Only while free: */
    struct Block* next_free;
    struct Block* prev_free;
} Block;

/* The header given blocks keep; the links are the start of their data. */
#define HEADER offsetof(Block, next_free)
#define MIN_SIZE (sizeof(Block) - HEADER)
#define MAX_SIZE ((size_t)1 << (WM_HEAP_MAX_LOG2 - 1))

struct WmHeap
{
    uint32_t fl_bitmap;
    /* First levels this heap's size needs (at most FL_COUNT); the bitmaps and lists follow the struct. */
    int fl_count;
    uint32_t* sl_bitmap;
    Block** lists;
    Block* first;
    size_t used, blocks;
    /* The lowest block cut from the top (NULL: none): ordinary blocks are taken below it while they can be. */
    Block* boundary;
};

typedef struct WmAttachedHeap
{
    WmHeap heap;
    WmContextAllocator allocator;
} WmAttachedHeap;

#define LIST(h, fl, sl) ((h)->lists[(fl) * SL_COUNT + (sl)])

_Static_assert(FL_COUNT <= 32, "the first level's bitmap is 32 bits");

static int fls_size(size_t x) /* the highest set bit, x > 0 */
{
#if WM_HAS_BUILTIN(__builtin_clzll) && WM_HAS_BUILTIN(__builtin_clz)
    return sizeof(size_t) > sizeof(unsigned) ? 63 - __builtin_clzll((unsigned long long)x) : 31 - __builtin_clz((unsigned)x);
#else
    int bit = -1;
    while (x)
        ++bit, x >>= 1;
    return bit;
#endif
}

static int ffs32(uint32_t x) /* the lowest set bit, x > 0 */
{
#if WM_HAS_BUILTIN(__builtin_ctz)
    return __builtin_ctz(x);
#else
    int bit = 0;
    while (!(x & 1u))
        ++bit, x >>= 1;
    return bit;
#endif
}

static size_t size_of(const Block* b) { return b->size & ~(size_t)FLAGS; }
static int is_free(const Block* b) { return (b->size & FREE) != 0; }
static Block* next_phys(const Block* b) { return (Block*)(void*)((uint8_t*)(void*)(uintptr_t)b + HEADER + size_of(b)); }
static void* data_of(Block* b) { return (uint8_t*)(void*)b + HEADER; }
static Block* block_of(void* p) { return (Block*)(void*)((uint8_t*)p - HEADER); }
static void set_size(Block* b, size_t size) { b->size = size | (b->size & FLAGS); }

static void mapping(size_t size, int* fl, int* sl)
{
    if (size < ((size_t)1 << FL_SHIFT))
    {
        *fl = 0;
        *sl = (int)(size >> ALIGN_LOG2);
    }
    else
    {
        int top = fls_size(size);
        *sl = (int)(size >> (top - SL_LOG2)) ^ SL_COUNT;
        *fl = top - (FL_SHIFT - 1);
    }
}

/* The list to search for size: rounded up, so any block there fits. */
static void mapping_search(size_t size, int* fl, int* sl)
{
    if (size >= ((size_t)1 << FL_SHIFT))
        size += ((size_t)1 << (fls_size(size) - SL_LOG2)) - 1;
    mapping(size, fl, sl);
}

static void list_remove(WmHeap* h, Block* b)
{
    int fl, sl;
    mapping(size_of(b), &fl, &sl);
    if (b->prev_free)
        b->prev_free->next_free = b->next_free;
    else
    {
        LIST(h, fl, sl) = b->next_free;
        if (!b->next_free)
        {
            h->sl_bitmap[fl] &= ~(1u << sl);
            if (!h->sl_bitmap[fl])
                h->fl_bitmap &= ~(1u << fl);
        }
    }
    if (b->next_free)
        b->next_free->prev_free = b->prev_free;
}

static void list_insert(WmHeap* h, Block* b)
{
    int fl, sl;
    mapping(size_of(b), &fl, &sl);
    b->prev_free = NULL;
    b->next_free = LIST(h, fl, sl);
    if (b->next_free)
        b->next_free->prev_free = b;
    LIST(h, fl, sl) = b;
    h->sl_bitmap[fl] |= 1u << sl;
    h->fl_bitmap |= 1u << fl;
}

/* A block free from now: flagged, its successor told, put in its list. */
static void mark_free(WmHeap* h, Block* b)
{
    Block* next = next_phys(b);
    b->size |= FREE;
    b->size &= ~(size_t)HIGH;
    next->prev_phys = b;
    next->size |= PREV_FREE;
    list_insert(h, b);
}

static void mark_used(Block* b)
{
    b->size &= ~(size_t)FREE;
    next_phys(b)->size &= ~(size_t)PREV_FREE;
}

/* A free block merged with free neighbours (out of their lists), not yet in a list. */
static Block* merge(WmHeap* h, Block* b)
{
    Block* next = next_phys(b);
    if (b->size & PREV_FREE)
    {
        Block* prev = b->prev_phys;
        list_remove(h, prev);
        set_size(prev, size_of(prev) + HEADER + size_of(b));
        b = prev;
    }
    if (is_free(next))
    {
        list_remove(h, next);
        set_size(b, size_of(b) + HEADER + size_of(next));
    }
    next_phys(b)->prev_phys = b;
    return b;
}

static size_t adjust(size_t size)
{
    size = (size + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    return size < MIN_SIZE ? MIN_SIZE : size;
}

/* The used block b keeps size bytes; the rest, when large enough for a block, goes back free. */
static void trim(WmHeap* h, Block* b, size_t size)
{
    size_t have = size_of(b);
    if (have >= size + sizeof(Block))
    {
        Block* rest = (Block*)(void*)((uint8_t*)data_of(b) + size);
        rest->size = (have - size - HEADER) | (size_t)0;
        rest->prev_phys = b;
        set_size(b, size);
        next_phys(rest)->prev_phys = rest;
        rest = merge(h, rest);
        mark_free(h, rest);
    }
}

/* The lowest block cut from the top at or above b, or NULL: blocks above the boundary are mostly code, so this is short. */
static Block* high_from(Block* b)
{
    for (; size_of(b); b = next_phys(b))
        if (!is_free(b) && (b->size & HIGH))
            return b;
    return NULL;
}

/* A block of the list's class or above that lies below the boundary, or NULL. */
static Block* below_boundary(WmHeap* h, int fl, int sl)
{
    for (; fl < h->fl_count; ++fl, sl = 0)
    {
        uint32_t map = h->sl_bitmap[fl] & (~0u << sl);
        while (map)
        {
            int s = ffs32(map);
            for (Block* b = LIST(h, fl, s); b; b = b->next_free)
                if (b < h->boundary)
                    return b;
            map &= map - 1u;
        }
    }
    return NULL;
}

static WmHeap* heap_new(void* memory, size_t bytes, size_t header_bytes)
{
    uintptr_t start = ((uintptr_t)memory + ALIGN - 1) & ~(uintptr_t)(ALIGN - 1);
    size_t lost = start - (uintptr_t)memory;
    WmHeap* h = (WmHeap*)(void*)start;
    Block *b, *sentinel;
    size_t size, at_bitmap, at_lists, control;
    int fl_count;
    if (!memory || bytes < lost + header_bytes + 256)
        return NULL;
    bytes = (bytes - lost) & ~(size_t)(ALIGN - 1);
    /* As many first levels as a block of this heap's size needs: the control grows with the heap. */
    fl_count = fls_size(bytes) - FL_SHIFT + 2;
    fl_count = fl_count < 1 ? 1 : fl_count > FL_COUNT ? FL_COUNT : fl_count;
    at_bitmap = (header_bytes + sizeof(uint32_t) - 1) & ~(sizeof(uint32_t) - 1);
    at_lists = (at_bitmap + (size_t)fl_count * sizeof(uint32_t) + sizeof(Block*) - 1) & ~(sizeof(Block*) - 1);
    control = (at_lists + (size_t)fl_count * SL_COUNT * sizeof(Block*) + ALIGN - 1) & ~(size_t)(ALIGN - 1);
    if (bytes < control + 2 * sizeof(Block) + 64)
        return NULL;
    memset(h, 0, control);
    h->fl_count = fl_count;
    h->sl_bitmap = (uint32_t*)(void*)(start + at_bitmap);
    h->lists = (Block**)(void*)(start + at_lists);
    size = bytes - control - 2 * HEADER; /* the block's header, and the sentinel's */
    if (size > MAX_SIZE)
        size = MAX_SIZE & ~(size_t)(ALIGN - 1);
    b = (Block*)(void*)(start + control);
    b->prev_phys = NULL;
    b->size = size;
    sentinel = next_phys(b);
    sentinel->size = 0;
    sentinel->prev_phys = b;
    h->first = b;
    mark_free(h, b);
    return h;
}

WmHeap* wm_heap_new(void* memory, size_t bytes) { return heap_new(memory, bytes, sizeof(WmHeap)); }

void* wm_heap_malloc(WmHeap* h, size_t size)
{
    int fl, sl;
    uint32_t map;
    Block* b;
    if (!h || size > MAX_SIZE)
        return NULL;
    size = adjust(size);
    mapping_search(size, &fl, &sl);
    if (fl >= h->fl_count)
        return NULL;
    map = h->sl_bitmap[fl] & (~0u << sl);
    if (!map)
    {
        uint32_t fls = fl + 1 < 32 ? h->fl_bitmap & (~0u << (fl + 1)) : 0;
        if (!fls)
            return NULL;
        fl = ffs32(fls);
        map = h->sl_bitmap[fl];
    }
    sl = ffs32(map);
    b = LIST(h, fl, sl);
    if (h->boundary && b > h->boundary)
    {
        /* Among the code: a block below it that fits keeps what stays apart from what moves. */
        Block* low = below_boundary(h, fl, sl);
        if (low)
            b = low;
    }
    list_remove(h, b);
    mark_used(b);
    trim(h, b, size);
    h->used += HEADER + size_of(b);
    ++h->blocks;
    return data_of(b);
}

void* wm_heap_malloc_high(WmHeap* h, size_t size)
{
    Block* best = NULL;
    Block* b;
    size_t have;
    if (!h || size > MAX_SIZE)
        return NULL;
    size = adjust(size);
    /* The highest free block that fits: every list from the size's first level up (rare: chunks are few). */
    int first, unused;
    mapping(size, &first, &unused);
    for (int fl = first; fl < h->fl_count; ++fl)
        if (h->fl_bitmap & (1u << fl))
            for (int sl = 0; sl < SL_COUNT; ++sl)
                for (b = LIST(h, fl, sl); b; b = b->next_free)
                    if (size_of(b) >= size && b > best)
                        best = b;
    if (!best)
        return NULL;
    list_remove(h, best);
    have = size_of(best);
    if (have >= size + sizeof(Block))
    {
        /* The top size bytes become the block given; the bottom stays free. */
        Block* top = (Block*)(void*)((uint8_t*)data_of(best) + have - size - HEADER);
        set_size(best, have - size - HEADER);
        top->prev_phys = best;
        top->size = size;
        next_phys(top)->prev_phys = top;
        list_insert(h, best); /* still FREE, its successor now top */
        top->size |= PREV_FREE;
        b = top;
        next_phys(b)->size &= ~(size_t)PREV_FREE;
    }
    else
    {
        b = best;
        mark_used(b);
    }
    b->size |= HIGH;
    if (!h->boundary || b < h->boundary)
        h->boundary = b;
    h->used += HEADER + size_of(b);
    ++h->blocks;
    return data_of(b);
}

void wm_heap_free(WmHeap* h, void* p)
{
    Block* b;
    if (!h || !p)
        return;
    b = block_of(p);
    h->used -= HEADER + size_of(b);
    --h->blocks;
    b->size |= FREE;
    b->size &= ~(size_t)HIGH;
    if (b == h->boundary)
        h->boundary = high_from(next_phys(b));
    b = merge(h, b);
    mark_free(h, b);
}

void* wm_heap_realloc(WmHeap* h, void* p, size_t size)
{
    Block *b, *next;
    size_t have, want;
    void* fresh;
    if (!p)
        return wm_heap_malloc(h, size);
    if (!size)
    {
        wm_heap_free(h, p);
        return NULL;
    }
    if (size > MAX_SIZE)
        return NULL;
    b = block_of(p);
    have = size_of(b);
    want = adjust(size);
    next = next_phys(b);
    h->used -= HEADER + have;
    if ((b->size & HIGH) && want + sizeof(Block) <= have)
    {
        /* A block from the top shrinks by its bottom: its data moves up, the bottom goes back free below it. */
        Block* top = (Block*)(void*)((uint8_t*)data_of(b) + have - want - HEADER);
        memmove(data_of(top), p, want);
        top->prev_phys = b;
        top->size = want | HIGH | PREV_FREE;
        set_size(b, have - want - HEADER);
        b->size = (b->size | FREE) & ~(size_t)HIGH;
        next_phys(top)->prev_phys = top;
        if (h->boundary == b)
            h->boundary = top;
        b = merge(h, b);
        mark_free(h, b);
        h->used += HEADER + want;
        return data_of(top);
    }
    if (want <= have || (is_free(next) && have + HEADER + size_of(next) >= want))
    {
        if (want > have)
        {
            list_remove(h, next);
            set_size(b, have + HEADER + size_of(next));
            next_phys(b)->prev_phys = b;
            next_phys(b)->size &= ~(size_t)PREV_FREE;
        }
        trim(h, b, want);
        h->used += HEADER + size_of(b);
        return p;
    }
    h->used += HEADER + have;
    fresh = (b->size & HIGH) ? wm_heap_malloc_high(h, size) : wm_heap_malloc(h, size);
    if (!fresh)
        return NULL;
    memcpy(fresh, p, have < want ? have : want);
    wm_heap_free(h, p);
    return fresh;
}

void wm_heap_stats(const WmHeap* h, WmHeapStats* out)
{
    memset(out, 0, sizeof(*out));
    if (!h)
        return;
    for (const Block* b = h->first; size_of(b); b = next_phys(b))
        if (is_free(b))
        {
            out->free += size_of(b);
            if (size_of(b) > out->largest)
                out->largest = size_of(b);
        }
    out->used = h->used;
    out->blocks = h->blocks;
}

int wm_heap_check(const WmHeap* h)
{
    size_t in_lists = 0, walked = 0, used = 0, blocks = 0;
    const Block* prev = NULL;
    if (!h)
        return 0;
    for (const Block* b = h->first;; b = next_phys(b))
    {
        if (prev && b->prev_phys != prev && is_free(prev))
            return 0;
        if (prev && (((b->size & PREV_FREE) != 0) != is_free(prev)))
            return 0;
        if (prev && is_free(prev) && is_free(b))
            return 0; /* two free neighbours were not merged */
        if (!size_of(b))
            break;
        if (is_free(b))
            ++walked;
        else
            used += HEADER + size_of(b), ++blocks;
        prev = b;
    }
    for (int fl = 0; fl < h->fl_count; ++fl)
        for (int sl = 0; sl < SL_COUNT; ++sl)
        {
            uint32_t has = LIST(h, fl, sl) != NULL;
            if (has != ((h->sl_bitmap[fl] >> sl) & 1u) || (has && !((h->fl_bitmap >> fl) & 1u)))
                return 0;
            for (const Block* b = LIST(h, fl, sl); b; b = b->next_free)
            {
                int f, s;
                mapping(size_of(b), &f, &s);
                if (!is_free(b) || f != fl || s != sl || (b->next_free && b->next_free->prev_free != b))
                    return 0;
                ++in_lists;
            }
        }
    return in_lists == walked && used == h->used && blocks == h->blocks;
}

static void* heap_resize(void* context, void* ptr, size_t size)
{
    WmHeap* heap = context;
    if (!size)
    {
        wm_heap_free(heap, ptr);
        return NULL;
    }
    return wm_heap_realloc(heap, ptr, size);
}

static int heap_attach(WmEngine* engine, const WmPart* part)
{
    /* Check before initializing the arena: it may still contain live blocks. */
    int error = wm_allocator_check_bind(engine);
    if (error)
        return error;

    const WmHeapPart* own = (const WmHeapPart*)part;
    WmAttachedHeap* attached = (WmAttachedHeap*)heap_new(own->memory, own->bytes, sizeof(WmAttachedHeap));
    if (!attached)
    {
        engine->last_reason = WM_REASON_HEAP_TOO_SMALL;
        return -WM_EINVAL;
    }
    attached->allocator = (WmContextAllocator){heap_resize, &attached->heap};
    if ((error = wm_allocator_bind(engine, NULL, &attached->allocator)) != 0)
        return error;
    /* The code cache still belongs to the default engine. */
    if (engine == &wm_engine)
        wm_set_code_allocator(wm_heap_code_allocator);
    return 0;
}

const WmPartKind wm_heap = {.name = "heap", .attach = heap_attach, .first = 1};

WmHeap* wm_heap_current(void)
{
    const WmAllocatorState* allocator = &wm_engine.allocator;
    if ((allocator->flags & WM_ALLOCATOR_HAS_CONTEXT) && allocator->port->resize == heap_resize)
        return allocator->port->context;
    return NULL;
}

void* wm_heap_allocator(void* ptr, size_t size)
{
    return heap_resize(wm_heap_current(), ptr, size);
}

void* wm_heap_code_allocator(void* ptr, size_t size)
{
    WmHeap* heap = wm_heap_current();
    if (size && !ptr)
        return wm_heap_malloc_high(heap, size);
    return heap_resize(heap, ptr, size);
}
