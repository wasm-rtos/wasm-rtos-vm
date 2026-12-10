/*
 * A call short of heap for a frame of its memory, the pager finding no room
 * either (decision 26): it waits where it stood, suspended, and the function
 * it runs keeps its records while the heap gives up code for the frame. With
 * room again it goes on, and ends with the result and the fuel of a call that
 * never stopped. In the register loop (an access through the TLB, and one
 * across two frames) and in place.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test.h"
#include "../source/wm_internal.h"

#define FUEL 100000000u

/* The engine's heap, counted, with a limit the test sets. */
static size_t g_used, g_limit = (size_t)-1;

static void* counted(void* ptr, size_t size)
{
    size_t* block = ptr ? (size_t*)ptr - 2 : NULL;
    size_t old = block ? block[0] : 0;
    if (!size)
    {
        g_used -= old;
        free(block);
        return NULL;
    }
    if (size > old && g_used + (size - old) > g_limit)
        return NULL;
    if (!(block = (size_t*)realloc(block, size + 2u * sizeof(size_t))))
        return NULL;
    g_used = g_used - old + size;
    block[0] = size;
    return block + 2;
}

/* A pager with storage in the host's memory, which can be told to find no room. */
static uint8_t* g_slots[256];
static int g_no_room;

static int reserve(void* context, int32_t frames)
{
    (void)context, (void)frames;
    return 1;
}

static int room(void* context, int again)
{
    WmMemory* m;
    uint32_t at;
    (void)context;
    if (!again)
        return 1;
    if (g_no_room)
        return 0;
    for (uint32_t step = 0; step < 3u * wm_pager_resident() && wm_pager_hand(&m, &at); ++step)
        if (wm_memory_frame_look(m, at) == 0 && !wm_memory_frame_take(m, at))
            return 1;
    return 0;
}

static int store(void* context, uint32_t* slot, const uint8_t* frame)
{
    uint32_t i = 0;
    (void)context;
    if (*slot == 0xFFFFFFFFu)
    {
        while (i < 256u && g_slots[i])
            ++i;
        if (i == 256u || !(g_slots[i] = (uint8_t*)malloc(wm_frame_size())))
            return wm_fail(WM_ENOMEM, WM_REASON_NONE) /* storage full */;
        *slot = i;
    }
    memcpy(g_slots[*slot], frame, wm_frame_size());
    return 0;
}

static int load(void* context, uint32_t slot, uint8_t* frame)
{
    (void)context;
    memcpy(frame, g_slots[slot], wm_frame_size());
    return 0;
}

static void drop(void* context, uint32_t slot)
{
    (void)context;
    free(g_slots[slot]);
    g_slots[slot] = NULL;
}

static WmPager g_pager = {&wm_pager, NULL, reserve, room, store, load, drop, NULL, NULL, NULL, NULL};

/* Every frame of memory in RAM goes to storage. */
static void all_out(WmMemory* memory)
{
    for (uint32_t i = 0; i < wm_memory_frames(memory); ++i)
        if (wm_memory_frame_look(memory, i) >= 0)
            (void)wm_memory_frame_take(memory, i);
}

