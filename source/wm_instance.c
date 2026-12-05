/* Instances and the objects they share: functions, globals, tables, memories. */
#include "wm_internal.h"

#if WM_TERSE_ERRORS
const char wm_error_malformed[] = "malformed:";
const char wm_error_invalid[] = "invalid:";
const char wm_error_unlinkable[] = "unlinkable:";
const char wm_error_trap[] = "trap:";
const char wm_error_exhaustion[] = "exhaustion:";
const char wm_error_unsupported[] = "unsupported:";
#endif


/* A constant expression's values: 32 bits where there are no i64 and no f64 (the stack is the Uno's too). */
#if WM_HAS_I64 || WM_HAS_FLOAT
typedef uint64_t WmConst;
#else
typedef uint32_t WmConst;
#endif

/*
 * A constant expression's value, and where it ends (end may be NULL); 0 in
 * *out, and an error, for one that is not (a module not validated).
 */
static WmResult wm_eval_const(WmInstance* instance, const uint8_t* expr, uint64_t* out, const uint8_t** end)
{
    const uint8_t* p = expr;
    WmConst stack[WM_CONST_DEPTH];
    uint32_t depth = 0;
    *out = 0;
    for (;;)
    {
        uint8_t op = WM_RD8(p++);
        WmConst value = 0;
        switch (op)
        {
            case WM_OP_END:
                if (end)
                    *end = p;
                *out = depth ? stack[depth - 1u] : 0;
                return NULL;
            case WM_OP_I32_CONST: value = (uint32_t)(int32_t)wm_leb_s64(&p); break;
            case WM_OP_I64_CONST: value = (WmConst)wm_leb_s64(&p); break;
            case WM_OP_F32_CONST:
                for (uint32_t i = 0; i < 4u; ++i)
                    value |= (WmConst)WM_RD8(p++) << (8u * i);
                break;
            case WM_OP_F64_CONST:
                for (uint32_t i = 0; i < 8u; ++i)
                    value |= (WmConst)WM_RD8(p++) << (8u * i);
                break;
            case WM_OP_REF_NULL: ++p; break;
            case WM_OP_REF_FUNC:
            {
                WmFunc* f = wm_instance_func(instance, wm_leb_u32(&p));
                if (!f)
                    return E_MEMORY;
                value = (uintptr_t)f;
                break;
            }
            case WM_OP_GLOBAL_GET: value = (WmConst)instance->globals[wm_leb_u32(&p)]->value; break;
            case WM_OP_I32_ADD: case WM_OP_I32_SUB: case WM_OP_I32_MUL:
            case WM_OP_I64_ADD: case WM_OP_I64_SUB: case WM_OP_I64_MUL:
            {
                /* Extended constant expressions: the two values on top, i32 wrapped to 32 bits. */
                WmConst b;
                if (depth < 2u)
                    return WM_ERR_INVALID("invalid: constant expression required");
                b = stack[--depth];
                value = stack[--depth];
                if (op == WM_OP_I32_ADD || op == WM_OP_I64_ADD)
                    value += b;
                else if (op == WM_OP_I32_SUB || op == WM_OP_I64_SUB)
                    value -= b;
                else
                    value *= b;
                if (op < WM_OP_I64_ADD)
                    value = (uint32_t)value;
                break;
            }
            default: return WM_ERR_INVALID("invalid: constant expression required");
        }
        if (depth == WM_CONST_DEPTH)
            return WM_ERR_INVALID("invalid: constant expression required");
        stack[depth++] = value;
    }
}

static void set_signature(WmFunc* f, const WmType* t)
{
    f->type = t;
    f->param_slots = t->param_slots;
    f->result_slots = t->result_slots;
}

static int limits_match(uint32_t size, uint32_t max, int has_max, const WmLimits* wanted)
{
    if (size < wanted->min)
        return 0;
    if (wanted->has_max && (!has_max || max > wanted->max))
        return 0;
    return 1;
}

