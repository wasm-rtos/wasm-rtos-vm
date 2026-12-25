/*
 * Linear memory: made, grown, freed, read and written. A memory is one
 * block when the heap has room for it; when it has not, and paging is listed
 * (wm_paging), it is paged, and these functions go on through
 * its engine's paging table (wm_paging.c). The interpreter reaches a one-block memory
 * directly and a paged one through the TLB (wm_exec.c); everything else
 * (segments, bulk instructions, snapshots, the host) goes through here.
 */
#include "wm_internal.h"

#include <string.h>


static int in_bounds(const WmMemory* memory, uint32_t address, uint32_t length)
{
    return memory && !wm_out_of_bounds(address, length, WM_MEMORY_SIZE(memory));
}

/* ---- Memories ---- */

WmMemory* wm_memory_new(WmStore* store, uint32_t pages, uint32_t max_pages, uint8_t page_log2)
{
    wm_size size = (wm_size)pages << page_log2;
    WmMemory* mem;
    /* The store's host says how much its programs may have (decision 25). */
    if (!wm_store_may_grow(store, WM_EXTERN_MEMORY, (size_t)size))
        return NULL;
    if (!(mem = (WmMemory*)wm_store_calloc(store, 1, sizeof(WmMemory))))
        return NULL;
    /* Its pieces are charged to the store from the first (the store joins the list once it is made). */
    mem->owned.store = store;
    mem->pages = pages;
    mem->max_pages = max_pages;
    mem->page_log2 = page_log2;
#if WM_HAS_MMU
    const WmPaging* paging = wm_engine_of_store(store)->paging;
    if (paging ? !paging->make(mem, store, size)
               : !(mem->data = (uint8_t*)wm_store_calloc(store, (size_t)size + 1u, 1)))
#else
    if (!(mem->data = (uint8_t*)wm_store_calloc(store, (size_t)size + 1u, 1)))
#endif
    {
        wm_free(mem);
        return NULL;
    }
    wm_store_link(store, WM_LIST(memories), &mem->owned);
    return mem;
}

void wm_memory_free(WmMemory* mem)
{
    if (!mem)
        return;
#if WM_HAS_MMU
    WmEngine* engine = wm_engine_of_store(mem->owned.store);
#endif
    wm_store_unlink(&mem->owned, WM_LIST(memories));
#if WM_HAS_MMU
    if (engine->paging)
        engine->paging->release(mem, engine);
#endif
    wm_free(mem->data);
    wm_free(mem);
}

uint8_t* wm_memory_data(const WmMemory* mem, uint32_t* size)
{
    if (size)
        *size = (uint32_t)WM_MEMORY_SIZE(mem);
    return mem->data;
}

uint32_t wm_memory_resident(const WmMemory* mem)
{
    if (mem->data)
        return (uint32_t)WM_MEMORY_SIZE(mem);
#if WM_HAS_MMU
    /* Paged: only with paging added. */
    return wm_engine_of_store(mem->owned.store)->paging->resident(mem);
#else
    return 0;
#endif
}

uint32_t wm_memory_grow(WmMemory* mem, uint32_t delta)
{
    uint32_t old = mem->pages;
    uint32_t pages = old + delta;
    /* The size limit in this memory's pages: the 64 KiB limit, or that many bytes for 1-byte pages. */
    wm_size limit = mem->page_log2 ? WM_MAX_PAGES : (wm_size)WM_MAX_PAGES << 16;
    wm_size size = (wm_size)pages << mem->page_log2;
    if (delta > limit || pages > limit || pages < old || (mem->max_pages != WM_NONE && pages > mem->max_pages))
        return WM_NONE;
    if (delta == 0)
        return old;
    /* The store's host says how much its programs may have (decision 25). */
    if (!wm_store_may_grow(mem->owned.store, WM_EXTERN_MEMORY, (size_t)((wm_size)delta << mem->page_log2)))
        return WM_NONE;
    WM_MEMORY_CHANGES(mem);
#if WM_HAS_MMU
    const WmPaging* paging = wm_engine_of_store(mem->owned.store)->paging;
    if (paging)
        return paging->grow(mem, old, delta, pages, size);
#endif
    if (mem->data)
    {
        uint8_t* data = (uint8_t*)wm_realloc(mem->data, (size_t)size + 1u);
        if (data)
        {
            mem->data = data;
            memset(data + ((wm_size)old << mem->page_log2), 0, (size_t)((wm_size)delta << mem->page_log2));
            mem->pages = pages;
            return old;
        }
    }
    return WM_NONE;
}

