/* Runtimes: a call's stack and frames, fuel, calling and resuming, and the trace of a trapped call. */
#include "wm_internal.h"

#if WM_TRACKS_CALLERS
static WmRuntime* g_runtimes;

WmRuntime* wm_runtimes(void) { return g_runtimes; }
#endif

void wm_set_makes_code(WmRuntime* runtime, int makes)
{
#if WM_PREDECODE
    runtime->makes_code = makes != 0;
#else
    /* Everything runs in place here. */
    (void)runtime;
    (void)makes;
#endif
}

WmRuntime* wm_runtime_new(WmStore* store, uint32_t stack_bytes, uint32_t max_frames)
{
    WmRuntime* rt = (WmRuntime*)wm_store_calloc(store, 1, sizeof(WmRuntime));
    /* Small first (decision 27): calls grow them as they need, up to what was asked. */
    uint32_t slots = WM_STACK_START && WM_STACK_START / 4u < stack_bytes / 4u ? WM_STACK_START / 4u : stack_bytes / 4u;
    uint32_t frames = WM_STACK_START && WM_STACK_START / 32u < max_frames ? WM_STACK_START / 32u : max_frames;
    if (!rt)
        return NULL;
#if WM_HAS_MMU
    rt->tlb = &wm_tlb_default;
#endif
    /* One slot below the stack, 0: the fast loop reads the top of an empty stack there. */
    rt->stack = (uint32_t*)wm_store_malloc(store, ((size_t)slots + 2u) * sizeof(uint32_t));
    if (rt->stack)
    {
        rt->stack[0] = 0;
        memset(++rt->stack, WM_STACK_FILL, ((size_t)slots + 1u) * sizeof(uint32_t));
    }
    rt->frames = (WmFrame*)wm_store_calloc(store, frames + 1u, sizeof(WmFrame));
    if (!rt->stack || !rt->frames)
    {
        wm_runtime_free(rt);
        return NULL;
    }
    rt->stack_end = rt->stack + slots;
    rt->sp = rt->stack;
    rt->max_frames = frames;
    rt->stack_limit = stack_bytes / 4u;
    rt->frames_limit = max_frames;
#if WM_PREDECODE
    rt->makes_code = 1;
#endif
#if WM_TRACKS_CALLERS
    rt->next = g_runtimes;
    g_runtimes = rt;
#endif
    wm_store_link(store, WM_LIST(runtimes), &rt->owned);
    return rt;
}

void wm_runtime_free(WmRuntime* rt)
{
    if (!rt)
        return;
    wm_store_unlink(&rt->owned, WM_LIST(runtimes));
#if WM_TRACKS_CALLERS
    for (WmRuntime** at = &g_runtimes; *at; at = &(*at)->next)
        if (*at == rt)
        {
            *at = rt->next;
            break;
        }
#endif
    if (rt->stack)
        wm_free(rt->stack - 1);
    wm_free(rt->frames);
    wm_free(rt);
}

uint8_t* wm_runtime_stack(const WmRuntime* rt, uint32_t* bytes)
{
    if (bytes)
        *bytes = (uint32_t)((uint8_t*)rt->stack_end - (uint8_t*)rt->stack);
    return (uint8_t*)rt->stack;
}

uint32_t wm_runtime_stack_peak(const WmRuntime* rt)
{
    const uint8_t* bytes = (const uint8_t*)rt->stack;
    uint32_t top = (uint32_t)((uint8_t*)rt->stack_end - (uint8_t*)rt->stack);
    while (top && bytes[top - 1u] == WM_STACK_FILL)
        --top;
    return top;
}

