/*
 * Paged memory (decision 30, there once a host lists wm_paging): frames of
 * WM_FRAME_SIZE bytes (4 KiB unless built otherwise) anywhere in the heap,
 * so a memory never needs a large free block. Every frame is made when the
 * memory is made or grows, so a memory.grow that succeeds has the memory
 * behind it and an access never runs out. A block that cannot grow becomes
 * paged without a copy: its frames stay where they are. With a pager,
 * frames go to storage and back; the TLB keeps where they are for the
 * interpreter. Without WM_HAS_MMU (WM_FRAME_SIZE 0) only its calls remain,
 * doing nothing.
 */
#include "wm_internal.h"

#include <string.h>

#if WM_HAS_MMU

/* ---- TLBs and address spaces ---- */

static void space_release(WmMemory* memory, WmEngine* engine)
{
    WmTlb* tlb = &engine->tlb;
    uint32_t space = memory->space;
    if (!space || space == WM_SPACE_UNCACHED)
        return;
    /* Entries of a memory go from the TLB: its frames moved or went. */
    for (uint32_t i = 0; i < WM_TLB_ENTRIES; ++i)
        if (((tlb->entries[i].tag >> 3) & (WM_SPACES - 1u)) == space)
            tlb->entries[i].tag = tlb->entries[i].wtag = WM_TLB_EMPTY;
    engine->spaces[space / 32u] &= ~(1u << (space % 32u));
    memory->space = 0;
}

/*
 * A fresh number for a paged memory. With none left it gets
 * WM_SPACE_UNCACHED and is never in a TLB, which is still correct, only
 * slower: no number but the empty entries' 0 is ever cached under it.
 */
static void space_renew(WmMemory* memory)
{
    WmEngine* engine = wm_engine_of_store(memory->owned.store);
    space_release(memory, engine);
    for (uint32_t n = 1; n < WM_SPACE_UNCACHED; ++n)
        if (!(engine->spaces[n / 32u] & (1u << (n % 32u))))
        {
            engine->spaces[n / 32u] |= 1u << (n % 32u);
            memory->space = (uint16_t)n;
            return;
        }
    memory->space = WM_SPACE_UNCACHED;
}

/* ---- Pager ---- */

#define WM_MARK_TOUCHED 0x8000u
#define WM_MARK_DIRTY 0x4000u
/* Being read in the background: in RAM, but not to be used before it ends. */
#define WM_MARK_LOADING 0x2000u
/* A write of it in the background, until the host says it ended: it may not start another. */
#define WM_MARK_WRITING 0x1000u
/* On its way out with that write: its RAM goes when the write ends, unless it is touched first. */
#define WM_MARK_LEAVING 0x0800u
#define WM_MARK_PINS 0x07FFu
static inline WmEngine* memory_engine(const WmMemory* memory)
{
    return wm_engine_of_store(memory->owned.store);
}

/*
 * ---- Frames in RAM: each memory's table ----
 *
 * A paged memory keeps an entry only for each frame in RAM (decision 71),
 * so what paging keeps grows with RAM, not with the memory: a memory of
 * 64 MiB mostly in storage needs no more than the frames it has in RAM.
 * The table is open addressing by frame index, at most three quarters
 * full; an entry that goes moves the ones after it back, so a search
 * stops at the first empty place. An entry's address holds only until
 * the next entry is added or goes.
 */

static uint32_t table_place(const WmMemory* memory, uint32_t index)
{
    /* Fibonacci hashing: frames next to each other spread over the table. */
    return (uint32_t)(index * 2654435769u) & (memory->table_size - 1u);
}

/* The entry of frame index in RAM, or NULL: untouched, or in the pager's storage. */
static WmFrameEntry* entry_of(const WmMemory* memory, uint32_t index)
{
    if (!memory->table_count)
        return NULL;
    for (uint32_t at = table_place(memory, index);; at = (at + 1u) & (memory->table_size - 1u))
    {
        WmFrameEntry* e = &memory->table[at];
        if (!e->frame)
            return NULL;
        if (e->index == index)
            return e;
    }
}

static uint16_t marks_of(const WmMemory* memory, uint32_t index)
{
    const WmFrameEntry* e = entry_of(memory, index);
    return e ? e->marks : 0u;
}

/* Room in the table for count entries in all: 0 when the heap has none. */
static int table_room(WmMemory* memory, uint32_t count)
{
    WmFrameEntry* old = memory->table;
    uint32_t old_size = memory->table_size, size = old_size ? old_size : 8u;
    WmFrameEntry* table;
    if ((uint64_t)count * 4u <= (uint64_t)old_size * 3u)
        return 1;
    while ((uint64_t)count * 4u > (uint64_t)size * 3u)
        size *= 2u;
    /* Records give way while the heap refuses, as for a frame. */
    while (!(table = (WmFrameEntry*)wm_store_calloc(memory->owned.store, size, sizeof(WmFrameEntry))))
        if (!wm_code_drop_one_in(memory_engine(memory)))
            return 0;
    memory->table = table;
    memory->table_size = size;
    for (uint32_t i = 0; i < old_size; ++i)
        if (old[i].frame)
        {
            uint32_t at = table_place(memory, old[i].index);
            while (table[at].frame)
                at = (at + 1u) & (size - 1u);
            table[at] = old[i];
        }
    wm_free(old);
    return 1;
}

/* Frame index comes into RAM at frame: its entry (not in the ring, no marks), or NULL when the heap has no room. */
static WmFrameEntry* entry_add(WmMemory* memory, uint32_t index, uint8_t* frame)
{
    uint32_t at;
    if (!table_room(memory, memory->table_count + 1u))
        return NULL;
    at = table_place(memory, index);
    while (memory->table[at].frame)
        at = (at + 1u) & (memory->table_size - 1u);
    memory->table[at] = (WmFrameEntry){.frame = frame, .index = index, .ring_place = WM_NONE};
    ++memory->table_count;
    return &memory->table[at];
}

/* A frame leaves RAM: its entry e goes, and those after it that belong nearer move back. */
static void entry_remove(WmMemory* memory, WmFrameEntry* e)
{
    uint32_t mask = memory->table_size - 1u, hole = (uint32_t)(e - memory->table);
    for (uint32_t at = (hole + 1u) & mask; memory->table[at].frame; at = (at + 1u) & mask)
    {
        uint32_t home = table_place(memory, memory->table[at].index);
        /* It may fill the hole when its home is not between the hole and it (cyclically). */
        if (((at - home) & mask) >= ((at - hole) & mask))
        {
            memory->table[hole] = memory->table[at];
            hole = at;
        }
    }
    memory->table[hole].frame = NULL;
    /* Empty: the table goes, as a memory all in storage keeps nothing in RAM. */
    if (!--memory->table_count)
    {
        wm_free(memory->table);
        memory->table = NULL;
        memory->table_size = 0;
    }
}

/* Words of a bitmap of a memory's frames: a bit each, one word at least. */
static size_t copies_words(uint32_t frames) { return (size_t)frames / 32u + 1u; }

/* Whether the pager holds a copy of frame index (where it holds it is the pager's). */
static int has_copy(const WmMemory* memory, uint32_t index)
{
    return memory->copies && (memory->copies[index / 32u] >> (index % 32u) & 1u);
}

static void set_copy(WmMemory* memory, uint32_t index)
{
    memory->copies[index / 32u] |= 1u << (index % 32u);
}

/* Frame index's copy goes, if it has one: the pager may forget it. */
static void drop_copy(WmMemory* memory, uint32_t index)
{
    if (!memory->pager || !has_copy(memory, index))
        return;
    memory->pager->drop(memory->pager->context, memory, index);
    memory->copies[index / 32u] &= ~(1u << (index % 32u));
}

/* A frame not in RAM that has its copy in the pager's storage. */
static int frame_stored(const WmMemory* memory, uint32_t index)
{
    return has_copy(memory, index) && !entry_of(memory, index);
}

