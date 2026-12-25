/*
 * A call stopped anywhere goes on as if it had not been: every function of
 * test/slices.wat in slices of 1 to 100 instructions, on one runtime, and
 * at each stop written down (a snapshot) and read into another runtime and
 * another instance, the first freed, gives the result and the fuel of the
 * call made whole; and that fuel is what the loop over the module's own bytes
 * counted, one instruction at a time, before decision 72. Then the same from
 * loop to loop: at each stop the instance it goes on in is of the other one. The host's functions call back in and yield, one before it
 * has its answer. With files given, their exports "run" instead.
 */
#include "test.h"
#include "loop.h"

enum
{
    FUEL = 100000000,
    ALONE = 0, /* on one runtime */
    MOVED = 1, /* a snapshot at each stop */
    CROSSED = 2, /* the same, into the other loop: from the tape first */
    BACK = 3     /* and from the loop in place first */
};

static uint8_t g_bytes[1 << 20], g_image[1 << 20];
static uint32_t g_length, g_at;
/* The module in the loop of the tests, in the tape and in place. */
static WmModule *g_module, *g_in[2];
static WmInstance* g_inst;
static WmFunc *g_back, *g_hold, *g_late;
/* The answer host_late owes. */
static uint32_t g_answer;
static int g_owes;

/* square(n), called back in, and then a stop. */
static int host_back(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    uint32_t result = 0;
    int r = wm_call(rt, export_func(g_inst, "square"), slots, &result);
    (void)user, (void)memory;
    slots[0] = result;
    return r ? r : wm_yield(rt);
}

/* The reference it is given. */
static int host_hold(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)user, (void)memory, (void)slots;
    return wm_yield(rt);
}

/* Its answer comes when the program goes on, wherever that is; the call back in, which calls the host too, is another's. */
static int host_late(WmRuntime* rt, void* user, uint32_t* slots, WmMemory* memory)
{
    uint32_t square = 0;
    int r = wm_call(rt, export_func(g_inst, "asks"), slots, &square);
    (void)user, (void)memory;
    if (wm_answer(rt) != slots)
        check(0, "a host function's results go where its arguments are");
    g_answer = square + 3u * slots[0] + 1u;
    g_owes = 1;
    slots[0] = 0xDEADu;
    return r ? r : wm_yield(rt);
}

static int resolve(void* c, const char* mo, uint32_t ml, const char* name, uint32_t nl, uint8_t k, WmExtern* out)
{
    (void)c, (void)mo, (void)ml, (void)nl;
    out->kind = k;
    out->as.func = name[0] == 'b' ? g_back : name[0] == 'h' ? g_hold : g_late;
    return 0;
}

static int put(void* context, const void* data, uint32_t size)
{
    (void)context;
    if (g_length + size > sizeof(g_image))
        return wm_fail(WM_ENOMEM, WM_REASON_NONE);
    memcpy(g_image + g_length, data, size);
    g_length += size;
    return 0;
}

static int get(void* context, void* data, uint32_t size)
{
    (void)context;
    if (g_at + size > g_length)
        return wm_fail(WM_EIO, WM_REASON_NONE);
    memcpy(data, g_image + g_at, size);
    g_at += size;
    return 0;
}

static WmRuntime* fresh(int how, uint32_t stops)
{
    g_inst = NULL;
    if (wm_instance_new(&g_inst, test_store(), how < CROSSED ? g_module : g_in[(stops + (how == BACK)) & 1u], NULL, resolve, NULL))
        return NULL;
    return wm_runtime_new(test_store(), 64u * 1024u, 100u);
}

typedef struct
{
    int end;
    uint32_t result, fuel, stops;
} Run;

/* The memory an instance made stays the store's when it goes. */
static void done(WmRuntime* rt)
{
    WmMemory* memory = wm_instance_memory(g_inst);
    wm_runtime_free(rt);
    wm_instance_free(g_inst);
    if (memory)
        wm_memory_free(memory);
}

