/*
 * Parts (decision 35): a list attached in order and detached the last
 * first, lists inside lists, an error that undoes what its call attached and
 * names the part, host import tables a module links by, functions made
 * once and shared, tables attached and
 * detached while the engine runs.
 */
#include <stdio.h>
#include <stdlib.h>
#include "test.h"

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

static WmResult note_attach(const WmPart* part)
{
    char letter = ((const Note*)part)->letter;
    if (letter == 'x')
        return "unsupported: x never attaches";
    log_add(letter);
    return NULL;
}

static WmResult note_detach(const WmPart* part)
{
    log_add((char)(((const Note*)part)->letter - 'a' + 'A'));
    return NULL;
}

static const WmPartKind note = {"note", note_attach, note_detach};
static const Note a = {&note, 'a'}, b = {&note, 'b'}, c = {&note, 'c'}, d = {&note, 'd'};
static const Note e = {&note, 'e'}, f = {&note, 'f'}, x = {&note, 'x'}, g = {&note, 'g'};

static WmResult add(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] = slots[0] + slots[1];
    return NULL;
}

static WmResult twice(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] *= 2u;
    return NULL;
}

static WmResult thrice(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] *= 3u;
    return NULL;
}

static const WmHostImport env_functions[] = {{"add", "i(ii)", add}};
static const WmHostImports env = {&wm_host_imports, "env", env_functions, WM_COUNT(env_functions), NULL};

/* A table that finds its functions itself: "extra" only, twice or (asked as the last word) thrice. */
static WmResult extra_find(const WmModule* program, const char* module, uint32_t module_length, const char* name,
                           uint32_t name_length, int absent, WmFunc** out)
{
    (void)program, (void)name, (void)name_length;
    if (module_length != 5 || memcmp(module, "extra", 5) != 0)
        return NULL;
    return absent ? wm_host_function_shared("i(i)", thrice, out) : NULL;
}

static const WmHostImports extra = {&wm_host_imports, NULL, NULL, 0, extra_find};
static const WmHostImport twice_functions[] = {{"twice", "i(i)", twice}};
static const WmHostImports extra_twice = {&wm_host_imports, "extra", twice_functions, WM_COUNT(twice_functions), NULL};

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = (uint32_t)fread(bytes, 1, 4096, file);
    fclose(file);
    return bytes;
}

/* run(n) of a fresh instance linked by the tables: (n + 1) * k, or 0 when it does not link. */
static uint32_t run(WmModule* module, uint32_t n, WmResult* error)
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
    static const WmPart* const failing[] = {&e.part, &f.part, &x.part, &g.part};
    static const WmPart* const tables[] = {&env.part, &extra.part};
    WmModule* module = NULL;
    WmResult error = NULL;
    uint32_t size = 0;
    uint8_t* bytes = load("test/parts.wasm", &size);

    check(wm_parts_attach(parts, WM_COUNT(parts)) == NULL && strcmp(g_log, "abcd") == 0,
          "a list attaches in order, a list inside it in its place");
    g_log[0] = 0;
    check(wm_parts_attach(failing, WM_COUNT(failing)) != NULL && strcmp(g_log, "efFE") == 0 &&
              wm_part_failed() == &x.part && strcmp((*wm_part_failed())->name, "note") == 0,
          "an error undoes what its call attached, the last first, and names the part");
    check(wm_part_detach(&wm_fast) != NULL, "a part not attached alone is not detached");

    check(wm_module_load(&module, NULL, bytes, size) == NULL, "the module loads");
    check(run(module, 4, &error) == 0 && error != NULL, "without tables a module with imports does not link");
    check(wm_parts_attach(tables, WM_COUNT(tables)) == NULL, "host import tables attach");
    check(run(module, 4, &error) == 15 && error == NULL,
          "linked by the tables: env.add by name, extra.twice as the last word of find (thrice)");
    {
        WmFunc *a = NULL, *b = NULL;
        check(wm_host_function_shared("i(ii)", add, &a) == NULL && wm_host_function_shared("i(ii)", add, &b) == NULL &&
                  a == b && a != NULL,
              "a function is made once and shared");
        check(wm_host_function_shared("i(q)", add, &a) != NULL, "a signature with no such type is refused");
    }
    check(wm_part_attach(&extra_twice.part) == NULL && run(module, 4, &error) == 10,
          "a table attached later that has the name links it before any find's last word (twice)");
    check(wm_part_detach(&extra_twice.part) == NULL, "a table attached alone detaches");

    g_log[0] = 0;
    wm_parts_detach_all();
    check(strcmp(g_log, "DCBA") == 0, "everything detaches, the last first, lists inside out");
    check(run(module, 4, &error) == 0 && error != NULL, "with the tables gone the module no longer links");
    wm_module_free(module);
    free(bytes);
    return summary();
}