int wm_set_pager_in(WmEngine* engine, const WmPager* pager)
{
    if (pager == engine->pager.port)
        return 0;
    if (engine->pager.memories || engine->pager.resident)
        return -WM_EBUSY;
    /* A pager moves frames: memories are paged from now on (decision 30). */
    if (pager)
        wm_paging_add_in(engine);
    engine->pager.port = pager;
    return 0;
}

uint32_t wm_pager_resident_in(const WmEngine* engine)
{
    return engine->pager.port ? engine->pager.resident : 0;
}

uint32_t wm_frame_size(void) { return WM_FRAME; }

/*
 * The frames in RAM of every memory with a pager, as a ring the pager's
 * CLOCK hand goes round (an OS's core map): taking a frame out looks only
 * at frames that are in RAM, however much is in storage. A frame's entry
 * keeps its place in the ring (ring_place), so a frame leaves it at once.
 */

/* Room in the ring for one more frame: 0 when the heap has none. */
static int ring_room(WmEngine* engine)
{
    WmPageRing* ring = &engine->page_ring;
    WmRingEntry* entries;
    uint32_t size;
    if (ring->count < ring->size)
        return 1;
    size = ring->size ? 2u * ring->size : 16u;
    /* Memory before code, as for a frame: records give way while the heap refuses. */
    while (!(entries = wm_allocator_resize(&engine->allocator, ring->entries, (size_t)size * sizeof(*entries))))
        if (!wm_code_drop_one_in(engine))
            return 0;
    ring->entries = entries;
    ring->size = size;
    return 1;
}

/* A frame of a memory with a pager, in RAM (its entry e made), joins the ring. */
static void ring_add(WmEngine* engine, WmMemory* memory, WmFrameEntry* e)
{
    WmPageRing* ring = &engine->page_ring;
    if (!memory->pager || !ring_room(engine))
        return;
    ring->entries[ring->count].memory = memory;
    ring->entries[ring->count].index = e->index;
    e->ring_place = ring->count++;
}

static void ring_remove(WmEngine* engine, WmFrameEntry* e)
{
    WmPageRing* ring = &engine->page_ring;
    uint32_t place = e->ring_place;
    if (place == WM_NONE)
        return;
    e->ring_place = WM_NONE;
    WM_ASSERT(ring->entries && place < ring->count);
    /* The last frame in the ring takes its place. */
    if (place != --ring->count)
    {
        ring->entries[place] = ring->entries[ring->count];
        entry_of(ring->entries[place].memory, ring->entries[place].index)->ring_place = place;
    }
    if (!ring->count)
    {
        wm_allocator_resize(&engine->allocator, ring->entries, 0);
        ring->entries = NULL;
        ring->size = ring->hand = 0;
    }
}

int wm_pager_hand_in(WmEngine* engine, WmMemory** memory, uint32_t* index)
{
    WmPageRing* ring = &engine->page_ring;
    if (!ring->count)
        return 0;
    if (ring->hand >= ring->count)
        ring->hand = 0;
    *memory = ring->entries[ring->hand].memory;
    *index = ring->entries[ring->hand].index;
    ++ring->hand;
    return 1;
}

WmMemory* wm_memory_next_in(const WmEngine* engine, WmMemory* after) { return after ? after->next : engine->pager.memories; }

/* A frame's entry e leaves the ring and the table (its frame is the caller's to free). */
static void entry_leave(WmEngine* engine, WmMemory* memory, WmFrameEntry* e)
{
    ring_remove(engine, e);
    entry_remove(memory, e);
}

/* A frame's entry goes from the TLB: it left RAM. */
static void tlb_forget_frame(const WmMemory* memory, uint32_t index)
{
    WmTlb* tlb = &wm_engine_of_store(memory->owned.store)->tlb;
    WmTlbEntry* e = &tlb->entries[index & (WM_TLB_ENTRIES - 1u)];
    if (e->tag == ((index << WM_FRAME_LOG2) | ((uint32_t)memory->space << 3)))
        e->tag = e->wtag = WM_TLB_EMPTY;
}

/* ---- Frames ---- */

/* Frames a memory of size bytes takes. */
static uint32_t frames_for(wm_size size)
{
    return (uint32_t)((size + WM_FRAME - 1u) >> WM_FRAME_LOG2);
}

static int frame_in_block(const WmMemory* memory, uint32_t index)
{
    return memory->block && index < memory->block_frames;
}

/*
 * Allocations for frames and their tables. When the heap has no room,
 * predecoded code goes first, one function's records at a time: it is
 * made again when called, while a program's memory cannot be refused.
 */
static void* frames_calloc(WmStore* store, size_t count, size_t size)
{
    void* p;
    while (!(p = wm_store_calloc(store, count, size)) && wm_code_drop_one_in(wm_engine_of_store(store)))
        ;
    return p;
}

static void* frames_realloc(WmStore* store, void* ptr, size_t size)
{
    void* p;
    while (!(p = wm_realloc(ptr, size)) && wm_code_drop_one_in(wm_engine_of_store(store)))
        ;
    return p;
}

/*
 * The frame pool (decision 6): a region the host gives for frames, so they
 * do not cut up the heap. With a pool every frame of a memory with a pager
 * comes from it, and a memory in one block is its frames in a row there.
 * The engine knows which memory and index use each frame of the pool, and
 * every pointer to it (the memory's frame table, the TLB), so it moves
 * frames to make room for a block.
 */

static uint8_t* pool_frame(const WmPagePool* pool, uint32_t slot)
{
    return pool->frames + ((size_t)slot << WM_FRAME_LOG2);
}

static int in_pool(const WmPagePool* pool, const uint8_t* frame)
{
    uintptr_t address = (uintptr_t)frame, start = (uintptr_t)pool->frames;
    return pool->frames && address >= start && address - start < ((size_t)pool->count << WM_FRAME_LOG2);
}

static uint32_t pool_slot(const WmPagePool* pool, const uint8_t* frame)
{
    return (uint32_t)((size_t)(frame - pool->frames) >> WM_FRAME_LOG2);
}

int wm_set_frame_pool_in(WmEngine* engine, uint8_t* memory, uint32_t frames)
{
    WmPagePool* pool = &engine->page_pool;
    WmPoolOwner* owners = NULL;
    if (memory == pool->frames && frames == pool->count)
        return 0;
    for (uint32_t i = 0; i < pool->count; ++i)
        if (pool->owners[i].memory)
            return -WM_EBUSY;
    if (memory && frames)
    {
        if (SIZE_MAX / frames < sizeof(*owners) || SIZE_MAX / frames < WM_FRAME)
            return -WM_EINVAL;
        if (!(owners = wm_allocator_resize(&engine->allocator, NULL, (size_t)frames * sizeof(*owners))))
            return -WM_ENOMEM;
        memset(owners, 0, (size_t)frames * sizeof(*owners));
        wm_paging_add_in(engine);
    }
    if (pool->owners)
        wm_allocator_resize(&engine->allocator, pool->owners, 0);
    *pool = (WmPagePool){.frames = owners ? memory : NULL, .owners = owners, .count = owners ? frames : 0};
    return 0;
}

/* A free frame of the pool for frame index of memory, zeroed; NULL when every one is used. */
static uint8_t* pool_take(WmPagePool* pool, WmMemory* memory, uint32_t index)
{
    for (uint32_t n = 0; n < pool->count; ++n)
    {
        uint32_t s = (pool->hint + n) % pool->count;
        if (!pool->owners[s].memory)
        {
            pool->owners[s].memory = memory;
            pool->owners[s].index = index;
            pool->hint = s + 1u;
            memset(pool_frame(pool, s), 0, WM_FRAME);
            return pool_frame(pool, s);
        }
    }
    return NULL;
}

/* A block's frames go back to the pool. */
static void pool_release_block(WmPagePool* pool, const uint8_t* data, uint32_t frames)
{
    for (uint32_t i = 0, s = pool_slot(pool, data); i < frames; ++i)
        pool->owners[s + i].memory = NULL;
}