#if WM_STACK_START
WmResult wm_stack_room(WmRuntime* rt, size_t slots, uint32_t frames)
{
    uint32_t had = (uint32_t)(rt->stack_end - rt->stack);
    uint32_t count = rt->max_frames ? rt->max_frames : 1u;
    if (slots > rt->stack_limit || frames > rt->frames_limit || (slots > had && rt->nesting > 1u))
        return WM_ERR_EXHAUSTION("exhaustion: call stack exhausted");
    if (frames > rt->max_frames)
    {
        WmFrame* moved;
        while (count < frames)
            count = count * 2u < rt->frames_limit ? count * 2u : rt->frames_limit;
        if (!(moved = (WmFrame*)wm_store_allocate(rt->owned.store, rt->frames, ((size_t)count + 1u) * sizeof(WmFrame))))
            return E_MEMORY;
        rt->frames = moved;
        rt->max_frames = count;
    }
    if (slots > had)
    {
        uint32_t size = had ? had : 1u;
        uint32_t* block;
        uint32_t* stack;
        while (size < slots)
            size = size * 2u < rt->stack_limit ? size * 2u : rt->stack_limit;
        if (!(block = (uint32_t*)wm_store_allocate(rt->owned.store, NULL, ((size_t)size + 2u) * sizeof(uint32_t))))
            return E_MEMORY;
        /* The slot below, the stack, and the rest filled as a new one is. */
        stack = block + 1;
        memcpy(block, rt->stack - 1, ((size_t)had + 2u) * sizeof(uint32_t));
        memset(stack + had + 1u, WM_STACK_FILL, ((size_t)size - had) * sizeof(uint32_t));
#define MOVED(P) ((P) = stack + ((P) - rt->stack))
        for (uint32_t i = 0; i < rt->depth; ++i)
            MOVED(rt->frames[i].fp);
        MOVED(rt->sp);
        if (rt->saved.base)
            MOVED(rt->saved.base);
        if (rt->saved.fp)
            MOVED(rt->saved.fp);
        if (rt->saved.sp)
            MOVED(rt->saved.sp);
#undef MOVED
        wm_free(rt->stack - 1);
        rt->stack = stack;
        rt->stack_end = stack + size;
    }
    return NULL;
}
#endif

const char wm_fuel_exhausted[] = "fuel exhausted";
const char wm_yielded[] = "yielded";
const char wm_page_wait[] = "waiting for a page";
/* Only code made for the register loop and paged memory wait for it: without both (AVR) never returned, and no RAM for its text. */
#if !WM_PREDECODE && !WM_HAS_MMU
const char wm_memory_wait[] = "";
#elif WM_TERSE_ERRORS
const char wm_memory_wait[] = "exhaustion:";
#else
const char wm_memory_wait[] = "exhaustion: waiting for memory";
#endif

void wm_set_fuel(WmRuntime* rt, uint32_t fuel)
{
    rt->fuel = fuel;
    rt->fuel_on = 1;
}

void wm_disable_fuel(WmRuntime* rt) { rt->fuel_on = 0; }
uint32_t wm_get_fuel(const WmRuntime* rt) { return rt->fuel; }
int wm_is_fuel_enabled(const WmRuntime* rt) { return rt->fuel_on; }
int wm_is_suspended(const WmRuntime* rt) { return rt->suspended; }
uint32_t wm_call_depth(const WmRuntime* rt) { return rt->depth; }

WmResult wm_yield(WmRuntime* rt)
{
    rt->yielding = 1;
    return NULL;
}

WmResult wm_trap(WmRuntime* rt, WmResult trap)
{
    if (!rt->host_trap)
        rt->host_trap = trap;
    return trap;
}

/*
 * After the outermost call ends: results out, stack and frames back as they
 * were. The call's base is a slot's index: the stack may have moved (decision 27).
 */
static WmResult finish(WmRuntime* rt, WmFunc* f, uint32_t at, uint32_t depth, WmResult result, uint32_t* results)
{
    uint32_t* base = rt->stack + at;
    --rt->nesting;
#if WM_TRACKS_CALLERS
    /* Back in the host function that called in, if one did: its caller is the running one again. */
    if (rt->nesting && rt->nest)
    {
        rt->caller = rt->nest->caller;
        rt->caller_inst = rt->nest->caller_inst;
        rt->nest = rt->nest->up;
    }
#endif
    if (result == wm_fuel_exhausted || result == wm_yielded || result == wm_page_wait || result == wm_memory_wait)
    {
        rt->saved.entry = f;
        rt->saved.base = base;
        rt->sp = rt->saved.sp;
        return result;
    }
    /* A trap leaves the frames of the calls it cut short. */
    rt->depth = depth;
    rt->sp = base;
    rt->suspended = 0;
    if (!result && f->result_slots && results)
        memcpy(results, base, f->result_slots * 4u);
    return result;
}

