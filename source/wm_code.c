/*
 * The code cache: the records of predecoded functions (wm_translate.c), made when
 * a function is first called and dropped when room is needed. The hand of a
 * CLOCK goes round the functions of every module that runs predecoded; a
 * call marks its function used, the hand clears the mark and drops the
 * records of a function it finds unmarked. Functions on a call stack are
 * never dropped: the frames of every runtime, where a suspended one
 * stopped, and the callers of host functions that called back in.
 *
 * Room is made only outside the fast loop (at a call that stopped for
 * records, or a host function), where all of that is written down.
 */
#include "wm_internal.h"

#include <string.h>

#if WM_PREDECODE

static uint32_t defined(const WmModule* m) { return m->func_count - m->func_imports; }

void wm_set_code_allocator(WmAllocator allocator) { wm_engine.code_cache.allocator = allocator; }
void wm_code_cache_limit(size_t bytes) { wm_engine.code_cache.limit = bytes; }
size_t wm_code_cache_bytes(void) { return wm_engine.code_cache.bytes; }

void* wm_code_allocate(WmEngine* engine, void* ptr, size_t size)
{
    WmAllocator allocator = engine->code_cache.allocator;
    if (!ptr && !size)
        return NULL;
    if (allocator)
        return allocator(ptr, size);
    if (engine == &wm_engine)
        return wm_allocate(ptr, size);
    return wm_allocator_resize(&engine->allocator, ptr, size);
}

static void wm_code_drop(WmEngine* engine, WmCode* code)
{
    /* A function that ran in place by itself has a tail without records (decision 21). */
    wm_reg_tail_free(code);
    if (!code->records)
        return;
    if (!code->mapped)
    {
        wm_area_free(engine, code->own);
        engine->code_cache.bytes -= (size_t)code->record_cells * sizeof(WmCell);
    }
    code->records = NULL;
    code->record_cells = 0;
    code->used = 0;
    code->mapped = 0;
}

#if WM_CHECKS
static void area_check_owner_gone(WmEngine* engine, const WmModule* m);
#else
#define area_check_owner_gone(engine, m) ((void)0)
#endif
void wm_code_add_module(WmModule* m)
{
    WmCodeCache* cache = &wm_engine_of_module(m)->code_cache;
    m->cached_next = cache->modules;
    cache->modules = m;
}

void wm_code_remove_module(WmEngine* engine, WmModule* m)
{
    WmCodeCache* cache = &engine->code_cache;
    for (WmModule** at = &cache->modules; *at; at = &(*at)->cached_next)
        if (*at == m)
        {
            *at = m->cached_next;
            break;
        }
    if (cache->hand_module == m)
    {
        cache->hand_module = NULL;
        cache->hand = 0;
    }
    for (uint32_t i = 0; i < defined(m); ++i)
        wm_code_drop(engine, &m->codes[i]);
    area_check_owner_gone(engine, m);
}

/* Pinning counts (decision 18): the area compacts inside code that pinned the stacks already. */
static void pin_code(WmCode* code, uint8_t on)
{
    if (code)
    {
        if (on)
            ++code->pinned;
        else
            --code->pinned;
    }
}

/* Mark (or unmark) every function on a call stack; calls nest, as long as the stacks do not change between. */
static void pin_stacks(WmEngine* engine, uint8_t on)
{
    for (WmRuntime* rt = engine->runtimes; rt; rt = rt->next)
    {
        for (uint32_t i = 0; i < rt->depth; ++i)
            pin_code(rt->frames[i].code, on);
        if (rt->suspended)
            pin_code(rt->saved.code, on);
        if (rt->nesting)
        {
            pin_code(rt->caller, on);
            for (const WmNest* n = rt->nest; n; n = n->up)
                pin_code(n->caller, on);
        }
    }
}

