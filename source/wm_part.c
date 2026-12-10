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

static WmAttached* g_attached;
static const WmPart* g_failed;

/*
 * A call attaches in two passes, the kinds marked first, then the others,
 * each in the order listed; a list inside is walked in each pass, so
 * nothing depends on where a part is listed.
 */
static void detach_pass(const WmPart* const* parts, uint32_t count, uint8_t first)
{
    while (count-- > 0u)
    {
        const WmPartKind* kind = *parts[count];
        if (kind == &wm_part_list)
            detach_pass(((const WmPartList*)parts[count])->parts, ((const WmPartList*)parts[count])->count, first);
        else if (kind->first == first && kind->detach)
            (void)kind->detach(parts[count]);
    }
}

/* Detach in the opposite order: the others, then the first. */
static void detach_range(const WmPart* const* parts, uint32_t count)
{
    detach_pass(parts, count, 0);
    detach_pass(parts, count, 1);
}

/* One pass; on an error detach what this pass attached, and remember which part failed. */
static int attach_pass(const WmPart* const* parts, uint32_t count, uint8_t first)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        const WmPartKind* kind = *parts[i];
        int result;
        if (kind == &wm_part_list)
            result = attach_pass(((const WmPartList*)parts[i])->parts, ((const WmPartList*)parts[i])->count, first);
        else if (kind->first != first)
            continue;
        else if ((result = kind->attach(parts[i])) != 0 && !g_failed)
            g_failed = parts[i];
        if (result)
        {
            detach_pass(parts, i, first);
            return result;
        }
    }
    return 0;
}

static int attach_range(const WmPart* const* parts, uint32_t count)
{
    int result;
    if ((result = attach_pass(parts, count, 1)))
        return result;
    if ((result = attach_pass(parts, count, 0)))
        detach_pass(parts, count, 1);
    return result;
}

/* Cold, one copy for wm_parts_attach and wm_part_attach (inlined in both, it doubled). */
WM_COLD static int attach(const WmPart* const* parts, uint32_t count, const WmPart* one)
{
    WmAttached* node;
    int result;
    g_failed = NULL;
    if (!parts && count)
        return WM_FAIL(NO_PARTS);
    if ((result = attach_range(parts, count)))
        return result;
    /* After the parts: an allocator among them makes the record too. */
    if (!(node = (WmAttached*)wm_malloc(sizeof(WmAttached))))
    {
        detach_range(parts, count);
        return E_MEMORY;
    }
    node->one = one;
    node->parts = one ? &node->one : parts;
    node->count = count;
    node->next = g_attached;
    g_attached = node;
    return 0;
}

int wm_parts_attach(const WmPart* const* parts, uint32_t count) { return attach(parts, count, NULL); }

int wm_part_attach(const WmPart* part) { return attach(&part, 1, part); }

/* The part whose attach failed last, for a host's message: its kind's name. */
const WmPart* wm_part_failed(void) { return g_failed; }

int wm_part_detach(const WmPart* part)
{
    int result;
    for (WmAttached** at = &g_attached; *at; at = &(*at)->next)
        if ((*at)->one == part)
        {
            WmAttached* node = *at;
            if (!(*part)->detach)
                return WM_FAIL(PART_STAYS);
            if ((result = (*part)->detach(part)))
                return result;
            *at = node->next;
            wm_free(node);
            return 0;
        }
    return WM_FAIL(PART_NOT_ALONE);
}

void wm_parts_detach_all(void)
{
    while (g_attached)
    {
        WmAttached* node = g_attached;
        g_attached = node->next;
        detach_range(node->parts, node->count);
        wm_free(node);
    }
}

/* ---- A list of parts as one part ------------------------------------------------------------------------------- */

static int list_attach(const WmPart* part)
{
    const WmPartList* list = (const WmPartList*)part;
    return attach_range(list->parts, list->count);
}

static int list_detach(const WmPart* part)
{
    const WmPartList* list = (const WmPartList*)part;
    detach_range(list->parts, list->count);
    return 0;
}

const WmPartKind wm_part_list = {"part list", list_attach, list_detach, 0};

/* ---- The engine's own parts ---------------------------------------------------------------------------------- */

static int fast_attach(const WmPart* part)
{
    (void)part;
    return wm_fast_add();
}

static int paging_attach(const WmPart* part)
{
    (void)part;
    return wm_paging_add();
}

static const WmPartKind fast_kind = {"fast loop", fast_attach, NULL, 0};
static const WmPartKind paging_kind = {"paging", paging_attach, NULL, 0};
const WmPart wm_fast = &fast_kind;
const WmPart wm_paging = &paging_kind;

/* Before the first allocation, and once: a block is freed by the allocator that made it. */
static int allocator_attach(const WmPart* part)
{
    if (wm_allocator_fixed())
        return WM_FAIL(ALLOCATOR_COMES_FIRST);
    wm_set_allocator(((const WmAllocatorPart*)part)->allocator);
    return 0;
}

static int code_allocator_attach(const WmPart* part)
{
    wm_set_code_allocator(((const WmAllocatorPart*)part)->allocator);
    return 0;
}

const WmPartKind wm_allocator = {"allocator", allocator_attach, NULL, 1};
const WmPartKind wm_code_allocator = {"code allocator", code_allocator_attach, NULL, 1};

static int profile_attach(const WmPart* part)
{
    wm_set_profile((const WmProfile*)part);
    return 0;
}

static int profile_detach(const WmPart* part)
{
    (void)part;
    wm_set_profile(NULL);
    return 0;
}

const WmPartKind wm_profile = {"profile", profile_attach, profile_detach, 0};

static int pager_attach(const WmPart* part)
{
    wm_set_pager((const WmPager*)part);
    return 0;
}

static int pager_detach(const WmPart* part)
{
    (void)part;
    wm_set_pager(NULL);
    return 0;
}

const WmPartKind wm_pager = {"pager", pager_attach, pager_detach, 0};

static int frame_pool_attach(const WmPart* part)
{
    const WmFramePool* pool = (const WmFramePool*)part;
    wm_set_frame_pool(pool->memory, pool->frames);
    return 0;
}

static int frame_pool_detach(const WmPart* part)
{
    (void)part;
    wm_set_frame_pool(NULL, 0);
    return 0;
}

const WmPartKind wm_frame_pool = {"frame pool", frame_pool_attach, frame_pool_detach, 0};

static int code_images_attach(const WmPart* part)
{
    wm_set_code_images((const WmCodeImages*)part);
    return 0;
}

static int code_images_detach(const WmPart* part)
{
    (void)part;
    wm_set_code_images(NULL);
    return 0;
}

const WmPartKind wm_code_images = {"code images", code_images_attach, code_images_detach, 0};

static int store_limit_attach(const WmPart* part)
{
    wm_set_store_growing(((const WmStoreLimit*)part)->growing);
    return 0;
}

static int store_limit_detach(const WmPart* part)
{
    (void)part;
    wm_set_store_growing(NULL);
    return 0;
}

const WmPartKind wm_store_limit = {"store limit", store_limit_attach, store_limit_detach, 0};
