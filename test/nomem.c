/*
 * The heap refuses the first request, then the second, and so on, until what was asked for is done: each time the answer is -WM_ENOMEM,
 * never another (a host makes room for that one and tries again), and nothing is left behind. For loading every module of the tests; for
 * writing a snapshot of a stopped call, and for reading it into the other loop, which then ends with the result of a call never stopped.
 */
#define _POSIX_C_SOURCE 200809L /* opendir */
#include <dirent.h>
#include "test.h"
#include "loop.h"

#define ALL 0xFFFFFFFFu
static size_t g_live;
/* Requests granted before all are refused. */
static uint32_t g_grants = ALL;

static void* heap(void* ptr, size_t size)
{
    size_t* block = ptr ? (size_t*)ptr - 2 : NULL;
    size_t old = block ? block[0] : 0;
    if (!size)
    {
        g_live -= old;
        free(block);
        return NULL;
    }
    if (size > old && g_grants != ALL && !g_grants)
        return NULL;
    if (size > old && g_grants != ALL)
        --g_grants;
    if (!(block = (size_t*)realloc(block, size + 2 * sizeof(size_t))))
        return NULL;
    block[0] = size;
    g_live += size - old;
    return block + 2;
}

static uint8_t g_bytes[1 << 16], g_image[1 << 18];
static uint32_t g_length, g_at;
static WmFunc *g_back, *g_hold, *g_late;
static WmInstance* g_inst;

static uint32_t read_bytes(const char* path)
{
    FILE* f = fopen(path, "rb");
    uint32_t size = f ? (uint32_t)fread(g_bytes, 1, sizeof(g_bytes), f) : 0;
    if (f)
        fclose(f);
    return size;
}

/* 1: loaded in the end, every refusal told as one. */
static int load_short(const char* path, uint32_t* refusals)
{
    uint32_t size = read_bytes(path);
    size_t live = g_live;
    for (uint32_t grants = 0;; ++grants)
    {
        WmModule* module = NULL;
        int r;
        g_grants = grants;
        r = wm_module_load(&module, NULL, g_bytes, size);
        g_grants = ALL;
        if (!r)
            wm_module_free(module);
        if (g_live != live)
            return 0;
        if (!r)
            return 1;
        /* A module meant to be refused is, by the last try at the latest. */
        if (r != -WM_ENOMEM)
            return wm_module_load(&module, NULL, g_bytes, size) == r;
        ++*refusals;
    }
}

static int put(void* context, const void* data, uint32_t size)
{
    (void)context;
    if (g_length + size > sizeof(g_image))
        return -WM_EIO;
    memcpy(g_image + g_length, data, size);
    g_length += size;
    return 0;
}
static int get(void* context, void* data, uint32_t size)
{
    (void)context;
    if (g_at + size > g_length)
        return -WM_EIO;
    memcpy(data, g_image + g_at, size);
    g_at += size;
    return 0;
}

/* As test/slices.c has them: n squared; the reference given; an answer, here at once. */
static int host_back(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    uint32_t result = 0;
    int r = wm_call(rt, export_func(g_inst, "square"), slots, &result);
    (void)user, (void)memory;
    slots[0] = result;
    return r;
}
static int host_hold(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory, (void)slots;
    return 0;
}
static int host_late(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)rt, (void)user, (void)memory;
    slots[0] = slots[0] * slots[0] + 3u * slots[0] + 1u;
    return 0;
}
static int resolve(void* c, const char* mo, uint32_t ml, const char* name, uint32_t nl, uint8_t k, WmExtern* out)
{
    (void)c, (void)mo, (void)ml, (void)nl;
    out->kind = k;
    out->as.func = name[0] == 'b' ? g_back : name[0] == 'h' ? g_hold : g_late;
    return 0;
}

typedef struct
{
    WmStore* store;
    WmRuntime* rt;
    WmInstance* inst;
} Place;

static Place fresh(WmModule* module)
{
    Place p = {wm_store_new(NULL), NULL, NULL};
    p.rt = wm_runtime_new(p.store, 64u * 1024u, 100u);
    if (wm_instance_new(&p.inst, p.store, module, NULL, resolve, NULL))
        p.inst = NULL;
    g_inst = p.inst;
    return p;
}