/* A frame leaves RAM or its memory: back to the pool it came from, or to the heap. */
static void frame_free(WmPagePool* pool, uint8_t* frame)
{
    if (in_pool(pool, frame))
        pool->owners[pool_slot(pool, frame)].memory = NULL;
    else
        wm_free(frame);
}

/*
 * A zeroed frame in RAM for frame index of owner, once pager has made room:
 * its choice first (a frame to storage); without a pool the code cache when
 * it has none (records are in the heap, not in the pool).
 */
static uint8_t* frame_with_room(WmEngine* engine, const WmPager* pager, WmStore* store, WmMemory* owner, uint32_t index)
{
    WmPagePool* pool = &engine->page_pool;
    uint8_t* frame;
    if (pager->room && !pager->room(pager->context, 0))
        return NULL;
    while (!(frame = pool->frames ? pool_take(pool, owner, index) : (uint8_t*)wm_store_calloc(store, WM_FRAME, 1)))
        if (!(pager->room && pager->room(pager->context, 1)) &&
            (pool->frames || !wm_code_drop_one_in(engine)))
            return NULL;
    ++engine->pager.resident;
    return frame;
}

/* A zeroed frame coming into RAM; with a pager, once it has made room. */
static uint8_t* new_frame(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    if (!memory->pager)
        return (uint8_t*)frames_calloc(memory->owned.store, WM_FRAME, 1);
    return ring_room(engine) ? frame_with_room(engine, memory->pager, memory->owned.store, memory, index) : NULL;
}

/*
 * Room in the table for one more frame in RAM: as for a frame, records give
 * way first, then a pager makes room (decision 26), so a frame that came
 * into RAM never fails for want of its entry while the pager can help.
 */
static int entry_room(WmMemory* memory)
{
    const WmPager* pager = memory->pager;
    while (!table_room(memory, memory->table_count + 1u))
        if (!(pager && pager->room && pager->room(pager->context, 1)))
            return 0;
    return 1;
}

/* The owner of the host's frames in the pool: never moved, as a block's are not (its data is set). */
static WmMemory g_host_frames = {.data = (uint8_t*)&g_host_frames};

uint8_t* wm_frame_get(void)
{
    const WmPager* pager = wm_engine.pager.port;
    if (pager)
        return frame_with_room(&wm_engine, pager, NULL, &g_host_frames, 0);
    uint8_t* frame = (uint8_t*)wm_calloc(WM_FRAME, 1);
    if (frame)
        ++wm_engine.pager.resident;
    return frame;
}

void wm_frame_put(uint8_t* frame)
{
    if (!frame)
        return;
    --wm_engine.pager.resident;
    frame_free(&wm_engine.page_pool, frame);
}

/* A frame of a memory with a pager leaves RAM: it is in storage (the pager's copy). */
static void frame_leaves(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    WmFrameEntry* e = entry_of(memory, index);
    uint8_t* frame = e->frame;
    entry_leave(engine, memory, e);
    frame_free(&engine->page_pool, frame);
    --engine->pager.resident;
}

/*
 * A frame still being read in the background is needed now: wait for the
 * read to end. 0 when it failed, and then the frame is back in storage.
 */
static int finish_loading(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    WmFrameEntry* e;
    /* Only a memory with a pager reads in the background. */
    if (!memory->pager || !(e = entry_of(memory, index)) || !(e->marks & WM_MARK_LOADING))
        return 1;
    e->marks &= (uint16_t)~WM_MARK_LOADING;
    if (!(engine->pager.frame_error = memory->pager->finish(memory->pager->context, memory, index)))
        return 1;
    /* The read failed: the frame is in storage again. */
    frame_leaves(engine, memory, index);
    return 0;
}

/* A frame of a memory leaves it: freed, and its copy let go. */
static void free_frame(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    WmFrameEntry* e;
    if (frame_in_block(memory, index))
        return;
    /* No read or write may go on with a frame that is freed. */
    (void)finish_loading(engine, memory, index);
    if (memory->pager && (e = entry_of(memory, index)) && (e->marks & WM_MARK_WRITING))
    {
        e->marks &= (uint16_t)~(WM_MARK_WRITING | WM_MARK_LEAVING);
        (void)memory->pager->finish(memory->pager->context, memory, index);
    }
    drop_copy(memory, index);
    if ((e = entry_of(memory, index)))
    {
        uint8_t* frame = e->frame;
        entry_leave(engine, memory, e);
        frame_free(&engine->page_pool, frame);
        if (memory->pager)
            --engine->pager.resident;
    }
}

/*
 * The entry of a frame of a paged memory, made (zeroed) if it was untouched
 * or brought back from the pager's storage, and marked dirty when it is for
 * writing; NULL past the end, or when it cannot come into RAM.
 */
static WmFrameEntry* frame_in(WmMemory* memory, uint32_t index, int write)
{
    WmEngine* engine = memory_engine(memory);
    WmFrameEntry* e;
    if (index >= memory->frame_count)
        return NULL;
    if (!finish_loading(engine, memory, index))
        return NULL;
    e = entry_of(memory, index);
    /* On its way out but touched: it stays, and counts as dirty, its copy may not hold. */
    if (e && (e->marks & WM_MARK_LEAVING))
        e->marks = (uint16_t)((e->marks & ~WM_MARK_LEAVING) | WM_MARK_DIRTY);
    if (!e)
    {
        /* Untouched, or in the pager's storage: into RAM now. */
        uint8_t* made = new_frame(engine, memory, index);
        if (!made)
        {
            engine->pager.frame_error = E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
            return NULL;
        }
        /* Back from storage (not in RAM here), the pager keeps its copy: clean until written. */
        if (has_copy(memory, index) &&
            (engine->pager.frame_error = memory->pager->read(memory->pager->context, memory, index, made)))
        {
            frame_free(&engine->page_pool, made);
            --engine->pager.resident;
            return NULL;
        }
        if (!entry_room(memory) || !(e = entry_add(memory, index, made)))
        {
            frame_free(&engine->page_pool, made);
            if (memory->pager)
                --engine->pager.resident;
            engine->pager.frame_error = E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
            return NULL;
        }
        ring_add(engine, memory, e);
    }
    if (memory->pager)
        e->marks |= (uint16_t)(WM_MARK_TOUCHED | (write ? WM_MARK_DIRTY : 0u));
    return e;
}

/* A frame of a memory: in its block, or as frame_in makes it; NULL when it cannot come into RAM. */
static uint8_t* wm_memory_frame(WmMemory* memory, uint32_t index, int write)
{
    WmFrameEntry* e;
    if (memory->data)
        return memory->data + ((wm_size)index << WM_FRAME_LOG2);
    return (e = frame_in(memory, index, write)) ? e->frame : NULL;
}

/*
 * A frame to read from, or NULL: an untouched one (*untouched set), which
 * reads as zeros without being made, or one that could not come back.
 */
static const uint8_t* frame_to_read(WmMemory* memory, uint32_t index, int* untouched)
{
    *untouched = 0;
    if (memory->data)
        return memory->data + ((wm_size)index << WM_FRAME_LOG2);
    if (!entry_of(memory, index) && !has_copy(memory, index))
    {
        *untouched = 1;
        return NULL;
    }
    return wm_memory_frame(memory, index, 0);
}

uint8_t wm_memory_byte(WmMemory* memory, uint32_t address)
{
    int untouched;
    const uint8_t* frame = frame_to_read(memory, address >> WM_FRAME_LOG2, &untouched);
    return frame ? frame[address & (WM_FRAME - 1u)] : 0;
}

