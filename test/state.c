/*
 * A state snapshot: a call stopped by fuel, its runtime, instance and
 * module freed but its memory kept, goes on in a new instance of the
 * module made with that memory, and ends as it would have.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test.h"
#include "loop.h"

static uint8_t g_image[1 << 16];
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

int main(int argc, char** argv)
{
    wm_paging_add();
    static uint8_t bytes[4096];
    FILE* f = fopen(argc > 1 ? argv[1] : "test/paged.wasm", "rb");
    uint32_t size = f ? (uint32_t)fread(bytes, 1, sizeof(bytes), f) : 0;
    WmModule* module = NULL;
    WmInstance* inst = NULL;
    WmRuntime* rt = wm_runtime_new(test_store(), 64u * 1024u, 100u);
    WmMemory* memory;
    uint32_t args[3] = {4, 0, 0}, whole = 0, result = 0, before, state_length;
    if (f)
        fclose(f);

    check(size && !wm_module_load(&module, NULL, bytes, size) && !wm_instance_new(&inst, test_store(), module, rt, NULL, NULL), "instantiate");
    if (!inst)
        return 1;
    check(wm_call(rt, export_func(inst, "grow"), (uint32_t[]){3, 0, 0}, &result) == 0 && result == 1, "grow to 4 pages");
    wm_call(rt, export_func(inst, "fill"), args, &result);
    check(wm_call(rt, export_func(inst, "sum"), args, &whole) == 0, "sum it whole");

    /* The same sum stopped half way, its state written without the memory. */
    wm_set_fuel(rt, 600);
    check(wm_call(rt, export_func(inst, "sum"), args, &result) == WM_STOP_FUEL, "a sum stopped by fuel");
    check(!wm_snapshot_write_state(rt, inst, put, NULL), "its state, without the 256 KiB memory");
    state_length = g_length;
    wm_memory_read(wm_instance_memory(inst), 65536, &before, 4);

    /* Everything goes but the memory, which is the store's. */
    memory = wm_instance_memory(inst);
    wm_instance_free(inst);
    check(memory != NULL && wm_store_memory(test_store(), 0) == memory, "the instance gone, its memory stays in the store");
    wm_runtime_free(rt);
    wm_module_free(module);
    module = NULL;
    inst = NULL;

    /* Back in a new instance of the module, with that memory. */
    rt = wm_runtime_new(test_store(), 64u * 1024u, 100u);
    check(!wm_module_load(&module, NULL, bytes, size) && !wm_instance_new_with_memory(&inst, test_store(), module, memory, NULL, NULL) &&
              wm_instance_memory(inst) == memory,
          "a new instance takes the memory");
    {
        uint32_t now = 0;
        wm_memory_read(memory, 65536, &now, 4);
        check(now == before, "its data segments are not written again");
    }
    check(!wm_snapshot_read(rt, inst, get, NULL), "the state loads");
    /* Written again before it goes on: the same bytes, so nothing it held was lost on the way back. */
    {
        static uint8_t first[sizeof(g_image)];
        memcpy(first, g_image, state_length);
        g_length = 0;
        check(!wm_snapshot_write_state(rt, inst, put, NULL) && (test_is_mixed() || (g_length == state_length &&
                                       memcmp(first, g_image, state_length) == 0)),
              /* From one loop to the other the dead slots of the innermost frame may be left out. */
              "written again right after it loads, the state is the same bytes");
    }
    wm_disable_fuel(rt);
    check(wm_resume(rt, &result) == 0 && result == whole, "the sum goes on and ends as it would have");

    /* A full snapshot of it still has the memory, and a state one needs it. */
    g_length = g_at = 0;
    wm_set_fuel(rt, 600);
    wm_call(rt, export_func(inst, "sum"), args, &result);
    check(!wm_snapshot_write(rt, inst, put, NULL) && g_length > state_length + 64u * 8u,
          "a full snapshot holds the memory (64 runs of it), a state one does not");

    wm_instance_free(inst);
    wm_module_free(module);
    wm_runtime_free(rt);
    return summary();
}
