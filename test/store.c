/*
 * Stores (decision 25): a program and a library that imports its memory,
 * made in a store with a table, a global and a runtime of it, freed in
 * one call whatever the order they were made in; the heap is as before.
 * A store counts what is its own and not what is the engine's; a failed
 * instance stays in it; a module of the engine tells its owner when its
 * last instance goes, in any store; the host refuses a store's memory or
 * table growth as a full heap would, without dropping code; releasing a store keeps its memory, and
 * instances made again on it go on from what it holds; a store freed with
 * a linker's bytes still charged goes with the last of them.
 */
#include <stdio.h>
#include <stdlib.h>
#include "test.h"

/* The host's heap, counted: what the engine holds now. */
static size_t g_live;
static int g_allocate_from_callback;
static void* g_callback_allocation;

static void* counted(void* pointer, size_t size)
{
    size_t* header = pointer ? (size_t*)pointer - 2 : NULL;
    size_t* moved;
    if (g_allocate_from_callback)
    {
        g_allocate_from_callback = 0;
        g_callback_allocation = wm_allocate(NULL, 16);
    }
    if (header)
        g_live -= header[0];
    if (size == 0)
    {
        free(header);
        return NULL;
    }
    if (!(moved = (size_t*)realloc(header, size + 2 * sizeof(size_t))))
    {
        if (header)
            g_live += header[0];
        return NULL;
    }
    moved[0] = size;
    g_live += size;
    return moved + 2;
}


static int g_refuse_default;
static unsigned g_default_refusals;

static void* default_counted(void* pointer, size_t size)
{
    if (g_refuse_default && size)
    {
        ++g_default_refusals;
        return NULL;
    }
    return counted(pointer, size);
}

#if WM_STORE_BYTES
static void* other_resize(void* context, void* ptr, size_t size)
{
    unsigned* calls = context;
    ++*calls;
    return counted(ptr, size);
}

#if WM_HAS_MMU
/* The store can afford individual frames, but not a block for the whole memory. */
static void* frame_heap(void* context, void* ptr, size_t size)
{
    (void)context;
    return size <= 4u * WM_FRAME ? counted(ptr, size) : NULL;
}

static int deny_reservation(void* context, int32_t frames)
{
    unsigned* calls = context;
    ++*calls;
    return frames <= 0;
}

static void paging_owners(void)
{
    WmEngine paged = {0}, plain = {0};
    const WmContextAllocator allocator = {frame_heap, NULL};
    unsigned reservations = 0;
    const WmPager pager = {.part = &wm_pager, .context = &reservations, .reserve = deny_reservation};
    const WmPaging* default_paging = wm_engine.paging;
    const uint32_t size = 8u * WM_FRAME;
    check(!wm_allocator_bind(&paged, NULL, &allocator) && !wm_allocator_bind(&plain, NULL, &allocator),
          "the engines have a heap that can hold frames");
    check(!wm_part_attach_in(&paged, &wm_paging) && paged.paging && !plain.paging &&
          wm_engine.paging == default_paging, "the paging part selects only its engine's dispatch table");
    WmStore* paged_store = wm_store_new_in(&paged, NULL);
    WmStore* plain_store = wm_store_new_in(&plain, NULL);
    uint8_t* host_frame = wm_frame_get();
    check(host_frame && wm_set_pager_in(&wm_engine, &pager) == -WM_EBUSY,
          "the default pager cannot change while the host holds a frame");
    wm_frame_put(host_frame);
    wm_set_pager(&pager);
    WmMemory* memory = paged_store ? wm_memory_new(paged_store, size, size + WM_FRAME, 0) : NULL;
    WmMemory* bare = plain_store ? wm_memory_new(plain_store, size, size, 0) : NULL;
    check(paged_store && plain_store && memory && !wm_memory_data(memory, NULL) && !reservations,
          "the memory uses frames without reserving storage in the default engine's pager");
    check(plain_store && (WM_MEMORY_ALWAYS_PAGED ? bare != NULL : bare == NULL),
          "the other engine pages only when the build requires it");
    if (memory)
    {
        uint8_t value = 0;
        check(wm_memory_resident(memory) == size &&
              wm_memory_grow(memory, WM_FRAME) == size &&
              !wm_memory_fill(memory, WM_FRAME - 1u, 42, 2) &&
              !wm_memory_read(memory, WM_FRAME, &value, 1) && value == 42,
              "the memory's engine handles growth and access across frames");
    }
    wm_store_free(plain_store);
    wm_store_free(paged_store);
    wm_set_pager(NULL);
    wm_parts_detach_all_in(&paged);
}

/* One backing slot per engine is enough to exercise eviction and fault-in. */
typedef struct TestPager
{
    uint8_t saved[WM_FRAME];
    int32_t reserved;
} TestPager;

static int pager_reserve(void* context, int32_t frames)
{
    TestPager* pager = context;
    pager->reserved += frames;
    return 1;
}

