/* Runtimes: a call's stack, fuel, calling and resuming, and the functions a stopped or trapped call is in. */
#include "wm_internal.h"

#if WM_HAS_MMU && WM_MEMORY_ALWAYS_PAGED
WmEngine wm_engine = {.paging = &wm_default_paging};
#else
WmEngine wm_engine;
#endif

/* Words of a stack: a fiber counts them in 16 bits. */
#define MOST_SLOTS 0xFFF0u

WmRuntime* wm_runtime_new(WmStore* store, uint32_t stack_bytes, uint32_t max_frames)
{
    WmRuntime* rt = (WmRuntime*)wm_store_calloc(store, 1, sizeof(WmRuntime));
    /* A return address a call and the word beside it, and the room every frame leaves for a call out of its instance. */
    uint32_t limit = stack_bytes / 4u + WM_CROSSED + 2u;
    if (!rt)
        return NULL;
    if (max_frames > MOST_SLOTS)
        max_frames = MOST_SLOTS;
    limit += max_frames;
    if (wm_engine_of_store(store)->beside)
        limit += max_frames;
    else
        limit -= 2u;
    rt->limit = limit > MOST_SLOTS ? MOST_SLOTS : limit;
    /* Small first (decision 27): calls grow it as they need, up to what was asked. */
    rt->slots = WM_STACK_START && WM_STACK_START / 4u < rt->limit ? WM_STACK_START / 4u : rt->limit;
    rt->stack = (uint32_t*)wm_store_malloc(store, (size_t)rt->slots * sizeof(uint32_t));
    if (!rt->stack)
    {
        wm_free(rt);
        return NULL;
    }
    memset(rt->stack, WM_STACK_FILL, (size_t)rt->slots * sizeof(uint32_t));
#if WM_HAS_MMU
    WmEngine* engine = wm_engine_of_store(store);
    rt->tlb = &engine->tlb;
    rt->next = engine->runtimes;
    engine->runtimes = rt;
#endif
    wm_store_link(store, WM_LIST(runtimes), &rt->owned);
    return rt;
}

void wm_runtime_free(WmRuntime* rt)
{
    if (!rt)
        return;
#if WM_HAS_MMU
    WmEngine* engine = wm_engine_of_store(rt->owned.store);
    for (WmRuntime** at = &engine->runtimes; *at; at = &(*at)->next)
        if (*at == rt)
        {
            *at = rt->next;
            break;
        }
#endif
    wm_store_unlink(&rt->owned, WM_LIST(runtimes));
    wm_free(rt->stack);
    wm_free(rt);
}

uint8_t* wm_runtime_stack(const WmRuntime* rt, uint32_t* bytes)
{
    if (bytes)
        *bytes = rt->slots * 4u;
    return (uint8_t*)rt->stack;
}

/* What is still as it was filled lies between the frames and the return addresses. */
uint32_t wm_runtime_stack_peak(const WmRuntime* rt)
{
    uint32_t used = 0;
    for (uint32_t i = 0; i < rt->slots; ++i)
        used += rt->stack[i] != WM_STACK_FILL * 0x01010101u;
    return used * 4u;
}

/* Twice the stack, within its limit, for the outermost call's fiber: 0, -WM_ENOMEM, or 1 at its limit. */
static int grow(WmRuntime* rt)
{
    WmFiber* f = &rt->first;
    uint32_t had = rt->slots, back = had - f->rp;
    uint32_t slots = had < rt->limit / 2u ? had * 2u : rt->limit;
    uint32_t* stack;
    if (slots == had)
        return 1;
    if (!(stack = (uint32_t*)wm_store_allocate(rt->owned.store, rt->stack, (size_t)slots * sizeof(uint32_t))))
        return -WM_ENOMEM;
    memmove(stack + slots - back, stack + f->rp, back * sizeof(uint32_t));
    memset(stack + f->rp, WM_STACK_FILL, (size_t)(slots - had) * sizeof(uint32_t));
    rt->stack = f->v = stack;
    rt->slots = slots;
    f->cap = (uint16_t)slots;
    f->rp = (uint16_t)(slots - back);
    return 0;
}

int wm_stack_room(WmRuntime* rt, uint32_t slots)
{
    rt->first.rp = (uint16_t)rt->slots;
    while (WM_STACK_GROWS && rt->slots < slots)
    {
        int r = grow(rt);
        if (r)
            return r < 0 ? E_MEMORY_IN(wm_runtime_engine(rt)) : WM_FAIL_IN(wm_runtime_engine(rt), CALL_STACK_EXHAUSTED);
    }
    if (rt->slots < slots)
        return WM_FAIL_IN(wm_runtime_engine(rt), CALL_STACK_EXHAUSTED);
    return 0;
}

void wm_set_fuel(WmRuntime* rt, uint32_t fuel)
{
    rt->first.bank = fuel;
    rt->fuel_on = 1;
}

