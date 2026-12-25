/*
 * wm_module_stack_need (decision 41): the stack and frames it gives for an
 * export are exactly what a runtime needs (4 bytes or a frame less traps),
 * and calls that can come back round, or go through a table the host can
 * fill, have no bound (-WM_ELIMIT).
 */
#include "test.h"
#include "loop.h"

static WmFunc* g_h;

/* env.h: the sum of its three arguments. */
static int host_h(WmRuntime* rt, void* context, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)context, (void)memory;
    slots[0] = slots[0] + slots[1] + slots[2];
    return 0;
}

static int resolve(void* context, const char* module, uint32_t module_length, const char* name, uint32_t name_length,
                   uint8_t kind, WmExtern* out)
{
    (void)context, (void)module, (void)module_length, (void)name, (void)name_length, (void)kind;
    out->kind = WM_EXTERN_FUNC;
    out->as.func = g_h;
    return 0;
}

static WmModule* load(const char* path, uint8_t* bytes, uint32_t room)
{
    FILE* file = fopen(path, "rb");
    uint32_t size = file ? (uint32_t)fread(bytes, 1, room, file) : 0;
    WmModule* module = NULL;
    if (file)
        fclose(file);
    return size && !wm_module_load(&module, NULL, bytes, size) ? module : NULL;
}

/* The export called with 3 on a runtime of that stack and frames: what wm_call returned. */
static int run(WmModule* module, const char* name, uint32_t stack_bytes, uint32_t frames)
{
    WmStore* store = test_store();
    WmRuntime* rt = wm_runtime_new(store, stack_bytes, frames);
    WmInstance* inst = NULL;
    uint32_t slots[1] = {3};
    int r = -9999;
    if (rt && !wm_instance_new(&inst, store, module, rt, resolve, NULL) && export_func(inst, name))
        r = wm_call(rt, export_func(inst, name), slots, slots);
    test_instance_free(inst);
    wm_runtime_free(rt);
    return r;
}

/* A bounded export: its numbers run it, 4 bytes or a frame less do not. */
static void bounded(WmModule* module, const char* name, uint32_t want_frames)
{
    char what[96];
    uint32_t stack_bytes = 0, frames = 0;
    int r = wm_module_stack_need(module, name, (uint32_t)strlen(name), &stack_bytes, &frames);
    snprintf(what, sizeof(what), "%s: bound (%u bytes, %u frames)", name, stack_bytes, frames);
    check(!r && frames == want_frames, what);
    if (r)
        return;
    snprintf(what, sizeof(what), "%s: runs in exactly that", name);
    check(run(module, name, stack_bytes, frames) == 0, what);
    /* With both loops at once a runtime has room for the one that needs more: the other's need is not exact then. */
    if (test_is_mixed())
        return;
    snprintf(what, sizeof(what), "%s: 4 bytes less traps", name);
    check(run(module, name, stack_bytes - 4, frames) < 0, what);
    if (frames)
    {
        snprintf(what, sizeof(what), "%s: a frame less traps", name);
        check(run(module, name, stack_bytes, frames - 1) < 0, what);
    }
}

static void unbounded(WmModule* module, const char* name)
{
    char what[96];
    uint32_t stack_bytes = 0, frames = 0;
    int r = wm_module_stack_need(module, name, (uint32_t)strlen(name), &stack_bytes, &frames);
    snprintf(what, sizeof(what), "%s: no bound (%s)", name, why(r));
    check(r == -WM_ELIMIT, what);
}

int main(void)
{
    static uint8_t closed[1024], open[1024];
    static const uint8_t i3[] = {WM_I32, WM_I32, WM_I32}, i1[] = {WM_I32};
    WmModule* module;
    WmModule* open_module;
    uint32_t stack_bytes, frames;
    g_h = wm_host_function_new(i3, 3, i1, 1, host_h, NULL);
    module = load("test/stack.wasm", closed, sizeof(closed));
    open_module = load("test/stack_open.wasm", open, sizeof(open));
    check(module && open_module, "modules load");
    if (!module || !open_module)
        return summary();
    bounded(module, "deep", 3);
    bounded(module, "host", 0);
    bounded(module, "ind", 2);
    bounded(module, "leaf", 1);
    unbounded(module, "rec");
    unbounded(module, "pair");
    unbounded(open_module, "ind");
    unbounded(open_module, "via");
    bounded(open_module, "direct", 1);
    check(wm_module_stack_need(module, "none", 4, &stack_bytes, &frames) < 0, "an unknown export");
    wm_module_free(module);
    wm_module_free(open_module);
    return summary();
}
