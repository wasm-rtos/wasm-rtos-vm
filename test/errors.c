/*
 * Errors kept by their engine (decision 37): a failure keeps its reason in
 * the engine whose objects failed, so two engines keep their own reasons,
 * the default engine's wm_last_reason() answering as before. Traps of the
 * numeric helpers, of memory and of loading; a host function that calls
 * the other engine and then fails, by its return or by wm_trap; a host
 * function's own negative results passed through as they are; a failed
 * attach rolled back on one engine, its reason kept there.
 */
#include <limits.h>
#include <stdlib.h>
#include "test.h"

/* A reason no step below gives, set in the default engine to see that nothing touches it. */
#define UNTOUCHED WM_REASON_PART_STAYS

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = file ? (uint32_t)fread(bytes, 1, 4096, file) : 0;
    if (file)
        fclose(file);
    return bytes;
}

typedef struct
{
    const WmPartKind* kind;
} TestPart;

/* The same, failing as a brick without an engine does: in the default engine. */
static int legacy_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    return wm_fail(WM_EIO, WM_REASON_HOST_FUNCTION_SIGNATURE);
}

static const WmPartKind legacy_kind = {.name = "legacy", .attach = legacy_attach};
static const TestPart legacy = {&legacy_kind};

static void default_engine(void)
{
    static const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    WmModule* module = NULL;
    check(wm_module_load(&module, test_store(), junk, sizeof(junk)) < 0 && wm_last_reason() == WM_REASON_MAGIC_HEADER &&
              wm_last_reason_in(&wm_engine) == WM_REASON_MAGIC_HEADER,
          "the default engine's failure is wm_last_reason(), as before");
    const WmPart* parts[] = {&legacy.kind};
    check(wm_parts_attach(parts, 1) == -WM_EIO && wm_last_reason() == WM_REASON_HOST_FUNCTION_SIGNATURE &&
              wm_part_failed() == &legacy.kind,
          "a part failing with wm_fail fails in the default engine");
}

#if WM_STORE_BYTES
/* ---- Parts on an engine: one attaches another and fails as it detaches; one fails to attach ------------------- */

static int g_inner_attached, g_outer_attached;

static int inner_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    ++g_inner_attached;
    return 0;
}

static int inner_detach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    --g_inner_attached;
    return 0;
}

static const WmPartKind inner_kind = {.name = "inner", .attach = inner_attach, .detach = inner_detach};
static const TestPart inner = {&inner_kind};

/* Attaches inner through the public entry, as a callback may; detaching, fails with a reason of its own. */
static int outer_attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    ++g_outer_attached;
    return wm_part_attach_in(engine, &inner.kind);
}

static int outer_detach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    --g_outer_attached;
    return wm_fail_in(engine, WM_EINVAL, WM_REASON_PART_NOT_ALONE);
}

static int failing_attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    return wm_fail_in(engine, WM_EIO, WM_REASON_HOST_FUNCTION_SIGNATURE);
}

static const WmPartKind outer_kind = {.name = "outer", .attach = outer_attach, .detach = outer_detach};
static const WmPartKind failing_kind = {.name = "failing", .attach = failing_attach};
static const TestPart outer = {&outer_kind};
static const TestPart failing = {&failing_kind};

/* ---- Two engines, each with a store, the module, its instance and a runtime ----------------------------------- */

typedef struct Side
{
    WmEngine engine;
    WmStore* store;
    WmModule* module;
    WmInstance* inst;
    WmRuntime* rt;
    WmFunc* hook;
} Side;

/* What the hook does: return g_hook_result, or fail after calling the other side (1: by its return, 2: by wm_trap). */
static int g_hook_mode;
static int g_hook_result;
static Side* g_other;

static int call(Side* side, const char* name, const uint32_t* args, uint32_t* result)
{
    WmFunc* f = export_func(side->inst, name);
    return f ? wm_call(side->rt, f, args, result) : -9999;
}