/* The function at the hand, the hand then one on; only when some module has functions. */
static WmCode* hand_next(WmCodeCache* cache)
{
    for (;;)
    {
        if (!cache->hand_module)
        {
            cache->hand_module = cache->modules;
            cache->hand = 0;
        }
        if (cache->hand < defined(cache->hand_module))
            return &cache->hand_module->codes[cache->hand++];
        cache->hand_module = cache->hand_module->cached_next;
        cache->hand = 0;
    }
}

/* Drop the records of one function, by CLOCK, with the stacks pinned; 0 when none can go. */
static int evict_one(WmEngine* engine)
{
    WmCodeCache* cache = &engine->code_cache;
    uint32_t total = 0;
    for (const WmModule* m = cache->modules; m; m = m->cached_next)
        total += defined(m);
    /* Twice round: the first pass may only clear marks. */
    for (uint32_t i = 0; i < 2u * total; ++i)
    {
        WmCode* code = hand_next(cache);
        /* Records in the image take no RAM: nothing to gain. */
        if (!code->records || code->pinned || code->mapped)
            continue;
        if (code->used)
        {
            code->used = 0;
            continue;
        }
        wm_code_drop(engine, code);
        return 1;
    }
    return 0;
}

/*
 * Room for an allocation the heap refused: first a tail the loop in place
 * kept (made again in a moment when needed), then records by CLOCK. With
 * the stacks pinned; 0 when nothing can go.
 */
static int make_room(WmEngine* engine)
{
    WmCodeCache* cache = &engine->code_cache;
    for (WmModule* m = cache->modules; m; m = m->cached_next)
        for (uint32_t i = 0; i < defined(m); ++i)
            if (m->codes[i].tail && !m->codes[i].pinned)
            {
                wm_reg_tail_free(&m->codes[i]);
                return 1;
            }
    return evict_one(engine);
}

/*
 * The area (decision 18): records live in chunks of the code allocator.
 * A chunk holds spans one after another from its start to its top: a span
 * is a header (its owner, its cells) and a function's records; a dropped
 * one stays as a hole (no owner) until compaction slides the spans after
 * it down, and into earlier chunks, and sets each owner's own; a pinned
 * span stays. Records need nothing changed to move: handlers are offsets,
 * branches relative, calls by function index. A chunk is walked from
 * header to header, so compaction costs the area's size, not the number
 * of functions.
 *
 * At most one span is being written at a time (wm_area_begin ... _end, the
 * translator's): its owner is BUILD, it lies at its chunk's top, moves
 * with compaction, and the translator takes its address back each time.
 */
typedef struct WmChunk
{
    struct WmChunk* next;
    /* In cells: room, the end of the last span, the cells of spans with their headers. */
    uint32_t size, top, live;
} WmChunk;

typedef struct WmSpan
{
    WmCode* owner;
    uint32_t cells;
} WmSpan;

#define SPAN_CELLS ((uint32_t)((sizeof(WmSpan) + sizeof(WmCell) - 1u) / sizeof(WmCell)))
/*
 * Spans lie one after another, so each is a whole number of SPAN_STEP cells
 * and every header stays aligned for its owner pointer: 2 cells where a
 * pointer is 8 bytes, 1 (no rounding) on 32-bit and smaller targets.
 */
#define SPAN_STEP ((uint32_t)(sizeof(WmCode*) > sizeof(WmCell) ? sizeof(WmCode*) / sizeof(WmCell) : 1u))
#define BUILD ((WmCode*)(uintptr_t)1)

size_t wm_code_area_bytes(void) { return wm_engine.code_area.bytes; }

