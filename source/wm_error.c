/*
 * Errors (decision 37): the reason the last call failed, kept by the engine
 * whose objects failed, failing with a code, and the texts of reasons,
 * which come in parts (WmReasonTexts): a build that lists none carries no
 * text.
 */
#include "wm_internal.h"

int wm_fail(int code, uint32_t reason)
{
    wm_engine.last_reason = reason;
    return -code;
}

uint32_t wm_last_reason(void) { return wm_engine.last_reason; }

int wm_fail_in(WmEngine* engine, int code, uint32_t reason)
{
    engine->last_reason = reason;
    return -code;
}

uint32_t wm_last_reason_in(const WmEngine* engine) { return engine->last_reason; }

/* The code of each of the engine's reasons, in flash. */
static const uint8_t g_codes[WM_REASON_COUNT] WM_ROM = {
    0,
#define WM_REASON(name, code, text) WM_##code,
#include "../include/wm_reasons.def"
#undef WM_REASON
};

int wm_fail_with(uint32_t reason)
{
    wm_engine.last_reason = reason;
    return -(int)WM_ROM8(&g_codes[reason]);
}

#if WM_STORE_BYTES
int wm_fail_with_in(WmEngine* engine, uint32_t reason)
{
    engine->last_reason = reason;
    return -(int)WM_ROM8(&g_codes[reason]);
}
#endif

/* ---- Texts of reasons, a part: one table for each brick's range ---------------------------------------------------- */

/* The tables attached, by the range of their first reason (reason >> 12): one a brick. */
static const WmReasonTexts* g_texts[16];

static int texts_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine;
    const WmReasonTexts* t = (const WmReasonTexts*)part;
    g_texts[(t->first >> 12) & 15u] = t;
    return 0;
}

static int texts_detach(WmEngine* engine, const WmPart* part)
{
    (void)engine;
    const WmReasonTexts* t = (const WmReasonTexts*)part;
    if (g_texts[(t->first >> 12) & 15u] == t)
        g_texts[(t->first >> 12) & 15u] = NULL;
    return 0;
}

/* One table a brick for every engine: the host's, on the default engine. */
const WmPartKind wm_reason_texts = {.name = "reason texts", .attach = texts_attach, .detach = texts_detach,
                                    .default_engine = 1};

const char* wm_reason_text(uint32_t reason)
{
    const WmReasonTexts* t = g_texts[(reason >> 12) & 15u];
    if (!t || reason < t->first || reason - t->first >= t->count)
        return "";
    return t->texts[reason - t->first];
}

static const char* const g_engine_texts[WM_REASON_COUNT] = {
    "",
#define WM_REASON(name, code, text) text,
#include "../include/wm_reasons.def"
#undef WM_REASON
};

const WmReasonTexts wm_error_texts = { &wm_reason_texts, 0, WM_REASON_COUNT, g_engine_texts };