static int pager_write(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame)
{
    TestPager* pager = context;
    (void)memory, (void)index;
    memcpy(pager->saved, frame, WM_FRAME);
    return 0;
}

static int pager_read(void* context, WmMemory* memory, uint32_t index, uint8_t* frame)
{
    TestPager* pager = context;
    (void)memory, (void)index;
    memcpy(frame, pager->saved, WM_FRAME);
    return 0;
}

static void pager_drop(void* context, WmMemory* memory, uint32_t index)
{
    (void)context, (void)memory, (void)index;
}

static void pager_owners(void)
{
    WmEngine first = {0}, second = {0};
    TestPager first_storage = {0}, second_storage = {0};
    uint8_t first_frames[2u * WM_FRAME], second_frames[2u * WM_FRAME];
    const WmFramePool first_pool = {&wm_frame_pool, first_frames, 2};
    const WmFramePool second_pool = {&wm_frame_pool, second_frames, 2};
    const WmPager first_port = {&wm_pager, &first_storage, pager_reserve, NULL, pager_write, pager_read, pager_drop,
                               NULL, NULL, NULL, NULL};
    WmPager second_port = first_port;
    second_port.context = &second_storage;
    check(!wm_part_attach_in(&first, &first_pool.part) && !wm_part_attach_in(&first, &first_port.part) &&
          !wm_part_attach_in(&second, &second_pool.part) && !wm_part_attach_in(&second, &second_port.part),
          "each engine attaches its own pager and pool");
    WmStore* first_store = wm_store_new_in(&first, NULL);
    WmStore* second_store = wm_store_new_in(&second, NULL);
    WmMemory* a = first_store ? wm_memory_new(first_store, WM_FRAME, WM_FRAME, 0) : NULL;
    WmMemory* b = second_store ? wm_memory_new(second_store, WM_FRAME, WM_FRAME, 0) : NULL;
    check(a && b && first_storage.reserved == 1 && second_storage.reserved == 1 &&
          wm_memory_next_in(&first, NULL) == a && wm_memory_next_in(&second, NULL) == b &&
          wm_memory_next(NULL) == NULL, "each pager reserves and lists only its engine's memory");
    if (a && b)
    {
        WmMemory* current;
        uint32_t index;
        uint8_t* x;
        uint8_t* y;
        uint8_t value = 0;
        check(!wm_memory_pointer(a, 0, 1, &x) && x == first_frames &&
              !wm_memory_pointer(b, 0, 1, &y) && y == second_frames,
              "each memory obtains its frame from its engine's pool");
        check(wm_pager_hand_in(&first, &current, &index) && current == a && index == 0 &&
              wm_pager_hand_in(&second, &current, &index) && current == b && index == 0,
              "the engines walk independent frame rings");
        check(!wm_memory_fill(a, 0, 19, 1) && !wm_memory_fill(b, 0, 73, 1) &&
              wm_memory_frame_look(a, 0) >= 0 && !wm_memory_frame_take(a, 0) &&
              wm_pager_resident_in(&first) == 0 && wm_pager_resident_in(&second) == 1 &&
              !wm_memory_read(a, 0, &value, 1) && value == 19,
              "eviction and fault-in use the owning pager, pool and resident count");
        check(wm_part_detach_in(&first, &first_port.part) == -WM_EBUSY &&
              wm_part_detach_in(&first, &first_pool.part) == -WM_EBUSY,
              "a pager and pool stay attached while a memory uses them");
        wm_store_free(first_store);
        first_store = NULL;
        check(!wm_pager_hand_in(&first, &current, &index) && first_storage.reserved == 0 &&
              !wm_part_detach_in(&first, &first_port.part) && !wm_part_detach_in(&first, &first_pool.part) &&
              wm_pager_resident_in(&second) == 1 && !wm_memory_read(b, 0, &value, 1) && value == 73,
              "releasing one engine's memory and parts leaves the other running");
        check(!wm_memory_block_in(b) && wm_memory_data(b, NULL) == second_frames &&
              !wm_pager_hand_in(&second, &current, &index) && !wm_memory_block_out(b) &&
              !wm_memory_read(b, 0, &value, 1) && value == 73,
              "the second engine moves memory between its pool block and backing store");
    }
    wm_store_free(first_store);
    wm_store_free(second_store);
    wm_parts_detach_all_in(&first);
    wm_parts_detach_all_in(&second);
}

#endif