static int hook(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    Side* own = (Side*)user;
    uint32_t args[2] = {1, 0};
    uint32_t result;
    (void)memory;
    slots[0] = 0;
    if (g_hook_mode == 1)
    {
        (void)call(g_other, "div", args, &result);
        return wm_fail_in(&own->engine, WM_ETRAPPED, WM_REASON_UNLINKED_IMPORT);
    }
    if (g_hook_mode == 2)
    {
        args[0] = 0xFFFFFFF0u;
        (void)wm_fail_in(&own->engine, WM_ETRAPPED, WM_REASON_EXIT);
        (void)wm_trap(rt, -WM_ETRAPPED);
        /* The other engine fails after the trap was asked for: the trap keeps its own reason. */
        (void)call(g_other, "load", args, &result);
        return 0;
    }
    return g_hook_result;
}

static int resolve(void* context, const char* module, uint32_t module_length, const char* name, uint32_t name_length,
                   uint8_t kind, WmExtern* out)
{
    (void)module, (void)module_length, (void)name, (void)name_length;
    out->kind = kind;
    out->as.func = ((Side*)context)->hook;
    return 0;
}

static int side_make(Side* side, const uint8_t* bytes, uint32_t size)
{
    static const uint8_t i32[1] = {WM_I32};
    memset(side, 0, sizeof(*side));
    return (side->store = wm_store_new_in(&side->engine, NULL)) &&
           (side->hook = wm_host_function_new_in(&side->engine, NULL, 0, i32, 1, hook, side)) &&
           (side->rt = wm_runtime_new(side->store, 4096, 64)) &&
           !wm_module_load(&side->module, side->store, bytes, size) &&
           !wm_instance_new(&side->inst, side->store, side->module, side->rt, resolve, side);
}

static void side_free(Side* side)
{
    wm_store_free(side->store);
    wm_host_function_free_in(&side->engine, side->hook);
    wm_parts_detach_all_in(&side->engine);
}