#if WM_CHECKS
#include <stdio.h>
#include <stdlib.h>
/* Checking builds: the area walks right, every owner points at its span, the counts agree. */
static void area_verify(WmEngine* engine, const char* where)
{
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
    {
        uint32_t at = 0, live = 0;
        while (at < c->top)
        {
            WmSpan* h = (WmSpan*)(void*)((WmCell*)(void*)(c + 1) + at);
            if (c->top - at < SPAN_CELLS || h->cells > c->top - at - SPAN_CELLS || (h->owner && h->owner != BUILD && h->owner->own != (WmCell*)(void*)h + SPAN_CELLS) ||
                (h->owner == BUILD && (engine->code_area.build != c || engine->code_area.build_at != at)))
            {
                fprintf(stderr, "wm code area broken (%s): span at %u of %u\n", where, at, c->top);
                abort();
            }
            if (h->owner)
                live += SPAN_CELLS + h->cells;
            at += SPAN_CELLS + h->cells;
        }
        if (at != c->top || live != c->live || c->top > c->size)
        {
            fprintf(stderr, "wm code area broken (%s): walk %u top %u size %u live %u counted %u\n", where, at, c->top,
                    c->size, c->live, live);
            abort();
        }
    }
}

/* Checking builds: a module leaving the cache leaves no span. */
static void area_check_owner_gone(WmEngine* engine, const WmModule* m)
{
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
        for (uint32_t at = 0; at < c->top; at += SPAN_CELLS + ((WmSpan*)(void*)((WmCell*)(void*)(c + 1) + at))->cells)
        {
            const WmCode* owner = ((WmSpan*)(void*)((WmCell*)(void*)(c + 1) + at))->owner;
            if (owner && owner != BUILD && owner >= m->codes && owner < m->codes + defined(m))
            {
                fprintf(stderr, "wm code area broken: a span of a module that left\n");
                abort();
            }
        }
}
#else
#define area_verify(engine, where) ((void)0)
#define area_check_owner_gone(engine, m) ((void)0)
#endif

static WmCell* chunk_cells(WmChunk* c) { return (WmCell*)(void*)(c + 1); }
static size_t chunk_bytes(uint32_t cells) { return sizeof(WmChunk) + (size_t)cells * sizeof(WmCell); }
static WmSpan* span_at(WmChunk* c, uint32_t at) { return (WmSpan*)(void*)(chunk_cells(c) + at); }
static uint32_t span_len(const WmSpan* h) { return SPAN_CELLS + h->cells; }
static WmSpan* span_of(WmCell* records) { return (WmSpan*)(void*)(records - SPAN_CELLS); }
static uint32_t span_round(uint32_t cells) { return (cells + SPAN_STEP - 1u) / SPAN_STEP * SPAN_STEP; }

static WmChunk* chunk_of(WmEngine* engine, const WmCell* p)
{
    uintptr_t address = (uintptr_t)p;
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
    {
        uintptr_t start = (uintptr_t)chunk_cells(c);
        if (address >= start && address - start < (size_t)c->size * sizeof(WmCell))
            return c;
    }
    return NULL;
}

/* The owner of a span takes its new place. */
static void span_placed(WmEngine* engine, WmChunk* c, uint32_t at)
{
    WmSpan* h = span_at(c, at);
    if (h->owner == BUILD)
    {
        engine->code_area.build = c;
        engine->code_area.build_at = at;
    }
    else if (h->owner)
        h->owner->own = chunk_cells(c) + at + SPAN_CELLS;
}

static int span_stays(const WmSpan* h) { return h->owner && h->owner != BUILD && h->owner->pinned; }

static int chunk_has_pinned(WmChunk* c)
{
    for (uint32_t at = 0; at < c->top; at += span_len(span_at(c, at)))
        if (span_stays(span_at(c, at)))
            return 1;
    return 0;
}

/* The end of the last span with an owner: holes at the top are no span. */
static void chunk_settle_top(WmChunk* c)
{
    uint32_t end = 0;
    for (uint32_t at = 0; at < c->top; at += span_len(span_at(c, at)))
        if (span_at(c, at)->owner)
            end = at + span_len(span_at(c, at));
    c->top = end;
}

static void chunk_unlink(WmEngine* engine, WmChunk* c)
{
    for (WmChunk** at = &engine->code_area.chunks; *at; at = &(*at)->next)
        if (*at == c)
        {
            *at = c->next;
            return;
        }
}

static void chunk_free(WmEngine* engine, WmChunk* c)
{
    chunk_unlink(engine, c);
    engine->code_area.bytes -= chunk_bytes(c->size);
    wm_code_allocate(engine, c, 0);
}