#define E_INCOMPATIBLE WM_ERR_UNLINKABLE("unlinkable: incompatible import type")

/* The imports, through the resolver; a kept memory (decision 24) is the memory import's, not asked for. */
static WmResult link_imports(WmInstance* inst, WmResolver resolver, void* context, WmMemory* kept)
{
    const WmModule* m = inst->module;
    for (uint32_t i = 0; i < m->import_count; ++i)
    {
        const WmImport* imp = &m->imports[i];
        WmExtern ext;
        WmResult result = NULL;
        memset(&ext, 0, sizeof(ext));
        if (kept && imp->kind == WM_EXTERN_MEMORY)
        {
            ext.kind = WM_EXTERN_MEMORY;
            ext.as.memory = kept;
        }
        else
            result = resolver ? resolver(context, (const char*)imp->module, imp->module_length, (const char*)imp->name,
                                         imp->name_length, imp->kind, &ext)
                              : WM_ERR_UNLINKABLE("unlinkable: unknown import");
        if (result)
            return result;
        if (ext.kind != imp->kind)
            return E_INCOMPATIBLE;
        switch (imp->kind)
        {
            case WM_EXTERN_FUNC:
            {
                WmFunc* f = ext.as.func;
                const WmType* t = WM_TYPE(m, m->func_types[imp->index]);
                /* Unresolved: it gets a stub of this instance that traps until linked. */
                if (!f)
                    break;
                if (!wm_func_has_type(f, t))
                    return E_INCOMPATIBLE;
                inst->funcs[imp->index] = f;
                break;
            }
            case WM_EXTERN_TABLE:
            {
                WmTable* t = ext.as.table;
                const WmTableType* wanted = &m->tables[imp->index];
                if (!t || t->type != wanted->type ||
                    !limits_match(t->size, t->max, t->max != WM_NONE, &wanted->limits))
                    return E_INCOMPATIBLE;
                inst->tables[imp->index] = t;
                break;
            }
            case WM_EXTERN_MEMORY:
            {
                WmMemory* mem = ext.as.memory;
                if (!mem || mem->page_log2 != m->memory.page_log2 ||
                    !limits_match(mem->pages, mem->max_pages, mem->max_pages != WM_NONE, &m->memory))
                    return E_INCOMPATIBLE;
                inst->memory = mem;
                break;
            }
            case WM_EXTERN_GLOBAL:
            {
                WmGlobal* g = ext.as.global;
                const WmGlobalType* wanted = &m->globals[imp->index];
                if (!g || g->type != wanted->type || g->mutable_ != wanted->mutable_)
                    return E_INCOMPATIBLE;
                inst->globals[imp->index] = g;
                break;
            }
        }
    }
    return NULL;
}

/* A segment's next element: a function's object is made the first time it is one (decision 33). */
static WmResult elem_item(WmInstance* inst, const WmElemSegment* s, const uint8_t** p, uintptr_t* out)
{
    WmFunc* f;
    if (s->expressions)
    {
        uint64_t value = 0;
        WmResult result = wm_eval_const(inst, *p, &value, p);
        *out = (uintptr_t)value;
        /* Only want of memory fails it: a module not validated gets 0 for what is not a constant, as before. */
        return result && !strncmp(result, "exhaustion", 10) ? result : NULL;
    }
    if (!(f = wm_instance_func(inst, wm_leb_u32(p))))
        return E_MEMORY;
    *out = (uintptr_t)f;
    return NULL;
}

/* table.init's work, also for active segments while instantiating. */
WmResult wm_table_init(WmInstance* inst, uint32_t segment, WmTable* table, uint32_t dst, uint32_t src, uint32_t count);

