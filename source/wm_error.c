/*
 * Errors (decision 37): the reason the last call failed, failing with a
 * code, and the texts of reasons, which come in parts (WmReasonTexts):
 * a build that lists none carries no text.
 */
#include "wm_internal.h"

static uint32_t g_reason;

int wm_fail(int code, uint32_t reason)
{
    g_reason = reason;
    return -code;
}

uint32_t wm_last_reason(void) { return g_reason; }

/* The code of each of the engine's reasons, in flash. */
static const uint8_t g_codes[WM_REASON_COUNT] WM_ROM = {
    0,
#define WM_REASON(name, code, text) WM_##code,
#include "../include/wm_reasons.def"
#undef WM_REASON
};

int wm_fail_with(uint32_t reason)
{
    g_reason = reason;
    return -(int)WM_ROM8(&g_codes[reason]);
}

/* ---- Texts of reasons, a part: one table for each brick's range ---------------------------------------------------- */

/* The tables attached, by the range of their first reason (reason >> 12): one a brick. */
static const WmReasonTexts* g_texts[16];

static int texts_attach(const WmPart* part)
{
    const WmReasonTexts* t = (const WmReasonTexts*)part;
    g_texts[(t->first >> 12) & 15u] = t;
    return 0;
}

static int texts_detach(const WmPart* part)
{
    const WmReasonTexts* t = (const WmReasonTexts*)part;
    if (g_texts[(t->first >> 12) & 15u] == t)
        g_texts[(t->first >> 12) & 15u] = NULL;
    return 0;
}

const WmPartKind wm_reason_texts = { "reason texts", texts_attach, texts_detach, 0};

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