WmResult wm_call(WmRuntime* rt, WmFunc* f, const uint32_t* args, uint32_t* results)
{
    uint32_t* base;
    uint32_t at;
    uint32_t depth = rt->depth;
    WmResult result;
#if WM_TRACKS_CALLERS
    /* A host function calling in: its caller keeps its records while this call runs. */
    WmNest nest;
#endif
    uint32_t room = f->param_slots > f->result_slots ? f->param_slots : f->result_slots;
    /* The outermost call may grow the stack; one a host function makes may not (wm_stack_room). */
    if ((uint32_t)(rt->stack_end - rt->sp) < room)
    {
        if (rt->nesting)
            return WM_ERR_EXHAUSTION("exhaustion: call stack exhausted");
        if ((result = wm_stack_room(rt, (size_t)(rt->sp - rt->stack) + room, rt->depth)))
            return result;
    }
    base = rt->sp;
    at = (uint32_t)(base - rt->stack);
    if (f->param_slots)
    {
        if (!args)
            return WM_ERR_INVALID("invalid: arguments missing");
        memcpy(base, args, f->param_slots * 4u);
    }
#if WM_HAS_TRACE
    rt->trap_code = NULL;
#endif
#if WM_TRACKS_CALLERS
    if (rt->nesting)
    {
        nest.caller = rt->caller;
        nest.caller_inst = rt->caller_inst;
        nest.up = rt->nest;
        rt->nest = &nest;
    }
    else
        rt->caller = NULL;
#endif
    ++rt->nesting;
    rt->yielding = 0;
    /* The memory the call reaches may change: copies of it ahead of need may not hold. */
    if (f->instance)
        WM_MEMORY_CHANGES(f->instance->memory);
    if (f->host)
    {
        rt->sp = base + room;
        rt->host_trap = NULL;
        result = f->host(rt, f->user, base, f->instance ? f->instance->memory : NULL);
        if (!result)
            result = rt->host_trap;
        rt->yielding = 0;
    }
    else if (f->code)
        result = wm_execute(rt, f->code, f->instance, 0);
    else
        result = WM_ERR_TRAP("trap: unlinked import");
    return finish(rt, f, at, depth, result, results);
}

WmResult wm_resume(WmRuntime* rt, uint32_t* results)
{
    if (!rt->suspended)
        return WM_ERR_TRAP("trap: nothing to resume");
#if WM_HAS_TRACE
    rt->trap_code = NULL;
#endif
    /* Every instance with a call on the stack may run again, and change its memory. */
    WM_MEMORY_CHANGES(rt->saved.inst->memory);
    for (uint32_t i = 0; i < rt->depth; ++i)
        if (rt->frames[i].inst)
            WM_MEMORY_CHANGES(rt->frames[i].inst->memory);
    ++rt->nesting;
    {
        /* The call's base after it: the stack may have moved (decision 27). */
        WmResult result = wm_execute(rt, NULL, NULL, 1);
        return finish(rt, rt->saved.entry, (uint32_t)(rt->saved.base - rt->stack), rt->saved.entry_depth, result,
                      results);
    }
}


/* A function a trace or a sample names: its module, and its index there. */
static WmTraceFrame trace_frame(const WmCode* code, const WmInstance* inst)
{
    WmTraceFrame f;
    f.module = inst->module;
    f.index = inst->module->func_imports + (uint32_t)(code - inst->module->codes);
    return f;
}

uint32_t wm_frames(const WmRuntime* rt, WmTraceFrame* out, uint32_t max)
{
    uint32_t count = 1;
    if (!rt->suspended || !rt->saved.code)
        return 0;
    if (max)
        out[0] = trace_frame(rt->saved.code, rt->saved.inst);
    for (uint32_t i = rt->depth; i-- > 0; ++count)
        if (count < max)
            out[count] = trace_frame(rt->frames[i].code, rt->frames[i].inst);
    return count;
}

uint32_t wm_trace(const WmRuntime* rt, WmTraceFrame* out, uint32_t max)
{
#if WM_HAS_TRACE
    uint32_t count = 1;
    if (!rt->trap_code)
        return 0;
    if (max)
        out[0] = trace_frame(rt->trap_code, rt->trap_inst);
    for (uint32_t i = rt->trap_depth; i-- > 0; ++count)
        if (count < max)
            out[count] = trace_frame(rt->frames[i].code, rt->frames[i].inst);
    return count;
#else
    (void)rt, (void)out, (void)max;
    return 0;
#endif
}