/* A one-block memory becomes paged: its whole frames stay in the block, a partial last one is copied. */
static int make_paged(WmMemory* memory, uint32_t frame_count)
{
    wm_size size = WM_MEMORY_SIZE(memory);
    uint32_t whole = (uint32_t)(size >> WM_FRAME_LOG2);
    uint8_t* partial = NULL;
    if (!table_room(memory, frame_count))
        return 0;
    if (size & (WM_FRAME - 1u))
    {
        if (!(partial = (uint8_t*)frames_calloc(memory->owned.store, WM_FRAME, 1)))
            return 0;
        memcpy(partial, memory->data + ((wm_size)whole << WM_FRAME_LOG2), (size_t)(size & (WM_FRAME - 1u)));
    }
    /* The table has room for them all: no entry fails. */
    for (uint32_t i = 0; i < whole; ++i)
        (void)entry_add(memory, i, memory->data + ((wm_size)i << WM_FRAME_LOG2));
    if (partial)
        (void)entry_add(memory, whole, partial);
    memory->frame_count = frame_count;
    memory->block = memory->data;
    memory->block_frames = whole;
    memory->data = NULL;
    space_renew(memory);
    return 1;
}

/* A paged memory gets the pager: its frames from now on are reserved, made when touched, and may be taken out. */
static int take_pager(WmMemory* memory)
{
    WmEngine* engine = memory_engine(memory);
    const WmPager* pager = engine->pager.port;
    uint32_t reserved = memory->frame_count - memory->block_frames;
    if (!pager)
        return 1;
    memory->copies = (uint32_t*)frames_calloc(memory->owned.store, copies_words(memory->frame_count), sizeof(uint32_t));
    if (!memory->copies || !pager->reserve(pager->context, (int32_t)reserved))
    {
        wm_free(memory->copies);
        memory->copies = NULL;
        return 0;
    }
    memory->pager = pager;
    /* Frames it has already (a copied partial frame) have no copy in storage. */
    for (uint32_t i = 0; i < memory->table_size; ++i)
        if (memory->table[i].frame && !frame_in_block(memory, memory->table[i].index))
        {
            ++engine->pager.resident;
            memory->table[i].marks = WM_MARK_DIRTY;
            ring_add(engine, memory, &memory->table[i]);
        }
    memory->next = engine->pager.memories;
    engine->pager.memories = memory;
    return 1;
}

/* A memory in one block with the pager: its frames are all in RAM, in the block, and reserved in storage. */
static int is_pager_block(const WmMemory* memory) { return memory->data && memory->pager; }

/* Bytes of a block: whole frames with a pager, so each frame can go to storage as it is. */
static size_t block_bytes(int paged, wm_size size)
{
    return paged ? (size_t)frames_for(size) << WM_FRAME_LOG2 : (size_t)size;
}

static void leave_pager(WmEngine* engine, WmMemory* memory)
{
    WmMemory** at = &engine->pager.memories;
    if (!memory->pager)
        return;
    while (*at != memory)
        at = &(*at)->next;
    *at = memory->next;
    memory->pager->reserve(memory->pager->context, -(int32_t)(memory->frame_count - memory->block_frames));
}

/*
 * Make the frames from first up to count, all still missing; none stay
 * made when one cannot be.
 */
static int make_frames(WmMemory* memory, uint32_t first, uint32_t count)
{
    if (!table_room(memory, memory->table_count + (count - first)))
        return 0;
    for (uint32_t i = first; i < count; ++i)
    {
        uint8_t* frame = (uint8_t*)frames_calloc(memory->owned.store, WM_FRAME, 1);
        if (!frame)
        {
            while (i-- > first)
            {
                WmFrameEntry* e = entry_of(memory, i);
                frame = e->frame;
                entry_remove(memory, e);
                wm_free(frame);
            }
            return 0;
        }
        /* The table has room for them all: no entry fails. */
        (void)entry_add(memory, i, frame);
    }
    return 1;
}

/* More frames for a paged memory that grows: their bits of copies, with a pager; nothing else until they are in RAM. */
static int grow_frames(WmMemory* memory, uint32_t frame_count)
{
    if (frame_count <= memory->frame_count)
        return 1;
    if (memory->copies)
    {
        size_t had = copies_words(memory->frame_count), words = copies_words(frame_count);
        uint32_t* copies = (uint32_t*)frames_realloc(memory->owned.store, memory->copies, words * sizeof(uint32_t));
        if (!copies)
            return 0;
        memset(copies + had, 0, (words - had) * sizeof(uint32_t));
        memory->copies = copies;
    }
    memory->frame_count = frame_count;
    return 1;
}

/* Frames up to count reserved with the pager and in the memory's table: both, or neither. */
static int reserve_frames(WmMemory* mem, uint32_t count)
{
    int32_t more = (int32_t)(count - mem->frame_count);
    if (!mem->pager->reserve(mem->pager->context, more))
        return 0;
    if (grow_frames(mem, count))
        return 1;
    mem->pager->reserve(mem->pager->context, -more);
    return 0;
}

/* ---- Page faults ---- */

/*
 * A program touched a frame in storage: the pager may read it in the
 * background (WM_STOP_PAGE, the program waits) or has read it already.
 */
static int start_loading(WmMemory* memory, uint32_t index)
{
    WmEngine* engine = memory_engine(memory);
    uint8_t* made;
    WmFrameEntry* e;
    int result;
    if (marks_of(memory, index) & WM_MARK_LOADING)
        return WM_STOP_PAGE;
    if (!frame_stored(memory, index) || !memory->pager->read_start)
        return 0;
    if (!(made = new_frame(engine, memory, index)))
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    /* Its entry first: a read that has started is never left without one. */
    if (!entry_room(memory) || !entry_add(memory, index, made))
    {
        frame_free(&engine->page_pool, made);
        --engine->pager.resident;
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    }
    result = memory->pager->read_start(memory->pager->context, memory, index, made);
    /* Found again: the pager may have moved other frames meanwhile. */
    e = entry_of(memory, index);
    if (result && result != WM_STOP_PAGE)
    {
        entry_remove(memory, e);
        frame_free(&engine->page_pool, made);
        --engine->pager.resident;
        return result;
    }
    ring_add(engine, memory, e);
    if (result)
        e->marks |= WM_MARK_LOADING;
    return result;
}

void wm_memory_frame_stored(WmMemory* memory, uint32_t index, int result)
{
    WmEngine* engine = memory_engine(memory);
    WmFrameEntry* e;
    uint16_t marks;
    if (!memory->pager || index >= memory->frame_count || !(e = entry_of(memory, index)) || !(e->marks & WM_MARK_WRITING))
        return;
    marks = e->marks;
    e->marks &= (uint16_t)~(WM_MARK_WRITING | WM_MARK_LEAVING);
    /* Not stored: it stays in RAM, still dirty. Touched meanwhile: it stayed, dirty already. */
    if (result || !(marks & WM_MARK_LEAVING))
    {
        e->marks |= WM_MARK_DIRTY;
        return;
    }
    frame_leaves(engine, memory, index);
}

void wm_memory_frame_loaded(WmMemory* memory, uint32_t index, int result)
{
    WmEngine* engine = memory_engine(memory);
    WmFrameEntry* e;
    if (!memory->pager || index >= memory->frame_count || !(e = entry_of(memory, index)) || !(e->marks & WM_MARK_LOADING))
        return;
    e->marks &= (uint16_t)~WM_MARK_LOADING;
    if (result)
        frame_leaves(engine, memory, index);
}