WmResult wm_table_init(WmInstance* inst, uint32_t segment, WmTable* table, uint32_t dst, uint32_t src, uint32_t count)
{
    const WmElemSegment* s = &inst->module->elems[segment];
    uint32_t size = inst->elem_dropped[segment] ? 0 : s->count;
    const uint8_t* p = s->items;
    uintptr_t item;
    WmResult result = NULL;
    if (wm_out_of_bounds(src, count, size) || wm_out_of_bounds(dst, count, table->size))
        return WM_ERR_TRAP("trap: out of bounds table access");
    for (uint32_t i = 0; i < src && !result; ++i)
        result = elem_item(inst, s, &p, &item);
    for (uint32_t i = 0; i < count && !result; ++i)
        if (!(result = elem_item(inst, s, &p, &item)))
            table->elems[dst + i] = item;
    return result;
}

static WmResult initialize(WmInstance* inst, int kept_memory)
{
    const WmModule* m = inst->module;
    for (uint32_t i = 0; i < m->elem_count; ++i)
    {
        const WmElemSegment* s = &m->elems[i];
        if (s->mode == WM_SEGMENT_ACTIVE)
        {
            uint64_t offset;
            WmResult result;
            if ((result = wm_eval_const(inst, s->offset, &offset, NULL)) ||
                (result = wm_table_init(inst, i, inst->tables[s->table], (uint32_t)offset, 0, s->count)))
                return result;
        }
        if (s->mode != WM_SEGMENT_PASSIVE)
            inst->elem_dropped[i] = 1;
    }
    for (uint32_t i = 0; i < m->data_count; ++i)
    {
        const WmDataSegment* s = &m->datas[i];
        if (s->mode == WM_SEGMENT_ACTIVE)
        {
            uint64_t value;
            uint32_t offset;
            WmResult result;
            if ((result = wm_eval_const(inst, s->offset, &value, NULL)))
                return result;
            offset = (uint32_t)value;
            /* No memory for a data segment only in a module not validated. */
            if (!inst->memory || wm_out_of_bounds(offset, s->size, WM_MEMORY_SIZE(inst->memory)))
                return WM_ERR_TRAP("trap: out of bounds memory access");
            /* A memory kept from before has its bytes already. */
            if (kept_memory)
            {
                inst->data_dropped[i] = 1;
                continue;
            }
#if WM_HAS_MMU
            if (wm_memory_write(inst->memory, offset, s->data, s->size))
                return E_MEMORY;
#else
            for (uint32_t k = 0; k < s->size; ++k)
                inst->memory->data[offset + k] = WM_RD8(s->data + k);
#endif
            inst->data_dropped[i] = 1;
        }
    }
    return NULL;
}

/* A function's object in inst: its type, its code unless it is an import's stub (which traps until linked). */
static WmFunc* func_init(WmFunc* f, WmInstance* inst, uint32_t index)
{
    const WmModule* m = inst->module;
    f->instance = inst;
    set_signature(f, WM_TYPE(m, m->func_types[index]));
    if (index >= m->func_imports)
        f->code = &m->codes[index - m->func_imports];
    return inst->funcs[index] = f;
}

/*
 * A stub for each function import still unlinked, which traps until
 * something links it (wm_instance_link_function). A linked import uses its
 * target and takes no room here; the instance's own functions have no object
 * until one is a value (wm_instance_func).
 */
static WmResult make_stubs(WmInstance* inst)
{
    uint32_t imports = inst->module->func_imports, count = 0;
    for (uint32_t i = 0; i < imports; ++i)
        count += inst->funcs[i] == NULL;
    if (count && !(inst->stubs = (WmFunc*)wm_store_calloc(inst->owned.store, count, sizeof(WmFunc))))
        return E_MEMORY;
    for (uint32_t i = 0, k = 0; i < imports; ++i)
        if (!inst->funcs[i])
            func_init(&inst->stubs[k++], inst, i);
    return NULL;
}

/*
 * A function's object (decision 33): what a table, ref.func, an export or a
 * host holds of it. One for each function of an instance, so a function is
 * the same value however it was reached; calls within the instance use none.
 */
WmFunc* wm_instance_func(WmInstance* inst, uint32_t index)
{
    WmFunc* f = inst->funcs[index];
    if (!f && (f = (WmFunc*)wm_store_calloc(inst->owned.store, 1, sizeof(WmFunc))))
        func_init(f, inst, index);
    return f;
}

