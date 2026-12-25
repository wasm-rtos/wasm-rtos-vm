/*
 * Snapshots of linked instances (decision 23): a program and a library
 * that call each other, linked late, sharing a memory and a global of the
 * host's, with a host function in a table. A call stopped by fuel with
 * frames in both modules is saved from the program's instance, the whole
 * group is built again the same way, read back, and the call ends as it
 * would have. A group that is not the same is refused.
 */
#include <stdio.h>
#include <stdlib.h>
#include "test.h"
#include "loop.h"

#define N 300u
/* What run(N) gives: the sum of 2i for i below N, nine, and the last i tick stored. */
#define WHOLE (N * (N - 1u) + 9u + (N - 1u))

static uint8_t g_image[1 << 17];
static uint32_t g_length, g_at;

static int put(void* context, const void* data, uint32_t size)
{
    (void)context;
    if (g_length + size > sizeof(g_image))
        return wm_fail(WM_ENOMEM, WM_REASON_NONE) /* image too large */;
    memcpy(g_image + g_length, data, size);
    g_length += size;
    return 0;
}

static int get(void* context, void* data, uint32_t size)
{
    (void)context;
    if (g_at + size > g_length)
        return wm_fail(WM_EBADPROGRAM, WM_REASON_NONE) /* image too short */;
    memcpy(data, g_image + g_at, size);
    g_at += size;
    return 0;
}

static int host_nine(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)runtime, (void)user, (void)memory;
    slots[0] = 9u;
    return 0;
}

/* What a host gives the two modules: a memory, a global, a function; functions of the modules are linked after. */
typedef struct Host
{
    WmMemory* mem;
    WmGlobal* acc;
    WmFunc* nine;
    WmInstance* lib;
    WmInstance* prog;
} Host;

static int resolve(void* context, const char* module, uint32_t module_length, const char* name,
                        uint32_t name_length, uint8_t kind, WmExtern* out)
{
    Host* h = (Host*)context;
    (void)module, (void)module_length;
    out->kind = kind;
    if (kind == WM_EXTERN_MEMORY)
        out->as.memory = h->mem;
    else if (kind == WM_EXTERN_GLOBAL)
        out->as.global = h->acc;
    else if (name_length == 4 && !memcmp(name, "nine", 4))
        out->as.func = h->nine;
    return 0;
}

static uint32_t import_index(const WmModule* m, const char* name)
{
    WmExternType t;
    for (uint32_t i = 0; i < wm_module_imports(m, i, &t); ++i)
        if (t.kind == WM_EXTERN_FUNC && t.name_length == strlen(name) && !memcmp(t.name, name, t.name_length))
            return t.index;
    return 0xFFFFFFFFu;
}

/* The two instances, linked to each other: the same group every time. */
static int bind_group(Host* h)
{
    return !wm_instance_link_function(h->prog, import_index(h->prog->module, "work"), export_func(h->lib, "work")) &&
           !wm_instance_link_function(h->lib, import_index(h->lib->module, "tick"), export_func(h->prog, "tick"));
}

static int build(Host* h, WmStore* store, WmModule* lib, WmModule* prog, int link)
{
    memset(h, 0, sizeof(*h));
    h->mem = wm_memory_new(store, 1, 1, 16);
    h->acc = wm_global_new(store, WM_I32, 1, 0);
    h->nine = wm_host_function_new(NULL, 0, (const uint8_t[]){WM_I32}, 1, host_nine, NULL);
    if (wm_instance_new(&h->lib, store, lib, NULL, resolve, h) || wm_instance_new(&h->prog, store, prog, NULL, resolve, h))
        return 0;
    return !link || bind_group(h);
}

static void unbuild(Host* h)
{
    wm_instance_free(h->prog);
    wm_instance_free(h->lib);
    wm_host_function_free(h->nine);
    wm_global_free(h->acc);
    wm_memory_free(h->mem);
}

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = (uint32_t)fread(bytes, 1, 4096 - 16, file);
    fclose(file);
    return bytes;
}