/* ---- Reading and writing across frames ---- */

int wm_memory_pointer(WmMemory* memory, uint32_t address, uint32_t length, uint8_t** out)
{
    WM_MEMORY_CHANGES(memory);
    *out = NULL;
    if (!in_bounds(memory, address, length))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    if (memory->data)
    {
        *out = memory->data + address;
        return 0;
    }
#if WM_HAS_MMU
    return wm_engine_of_store(memory->owned.store)->paging->pointer(memory, address, length, out);
#else
    return 0;
#endif
}

int wm_memory_read(WmMemory* memory, uint32_t address, void* out, uint32_t length)
{
    uint8_t* to = (uint8_t*)out;
    if (!in_bounds(memory, address, length))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    /* Nothing to copy: no buffer is needed (memcpy wants one even for 0 bytes). */
    if (!length)
        return 0;
    if (memory->data)
    {
        memcpy(to, memory->data + address, length);
        return 0;
    }
#if WM_HAS_MMU
    return wm_engine_of_store(memory->owned.store)->paging->read(memory, address, to, length);
#else
    return 0;
#endif
}

int wm_memory_write(WmMemory* memory, uint32_t address, const void* data, uint32_t length)
{
    const uint8_t* from = (const uint8_t*)data;
    WM_MEMORY_CHANGES(memory);
    if (!in_bounds(memory, address, length))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    if (!length)
        return 0;
    if (memory->data)
    {
        memcpy(memory->data + address, from, length);
        return 0;
    }
#if WM_HAS_MMU
    return wm_engine_of_store(memory->owned.store)->paging->write(memory, address, from, length);
#else
    return 0;
#endif
}

int wm_memory_fill(WmMemory* memory, uint32_t address, uint8_t value, uint32_t length)
{
    WM_MEMORY_CHANGES(memory);
    if (!in_bounds(memory, address, length))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    if (memory->data)
    {
        memset(memory->data + address, value, length);
        return 0;
    }
#if WM_HAS_MMU
    return wm_engine_of_store(memory->owned.store)->paging->fill(memory, address, value, length);
#else
    return 0;
#endif
}

int wm_memory_copy(WmMemory* memory, uint32_t to, uint32_t from, uint32_t length)
{
    WM_MEMORY_CHANGES(memory);
    uint8_t chunk[64];
    if (!in_bounds(memory, to, length) || !in_bounds(memory, from, length))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    if (!WM_HAS_MMU || memory->data)
    {
        memmove(memory->data + to, memory->data + from, length);
        return 0;
    }
    /* In chunks, from the end when the destination is after the source, so overlaps copy right. */
    while (length)
    {
        uint32_t n = length < sizeof(chunk) ? length : (uint32_t)sizeof(chunk);
        uint32_t at = to <= from ? 0 : length - n;
        int result;
        if ((result = wm_memory_read(memory, from + at, chunk, n)) || (result = wm_memory_write(memory, to + at, chunk, n)))
            return result;
        if (to <= from)
            to += n, from += n;
        length -= n;
    }
    return 0;
}

int wm_memory_pin(WmMemory* memory, uint32_t address, uint32_t length, int delta)
{
#if WM_HAS_MMU
    if (!in_bounds(memory, address, length))
        return WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
    /* A block with a pager counts its pins too: it does not leave RAM while one is held. Marks are paging's. */
    return memory->pager && length ? wm_engine_of_store(memory->owned.store)->paging->pin(memory, address, length, delta) : 0;
#else
    (void)memory, (void)address, (void)length, (void)delta;
    return 0;
#endif
}