/*
 * A chunk's unused top given back, when it is more than a few cells: only
 * a chunk with no pinned span and not being written into, as the allocator
 * may answer a smaller size with a new address (then every span's owner
 * follows). With the stacks pinned.
 */
static void chunk_cut(WmEngine* engine, WmChunk* c)
{
    WmChunk* cut;
    WmChunk** link;
    uint32_t size = c->size, keep = c->top ? c->top : 1u;
    if (size - c->top <= WM_CODE_SLACK / 4u || c == engine->code_area.build || chunk_has_pinned(c))
        return;
    for (link = &engine->code_area.chunks; *link != c; link = &(*link)->next)
        ;
    if (!(cut = (WmChunk*)wm_code_allocate(engine, c, chunk_bytes(keep))))
        return;
    *link = cut;
    cut->size = keep;
    engine->code_area.bytes -= chunk_bytes(size) - chunk_bytes(keep);
    if (cut != c)
        for (uint32_t at = 0; at < cut->top; at += span_len(span_at(cut, at)))
            span_placed(engine, cut, at);
}

/* A new chunk for at least need cells: half of what the area holds if the heap has it, else just need. */
static WmChunk* chunk_new(WmEngine* engine, uint32_t need)
{
    WmChunk* c;
    WmChunk** at = &engine->code_area.chunks;
    size_t held = 0;
    uint32_t cells = need;
    for (WmChunk* k = engine->code_area.chunks; k; k = k->next)
        held += k->size;
    if (cells < held / 2u)
        cells = (uint32_t)(held / 2u);
    if (cells < WM_CODE_SLACK)
        cells = WM_CODE_SLACK;
    if (!(c = (WmChunk*)wm_code_allocate(engine, NULL, chunk_bytes(cells))) && cells > need)
        c = (WmChunk*)wm_code_allocate(engine, NULL, chunk_bytes(cells = need));
    if (!c)
        return NULL;
    c->next = NULL;
    c->size = cells;
    c->top = 0;
    c->live = 0;
    while (*at)
        at = &(*at)->next;
    *at = c;
    engine->code_area.bytes += chunk_bytes(cells);
    return c;
}

/* A span of cells records at the top of a chunk with room (not the one written into): its header, or NULL. */
static WmSpan* chunk_put(WmEngine* engine, uint32_t cells, WmCode* owner, WmChunk** out_chunk, uint32_t* out_at)
{
    uint32_t len = SPAN_CELLS + cells;
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
        if (c != engine->code_area.build && c->size - c->top >= len)
        {
            WmSpan* h = span_at(c, c->top);
            h->owner = owner;
            h->cells = cells;
            *out_chunk = c;
            *out_at = c->top;
            c->top += len;
            c->live += len;
            return h;
        }
    return NULL;
}

/*
 * Spans slid down over the holes in each chunk (a hole kept before a span
 * that stays), then the spans of later chunks into earlier ones with room,
 * so the last ones may empty and go. With the stacks pinned.
 */
