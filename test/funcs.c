/*
 * Function objects (decision 33): a call within the instance needs none; a
 * function is one object in its instance, made the first time it is a value
 * (a table's element, ref.func, an export) and given again however it is
 * reached; freeing the instance gives every byte back (run under
 * AddressSanitizer).
 */
#include <stdlib.h>
#include "test.h"

static long g_live;

static void* counting(void* ptr, size_t size)
{
    size_t* block = ptr ? (size_t*)ptr - 1 : NULL;
    if (block)
        g_live -= (long)*block;
    if (!size)
    {
        free(block);
        return NULL;
    }
    if (!(block = (size_t*)realloc(block, size + sizeof(size_t))))
        return NULL;
    *block = size;
    g_live += (long)size;
    return block + 1;
}

/* An export that gives a funcref: the object it gives. */
static WmFunc* ref_of(WmRuntime* rt, WmInstance* inst, const char* name)
{
    uint32_t results[4] = {0};
    WmFunc* f = NULL;
    if (wm_call(rt, export_func(inst, name), NULL, results))
        return NULL;
    memcpy(&f, results, sizeof(f));
    return f;
}

int main(void)
{
    static uint8_t bytes[4096];
    FILE* file = fopen("test/funcs.wasm", "rb");
    uint32_t size = file ? (uint32_t)fread(bytes, 1, sizeof(bytes), file) : 0;
    WmModule* module = NULL;
    WmInstance* inst = NULL;
    WmRuntime* rt;
    WmStore* store;
    WmExtern table;
    uint32_t result[2] = {0};
    long before;
    WmFunc* a;
    if (file)
        fclose(file);
    wm_set_allocator(counting);
    wm_fast_add();
    store = wm_store_new(NULL);
    rt = wm_runtime_new(store, 4096, 16);
    check(size && !wm_module_load(&module, NULL, bytes, size) && !wm_instance_new(&inst, store, module, rt, NULL, NULL),
          "the module loads and is instantiated");
    check(!wm_call(rt, export_func(inst, "b_through_table"), NULL, result) && result[0] == 7u,
          "the table's element made at instantiation is called through call_indirect");

    before = g_live;
    a = export_func(inst, "a");
    check(a != NULL && g_live > before, "an export asked for the first time makes its object");
    before = g_live;
    check(export_func(inst, "a") == a && g_live == before, "asked again, it is the same object and nothing is made");
    check(!wm_call(rt, a, NULL, result) && result[0] == 42u, "a calls c within the instance, which has no object");

    check(!wm_instance_export(inst, "table", 5, &table) && ref_of(rt, inst, "ref_b") == wm_table_get(table.as.table, 0),
          "ref.func of a table's element is that element");
    before = g_live;
    {
        WmFunc* c = ref_of(rt, inst, "ref_c");
        long made = g_live - before;
        before = g_live;
        check(c != NULL && made > 0 && ref_of(rt, inst, "ref_c") == c && g_live == before,
              "ref.func of a function never a value makes its object once, then gives it again");
    }

    wm_instance_free(inst);
    wm_runtime_free(rt);
    wm_store_free(store);
    wm_module_free(module);
    check(g_live == 0, "freed, every byte given back");
    return summary();
}
