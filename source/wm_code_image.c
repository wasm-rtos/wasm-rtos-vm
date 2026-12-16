/*
 * Code images (decision 15): every function's records, then where each
 * starts (in cells, and the end), then a trailer, so the image is written
 * in one pass, as a ZIP file's directory comes last. Words in the
 * processor's own order: an image is only for the build that wrote it.
 */
#include "wm_internal.h"

#include <string.h>

#if WM_PREDECODE

static uint32_t defined(const WmModule* m) { return m->func_count - m->func_imports; }

enum
{
    IMAGE_MAGIC = 0x49434D57u, /* "WMCI" */
    IMAGE_VERSION = 2u,
    IMAGE_TRAILER = 8u
};

/* What a record's meaning depends on besides the module: the handlers' offsets and the flags predecoding follows. */
static uint32_t build_tag(void)
{
    const uint16_t* handlers = wm_fast_handlers();
    const uint32_t flags[] = {IMAGE_VERSION,  (uint32_t)sizeof(void*), WM_R_COUNT, WM_REF_SLOTS, WM_FRAME_SIZE,
                              WM_HAS_FLOAT,   WM_HAS_I64,              WM_HAS_REF_TYPES, WM_PROFILE, WM_MAX_PAGES};
    uint32_t crc = wm_crc32(0xFFFFFFFFu, flags, sizeof(flags));
    return ~wm_crc32(crc, handlers, WM_R_COUNT * (uint32_t)sizeof(uint16_t));
}

/* Predecoding is never built where program bytes need WM_RD8 (AVR): they are read as memory. */
static uint32_t module_crc(const WmModule* m) { return ~wm_crc32(0xFFFFFFFFu, m->bytes, m->size); }

typedef struct ImageOut
{
    WmSnapshotWrite write;
    void* context;
    int error;
    uint32_t crc;
} ImageOut;

static void image_put(ImageOut* o, const void* data, uint32_t size)
{
    if (!o->error && size)
    {
        o->crc = wm_crc32(o->crc, data, size);
        o->error = o->write(o->context, data, size);
    }
}

int wm_code_image_write(WmModule* m, WmSnapshotWrite write, void* context)
{
    WmEngine* engine = wm_engine_of_module(m);
    uint32_t defined_count = defined(m), at = 0;
    uint32_t* index;
    uint32_t trailer[IMAGE_TRAILER];
    ImageOut o = {write, context, 0, 0xFFFFFFFFu};
    wm_module_predecode(m);
    if (!WM_RUNS_FAST(m) || m->image)
        return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_NOT_MAPPABLE);
    index = (uint32_t*)wm_engine_malloc(engine, ((size_t)defined_count + 1u) * sizeof(uint32_t));
    if (!index)
        return E_MEMORY_IN(wm_engine_of_module(m));
    /* Each function's records as the cache has them, or made for the image and let go. */
    for (uint32_t i = 0; !o.error && i < defined_count; ++i)
    {
        WmCode* code = &m->codes[i];
        int made = !code->records;
        if (made && (o.error = wm_code_make(m, code, NULL, 1)))
            break;
        index[i] = at;
        at += code->record_cells;
        image_put(&o, code->records, code->record_cells * (uint32_t)sizeof(WmCell));
        if (made)
        {
            wm_area_free(engine, code->own);
            code->records = NULL;
            code->record_cells = 0;
        }
    }
    index[defined_count] = at;
    image_put(&o, index, (defined_count + 1u) * (uint32_t)sizeof(uint32_t));
    wm_free(index);
    trailer[0] = IMAGE_MAGIC;
    trailer[1] = IMAGE_VERSION;
    trailer[2] = build_tag();
    trailer[3] = module_crc(m);
    trailer[4] = m->size;
    trailer[5] = defined_count;
    trailer[6] = (at + defined_count + 1u + IMAGE_TRAILER) * (uint32_t)sizeof(uint32_t);
    image_put(&o, trailer, (IMAGE_TRAILER - 1u) * (uint32_t)sizeof(uint32_t));
    trailer[7] = ~o.crc;
    image_put(&o, &trailer[7], (uint32_t)sizeof(uint32_t));
    return o.error;
}


int wm_code_image_map(WmModule* m, const void* image, uint32_t size)
{
    WmEngine* engine = wm_engine_of_module(m);
    const uint32_t* words = (const uint32_t*)image;
    const uint32_t* trailer;
    const uint32_t* index;
    uint32_t defined_count = defined(m), cells;
    if (m->image || (m->predecode_tried && m->predecode_result) || !engine->fast)
        return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_NOT_MAPPABLE);
    if (!wm_fast_handlers())
        return WM_FAIL_IN(wm_engine_of_module(m), HANDLERS_TOO_FAR_APART);
    /* The trailer, then the index, then the records: each in bounds before it is read. */
    if (((uintptr_t)image & 3u) || (size & 3u) || size < IMAGE_TRAILER * 4u)
        return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_MISMATCH);
    trailer = words + size / 4u - IMAGE_TRAILER;
    if (trailer[0] != IMAGE_MAGIC || trailer[1] != IMAGE_VERSION || trailer[2] != build_tag() ||
        trailer[4] != m->size || trailer[5] != defined_count || trailer[6] != size ||
        size / 4u - IMAGE_TRAILER < defined_count + 1u)
        return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_MISMATCH);
    index = trailer - (defined_count + 1u);
    cells = (uint32_t)(index - words);
    if (index[0] != 0 || index[defined_count] != cells)
        return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_MISMATCH);
    for (uint32_t i = 0; i < defined_count; ++i)
        if (index[i + 1u] <= index[i] || index[i + 1u] - index[i] > 0x7FFFu)
            return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_MISMATCH);
#ifndef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
    if (~wm_crc32(0xFFFFFFFFu, image, size - 4u) != trailer[7] || trailer[3] != module_crc(m))
        return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_MISMATCH);
#endif
#if WM_HAS_VALIDATION
    /* A record is a jump into the loop: each function's are made again and compared, one at a time. */
    for (uint32_t i = 0; i < defined_count; ++i)
    {
        WmCode* code = &m->codes[i];
        uint32_t count = index[i + 1u] - index[i];
        int made = !code->records, same;
        int result;
        if (made && (result = wm_code_make(m, code, m->side ? m->side + code->side : NULL, 1)))
            return result;
        same = code->record_cells == count && !memcmp(code->records, words + index[i], (size_t)count * sizeof(WmCell));
        if (made)
        {
            wm_area_free(engine, code->own);
            code->records = NULL;
            code->record_cells = 0;
        }
        if (!same)
            return WM_FAIL_IN(wm_engine_of_module(m), CODE_IMAGE_MISMATCH);
    }
#endif
    m->image = (const WmCell*)image;
    m->image_index = index;
    return 0;
}

#else


int wm_code_image_write(WmModule* module, WmSnapshotWrite write, void* context)
{
    (void)module, (void)write, (void)context;
    return WM_FAIL_IN(wm_engine_of_module(module), NO_PREDECODING);
}

int wm_code_image_map(WmModule* module, const void* image, uint32_t size)
{
    (void)module, (void)image, (void)size;
    return WM_FAIL_IN(wm_engine_of_module(module), NO_PREDECODING);
}

#endif
