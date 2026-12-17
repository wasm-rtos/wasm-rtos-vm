/*
 * Engines made and freed through the public API alone (decision 67): two
 * engines, each with its allocators, its table of imports, a module shared
 * in it, a store and a runtime; one refused while it has a store or a
 * module, then freed, every byte back to its allocator, while the other
 * goes on. The default engine is never freed. Without WM_STORE_BYTES there
 * are no other engines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/wm.h"
#include "../include/wm_wasi.h"

static int g_failures;

static void check(int ok, const char* what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    g_failures += !ok;
}

/* Each engine's memory, counted: what it holds now. */
static size_t g_live[2];

static void* counted(size_t* live, void* pointer, size_t size)
{
    size_t* header = pointer ? (size_t*)pointer - 2 : NULL;
    size_t* moved;
    if (header)
        *live -= header[0];
    if (size == 0)
    {
        free(header);
        return NULL;
    }
    if (!(moved = (size_t*)realloc(header, size + 2 * sizeof(size_t))))
    {
        if (header)
            *live += header[0];
        return NULL;
    }
    moved[0] = size;
    *live += size;
    return moved + 2;
}

static void* first_heap(void* pointer, size_t size) { return counted(&g_live[0], pointer, size); }
static void* second_heap(void* pointer, size_t size) { return counted(&g_live[1], pointer, size); }

/* Each engine's env.hi says which it is. */
static int hi_first(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)runtime, (void)user, (void)memory;
    slots[0] = 1;
    return 0;
}

static int hi_second(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)runtime, (void)user, (void)memory;
    slots[0] = 2;
    return 0;
}

static const WmAllocatorPart first_allocator = {&wm_allocator, first_heap};
static const WmAllocatorPart first_code = {&wm_code_allocator, first_heap};
static const WmHostImport first_calls[] = {{"hi", "i()", hi_first}};
static const WmHostImports first_imports = {&wm_host_imports, "env", first_calls, 1, NULL};
static const WmPart* const first_parts[] = {&first_allocator.part, &first_code.part, &first_imports.part};

static const WmAllocatorPart second_allocator = {&wm_allocator, second_heap};
static const WmAllocatorPart second_code = {&wm_code_allocator, second_heap};
static const WmHostImport second_calls[] = {{"hi", "i()", hi_second}};
static const WmHostImports second_imports = {&wm_host_imports, "env", second_calls, 1, NULL};
static const WmPart* const second_parts[] = {&second_allocator.part, &second_code.part, &second_imports.part};

/* A process of one engine: its store, runtime and instance of the shared module. */
typedef struct Process
{
    WmStore* store;
    WmRuntime* runtime;
    WmInstance* instance;
    WmFunc* run;
} Process;

static int start(Process* p, WmEngine* engine, WmModule* module)
{
    WmExtern run;
    memset(p, 0, sizeof(*p));
    return (p->store = wm_store_new_in(engine, NULL)) && (p->runtime = wm_runtime_new(p->store, 4096, 64)) &&
           !wm_instance_new(&p->instance, p->store, module, p->runtime, wm_host_imports_resolve, module) &&
           !wm_instance_export(p->instance, "run", 3, &run) && (p->run = run.as.func) != NULL;
}

static uint32_t run(Process* p)
{
    uint32_t result = 0;
    return p->run && !wm_call(p->runtime, p->run, NULL, &result) ? result : 0xFFFFFFFFu;
}

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = file && bytes ? (uint32_t)fread(bytes, 1, 4096, file) : 0;
    if (file)
        fclose(file);
    return bytes;
}

static int extra(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)runtime, (void)user, (void)memory;
    slots[0] = 0;
    return 0;
}

typedef struct ShutdownPart
{
    WmPart part;
    unsigned* calls;
    int* busy;
} ShutdownPart;

static int shutdown_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    return 0;
}

static int shutdown_detach(WmEngine* engine, const WmPart* part)
{
    const ShutdownPart* test = (const ShutdownPart*)part;
    ++*test->calls;
    return *test->busy ? wm_fail_in(engine, WM_EBUSY, WM_REASON_PART_STAYS) : 0;
}

