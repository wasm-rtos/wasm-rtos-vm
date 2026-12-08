/*
 * Parts (decision 35): what is attached, in the order it was, lists of
 * parts as one part, and the engine's own parts (the fast loop, paging,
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

static void detach_range(const WmPart* const* parts, uint32_t count)
{
    while (count-- > 0u)
        if ((*parts[count])->detach)
            (void)(*parts[count])->detach(parts[count]);
}

/* Attach in order; on an error detach those this call attached, and remember which part failed. */
static WmResult attach_range(const WmPart* const* parts, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        WmResult result = (*parts[i])->attach(parts[i]);
        if (result)
        {
            if (!g_failed)
                g_failed = parts[i];
            detach_range(parts, i);
            return result;
        }
    }
    return NULL;
}

static WmResult attach(const WmPart* const* parts, uint32_t count, const WmPart* one)
{
    WmAttached* node;
    WmResult result;
    g_failed = NULL;
    if (!parts && count)
        return WM_ERR_INVALID("invalid: no parts");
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
    return NULL;
}

WmResult wm_parts_attach(const WmPart* const* parts, uint32_t count) { return attach(parts, count, NULL); }

WmResult wm_part_attach(const WmPart* part) { return attach(&part, 1, part); }

/* The part whose attach failed last, for a host's message: its kind's name. */
const WmPart* wm_part_failed(void) { return g_failed; }

WmResult wm_part_detach(const WmPart* part)
{
    WmResult result;
    for (WmAttached** at = &g_attached; *at; at = &(*at)->next)
        if ((*at)->one == part)
        {
            WmAttached* node = *at;
            if (!(*part)->detach)
                return WM_ERR_UNSUPPORTED("unsupported: this part stays until shutdown");
            if ((result = (*part)->detach(part)))
                return result;
            *at = node->next;
            wm_free(node);
            return NULL;
        }
    return WM_ERR_INVALID("invalid: part not attached alone (wm_part_attach)");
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

static WmResult list_attach(const WmPart* part)
{
    const WmPartList* list = (const WmPartList*)part;
    return attach_range(list->parts, list->count);
}

static WmResult list_detach(const WmPart* part)
{
    const WmPartList* list = (const WmPartList*)part;
    detach_range(list->parts, list->count);
    return NULL;
}

const WmPartKind wm_part_list = {"part list", list_attach, list_detach};

/* ---- The engine's own parts ---------------------------------------------------------------------------------- */

static WmResult fast_attach(const WmPart* part)
{
    (void)part;
    return wm_fast_add();
}

static WmResult paging_attach(const WmPart* part)
{
    (void)part;
    return wm_paging_add();
}

static const WmPartKind fast_kind = {"fast loop", fast_attach, NULL};
static const WmPartKind paging_kind = {"paging", paging_attach, NULL};
const WmPart wm_fast = &fast_kind;
const WmPart wm_paging = &paging_kind;

/* Before anything is made: what was made before would be freed by another allocator. */
static WmResult allocator_attach(const WmPart* part)
{
    if (g_attached)
        return WM_ERR_UNSUPPORTED("unsupported: an allocator comes first, before other parts are attached");
    wm_set_allocator(((const WmAllocatorPart*)part)->allocator);
    return NULL;
}

static WmResult code_allocator_attach(const WmPart* part)
{
    wm_set_code_allocator(((const WmAllocatorPart*)part)->allocator);
    return NULL;
}

const WmPartKind wm_allocator = {"allocator", allocator_attach, NULL};
const WmPartKind wm_code_allocator = {"code allocator", code_allocator_attach, NULL};

static WmResult profile_attach(const WmPart* part)
{
    wm_set_profile((const WmProfile*)part);
    return NULL;
}

static WmResult profile_detach(const WmPart* part)
{
    (void)part;
    wm_set_profile(NULL);
    return NULL;
}

const WmPartKind wm_profile = {"profile", profile_attach, profile_detach};

static WmResult pager_attach(const WmPart* part)
{
    wm_set_pager((const WmPager*)part);
    return NULL;
}

static WmResult pager_detach(const WmPart* part)
{
    (void)part;
    wm_set_pager(NULL);
    return NULL;
}

const WmPartKind wm_pager = {"pager", pager_attach, pager_detach};

static WmResult frame_pool_attach(const WmPart* part)
{
    const WmFramePool* pool = (const WmFramePool*)part;
    wm_set_frame_pool(pool->memory, pool->frames);
    return NULL;
}

static WmResult frame_pool_detach(const WmPart* part)
{
    (void)part;
    wm_set_frame_pool(NULL, 0);
    return NULL;
}

const WmPartKind wm_frame_pool = {"frame pool", frame_pool_attach, frame_pool_detach};

static WmResult code_images_attach(const WmPart* part)
{
    wm_set_code_images((const WmCodeImages*)part);
    return NULL;
}

static WmResult code_images_detach(const WmPart* part)
{
    (void)part;
    wm_set_code_images(NULL);
    return NULL;
}

const WmPartKind wm_code_images = {"code images", code_images_attach, code_images_detach};

static WmResult store_limit_attach(const WmPart* part)
{
    wm_set_store_growing(((const WmStoreLimit*)part)->growing);
    return NULL;
}

static WmResult store_limit_detach(const WmPart* part)
{
    (void)part;
    wm_set_store_growing(NULL);
    return NULL;
}

const WmPartKind wm_store_limit = {"store limit", store_limit_attach, store_limit_detach};
