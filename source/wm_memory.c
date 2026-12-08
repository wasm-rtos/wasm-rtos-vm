/*
 * Linear memory: made, grown, freed, read and written. A memory is one
 * block when the heap has room for it; when it has not, and paging is added
 * (wm_paging_add), it is paged, and these functions go on through
 * wm_paging_ops (wm_paging.c). The interpreter reaches a one-block memory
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
    if (wm_paging_ops ? !wm_paging_ops->make(mem, store, size)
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
    wm_store_unlink(&mem->owned, WM_LIST(memories));
#if WM_HAS_MMU
    if (wm_paging_ops)
        wm_paging_ops->release(mem);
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
    return wm_paging_ops->resident(mem);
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
    if (wm_paging_ops)
        return wm_paging_ops->grow(mem, old, delta, pages, size);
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

WmResult wm_memory_pointer(WmMemory* memory, uint32_t address, uint32_t length, uint8_t** out)
{
    WM_MEMORY_CHANGES(memory);
    *out = NULL;
    if (!in_bounds(memory, address, length))
        return E_OOB;
    if (memory->data)
    {
        *out = memory->data + address;
        return NULL;
    }
#if WM_HAS_MMU
    return wm_paging_ops->pointer(memory, address, length, out);
#else
    return NULL;
#endif
}

WmResult wm_memory_read(WmMemory* memory, uint32_t address, void* out, uint32_t length)
{
    uint8_t* to = (uint8_t*)out;
    if (!in_bounds(memory, address, length))
        return E_OOB;
    /* Nothing to copy: no buffer is needed (memcpy wants one even for 0 bytes). */
    if (!length)
        return NULL;
    if (memory->data)
    {
        memcpy(to, memory->data + address, length);
        return NULL;
    }
#if WM_HAS_MMU
    return wm_paging_ops->read(memory, address, to, length);
#else
    return NULL;
#endif
}

WmResult wm_memory_write(WmMemory* memory, uint32_t address, const void* data, uint32_t length)
{
    const uint8_t* from = (const uint8_t*)data;
    WM_MEMORY_CHANGES(memory);
    if (!in_bounds(memory, address, length))
        return E_OOB;
    if (!length)
        return NULL;
    if (memory->data)
    {
        memcpy(memory->data + address, from, length);
        return NULL;
    }
#if WM_HAS_MMU
    return wm_paging_ops->write(memory, address, from, length);
#else
    return NULL;
#endif
}

WmResult wm_memory_fill(WmMemory* memory, uint32_t address, uint8_t value, uint32_t length)
{
    WM_MEMORY_CHANGES(memory);
    if (!in_bounds(memory, address, length))
        return E_OOB;
    if (memory->data)
    {
        memset(memory->data + address, value, length);
        return NULL;
    }
#if WM_HAS_MMU
    return wm_paging_ops->fill(memory, address, value, length);
#else
    return NULL;
#endif
}

WmResult wm_memory_copy(WmMemory* memory, uint32_t to, uint32_t from, uint32_t length)
{
    WM_MEMORY_CHANGES(memory);
    uint8_t chunk[64];
    if (!in_bounds(memory, to, length) || !in_bounds(memory, from, length))
        return E_OOB;
    if (memory->data)
    {
        memmove(memory->data + to, memory->data + from, length);
        return NULL;
    }
    /* In chunks, from the end when the destination is after the source, so overlaps copy right. */
    while (length)
    {
        uint32_t n = length < sizeof(chunk) ? length : (uint32_t)sizeof(chunk);
        uint32_t at = to <= from ? 0 : length - n;
        WmResult result;
        if ((result = wm_memory_read(memory, from + at, chunk, n)) || (result = wm_memory_write(memory, to + at, chunk, n)))
            return result;
        if (to <= from)
            to += n, from += n;
        length -= n;
    }
    return NULL;
}

WmResult wm_memory_pin(WmMemory* memory, uint32_t address, uint32_t length, int delta)
{
#if WM_HAS_MMU
    if (!in_bounds(memory, address, length))
        return E_OOB;
    /* A block with a pager counts its pins too: it does not leave RAM while one is held. Marks are paging's. */
    return memory->marks && length ? wm_paging_ops->pin(memory, address, length, delta) : NULL;
#else
    (void)memory, (void)address, (void)length, (void)delta;
    return NULL;
#endif
}