#if WM_STORE_BYTES
static void execution_owners(const uint8_t* lib_bytes, uint32_t lib_size, const uint8_t* prog_bytes, uint32_t prog_size)
{
    WmEngine other = {0};
    test_give_loop(&other);
    WmStore* first_store = wm_store_new(NULL);
    WmStore* second_store = wm_store_new_in(&other, NULL);
    WmModule *first_lib = NULL, *first_prog = NULL, *second_lib = NULL, *second_prog = NULL;
    Host first = {0}, second = {0}, restored = {0};
    uint32_t count = N, result;
#if WM_HAS_MMU
    check(!wm_part_attach_in(&other, &wm_paging), "the alternate engine attaches paging");
#endif
    WmRuntime* a = first_store ? wm_runtime_new(first_store, 64 * 1024, 100) : NULL;
    WmRuntime* b = second_store ? wm_runtime_new(second_store, 64 * 1024, 100) : NULL;
    WmRuntime* again = second_store ? wm_runtime_new(second_store, 64 * 1024, 100) : NULL;
    int built = a && b && again &&
        !wm_module_load(&first_lib, first_store, lib_bytes, lib_size) &&
        !wm_module_load(&first_prog, first_store, prog_bytes, prog_size) &&
        !wm_module_load(&second_lib, second_store, lib_bytes, lib_size) &&
        !wm_module_load(&second_prog, second_store, prog_bytes, prog_size) &&
        build(&first, first_store, first_lib, first_prog, 1) &&
        build(&second, second_store, second_lib, second_prog, 0);
    check(built, "both engines instantiate their own program and library");
    if (built)
    {
        Host foreign = {.mem = first.mem, .acc = second.acc, .nine = second.nine};
        check(wm_instance_new(&foreign.lib, second_store, second_lib, NULL, resolve, &foreign) == -WM_EUNLINKABLE &&
              !foreign.lib, "an engine cannot import another engine's memory");
        check(wm_instance_link_function(second.prog, import_index(second_prog, "work"),
                                        export_func(first.lib, "work")) == -WM_EUNLINKABLE &&
              bind_group(&second), "late linking rejects a foreign guest function and accepts a local one");
        WmFunc* run_a = export_func(first.prog, "run");
        WmFunc* run_b = export_func(second.prog, "run");
        wm_set_fuel(a, 333);
        wm_set_fuel(b, 777);
        check(wm_call(a, run_a, &count, &result) == WM_STOP_FUEL &&
              wm_call(b, run_b, &count, &result) == WM_STOP_FUEL &&
              wm_frames(a, NULL, 0) > 1 && wm_frames(b, NULL, 0) > 1,
              "both engines pause within linked guest modules");
        check(wm_call(a, run_b, &count, &result) == -WM_EUNSUPPORTED &&
              wm_call(b, run_a, &count, &result) == -WM_EUNSUPPORTED,
              "foreign entry calls are refused while both runtimes remain suspended");
        g_length = g_at = 0;
        int saved = !wm_snapshot_write(b, second.prog, put, NULL);
        check(saved, "the alternate engine writes a snapshot of its suspended call");
        wm_set_fuel(a, WM_NONE);
        wm_set_fuel(b, WM_NONE);
        check(!wm_resume(a, &result) && result == WHOLE &&
              !wm_resume(b, &result) && result == WHOLE,
              "both runtimes resume independently to the expected result");
        wm_set_fuel(again, WM_NONE);
        check(saved && build(&restored, second_store, second_lib, second_prog, 1) &&
              !wm_snapshot_read(again, restored.prog, get, NULL) &&
              !wm_resume(again, &result) && result == WHOLE && g_at == g_length,
              "the alternate engine restores and resumes its snapshot");
        g_at = 0;
        check(saved && !wm_snapshot_read(a, first.prog, get, NULL) &&
              !wm_resume(a, &result) && result == WHOLE && g_at == g_length,
              "the default engine resumes a snapshot made by the alternate engine");
    }
    unbuild(&restored);
    unbuild(&second);
    unbuild(&first);
    wm_store_free(second_store);
    wm_store_free(first_store);
    wm_parts_detach_all_in(&other);
}
#endif

/*
 * The program and the library each in the tape or in place, stopped anywhere and gone on with after the group was built again with each of
 * them in the one or the other: 16 ways.
 */
static void across_loops(const uint8_t* lib_bytes, uint32_t lib_size, const uint8_t* prog_bytes, uint32_t prog_size)
{
    static const WmPart* const loops[2] = {&wm_loop_tape, &wm_loop_place};
    WmModule *lib[2] = {NULL, NULL}, *prog[2] = {NULL, NULL};
    uint32_t right = 0, all = 0;
    for (int i = 0; i < 2; ++i)
    {
        test_set_loop(loops[i]);
        check(!wm_module_load(&lib[i], NULL, lib_bytes, lib_size) && !wm_module_load(&prog[i], NULL, prog_bytes, prog_size), "both in one loop");
    }
    test_set_loop(test_loop);
    for (uint32_t way = 0; way < 16u; ++way)
        for (uint32_t fuel = 1; fuel < 4000u; fuel += fuel < 60u ? 1u : 211u, ++all)
        {
            Host h;
            uint32_t result = 0;
            WmRuntime* rt = wm_runtime_new(test_store(), 64 * 1024, 100);
            int ok = build(&h, test_store(), lib[way & 1u], prog[way >> 1 & 1u], 1);
            g_length = g_at = 0;
            wm_set_fuel(rt, fuel);
            ok = ok && wm_call(rt, export_func(h.prog, "run"), (uint32_t[]){N}, &result) == WM_STOP_FUEL && !wm_snapshot_write(rt, h.prog, put, NULL);
            unbuild(&h);
            wm_runtime_free(rt);
            rt = wm_runtime_new(test_store(), 64 * 1024, 100);
            ok = build(&h, test_store(), lib[way >> 2 & 1u], prog[way >> 3 & 1u], 1) && ok && !wm_snapshot_read(rt, h.prog, get, NULL);
            wm_set_fuel(rt, 0xFFFFFFFFu);
            right += ok && !wm_resume(rt, &result) && result == WHOLE;
            unbuild(&h);
            wm_runtime_free(rt);
        }
    printf("%u of %u\n", right, all);
    check(right == all, "a program and its library go from any loops to any, stopped anywhere");
    for (int i = 0; i < 2; ++i)
        wm_module_free(lib[i]), wm_module_free(prog[i]);
}

