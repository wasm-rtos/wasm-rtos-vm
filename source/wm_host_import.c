/*
 * Host imports (decision 35): tables of functions programs may import,
 * attached as parts and asked in that order; each function made once from
 * its signature and shared by every module; a resolver that links by them.
 */
#include "wm_internal.h"

#include <string.h>

/* The tables attached, in order. */
typedef struct WmTableNode
{
    const WmHostImports* table;
    struct WmTableNode* next;
} WmTableNode;

/*
 * A function made for a signature and a host function: the engine's, kept
 * while any table is attached. The signature is copied: a caller may build
 * it on its stack (the kernel does, for calls it does not have).
 */
typedef struct WmShared
{
    WmHostFunction function;
    WmFunc* func;
    struct WmShared* next;
    char signature[];
} WmShared;

static uint8_t signature_type(char letter)
{
    switch (letter)
    {
        case 'i':
        case '*':
            return WM_I32;
        case 'I':
            return WM_I64;
        case 'f':
            return WM_F32;
        case 'F':
            return WM_F64;
        default:
            return 0u;
    }
}

int wm_signature(const char* signature, uint8_t params[16], uint32_t* param_count, uint8_t* result,
                 uint32_t* result_count)
{
    const char* at = signature;
    *param_count = 0u;
    *result_count = 0u;
    if (*at != 'v')
    {
        if ((*result = signature_type(*at)) == 0u)
            return -1;
        *result_count = 1u;
    }
    if (*++at != '(')
        return -1;
    for (++at; *at != ')'; ++at)
    {
        if (*param_count == 16u || signature_type(*at) == 0u)
            return -1;
        params[(*param_count)++] = signature_type(*at);
    }
    return 0;
}

int wm_module_import_signature(const WmModule* module, const char* name, char signature[24])
{
    static const char letters[] = {'i', 'I', 'f', 'F'};
    const uint8_t *params = NULL, *results = NULL;
    uint32_t param_count = 0u, result_count = 0u, length = 0u;
    if (!module || !wm_module_import_type(module, name, &params, &param_count, &results, &result_count) ||
        param_count + 4u > 24u || result_count > 1u)
        return 0;
    for (uint32_t i = 0; i < param_count + result_count; ++i)
    {
        uint8_t type = i < result_count ? results[i] : params[i - result_count];
        if (type != WM_I32 && type != WM_I64 && type != WM_F32 && type != WM_F64)
            return 0;
    }
    signature[length++] = result_count ? letters[WM_I32 - results[0]] : 'v';
    signature[length++] = '(';
    for (uint32_t i = 0; i < param_count; ++i)
        signature[length++] = letters[WM_I32 - params[i]];
    signature[length++] = ')';
    signature[length] = '\0';
    return 1;
}

int wm_host_function_shared_in(WmEngine* engine, const char* signature, WmHostFunction function, WmFunc** out)
{
    WmShared* node;
    uint8_t params[16];
    uint8_t result = 0;
    uint32_t param_count = 0u;
    uint32_t result_count = 0u;
    *out = NULL;
    for (node = engine->imports.shared; node; node = node->next)
        if (node->function == function && strcmp(node->signature, signature) == 0)
        {
            *out = node->func;
            return 0;
        }
    if (wm_signature(signature, params, &param_count, &result, &result_count) != 0)
    {
        engine->last_reason = WM_REASON_HOST_FUNCTION_SIGNATURE;
        return -WM_EINVAL;
    }
    if (!(node = (WmShared*)wm_allocator_resize(&engine->allocator, NULL, sizeof(WmShared) + strlen(signature) + 1u)))
    {
        engine->last_reason = WM_REASON_OUT_OF_MEMORY;
        return -WM_ENOMEM;
    }
    /* Shared by every module: the engine's, charged to no store. */
    if (!(node->func = wm_host_function_new_in(engine, params, param_count, &result, result_count, function, NULL)))
    {
        wm_allocator_resize(&engine->allocator, node, 0);
        engine->last_reason = WM_REASON_OUT_OF_MEMORY;
        return -WM_ENOMEM;
    }
    memcpy(node->signature, signature, strlen(signature) + 1u);
    node->function = function;
    node->next = engine->imports.shared;
    engine->imports.shared = node;
    *out = node->func;
    return 0;
}