static Run run(const char* name, uint32_t arg, uint32_t slice, int how)
{
    WmRuntime* rt = fresh(how, 0);
    Run o = {0};
    int r;
    wm_set_fuel(rt, slice);
    r = wm_call(rt, export_func(g_inst, name), &arg, &o.result);
    while (r > 0)
    {
        ++o.stops;
        o.fuel += r == WM_STOP_FUEL ? slice : slice - wm_get_fuel(rt);
        if (how != ALONE)
        {
            g_length = g_at = 0;
            if ((r = wm_snapshot_write(rt, g_inst, put, NULL)))
                break;
            done(rt);
            rt = fresh(how, o.stops);
            if ((r = wm_snapshot_read(rt, g_inst, get, NULL)))
                break;
        }
        if (g_owes)
            *wm_answer(rt) = g_answer, g_owes = 0;
        wm_set_fuel(rt, slice);
        r = wm_resume(rt, &o.result);
    }
    o.end = r;
    if (!r)
        o.fuel += slice - wm_get_fuel(rt);
    done(rt);
    return o;
}

static int same(const char* name, uint32_t arg, const char* of)
{
    static const uint32_t slices[] = {1, 2, 3, 5, 7, 13, 31, 37, 100};
    Run whole = run(name, arg, FUEL, ALONE);
    char what[200];
    for (uint32_t i = 0; i < WM_COUNT(slices); ++i)
        for (int how = ALONE; how <= BACK; ++how)
        {
            Run o = run(name, arg, slices[i], how);
            /* After a trap the fuel left is not defined (wm.h). */
            if (o.end == whole.end && (o.end || (o.result == whole.result && o.fuel == whole.fuel)))
                continue;
            snprintf(what, sizeof(what), "%s %s(%u) in slices of %u%s: %s, %u, fuel %u; whole: %u, fuel %u", of, name, arg, slices[i],
                     how == MOVED ? ", moved" : how == CROSSED ? ", from the tape on" : how == BACK ? ", from the loop in place on" : "", why(o.end), o.result, o.fuel, whole.result, whole.fuel);
            check(0, what);
            return 0;
        }
    return 1;
}

static int read_module(const char* path)
{
    FILE* f = fopen(path, "rb");
    uint32_t size = f ? (uint32_t)fread(g_bytes, 1, sizeof(g_bytes), f) : 0;
    if (f)
        fclose(f);
    if (!size || wm_module_load(&g_module, NULL, g_bytes, size))
        return 0;
    test_set_loop(&wm_loop_tape);
    if (wm_module_load(&g_in[0], NULL, g_bytes, size))
        return 0;
    test_set_loop(&wm_loop_place);
    size = !wm_module_load(&g_in[1], NULL, g_bytes, size);
    test_set_loop(test_loop);
    return (int)size;
}

static void free_modules(void)
{
    wm_module_free(g_module);
    wm_module_free(g_in[0]);
    wm_module_free(g_in[1]);
}

int main(int argc, char** argv)
{
    static const uint8_t i32[1] = {WM_I32}, held[2] = {WM_FUNCREF, WM_I32};
    static const struct
    {
        const char* name;
        uint32_t arg, fuel;
    } calls[] = {{"refs", 9, 727}, {"wide", 5, 181}, {"bulk", 20, 327}, {"values", 6, 189}, {"later", 5, 144}};
    wm_paging_add();
    g_back = wm_host_function_new(i32, 1, i32, 1, host_back, NULL);
    g_hold = wm_host_function_new(held, 2, held, 1, host_hold, NULL);
    g_late = wm_host_function_new(i32, 1, i32, 1, host_late, NULL);
    if (argc > 1)
    {
        int ok = 1;
        for (int i = 1; i < argc; ++i)
        {
            ok &= read_module(argv[i]) && same("run", 0, argv[i]);
            free_modules();
        }
        check(ok, "the programs given, in slices");
        return summary();
    }
    check(read_module("test/slices.wasm"), "test/slices.wasm loads");
    for (uint32_t i = 0; i < WM_COUNT(calls); ++i)
    {
        char what[80];
        Run whole = run(calls[i].name, calls[i].arg, FUEL, ALONE);
        snprintf(what, sizeof(what), "%s: %s, %u, fuel %u, the same in every slice", calls[i].name, why(whole.end), whole.result, whole.fuel);
        check(!whole.end && whole.fuel == calls[i].fuel && same(calls[i].name, calls[i].arg, "slices.wat"), what);
    }
    free_modules();
    return summary();
}