#if WM_HAS_MMU && WM_MEMORY_ALWAYS_PAGED
static void address_space_owners(void)
{
    WmEngine other = {0};
    WmStore* store = wm_store_new_in(&other, NULL);
    WmMemory* first = wm_memory_new(NULL, 1, 1, 16);
    WmMemory* second = store ? wm_memory_new(store, 1, 1, 16) : NULL;
    if (first && second)
    {
        uint32_t tag = (uint32_t)first->space << 3;
        check(tag && second->space == first->space, "each engine can reuse the same address space number");
        check(!wm_engine.paging->fault(&wm_engine.tlb, first, 0, 0, 1, 1) &&
              !other.paging->fault(&other.tlb, second, 0, 0, 1, 1),
              "a page fault fills each engine's TLB");
        wm_memory_free(second);
        check(other.tlb.entries[0].tag == WM_TLB_EMPTY && other.tlb.entries[0].wtag == WM_TLB_EMPTY &&
              wm_engine.tlb.entries[0].tag == tag && wm_engine.tlb.entries[0].wtag == tag,
              "freeing a memory invalidates only its engine's entries");
        second = wm_memory_new(store, 1, 1, 16);
        check(second && ((uint32_t)second->space << 3) == tag, "the engine can reclaim the released address space");
    }
    else
        check(0, "both engines make paged memories");
    wm_memory_free(first);
    wm_store_free(store);
}
#endif

#if WM_PREDECODE
static int count_image(void* context, const void* data, uint32_t size)
{
    size_t* total = context;
    (void)data;
    *total += size;
    return 0;
}

static void module_owners(const uint8_t* bytes, uint32_t size)
{
    WmEngine other = {0};
    WmModule* module = NULL;
    WmModule* control = NULL;
    WmInstance* inst = NULL;
    unsigned calls = 0;
    const WmContextAllocator port = {other_resize, &calls};
    check(!wm_allocator_bind(&other, NULL, &port), "the alternate module engine selects its allocator");
    WmStore* store = wm_store_new_in(&other, NULL);
    if (!store || wm_module_load(&module, store, bytes, size))
    {
        check(0, "the alternate store loads a module");
        wm_store_free(store);
        return;
    }
    if (wm_fast_handlers())
    {
        check(!wm_module_load(&control, NULL, bytes, size), "the default engine loads a control module");
        if (control)
        {
            wm_module_predecode(control);
            check(!wm_code_load(control, &control->codes[0]) && control->codes[0].records,
                  "the default engine has live translated records");
        }
    }
    WmModule* default_modules = wm_engine.code_cache.modules;
    size_t default_bytes = wm_code_cache_bytes(), default_area = wm_code_area_bytes();
    check(wm_instance_new(&inst, NULL, module, NULL, NULL, NULL) != 0 && !inst,
          "a module can only be instantiated within its engine");
    check(!wm_instance_new(&inst, store, module, NULL, NULL, NULL) &&
          wm_module_predecoded(module) != 0 && !other.code_cache.modules &&
          wm_engine.code_cache.modules == default_modules,
          "an engine without the fast part ignores the default engine's fast loop");
    wm_instance_free(inst);
    wm_module_free(module);

    check(!wm_part_attach_in(&other, &wm_fast) && other.fast, "the fast part attaches to the selected engine");
    if (other.fast && wm_fast_handlers())
    {
        WmRuntime* rt = wm_runtime_new(NULL, 4096, 128);
        unsigned refused = g_default_refusals;
        g_refuse_default = 1;
        if (wm_module_load(&module, store, bytes, size))
            check(0, "the alternate engine reloads the module while the default allocator refuses memory");
        else
        {
            size_t peak = wm_store_peak_bytes(store);
            size_t image_bytes = 0;
            uint32_t stack_bytes, frames;
            WmCodeStack at = {0};
            wm_module_predecode(module);
            check(!wm_module_predecoded(module) && wm_store_peak_bytes(store) == peak,
                  "predecoding uses the alternate engine without charging its store");
            check(!wm_module_stack_need(module, "bump", 4, &stack_bytes, &frames) && stack_bytes && frames == 0 &&
                  !wm_code_stack(module, 0, (uint32_t)(module->codes[0].body - module->bytes), &at),
                  "stack analysis and revalidation use the module's engine");
            wm_free(at.types);
            wm_free(at.locals);
            check(!wm_code_image_write(module, count_image, &image_bytes) && image_bytes &&
                  wm_store_peak_bytes(store) == peak,
                  "writing a code image uses uncharged memory of the module's engine");
            check(!wm_instance_new(&inst, store, module, NULL, NULL, NULL) && !wm_module_predecoded(module) &&
                  other.code_cache.modules == module && wm_engine.code_cache.modules == default_modules,
                  "predecoding registers the module only in its engine's cache");
            check(!wm_code_load(module, &module->codes[0]) && other.code_cache.bytes && other.code_area.bytes &&
                  wm_code_cache_bytes() == default_bytes && wm_code_area_bytes() == default_area,
                  "translated records are charged only to the module's engine");
            WmFunc* bump = inst ? export_func(inst, "bump") : NULL;
            uint32_t result;
            check(rt && bump && wm_call(rt, bump, NULL, &result) == -WM_EUNSUPPORTED,
                  "the default runtime refuses a function owned by another engine");
            while (wm_code_drop_one_in(&other))
                ;
            check(!other.code_cache.bytes && !module->codes[0].records &&
                  wm_code_cache_bytes() == default_bytes && wm_code_area_bytes() == default_area &&
                  control && control->codes[0].records,
                  "eviction drops records only from the requested engine");
            check(!wm_code_load(module, &module->codes[0]) && other.code_cache.bytes,
                  "the alternate cache can translate the evicted function again");
        }
        check(g_default_refusals == refused, "the alternate code paths never ask the default allocator for memory");
        g_refuse_default = 0;
        wm_runtime_free(rt);
    }
    wm_store_free(store);
    check(!other.code_cache.modules && !other.code_cache.bytes && !other.code_area.bytes &&
          wm_engine.code_cache.modules == default_modules &&
          wm_code_cache_bytes() == default_bytes && wm_code_area_bytes() == default_area,
          "freeing the alternate store unregisters its modules and releases their code");
    wm_module_free(control);
    wm_parts_detach_all_in(&other);
}
#endif

