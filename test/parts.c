/*
 * Parts (decision 35): a list attached in order and detached the last
 * first, lists inside lists, kinds marked first attached before the others
 * wherever they are listed (an allocator after a part that allocates), an error that undoes what its call attached and
 * names the part, host import tables a module links by, functions made
 * once and shared, tables attached and
 * detached while the engine runs.
 */
#include <stdio.h>
#include <stdlib.h>
#include "test.h"
#include "loop.h"

static char g_log[64];

static void log_add(char c)
{
    size_t n = strlen(g_log);
    g_log[n] = c;
    g_log[n + 1] = 0;
}

/* A kind of the test's own: it writes its part's letter to the log, and fails for 'x'. */
typedef struct Note
{
    WmPart part;
    char letter;
} Note;

static int note_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine;
    char letter = ((const Note*)part)->letter;
    if (letter == 'x')
        return wm_fail(WM_EUNSUPPORTED, WM_REASON_NONE) /* x never attaches */;
    log_add(letter);
    return 0;
}

static int note_detach(WmEngine* engine, const WmPart* part)
{
    (void)engine;
    log_add((char)(((const Note*)part)->letter - 'a' + 'A'));
    return 0;
}

static const WmPartKind note = {.name = "note", .attach = note_attach, .detach = note_detach};
static const WmPartKind first_note = {.name = "first note", .attach = note_attach, .detach = note_detach, .first = 1};
static const WmPartKind permanent_note = {.name = "permanent note", .attach = note_attach};
static const Note permanent = {&permanent_note, 'z'};

static const Note p = {&first_note, 'p'}, q = {&first_note, 'q'};
static const Note a = {&note, 'a'}, b = {&note, 'b'}, c = {&note, 'c'}, d = {&note, 'd'};
static const Note e = {&note, 'e'}, f = {&note, 'f'}, x = {&note, 'x'}, g = {&note, 'g'};

static int attach_then_fail(WmEngine* engine, const WmPart* part)
{
    (void)part;
    int result = wm_part_attach_in(engine, &g.part);
    if (result)
        return result;
    engine->last_reason = WM_REASON_HOST_IMPORTS_EMPTY;
    return -WM_EINVAL;
}

static const WmPartKind nested_failure_kind = {.name = "nested failure", .attach = attach_then_fail};
static const WmPart nested_failure = &nested_failure_kind;

static int add(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] = slots[0] + slots[1];
    return 0;
}

static int twice(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] *= 2u;
    return 0;
}

static int thrice(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] *= 3u;
    return 0;
}

static const WmHostImport env_functions[] = {{"add", "i(ii)", add}};
static const WmHostImports env = {&wm_host_imports, "env", env_functions, WM_COUNT(env_functions), NULL};

/* A table that finds its functions itself: "extra" only, twice or (asked as the last word) thrice. */
static int extra_find(WmEngine* engine, const WmModule* program, const char* module, uint32_t module_length, const char* name,
                           uint32_t name_length, int absent, WmFunc** out)
{
    (void)program, (void)name, (void)name_length;
    if (module_length != 5 || memcmp(module, "extra", 5) != 0)
        return 0;
    return absent ? wm_host_function_shared_in(engine, "i(i)", thrice, out) : 0;
}

static const WmHostImports extra = {&wm_host_imports, NULL, NULL, 0, extra_find};
static const WmHostImport twice_functions[] = {{"twice", "i(i)", twice}};
static const WmHostImports extra_twice = {&wm_host_imports, "extra", twice_functions, WM_COUNT(twice_functions), NULL};

/* The engine's allocations counted: an allocator listed after a table that allocates when it attaches. */
static unsigned g_counted;
static int g_refuse_allocation;

static void* counted(void* ptr, size_t size)
{
    if (!size)
    {
        free(ptr);
        return NULL;
    }
    ++g_counted;
    return g_refuse_allocation ? NULL : realloc(ptr, size);
}

static const WmAllocatorPart counting = {&wm_allocator, counted};
static const WmHostImport early_functions[] = {{"add", "i(ii)", add}};
static const WmHostImports early = {&wm_host_imports, "early", early_functions, WM_COUNT(early_functions), NULL};

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = (uint32_t)fread(bytes, 1, 4096, file);
    fclose(file);
    return bytes;
}

/* run(n) of a fresh instance linked by the tables: (n + 1) * k, or 0 when it does not link. */
static uint32_t run(WmModule* module, uint32_t n, int* error)
{
    WmRuntime* rt = wm_runtime_new(test_store(), 4096, 16);
    WmInstance* inst = NULL;
    uint32_t result = 0;
    *error = wm_instance_new(&inst, test_store(), module, rt, wm_host_imports_resolve, module);
    if (!*error)
        *error = wm_call(rt, export_func(inst, "run"), &n, &result);
    test_instance_free(inst);
    wm_runtime_free(rt);
    return result;
}