static int page_fault(WmTlb* tlb, WmMemory* memory, uint32_t address, uint32_t offset, uint32_t size, int write)
{
    WmEngine* engine = memory_engine(memory);
    uint64_t end = (uint64_t)address + offset + size;
    uint32_t ea = address + offset;
    WmFrameEntry* frame;
    WmTlbEntry* e;
    if (end > WM_MEMORY_SIZE(memory))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    /* A TLB entry holds aligned accesses within one frame of a memory with a number. */
    /* Frames of the access in storage come back in the background, also for one made through the memory functions. */
    if (memory->pager)
    {
        int first = start_loading(memory, ea >> WM_FRAME_LOG2);
        int last = (uint32_t)(end - 1u) >> WM_FRAME_LOG2 != ea >> WM_FRAME_LOG2
            ? start_loading(memory, (uint32_t)(end - 1u) >> WM_FRAME_LOG2) : 0;
        if (first && first != WM_STOP_PAGE)
            return first;
        if (first || last)
            return last && last != WM_STOP_PAGE ? last : WM_STOP_PAGE;
    }
    /* A memory in one block is reached through the memory functions, as is what the TLB cannot hold. */
    if (memory->data || memory->space == WM_SPACE_UNCACHED || (ea & (size - 1u)) || (ea & (WM_FRAME - 1u)) + size > WM_FRAME)
        return WM_STOP_EMULATE;
    frame = frame_in(memory, ea >> WM_FRAME_LOG2, write);
    if (!frame)
        return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    e = &tlb->entries[(ea >> WM_FRAME_LOG2) & (WM_TLB_ENTRIES - 1u)];
    e->tag = (ea & WM_FRAME_MASK) | ((uint32_t)memory->space << 3);
    /* Stores go through once the frame is dirty (or nothing stores it). */
    e->wtag = !memory->pager || (frame->marks & WM_MARK_DIRTY) ? e->tag : WM_TLB_EMPTY;
    e->addend = (uintptr_t)frame->frame - (uintptr_t)(ea & WM_FRAME_MASK);
    return 0;
}

/*
 * page_fault for a frame that needs no reading: one in the pager's
 * storage or on its way back is left to the memory functions (the loop
 * in place reads it as it always has), so this never starts a read.
 */
static int page_fill(WmTlb* tlb, WmMemory* memory, uint32_t address, uint32_t offset, uint32_t size, int write)
{
    uint64_t end = (uint64_t)address + offset + size;
    if (end > WM_MEMORY_SIZE(memory))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    for (uint32_t i = (address + offset) >> WM_FRAME_LOG2; memory->pager && i <= (uint32_t)(end - 1u) >> WM_FRAME_LOG2; ++i)
        if (frame_stored(memory, i) || (marks_of(memory, i) & WM_MARK_LOADING))
            return WM_STOP_EMULATE;
    return page_fault(tlb, memory, address, offset, size, write);
}

/* ---- Taking frames out of RAM ---- */

uint32_t wm_memory_frames(const WmMemory* memory) { return memory->data ? 0 : memory->frame_count; }

int wm_memory_frame_unstore(WmMemory* memory, uint32_t index)
{
    WmEngine* engine = memory_engine(memory);
    if (!memory->pager || memory->data || index >= memory->frame_count)
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), FRAME_HAS_NO_SLOT);
    if (!has_copy(memory, index))
        return 0;
    /* A write on its way to storage ends first; the frame stays in RAM. */
    if (marks_of(memory, index) & WM_MARK_WRITING)
    {
        (void)memory->pager->finish(memory->pager->context, memory, index);
        entry_of(memory, index)->marks &= (uint16_t)~(WM_MARK_WRITING | WM_MARK_LEAVING);
    }
    /* In RAM, and dirty: it is written anew when it leaves again. */
    if (!wm_memory_frame(memory, index, 1))
        return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    drop_copy(memory, index);
    return 0;
}

uint32_t wm_memory_stored(const WmMemory* memory)
{
    uint32_t bytes = 0;
    for (uint32_t i = 0; !memory->data && i < memory->frame_count; ++i)
        if (frame_stored(memory, i))
            bytes += WM_FRAME;
    return bytes;
}

/* A frame of bytes all zero: it needs no copy in storage, as an untouched frame reads as zero. */
static int frame_is_zero(const uint8_t* frame)
{
    for (uint32_t i = 0; i < WM_FRAME; ++i)
        if (frame[i])
            return 0;
    return 1;
}

/* Frame index's entry when it may leave RAM, its touch mark cleared into *touched; NULL when it may not. */
static WmFrameEntry* entry_to_look(WmMemory* memory, uint32_t index, int* touched)
{
    WmFrameEntry* e;
    if (!memory->pager || index >= memory->frame_count || !(e = entry_of(memory, index)) ||
        frame_in_block(memory, index) || (e->marks & (WM_MARK_PINS | WM_MARK_LOADING | WM_MARK_WRITING)))
        return NULL;
    *touched = (e->marks & WM_MARK_TOUCHED) != 0;
    /* The next touch must miss the TLB to mark the frame again. */
    e->marks &= (uint16_t)~WM_MARK_TOUCHED;
    tlb_forget_frame(memory, index);
    return e;
}

int wm_memory_frame_look(WmMemory* memory, uint32_t index)
{
    int touched = 0;
    return entry_to_look(memory, index, &touched) ? touched : -1;
}

int wm_memory_frame_take(WmMemory* memory, uint32_t index)
{
    WmEngine* engine = memory_engine(memory);
    int result;
    uint8_t* frame;
    int touched = 0;
    WmFrameEntry* e = entry_to_look(memory, index, &touched);
    if (!e)
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), FRAME_STAYS_IN_RAM);
    frame = e->frame;
    /*
     * A dirty frame of zeros is untouched again: no write, and its copy, if
     * it had one, goes (as Linux keeps no copy of a page filled with zeros).
     */
    if ((e->marks & WM_MARK_DIRTY) && frame_is_zero(frame))
    {
        drop_copy(memory, index);
        e->marks &= (uint16_t)~WM_MARK_DIRTY;
    }
    /* Only a dirty frame is written; a clean one has its copy, or was never written (zeros). */
    if (e->marks & WM_MARK_DIRTY)
    {
        /* In the background, it stays in RAM, out of the TLB, until the write ends. */
        if (memory->pager->write_start)
        {
            result = memory->pager->write_start(memory->pager->context, memory, index, frame);
            if (result == WM_STOP_PAGE)
            {
                tlb_forget_frame(memory, index);
                set_copy(memory, index);
                e = entry_of(memory, index);
                e->marks = (uint16_t)((e->marks & ~WM_MARK_DIRTY) | WM_MARK_WRITING | WM_MARK_LEAVING);
                return WM_STOP_PAGE;
            }
        }
        else
            result = memory->pager->write(memory->pager->context, memory, index, frame);
        if (result)
            return result;
        set_copy(memory, index);
        entry_of(memory, index)->marks &= (uint16_t)~WM_MARK_DIRTY;
    }
    /* Out of RAM: in storage when it has a copy, untouched (zeros) when not. */
    entry_leave(engine, memory, entry_of(memory, index));
    frame_free(&engine->page_pool, frame);
    --engine->pager.resident;
    return 0;
}

uint32_t wm_memory_block_frames(const WmMemory* memory) { return is_pager_block(memory) ? memory->frame_count : 0u; }

/* Without a pool: a block from the heap, the frames copied or read into it. */
static int heap_block_in(WmMemory* memory)
{
    WmEngine* engine = memory_engine(memory);
    uint8_t* data;
    if (!(data = (uint8_t*)wm_store_calloc(memory->owned.store, ((size_t)memory->frame_count << WM_FRAME_LOG2) + 1u, 1)))
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    /* Every frame into the block first: until all are, the frames stay the memory. */
    for (uint32_t i = 0; i < memory->frame_count; ++i)
    {
        uint8_t* to = data + ((size_t)i << WM_FRAME_LOG2);
        const WmFrameEntry* e = entry_of(memory, i);
        int result = 0;
        if (e)
            memcpy(to, e->frame, WM_FRAME);
        else if (frame_stored(memory, i))
            result = memory->pager->read(memory->pager->context, memory, i, to);
        if (result)
        {
            wm_free(data);
            return result;
        }
    }
    /* Each frame's entry and copy go with it. */
    for (uint32_t i = 0; i < memory->frame_count; ++i)
        free_frame(engine, memory, i);
    /* No frame of it in the TLB any more, and no address space number needed. */
    space_release(memory, engine);
    memory->data = data;
    engine->pager.resident += memory->frame_count;
    return 0;
}

/* Marks a frame has while something else is using it: it stays where it is. */
#define WM_MARK_BUSY (WM_MARK_PINS | WM_MARK_LOADING | WM_MARK_WRITING | WM_MARK_LEAVING)

