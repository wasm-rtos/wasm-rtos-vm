/*
 * Objects (decision 68): parts whose kind names methods (wm.h, WmObject),
 * and the object made of a .wasm instance's exports, whose methods are one
 * function: a call of the export bound to the method called.
 */
#include "wm_internal.h"

#include <string.h>

static int64_t wasm_call(const WmObject* self, uint32_t method, const uint32_t* args)
{
    const WmWasmObject* object = (const WmWasmObject*)self;
    const uint8_t *params, *results;
    uint32_t param_count, result_count, cells[2] = {0u, 0u};
    int status = wm_call(object->runtime, object->funcs[method], args, cells);

    /* A stop: the call goes on at once and runs to its end (the runtime has no fuel to run out of). */
    while (status > 0)
        status = wm_resume(object->runtime, cells);
    if (status < 0)
        return status;
    wm_func_type(object->funcs[method], &params, &param_count, &results, &result_count);
    if (!result_count)
        return 0;
    if (results[0] == WM_I32)
        return (int32_t)cells[0];
    return results[0] == WM_F32 ? (int64_t)cells[0] : (int64_t)((uint64_t)cells[1] << 32 | cells[0]);
}

/* The export a method binds to: of instance, by the method's name, of its signature; *out NULL for none. */
static int bind(WmEngine* engine, WmInstance* instance, const WmMethod* method, WmFunc** out)
{
    uint8_t params[16], result = 0u;
    uint32_t param_count = 0u, result_count = 0u, has_count = 0u, has_result_count = 0u;
    const uint8_t *has = NULL, *has_result = NULL;
    const WmExport* export;
    WmFunc* func;

    if (wm_signature(method->signature, params, &param_count, &result, &result_count))
        return WM_FAIL_IN(engine, HOST_FUNCTION_SIGNATURE);
    if (!(export = wm_instance_find_export(instance, method->name, (uint32_t)strlen(method->name))))
        return 0;
    if (export->kind != WM_EXTERN_FUNC)
        return WM_FAIL_IN(engine, OBJECT_EXPORT_TYPE);
    if (!(func = wm_instance_func(instance, export->index)))
        return E_MEMORY_IN(engine);
    wm_func_type(func, &has, &has_count, &has_result, &has_result_count);
    if (has_count != param_count || has_result_count != result_count || memcmp(has, params, param_count) != 0 ||
        (result_count && has_result[0] != result))
        return WM_FAIL_IN(engine, OBJECT_EXPORT_TYPE);
    *out = func;
    return 0;
}

int wm_object_wasm(WmWasmObject* object, const WmPartKind* kind, WmInstance* instance, WmRuntime* runtime)
{
    WmEngine* engine = wm_engine_of_store(instance->owned.store);
    int status = 0;

    memset(object, 0, sizeof(*object));
    if (!kind->method_count || kind->method_count > WM_OBJECT_METHODS)
        return WM_FAIL_IN(engine, OBJECT_METHODS);
    if (wm_is_fuel_enabled(runtime))
        return WM_FAIL_IN(engine, OBJECT_RUNTIME_FUEL);
    for (uint32_t i = 0u; i < kind->method_count && !status; ++i)
        if (!(status = bind(engine, instance, &kind->methods[i], &object->funcs[i])) && object->funcs[i])
            object->calls[i] = wasm_call;
    if (status)
    {
        memset(object, 0, sizeof(*object));
        return status;
    }
    object->object.part = kind;
    object->object.calls = object->calls;
    object->runtime = runtime;
    return 0;
}