static void check_shutdown_retry(void)
{
    static const WmPartKind normal = {.name = "shutdown test", .attach = shutdown_attach, .detach = shutdown_detach};
    static const WmPartKind first = {.name = "early shutdown test", .attach = shutdown_attach,
                                     .detach = shutdown_detach, .first = 1};
    unsigned early_calls = 0, nested_calls = 0, last_calls = 0;
    int early_busy = 1, nested_busy = 1, ready = 0;
    const ShutdownPart early = {&first, &early_calls, &early_busy};
    const ShutdownPart nested = {&normal, &nested_calls, &nested_busy};
    const ShutdownPart last = {&normal, &last_calls, &ready};
    const WmPart* const nested_parts[] = {&nested.part, &last.part};
    const WmPartList list = {&wm_part_list, nested_parts, WM_COUNT(nested_parts)};
    const WmPart* const parts[] = {&early.part, &list.part};
    WmEngine* engine = wm_engine_new();
    int result;

    check(engine && !wm_part_attach_in(engine, &first_allocator.part) &&
              !wm_parts_attach_in(engine, parts, WM_COUNT(parts)),
          "engine with detachable parts and a nested list");
    if (!engine)
        return;
    result = wm_engine_free(engine);
    check(result == -WM_EBUSY && wm_last_reason_in(engine) == WM_REASON_PART_STAYS &&
              last_calls == 1 && nested_calls == 1 && early_calls == 0 && g_live[0] > 0,
          "shutdown stops at a refusal inside a nested list");
    if (!result)
        return;
    nested_busy = 0;
    result = wm_engine_free(engine);
    check(result == -WM_EBUSY && last_calls == 1 && nested_calls == 2 && early_calls == 1,
          "retry skips completed callbacks and stops at a part that attached first");
    if (!result)
        return;
    early_busy = 0;
    check(wm_engine_free(engine) == 0 && last_calls == 1 && nested_calls == 2 && early_calls == 2 && g_live[0] == 0,
          "shutdown finishes and returns all allocated blocks after the refusals clear");
}

/* A part of the host's one system: it counts its attaches. */
static unsigned g_host_attaches;

static int host_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    ++g_host_attaches;
    return 0;
}

static int host_detach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    return 0;
}

/*
 * A part marked default_engine is refused by another engine, alone or in a
 * list, before its callback runs, with the reason in that engine; the
 * default engine takes it. A detach of NULL names no part.
 */
static void check_default_engine_parts(void)
{
    static const WmPartKind host = {.name = "host system", .attach = host_attach, .detach = host_detach,
                                    .default_engine = 1};
    static const WmPart part = &host;
    const WmPart* const parts[] = {&first_imports.part, &part};
    const WmPart* const table[] = {&first_imports.part};
    WmEngine* engine = wm_engine_new();
    uint32_t default_reason = wm_last_reason();
    const WmPart* default_failed = wm_part_failed();
    if (!engine)
        return;
    check(!wm_part_attach_in(engine, &first_allocator.part) && wm_part_attach_in(engine, &part) == -WM_EUNSUPPORTED &&
              wm_last_reason_in(engine) == WM_REASON_PART_DEFAULT_ENGINE_ONLY && wm_part_failed_in(engine) == &part &&
              g_host_attaches == 0 && wm_last_reason() == default_reason && wm_part_failed() == default_failed,
          "another engine refuses a part of the host's one system, the reason and part its own");
    check(wm_parts_attach_in(engine, parts, WM_COUNT(parts)) == -WM_EUNSUPPORTED &&
              wm_last_reason_in(engine) == WM_REASON_PART_DEFAULT_ENGINE_ONLY && wm_part_failed_in(engine) == &part &&
              g_host_attaches == 0,
          "and in a list, the list not attached");
    check(!wm_parts_attach_in(engine, table, WM_COUNT(table)) && wm_part_detach_in(engine, NULL) == -WM_EINVAL &&
              wm_last_reason_in(engine) == WM_REASON_PART_NOT_ALONE,
          "a detach of NULL names no part, though a list's record has none alone");
    check(!wm_part_attach(&part) && g_host_attaches == 1 && !wm_part_detach(&part),
          "the default engine takes it");
    check(wm_engine_free(engine) == 0 && g_live[0] == 0, "the engine that refused it freed clean");
}

/*
 * The last table of imports detached while a store and a module live: the
 * shared functions their instance calls stay until the engine is freed.
 */
static void check_shared_outlive_table(const uint8_t* bytes, uint32_t size)
{
    WmEngine* engine = wm_engine_new();
    WmModule* module = NULL;
    Process p;
    if (!engine)
        return;
    check(!wm_part_attach_in(engine, &second_allocator.part) && !wm_part_attach_in(engine, &second_imports.part) &&
              !wm_module_load_in(engine, &module, bytes, size) && start(&p, engine, module) && run(&p) == 12,
          "a process calls a shared host function of its engine's only table");
    check(!wm_part_detach_in(engine, &second_imports.part) && run(&p) == 22,
          "the table detached, its process still calls the shared function");
    wm_store_free(p.store);
    wm_module_free(module);
    check(wm_engine_free(engine) == 0 && g_live[1] == 0, "the engine freed takes the shared functions with it");
}