int main(void)
{
    static const WmPart* const inner[] = {&b.part, &c.part};
    static const WmPartList inner_list = {&wm_part_list, inner, WM_COUNT(inner)};
    static const WmPart* const parts[] = {&a.part, &inner_list.part, &d.part};
    static const WmPart* const allocator_last[] = {&early.part, &counting.part};
    static const WmPart* const firsts_inner[] = {&b.part, &q.part};
    static const WmPartList firsts_list = {&wm_part_list, firsts_inner, WM_COUNT(firsts_inner)};
    static const WmPart* const firsts[] = {&a.part, &firsts_list.part, &p.part};
    static const WmPart* const firsts_failing[] = {&p.part, &e.part, &x.part};
    static const WmPart* const failing[] = {&e.part, &f.part, &x.part, &g.part};
    static const WmPart* const tables[] = {&env.part, &extra.part};
    WmModule* module = NULL;
    int error = 0;
    uint32_t size = 0;
    uint8_t* bytes;

    /* Before anything is allocated: the allocator is listed last and still attaches first. */
    check(wm_parts_attach(allocator_last, WM_COUNT(allocator_last)) == 0 && g_counted >= 2,
          "an allocator listed after a part that allocates attaches first: both allocations are its");
    check(wm_part_attach(&counting.part) != 0 && wm_last_reason() == WM_REASON_ALLOCATOR_COMES_FIRST,
          "a second allocator is refused");
    g_refuse_allocation = 1;
    check(wm_part_attach(&permanent.part) == -WM_ENOMEM && wm_last_reason() == WM_REASON_OUT_OF_MEMORY &&
              !g_log[0] && !wm_part_failed(),
          "without memory for its record, a permanent part is never started");
    g_refuse_allocation = 0;
    g_log[0] = 0;
    bytes = load("test/parts.wasm", &size);

    check(wm_parts_attach(parts, WM_COUNT(parts)) == 0 && strcmp(g_log, "abcd") == 0,
          "a list attaches in order, a list inside it in its place");
    g_log[0] = 0;
    check(wm_parts_attach(failing, WM_COUNT(failing)) != 0 && strcmp(g_log, "efFE") == 0 &&
              wm_part_failed() == &x.part && strcmp((*wm_part_failed())->name, "note") == 0,
          "an error undoes what its call attached, the last first, and names the part");
    check(wm_part_detach(&wm_paging) != 0, "a part not attached alone is not detached");
    g_log[0] = 0;
    check(wm_parts_attach(firsts, WM_COUNT(firsts)) == 0 && strcmp(g_log, "qpab") == 0,
          "kinds marked first attach before the others, in lists inside too, each pass in order");
    g_log[0] = 0;
    check(wm_parts_attach(firsts_failing, WM_COUNT(firsts_failing)) != 0 && strcmp(g_log, "peEP") == 0,
          "an error in the second pass undoes the first too");

    g_log[0] = 0;
    check(wm_part_attach(&nested_failure) == -WM_EINVAL && !strcmp(g_log, "gG") &&
          wm_part_failed() == &nested_failure && wm_last_reason() == WM_REASON_HOST_IMPORTS_EMPTY,
          "a failing callback rolls back its nested attachment and preserves the failure");
    check(wm_part_detach(&g.part) != 0 && !strcmp(g_log, "gG"),
          "the rolled-back child is gone from the registry");

    check(wm_module_load(&module, NULL, bytes, size) == 0, "the module loads");
    check(run(module, 4, &error) == 0 && error != 0, "without tables a module with imports does not link");
    check(wm_parts_attach(tables, WM_COUNT(tables)) == 0, "host import tables attach");
    check(run(module, 4, &error) == 15 && error == 0,
          "linked by the tables: env.add by name, extra.twice as the last word of find (thrice)");
    {
        WmFunc *a = NULL, *b = NULL;
        check(wm_host_function_shared("i(ii)", add, &a) == 0 && wm_host_function_shared("i(ii)", add, &b) == 0 &&
                  a == b && a != NULL,
              "a function is made once and shared");
        check(wm_host_function_shared("i(q)", add, &a) != 0, "a signature with no such type is refused");
    }
    check(wm_part_attach(&extra_twice.part) == 0 && run(module, 4, &error) == 10,
          "a table attached later that has the name links it before any find's last word (twice)");
    check(wm_part_detach(&extra_twice.part) == 0, "a table attached alone detaches");

#if WM_STORE_BYTES
    {
        static const WmHostImport other_functions[] = {{"add", "i(ii)", twice}};
        static const WmHostImports other_env = {&wm_host_imports, "env", other_functions, WM_COUNT(other_functions), NULL};
        static const WmPart* const other_parts[] = {&other_env.part, &extra.part};
        WmEngine other = {0};
        test_give_loop(&other);
        WmStore* store = wm_store_new_in(&other, NULL);
        WmModule* other_module = NULL;
        WmFunc *original = NULL, *replacement = NULL, *found = NULL, *from_find = NULL;

        check(!wm_parts_attach_in(&other, other_parts, WM_COUNT(other_parts)) &&
                  store && !wm_module_load(&other_module, store, bytes, size),
              "a second engine attaches its own import tables");
        check(!wm_host_import_find(module, "env", 3, "add", 3, &original) && original && original->host == add &&
                  other_module && !wm_host_import_find(other_module, "env", 3, "add", 3, &replacement) &&
                  replacement && replacement->host == twice && replacement != original,
              "the same import resolves separately in each engine");
        check(other_module && !wm_host_import_find(other_module, "extra", 5, "twice", 5, &from_find) && from_find &&
                  !wm_host_function_shared_in(&other, "i(i)", thrice, &found) && from_find == found,
              "a custom finder uses the same engine's shared functions");
        wm_store_free(store);
        wm_parts_detach_all_in(&other);
        check(!wm_host_import_find(module, "env", 3, "add", 3, &found) && found && found == original,
              "detaching the second engine's last table leaves the original engine's cache intact");
    }
#endif

    g_log[0] = 0;
    wm_parts_detach_all();
    check(strcmp(g_log, "BAPQDCBA") == 0,
          "everything detaches, the last call first, the others before the first kinds, lists inside out");
    check(run(module, 4, &error) == 0 && error != 0, "with the tables gone the module no longer links");
    wm_module_free(module);
    free(bytes);
    return summary();
}
