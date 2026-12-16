/*
 * Profiling (decision 34): a host function made under a profile counts its
 * calls and the time in it on the host's clock, one made without counts
 * none; wm_frames names the functions a suspended call stands in, and
 * wm_trace those a trap was in, in a loop or in a host function (decision
 * 39); every byte back (run under AddressSanitizer).
 */
#include <stdlib.h>
#include "test.h"

/* The host's clock: each read moves it by 10, so a call is 10 units long. */
static uint32_t g_clock;
static uint32_t now(void* context)
{
    (void)context;
    return g_clock += 10u;
}
static uint32_t g_ticks;
/* Traps when g_trap is set. */
static int g_trap;
static int tick(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)slots, (void)memory;
    ++g_ticks;
    return g_trap ? -WM_EFAULT : 0;
}

static WmFunc* g_tick;
static int resolve(void* c, const char* mo, uint32_t ml, const char* n, uint32_t nl, uint8_t k, WmExtern* out)
{
    (void)c, (void)mo, (void)ml, (void)n, (void)nl;
    out->kind = k;
    out->as.func = g_tick;
    return 0;
}

int main(void)
{
    static uint8_t bytes[1024];
    static const uint8_t param = WM_I32;
    static const WmProfile profile = {&wm_profile, NULL, now};
    FILE* file = fopen("test/profile.wasm", "rb");
    uint32_t size = file ? (uint32_t)fread(bytes, 1, sizeof(bytes), file) : 0, calls = 0, arg = 1000;
    uint64_t time = 0;
    WmModule* module = NULL;
    WmInstance* inst = NULL;
    WmStore* store;
    WmRuntime* rt;
    WmFunc* plain;
    WmTraceFrame frames[4];
    uint32_t count, length = 0;
    const char* name;
    if (file)
        fclose(file);
    wm_fast_add();
    plain = wm_host_function_new(&param, 1, NULL, 0, tick, NULL);
    wm_set_profile(&wm_engine, &profile);
    g_tick = wm_host_function_new(&param, 1, NULL, 0, tick, NULL);
    check(!wm_host_function_counts(plain, &calls, &time), "a host function made before the profile counts nothing");
    check(wm_host_function_counts(g_tick, &calls, &time) && calls == 0 && time == 0,
          "one made under it counts, from nothing");

    store = wm_store_new(NULL);
    rt = wm_runtime_new(store, 4096, 16);
    check(size && !wm_module_load(&module, NULL, bytes, size) && !wm_instance_new(&inst, store, module, rt, resolve, NULL),
          "the module loads and is linked to the counted function");
    check(!wm_call(rt, export_func(inst, "run"), &arg, NULL) && g_ticks == 1000u, "the program calls it 1000 times");
    check(wm_host_function_counts(g_tick, &calls, &time) && calls == 1000u && time == 10000u,
          "1000 calls counted, each 10 units of the host's clock");

    /* Stopped by fuel inside $inner, called from run: the frames, innermost first. */
    wm_set_fuel(rt, 50);
    check(wm_call(rt, export_func(inst, "run"), &arg, NULL) == WM_STOP_FUEL, "a call stops when its fuel ends");
    count = wm_frames(rt, frames, 4);
    name = count ? wm_func_name(frames[0].module, frames[0].index, &length) : NULL;
    check(count == 2 && frames[0].module == module && frames[0].index == 1 && frames[1].index == 2,
          "wm_frames: the suspended call stands in $inner, called from run");
    check(name && length == 5 && !memcmp(name, "inner", 5), "its name from the name section");
    wm_set_fuel(rt, 0xFFFFFFFFu);
    check(!wm_resume(rt, NULL) && wm_frames(rt, frames, 4) == 0, "resumed to its end, it stands nowhere");
    check(wm_trace(rt, frames, 4) == 0, "no trap, no trace");

    /* A trap in the loop ($deep's unreachable), and one in a host function $inner calls. */
    check(wm_call(rt, export_func(inst, "crash"), NULL, NULL) != 0, "unreachable traps");
    count = wm_trace(rt, frames, 4);
    name = count ? wm_func_name(frames[0].module, frames[0].index, &length) : NULL;
    check(count == 2 && frames[0].module == module && frames[0].index == 3 && frames[1].index == 4,
          "wm_trace: the trap was in $deep, called from crash");
    check(name && length == 4 && !memcmp(name, "deep", 4), "its name from the name section");
    g_trap = 1;
    check(wm_call(rt, export_func(inst, "run"), &arg, NULL) == -WM_EFAULT, "the host function traps");
    count = wm_trace(rt, frames, 1);
    check(count == 2 && frames[0].index == 1, "wm_trace: in $inner, which called it, from run; only max written");
    g_trap = 0;
    check(!wm_call(rt, export_func(inst, "run"), &arg, NULL) && wm_trace(rt, frames, 4) == 0,
          "the next call clears the trace");

    wm_set_profile(&wm_engine, NULL);
    {
        WmEngine other = {0};
        check(wm_part_attach_in(&other, &profile.part) == 0, "the second engine attaches its profile");
        WmFunc* counted = wm_host_function_new_in(&other, &param, 1, NULL, 0, tick, NULL);
        WmFunc* uncounted = wm_host_function_new(&param, 1, NULL, 0, tick, NULL);
        check(counted && uncounted &&
                  !wm_call(rt, counted, &arg, NULL) && !wm_call(rt, uncounted, &arg, NULL) &&
                  wm_host_function_counts_in(&other, counted, &calls, &time) && calls == 1 && time == 10 &&
                  !wm_host_function_counts(uncounted, &calls, &time),
              "the second engine profiles the same host callback independently");
        check(wm_part_detach_in(&other, &profile.part) == 0 &&
                  wm_host_function_counts_in(&other, counted, &calls, &time) && calls == 1,
              "a counted function is still recognized after its profile is detached");
        wm_host_function_free_in(&other, counted);
        wm_host_function_free(uncounted);
    }
    wm_instance_free(inst);
    wm_runtime_free(rt);
    wm_store_free(store);
    wm_module_free(module);
    wm_host_function_free(g_tick);
    wm_host_function_free(plain);
    check(1, "a counted function and a plain one freed after the profile went (AddressSanitizer)");
    return summary();
}