static void compact(WmEngine* engine)
{
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
    {
        uint32_t cursor = 0, at = 0;
        while (at < c->top)
        {
            WmSpan* h = span_at(c, at);
            uint32_t len = span_len(h), next = at + len;
            if (!h->owner)
            {
                at = next;
                continue;
            }
            if (span_stays(h))
            {
                if (at > cursor)
                {
                    /* What could not slide in front of it stays a hole. */
                    WmSpan* hole = span_at(c, cursor);
                    hole->owner = NULL;
                    hole->cells = at - cursor - SPAN_CELLS;
                }
                cursor = next;
            }
            else
            {
                if (at > cursor)
                {
                    memmove(chunk_cells(c) + cursor, chunk_cells(c) + at, (size_t)len * sizeof(WmCell));
                    span_placed(engine, c, cursor);
                }
                cursor += len;
            }
            at = next;
        }
        c->top = cursor;
    }
    for (WmChunk* late = engine->code_area.chunks ? engine->code_area.chunks->next : NULL; late; late = late->next)
        for (uint32_t at = 0; at < late->top; at += span_len(span_at(late, at)))
        {
            WmSpan* h = span_at(late, at);
            uint32_t len = span_len(h);
            if (!h->owner || h->owner == BUILD || h->owner->pinned)
                continue;
            for (WmChunk* early = engine->code_area.chunks; early != late; early = early->next)
                if (early != engine->code_area.build && early->size - early->top >= len)
                {
                    memcpy(chunk_cells(early) + early->top, h, (size_t)len * sizeof(WmCell));
                    span_placed(engine, early, early->top);
                    early->top += len;
                    early->live += len;
                    late->live -= len;
                    h->owner = NULL;
                    break;
                }
        }
    for (WmChunk* c = engine->code_area.chunks; c;)
    {
        WmChunk* next = c->next;
        if (!c->live && c != engine->code_area.build)
            chunk_free(engine, c);
        else
            chunk_settle_top(c);
        c = next;
    }
}

/* Cells the area could give by compacting: room at the tops and in the holes. */
static size_t area_free_cells(WmEngine* engine)
{
    size_t free_cells = 0;
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
        free_cells += c->size - c->live;
    return free_cells;
}

#if WM_CODE_MOVE_ALWAYS
/* Tests only: every unpinned span, the one written included, to a new chunk; the old places filled with a pattern. */
static void move_always(WmEngine* engine)
{
    uint32_t total = 0;
    WmChunk* fresh;
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
        for (uint32_t at = 0; at < c->top; at += span_len(span_at(c, at)))
            if (span_at(c, at)->owner && !span_stays(span_at(c, at)))
                total += span_len(span_at(c, at));
    if (!total || !(fresh = (WmChunk*)wm_code_allocate(engine, NULL, chunk_bytes(total))))
        return;
    fresh->size = total;
    fresh->top = 0;
    fresh->live = 0;
    fresh->next = NULL;
    for (WmChunk* c = engine->code_area.chunks; c; c = c->next)
        for (uint32_t at = 0; at < c->top; at += span_len(span_at(c, at)))
        {
            WmSpan* h = span_at(c, at);
            uint32_t len = span_len(h);
            WmCode* owner = h->owner;
            if (!owner || span_stays(h))
                continue;
            memcpy(chunk_cells(fresh) + fresh->top, h, (size_t)len * sizeof(WmCell));
            memset((WmCell*)(void*)h + SPAN_CELLS, 0xA5, (size_t)h->cells * sizeof(WmCell));
            h->owner = NULL;
            c->live -= len;
            span_placed(engine, fresh, fresh->top);
            fresh->top += len;
            fresh->live += len;
        }
    fresh->next = engine->code_area.chunks;
    engine->code_area.chunks = fresh;
    engine->code_area.bytes += chunk_bytes(total);
    for (WmChunk* c = engine->code_area.chunks; c;)
    {
        WmChunk* next = c->next;
        if (!c->live && c != engine->code_area.build)
            chunk_free(engine, c);
        c = next;
    }
}
#endif

/*
 * A span of cells records for owner: at a top with room, else after
 * compaction when the area has the room in holes, else in a new chunk,
 * else dropping records by CLOCK and trying again. Its header, or NULL when
 * nothing more can go. The stacks pinned meanwhile.
 */
static WmSpan* area_take(WmEngine* engine, uint32_t cells, WmCode* owner, WmChunk** out_chunk, uint32_t* out_at)
{
    WmSpan* h = NULL;
    cells = span_round(cells);
    pin_stacks(engine, 1);
#if WM_CODE_MOVE_ALWAYS
    move_always(engine);
#endif
    for (;;)
    {
        if ((h = chunk_put(engine, cells, owner, out_chunk, out_at)))
            break;
        if (area_free_cells(engine) >= SPAN_CELLS + cells)
        {
            compact(engine);
            if ((h = chunk_put(engine, cells, owner, out_chunk, out_at)))
                break;
        }
        if (chunk_new(engine, SPAN_CELLS + cells) && (h = chunk_put(engine, cells, owner, out_chunk, out_at)))
            break;
        if (!make_room(engine))
            break;
    }
    pin_stacks(engine, 0);
    return h;
}