/* ---- A module shared in another engine (decision 66) ---- */

static int g_shared_unused;

static void shared_unused(void* context, WmModule* module)
{
    ++*(int*)context;
    wm_module_free(module);
}

static int shared_hi(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] = 7;
    return 0;
}

static void shared_owners(const uint8_t* bytes, uint32_t size)
{
    static const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    static const WmHostImport hi[] = {{"hi", "i()", shared_hi}};
    static const WmHostImports table = {&wm_host_imports, "env", hi, 1, NULL};
    WmEngine other = {0};
    WmModule* shared = NULL;
    WmModule* bad = NULL;
    WmInstance *a = NULL, *b = NULL, *foreign = NULL;
    WmFunc *found = NULL, *again = NULL;
    unsigned calls = 0, refused = g_default_refusals;
    size_t live = g_live;
    uint32_t result_a = 0, result_b = 0;
    const WmContextAllocator port = {other_resize, &calls};
    check(!wm_allocator_bind(&other, NULL, &port) && !wm_part_attach_in(&other, &table.part),
          "the sharing engine selects its allocator and a table of imports");
    WmStore* first = wm_store_new_in(&other, NULL);
    WmStore* second = wm_store_new_in(&other, NULL);
    WmStore* plain = wm_store_new(NULL);
    check(first && second && plain && wm_store_engine(first) == &other && wm_store_engine(second) == &other &&
              wm_store_engine(plain) == &wm_engine && wm_store_engine(NULL) == &wm_engine,
          "wm_store_engine says each store's engine, the default one for NULL");

    (void)wm_fail(WM_EINVAL, WM_REASON_PART_STAYS);
    check(wm_module_load_in(&other, &bad, junk, sizeof(junk)) < 0 && !bad &&
              wm_last_reason_in(&other) == WM_REASON_MAGIC_HEADER && wm_last_reason() == WM_REASON_PART_STAYS,
          "a module refused in another engine keeps its reason there");

    g_refuse_default = 1;
    unsigned before = calls;
    int loaded = !wm_module_load_in(&other, &shared, bytes, size);
    check(loaded && shared && !shared->owned.store && wm_engine_of_module(shared) == &other && calls > before,
          "a module shared in another engine comes from that engine's allocator, in no store");
    if (!loaded)
        goto done;
    wm_module_on_unused(shared, shared_unused, &g_shared_unused);
    check(!wm_instance_new(&a, first, shared, NULL, NULL, NULL) &&
              !wm_instance_new(&b, second, shared, NULL, NULL, NULL) && wm_module_instance_count(shared) == 2,
          "two stores of its engine instantiate the one module");
    {
        WmRuntime* ra = wm_runtime_new(first, 4096, 64);
        WmRuntime* rb = wm_runtime_new(second, 4096, 64);
        WmFunc* fa = a ? export_func(a, "bump") : NULL;
        WmFunc* fb = b ? export_func(b, "bump") : NULL;
        check(ra && rb && fa && fb && !wm_call(ra, fa, NULL, &result_a) && !wm_call(ra, fa, NULL, &result_a) &&
                  !wm_call(rb, fb, NULL, &result_b) && result_a == 3 && result_b == 2,
              "each instance runs on its own memory");
    }
    check(g_default_refusals == refused, "nothing of the shared module asked the default allocator");
    g_refuse_default = 0;

    check(wm_instance_new(&foreign, plain, shared, NULL, NULL, NULL) != 0 && !foreign &&
              wm_last_reason() == WM_REASON_INCOMPATIBLE_IMPORT_TYPE,
          "a store of the default engine refuses the other engine's module");
    check(!wm_host_import_find(shared, "env", 3, "hi", 2, &found) && found &&
              !wm_host_function_shared_in(&other, "i()", shared_hi, &again) && again == found && !wm_engine.imports.shared,
          "its imports are found in its engine's tables and made there");

    wm_store_free(first);
    first = NULL;
    check(!g_shared_unused && wm_module_instance_count(shared) == 1, "the module stays while a store uses it");
    wm_store_free(second);
    second = NULL;
    check(g_shared_unused == 1, "its owner is told once the last store has gone");
done:
    g_refuse_default = 0;
    wm_store_free(first);
    wm_store_free(second);
    wm_store_free(plain);
    wm_parts_detach_all_in(&other);
    check(g_live == live, "everything of the other engine went back");
}

