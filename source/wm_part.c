/*
 * Parts (decision 35): what is attached, kinds marked first before the
 * others whatever the order of a list (decision 38), lists of parts as one part, and the engine's own parts (the fast loop, paging,
 * allocators, the profile, the pager, code images, the store's limit).
 * Each kind attaches its parts itself: nothing here knows any kind but the
 * list.
 */
#include "wm_internal.h"

/* What one call attached, the last first: a list, or one part (then parts points at one). Nothing is copied. */
typedef struct WmAttached
{
    const WmPart* const* parts;
    uint32_t count;
    struct WmAttached* next;
    const WmPart* one;
} WmAttached;

/*
 * A call attaches in two passes, the kinds marked first, then the others,
 * each in the order listed; a list inside is walked in each pass, so
 * nothing depends on where a part is listed.
 */
static void detach_pass(WmEngine* engine, const WmPart* const* parts, uint32_t count, uint8_t first)
{
    while (count-- > 0u)
    {
        const WmPartKind* kind = *parts[count];
        if (kind == &wm_part_list)
            detach_pass(engine, ((const WmPartList*)parts[count])->parts, ((const WmPartList*)parts[count])->count, first);
        else if (kind->first == first && kind->detach)
            (void)kind->detach(engine, parts[count]);
    }
}

/* Detach in the opposite order: the others, then the first. */
static void detach_range(WmEngine* engine, const WmPart* const* parts, uint32_t count)
{
    detach_pass(engine, parts, count, 0);
    detach_pass(engine, parts, count, 1);
}

static void detach_to(WmEngine* engine, WmAttached* before)
{
    while (engine->parts.attached != before && engine->parts.attached)
    {
        WmAttached* node = engine->parts.attached;
        engine->parts.attached = node->next;
        detach_range(engine, node->parts, node->count);
        wm_allocator_resize(&engine->allocator, node, 0);
    }
}

#if WM_STORE_BYTES
/* A retry walks the same list, skipping callbacks already completed in this record. */
static int shutdown_pass(WmEngine* engine, const WmPart* const* parts, uint32_t count, uint8_t first, size_t* skip)
{
    while (count-- > 0u)
    {
        const WmPart* part = parts[count];
        const WmPartKind* kind = *part;
        int result;
        if (kind == &wm_part_list)
        {
            const WmPartList* list = (const WmPartList*)part;
            if ((result = shutdown_pass(engine, list->parts, list->count, first, skip)))
                return result;
        }
        else if (kind->first == first && kind->detach)
        {
            if (*skip)
                --*skip;
            else
            {
                if ((result = kind->detach(engine, part)))
                    return result;
                ++engine->parts.shutdown;
            }
        }
    }
    return 0;
}

int wm_parts_shutdown(WmEngine* engine)
{
    while (engine->parts.attached)
    {
        WmAttached* node = engine->parts.attached;
        size_t skip = engine->parts.shutdown - 1u;
        int result;
        if ((result = shutdown_pass(engine, node->parts, node->count, 0, &skip)) ||
            (result = shutdown_pass(engine, node->parts, node->count, 1, &skip)))
            return result;
        engine->parts.attached = node->next;
        engine->parts.shutdown = 1;
        wm_allocator_resize(&engine->allocator, node, 0);
    }
    return 0;
}
#endif

/* One pass; on an error detach what this pass attached, and remember which part failed. */
static int attach_pass(WmEngine* engine, const WmPart* const* parts, uint32_t count, uint8_t first)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        const WmPartKind* kind = *parts[i];
        int result;
        if (kind == &wm_part_list)
            result = attach_pass(engine, ((const WmPartList*)parts[i])->parts, ((const WmPartList*)parts[i])->count, first);
        else if (kind->first != first)
            continue;
        else
        {
            /* What the host has once is the default engine's alone (decision 67). */
            result = WM_STORE_BYTES && kind->default_engine && engine != &wm_engine
                         ? WM_FAIL_IN(engine, PART_DEFAULT_ENGINE_ONLY)
                         : kind->attach(engine, parts[i]);
            if (result && !engine->parts.failed)
                engine->parts.failed = parts[i];
        }
        if (result)
        {
            const WmPart* failed = engine->parts.failed;
            uint32_t reason = engine->last_reason;
            detach_pass(engine, parts, i, first);
            engine->parts.failed = failed;
            engine->last_reason = reason;
            return result;
        }
    }
    return 0;
}