/* An instance of m in store; with kept a memory of the store from an earlier instance: its own, or the one it imports. */
static WmResult instantiate(WmInstance** out, WmStore* store, WmModule* m, WmRuntime* runtime, WmResolver resolver,
                            void* context, WmMemory* kept)
{
    WmInstance* inst;
    WmResult result;
    uint32_t own_tables = m->table_count - m->table_imports;
    uint32_t own_globals = m->global_count - m->global_imports;

    *out = NULL;
    inst = (WmInstance*)wm_store_calloc(store, 1, sizeof(WmInstance));
    if (!inst)
        return E_MEMORY;
    inst->module = m;
    ++m->instance_count;
    wm_store_link(store, WM_LIST(instances), &inst->owned);
    inst->funcs = (WmFunc**)wm_store_calloc(store, m->func_count + 1u, sizeof(WmFunc*));
    inst->globals = (WmGlobal**)wm_store_calloc(store, m->global_count + 1u, sizeof(WmGlobal*));
    inst->own_globals = (WmGlobal*)wm_store_calloc(store, own_globals + 1u, sizeof(WmGlobal));
    inst->tables = (WmTable**)wm_store_calloc(store, m->table_count + 1u, sizeof(WmTable*));
    inst->own_tables = (WmTable*)wm_store_calloc(store, own_tables + 1u, sizeof(WmTable));
    inst->elem_dropped = (uint8_t*)wm_store_calloc(store, m->elem_count + 1u, 1);
    inst->data_dropped = (uint8_t*)wm_store_calloc(store, m->data_count + 1u, 1);
    if (!inst->funcs || !inst->globals || !inst->own_globals || !inst->tables ||
        !inst->own_tables || !inst->elem_dropped || !inst->data_dropped)
    {
        wm_instance_free(inst);
        return E_MEMORY;
    }

    if ((result = link_imports(inst, resolver, context, kept)) || (result = make_stubs(inst)))
    {
        wm_instance_free(inst);
        return result;
    }

    for (uint32_t i = m->global_imports; i < m->global_count; ++i)
    {
        WmGlobal* g = &inst->own_globals[i - m->global_imports];
        g->type = m->globals[i].type;
        g->mutable_ = m->globals[i].mutable_;
        inst->globals[i] = g;
        if ((result = wm_eval_const(inst, m->globals[i].init, &g->value, NULL)))
        {
            wm_instance_free(inst);
            return result;
        }
    }
    for (uint32_t i = m->table_imports; i < m->table_count; ++i)
    {
        WmTable* t = &inst->own_tables[i - m->table_imports];
        const WmTableType* type = &m->tables[i];
        t->type = type->type;
        t->store = store;
        t->max = type->limits.has_max ? type->limits.max : WM_NONE;
        /* Asked before its size counts in the store's. */
        if (!wm_store_may_grow(store, WM_EXTERN_TABLE, (size_t)type->limits.min * sizeof(uintptr_t)))
        {
            wm_instance_free(inst);
            return E_MEMORY;
        }
        t->size = type->limits.min;
        t->elems = (uintptr_t*)wm_store_calloc(store, t->size + 1u, sizeof(uintptr_t));
        inst->tables[i] = t;
        if (!t->elems)
        {
            wm_instance_free(inst);
            return E_MEMORY;
        }
    }
    /* A kept memory the module imports was bound with the imports, and stays the caller's. */
    if (kept && m->memory_imports)
    {
        if (inst->memory != kept)
        {
            wm_instance_free(inst);
            return E_INCOMPATIBLE;
        }
    }
    else if (kept)
    {
        if (m->memory_count <= m->memory_imports || kept->page_log2 != m->memory.page_log2 ||
            !limits_match(kept->pages, kept->max_pages, kept->max_pages != WM_NONE, &m->memory))
        {
            wm_instance_free(inst);
            return E_INCOMPATIBLE;
        }
        /* The store's, kept when the instance goes. */
        inst->memory = kept;
    }
    else if (m->memory_count > m->memory_imports)
    {
        /* Made in the store: it stays there when the instance goes. */
        inst->memory = wm_memory_new(store, m->memory.min, m->memory.has_max ? m->memory.max : WM_NONE,
                                     m->memory.page_log2);
        if (!inst->memory)
        {
            wm_instance_free(inst);
            return E_MEMORY;
        }
    }

#if WM_PREDECODE
    /* Once the instance has its memory, which matters more than speed. */
    wm_module_predecode(m);
#endif
    /* From here on effects can be seen through shared imports, so a failure keeps the instance. */
    *out = inst;
    if ((result = initialize(inst, kept != NULL)))
        return result;
    /* Without a runtime the start function waits for wm_instance_start, after late linking. */
    if (runtime)
        return wm_instance_start(inst, runtime);
    return NULL;
}