int main(void)
{
    wm_paging_add();
    static const uint32_t fuels[] = {7, 50, 333, 1001, 2500};
    uint32_t lib_size, prog_size, result = 0;
    uint8_t* lib_bytes = load("test/group_lib.wasm", &lib_size);
    uint8_t* prog_bytes = load("test/group_prog.wasm", &prog_size);
    WmModule *lib = NULL, *prog = NULL, *other = NULL;
    WmRuntime* rt = wm_runtime_new(test_store(), 64 * 1024, 100);
    Host h;
    int ok = 1;
    char what[96];

#if WM_STORE_BYTES
    execution_owners(lib_bytes, lib_size, prog_bytes, prog_size);
#endif
    across_loops(lib_bytes, lib_size, prog_bytes, prog_size);
    check(!wm_module_load(&lib, NULL, lib_bytes, lib_size) && !wm_module_load(&prog, NULL, prog_bytes, prog_size),
          "a library and a program");
    check(build(&h, test_store(), lib, prog, 1) && !wm_call(rt, export_func(h.prog, "run"), (uint32_t[]){N}, &result) &&
              result == WHOLE,
          "linked to each other, run gives what it should without stopping");
    unbuild(&h);

    for (uint32_t k = 0; k < sizeof(fuels) / sizeof(fuels[0]); ++k)
    {
        WmRuntime* again = wm_runtime_new(test_store(), 64 * 1024, 100);
        int r;
        g_length = g_at = 0;
        ok = build(&h, test_store(), lib, prog, 1);
        wm_set_fuel(rt, fuels[k]);
        r = wm_call(rt, export_func(h.prog, "run"), (uint32_t[]){N}, &result);
        snprintf(what, sizeof what, "fuel %u: stopped with frames in both modules, saved from the program", fuels[k]);
        check(ok && r == WM_STOP_FUEL && !wm_snapshot_write(rt, h.prog, put, NULL), what);
        unbuild(&h);
        wm_runtime_free(rt);
        rt = again;
        ok = build(&h, test_store(), lib, prog, 1) && !wm_snapshot_read(rt, h.prog, get, NULL);
        wm_set_fuel(rt, 0xFFFFFFFFu);
        snprintf(what, sizeof what, "fuel %u: the group built again, read, and the call ends as it would have", fuels[k]);
        check(ok && wm_resume(rt, &result) == 0 && result == WHOLE && g_at == g_length, what);
        unbuild(&h);
    }

    /* Not the same group. */
    g_length = g_at = 0;
    build(&h, test_store(), lib, prog, 1);
    wm_set_fuel(rt, 333);
    wm_call(rt, export_func(h.prog, "run"), (uint32_t[]){N}, &result);
    check(!wm_snapshot_write(rt, h.prog, put, NULL), "saved once more, for the groups that differ");
    wm_set_fuel(rt, 0xFFFFFFFFu);
    check(!wm_resume(rt, &result) && result == WHOLE, "and goes on after it was saved");
    unbuild(&h);
    check(build(&h, test_store(), lib, prog, 0) && wm_snapshot_read(rt, h.prog, get, NULL) == -WM_EMISMATCH,
          "the program alone, its library not linked: refused");
    unbuild(&h);
    /* The library with one byte more (a custom section at its end): another module, another hash. */
    lib_bytes[lib_size] = 0, lib_bytes[lib_size + 1] = 1, lib_bytes[lib_size + 2] = 0;
    g_at = 0;
    check(!wm_module_load(&other, NULL, lib_bytes, lib_size + 3) && build(&h, test_store(), other, prog, 1) &&
              wm_snapshot_read(rt, h.prog, get, NULL) == -WM_EMISMATCH,
          "a library that is not the one saved: refused");
    unbuild(&h);
    g_at = 0;
    check(build(&h, test_store(), lib, prog, 1) && !wm_snapshot_read(rt, h.prog, get, NULL) && !wm_resume(rt, &result) &&
              result == WHOLE,
          "and the right group still reads it after the refusals");
    unbuild(&h);

    wm_module_free(other);
    wm_module_free(prog);
    wm_module_free(lib);
    wm_runtime_free(rt);
    free(lib_bytes);
    free(prog_bytes);
    return summary();
}