static void two_engines(const uint8_t* bytes, uint32_t size)
{
    static const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    Side* first = (Side*)calloc(1, sizeof(Side));
    Side* second = (Side*)calloc(1, sizeof(Side));
    uint32_t args[2], result;
    WmModule* module = NULL;
    int made = first && second && side_make(first, bytes, size) && side_make(second, bytes, size);
    check(made, "two engines each load and instantiate the module");
    if (!made)
        goto done;
#if WM_PREDECODE
    /* The first runs its functions in the register loop, the second in place. */
    check(!wm_fast_add_in(&first->engine), "the first engine runs the register loop");
#endif
    (void)wm_fail(WM_EINVAL, UNTOUCHED);

    /* Traps: the numeric helpers' (their reason taken by the runtime's loop), memory's, loading's. */
    args[0] = 1, args[1] = 0;
    check(call(first, "div", args, &result) == -WM_ETRAPPED &&
              wm_last_reason_in(&first->engine) == WM_REASON_INTEGER_DIVIDE_BY_ZERO,
          "a division by zero is kept by the first engine");
    args[0] = 0xFFFFFFF0u;
    check(call(second, "load", args, &result) == -WM_ETRAPPED &&
              wm_last_reason_in(&second->engine) == WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS &&
              wm_last_reason_in(&first->engine) == WM_REASON_INTEGER_DIVIDE_BY_ZERO,
          "an access out of bounds in the second leaves the first's reason");
    args[0] = 0x80000000u, args[1] = 0xFFFFFFFFu;
    check(call(second, "div", args, &result) == -WM_ETRAPPED &&
              wm_last_reason_in(&second->engine) == WM_REASON_INTEGER_OVERFLOW &&
              wm_last_reason_in(&first->engine) == WM_REASON_INTEGER_DIVIDE_BY_ZERO,
          "an overflow in the second loop in place stays the second's");
    args[0] = 0x7FC00000u; /* NaN */
    check(call(first, "trunc", args, &result) == -WM_ETRAPPED &&
              wm_last_reason_in(&first->engine) == WM_REASON_INVALID_CONVERSION_TO_INTEGER &&
              wm_last_reason_in(&second->engine) == WM_REASON_INTEGER_OVERFLOW,
          "a float conversion's trap is kept by the first engine");
    check(wm_module_load(&module, second->store, junk, sizeof(junk)) < 0 &&
              wm_last_reason_in(&second->engine) == WM_REASON_MAGIC_HEADER &&
              wm_last_reason_in(&first->engine) == WM_REASON_INVALID_CONVERSION_TO_INTEGER,
          "a module refused in the second engine's store fails there");
    check(wm_last_reason() == UNTOUCHED, "nothing above touched the default engine's reason");

    /* A host function calls the other engine, which fails, then fails itself. */
    g_hook_mode = 1, g_other = second;
    check(call(first, "hook", NULL, &result) == -WM_ETRAPPED &&
              wm_last_reason_in(&first->engine) == WM_REASON_UNLINKED_IMPORT &&
              wm_last_reason_in(&second->engine) == WM_REASON_INTEGER_DIVIDE_BY_ZERO,
          "a nested call's failure stays in its engine and the host function's in the caller's");
    g_hook_mode = 2, g_other = first;
    check(call(second, "hook", NULL, &result) == -WM_ETRAPPED &&
              wm_last_reason_in(&second->engine) == WM_REASON_EXIT &&
              wm_last_reason_in(&first->engine) == WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS,
          "a trap asked for with wm_trap keeps its reason across a failed call of the other engine");
    check(wm_last_reason() == UNTOUCHED, "the nested calls left the default engine's reason");

    /* A host function's own results, however negative, come back as they are and set no reason. */
    g_hook_mode = 0;
    g_hook_result = -1000;
    check(call(first, "hook", NULL, &result) == -1000 &&
              wm_last_reason_in(&first->engine) == WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS,
          "a host function's -1000 passes through the register loop untouched");
    check(call(second, "hook", NULL, &result) == -1000 && wm_last_reason_in(&second->engine) == WM_REASON_EXIT,
          "a host function's -1000 passes through the loop in place untouched");
    g_hook_result = INT_MIN;
    check(call(first, "hook", NULL, &result) == INT_MIN && call(second, "hook", NULL, &result) == INT_MIN &&
              wm_last_reason_in(&first->engine) == WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS &&
              wm_last_reason_in(&second->engine) == WM_REASON_EXIT,
          "a host function's INT_MIN passes through both loops untouched");
    g_hook_result = 0;

    /* A failed attach on the second engine: what it attached, nested too, goes; the first failure's reason stays. */
    {
        const WmPart* parts[] = {&outer.kind, &failing.kind};
        check(wm_parts_attach_in(&second->engine, parts, 2) == -WM_EIO &&
                  wm_last_reason_in(&second->engine) == WM_REASON_HOST_FUNCTION_SIGNATURE &&
                  second->engine.parts.failed == &failing.kind,
              "a failed attach keeps the failing part's reason in its engine through the rollback");
        check(!g_outer_attached && !g_inner_attached, "the rollback detached the part and the one it attached");
        check(wm_last_reason_in(&first->engine) == WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS &&
                  wm_last_reason() == UNTOUCHED,
              "the rollback left the other engines' reasons");
    }

done:
    if (first)
        side_free(first);
    if (second)
        side_free(second);
    free(first);
    free(second);
}
#endif

int main(void)
{
    uint32_t size;
    uint8_t* bytes = load("test/errors.wasm", &size);
    check(size > 0, "test/errors.wasm read");
    default_engine();
#if WM_STORE_BYTES
    two_engines(bytes, size);
#endif
    free(bytes);
    return summary();
}