WmResult wm_instance_new(WmInstance** out, WmStore* store, WmModule* m, WmRuntime* runtime, WmResolver resolver,
                         void* context)
{
    return instantiate(out, store, m, runtime, resolver, context, NULL);
}

WmResult wm_instance_new_with_memory(WmInstance** out, WmStore* store, WmModule* m, WmMemory* memory,
                                     WmResolver resolver, void* context)
{
    WmResult result;
    *out = NULL;
    /* A store builds only on a memory of its own. */
    if (!memory || memory->owned.store != store)
        return E_INCOMPATIBLE;
    result = instantiate(out, store, m, NULL, resolver, context, memory);
    /* Not taken: it stays the caller's (the store's). */
    if (!*out || (*out)->memory != memory)
        return result ? result : E_INCOMPATIBLE;
    return result;
}


WmResult wm_instance_start(WmInstance* inst, WmRuntime* runtime)
{
    WmFunc* start;
    if (inst->module->start == WM_NONE || inst->started)
        return NULL;
    if (!(start = wm_instance_func(inst, inst->module->start)))
        return E_MEMORY;
    inst->started = 1;
    return wm_call(runtime, start, NULL, NULL);
}

void wm_instance_free(WmInstance* inst)
{
    WmModule* module;
    if (!inst)
        return;
    module = inst->module;
    wm_store_unlink(&inst->owned, WM_LIST(instances));
    if (inst->own_tables)
        for (uint32_t i = 0; i < inst->module->table_count - inst->module->table_imports; ++i)
            wm_free(inst->own_tables[i].elems);
    if (inst->funcs)
        for (uint32_t i = inst->module->func_imports; i < inst->module->func_count; ++i)
            wm_free(inst->funcs[i]);
    wm_free(inst->funcs);
    wm_free(inst->stubs);
    wm_free(inst->globals);
    wm_free(inst->own_globals);
    wm_free(inst->tables);
    wm_free(inst->own_tables);
    wm_free(inst->elem_dropped);
    wm_free(inst->data_dropped);
    wm_free(inst);
    /* Last: the module's owner may free it now. */
    if (module && --module->instance_count == 0)
        wm_module_instance_gone(module);
}

WmResult wm_instance_export(WmInstance* inst, const char* name, uint32_t length, WmExtern* out)
{
    const WmModule* m = inst->module;
    for (uint32_t i = 0; i < m->export_count; ++i)
    {
        const WmExport* e = &m->exports[i];
        if (!wm_bytes_equal(e->name, e->name_length, (const uint8_t*)name, length))
            continue;
        out->kind = e->kind;
        switch (e->kind)
        {
            case WM_EXTERN_FUNC:
                if (!(out->as.func = wm_instance_func(inst, e->index)))
                    return E_MEMORY;
                break;
            case WM_EXTERN_TABLE: out->as.table = inst->tables[e->index]; break;
            case WM_EXTERN_MEMORY: out->as.memory = inst->memory; break;
            case WM_EXTERN_GLOBAL: out->as.global = inst->globals[e->index]; break;
        }
        return NULL;
    }
    return WM_ERR_UNLINKABLE("unlinkable: unknown export");
}