WmCell* wm_area_alloc(WmEngine* engine, WmCode* owner, uint32_t cells)
{
    area_verify(engine, __func__);
    WmChunk* c;
    uint32_t at;
    WmSpan* h = area_take(engine, cells ? cells : 1u, owner, &c, &at);
    return h ? (WmCell*)(void*)h + SPAN_CELLS : NULL;
}

void wm_area_free(WmEngine* engine, WmCell* records)
{
    area_verify(engine, __func__);
    WmChunk* c = records ? chunk_of(engine, records) : NULL;
    WmSpan* h;
    if (!c)
        return;
    h = span_of(records);
#if WM_CODE_MOVE_ALWAYS
    memset(records, 0xA5, (size_t)h->cells * sizeof(WmCell));
#endif
    h->owner = NULL;
    c->live -= span_len(h);
    if ((WmCell*)(void*)h + span_len(h) == chunk_cells(c) + c->top)
        chunk_settle_top(c);
    if (!c->live && c != engine->code_area.build)
        chunk_free(engine, c);
}

WmCell* wm_area_begin(WmEngine* engine, uint32_t cells)
{
    area_verify(engine, __func__);
    WmChunk* c;
    uint32_t at;
    if (!area_take(engine, cells, BUILD, &c, &at))
        return NULL;
    engine->code_area.build = c;
    engine->code_area.build_at = at;
    return chunk_cells(c) + at + SPAN_CELLS;
}

/* The span being written grows in place when it is at its chunk's top and the chunk has room for cells. */
static int build_grows(WmEngine* engine, uint32_t cells)
{
    WmChunk* c = engine->code_area.build;
    WmSpan* h = span_at(c, engine->code_area.build_at);
    if (engine->code_area.build_at + span_len(h) != c->top || c->size - engine->code_area.build_at < SPAN_CELLS + cells)
        return 0;
    c->live += cells - h->cells;
    h->cells = cells;
    c->top = engine->code_area.build_at + span_len(h);
    return 1;
}

/*
 * The span being written, with room for cells now: in place, else after
 * compaction (which may move it), else in a chunk of its own with what was
 * written copied once, else dropping records and trying again. Its first
 * cell, or NULL (it stays as it was) when nothing can make room.
 */
WmCell* wm_area_grow(WmEngine* engine, uint32_t cells)
{
    WmCell* p = NULL;
    if (!engine->code_area.build)
        return NULL;
    cells = span_round(cells);
    pin_stacks(engine, 1);
#if WM_CODE_MOVE_ALWAYS
    move_always(engine);
#endif
    for (;;)
    {
        WmChunk* c;
        WmChunk* fresh;
        WmSpan* h;
        if (build_grows(engine, cells))
            break;
        if (area_free_cells(engine) >= cells)
        {
            compact(engine);
            if (build_grows(engine, cells))
                break;
        }
        c = engine->code_area.build;
        h = span_at(c, engine->code_area.build_at);
        if ((fresh = chunk_new(engine, SPAN_CELLS + cells)))
        {
            uint32_t len = span_len(h);
            memcpy(chunk_cells(fresh), h, (size_t)len * sizeof(WmCell));
            h->owner = NULL;
            c->live -= len;
            chunk_settle_top(c);
            engine->code_area.build = fresh;
            engine->code_area.build_at = 0;
            fresh->top = len;
            fresh->live = len;
            if (!c->live)
                chunk_free(engine, c);
            if (build_grows(engine, cells))
                break;
        }
        if (!make_room(engine))
        {
            pin_stacks(engine, 0);
            return NULL;
        }
    }
    p = chunk_cells(engine->code_area.build) + engine->code_area.build_at + SPAN_CELLS;
    pin_stacks(engine, 0);
    return p;
}