static int attach_range(WmEngine* engine, const WmPart* const* parts, uint32_t count)
{
    int result;
    if ((result = attach_pass(engine, parts, count, 1)))
        return result;
    if ((result = attach_pass(engine, parts, count, 0)))
        detach_pass(engine, parts, count, 1);
    return result;
}

/* Cold, one copy for wm_parts_attach and wm_part_attach. */
WM_COLD static int attach(WmEngine* engine, const WmPart* const* parts, uint32_t count, const WmPart* one)
{
    WmAttached* before = engine->parts.attached;
    WmAttached* node = NULL;
    int result;
    engine->parts.failed = NULL;
    if (!parts && count)
    {
        engine->last_reason = WM_REASON_NO_PARTS;
        return -WM_EINVAL;
    }
    result = attach_pass(engine, parts, count, 1);
    if (!result)
    {
        /* Reserve the record before ordinary callbacks can install permanent parts. */
        node = wm_allocator_resize(&engine->allocator, NULL, sizeof(*node));
        if (!node)
        {
            result = -WM_ENOMEM;
            engine->last_reason = WM_REASON_OUT_OF_MEMORY;
        }
        else
            result = attach_pass(engine, parts, count, 0);
        if (result)
        {
            const WmPart* failed = engine->parts.failed;
            uint32_t reason = engine->last_reason;
            if (node)
                wm_allocator_resize(&engine->allocator, node, 0);
            detach_pass(engine, parts, count, 1);
            engine->parts.failed = failed;
            engine->last_reason = reason;
        }
    }
    if (result)
    {
        /* A callback may have attached other parts through the public entry points. */
        const WmPart* failed = engine->parts.failed;
        uint32_t reason = engine->last_reason;
        detach_to(engine, before);
        engine->parts.failed = failed;
        engine->last_reason = reason;
        return result;
    }
    node->one = one;
    node->parts = one ? &node->one : parts;
    node->count = count;
    node->next = engine->parts.attached;
    engine->parts.attached = node;
    return 0;
}

int wm_parts_attach_in(WmEngine* engine, const WmPart* const* parts, uint32_t count)
{
    return attach(engine, parts, count, NULL);
}

int wm_part_attach_in(WmEngine* engine, const WmPart* part) { return attach(engine, &part, 1, part); }

/* The part whose attach failed last, for a host's message: its kind's name. */
const WmPart* wm_part_failed_in(const WmEngine* engine) { return engine->parts.failed; }

const WmPart* wm_part_failed(void) { return wm_part_failed_in(&wm_engine); }

int wm_part_detach_in(WmEngine* engine, const WmPart* part)
{
    int result;
    /* A list's record has no part alone: NULL names none. */
    for (WmAttached** at = &engine->parts.attached; part && *at; at = &(*at)->next)
        if ((*at)->one == part)
        {
            WmAttached* node = *at;
            if (!(*part)->detach)
            {
                engine->last_reason = WM_REASON_PART_STAYS;
                return -WM_EUNSUPPORTED;
            }
            if ((result = (*part)->detach(engine, part)))
                return result;
            *at = node->next;
            wm_allocator_resize(&engine->allocator, node, 0);
            return 0;
        }
    engine->last_reason = WM_REASON_PART_NOT_ALONE;
    return -WM_EINVAL;
}

void wm_parts_detach_all_in(WmEngine* engine) { detach_to(engine, NULL); }

int wm_parts_attach(const WmPart* const* parts, uint32_t count)
{
    return wm_parts_attach_in(&wm_engine, parts, count);
}

int wm_part_attach(const WmPart* part) { return wm_part_attach_in(&wm_engine, part); }

int wm_part_detach(const WmPart* part) { return wm_part_detach_in(&wm_engine, part); }

void wm_parts_detach_all(void) { wm_parts_detach_all_in(&wm_engine); }

/* ---- A list of parts as one part ------------------------------------------------------------------------------- */

static int list_attach(WmEngine* engine, const WmPart* part)
{
    const WmPartList* list = (const WmPartList*)part;
    return attach_range(engine, list->parts, list->count);
}

static int list_detach(WmEngine* engine, const WmPart* part)
{
    const WmPartList* list = (const WmPartList*)part;
    detach_range(engine, list->parts, list->count);
    return 0;
}

const WmPartKind wm_part_list = {.name = "part list", .attach = list_attach, .detach = list_detach};

/* ---- The engine's own parts ---------------------------------------------------------------------------------- */

static int fast_attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    return wm_fast_add_in(engine);
}

static int paging_attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    return wm_paging_add_in(engine);
}