/*
 * A memory a call in progress uses: an instance of one of the functions on
 * the call stack of a runtime that is running or in a host function. The
 * host may hold pointers into it, so its frames and block do not move.
 */
static int memory_in_use(const WmMemory* memory)
{
#if WM_TRACKS_CALLERS
    for (const WmRuntime* rt = memory_engine(memory)->runtimes; rt; rt = rt->next)
    {
        if (!rt->nesting)
            continue;
        if (rt->caller && rt->caller_inst->memory == memory)
            return 1;
        for (const WmNest* n = rt->nest; n; n = n->up)
            if (n->caller && n->caller_inst->memory == memory)
                return 1;
        for (uint32_t i = 0; i < rt->depth; ++i)
            if (rt->frames[i].inst && rt->frames[i].inst->memory == memory)
                return 1;
    }
#else
    (void)memory;
#endif
    return 0;
}

/* The owner of pool frame slot finds it there again: its frame table, and no TLB entry left for the old place. */
static void pool_point(WmPagePool* pool, uint32_t slot)
{
    WmPoolOwner* o = &pool->owners[slot];
    WmFrameEntry* e;
    /* A place taken for a frame still to come has no entry yet: nothing points to it. */
    if (o->memory && !o->memory->data && (e = entry_of(o->memory, o->index)) && in_pool(pool, e->frame))
    {
        e->frame = pool_frame(pool, slot);
        tlb_forget_frame(o->memory, o->index);
    }
}

/* Two frames of the pool change places, bytes and owners. */
static void pool_swap(WmPagePool* pool, uint32_t a, uint32_t b)
{
    uint8_t* x = pool_frame(pool, a);
    uint8_t* y = pool_frame(pool, b);
    WmPoolOwner owner = pool->owners[a];
    for (uint32_t i = 0; i < WM_FRAME; i += 64u)
    {
        uint8_t keep[64];
        memcpy(keep, x + i, 64u);
        memcpy(x + i, y + i, 64u);
        memcpy(y + i, keep, 64u);
    }
    pool->owners[a] = pool->owners[b];
    pool->owners[b] = owner;
    pool_point(pool, a);
    pool_point(pool, b);
}

/* A free frame of the pool outside from..to (inclusive), or else inside after to; WM_NONE when none is. */
static uint32_t pool_free_slot(WmPagePool* pool, uint32_t from, uint32_t to, uint32_t end)
{
    for (uint32_t s = 0; s < pool->count; ++s)
        if ((s < from || s >= end) && !pool->owners[s].memory)
            return s;
    for (uint32_t s = to + 1u; s < end; ++s)
        if (!pool->owners[s].memory)
            return s;
    return WM_NONE;
}

/*
 * With a pool: the memory's frames in a row in it. A window of the pool is
 * chosen that holds nothing that may not move (another block, a frame in
 * use or busy) and the fewest frames of other memories; then frame j of the
 * memory is put in place j of the window, other frames moving out of the
 * way, and those still to come are read from storage or zeroed. No heap,
 * and no storage when the frames are in RAM.
 */
static int pool_block_in(WmMemory* memory)
{
    WmEngine* engine = memory_engine(memory);
    WmPagePool* pool = &engine->page_pool;
    uint32_t n = memory->frame_count, best = WM_NONE, best_cost = WM_NONE, free_count = 0, own = 0, here = 0;
    uint8_t* fixed;
    if (n > pool->count)
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    if (!(fixed = (uint8_t*)wm_allocator_resize(&engine->allocator, NULL, (size_t)pool->count + 1u)))
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    for (uint32_t s = 0; s < pool->count; ++s)
    {
        WmMemory* m = pool->owners[s].memory;
        free_count += !m;
        own += m == memory;
        fixed[s] = m && m != memory && (m->data || (marks_of(m, pool->owners[s].index) & WM_MARK_BUSY) || memory_in_use(m));
    }
    /* Room for the frames it has not in RAM yet. */
    if (free_count < n - own)
    {
        wm_allocator_resize(&engine->allocator, fixed, 0);
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    }
    for (uint32_t s = 0; s + n <= pool->count; ++s)
    {
        uint32_t cost = 0, j = 0;
        for (; j < n && !fixed[s + j]; ++j)
            if (pool->owners[s + j].memory && !(pool->owners[s + j].memory == memory && pool->owners[s + j].index == j))
                ++cost;
        if (j == n && cost < best_cost)
            best = s, best_cost = cost;
    }
    wm_allocator_resize(&engine->allocator, fixed, 0);
    /* Something that may not move is in the way of every window: later, when it may. */
    if (best == WM_NONE)
        return WM_STOP_PAGE;
    for (uint32_t j = 0; j < n; ++j)
    {
        uint32_t t = best + j;
        const WmFrameEntry* e = entry_of(memory, j);
        uint8_t* frame = e ? e->frame : NULL;
        if (frame && in_pool(pool, frame))
        {
            if (pool_slot(pool, frame) != t)
                pool_swap(pool, t, pool_slot(pool, frame));
            continue;
        }
        if (pool->owners[t].memory)
        {
            uint32_t to = pool_free_slot(pool, best, t, best + n);
            if (to == WM_NONE)
                return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
            pool_swap(pool, t, to);
        }
        /* Taken for frame j, to be read or zeroed below; its entry still says where it is. */
        pool->owners[t].memory = memory;
        pool->owners[t].index = j;
    }
    /* The frames not in RAM come in: from storage, or zero. */
    for (uint32_t j = 0; j < n; ++j)
    {
        uint8_t* to = pool_frame(pool, best + j);
        const WmFrameEntry* e = entry_of(memory, j);
        int result = 0;
        if (e && in_pool(pool, e->frame))
        {
            ++here;
            continue;
        }
        if (e)
            memcpy(to, e->frame, WM_FRAME);
        else if (frame_stored(memory, j))
            result = memory->pager->read(memory->pager->context, memory, j, to);
        else
            memset(to, 0, WM_FRAME);
        if (result)
        {
            /* The places taken for frames still to come are free again; the memory stays paged, its frames moved. */
            for (uint32_t k = 0; k < n; ++k)
                if (!((e = entry_of(memory, k)) && in_pool(pool, e->frame)))
                    pool->owners[best + k].memory = NULL;
            return result;
        }
    }
    /* The memory is its block now: entries, ring places and copies in storage go. */
    for (uint32_t j = 0; j < n; ++j)
    {
        WmFrameEntry* e = entry_of(memory, j);
        if (e)
        {
            uint8_t* frame = e->frame;
            entry_leave(engine, memory, e);
            if (!in_pool(pool, frame))
            {
                wm_free(frame);
                --engine->pager.resident;
            }
        }
        drop_copy(memory, j);
    }
    space_release(memory, engine);
    memory->data = pool_frame(pool, best);
    engine->pager.resident += n - here;
    return 0;
}

int wm_memory_block_in(WmMemory* memory)
{
    if (memory->data)
        return 0;
    if (!memory->pager || memory->block_frames)
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), BLOCK_NEEDS_PAGER);
    for (uint32_t i = 0; i < memory->table_size; ++i)
        if (memory->table[i].frame && (memory->table[i].marks & WM_MARK_BUSY))
            return WM_STOP_PAGE;
    /* A new block: nothing of it is copied ahead yet. */
    memory->copied = 0;
    WM_MEMORY_CHANGES(memory);
    return memory_engine(memory)->page_pool.frames ? pool_block_in(memory) : heap_block_in(memory);
}

/* The first frames of a memory in one block that have their copy in storage (wm_memory_clean). */
static uint32_t block_copied(const WmMemory* memory)
{
    return memory->copied_at == memory->changes ? memory->copied : 0u;
}

/* Frame index to storage now, or to nothing (its copy let go) when it is all zero. */
static int frame_out(WmMemory* memory, uint32_t index, const uint8_t* frame)
{
    int result;
    if (frame_is_zero(frame))
    {
        drop_copy(memory, index);
        return 0;
    }
    if ((result = memory->pager->write(memory->pager->context, memory, index, frame)))
        return result;
    set_copy(memory, index);
    return 0;
}