static void uncharged_owner(void)
{
    WmEngine other = {0};
    unsigned calls = 0;
    const WmContextAllocator port = {other_resize, &calls};
    size_t live = g_live;
    check(!wm_allocator_bind(&other, NULL, &port), "the engine selects an allocator for uncharged storage");
    uint8_t* block = wm_engine_calloc(&other, 8, 2);
    check(block && calls == 1 && !block[15], "the alternate engine allocates and clears uncharged storage");
    if (block)
        block[15] = 42;
    uint8_t* grown = block ? wm_allocate(block, 32) : NULL;
    check(grown && calls == 2 && grown[15] == 42, "generic resize uses the uncharged block's original owner");
    wm_free(grown ? grown : block);
    check(calls == 3 && g_live == live, "generic free returns the uncharged block to its owner");
}

static int allow_owned_growth(void* host, WmStore* store, uint8_t kind, size_t bytes)
{
    (void)store;
    return host && kind == WM_EXTERN_MEMORY && bytes <= *(const size_t*)host;
}

static void growth_owners(void)
{
    WmEngine other = {0};
    size_t limit = 7;
    const WmStoreLimit part = {&wm_store_limit, allow_owned_growth};
    WmStore* store = wm_store_new_in(&other, &limit);
    WmStore* first = wm_store_new(NULL);
    check(store && first && !wm_part_attach_in(&other, &part.part) &&
          wm_store_may_grow(store, WM_EXTERN_MEMORY, 7) &&
          !wm_store_may_grow(store, WM_EXTERN_MEMORY, 8) &&
          wm_store_may_grow(first, WM_EXTERN_MEMORY, 8),
          "a store limit only affects its engine");
    wm_parts_detach_all_in(&other);
    check(store && wm_store_may_grow(store, WM_EXTERN_MEMORY, 8),
          "detaching the limit removes its engine's growth policy");
    wm_store_free(store);
    wm_store_free(first);
}

static void runtime_owners(WmModule* program)
{
    WmEngine other = {0};
    unsigned calls = 0;
    const WmContextAllocator port = {other_resize, &calls};
    check(!wm_allocator_bind(&other, NULL, &port), "the second runtime's engine selects its allocator");
    WmStore* store = wm_store_new_in(&other, NULL);
    if (!store)
    {
        check(0, "the second runtime's store was made");
        return;
    }
    WmRuntime* first = wm_runtime_new(NULL, 4096, 128);
    WmRuntime* second = wm_runtime_new(store, 4096, 128);
    check(first && second && calls == 4, "the alternate allocator makes its store, runtime, stack and frames");
#if WM_TRACKS_CALLERS
    check(first && second && wm_engine.runtimes == first && other.runtimes == second && !second->next,
          "each engine tracks its own runtime");
#endif
#if WM_HAS_MMU
    check(first && second && first->tlb == &wm_engine.tlb && second->tlb == &other.tlb,
          "each runtime uses its engine's TLB");
#endif
#if WM_TRACKS_CALLERS
    if (first && second)
    {
        WmStore* first_store = wm_store_new(NULL);
        WmInstance* instance = NULL;
        WmFunc* bump = first_store && !wm_instance_new(&instance, first_store, program, first, NULL, NULL)
            ? export_func(instance, "bump") : NULL;
        uint32_t result;
        check(bump && wm_call(second, bump, NULL, &result) == -WM_EUNSUPPORTED,
              "the alternate runtime refuses a function from the default engine");
        wm_store_free(first_store);
    }
#else
    (void)program;
#endif
#if WM_STACK_START
    if (second)
    {
        size_t slots = (size_t)(second->stack_end - second->stack);
        if (slots < second->stack_limit && second->max_frames < second->frames_limit)
        {
            check(!wm_stack_room(second, slots + 1u, second->max_frames + 1u) && calls == 7,
                  "growing the stack and frames uses the alternate allocator");
        }
    }
#endif
    int made_second = second != NULL;
    unsigned before = calls;
    wm_store_free(store);
    check(made_second && calls == before + 4, "releasing the alternate store frees its runtime and its buffers");
#if WM_TRACKS_CALLERS
    check(!other.runtimes && wm_engine.runtimes == first, "releasing one engine's runtime leaves the other registered");
#endif
    wm_runtime_free(first);
}
#endif

/* The heap without the code cache, which keeps records of the engine's modules between calls. */
static size_t heap(void)
{
    wm_code_cache_trim(0);
    return g_live;
}

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = file ? (uint32_t)fread(bytes, 1, 4096, file) : 0;
    if (file)
        fclose(file);
    return bytes;
}