void wm_disable_fuel(WmRuntime* rt)
{
    rt->fuel_on = 0;
    rt->first.bank = WM_NONE;
}
uint32_t wm_get_fuel(const WmRuntime* rt) { return rt->first.bank; }
int wm_is_fuel_enabled(const WmRuntime* rt) { return rt->fuel_on; }
int wm_is_suspended(const WmRuntime* rt) { return rt->suspended; }

int wm_yield(WmRuntime* rt)
{
    rt->yielding = 1;
    return 0;
}

uint32_t* wm_answer(WmRuntime* rt) { return rt->stack + rt->answer; }

int wm_trap(WmRuntime* rt, int trap)
{
    if (!rt->host_trap)
    {
        rt->host_trap = trap;
        rt->host_reason = (uint16_t)wm_engine_reason(wm_runtime_engine(rt));
    }
    return trap;
}

/* ---- Calls ---- */

void wm_ask_stop(WmRuntime* rt)
{
    WmFiber* f = &rt->first;
    WM_SAY(f->requested, 1); /* first: a run that begins now looks at it after it set the table */
    WM_ORDER();
    WM_SAY(f->table, WM_SEEN(f->stops));
}

/* Runs f to its end or to a stop: 0, WM_STOP_..., or a failure. Only the outermost call stops and is counted. */
static WM_NOINLINE int run(WmRuntime* rt, WmFiber* f)
{
    WmFiber* outer = rt->fiber;
    int first = f == &rt->first, r;
    rt->fiber = f;
    for (;;)
    {
        if (!first || !rt->fuel_on)
            f->bank = WM_NONE;
        else if (rt->kept)
        {
            f->bank += rt->kept;
            if (f->bank < rt->kept)
                f->bank = WM_NONE;
            rt->kept = 0;
        }
        do
            r = f->in->module->loop->run(f);
        while (r == WM_OTHER);
        if (r == WM_STOP_FUEL && !(first && rt->fuel_on))
            continue;
        if (WM_STACK_GROWS && r == WM_TRAP_OF(CALL_STACK_EXHAUSTED) && first)
        {
            /* It stands at the callee's start, nothing done: goes on with room, or waits for the heap to have it (decision 26). */
            int grown = grow(rt);
            if (!grown)
                continue;
            if (grown < 0)
                r = WM_STOP_MEMORY;
        }
        break;
    }
    rt->fiber = outer;
    if (r == WM_RAN)
        return 0;
    if (r > 0 && r < WM_RAN)
    {
        if (r == WM_STOP_YIELD)
            WM_SAY(f->requested, 0); /* answered */
        if (r == WM_STOP_FUEL)
        {
            /* Less than the next operation costs: nothing to show a host, and kept for the next slice. */
            rt->kept = (uint8_t)f->bank;
            f->bank = 0;
        }
        return r;
    }
    if (!rt->trapped.in)
        rt->trapped = *f;
    return r < 0 ? r : wm_fail_with_in(wm_runtime_engine(rt), (uint32_t)(r - WM_TRAPS));
}

/* The outermost call ended or stopped: its results out. */
static int finish(WmRuntime* rt, int result, uint32_t* results)
{
    --rt->nesting;
    rt->suspended = result > 0;
    if (!result && rt->entry->result_slots && results)
        memcpy(results, rt->stack, rt->entry->result_slots * 4u);
    return result;
}