int main(int argc, char** argv)
{
    wm_fast_add();
    wm_paging_add();
    static uint8_t bytes[4096];
    FILE* f = fopen(argc > 1 ? argv[1] : "test/short.wasm", "rb");
    uint32_t size = f ? (uint32_t)fread(bytes, 1, sizeof(bytes), f) : 0;
    if (f)
        fclose(f);
    wm_set_allocator(counted);
    wm_set_pager(&g_pager);
    for (int in_place = 0; in_place < 2; ++in_place)
    {
        const char* how = in_place ? "in place" : "in the register loop";
        int records_kept;
        WmStore* store = wm_store_new(NULL);
        WmRuntime* rt = wm_runtime_new(store, 64u * 1024u, 100u);
        WmModule* module = NULL;
        WmInstance* inst = NULL;
        uint32_t args[1] = {4}, whole = 0, result = 0, whole_fuel, fuel = 0, waits = 0;
        const WmCell* records = NULL;
        int r;
        char what[160];
        if (!size || wm_module_load(&module, store, bytes, size) || wm_instance_new(&inst, store, module, rt, NULL, NULL))
        {
            check(0, "instantiate");
            return summary();
        }
        /* A build too large to predecode (UBSan), or without it, runs in place both times. */
        if (!in_place && wm_module_predecoded(module))
            how = "in place (not predecoded)";
        records_kept = !in_place && !wm_module_predecoded(module);
        wm_set_makes_code(rt, !in_place);
        wm_call(rt, export_func(inst, "fill"), args, &result);
        wm_set_fuel(rt, FUEL);
        wm_call(rt, export_func(inst, "sum"), args, &whole);
        whole_fuel = FUEL - wm_get_fuel(rt);

        /*
         * Stopped by fuel at its start, the cache down to its own records (it
         * is on the stack); its frames in storage but the first, no heap for
         * one more, and the pager finding no room: the first access goes, the
         * next (across two frames, through the memory's functions) finds none,
         * and only its own records could give way.
         */
        wm_set_fuel(rt, 3);
        r = wm_call(rt, export_func(inst, "sum"), args, &result);
        fuel = 3 - wm_get_fuel(rt);
        wm_code_cache_trim(0);
        all_out(wm_instance_memory(inst));
        (void)wm_memory_read(wm_instance_memory(inst), 0, &result, 4);
        records = export_func(inst, "sum")->code->records;
        g_limit = g_used;
        g_no_room = 1;
        wm_set_fuel(rt, FUEL);
        r = r == WM_STOP_FUEL ? wm_resume(rt, &result) : r;
        snprintf(what, sizeof(what), "%s, short of heap for a frame, the call waits where it stood", how);
        check(r == WM_STOP_MEMORY && wm_is_suspended(rt), what);
        if (records_kept)
            check(records && export_func(inst, "sum")->code->records == records,
                  "the function it runs keeps its records while the heap gave up code");
        /* Resumed while still short: it waits again, and nothing else happens. */
        while (r == WM_STOP_MEMORY && waits < 3u)
        {
            r = wm_resume(rt, &result);
            ++waits;
        }
        snprintf(what, sizeof(what), "%s, resumed while still short, it waits again", how);
        check(r == WM_STOP_MEMORY && wm_is_suspended(rt), what);

        /* Room again: it goes on, as if it had never stopped. */
        g_limit = (size_t)-1;
        g_no_room = 0;
        while (r == WM_STOP_MEMORY)
            r = wm_resume(rt, &result);
        fuel += FUEL - wm_get_fuel(rt);
        snprintf(what, sizeof(what), "%s, with room it ends: sum %u (%u), fuel %u (%u)", how, result, whole, fuel, whole_fuel);
        check(!r && result == whole && fuel == whole_fuel, what);

        /*
         * A call that finds no heap for its function's code at its very start:
         * it waits there, then runs whole. Not predecoded, it needs none.
         */
        wm_code_cache_trim(0);
        g_limit = g_used;
        wm_set_fuel(rt, FUEL);
        result = 0;
        r = wm_call(rt, export_func(inst, "sum"), args, &result);
        if (!wm_module_predecoded(module))
        {
            snprintf(what, sizeof(what), "%s, short of heap for its code at the start, the call waits (%s)", how,
                     r ? why(r) : "ended");
            check(r == WM_STOP_MEMORY && wm_is_suspended(rt), what);
        }
        g_limit = (size_t)-1;
        while (r == WM_STOP_MEMORY)
            r = wm_resume(rt, &result);
        fuel = FUEL - wm_get_fuel(rt);
        snprintf(what, sizeof(what), "%s, with room it runs from its start: sum %u (%u), fuel %u (%u)", how, result,
                 whole, fuel, whole_fuel);
        check(!r && result == whole && fuel == whole_fuel, what);

        wm_runtime_free(rt);
        wm_store_free(store);
    }
    return summary();
}