/* The program's memory, for the library. */
static int resolve(void* context, const char* module, uint32_t module_length, const char* name,
                        uint32_t name_length, uint8_t kind, WmExtern* out)
{
    (void)module, (void)module_length, (void)name, (void)name_length;
    out->kind = kind;
    out->as.memory = (WmMemory*)context;
    return 0;
}

static uint32_t call(WmRuntime* rt, WmInstance* inst, const char* name, uint32_t argument)
{
    uint32_t result = 0;
    return wm_call(rt, export_func(inst, name), &argument, &result) ? 0xFFFFFFFFu : result;
}

static WmMemory* memory_of(WmInstance* inst)
{
    WmExtern e;
    return wm_instance_export(inst, "memory", 6, &e) ? NULL : e.as.memory;
}

/* Whether this build counts a store's bytes (not where WM_STORE_BYTES is 0, as on AVR): byte checks only then. */
static int g_counts;
#define BYTES(test) (!g_counts || (test))

/* The host of test's stores: the capped one may hold g_cap bytes of memories and tables; what was asked, kept. */
static WmStore* g_capped;
static size_t g_cap;
static int g_asked;
static uint8_t g_kind;
static size_t g_bytes;
static void* g_host;

static int growing(void* host, WmStore* store, uint8_t kind, size_t bytes)
{
    ++g_asked;
    if (store != g_capped)
        return 1;
    g_host = host;
    g_kind = kind;
    g_bytes = bytes;
    return bytes <= g_cap;
}

/* A module's owner, told when its last instance goes: it frees it then. */
static int g_unused;

static void free_unused(void* context, WmModule* module)
{
    ++g_unused;
    *(WmModule**)context = NULL;
    wm_module_free(module);
}