/* NAME(5) in slices, at each stop from loop to loop, both the writing and the reading refused at every request first. */
static int moved_short(WmModule* const* in, const char* name, uint32_t slice, uint32_t want, uint32_t* refusals)
{
    uint32_t arg = 5, result = 0, stops = 0;
    Place p = fresh(in[0]);
    int r;
    wm_set_fuel(p.rt, slice);
    r = wm_call(p.rt, export_func(p.inst, name), &arg, &result);
    while (r > 0)
    {
        for (uint32_t grants = 0;; ++grants, ++*refusals)
        {
            g_length = 0;
            g_grants = grants;
            r = wm_snapshot_write(p.rt, p.inst, put, NULL);
            g_grants = ALL;
            if (r != -WM_ENOMEM)
                break;
        }
        wm_store_free(p.store);
        ++stops;
        for (uint32_t grants = 0; !r; ++grants, ++*refusals)
        {
            /* A snapshot refused half way leaves an instance to throw away. */
            p = fresh(in[stops & 1u]);
            g_at = 0;
            g_grants = grants;
            r = wm_snapshot_read(p.rt, p.inst, get, NULL);
            g_grants = ALL;
            if (!r)
                break;
            wm_store_free(p.store);
            r = r == -WM_ENOMEM ? 0 : r;
        }
        if (r)
            return 0;
        wm_set_fuel(p.rt, slice);
        r = wm_resume(p.rt, &result);
    }
    wm_store_free(p.store);
    return !r && stops && result == want;
}

int main(void)
{
    static const uint8_t i32[1] = {WM_I32}, held[2] = {WM_FUNCREF, WM_I32}, none[] = {0, 'a', 's', 'm', 1, 0, 0, 0};
    static const char* const names[] = {"refs", "wide", "later", "bulk", "values"};
    uint32_t refusals = 0, modules = 0, wrong = 0, size;
    WmModule *in[2] = {NULL, NULL}, *first = NULL;
    char what[160];
    DIR* dir = opendir("test");
    wm_set_allocator(heap);
    wm_paging_add();
    /* What the engine makes once. */
    if (!wm_module_load(&first, NULL, none, sizeof(none)))
        wm_module_free(first);
    for (struct dirent* e; dir && (e = readdir(dir));)
    {
        size_t n = strlen(e->d_name);
        snprintf(what, sizeof(what), "test/%s", e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 5, ".wasm"))
            continue;
        ++modules;
        if (!load_short(what, &refusals))
            ++wrong, printf("     %s\n", what);
    }
    if (dir)
        closedir(dir);
    snprintf(what, sizeof(what), "%u modules loaded short of heap at every request: refused as that, nothing left", modules);
    check(modules > 20 && refusals > 10u * modules && !wrong, what);

#if WM_HAS_SNAPSHOTS
    g_back = wm_host_function_new(i32, 1, i32, 1, host_back, NULL);
    g_hold = wm_host_function_new(held, 2, held, 1, host_hold, NULL);
    g_late = wm_host_function_new(i32, 1, i32, 1, host_late, NULL);
    size = read_bytes("test/slices.wasm");
    test_set_loop(&wm_loop_tape);
    wrong = wm_module_load(&in[0], NULL, g_bytes, size) != 0;
    test_set_loop(&wm_loop_place);
    wrong |= wm_module_load(&in[1], NULL, g_bytes, size) != 0;
    check(!wrong, "test/slices.wasm in both loops");
    for (uint32_t i = 0; !wrong && i < WM_COUNT(names); ++i)
    {
        uint32_t arg = 5, want = 0;
        Place p = fresh(in[0]);
        int ok = !wm_call(p.rt, export_func(p.inst, names[i]), &arg, &want);
        wm_store_free(p.store);
        refusals = 0;
        for (uint32_t slice = 7; ok && slice <= 37; slice += 10)
            ok = moved_short(in, names[i], slice, want, &refusals);
        snprintf(what, sizeof(what), "%s: from loop to loop, short of heap at every request of a snapshot", names[i]);
        check(ok && refusals, what);
    }
    wm_module_free(in[0]);
    wm_module_free(in[1]);
    wm_host_function_free(g_back), wm_host_function_free(g_hold), wm_host_function_free(g_late);
#else
    (void)in, (void)i32, (void)held, (void)names, (void)size;
#endif
    return summary();
}