int wm_memory_clean(WmMemory* memory, uint32_t* out_written)
{
    int result;
    *out_written = 0;
    if (!memory->pager)
        return 0;
    if (is_pager_block(memory))
    {
        /* Changed since the copies were made: they start again from the first frame. */
        if (memory->copied_at != memory->changes)
        {
            memory->copied_at = memory->changes;
            memory->copied = 0;
        }
        if (memory->copied >= memory->frame_count)
            return 0;
        if ((result = frame_out(memory, memory->copied, memory->data + ((size_t)memory->copied << WM_FRAME_LOG2))))
            return result;
        ++memory->copied;
        *out_written = 1;
        return 0;
    }
    if (memory->data)
        return 0;
    /* Paged: the next dirty frame that may leave, from where the last search ended. */
    for (uint32_t n = 0; n < memory->frame_count; ++n)
    {
        uint32_t index = (memory->copied + n) % memory->frame_count;
        const WmFrameEntry* e = entry_of(memory, index);
        if (!e || !(e->marks & WM_MARK_DIRTY) || frame_in_block(memory, index) || (e->marks & WM_MARK_BUSY))
            continue;
        if ((result = frame_out(memory, index, e->frame)))
            return result;
        /* Clean now, and out of the TLB: the next store marks it dirty again. */
        entry_of(memory, index)->marks &= (uint16_t)~WM_MARK_DIRTY;
        tlb_forget_frame(memory, index);
        memory->copied = index + 1u;
        *out_written = 1;
        return 0;
    }
    return 0;
}

int wm_memory_block_out(WmMemory* memory)
{
    WmEngine* engine = memory_engine(memory);
    WmPagePool* pool = &engine->page_pool;
    uint8_t* data = memory->data;
    int result = 0;
    uint32_t copied;
    uint32_t done = 0;
    if (!is_pager_block(memory))
        return 0;
    if (memory->block_pins)
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), MEMORY_HELD_BY_HOST);
    /*
     * Each frame is written from the block as it is, but those copied ahead
     * since it last changed; until all are, the block stays the memory. Out
     * of RAM then, a frame with a copy is in storage, one without is zeros.
     */
    copied = block_copied(memory);
    for (; done < memory->frame_count && !result; ++done)
        if (done >= copied && (result = frame_out(memory, done, data + ((size_t)done << WM_FRAME_LOG2))))
            break;
    if (result)
    {
        /* The frames stored so far let their copies go: nothing of the block stays in storage. */
        for (uint32_t i = 0; i < done; ++i)
            drop_copy(memory, i);
        return result;
    }
    memory->data = NULL;
    if (in_pool(pool, data))
        pool_release_block(pool, data, memory->frame_count);
    else
        wm_free(data);
    engine->pager.resident -= memory->frame_count;
    memory->copied = 0;
    space_renew(memory);
    return 0;
}

static int paged_pin(WmMemory* memory, uint32_t address, uint32_t length, int delta)
{
    WmEngine* engine = memory_engine(memory);
    uint32_t first = address >> WM_FRAME_LOG2, last = (address + length - 1u) >> WM_FRAME_LOG2;
    /* A block counts its pinned frames: it does not leave RAM while any are. */
    if (memory->data)
    {
        uint32_t n = last - first + 1u;
        if (delta > 0)
            memory->block_pins += n;
        else
            memory->block_pins -= n < memory->block_pins ? n : memory->block_pins;
        return 0;
    }
    for (uint32_t i = first; i <= last; ++i)
    {
        if (delta > 0)
        {
            /* A host with a pointer may write: the frame counts as dirty. */
            WmFrameEntry* e = entry_of(memory, i);
            int full = e && (e->marks & WM_MARK_PINS) == WM_MARK_PINS;
            if (full || !(e = frame_in(memory, i, 1)))
            {
                /* Unpin what this call pinned. */
                while (i-- > first)
                    --entry_of(memory, i)->marks;
                return full || !engine->pager.frame_error ? E_MEMORY_IN(wm_engine_of_store(memory->owned.store)) : engine->pager.frame_error;
            }
            ++e->marks;
        }
        else
        {
            WmFrameEntry* e = entry_of(memory, i);
            if (e && (e->marks & WM_MARK_PINS))
                --e->marks;
        }
    }
    return 0;
}

/* A memory made with paging: one block from the heap without a pager, if it has one; paged otherwise. */
static int paged_make(WmMemory* mem, WmStore* store, wm_size size)
{
    const WmPager* pager = memory_engine(mem)->pager.port;
    if (!WM_MEMORY_ALWAYS_PAGED && !pager)
        mem->data = (uint8_t*)wm_store_calloc(store, (size_t)size + 1u, 1);
    if (!mem->data)
    {
        /* No block that large: paged, the frames made now, or reserved and made when touched. */
        uint32_t count = frames_for(size);
        mem->frame_count = count;
        if (!(pager ? take_pager(mem) : make_frames(mem, 0, count)))
        {
            wm_free(mem->table);
            mem->table = NULL;
            mem->table_size = mem->table_count = 0;
            return 0;
        }
        space_renew(mem);
        /* With a pager it starts paged, and goes into one block (from the pool if there is one) when the pager lets it. */
        if (!WM_MEMORY_ALWAYS_PAGED && pager && pager->block && pager->block(pager->context, count))
            (void)wm_memory_block_in(mem);
    }
    return 1;
}

/* What paging gave a memory, its frames and its place in the pager and the pool. */
static void paged_release(WmMemory* mem, WmEngine* engine)
{
    WmPagePool* pool = &engine->page_pool;
    space_release(mem, engine);
    if (is_pager_block(mem))
        engine->pager.resident -= mem->frame_count;
    for (uint32_t i = 0; !mem->data && i < mem->frame_count; ++i)
        free_frame(engine, mem, i);
    /* With a pager, a block's frames may have copies still (copied ahead). */
    for (uint32_t i = 0; mem->data && mem->pager && i < mem->frame_count; ++i)
        drop_copy(mem, i);
    leave_pager(engine, mem);
    /* What is left in the table is the former block's frames, freed with it. */
    wm_free(mem->table);
    wm_free(mem->copies);
    wm_free(mem->block);
    if (mem->data && in_pool(pool, mem->data))
    {
        pool_release_block(pool, mem->data, mem->frame_count);
        mem->data = NULL;
    }
}

static uint32_t paged_resident(const WmMemory* mem)
{
    uint32_t bytes = mem->block ? mem->block_frames << WM_FRAME_LOG2 : 0u;
    for (uint32_t i = 0; i < mem->table_size; ++i)
        if (mem->table[i].frame && !frame_in_block(mem, mem->table[i].index))
            bytes += WM_FRAME;
    return bytes;
}