/*
 * The span written, cut to count cells and given to its owner: its first
 * cell (NULL: none was begun). It is its chunk's last span, so the top
 * follows its end.
 */
WmCell* wm_area_end(WmEngine* engine, WmCode* owner, uint32_t count)
{
    area_verify(engine, __func__);
    WmChunk* c = engine->code_area.build;
    WmSpan* h;
    if (!c)
        return NULL;
    h = span_at(c, engine->code_area.build_at);
    count = span_round(count);
    c->live -= h->cells - count;
    h->cells = count;
    h->owner = owner;
    c->top = engine->code_area.build_at + span_len(h);
    engine->code_area.build = NULL;
    return chunk_cells(c) + engine->code_area.build_at + SPAN_CELLS;
}

void wm_area_cancel(WmEngine* engine)
{
    area_verify(engine, __func__);
    WmChunk* c = engine->code_area.build;
    WmSpan* h;
    if (!c)
        return;
    h = span_at(c, engine->code_area.build_at);
    c->live -= span_len(h);
    c->top = engine->code_area.build_at;
    engine->code_area.build = NULL;
    chunk_settle_top(c);
    if (!c->live)
        chunk_free(engine, c);
}

/* After a span found its owner: a chunk whose unused top is more than a quarter of the area gives it back. */
void wm_area_settle(WmEngine* engine)
{
    size_t held = 0;
    for (WmChunk* k = engine->code_area.chunks; k; k = k->next)
        held += k->size;
    for (WmChunk* c = engine->code_area.chunks; c;)
    {
        WmChunk* next = c->next;
        if ((size_t)(c->size - c->top) * 4u > held && c->size - c->top > WM_CODE_SLACK)
        {
            pin_stacks(engine, 1);
            chunk_cut(engine, c);
            pin_stacks(engine, 0);
        }
        c = next;
    }
}

/* Every chunk's unused top back to the heap, empty chunks freed (memory before code); 1 when the heap got some. */
static int area_give_back(WmEngine* engine)
{
    size_t before = engine->code_area.bytes;
    if (!engine->code_area.chunks)
        return 0;
    pin_stacks(engine, 1);
    compact(engine);
    for (WmChunk* c = engine->code_area.chunks; c;)
    {
        WmChunk* next = c->next;
        chunk_cut(engine, c);
        c = next;
    }
    pin_stacks(engine, 0);
    return engine->code_area.bytes < before;
}

/* A function's records copied from the image into the area, dropping others for the room; with none, it runs from the image. */
static void from_image(WmEngine* engine, WmModule* m, WmCode* code)
{
    uint32_t i = (uint32_t)(code - m->codes);
    const WmCell* cells = m->image + m->image_index[i];
    uint32_t count = m->image_index[i + 1u] - m->image_index[i];
    WmCell* copy;
    ++code->pinned;
    copy = wm_area_alloc(engine, code, count);
    --code->pinned;
    code->record_cells = (uint16_t)count;
    code->mapped = !copy;
    if (copy)
    {
        memcpy(copy, cells, (size_t)count * sizeof(WmCell));
        code->own = copy;
        wm_area_settle(engine);
    }
    else
        code->records = cells;
}

/*
 * A function's records, dropping others while there is no memory for them.
 * side: its side table entries, NULL to make them again. Not counted in
 * the cache yet. With a code image they are copied from it, or read there.
 * keep 0: only counted (code->cells), for wm_fast_predecode.
 */
int wm_code_make(WmModule* m, WmCode* code, const WmSide* side, int keep)
{
    WmEngine* engine = wm_engine_of_module(m);
    int result;
    if (m->image && !side)
    {
        from_image(engine, m, code);
        return 0;
    }
    pin_stacks(engine, 1);
    ++code->pinned;
    do
    {
        WmSide* made = NULL;
        if (side || !(result = wm_code_side(m, (uint32_t)(code - m->codes), &made)))
            result = wm_predecode(engine, m, code, side ? side : made, keep);
        wm_free(made);
    } while (result == -WM_ENOMEM && make_room(engine));
    --code->pinned;
    pin_stacks(engine, 0);
    if (!result && keep)
        wm_area_settle(engine);
    return result;
}

