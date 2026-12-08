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

static WmTableNode* g_tables;
static WmShared* g_shared;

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

WmResult wm_host_function_shared(const char* signature, WmHostFunction function, WmFunc** out)
{
    WmShared* node;
    uint8_t params[16];
    uint8_t result = 0;
    uint32_t param_count = 0u;
    uint32_t result_count = 0u;
    *out = NULL;
    for (node = g_shared; node; node = node->next)
        if (node->function == function && strcmp(node->signature, signature) == 0)
        {
            *out = node->func;
            return NULL;
        }
    if (wm_signature(signature, params, &param_count, &result, &result_count) != 0)
        return WM_ERR_INVALID("invalid: host function signature");
    if (!(node = (WmShared*)wm_malloc(sizeof(WmShared) + strlen(signature) + 1u)))
        return E_MEMORY;
    /* Shared by every module: the engine's, charged to no store. */
    if (!(node->func = wm_host_function_new(params, param_count, &result, result_count, function, NULL)))
    {
        wm_free(node);
        return E_MEMORY;
    }
    memcpy(node->signature, signature, strlen(signature) + 1u);
    node->function = function;
    node->next = g_shared;
    g_shared = node;
    *out = node->func;
    return NULL;
}

static int name_is(const char* text, uint32_t length, const char* name)
{
    return strlen(name) == length && memcmp(text, name, length) == 0;
}

WmResult wm_host_import_find(const WmModule* program, const char* module, uint32_t module_length, const char* name,
                             uint32_t name_length, WmFunc** out)
{
    *out = NULL;
    for (int absent = 0; absent < 2; ++absent)
        for (const WmTableNode* node = g_tables; node; node = node->next)
        {
            const WmHostImports* t = node->table;
            if (!absent && t->functions && (!t->module || name_is(module, module_length, t->module)))
                for (uint32_t i = 0; i < t->count; ++i)
                    if (name_is(name, name_length, t->functions[i].name))
                        return wm_host_function_shared(t->functions[i].signature, t->functions[i].function, out);
            if (t->find)
            {
                WmResult result = t->find(program, module, module_length, name, name_length, absent, out);
                if (result || *out)
                    return result;
            }
        }
    return NULL;
}

WmResult wm_host_imports_resolve(void* program, const char* module, uint32_t module_length, const char* name,
                                 uint32_t name_length, uint8_t kind, WmExtern* out)
{
    out->kind = kind;
    out->as.func = NULL;
    if (kind != WM_EXTERN_FUNC)
        return WM_ERR_UNLINKABLE("unlinkable: host tables give only functions");
    return wm_host_import_find((const WmModule*)program, module, module_length, name, name_length, &out->as.func);
}

/* Last, or with first before the tables attached so far. */
static WmResult table_attach(const WmPart* part, int first)
{
    const WmHostImports* table = (const WmHostImports*)part;
    WmTableNode** at = &g_tables;
    WmTableNode* node;
    if (!table->functions && !table->find)
        return WM_ERR_INVALID("invalid: a host import table with no functions and no find");
    if (!(node = (WmTableNode*)wm_malloc(sizeof(WmTableNode))))
        return E_MEMORY;
    while (!first && *at)
        at = &(*at)->next;
    node->table = table;
    node->next = *at;
    *at = node;
    return NULL;
}

static WmResult tables_attach(const WmPart* part) { return table_attach(part, 0); }

static WmResult tables_attach_first(const WmPart* part) { return table_attach(part, 1); }

/* The last table gone takes the shared functions with it: modules that used them are gone by then. */
static WmResult tables_detach(const WmPart* part)
{
    for (WmTableNode** at = &g_tables; *at; at = &(*at)->next)
        if ((*at)->table == (const WmHostImports*)part)
        {
            WmTableNode* node = *at;
            *at = node->next;
            wm_free(node);
            break;
        }
    if (!g_tables)
    {
        while (g_shared)
        {
            WmShared* next = g_shared->next;
            wm_host_function_free(g_shared->func);
            wm_free(g_shared);
            g_shared = next;
        }
    }
    return NULL;
}

const WmPartKind wm_host_imports = {"host imports", tables_attach, tables_detach};
const WmPartKind wm_host_imports_first = {"host imports, first", tables_attach_first, tables_detach};