/* memory.grow with paging: a block of the pool or the pager's, or paged; old, delta, pages and size as wm_memory_grow has them. */
static uint32_t paged_grow(WmMemory* mem, uint32_t old, uint32_t delta, uint32_t pages, wm_size size)
{
    WmEngine* engine = memory_engine(mem);
    WmPagePool* pool = &engine->page_pool;
    if (mem->data && in_pool(pool, mem->data))
    {
        /* A block of the pool grows in place, into free frames right after it, if the pager lets it. */
        uint32_t have = mem->frame_count, more = frames_for(size) - have;
        uint32_t first = pool_slot(pool, mem->data) + have;
        int room = mem->pager->block && mem->pager->block(mem->pager->context, more) && first + more <= pool->count;
        for (uint32_t i = 0; room && i < more; ++i)
            room = !pool->owners[first + i].memory;
        if (room)
        {
            if (!reserve_frames(mem, have + more))
                return WM_NONE;
            for (uint32_t i = 0; i < more; ++i)
            {
                pool->owners[first + i].memory = mem;
                pool->owners[first + i].index = have + i;
            }
            if (more)
                memset(pool_frame(pool, first), 0, (size_t)more << WM_FRAME_LOG2);
            engine->pager.resident += more;
            mem->pages = pages;
            return old;
        }
        /* No room after it: the block goes to storage and the memory grows paged. */
        if (wm_memory_block_out(mem))
            return WM_NONE;
    }
    if (mem->data)
    {
        uint8_t* data = NULL;
        /* A block with a pager grows in one block only if the pager lets the new frames stay in RAM too. */
        uint32_t more = mem->pager ? frames_for(size) - mem->frame_count : 0u;
        if (!mem->pager || (mem->pager->block && mem->pager->block(mem->pager->context, more)))
            data = (uint8_t*)wm_realloc(mem->data, block_bytes(mem->pager != NULL, size) + 1u);
        if (data)
        {
            mem->data = data;
            if (more)
            {
                if (!reserve_frames(mem, mem->frame_count + more))
                    return WM_NONE;
                engine->pager.resident += more;
            }
            memset(data + ((wm_size)old << mem->page_log2), 0, (size_t)((wm_size)delta << mem->page_log2));
            mem->pages = pages;
            return old;
        }
        /*
         * No room to grow in one block: the memory goes on paged. With a
         * pager its block goes to storage first, without one the block
         * keeps its frames.
         */
        if (mem->pager ? wm_memory_block_out(mem) != 0
                       : !make_paged(mem, frames_for((wm_size)old << mem->page_log2)) || !take_pager(mem))
            return WM_NONE;
    }
    {
        uint32_t first = frames_for((wm_size)old << mem->page_log2);
        uint32_t count = frames_for(size);
        /* With a pager reserved now, made when touched; without, the new frames made now, or memory.grow fails. */
        if (mem->pager ? !reserve_frames(mem, count) : !grow_frames(mem, count) || !make_frames(mem, first, count))
            return WM_NONE;
    }
    mem->pages = pages;
    return old;
}

static int paged_pointer(WmMemory* memory, uint32_t address, uint32_t length, uint8_t** out)
{
    WmEngine* engine = memory_engine(memory);
    if (length)
    {
        uint32_t first = address >> WM_FRAME_LOG2;
        uint32_t last = (address + length - 1u) >> WM_FRAME_LOG2;
        if (first == last)
        {
            uint8_t* frame = wm_memory_frame(memory, first, 1);
            if (!frame)
                return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
            *out = frame + (address & (WM_FRAME - 1u));
        }
        else if (memory->block && last < memory->block_frames)
            *out = memory->block + address;
    }
    return 0;
}

static int paged_read(WmMemory* memory, uint32_t address, uint8_t* to, uint32_t length)
{
    WmEngine* engine = memory_engine(memory);
    while (length)
    {
        uint32_t at = address & (WM_FRAME - 1u);
        uint32_t n = WM_FRAME - at < length ? WM_FRAME - at : length;
        int untouched;
        const uint8_t* frame = frame_to_read(memory, address >> WM_FRAME_LOG2, &untouched);
        if (frame)
            memcpy(to, frame + at, n);
        else if (untouched)
            memset(to, 0, n);
        else
            return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
        to += n, address += n, length -= n;
    }
    return 0;
}

static int paged_write(WmMemory* memory, uint32_t address, const uint8_t* from, uint32_t length)
{
    WmEngine* engine = memory_engine(memory);
    while (length)
    {
        uint32_t at = address & (WM_FRAME - 1u);
        uint32_t n = WM_FRAME - at < length ? WM_FRAME - at : length;
        uint8_t* frame = wm_memory_frame(memory, address >> WM_FRAME_LOG2, 1);
        if (!frame)
            return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
        memcpy(frame + at, from, n);
        from += n, address += n, length -= n;
    }
    return 0;
}

static int paged_fill(WmMemory* memory, uint32_t address, uint8_t value, uint32_t length)
{
    WmEngine* engine = memory_engine(memory);
    while (length)
    {
        uint32_t at = address & (WM_FRAME - 1u);
        uint32_t n = WM_FRAME - at < length ? WM_FRAME - at : length;
        uint32_t index = address >> WM_FRAME_LOG2;
        /* Zeros on an untouched frame need no frame. */
        if (value || entry_of(memory, index) || frame_stored(memory, index))
        {
            uint8_t* frame = wm_memory_frame(memory, index, 1);
            if (!frame)
                return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
            memset(frame + at, value, n);
        }
        address += n, length -= n;
    }
    return 0;
}

/*
 * Paging (decision 30): only wm_paging_add, which the parts wm_paging, a
 * pager and a frame pool attach through, names these, so a host that lists
 * none of them links none of it, and every memory is one block from the heap.
 */
#if !WM_MEMORY_ALWAYS_PAGED
static
#endif
const WmPaging wm_default_paging = {paged_make, paged_release, paged_grow,  paged_resident, paged_pointer, paged_read,
                                  paged_write, paged_fill,  wm_memory_byte, paged_pin,   page_fault,     page_fill};

int wm_paging_add_in(WmEngine* engine)
{
    engine->paging = &wm_default_paging;
    return 0;
}

#else

int wm_paging_add_in(WmEngine* engine)
{
    engine->last_reason = WM_REASON_NO_PAGING;
    return -WM_EUNSUPPORTED;
}
int wm_set_pager_in(WmEngine* engine, const WmPager* pager) { (void)engine; (void)pager; return 0; }
int wm_set_frame_pool_in(WmEngine* engine, uint8_t* memory, uint32_t frames)
{
    (void)engine;
    (void)memory;
    (void)frames;
    return 0;
}
uint32_t wm_pager_resident_in(const WmEngine* engine) { (void)engine; return 0; }
uint32_t wm_frame_size(void) { return 0; }
uint8_t* wm_frame_get(void) { return NULL; }
void wm_frame_put(uint8_t* frame) { (void)frame; }
int wm_pager_hand_in(WmEngine* engine, WmMemory** memory, uint32_t* index)
{
    (void)engine;
    (void)memory;
    (void)index;
    return 0;
}
void wm_memory_frame_loaded(WmMemory* memory, uint32_t index, int result) { (void)memory, (void)index, (void)result; }
void wm_memory_frame_stored(WmMemory* memory, uint32_t index, int result) { (void)memory, (void)index, (void)result; }
WmMemory* wm_memory_next_in(const WmEngine* engine, WmMemory* after) { (void)engine; (void)after; return NULL; }
uint32_t wm_memory_frames(const WmMemory* memory) { (void)memory; return 0; }
uint32_t wm_memory_stored(const WmMemory* memory) { (void)memory; return 0; }
int wm_memory_frame_unstore(WmMemory* memory, uint32_t index)
{
    (void)memory, (void)index;
    return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), NO_MMU);
}
uint32_t wm_memory_block_frames(const WmMemory* memory) { (void)memory; return 0; }
int wm_memory_block_out(WmMemory* memory) { (void)memory; return 0; }
int wm_memory_clean(WmMemory* memory, uint32_t* out_written)
{
    (void)memory;
    *out_written = 0;
    return 0;
}
int wm_memory_block_in(WmMemory* memory) { (void)memory; return 0; }
int wm_memory_frame_look(WmMemory* memory, uint32_t index) { (void)memory, (void)index; return -1; }
int wm_memory_frame_take(WmMemory* memory, uint32_t index)
{
    (void)memory, (void)index;
    return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), NO_MMU);
}

#endif

void wm_set_pager(const WmPager* pager) { (void)wm_set_pager_in(&wm_engine, pager); }
void wm_set_frame_pool(uint8_t* memory, uint32_t frames) { (void)wm_set_frame_pool_in(&wm_engine, memory, frames); }
uint32_t wm_pager_resident(void) { return wm_pager_resident_in(&wm_engine); }
int wm_pager_hand(WmMemory** memory, uint32_t* index) { return wm_pager_hand_in(&wm_engine, memory, index); }
WmMemory* wm_memory_next(WmMemory* after) { return wm_memory_next_in(&wm_engine, after); }