int wm_code_load(WmModule* m, WmCode* code)
{
    WmEngine* engine = wm_engine_of_module(m);
    int result;
    if (code->records)
        return 0;
    if (!WM_RUNS_FAST(m))
        return WM_FAIL_IN(engine, CALL_NOT_PREDECODED);
    /*
     * One not checked at load (wm_fast_predecode) keeps its entries, and runs
     * in place when its records cannot be made; refused at a call too, it
     * runs in place for good, as HotSpot leaves a method it could not compile.
     */
    if (code->unchecked == 2)
        return E_MEMORY_IN(engine);
    if ((result = wm_code_make(m, code, code->unchecked ? m->side + code->side : NULL, 1)))
    {
        if (!code->unchecked)
            return result;
        code->unchecked = 2;
        return E_MEMORY_IN(engine);
    }
    code->used = 1;
    if (code->mapped)
        return 0;
    WmCodeCache* cache = &engine->code_cache;
    cache->bytes += (size_t)code->record_cells * sizeof(WmCell);
    if (cache->limit && cache->bytes > cache->limit)
    {
        pin_stacks(engine, 1);
        ++code->pinned;
        while (cache->bytes > cache->limit && evict_one(engine))
            ;
        --code->pinned;
        pin_stacks(engine, 0);
    }
    return 0;
}

/*
 * Memory before code: the heap is short. The area's unused tops and empty
 * chunks go back first, keeping every function; else one function's
 * records (or a tail) go, and what that frees in the area goes back too.
 * 1 when something went, 0 when nothing could.
 */
int wm_fast_drop_one(WmEngine* engine)
{
    int dropped;
    if (area_give_back(engine))
        return 1;
    pin_stacks(engine, 1);
    dropped = make_room(engine);
    pin_stacks(engine, 0);
    if (dropped)
        (void)area_give_back(engine);
    return dropped;
}

/* Memory paths call it in every build: the cache is there only with the register loop (decision 29). */
static inline int drop_one(WmEngine* engine)
{
    return engine->fast ? engine->fast->drop_one(engine) : 0;
}

int wm_code_drop_one(void) { return drop_one(&wm_engine); }
#if WM_STORE_BYTES
int wm_code_drop_one_in(WmEngine* engine) { return drop_one(engine); }
#endif

size_t wm_code_cache_trim(size_t keep)
{
    WmEngine* engine = &wm_engine;
    WmCodeCache* cache = &engine->code_cache;
    pin_stacks(engine, 1);
    while (cache->bytes > keep && evict_one(engine))
        ;
    /*
     * Functions that found no room run from the image until here: their next
     * call copies them in if there is room. Tails the loop in place kept go.
     */
    for (WmModule* m = cache->modules; m; m = m->cached_next)
        for (uint32_t i = 0; i < defined(m); ++i)
            if (!m->codes[i].pinned)
            {
                if (m->codes[i].mapped)
                    wm_code_drop(engine, &m->codes[i]);
                wm_reg_tail_free(&m->codes[i]);
            }
    pin_stacks(engine, 0);
    return cache->bytes;
}

#else

int wm_code_drop_one(void) { return 0; }
#if WM_STORE_BYTES
int wm_code_drop_one_in(WmEngine* engine) { (void)engine; return 0; }
#endif
void wm_set_code_allocator(WmAllocator allocator) { (void)allocator; }
void wm_code_cache_limit(size_t bytes) { (void)bytes; }
size_t wm_code_cache_bytes(void) { return 0; }
size_t wm_code_area_bytes(void) { return 0; }
size_t wm_code_cache_trim(size_t keep)
{
    (void)keep;
    return 0;
}

#endif
