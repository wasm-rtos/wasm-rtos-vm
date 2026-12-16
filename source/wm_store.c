/*
 * Stores (decision 25): the owner of what a process makes, and the engine's
 * allocations charged to it; engines made and freed (decision 67).
 */
#include "wm_internal.h"

#include <stdlib.h>

#if WM_STORE_BYTES
WmStore* wm_store_new_in(WmEngine* engine, void* host)
{
    /* The store itself has no charge: it outlives its last charged block. */
    WmStore* store = (WmStore*)wm_allocator_resize(&engine->allocator, NULL, sizeof(WmStore));
    if (store)
    {
        memset(store, 0, sizeof(*store));
        store->engine = engine;
        ++engine->stores;
#if WM_HAS_MMU && WM_MEMORY_ALWAYS_PAGED
        engine->paging = &wm_default_paging;
#endif
        store->host = host;
    }
    return store;
}
#endif

WmStore* wm_store_new(void* host)
{
#if WM_STORE_BYTES
    return wm_store_new_in(&wm_engine, host);
#else
    WmStore* store = (WmStore*)wm_calloc(1, sizeof(WmStore));
    if (store)
        store->host = host;
    return store;
#endif
}

#if !WM_STORE_BYTES
/* One engine in this build: a store of another is refused. */
WmStore* wm_store_new_in(WmEngine* engine, void* host)
{
    if (engine != &wm_engine)
    {
        (void)wm_fail_in(engine, WM_EUNSUPPORTED, WM_REASON_ENGINE_NEEDS_STORE_BYTES);
        return NULL;
    }
    return wm_store_new(host);
}
#endif

void* wm_store_host(const WmStore* store) { return store->host; }

/* ---- Engines (decision 67) ---- */

WmEngine* wm_engine_new(void)
{
#if WM_STORE_BYTES
    /* The engine is the host's object, in the default engine's memory; what it allocates is its own. */
    WmEngine* engine = (WmEngine*)wm_calloc(1, sizeof(WmEngine));
    if (!engine)
        (void)wm_fail_with(WM_REASON_OUT_OF_MEMORY);
    return engine;
#else
    (void)wm_fail_with(WM_REASON_ENGINE_NEEDS_STORE_BYTES);
    return NULL;
#endif
}

/*
 * Refused while a store or a module of the engine lives: what a host made
 * in it, and what a linker keeps of it, goes first (a call in progress, a
 * memory, an instance each have a store). Then what the engine made for
 * itself (WASI's and shared host functions), then its parts, the
 * allocators last, then the engine.
 */
int wm_engine_free(WmEngine* engine)
{
    if (!engine || engine == &wm_engine)
        return wm_fail_with(WM_REASON_DEFAULT_ENGINE_STAYS);
#if WM_STORE_BYTES
    if (engine->stores || engine->modules)
        return wm_fail_with_in(engine, WM_REASON_ENGINE_IN_USE);
    if (!engine->parts.shutdown)
    {
        engine->parts.shutdown = 1;
        if (engine->free_wasi)
            engine->free_wasi(engine);
        wm_host_imports_free_shared(engine);
    }
    int result = wm_parts_shutdown(engine);
    if (result)
        return result;
    wm_free(engine);
#endif
    return 0;
}

WmEngine* wm_store_engine(const WmStore* store) { return wm_engine_of_store(store); }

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
    --store->engine->stores;
    wm_allocator_resize(&store->engine->allocator, store, 0);
#else
    wm_free(store);
#endif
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

static int check_growth(WmStore* store, uint8_t kind, size_t more);
#if !WM_STORE_BYTES
/* This build only uses the default engine. Omit the callback if no limit is linked. */
static WmStoreGrowing default_store_growing;
#endif

static inline WmStoreGrowing* growth_callback(WmEngine* engine)
{
#if WM_STORE_BYTES
    return &engine->store_growing;
#else
    (void)engine;
    return &default_store_growing;
#endif
}