int main(void)
{
    static const WmWasiHost wasi = {0};
    uint32_t size;
    uint8_t* bytes = load("test/engines.wasm", &size);
    WmEngine* engine_default = wm_store_engine(NULL);
    WmEngine* first;
    WmEngine* second = NULL;
    WmModule *first_module = NULL, *second_module = NULL;
    WmFunc *made = NULL, *shared = NULL;
    WmInstance* foreign = NULL;
    Process a, b, again;

    check(size > 0, "test/engines.wasm read");
    check(wm_engine_free(engine_default) == -WM_EINVAL && wm_engine_free(NULL) == -WM_EINVAL &&
              wm_last_reason() == WM_REASON_DEFAULT_ENGINE_STAYS,
          "the default engine is never freed");
    first = wm_engine_new();
    if (!first)
    {
        check(wm_last_reason() == WM_REASON_ENGINE_NEEDS_STORE_BYTES, "without WM_STORE_BYTES, no other engine");
        free(bytes);
        printf("%s\n", g_failures ? "FAILED" : "all passed");
        return g_failures != 0;
    }
    second = wm_engine_new();
    check(second && second != first && second != engine_default, "two engines made");
    check(!wm_parts_attach_in(first, first_parts, 3) && !wm_parts_attach_in(second, second_parts, 3),
          "each with its allocators and its table of imports");
    /* The register loop for the first only, where this build has it. */
    (void)wm_part_attach_in(first, &wm_fast);

    check(!wm_module_load_in(first, &first_module, bytes, size) && !wm_module_load_in(second, &second_module, bytes, size) &&
              wm_module_engine(first_module) == first && wm_module_engine(second_module) == second,
          "the module shared in each engine");
    check(start(&a, first, first_module) && start(&b, second, second_module) && wm_store_engine(a.store) == first &&
              wm_store_engine(b.store) == second,
          "a store, a runtime and an instance in each");
    check(run(&a) == 11 && run(&b) == 12 && run(&a) == 21 && run(&b) == 22,
          "each runs with its own imports and memory");
    check(wm_instance_new(&foreign, a.store, second_module, NULL, wm_host_imports_resolve, second_module) != 0 &&
              !foreign,
          "a store of one engine refuses the other's module");
    check(!wm_wasi_resolve_in(second, &wasi, "wasi_snapshot_preview1", 22, "random_get", 10, &made) && made &&
              !wm_host_function_shared_in(second, "i()", extra, &shared) && shared,
          "the second engine makes WASI and shared host functions of its own");

    check(wm_engine_free(second) == -WM_EBUSY && wm_last_reason_in(second) == WM_REASON_ENGINE_IN_USE &&
              run(&b) == 32,
          "refused while its store lives, and nothing of it freed");
    wm_store_free(b.store);
    check(wm_engine_free(second) == -WM_EBUSY && wm_last_reason_in(second) == WM_REASON_ENGINE_IN_USE,
          "refused while its shared module lives");
    wm_module_free(second_module);
    check(wm_engine_free(second) == 0 && g_live[1] == 0,
          "freed: its WASI and shared functions, parts and every block back to its allocators");

    check(run(&a) == 31, "the first engine goes on");
    check(start(&again, first, first_module) && run(&again) == 11, "and makes a new process of its module");
    wm_store_free(again.store);
    wm_store_free(a.store);
    wm_module_free(first_module);
    check(wm_engine_free(first) == 0 && g_live[0] == 0, "the first freed in turn, every block back");

    second = wm_engine_new();
    check(second && !wm_parts_attach_in(second, second_parts, 3) &&
              !wm_module_load_in(second, &second_module, bytes, size) && start(&b, second, second_module) &&
              run(&b) == 12,
          "a new engine works where the others were");
    wm_store_free(b.store);
    wm_module_free(second_module);
    check(wm_engine_free(second) == 0 && g_live[1] == 0, "and is freed clean");

    /* No table of imports: shared host functions made directly still go with the engine. */
    second = wm_engine_new();
    shared = NULL;
    check(second && !wm_part_attach_in(second, &second_allocator.part) &&
              !wm_host_function_shared_in(second, "i()", extra, &shared) && shared && g_live[1] > 0,
          "an engine with a shared host function and no table of imports");
    check(wm_engine_free(second) == 0 && g_live[1] == 0, "freed with it");
    check_shutdown_retry();
    check_default_engine_parts();
    check_shared_outlive_table(bytes, size);
    free(bytes);
    printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures != 0;
}