int wm_host_function_shared(const char* signature, WmHostFunction function, WmFunc** out)
{
    return wm_host_function_shared_in(&wm_engine, signature, function, out);
}

static int name_is(const char* text, uint32_t length, const char* name)
{
    return strlen(name) == length && memcmp(text, name, length) == 0;
}

int wm_host_import_find(const WmModule* program, const char* module, uint32_t module_length, const char* name,
                             uint32_t name_length, WmFunc** out)
{
    WmEngine* engine = program ? wm_engine_of_module(program) : &wm_engine;
    *out = NULL;
    for (int absent = 0; absent < 2; ++absent)
        for (const WmTableNode* node = engine->imports.tables; node; node = node->next)
        {
            const WmHostImports* t = node->table;
            if (!absent && t->functions && (!t->module || name_is(module, module_length, t->module)))
                for (uint32_t i = 0; i < t->count; ++i)
                    if (name_is(name, name_length, t->functions[i].name))
                        return wm_host_function_shared_in(engine, t->functions[i].signature, t->functions[i].function, out);
            if (t->find)
            {
                int result = t->find(engine, program, module, module_length, name, name_length, absent, out);
                if (result || *out)
                    return result;
            }
        }
    return 0;
}

int wm_host_imports_resolve(void* program, const char* module, uint32_t module_length, const char* name,
                                 uint32_t name_length, uint8_t kind, WmExtern* out)
{
    out->kind = kind;
    out->as.func = NULL;
    if (kind != WM_EXTERN_FUNC)
        return WM_FAIL_IN(wm_engine_of_module((const WmModule*)program), HOST_TABLES_ONLY_FUNCTIONS);
    return wm_host_import_find((const WmModule*)program, module, module_length, name, name_length, &out->as.func);
}

/* Last, or with first before the tables attached so far. */
static int table_attach(WmEngine* engine, const WmPart* part, int first)
{
    const WmHostImports* table = (const WmHostImports*)part;
    WmTableNode** at = &engine->imports.tables;
    WmTableNode* node;
    if (!table->functions && !table->find)
    {
        engine->last_reason = WM_REASON_HOST_IMPORTS_EMPTY;
        return -WM_EINVAL;
    }
    if (!(node = (WmTableNode*)wm_allocator_resize(&engine->allocator, NULL, sizeof(WmTableNode))))
    {
        engine->last_reason = WM_REASON_OUT_OF_MEMORY;
        return -WM_ENOMEM;
    }
    while (!first && *at)
        at = &(*at)->next;
    node->table = table;
    node->next = *at;
    *at = node;
    return 0;
}

static int tables_attach(WmEngine* engine, const WmPart* part)
{
    return table_attach(engine, part, 0);
}

static int tables_attach_first(WmEngine* engine, const WmPart* part)
{
    return table_attach(engine, part, 1);
}

static void free_shared(WmEngine* engine)
{
    while (engine->imports.shared)
    {
        WmShared* next = engine->imports.shared->next;
        wm_host_function_free_in(engine, engine->imports.shared->func);
        wm_allocator_resize(&engine->allocator, engine->imports.shared, 0);
        engine->imports.shared = next;
    }
}

#if WM_STORE_BYTES
void wm_host_imports_free_shared(WmEngine* engine) { free_shared(engine); }
#endif

/*
 * The last table gone takes the shared functions with it, unless a store or
 * a module of the engine lives and may call them: they stay then, found
 * again by a table attached later, until the last table goes with none
 * alive or the engine is freed. Without WM_STORE_BYTES the engine counts
 * neither.
 */
static int tables_detach(WmEngine* engine, const WmPart* part)
{
    for (WmTableNode** at = &engine->imports.tables; *at; at = &(*at)->next)
        if ((*at)->table == (const WmHostImports*)part)
        {
            WmTableNode* node = *at;
            *at = node->next;
            wm_allocator_resize(&engine->allocator, node, 0);
            break;
        }
#if WM_STORE_BYTES
    if (engine->stores || engine->modules)
        return 0;
#endif
    if (!engine->imports.tables)
        free_shared(engine);
    return 0;
}

const WmPartKind wm_host_imports = {.name = "host imports", .attach = tables_attach, .detach = tables_detach};
const WmPartKind wm_host_imports_first = {.name = "host imports, first", .attach = tables_attach_first,
                                          .detach = tables_detach};
