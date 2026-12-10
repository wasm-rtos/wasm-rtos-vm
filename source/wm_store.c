/* Stores (decision 25): the owner of what a process makes, and the engine's allocations charged to it. */
#include "wm_internal.h"

#include <stdlib.h>

WmStore* wm_store_new(void* host)
{
    /* The store itself is charged to none: it outlives what is charged to it. */
    WmStore* store = (WmStore*)wm_store_calloc(NULL, 1, sizeof(WmStore));
    if (store)
        store->host = host;
    return store;
}

void* wm_store_host(const WmStore* store) { return store->host; }

void wm_store_link(WmStore* store, size_t list, WmOwned* object)
{
    WmOwned** head;
    object->store = store;
    /* A module of the engine is in no store. */
    if (!store)
        return;
    head = (WmOwned**)((uint8_t*)store + list);
    object->next = *head;
    *head = object;
}

void wm_store_unlink(WmOwned* object, size_t list)
{
    WmOwned** at;
    if (!object->store)
        return;
    for (at = (WmOwned**)((uint8_t*)object->store + list); *at; at = &(*at)->next)
        if (*at == object)
        {
            *at = object->next;
            break;
        }
    object->store = NULL;
}

void wm_store_release(WmStore* store)
{
    if (!store)
        return;
    /*
     * Instances first: they use the store's tables, globals, memories and
     * modules. Each free takes the object off its list, and a module's owner
     * told of its last instance may free what is its own meanwhile.
     */
    /* Each object's WmOwned is its first member: the list holds the objects themselves. */
    while (store->instances)
        wm_instance_free((WmInstance*)store->instances);
    while (store->runtimes)
        wm_runtime_free((WmRuntime*)store->runtimes);
    while (store->tables)
        wm_table_free(&((WmStoreTable*)store->tables)->table);
    while (store->globals)
        wm_global_free(&((WmStoreGlobal*)store->globals)->global);
    while (store->modules)
        wm_module_free((WmModule*)store->modules);
}

void wm_store_free(WmStore* store)
{
    if (!store)
        return;
    wm_store_release(store);
    while (store->memories)
        wm_memory_free((WmMemory*)store->memories);
#if WM_STORE_BYTES
    /* Bytes still charged (a linker's records not freed yet): the store goes with the last of them. */
    if (store->bytes)
    {
        store->freed = 1;
        return;
    }
#endif
    wm_free(store);
}

WmMemory* wm_store_memory(const WmStore* store, uint32_t index)
{
    uint32_t count = 0;
    WmOwned* memory;
    for (memory = store->memories; memory; memory = memory->next)
        ++count;
    if (index >= count)
        return NULL;
    /* Newest first in the list: the oldest is the last. */
    memory = store->memories;
    for (uint32_t i = count - 1u; i > index; --i)
        memory = memory->next;
    return (WmMemory*)memory;
}

static WmStoreGrowing g_growing;
static int (*g_check)(WmStore* store, uint8_t kind, size_t more);
static int check_growth(WmStore* store, uint8_t kind, size_t more);

/* Only a build that calls this carries the walk below (as the kernel's drivers, decision 3 there). */
void wm_set_store_growing(WmStoreGrowing growing)
{
    g_growing = growing;
    g_check = growing ? check_growth : NULL;
}

int wm_store_may_grow(WmStore* store, uint8_t kind, size_t more)
{
    return !store || !g_check || g_check(store, kind, more);
}

/* What the store's memories and tables hold: walked, a handful of objects, so nothing is kept that could drift. */
static size_t growable(const WmStore* store)
{
    size_t bytes = 0;
    for (const WmOwned* o = store->memories; o; o = o->next)
        bytes += (size_t)WM_MEMORY_SIZE((const WmMemory*)o);
    for (const WmOwned* o = store->tables; o; o = o->next)
        bytes += (size_t)((const WmStoreTable*)o)->table.size * sizeof(uintptr_t);
    for (const WmOwned* o = store->instances; o; o = o->next)
    {
        const WmInstance* i = (const WmInstance*)o;
        for (uint32_t k = 0; i->own_tables && k < i->module->table_count - i->module->table_imports; ++k)
            bytes += (size_t)i->own_tables[k].size * sizeof(uintptr_t);
    }
    return bytes;
}

static int check_growth(WmStore* store, uint8_t kind, size_t more)
{
    size_t now = growable(store);
    return more <= (size_t)-1 - now && g_growing(store->host, store, kind, now + more);
}

#if WM_STORE_BYTES
size_t wm_store_bytes(const WmStore* store) { return store->bytes; }
size_t wm_store_peak_bytes(const WmStore* store) { return store->peak; }