int main(void)
{
    wm_fast_add();
    wm_paging_add();
    uint32_t prog_size, lib_size, trap_size;
    uint8_t* prog_bytes = load("test/store_prog.wasm", &prog_size);
    uint8_t* lib_bytes = load("test/store_lib.wasm", &lib_size);
    uint8_t* trap_bytes = load("test/store_trap.wasm", &trap_size);
    WmModule *prog = NULL, *lib = NULL, *trap = NULL, *own = NULL;
    WmInstance *p = NULL, *l = NULL, *t = NULL;
    WmStore *store, *other;
    WmRuntime* rt;
    size_t base, before;

    wm_set_allocator(default_counted);
    store = wm_store_new(NULL);
    {
        void* probe = wm_store_allocate(store, NULL, 8);
        g_counts = wm_store_bytes(store) == 8;
        wm_store_allocate(store, probe, 0);
    }
    wm_store_free(store);
    printf("%s\n", g_counts ? "a store's bytes are counted" : "a store's bytes are not counted in this build");
    check(prog_size && lib_size && trap_size && !wm_module_load(&prog, NULL, prog_bytes, prog_size) &&
              !wm_module_load(&lib, NULL, lib_bytes, lib_size) && !wm_module_load(&trap, NULL, trap_bytes, trap_size),
          "modules of the engine: a program, a library that imports its memory, one whose start traps");
    base = heap();

    /* An engine allocation from the host allocator must not inherit the module's store. */
    store = wm_store_new(NULL);
    g_allocate_from_callback = 1;
    check(!wm_module_load(&own, store, prog_bytes, prog_size) && g_callback_allocation &&
              BYTES(wm_store_bytes(store) > 0),
          "a loaded module is charged to its store");
    wm_module_free(own);
    own = NULL;
    check(wm_store_bytes(store) == 0, "an engine allocation during loading is not charged to the module's store");
    wm_store_free(store);
    wm_allocate(g_callback_allocation, 0);
    check(heap() == base, "the module and independent allocation are freed");

    /* Everything in one store, freed in one call: the heap as before, whatever the order. */
    store = wm_store_new(&base);
    rt = wm_runtime_new(store, 16 * 1024, 64);
    {
        /* The stack it has now: it starts small and grows as calls need (decision 27). */
        uint32_t stack_bytes = 0;
        (void)wm_runtime_stack(rt, &stack_bytes);
        check(store && wm_store_host(store) == &base && rt && BYTES(wm_store_bytes(store) > stack_bytes),
              "a store, its host, and a runtime in it: charged to it");
    }
    before = wm_store_bytes(store);
    check(!wm_instance_new(&p, store, prog, rt, NULL, NULL) && BYTES(wm_store_bytes(store) > before + 64 * 1024) &&
              wm_store_memory(store, 0) == memory_of(p) && wm_store_memory(store, 1) == NULL,
          "the program's instance in it, and its memory, the store's");
    check(!wm_instance_new(&l, store, lib, rt, resolve, memory_of(p)) && call(rt, p, "bump", 0) == 2 &&
              call(rt, l, "peek", 0) == 2,
          "the library on the program's memory, in the same store");
    check(wm_table_new(store, WM_FUNCREF, 4, 8) && wm_global_new(store, WM_I32, 1, 7) &&
              wm_memory_new(store, 1, 1, 16) && wm_store_memory(store, 1) != NULL,
          "a table, a global and a second memory made alone in it");
    check(wm_module_instance_count(prog) == 1 && wm_module_instance_count(lib) == 1,
          "each module counts its instance");
    wm_store_free(store);
    check(heap() == base && wm_module_instance_count(prog) == 0 && wm_module_instance_count(lib) == 0,
          "freed in one call: the program before the library that uses its memory, the heap as before");

    /* What is the engine's is charged to no store; a module for the store is. */
    before = heap();
    store = wm_store_new(NULL);
    {
        WmModule* engine = NULL;
        check(!wm_module_load(&engine, NULL, prog_bytes, prog_size) && BYTES(wm_store_bytes(store) == 0),
              "a module of the engine is charged to no store");
        wm_module_free(engine);
    }
    check(!wm_module_load(&own, store, prog_bytes, prog_size) && BYTES(wm_store_bytes(store) > 0),
          "a module loaded for the store is charged to it");
    rt = wm_runtime_new(store, 4096, 16);
    check(rt && !wm_instance_new(&p, store, own, rt, NULL, NULL) && call(rt, p, "bump", 0) == 2,
          "an instance of the store's own module");
    wm_instance_free(p);
    wm_module_free(own);
    wm_runtime_free(rt);
    check(BYTES(wm_store_bytes(store) > 0) && wm_store_memory(store, 0) != NULL,
          "freed alone, they go; the memory the instance made stays the store's");
    wm_memory_free(wm_store_memory(store, 0));
    check(BYTES(wm_store_bytes(store) == 0 && wm_store_peak_bytes(store) > 64 * 1024),
          "with the memory freed too, nothing is charged; the peak stays");
    wm_store_free(store);
    check(heap() == before, "the store goes, the heap as before");

    /* A start function that traps: the instance stays in the store, and goes with it. */
    store = wm_store_new(NULL);
    rt = wm_runtime_new(store, 4096, 16);
    check(wm_instance_new(&t, store, trap, rt, NULL, NULL) != 0 && t != 0 &&
              wm_module_instance_count(trap) == 1,
          "a start function that traps: the instance is left in the store");
    wm_store_free(store);
    check(heap() == base && wm_module_instance_count(trap) == 0, "and goes with it");

    /* A module of the engine tells its owner when its last instance goes, in any store. */
    store = wm_store_new(NULL);
    other = wm_store_new(NULL);
    {
        WmModule* shared = NULL;
        WmRuntime* r1 = wm_runtime_new(store, 4096, 16);
        WmRuntime* r2 = wm_runtime_new(other, 4096, 16);
        WmInstance *a = NULL, *b = NULL;
        check(!wm_module_load(&shared, NULL, prog_bytes, prog_size) && !wm_instance_new(&a, store, shared, r1, NULL, NULL) &&
                  !wm_instance_new(&b, other, shared, r2, NULL, NULL) && wm_module_instance_count(shared) == 2,
              "one module of the engine, an instance in each of two stores");
        wm_module_on_unused(shared, free_unused, &shared);
        wm_store_free(store);
        check(g_unused == 0 && shared != NULL && call(r2, b, "bump", 0) == 2,
              "the first store freed: the module stays, the other's instance runs");
        wm_store_release(other);
        check(g_unused == 1 && shared == NULL, "the other released: its owner is told once, and frees it");
        wm_store_free(other);
    }
    check(heap() == base, "the heap as before");

    /* The host decides how much a store's memories and tables may hold: asked before they are made or grow. */
    store = wm_store_new(&g_cap);
    other = wm_store_new(NULL);
    wm_set_store_growing(growing);
    {
        WmRuntime* r1 = wm_runtime_new(store, 4096, 16);
        WmRuntime* r2 = wm_runtime_new(other, 4096, 16);
        WmInstance *a = NULL, *b = NULL;
        size_t code;
        int refused;
        g_capped = store;
        check(!wm_instance_new(&b, other, prog, r2, NULL, NULL) && call(r2, b, "bump", 0) == 2 && g_asked > 0,
              "a program in the other store runs, its code made; its host was asked");
        code = wm_code_cache_bytes();
        g_cap = 32 * 1024;
        refused = wm_instance_new(&a, store, prog, r1, NULL, NULL);
        check(refused == -WM_ENOMEM && a == NULL && g_kind == WM_EXTERN_MEMORY &&
                  g_bytes == 64 * 1024 + 2 * sizeof(uintptr_t) && g_host == &g_cap && wm_code_cache_bytes() == code,
              "refused by the host: no instance, as when the heap is full; it was told the store's memory and table");
        g_cap = 64 * 1024 + 2 * sizeof(uintptr_t);
        check(!wm_instance_new(&a, store, prog, r1, NULL, NULL), "allowed exactly what it holds, it is made");
        check(call(r1, a, "grow", 1) == 0xFFFFFFFFu && g_bytes == 128 * 1024 + 2 * sizeof(uintptr_t) &&
                  call(r1, a, "grow", 0) == 1,
              "memory.grow the host refuses gives -1, the memory as it was");
        check(call(r1, a, "tgrow", 1) == 0xFFFFFFFFu && g_kind == WM_EXTERN_TABLE,
              "table.grow the host refuses gives -1");
        g_cap += sizeof(uintptr_t);
        check(call(r1, a, "tgrow", 1) == 2 && call(r1, a, "tgrow", 1) == 0xFFFFFFFFu,
              "one element more allowed: the table grows by it, and not again");
        check(call(r2, b, "bump", 0) == 3 && call(r2, b, "grow", 1) == 1, "the other store goes on and grows");
        wm_set_store_growing(NULL);
        g_capped = NULL;
        wm_store_free(store);
        wm_store_free(other);
    }
    check(heap() == base, "the heap as before");

    /* Released, a store keeps its memory: instances made again on it go on from what it holds. */
    store = wm_store_new(NULL);
    other = wm_store_new(NULL);
    {
        WmMemory* kept;
        WmMemory* foreign = wm_memory_new(other, 1, 4, 16);
        rt = wm_runtime_new(store, 4096, 16);
        check(!wm_instance_new(&p, store, prog, rt, NULL, NULL) && !wm_instance_new(&l, store, lib, rt, resolve, memory_of(p)) &&
                  call(rt, p, "bump", 0) == 2 && call(rt, p, "bump", 0) == 3,
              "a program and its library, the program's byte counted to 3");
        kept = wm_store_memory(store, 0);
        wm_store_release(store);
        check(kept && wm_store_memory(store, 0) == kept && wm_store_memory(store, 1) == NULL &&
                  wm_module_instance_count(prog) == 0 && wm_module_instance_count(lib) == 0,
              "released: instances and runtime gone, the memory stays the store's");
        rt = wm_runtime_new(store, 4096, 16);
        check(wm_instance_new_with_memory(&p, store, prog, foreign, NULL, NULL) != 0 && p == 0,
              "another store's memory is refused");
        check(!wm_instance_new_with_memory(&p, store, prog, kept, NULL, NULL) &&
                  !wm_instance_new_with_memory(&l, store, lib, kept, resolve, NULL) && memory_of(p) == kept &&
                  call(rt, l, "peek", 0) == 3 && call(rt, p, "bump", 0) == 4,
              "made again on it, program and library: no data written over it, the count goes on (4)");
        wm_store_free(store);
        wm_store_free(other);
    }
    check(heap() == base, "the heap as before");

    /* A linker's records charged to a store, still there when it is freed: the store goes with the last. */
    store = wm_store_new(NULL);
    {
        void* record = wm_store_allocate(store, NULL, 100);
        check(record && BYTES(wm_store_bytes(store) == 100) && (record = wm_store_allocate(store, record, 200)) != NULL &&
                  BYTES(wm_store_bytes(store) == 200),
              "a linker's record charged to the store, grown");
        wm_store_free(store);
        check(BYTES(heap() > base), "the store freed first: it waits for the record");
        wm_store_allocate(NULL, record, 0);
        check(heap() == base, "the record freed: the store goes with it");
    }

#if WM_STORE_BYTES
    shared_owners(prog_bytes, prog_size);
    uncharged_owner();
    growth_owners();
    runtime_owners(prog);
#if WM_PREDECODE
    module_owners(prog_bytes, prog_size);
#endif
#if WM_HAS_MMU
    paging_owners();
    pager_owners();
#endif
#if WM_HAS_MMU && WM_MEMORY_ALWAYS_PAGED
    address_space_owners();
#endif

    /* A generic resize/free still consults the original store after it has been released. */
    {
        WmEngine other_engine = {0};
        unsigned other_calls = 0;
        const WmContextAllocator port = {other_resize, &other_calls};
        check(wm_allocator_bind(&other_engine, NULL, &port) == 0, "an engine accepts an allocator with context");
        store = wm_store_new_in(&other_engine, NULL);
        void* record = store ? wm_store_allocate(store, NULL, 32) : NULL;
        check(record && other_calls == 2, "the store and its block use the selected engine");
        check(wm_allocator_bind(&other_engine, counted, NULL) == -WM_EUNSUPPORTED,
              "an engine refuses to replace its allocator");
        wm_store_free(store);
        void* grown = record ? wm_allocate(record, 64) : NULL;
        check(grown && other_calls == 3, "generic resize uses the original engine");
        wm_allocate(grown ? grown : record, 0);
        check(other_calls == 5 && heap() == base, "the final block and its store return to the selected engine");
    }
#endif

    wm_module_free(prog);
    wm_module_free(lib);
    wm_module_free(trap);
    free(prog_bytes);
    free(lib_bytes);
    free(trap_bytes);
    return summary();
}