int wm_call(WmRuntime* rt, WmFunc* f, const uint32_t* args, uint32_t* results)
{
    WmEngine* engine = wm_runtime_engine(rt);
    uint16_t room = f->param_slots > f->result_slots ? f->param_slots : f->result_slots;
    /* What the host function that calls has of the stack, and the fiber it was called from: as they were when this is over. */
    uint32_t *const outer_sp = rt->sp, *const outer_top = rt->top;
    const uint16_t outer_answer = rt->answer;
    WmFiber* const outer = rt->fiber;
    uint32_t *sp = outer_sp, *top = outer_top;
    WmFiber nested;
    WmFiber* fiber = &nested;
    int result;
    if (f->instance && wm_engine_of_store(f->instance->owned.store) != engine)
        return WM_FAIL_IN(engine, CALL_ENGINE_MISMATCH);
    if (f->param_slots && !args)
        return WM_FAIL_IN(engine, ARGUMENTS_MISSING);
    if (!f->host && !f->entry)
        return WM_FAIL_IN(engine, UNLINKED_IMPORT);
    if (!rt->nesting)
    {
        fiber = &rt->first;
        rt->trapped.in = NULL;
        rt->suspended = 0;
        rt->kept = 0;
        if ((result = wm_stack_room(rt, room + WM_CROSSED)))
            return result;
        sp = rt->stack;
        top = sp + rt->slots;
    }
    else if (outer && (size_t)(top - sp) > 1u + WM_REF_SLOTS)
    {
        /* A host function's caller goes on from there: what a walk over the frames finds between the two. */
        top -= 1u + WM_REF_SLOTS;
        top[0] = WM_RETURN(outer->pos, WM_HOSTED);
        memcpy(top + 1, &outer->in, sizeof(WmInstance*));
    }
    if ((size_t)(top - sp) < room + WM_CROSSED)
        return WM_FAIL_IN(engine, CALL_STACK_EXHAUSTED);
    if (f->param_slots)
        memcpy(sp, args, f->param_slots * 4u);
    ++rt->nesting;
    if (f->host)
    {
        rt->sp = sp + room;
        rt->top = top;
        rt->answer = (uint16_t)(sp - rt->stack);
        rt->host_trap = 0;
        do /* all its pieces: nobody stops between them; no instance calls it, so no memory */
            result = f->host(rt, f->user, sp, NULL);
        while (result == WM_MORE);
        if (!result)
            result = wm_host_trapped(rt);
        rt->yielding = 0;
    }
    else
    {
        fiber->in = f->instance;
        fiber->rt = rt;
        fiber->v = sp;
        fiber->cap = fiber->rp = (uint16_t)(top - sp);
        fiber->fp = 0;
        fiber->pos = (wm_place_t)f->entry;
        fiber->beside = WM_BESIDE_SLOTS | f->index;
        fiber->at_seg = 0;
        if (fiber == &rt->first)
        {
            rt->entry = f;
            return finish(rt, run(rt, fiber), results);
        }
        WM_SAY(fiber->requested, 0);
        result = run(rt, fiber);
    }
    --rt->nesting;
    rt->sp = outer_sp;
    rt->top = outer_top;
    rt->answer = outer_answer;
    rt->fiber = outer;
    if (!result && f->result_slots && results)
        memcpy(results, sp, f->result_slots * 4u);
    return result;
}

int wm_resume(WmRuntime* rt, uint32_t* results)
{
    if (!rt->suspended)
        return WM_FAIL_IN(wm_runtime_engine(rt), NOTHING_TO_RESUME);
    rt->trapped.in = NULL;
    rt->suspended = 0;
    ++rt->nesting;
    return finish(rt, run(rt, &rt->first), results);
}

/* ---- The functions a call is in ---- */

WmWalk wm_walk(const WmRuntime* rt, const WmFiber* from)
{
    WmWalk w = {rt, from->in, from->pos, from->v + from->rp};
    return w;
}

int wm_walk_out(WmWalk* w)
{
    const uint32_t* rp = w->rp;
    if (rp >= w->rt->stack + w->rt->slots)
        return 0;
    if (WM_RETURN_BASE(*rp) == WM_HOSTED)
    {
        w->pos = WM_RETURN_POS(*rp);
        memcpy(&w->in, rp + 1, sizeof(w->in));
        w->rp = rp + 1 + WM_REF_SLOTS;
    }
    else if (WM_RETURN_POS(*rp) == WM_BACK(w->in->module))
    {
        w->pos = WM_RETURN_POS(rp[1]);
        memcpy(&w->in, rp + 2, sizeof(w->in));
        w->rp = rp + WM_CROSSED;
    }
    else
    {
        w->pos = WM_RETURN_POS(*rp);
        w->rp = rp + 1;
    }
    /* What its loop has beside the return address. */
    if (WM_RETURN_BASE(*rp) != WM_HOSTED && w->in->module->loop->beside)
        w->rp += *w->rp & WM_BESIDE_SLOTS ? 2 : 1;
    return 1;
}

uint32_t wm_func_of(const WmModule* m, uint32_t pos)
{
    uint32_t low = 0, high = m->func_count - m->func_imports;
    if (m->loop->func_at)
        return m->loop->func_at(m, pos);
    while (high - low > 1u)
    {
        uint32_t k = low + (high - low) / 2u;
        if (m->entries[k] <= pos)
            low = k;
        else
            high = k;
    }
    return m->func_imports + low;
}

static uint32_t functions(const WmRuntime* rt, const WmFiber* f, WmTraceFrame* out, uint32_t max)
{
    uint32_t count = 0;
    WmWalk w = wm_walk(rt, f);
    do
    {
        if (count < max)
        {
            out[count].module = w.in->module;
            out[count].index = wm_func_of(w.in->module, w.pos);
        }
        ++count;
    } while (wm_walk_out(&w));
    return count;
}

uint32_t wm_call_depth(const WmRuntime* rt)
{
    const WmFiber* f = rt->fiber ? rt->fiber : &rt->first;
    return rt->fiber || rt->suspended ? functions(rt, f, NULL, 0) - 1u : 0;
}

uint32_t wm_frames(const WmRuntime* rt, WmTraceFrame* out, uint32_t max)
{
    return rt->suspended ? functions(rt, &rt->first, out, max) : 0;
}

uint32_t wm_trace(const WmRuntime* rt, WmTraceFrame* out, uint32_t max)
{
    return rt->trapped.in ? functions(rt, &rt->trapped, out, max) : 0;
}