WmMemory* wm_instance_memory(const WmInstance* inst) { return inst->memory; }

/* A host function counted for a profile (decision 34): the host's own, then its counts. */
typedef struct WmCounted
{
    WmHostFunction host;
    void* user;
    const WmProfile* profile;
    uint32_t calls;
    uint64_t time;
} WmCounted;

static const WmProfile* g_profile;
/* The call that counts, set by the first wm_set_profile: a host that never profiles links none of it. */
static WmHostFunction g_counted_call;

static WmResult counted_call(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    WmCounted* c = (WmCounted*)user;
    uint32_t start = c->profile->now(c->profile->context);
    WmResult result = c->host(rt, c->user, slots, memory);
    c->time += (uint32_t)(c->profile->now(c->profile->context) - start);
    ++c->calls;
    return result;
}

void wm_set_profile(const WmProfile* profile)
{
    /* NULL stops counting the functions made next; those made counted stay so, and are freed as such. */
    g_profile = profile;
    if (profile)
        g_counted_call = counted_call;
}

int wm_host_function_counts(const WmFunc* f, uint32_t* calls, uint64_t* time)
{
    const WmCounted* c;
    if (!f || !g_counted_call || f->host != g_counted_call)
        return 0;
    c = (const WmCounted*)f->user;
    *calls = c->calls;
    *time = c->time;
    return 1;
}

WmFunc* wm_host_function_new(const uint8_t* params, uint32_t param_count, const uint8_t* results,
                             uint32_t result_count, WmHostFunction function, void* user)
{
    /* Its counts first when profiled, then the function, its type and the type's bytes, in one block. */
    size_t counted = g_profile ? sizeof(WmCounted) : 0u;
    uint8_t* block = param_count > WM_MAX_SLOTS / 2u || result_count > WM_MAX_SLOTS / 2u
                         ? NULL
                         : (uint8_t*)wm_calloc(1, counted + sizeof(WmFunc) + sizeof(WmType) + param_count + result_count);
    WmFunc* f = block ? (WmFunc*)(block + counted) : NULL;
    WmType* t;
    uint8_t* types;
    if (!f)
        return NULL;
    t = (WmType*)(f + 1);
    types = (uint8_t*)(t + 1);
    /* NULL types for none: memcpy may not be given NULL, even for no bytes. */
    if (param_count)
        memcpy(types, params, param_count);
    if (result_count)
        memcpy(types + param_count, results, result_count);
    t->params = types;
    t->param_count = param_count;
    t->results = types + param_count;
    t->result_count = result_count;
    for (uint32_t i = 0; i < param_count; ++i)
        t->param_slots += wm_type_slots(params[i]);
    for (uint32_t i = 0; i < result_count; ++i)
        t->result_slots += wm_type_slots(results[i]);
    set_signature(f, t);
    f->host = function;
    f->user = user;
    if (counted)
    {
        WmCounted* c = (WmCounted*)block;
        c->host = function;
        c->user = user;
        c->profile = g_profile;
        f->host = g_counted_call;
        f->user = c;
    }
    return f;
}

void wm_host_function_free(WmFunc* f)
{
    /* A counted one's block starts at its counts. */
    wm_free(f && g_counted_call && f->host == g_counted_call ? (void*)f->user : (void*)f);
}

void wm_func_type(const WmFunc* f, const uint8_t** params, uint32_t* param_count, const uint8_t** results,
                  uint32_t* result_count)
{
    *params = f->type->params;
    *param_count = f->type->param_count;
    *results = f->type->results;
    *result_count = f->type->result_count;
}

