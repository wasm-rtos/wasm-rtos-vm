/*
 * Objects (decision 68): parts whose kind names methods (wm.h, WmObject),
 * and the object made of a .wasm instance's exports, whose methods are one
 * function: a call of the export bound to the method called. A method's
 * buffers (decision 69, letters b and B of its signature) are copied into
 * one area of the module's memory, which cabi_realloc grows, and B's back:
 * a B's bytes the method does not write stay as the caller had them. The
 * host's objects it passes (decision 70, h and H) are numbers in a table.
 */
#include "wm_internal.h"

#include <string.h>

/* At most what a signature has: 16 parameters, a result and its marks. */
#define SIGNATURE 24u

/*
 * The method's signature as its export's type: a buffer is an address and a length (ii), a handle a number (i).
 * Its buffers counted; the count of its buffers and handles returned, -1 when too long.
 */
static int export_signature(const char* signature, char out[SIGNATURE], uint32_t* buffers)
{
    uint32_t length = 0u;
    int walked = 0;
    *buffers = 0u;
    for (; *signature; ++signature)
    {
        int buffer = *signature == 'b' || *signature == 'B', handle = *signature == 'h' || *signature == 'H';
        if (length + 2u >= SIGNATURE)
            return -1;
        out[length++] = buffer || handle ? 'i' : *signature;
        if (buffer)
            out[length++] = 'i', ++*buffers;
        walked += buffer || handle;
    }
    out[length] = '\0';
    return walked;
}

/* A call run to its end: a stop is resumed at once (the runtime has no fuel to run out of). */
static int run(WmRuntime* runtime, WmFunc* func, const uint32_t* args, uint32_t* results)
{
    int status = wm_call(runtime, func, args, results);
    while (status > 0)
        status = wm_resume(runtime, results);
    return status;
}

/* The number of a host's object in the table: the one it has, or a free one, the table grown when full; 0 for NULL. */
static int64_t handle(WmWasmObject* object, const void* pointer)
{
    uint32_t free = object->handle_count, count = object->handle_count ? 2u * object->handle_count : 4u;
    const void** grown;
    if (!pointer)
        return 0;
    for (uint32_t i = object->handle_count; i-- > 0u;)
        if (object->handles[i] == pointer)
            return i + 1u;
        else if (!object->handles[i])
            free = i;
    if (free == object->handle_count)
    {
        if (!(grown = (const void**)wm_engine_realloc(wm_runtime_engine(object->runtime), (void*)object->handles,
                                                     count * sizeof(void*))))
            return E_MEMORY_IN(wm_runtime_engine(object->runtime));
        memset(grown + object->handle_count, 0, (count - object->handle_count) * sizeof(void*));
        object->handles = grown, object->handle_count = count;
    }
    object->handles[free] = pointer;
    return free + 1u;
}

/*
 * A method's arguments walked by its signature's parameters: the bytes its buffers take in the area (need), or
 * the export's cells made of them, each buffer's bytes copied into the area and each handle numbered (in), or
 * B's bytes copied back and H's numbers freed (out). A buffer is its place in the area and its length; its
 * place 8-aligned. Returns the count, or a negative error.
 */
enum
{
    NEED,
    IN,
    OUT
};
static int32_t walk(WmWasmObject* object, const char* at, const uint32_t* args, uint32_t* cells, int mode)
{
    uint32_t n = 0u, place = 0u;
    for (; *at != ')'; ++at)
    {
        uint32_t take = *at == 'I' || *at == 'F' ? 2u : 1u, length;
        int64_t number;
        int status = 0;
        if (*at == 'h' || *at == 'H')
        {
            if (mode == IN && (number = handle(object, wm_args_pointer(args))) < 0)
                return (int32_t)number;
            if (mode == IN)
                cells[n] = (uint32_t)number;
            if (mode == OUT && *at == 'H' && (number = handle(object, wm_args_pointer(args))) > 0)
                object->handles[number - 1] = NULL;
            n += 1u, args += WM_POINTER_CELLS;
            continue;
        }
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

/* A call's answer: its status when it failed, else its result as an int64_t (decision 68). */
static int64_t answer(const WmFunc* func, int status, const uint32_t out[2])
{
    const uint8_t *types, *results;
    uint32_t type_count, result_count;
    if (status < 0)
        return status;
    wm_func_type(func, &types, &type_count, &results, &result_count);
    if (!result_count)
        return 0;
    if (results[0] == WM_I32)
        return (int32_t)out[0];
    return results[0] == WM_F32 ? (int64_t)out[0] : (int64_t)((uint64_t)out[1] << 32 | out[0]);
}

static int64_t wasm_call(const WmObject* self, uint32_t method, const uint32_t* args)
{
    WmWasmObject* object = ((const WmWasmObject*)self)->self;
    const char* params = object->object.part->methods[method].signature + 2;
    uint32_t cells[16], out[2] = {0u, 0u};
    int32_t need;
    int status;

    /* Numbers alone: the caller's cells are the export's. */
    if (!(object->walked >> method & 1u))
        return answer(object->funcs[method], run(object->runtime, object->funcs[method], args, out), out);
    need = walk(object, params, args, NULL, NEED);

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
        (status = run(object->runtime, object->funcs[method], cells, out)) < 0)
        return status;
    return answer(object->funcs[method], walk(object, params, args, NULL, OUT), out);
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
        int walked = export_signature(kind->methods[i].signature, signature, &buffers);
        if (walked < 0)
            status = WM_FAIL_IN(engine, HOST_FUNCTION_SIGNATURE);
        else if (!(status = bind(engine, instance, kind->methods[i].name, signature, &object->funcs[i])) &&
                 object->funcs[i])
            object->calls[i] = wasm_call, any += buffers, object->walked |= (uint32_t)(walked > 0) << i;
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

void wm_object_wasm_free(WmWasmObject* object)
{
    wm_free((void*)object->handles);
    memset(object, 0, sizeof(*object));
}