void* wm_store_allocate(WmStore* store, void* ptr, size_t size)
{
    if (!size)
    {
        wm_free(ptr);
        return NULL;
    }
    return ptr ? wm_realloc(ptr, size) : wm_store_malloc(store, size);
}
#else
size_t wm_store_bytes(const WmStore* store)
{
    (void)store;
    return 0;
}
size_t wm_store_peak_bytes(const WmStore* store)
{
    (void)store;
    return 0;
}
void* wm_store_allocate(WmStore* store, void* ptr, size_t size)
{
    (void)store;
    return wm_allocate(ptr, size);
}
#endif

/*
 * Every allocation goes through one allocator: the host's when it lists one
 * (WmAllocatorPart), otherwise the C library's below. Only the C library's
 * notes that it gave memory: what tells a host's allocator it comes too late.
 */
static int g_allocated;

static void* c_library(void* ptr, size_t size)
{
    if (!size)
    {
        free(ptr);
        return NULL;
    }
    g_allocated = 1;
    return realloc(ptr, size);
}

static WmAllocator allocator = c_library;

void wm_set_allocator(WmAllocator a) { allocator = a ? a : c_library; }

int wm_allocator_fixed(void) { return g_allocated || allocator != c_library; }

#if WM_STORE_BYTES
/* Before every allocation: the store charged and the size, padded to keep the block aligned. */
typedef union WmAllocHeader
{
    struct
    {
        WmStore* store;
        size_t size;
    } info;
    long double align;
    void* pointer;
} WmAllocHeader;

WmStore* wm_charge;

static void charge(WmStore* store, size_t add, size_t take)
{
    if (!store)
        return;
    store->bytes = store->bytes + add - take;
    if (store->bytes > store->peak)
        store->peak = store->bytes;
}

void* wm_store_malloc(WmStore* store, size_t size)
{
    WmAllocHeader* h;
    if (size > (size_t)-1 - sizeof(WmAllocHeader))
        return NULL;
    if (!(h = (WmAllocHeader*)allocator(NULL, sizeof(WmAllocHeader) + size)))
        return NULL;
    h->info.store = store;
    h->info.size = size;
    charge(store, size, 0);
    return h + 1;
}

void* wm_store_calloc(WmStore* store, size_t count, size_t size)
{
    void* p;
    if (size && count > (size_t)-1 / size)
        return NULL;
    if ((p = wm_store_malloc(store, count * size)))
        memset(p, 0, count * size);
    return p;
}

void* wm_malloc(size_t size) { return wm_store_malloc(wm_charge, size); }

void* wm_calloc(size_t count, size_t size) { return wm_store_calloc(wm_charge, count, size); }

/* Grown or shrunk, an allocation stays charged to the store it was made for. */
void* wm_realloc(void* ptr, size_t size)
{
    WmAllocHeader* h;
    WmStore* store;
    size_t old;
    if (!ptr)
        return wm_malloc(size);
    h = (WmAllocHeader*)ptr - 1;
    store = h->info.store;
    old = h->info.size;
    if (size > (size_t)-1 - sizeof(WmAllocHeader))
        return NULL;
    if (!(h = (WmAllocHeader*)allocator(h, sizeof(WmAllocHeader) + size)))
        return NULL;
    h->info.size = size;
    charge(store, size, old);
    return h + 1;
}

void wm_free(void* ptr)
{
    WmAllocHeader* h;
    WmStore* store;
    if (!ptr)
        return;
    h = (WmAllocHeader*)ptr - 1;
    store = h->info.store;
    charge(store, 0, h->info.size);
    allocator(h, 0);
    /* A store freed with bytes still charged to it goes with the last of them. */
    if (store && store->freed && store->bytes == 0)
        wm_free(store);
}
#else
/* Size 0 is 1 here: an allocation of nothing still gives a block (as malloc may), never a free. */
void* wm_malloc(size_t size) { return allocator(NULL, size ? size : 1u); }

void* wm_calloc(size_t count, size_t size)
{
    void* p;
    if (size && count > (size_t)-1 / size)
        return NULL;
    if ((p = wm_malloc(count * size)))
        memset(p, 0, count * size);
    return p;
}

void* wm_realloc(void* ptr, size_t size) { return allocator(ptr, size ? size : 1u); }

void wm_free(void* ptr)
{
    if (ptr)
        allocator(ptr, 0);
}
#endif

void* wm_allocate(void* ptr, size_t size)
{
    if (size)
        return wm_realloc(ptr, size);
    wm_free(ptr);
    return NULL;
}
