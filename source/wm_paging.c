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
/* A frame slot whose frame is in the pager's storage. */
#define WM_FRAME_OUT ((uint8_t*)(uintptr_t)1u)


static inline WmEngine* memory_engine(const WmMemory* memory)
{
    return wm_engine_of_store(memory->owned.store);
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
 * at frames that are in RAM, however much is in storage. A memory keeps
 * each frame's place in the ring (ring_place), so a frame leaves it at once.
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

static void ring_add(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    WmPageRing* ring = &engine->page_ring;
    if (!memory->ring_place || !ring_room(engine))
        return;
    ring->entries[ring->count].memory = memory;
    ring->entries[ring->count].index = index;
    memory->ring_place[index] = ring->count++;
}

static void ring_remove(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    WmPageRing* ring = &engine->page_ring;
    uint32_t place;
    if (!memory->ring_place || (place = memory->ring_place[index]) == WM_NONE)
        return;
    memory->ring_place[index] = WM_NONE;
    WM_ASSERT(ring->entries && place < ring->count);
    /* The last frame in the ring takes its place. */
    if (place != --ring->count)
    {
        ring->entries[place] = ring->entries[ring->count];
        ring->entries[place].memory->ring_place[ring->entries[place].index] = place;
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

static int frame_out(const uint8_t* frame) { return frame == WM_FRAME_OUT; }

static int frame_here(const uint8_t* frame) { return frame && !frame_out(frame); }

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

/*
 * A frame still being read in the background is needed now: wait for the
 * read to end. 0 when it failed, and then the frame is back in storage.
 */
static int finish_loading(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    /* Only a memory with a pager has marks and slots. */
    if (!memory->pager || !(memory->marks[index] & WM_MARK_LOADING))
        return 1;
    memory->marks[index] &= (uint16_t)~WM_MARK_LOADING;
    if (!(engine->pager.frame_error = memory->pager->finish(memory->pager->context, memory->slots[index])))
        return 1;
    ring_remove(engine, memory, index);
    frame_free(&engine->page_pool, memory->frames[index]);
    memory->frames[index] = WM_FRAME_OUT;
    --engine->pager.resident;
    return 0;
}

/* A frame of a memory leaves it: freed, or its slot let go. */
static void free_frame(WmEngine* engine, WmMemory* memory, uint32_t index)
{
    uint8_t* frame;
    if (frame_in_block(memory, index))
        return;
    /* No read or write may go on with a frame that is freed. */
    (void)finish_loading(engine, memory, index);
    if (memory->pager && (memory->marks[index] & WM_MARK_WRITING))
    {
        memory->marks[index] &= (uint16_t)~(WM_MARK_WRITING | WM_MARK_LEAVING);
        (void)memory->pager->finish(memory->pager->context, memory->slots[index]);
    }
    frame = memory->frames[index];
    if (memory->pager && memory->slots[index] != WM_NONE)
    {
        memory->pager->drop(memory->pager->context, memory->slots[index]);
        memory->slots[index] = WM_NONE;
    }
    if (frame_here(frame))
    {
        ring_remove(engine, memory, index);
        frame_free(&engine->page_pool, frame);
        if (memory->pager)
            --engine->pager.resident;
    }
    memory->frames[index] = NULL;
}

/*
 * A frame of a memory, made (zeroed) if it was untouched or brought back
 * from the pager's storage, and marked dirty when it is for writing; NULL
 * without memory, past the end, or when it cannot come into RAM.
 */
static uint8_t* wm_memory_frame(WmMemory* memory, uint32_t index, int write)
{
    WmEngine* engine = memory_engine(memory);
    uint8_t* frame;
    if (memory->data)
        return memory->data + ((wm_size)index << WM_FRAME_LOG2);
    if (index >= memory->frame_count)
        return NULL;
    if (!finish_loading(engine, memory, index))
        return NULL;
    /* On its way out but touched: it stays, and counts as dirty, its copy may not hold. */
    if (memory->marks && (memory->marks[index] & WM_MARK_LEAVING))
        memory->marks[index] = (uint16_t)((memory->marks[index] & ~WM_MARK_LEAVING) | WM_MARK_DIRTY);
    frame = memory->frames[index];
    if (!frame_here(frame))
    {
        /* Untouched, or in the pager's storage: into RAM now. */
        uint8_t* made = new_frame(engine, memory, index);
        if (!made)
        {
            engine->pager.frame_error = E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
            return NULL;
        }
        /* Back from storage, its slot keeps a copy: clean until written. */
        if (frame_out(memory->frames[index]) &&
            (engine->pager.frame_error = memory->pager->read(memory->pager->context, memory->slots[index], made)))
        {
            frame_free(&engine->page_pool, made);
            --engine->pager.resident;
            return NULL;
        }
        memory->frames[index] = frame = made;
        ring_add(engine, memory, index);
    }
    if (memory->marks)
        memory->marks[index] |= (uint16_t)(WM_MARK_TOUCHED | (write ? WM_MARK_DIRTY : 0u));
    return frame;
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
    if (!memory->frames[index])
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
    uint8_t** frames = (uint8_t**)frames_calloc(memory->owned.store, frame_count + 1u, sizeof(uint8_t*));
    if (!frames)
        return 0;
    for (uint32_t i = 0; i < whole; ++i)
        frames[i] = memory->data + ((wm_size)i << WM_FRAME_LOG2);
    if (size & (WM_FRAME - 1u))
    {
        frames[whole] = (uint8_t*)frames_calloc(memory->owned.store, WM_FRAME, 1);
        if (!frames[whole])
        {
            wm_free(frames);
            return 0;
        }
        memcpy(frames[whole], memory->data + ((wm_size)whole << WM_FRAME_LOG2), (size_t)(size & (WM_FRAME - 1u)));
    }
    memory->frames = frames;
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
    memory->marks = (uint16_t*)frames_calloc(memory->owned.store, memory->frame_count + 1u, sizeof(uint16_t));
    memory->slots = (uint32_t*)frames_calloc(memory->owned.store, (size_t)memory->frame_count + 1u, sizeof(uint32_t));
    memory->ring_place = (uint32_t*)frames_calloc(memory->owned.store, (size_t)memory->frame_count + 1u, sizeof(uint32_t));
    if (!memory->marks || !memory->slots || !memory->ring_place || !pager->reserve(pager->context, (int32_t)reserved))
    {
        wm_free(memory->marks);
        wm_free(memory->slots);
        wm_free(memory->ring_place);
        memory->marks = NULL;
        memory->slots = NULL;
        memory->ring_place = NULL;
        return 0;
    }
    memset(memory->slots, 0xFF, ((size_t)memory->frame_count + 1u) * sizeof(uint32_t));
    memcpy(memory->ring_place, memory->slots, ((size_t)memory->frame_count + 1u) * sizeof(uint32_t));
    /* Frames it has already (a copied partial frame) have no copy in storage. */
    for (uint32_t i = memory->block_frames; i < memory->frame_count; ++i)
        if (frame_here(memory->frames[i]))
        {
            ++engine->pager.resident;
            memory->marks[i] = WM_MARK_DIRTY;
            ring_add(engine, memory, i);
        }
    memory->pager = pager;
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
    for (uint32_t i = first; i < count; ++i)
    {
        memory->frames[i] = (uint8_t*)frames_calloc(memory->owned.store, WM_FRAME, 1);
        if (!memory->frames[i])
        {
            while (i-- > first)
            {
                wm_free(memory->frames[i]);
                memory->frames[i] = NULL;
            }
            return 0;
        }
    }
    return 1;
}

/* More frame slots for a paged memory that grows. */
static int grow_frames(WmMemory* memory, uint32_t frame_count)
{
    uint8_t** frames;
    WmStore* store = memory->owned.store;
    if (frame_count <= memory->frame_count)
        return 1;
    frames = (uint8_t**)frames_realloc(store, memory->frames, ((size_t)frame_count + 1u) * sizeof(uint8_t*));
    if (!frames)
        return 0;
    memset(frames + memory->frame_count, 0, (size_t)(frame_count - memory->frame_count) * sizeof(uint8_t*));
    memory->frames = frames;
    if (memory->marks)
    {
        uint16_t* marks = (uint16_t*)frames_realloc(store, memory->marks, ((size_t)frame_count + 1u) * sizeof(uint16_t));
        if (!marks)
            return 0;
        memset(marks + memory->frame_count, 0, (size_t)(frame_count - memory->frame_count) * sizeof(uint16_t));
        memory->marks = marks;
    }
    if (memory->slots)
    {
        uint32_t* slots = (uint32_t*)frames_realloc(store, memory->slots, ((size_t)frame_count + 1u) * sizeof(uint32_t));
        if (!slots)
            return 0;
        memset(slots + memory->frame_count, 0xFF, (size_t)(frame_count - memory->frame_count) * sizeof(uint32_t));
        memory->slots = slots;
    }
    if (memory->ring_place)
    {
        uint32_t* places = (uint32_t*)frames_realloc(store, memory->ring_place, ((size_t)frame_count + 1u) * sizeof(uint32_t));
        if (!places)
            return 0;
        memset(places + memory->frame_count, 0xFF, (size_t)(frame_count - memory->frame_count) * sizeof(uint32_t));
        memory->ring_place = places;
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
    int result;
    if (memory->marks[index] & WM_MARK_LOADING)
        return WM_STOP_PAGE;
    if (!frame_out(memory->frames[index]) || !memory->pager->read_start)
        return 0;
    if (!(made = new_frame(engine, memory, index)))
        return E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    result = memory->pager->read_start(memory->pager->context, memory->slots[index], made, memory, index);
    if (result && result != WM_STOP_PAGE)
    {
        frame_free(&engine->page_pool, made);
        --engine->pager.resident;
        return result;
    }
    memory->frames[index] = made;
    ring_add(engine, memory, index);
    if (result)
        memory->marks[index] |= WM_MARK_LOADING;
    return result;
}

void wm_memory_frame_stored(WmMemory* memory, uint32_t index, int result)
{
    WmEngine* engine = memory_engine(memory);
    uint16_t marks;
    if (!memory->marks || index >= memory->frame_count || !(memory->marks[index] & WM_MARK_WRITING))
        return;
    marks = memory->marks[index];
    memory->marks[index] &= (uint16_t)~(WM_MARK_WRITING | WM_MARK_LEAVING);
    /* Not stored: it stays in RAM, still dirty. Touched meanwhile: it stayed, dirty already. */
    if (result || !(marks & WM_MARK_LEAVING))
    {
        memory->marks[index] |= WM_MARK_DIRTY;
        return;
    }
    ring_remove(engine, memory, index);
    frame_free(&engine->page_pool, memory->frames[index]);
    memory->frames[index] = WM_FRAME_OUT;
    --engine->pager.resident;
}

void wm_memory_frame_loaded(WmMemory* memory, uint32_t index, int result)
{
    WmEngine* engine = memory_engine(memory);
    if (!memory->marks || index >= memory->frame_count || !(memory->marks[index] & WM_MARK_LOADING))
        return;
    memory->marks[index] &= (uint16_t)~WM_MARK_LOADING;
    if (result)
    {
        ring_remove(engine, memory, index);
        frame_free(&engine->page_pool, memory->frames[index]);
        memory->frames[index] = WM_FRAME_OUT;
        --engine->pager.resident;
    }
}


static int page_fault(WmTlb* tlb, WmMemory* memory, uint32_t address, uint32_t offset, uint32_t size, int write)
{
    WmEngine* engine = memory_engine(memory);
    uint64_t end = (uint64_t)address + offset + size;
    uint32_t ea = address + offset;
    uint8_t* frame;
    WmTlbEntry* e;
    if (end > WM_MEMORY_SIZE(memory))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    /* A TLB entry holds aligned accesses within one frame of a memory with a number. */
    /* Frames of the access in storage come back in the background, also for one made through the memory functions. */
    if (memory->marks)
    {
        int first = start_loading(memory, ea >> WM_FRAME_LOG2);
        int last = (uint32_t)(end - 1u) >> WM_FRAME_LOG2 != ea >> WM_FRAME_LOG2
            ? start_loading(memory, (uint32_t)(end - 1u) >> WM_FRAME_LOG2) : 0;
        if (first && first != WM_STOP_PAGE)
            return first;
        if (first || last)
            return last && last != WM_STOP_PAGE ? last : WM_STOP_PAGE;
    }
    if (memory->space == WM_SPACE_UNCACHED || (ea & (size - 1u)) || (ea & (WM_FRAME - 1u)) + size > WM_FRAME)
        return WM_STOP_EMULATE;
    frame = wm_memory_frame(memory, ea >> WM_FRAME_LOG2, write);
    if (!frame)
        return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    e = &tlb->entries[(ea >> WM_FRAME_LOG2) & (WM_TLB_ENTRIES - 1u)];
    e->tag = (ea & WM_FRAME_MASK) | ((uint32_t)memory->space << 3);
    /* Stores go through once the frame is dirty (or nothing stores it). */
    e->wtag = !memory->marks || (memory->marks[ea >> WM_FRAME_LOG2] & WM_MARK_DIRTY) ? e->tag : WM_TLB_EMPTY;
    e->addend = (uintptr_t)frame - (uintptr_t)(ea & WM_FRAME_MASK);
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
    for (uint32_t i = (address + offset) >> WM_FRAME_LOG2; memory->marks && i <= (uint32_t)(end - 1u) >> WM_FRAME_LOG2; ++i)
        if (frame_out(memory->frames[i]) || (memory->marks[i] & WM_MARK_LOADING))
            return WM_STOP_EMULATE;
    return page_fault(tlb, memory, address, offset, size, write);
}

/* ---- Taking frames out of RAM ---- */

uint32_t wm_memory_frames(const WmMemory* memory) { return memory->data ? 0 : memory->frame_count; }

uint32_t wm_memory_frame_slot(const WmMemory* memory, uint32_t index)
{
    if (memory->data || !memory->slots || index >= memory->frame_count)
        return WM_NONE;
    return memory->slots[index];
}

int wm_memory_frame_unstore(WmMemory* memory, uint32_t index)
{
    WmEngine* engine = memory_engine(memory);
    if (!memory->pager || memory->data || !memory->slots || index >= memory->frame_count)
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), FRAME_HAS_NO_SLOT);
    if (memory->slots[index] == WM_NONE)
        return 0;
    /* A write on its way to the slot ends first; the frame stays in RAM. */
    if (memory->marks[index] & WM_MARK_WRITING)
    {
        (void)memory->pager->finish(memory->pager->context, memory->slots[index]);
        memory->marks[index] &= (uint16_t)~(WM_MARK_WRITING | WM_MARK_LEAVING);
    }
    /* In RAM, and dirty: it is written to a new slot when it leaves again. */
    if (!wm_memory_frame(memory, index, 1))
        return engine->pager.frame_error ? engine->pager.frame_error : E_MEMORY_IN(wm_engine_of_store(memory->owned.store));
    memory->pager->drop(memory->pager->context, memory->slots[index]);
    memory->slots[index] = WM_NONE;
    return 0;
}

uint32_t wm_memory_stored(const WmMemory* memory)
{
    uint32_t bytes = 0;
    for (uint32_t i = 0; !memory->data && i < memory->frame_count; ++i)
        if (frame_out(memory->frames[i]))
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

int wm_memory_frame_look(WmMemory* memory, uint32_t index)
{
    int touched;
    if (!memory->pager || index >= memory->frame_count || !frame_here(memory->frames[index]) ||
        frame_in_block(memory, index) || (memory->marks[index] & (WM_MARK_PINS | WM_MARK_LOADING | WM_MARK_WRITING)))
        return -1;
    touched = (memory->marks[index] & WM_MARK_TOUCHED) != 0;
    /* The next touch must miss the TLB to mark the frame again. */
    memory->marks[index] &= (uint16_t)~WM_MARK_TOUCHED;
    tlb_forget_frame(memory, index);
    return touched;
}

int wm_memory_frame_take(WmMemory* memory, uint32_t index)
{
    WmEngine* engine = memory_engine(memory);
    uint32_t slot = 0;
    int result;
    uint8_t* frame;
    if (wm_memory_frame_look(memory, index) < 0)
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), FRAME_STAYS_IN_RAM);
    frame = memory->frames[index];
    slot = memory->slots[index];
    /*
     * A dirty frame of zeros is untouched again: no write, and its slot, if
     * it had one, goes (as Linux keeps no copy of a page filled with zeros).
     */
    if ((memory->marks[index] & WM_MARK_DIRTY) && frame_is_zero(frame))
    {
        if (slot != WM_NONE)
            memory->pager->drop(memory->pager->context, slot);
        slot = WM_NONE;
        memory->slots[index] = WM_NONE;
        memory->marks[index] &= (uint16_t)~WM_MARK_DIRTY;
    }
    /* Only a dirty frame is written; a clean one has its copy, or was never written (zeros). */
    if (memory->marks[index] & WM_MARK_DIRTY)
    {
        /* In the background, it stays in RAM, out of the TLB, until the write ends. */
        if (memory->pager->write_start)
        {
            result = memory->pager->write_start(memory->pager->context, &slot, frame, memory, index);
            if (result == WM_STOP_PAGE)
            {
                tlb_forget_frame(memory, index);
                memory->slots[index] = slot;
                memory->marks[index] = (uint16_t)((memory->marks[index] & ~WM_MARK_DIRTY) | WM_MARK_WRITING | WM_MARK_LEAVING);
                return WM_STOP_PAGE;
            }
        }
        else
            result = memory->pager->write(memory->pager->context, &slot, frame);
        if (result)
            return result;
        memory->slots[index] = slot;
        memory->marks[index] &= (uint16_t)~WM_MARK_DIRTY;
    }
    ring_remove(engine, memory, index);
    memory->frames[index] = slot != WM_NONE ? WM_FRAME_OUT : NULL;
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
        int result = 0;
        if (frame_here(memory->frames[i]))
            memcpy(to, memory->frames[i], WM_FRAME);
        else if (frame_out(memory->frames[i]))
            result = memory->pager->read(memory->pager->context, memory->slots[i], to);
        if (result)
        {
            wm_free(data);
            return result;
        }
    }
    for (uint32_t i = 0; i < memory->frame_count; ++i)
    {
        free_frame(engine, memory, i);
        memory->marks[i] = 0;
    }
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
    if (o->memory && !o->memory->data)
    {
        o->memory->frames[o->index] = pool_frame(pool, slot);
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
        fixed[s] = m && m != memory && (m->data || (m->marks[pool->owners[s].index] & WM_MARK_BUSY) || memory_in_use(m));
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
        uint8_t* frame = memory->frames[j];
        if (frame_here(frame) && in_pool(pool, frame))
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
        /* Taken for frame j, to be read or zeroed below; frames[j] still says where it is. */
        pool->owners[t].memory = memory;
        pool->owners[t].index = j;
    }
    /* The frames not in RAM come in: from storage, or zero. */
    for (uint32_t j = 0; j < n; ++j)
    {
        uint8_t* to = pool_frame(pool, best + j);
        uint8_t* frame = memory->frames[j];
        int result = 0;
        if (frame_here(frame) && in_pool(pool, frame))
        {
            ++here;
            continue;
        }
        if (frame_here(frame))
            memcpy(to, frame, WM_FRAME);
        else if (frame_out(frame))
            result = memory->pager->read(memory->pager->context, memory->slots[j], to);
        else
            memset(to, 0, WM_FRAME);
        if (result)
        {
            /* The places taken for frames still to come are free again; the memory stays paged, its frames moved. */
            for (uint32_t k = 0; k < n; ++k)
                if (!(frame_here(memory->frames[k]) && in_pool(pool, memory->frames[k])))
                    pool->owners[best + k].memory = NULL;
            return result;
        }
    }
    /* The memory is its block now: frames, ring places, storage slots and marks go. */
    for (uint32_t j = 0; j < n; ++j)
    {
        uint8_t* frame = memory->frames[j];
        if (frame_here(frame))
        {
            ring_remove(engine, memory, j);
            if (!in_pool(pool, frame))
            {
                wm_free(frame);
                --engine->pager.resident;
            }
        }
        if (memory->slots[j] != WM_NONE)
        {
            memory->pager->drop(memory->pager->context, memory->slots[j]);
            memory->slots[j] = WM_NONE;
        }
        memory->frames[j] = NULL;
        memory->marks[j] = 0;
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
    for (uint32_t i = 0; i < memory->frame_count; ++i)
        if (memory->marks[i] & WM_MARK_BUSY)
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

/* Frame index of a memory in one block to storage now, or to nothing (its slot let go) when it is all zero. */
static int block_frame_out(WmMemory* memory, uint32_t index)
{
    const uint8_t* frame = memory->data + ((size_t)index << WM_FRAME_LOG2);
    if (!frame_is_zero(frame))
        return memory->pager->write(memory->pager->context, &memory->slots[index], frame);
    if (memory->slots[index] != WM_NONE)
        memory->pager->drop(memory->pager->context, memory->slots[index]);
    memory->slots[index] = WM_NONE;
    return 0;
}

int wm_memory_clean(WmMemory* memory, uint32_t* out_written)
{
    int result;
    *out_written = 0;
    if (!memory->pager || !memory->marks)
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
        if ((result = block_frame_out(memory, memory->copied)))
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
        uint8_t* frame = memory->frames[index];
        uint32_t slot = memory->slots[index];
        if (!(memory->marks[index] & WM_MARK_DIRTY) || !frame_here(frame) || frame_in_block(memory, index) ||
            (memory->marks[index] & WM_MARK_BUSY))
            continue;
        if (frame_is_zero(frame))
        {
            if (slot != WM_NONE)
                memory->pager->drop(memory->pager->context, slot);
            slot = WM_NONE;
        }
        else if ((result = memory->pager->write(memory->pager->context, &slot, frame)))
            return result;
        memory->slots[index] = slot;
        /* Clean now, and out of the TLB: the next store marks it dirty again. */
        memory->marks[index] &= (uint16_t)~WM_MARK_DIRTY;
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
    if (!is_pager_block(memory))
        return 0;
    for (uint32_t i = 0; i < memory->frame_count; ++i)
        if (memory->marks[i] & WM_MARK_PINS)
            return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), MEMORY_HELD_BY_HOST);
    /*
     * Each frame is written from the block as it is, but those copied ahead
     * since it last changed; until all are, the block stays the memory.
     */
    copied = block_copied(memory);
    for (uint32_t i = 0; i < memory->frame_count && !result; ++i)
        if ((i < copied || !(result = block_frame_out(memory, i))) && memory->slots[i] != WM_NONE)
            memory->frames[i] = WM_FRAME_OUT;
    if (result)
    {
        /* The frames stored so far let their slots go: nothing of the block stays in storage. */
        for (uint32_t i = 0; i < memory->frame_count; ++i)
        {
            if (frame_out(memory->frames[i]))
            {
                memory->pager->drop(memory->pager->context, memory->slots[i]);
                memory->slots[i] = WM_NONE;
            }
            memory->frames[i] = NULL;
        }
        return result;
    }
    memory->data = NULL;
    if (in_pool(pool, data))
        pool_release_block(pool, data, memory->frame_count);
    else
        wm_free(data);
    engine->pager.resident -= memory->frame_count;
    for (uint32_t i = 0; i < memory->frame_count; ++i)
        memory->marks[i] = 0;
    memory->copied = 0;
    space_renew(memory);
    return 0;
}

