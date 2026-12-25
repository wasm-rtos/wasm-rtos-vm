/*
 * How deep calls go before the call stack is exhausted: the numbers here, in every loop, in every build and with every size of pointer. A
 * program that goes so deep on one board goes as deep on another, and one moved there has the room it had. For functions of test/depth.wat
 * that call themselves, each other, through a table, into another instance and back, and through a function of the host's; and every
 * function of the tests asks for the same frame in both loops.
 */
#define _POSIX_C_SOURCE 200809L /* opendir */
#include <dirent.h>
#include "test.h"
#include "loop.h"

static uint8_t g_bytes[1 << 16];
static WmInstance* g_inst;
static WmFunc* g_host;

static uint32_t read_bytes(const char* path)
{
    FILE* f = fopen(path, "rb");
    uint32_t size = f ? (uint32_t)fread(g_bytes, 1, sizeof(g_bytes), f) : 0;
    if (f)
        fclose(f);
    return size;
}

/* Calls back in: the function it is called from. */
static int host(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)user, (void)memory;
    return wm_call(rt, export_func(g_inst, "host"), slots, slots);
}

static int resolve(void* c, const char* mo, uint32_t ml, const char* name, uint32_t nl, uint8_t k, WmExtern* out)
{
    (void)c, (void)mo, (void)ml, (void)nl;
    out->kind = k;
    out->as.func = name[0] == 'h' ? g_host : NULL;
    return 0;
}

/* The most calls of name that end right, one more being refused as an exhausted call stack; or a number no test asks for. */
static uint32_t deepest(WmRuntime* rt, const char* name)
{
    uint32_t low = 0, high = 100000;
    while (high - low > 1u)
    {
        const uint32_t n = low + (high - low) / 2u;
        uint32_t result = n;
        int r = wm_call(rt, export_func(g_inst, name), &result, &result);
        if (!r && result != n)
            return 0xBAD;
        if (r && wm_last_reason() != WM_REASON_CALL_STACK_EXHAUSTED)
            return 0xBAD1;
        if (r)
            high = n;
        else
            low = n;
    }
    return low;
}

/* Both loops ask for the same frame for every function of the module: 1. */
static int same_frames(uint32_t size, uint32_t* funcs)
{
    int same = 1;
#if WM_HAS_SNAPSHOTS
    WmModule *tape = NULL, *place = NULL;
    int a, b;
    test_set_loop(&wm_loop_tape);
    a = wm_module_load(&tape, NULL, g_bytes, size);
    test_set_loop(&wm_loop_place);
    b = wm_module_load(&place, NULL, g_bytes, size);
    test_set_loop(test_loop);
    same = !a == !b;
    for (uint32_t i = !a && !b ? tape->func_imports : ~0u; i != ~0u && i < tape->func_count; ++i, ++*funcs)
        same &= tape->loop->frame(tape, WM_ENTRY(tape, i)) == place->loop->frame(place, WM_ENTRY(place, i));
    wm_module_free(tape);
    wm_module_free(place);
#else
    (void)size, ++*funcs;
#endif
    return same;
}

int main(void)
{
    static const uint8_t i32[1] = {WM_I32};
    /* 4 KiB with 64 return addresses beside them; 8 KiB for all, as a kernel gives it. */
    static const uint32_t stacks[2][2] = {{4096, 64}, {8192, 0}};
    static const struct
    {
        const char* name;
        uint32_t deep[2];
    } calls[] = {{"small", {287, 511}}, {"pairs", {127, 226}}, {"turns", {208, 371}}, {"large", {3, 6}}, {"table", {287, 511}}, {"over", {127, 227}},
                 /* Within the stack as the ones before made it grow, and WM_NESTED_CALLS. */
                 {"host", {164, 254}}};
    WmModule* module = NULL;
    WmInstance* other = NULL;
    uint32_t size = read_bytes("test/depth.wasm"), funcs = 0, modules = 0, differ = 0;
    char what[200];
    DIR* dir;
    g_host = wm_host_function_new(i32, 1, i32, 1, host, NULL);
    check(size && !wm_module_load(&module, NULL, g_bytes, size) && !wm_instance_new(&g_inst, test_store(), module, NULL, resolve, NULL) &&
              !wm_instance_new(&other, test_store(), module, NULL, resolve, NULL) &&
              !wm_instance_link_function(g_inst, 0, export_func(other, "over")) && !wm_instance_link_function(other, 0, export_func(g_inst, "over")),
          "two instances of test/depth.wasm, each calling the other");
    for (uint32_t s = 0; s < 2; ++s)
    {
        WmRuntime* rt = wm_runtime_new(test_store(), stacks[s][0], stacks[s][1]);
        for (uint32_t i = 0; i < WM_COUNT(calls); ++i)
        {
            const uint32_t deep = deepest(rt, calls[i].name);
            snprintf(what, sizeof(what), "%s: %u calls deep in %u bytes and %u", calls[i].name, deep, stacks[s][0], stacks[s][1]);
            check(deep == calls[i].deep[s], what);
        }
        wm_runtime_free(rt);
    }
    wm_module_free(module);

    dir = opendir("test");
    for (struct dirent* e; dir && (e = readdir(dir));)
    {
        const size_t n = strlen(e->d_name);
        snprintf(what, sizeof(what), "test/%s", e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 5, ".wasm") || !(size = read_bytes(what)))
            continue;
        ++modules;
        if (!same_frames(size, &funcs))
            ++differ, printf("     %s\n", what);
    }
    if (dir)
        closedir(dir);
    snprintf(what, sizeof(what), "the same frame in both loops for %u functions of %u modules", funcs, modules);
    check(modules > 20 && funcs > modules && !differ, what);
    return summary();
}
