/*
 * Objects (decision 68): parts whose kind names methods (wm.h, WmObject),
 * and the object made of a .wasm instance's exports, whose methods are one
 * function: a call of the export bound to the method called. A method's
 * buffers (decision 69, letters b and B of its signature) are copied into
 * one area of the module's memory, which cabi_realloc grows, and B's back:
 * a B's bytes the method does not write stay as the caller had them.
 */
#include "wm_internal.h"

#include <string.h>

/* At most what a signature has: 16 parameters, a result and its marks. */
#define SIGNATURE 24u

/* The method's signature as its export's type: a buffer is an address and a length (ii). */
static int export_signature(const char* signature, char out[SIGNATURE], uint32_t* buffers)
{
    uint32_t length = 0u;
    *buffers = 0u;
    for (; *signature; ++signature)
    {
        int buffer = *signature == 'b' || *signature == 'B';
        if (length + 2u >= SIGNATURE)
            return -1;
        out[length++] = buffer ? 'i' : *signature;
        if (buffer)
            out[length++] = 'i', ++*buffers;
    }
    out[length] = '\0';
    return 0;
}

/* A call run to its end: a stop is resumed at once (the runtime has no fuel to run out of). */
static int run(WmRuntime* runtime, WmFunc* func, const uint32_t* args, uint32_t* results)
{
    int status = wm_call(runtime, func, args, results);
    while (status > 0)
        status = wm_resume(runtime, results);
    return status;
}

/*
 * A method's arguments walked by its signature's parameters: the bytes its buffers take in the area (need), or
 * the export's cells made of them, each buffer's bytes copied into the area (in), or B's bytes copied back
 * (out). A buffer is its place in the area and its length; its place 8-aligned. Returns the count, or a
 * negative error.
 */
enum
{
    NEED,
    IN,
    OUT
};
static int32_t walk(const WmWasmObject* object, const char* at, const uint32_t* args, uint32_t* cells, int mode)
{
    uint32_t n = 0u, place = 0u;
    for (; *at != ')'; ++at)
    {
        uint32_t take = *at == 'I' || *at == 'F' ? 2u : 1u, length;
        int status = 0;
        if (*at != 'b' && *at != 'B')
        {
            for (uint32_t i = 0u; mode == IN && i < take; ++i)
                cells[n + i] = args[i];
            n += take, args += take;
            continue;
        }
        length = args[WM_POINTER_CELLS];
        if (mode == IN && length)
            status = wm_memory_write(object->memory, object->area + place, wm_args_pointer(args), length);
        if (mode == OUT && *at == 'B' && length)
            status = wm_memory_read(object->memory, object->area + place, wm_args_pointer(args), length);
        if (status < 0)
            return status;
        if (mode == IN)
            cells[n] = object->area + place, cells[n + 1u] = length;
        n += 2u, place += (length + 7u) & ~7u, args += WM_POINTER_CELLS + 1u;
    }
    return (int32_t)(mode == NEED ? place : n);
}

static int64_t wasm_call(const WmObject* self, uint32_t method, const uint32_t* args)
{
    WmWasmObject* object = ((const WmWasmObject*)self)->self;
    const char* params = object->object.part->methods[method].signature + 2;
    const uint8_t *types, *results;
    uint32_t type_count, result_count, cells[16], out[2] = {0u, 0u};
    int32_t need = walk(object, params, args, NULL, NEED);
    int status;

    /* The area: grown through the module's cabi_realloc when this call's buffers do not fit. */
    if ((uint32_t)need > object->area_bytes)
    {
        uint32_t grow[4] = {object->area, object->area_bytes, 8u, (uint32_t)need};
        if ((status = run(object->runtime, object->realloc, grow, out)) < 0)
            return status;
        if (!out[0])
            return WM_FAIL_IN(wm_runtime_engine(object->runtime), OBJECT_AREA);
        object->area = out[0], object->area_bytes = (uint32_t)need;
    }
    /* A B's bytes go in too: what the method does not write stays as the caller had it, as with a native one. */
    if ((status = walk(object, params, args, cells, IN)) < 0 ||
        (status = run(object->runtime, object->funcs[method], cells, out)) < 0 ||
        (status = walk(object, params, args, NULL, OUT)) < 0)
        return status;
    wm_func_type(object->funcs[method], &types, &type_count, &results, &result_count);
    if (!result_count)
        return 0;
    if (results[0] == WM_I32)
        return (int32_t)out[0];
    return results[0] == WM_F32 ? (int64_t)out[0] : (int64_t)((uint64_t)out[1] << 32 | out[0]);
}

/* The export named name of instance, of signature; *out NULL for none. */
static int bind(WmEngine* engine, WmInstance* instance, const char* name, const char* signature, WmFunc** out)
{
    uint8_t params[16], result = 0u;
    uint32_t param_count = 0u, result_count = 0u, has_count = 0u, has_result_count = 0u;
    const uint8_t *has = NULL, *has_result = NULL;
    const WmExport* export;
    WmFunc* func;

    if (wm_signature(signature, params, &param_count, &result, &result_count))
        return WM_FAIL_IN(engine, HOST_FUNCTION_SIGNATURE);
    if (!(export = wm_instance_find_export(instance, name, (uint32_t)strlen(name))))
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
    uint32_t buffers = 0u, any = 0u;
    char signature[SIGNATURE];
    int status = 0;

    memset(object, 0, sizeof(*object));
    if (!kind->method_count || kind->method_count > WM_OBJECT_METHODS)
        return WM_FAIL_IN(engine, OBJECT_METHODS);
    if (wm_is_fuel_enabled(runtime))
        return WM_FAIL_IN(engine, OBJECT_RUNTIME_FUEL);
    for (uint32_t i = 0u; i < kind->method_count && !status; ++i)
    {
        if (export_signature(kind->methods[i].signature, signature, &buffers))
            status = WM_FAIL_IN(engine, HOST_FUNCTION_SIGNATURE);
        else if (!(status = bind(engine, instance, kind->methods[i].name, signature, &object->funcs[i])) &&
                 object->funcs[i])
            object->calls[i] = wasm_call, any += buffers;
    }
    /* Buffers need the module's memory and its cabi_realloc. */
    if (!status && any &&
        (!(object->memory = wm_instance_memory(instance)) ||
         (status = bind(engine, instance, "cabi_realloc", "i(iiii)", &object->realloc)) || !object->realloc))
        status = status ? status : WM_FAIL_IN(engine, OBJECT_NO_REALLOC);
    if (status)
    {
        memset(object, 0, sizeof(*object));
        return status;
    }
    object->object.part = kind;
    object->object.calls = object->calls;
    object->self = object;
    object->runtime = runtime;
    return 0;
}