WmGlobal* wm_global_new(WmStore* store, uint8_t type, uint8_t mutable_, uint64_t value)
{
    WmStoreGlobal* node;
    if (!(node = (WmStoreGlobal*)wm_store_calloc(store, 1, sizeof(WmStoreGlobal))))
        return NULL;
    wm_store_link(store, WM_LIST(globals), &node->owned);
    node->global.type = type;
    node->global.mutable_ = mutable_;
    node->global.in_store = 1;
    node->global.value = value;
    return &node->global;
}

void wm_global_free(WmGlobal* g)
{
    WmStoreGlobal* node;
    /* Only one made alone: an instance's own globals go with it. */
    if (!g || !g->in_store)
        return;
    node = (WmStoreGlobal*)((uint8_t*)g - offsetof(WmStoreGlobal, global));
    wm_store_unlink(&node->owned, WM_LIST(globals));
    wm_free(node);
}
uint8_t wm_global_type(const WmGlobal* g) { return g->type; }
uint64_t wm_global_get(const WmGlobal* g) { return g->value; }
void wm_global_set(WmGlobal* g, uint64_t value) { g->value = value; }

int wm_func_equal(const WmFunc* a, const WmFunc* b)
{
    if (a == b)
        return 1;
    if (!a || !b)
        return 0;
    /* A copy of a host function has its function and user; of a module's, its code and instance. */
    return a->host ? a->host == b->host && a->user == b->user && !b->code
                   : a->code && a->code == b->code && a->instance == b->instance;
}

WmTable* wm_table_new(WmStore* store, uint8_t type, uint32_t size, uint32_t max)
{
    WmStoreTable* node;
    if (!wm_store_may_grow(store, WM_EXTERN_TABLE, (size_t)size * sizeof(uintptr_t)) ||
        !(node = (WmStoreTable*)wm_store_calloc(store, 1, sizeof(WmStoreTable))))
        return NULL;
    node->table.type = type;
    node->table.in_store = 1;
    node->table.store = store;
    node->table.size = size;
    node->table.max = max;
    if (!(node->table.elems = (uintptr_t*)wm_store_calloc(store, size + 1u, sizeof(uintptr_t))))
    {
        wm_free(node);
        return NULL;
    }
    wm_store_link(store, WM_LIST(tables), &node->owned);
    return &node->table;
}

void wm_table_free(WmTable* t)
{
    WmStoreTable* node;
    /* Only one made alone: an instance's own tables go with it. */
    if (!t || !t->in_store)
        return;
    wm_free(t->elems);
    node = (WmStoreTable*)((uint8_t*)t - offsetof(WmStoreTable, table));
    wm_store_unlink(&node->owned, WM_LIST(tables));
    wm_free(node);
}

uint32_t wm_table_size(const WmTable* t) { return t->size; }

WmFunc* wm_table_get(const WmTable* t, uint32_t index)
{
    return t->type == WM_FUNCREF && index < t->size ? (WmFunc*)t->elems[index] : NULL;
}

WmResult wm_table_set(WmTable* t, uint32_t index, WmFunc* func)
{
    if (t->type != WM_FUNCREF)
        return E_INCOMPATIBLE;
    if (index >= t->size)
        return WM_ERR_TRAP("trap: out of bounds table access");
    t->elems[index] = (uintptr_t)func;
    return NULL;
}

/* An import's own stub, which nothing has bound: no code, not a host's. */
static int unlinked(const WmInstance* inst, const WmFunc* f) { return f->instance == inst && !f->code && !f->host; }

WmResult wm_instance_link_function(WmInstance* inst, uint32_t index, WmFunc* func)
{
    WmFunc* stub;
    if (index >= inst->module->func_imports || !func)
        return WM_ERR_UNLINKABLE("unlinkable: unknown function import");
    stub = inst->funcs[index];
    if (!unlinked(inst, stub))
        return WM_ERR_UNLINKABLE("unlinkable: function import already linked");
    if (func->instance && unlinked(func->instance, func))
        return WM_ERR_UNLINKABLE("unlinkable: function import not linked yet");
    if (!wm_func_has_type(func, stub->type))
        return E_INCOMPATIBLE;
    *stub = *func;
    return NULL;
}