static int paged_pin(WmMemory* memory, uint32_t address, uint32_t length, int delta)
{
    WmEngine* engine = memory_engine(memory);
    for (uint32_t i = address >> WM_FRAME_LOG2; i <= (address + length - 1u) >> WM_FRAME_LOG2; ++i)
    {
        if (delta > 0)
        {
            /* A host with a pointer may write: the frame counts as dirty. */
            int full = (memory->marks[i] & WM_MARK_PINS) == WM_MARK_PINS;
            if (full || (!memory->data && !wm_memory_frame(memory, i, 1)))
            {
                /* Unpin what this call pinned. */
                while (i-- > address >> WM_FRAME_LOG2)
                    --memory->marks[i];
                return full || !engine->pager.frame_error ? E_MEMORY_IN(wm_engine_of_store(memory->owned.store)) : engine->pager.frame_error;
            }
            ++memory->marks[i];
        }
        else if (memory->marks[i] & WM_MARK_PINS)
            --memory->marks[i];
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
        mem->frames = (uint8_t**)frames_calloc(store, count + 1u, sizeof(uint8_t*));
        mem->frame_count = count;
        if (!mem->frames || !(pager ? take_pager(mem) : make_frames(mem, 0, count)))
        {
            wm_free(mem->frames);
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
    for (uint32_t i = 0; mem->frames && i < mem->frame_count; ++i)
        free_frame(engine, mem, i);
    leave_pager(engine, mem);
    wm_free(mem->frames);
    wm_free(mem->marks);
    wm_free(mem->slots);
    wm_free(mem->ring_place);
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
    for (uint32_t i = 0; i < mem->frame_count; ++i)
        if (frame_here(mem->frames[i]) && !frame_in_block(mem, i))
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
        if (value || memory->frames[index])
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
uint32_t wm_memory_frame_slot(const WmMemory* memory, uint32_t index) { (void)memory, (void)index; return 0xFFFFFFFFu; }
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