/* Only a build that calls this carries the walk below (as the kernel's drivers, decision 3 there). */
void wm_set_store_growing_in(WmEngine* engine, WmStoreGrowing growing)
{
    *growth_callback(engine) = growing;
    engine->check_growth = growing ? check_growth : NULL;
}

void wm_clear_store_growing_in(WmEngine* engine, WmStoreGrowing growing)
{
    if (*growth_callback(engine) == growing)
        wm_set_store_growing_in(engine, NULL);
}

void wm_set_store_growing(WmStoreGrowing growing) { wm_set_store_growing_in(&wm_engine, growing); }

int wm_store_may_grow(WmStore* store, uint8_t kind, size_t more)
{
    int (*check)(WmStore*, uint8_t, size_t) = wm_engine_of_store(store)->check_growth;
    return !store || !check || check(store, kind, more);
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
    return more <= (size_t)-1 - now && (*growth_callback(wm_engine_of_store(store)))(store->host, store, kind, now + more);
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
    return wm_store_realloc(store, ptr, size);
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

int wm_allocator_check_bind(WmEngine* engine)
{
    WmAllocatorState* allocator = &engine->allocator;
    if (allocator->flags || allocator->resize)
    {
        engine->last_reason = WM_REASON_ALLOCATOR_COMES_FIRST;
        return -WM_EUNSUPPORTED;
    }
    return 0;
}

int wm_allocator_bind(WmEngine* engine, WmAllocator resize, const WmContextAllocator* port)
{
    int result = wm_allocator_check_bind(engine);
    if (result)
        return result;
    WmAllocatorState* allocator = &engine->allocator;
    if (port)
    {
        allocator->port = port;
        allocator->flags = WM_ALLOCATOR_HAS_CONTEXT;
    }
    else
        allocator->resize = resize;
    return 0;
}

/* A host allocator must be selected before the first request to the C heap. */
WM_NOINLINE void* wm_allocator_resize(WmAllocatorState* allocator, void* ptr, size_t size)
{
    if (allocator->flags & WM_ALLOCATOR_HAS_CONTEXT)
        return allocator->port->resize(allocator->port->context, ptr, size);
    if (allocator->resize)
        return allocator->resize(ptr, size);
    if (!size)
    {
        free(ptr);
        return NULL;
    }
    allocator->flags = WM_ALLOCATOR_USED_C_HEAP;
    return realloc(ptr, size);
}

void wm_set_allocator(WmAllocator a)
{
    wm_engine.allocator.flags &= WM_ALLOCATOR_USED_C_HEAP;
    wm_engine.allocator.resize = a;
}

#if WM_STORE_BYTES
/*
 * Before every allocation: its owner and size, padded to keep it aligned.
 * SIZE_MAX cannot fit alongside the header, so it marks an uncharged block.
 */
typedef union WmAllocHeader
{
    struct
    {
        union
        {
            WmStore* store;
            WmEngine* engine;
        } owner;
        size_t size;
    } info;
    long double align;
    void* pointer;
} WmAllocHeader;

static void charge(WmStore* store, size_t add, size_t take)
{
    if (!store)
        return;
    store->bytes = store->bytes + add - take;
    if (store->bytes > store->peak)
        store->peak = store->bytes;
}

static void* allocate(WmEngine* engine, WmStore* store, size_t size)
{
    WmAllocHeader* h;
    if (size > SIZE_MAX - sizeof(WmAllocHeader))
        return NULL;
    if (!(h = (WmAllocHeader*)wm_allocator_resize(&engine->allocator, NULL, sizeof(WmAllocHeader) + size)))
        return NULL;
    if (store)
    {
        h->info.owner.store = store;
        h->info.size = size;
        charge(store, size, 0);
    }
    else
    {
        h->info.owner.engine = engine;
        h->info.size = SIZE_MAX;
    }
    return h + 1;
}

void* wm_store_malloc(WmStore* store, size_t size)
{
    return allocate(wm_engine_of_store(store), store, size);
}

void* wm_engine_malloc(WmEngine* engine, size_t size) { return allocate(engine, NULL, size); }
void* wm_malloc(size_t size) { return wm_engine_malloc(&wm_engine, size); }

static void* allocate_zeroed(WmEngine* engine, WmStore* store, size_t count, size_t size)
{
    void* p;
    if (size && count > SIZE_MAX / size)
        return NULL;
    if ((p = allocate(engine, store, count * size)))
        memset(p, 0, count * size);
    return p;
}

void* wm_store_calloc(WmStore* store, size_t count, size_t size)
{
    return allocate_zeroed(wm_engine_of_store(store), store, count, size);
}

void* wm_engine_calloc(WmEngine* engine, size_t count, size_t size)
{
    return allocate_zeroed(engine, NULL, count, size);
}

void* wm_calloc(size_t count, size_t size) { return wm_engine_calloc(&wm_engine, count, size); }

/* An existing pointer keeps its owner and charge, regardless of the caller. */
static void* resize_block(void* ptr, size_t size)
{
    WmAllocHeader* h = (WmAllocHeader*)ptr - 1;
    size_t old = h->info.size;
    WmStore* store = old == SIZE_MAX ? NULL : h->info.owner.store;
    WmEngine* engine = store ? store->engine : h->info.owner.engine;
    if (size > SIZE_MAX - sizeof(WmAllocHeader))
        return NULL;
    if (!(h = (WmAllocHeader*)wm_allocator_resize(&engine->allocator, h, sizeof(WmAllocHeader) + size)))
        return NULL;
    if (store)
    {
        h->info.size = size;
        charge(store, size, old);
    }
    return h + 1;
}

void* wm_store_realloc(WmStore* store, void* ptr, size_t size)
{
    return ptr ? resize_block(ptr, size) : wm_store_malloc(store, size);
}

void* wm_engine_realloc(WmEngine* engine, void* ptr, size_t size)
{
    return ptr ? resize_block(ptr, size) : wm_engine_malloc(engine, size);
}

void* wm_realloc(void* ptr, size_t size) { return wm_engine_realloc(&wm_engine, ptr, size); }

void wm_free(void* ptr)
{
    if (!ptr)
        return;
    WmAllocHeader* h = (WmAllocHeader*)ptr - 1;
    WmStore* store = h->info.size == SIZE_MAX ? NULL : h->info.owner.store;
    WmEngine* engine = store ? store->engine : h->info.owner.engine;
    charge(store, 0, h->info.size);
    wm_allocator_resize(&engine->allocator, h, 0);
    /* A store freed with bytes still charged to it goes with the last of them. */
    if (store && store->freed && store->bytes == 0)
    {
        --engine->stores;
        wm_allocator_resize(&engine->allocator, store, 0);
    }
}
#else
/* Size 0 is 1 here: an allocation of nothing still gives a block (as malloc may), never a free. */
void* wm_malloc(size_t size) { return wm_allocator_resize(&wm_engine.allocator, NULL, size ? size : 1u); }

void* wm_calloc(size_t count, size_t size)
{
    void* p;
    if (size && count > (size_t)-1 / size)
        return NULL;
    if ((p = wm_malloc(count * size)))
        memset(p, 0, count * size);
    return p;
}

void* wm_realloc(void* ptr, size_t size) { return wm_allocator_resize(&wm_engine.allocator, ptr, size ? size : 1u); }

void wm_free(void* ptr)
{
    if (ptr)
        wm_allocator_resize(&wm_engine.allocator, ptr, 0);
}
#endif

void* wm_allocate(void* ptr, size_t size)
{
    if (size)
        return wm_realloc(ptr, size);
    wm_free(ptr);
    return NULL;
}