static const WmPartKind fast_kind = {.name = "fast loop", .attach = fast_attach};
static const WmPartKind paging_kind = {.name = "paging", .attach = paging_attach};
const WmPart wm_fast = &fast_kind;
const WmPart wm_paging = &paging_kind;

/* Before the first allocation, and once: a block is freed by the allocator that made it. */
static int allocator_attach(WmEngine* engine, const WmPart* part)
{
    return wm_allocator_bind(engine, ((const WmAllocatorPart*)part)->allocator, NULL);
}

static int code_allocator_attach(WmEngine* engine, const WmPart* part)
{
#if WM_PREDECODE
    WmAllocator allocator = ((const WmAllocatorPart*)part)->allocator;
    /* Live chunks must be resized and freed by the allocator that made them. */
    if (allocator != engine->code_cache.allocator && engine->code_area.bytes)
    {
        engine->last_reason = WM_REASON_ALLOCATOR_COMES_FIRST;
        return -WM_EUNSUPPORTED;
    }
    engine->code_cache.allocator = allocator;
#else
    (void)engine;
    (void)part;
#endif
    return 0;
}

const WmPartKind wm_allocator = {.name = "allocator", .attach = allocator_attach, .first = 1};
const WmPartKind wm_code_allocator = {.name = "code allocator", .attach = code_allocator_attach, .first = 1};

static int profile_attach(WmEngine* engine, const WmPart* part)
{
    wm_set_profile(engine, (const WmProfile*)part);
    return 0;
}

static int profile_detach(WmEngine* engine, const WmPart* part)
{
    if (engine->profile.port == (const WmProfile*)part)
        wm_set_profile(engine, NULL);
    return 0;
}

const WmPartKind wm_profile = {.name = "profile", .attach = profile_attach, .detach = profile_detach};

static int pager_attach(WmEngine* engine, const WmPart* part)
{
    return wm_set_pager_in(engine, (const WmPager*)part);
}

static int pager_detach(WmEngine* engine, const WmPart* part)
{
#if WM_HAS_MMU
    if (engine->pager.port == (const WmPager*)part)
        return wm_set_pager_in(engine, NULL);
#else
    (void)engine, (void)part;
#endif
    return 0;
}

const WmPartKind wm_pager = {.name = "pager", .attach = pager_attach, .detach = pager_detach};

static int frame_pool_attach(WmEngine* engine, const WmPart* part)
{
    const WmFramePool* pool = (const WmFramePool*)part;
    return wm_set_frame_pool_in(engine, pool->memory, pool->frames);
}

static int frame_pool_detach(WmEngine* engine, const WmPart* part)
{
#if WM_HAS_MMU
    const WmFramePool* pool = (const WmFramePool*)part;
    if (engine->page_pool.frames == pool->memory && engine->page_pool.count == pool->frames)
        return wm_set_frame_pool_in(engine, NULL, 0);
#else
    (void)engine, (void)part;
#endif
    return 0;
}

const WmPartKind wm_frame_pool = {.name = "frame pool", .attach = frame_pool_attach, .detach = frame_pool_detach};

static int code_images_attach(WmEngine* engine, const WmPart* part)
{
    const WmObject* images = (const WmObject*)part;
    if (!images->calls[WM_CODE_LOADED] || !images->calls[WM_CODE_FREED])
        return WM_FAIL_IN(engine, OBJECT_METHOD_MISSING);
    engine->code_images = images;
    return 0;
}

static int code_images_detach(WmEngine* engine, const WmPart* part)
{
    if (engine->code_images == (const WmObject*)part)
        engine->code_images = NULL;
    return 0;
}

static const WmMethod code_images_methods[] = {{"loaded", "v(hb)"}, {"freed", "v(H)"}};
const WmPartKind wm_code_images = {.name = "code images", .attach = code_images_attach, .detach = code_images_detach,
                                   .methods = code_images_methods, .method_count = WM_COUNT(code_images_methods)};

static int store_limit_attach(WmEngine* engine, const WmPart* part)
{
    if (!WM_STORE_BYTES && engine != &wm_engine)
        return -WM_EUNSUPPORTED;
    wm_set_store_growing_in(engine, ((const WmStoreLimit*)part)->growing);
    return 0;
}

static int store_limit_detach(WmEngine* engine, const WmPart* part)
{
    wm_clear_store_growing_in(engine, ((const WmStoreLimit*)part)->growing);
    return 0;
}

const WmPartKind wm_store_limit = {.name = "store limit", .attach = store_limit_attach, .detach = store_limit_detach};
