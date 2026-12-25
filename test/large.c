/*
 * Programs as large as a loop takes, and larger. Where a call comes back to is said in 20 bits, so code past 1 MB is refused as too big a
 * program, in both loops, and a program just under it runs right: its last functions, which call one another, lie at its end.
 */
#include "test.h"
#include "loop.h"

static uint8_t* g_bytes;
static uint32_t g_size;

static void byte(uint32_t v) { g_bytes[g_size++] = (uint8_t)v; }
static void leb(uint32_t v)
{
    for (; v > 127u; v >>= 7)
        byte(v | 128u);
    byte(v);
}
/* A size of five bytes, set once what it is of is there. */
static uint32_t size_at(void)
{
    const uint32_t at = g_size;
    g_size += 5;
    return at;
}
static void size_is(uint32_t at)
{
    const uint32_t n = g_size - at - 5u;
    for (uint32_t i = 0; i < 5; ++i)
        g_bytes[at + i] = (uint8_t)((n >> 7u * i & 127u) | (i < 4 ? 128u : 0));
}
static void bytes(const char* b, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i)
        byte((uint8_t)b[i]);
}

/* count functions of times 13 bytes of arithmetic; then f(n) = n ? n + f(n - 1) : 0; then run() = f(20). */
static void make(uint32_t count, uint32_t times)
{
    uint32_t section, body;
    g_size = 0;
    bytes("\0asm\1\0\0\0", 8);
    bytes("\1\12\2\140\1\177\1\177\140\0\1\177", 12); /* types: i32 -> i32; -> i32 */
    byte(3), section = size_at(), leb(count + 2u);
    for (uint32_t i = 0; i < count + 2u; ++i)
        byte(i == count + 1u);
    size_is(section);
    byte(7), section = size_at(), bytes("\1\3run\0", 6), leb(count + 1u), size_is(section);
    byte(10), section = size_at(), leb(count + 2u);
    for (uint32_t i = 0; i < count; ++i)
    {
        body = size_at(), byte(0);
        for (uint32_t k = 0; k < times; ++k)
            bytes("\40\0\101\344\0\154\101\255\332\7\163\41\0", 13); /* x = x * 100 ^ 126253 */
        bytes("\40\0\13", 3), size_is(body);
    }
    body = size_at(), bytes("\0\40\0\4\177\40\0\40\0\101\1\153\20", 13), leb(count), bytes("\152\5\101\0\13\13", 6), size_is(body);
    body = size_at(), bytes("\0\101\24\20", 4), leb(count), byte(11), size_is(body);
    size_is(section);
}

/* 1: loaded and run() is 210; 0: refused as too big a program; -1: neither. */
static int runs(void)
{
    WmModule* module = NULL;
    WmInstance* inst = NULL;
    WmRuntime* rt = wm_runtime_new(test_store(), 4096, 64);
    uint32_t result = 0;
    int r = wm_module_load(&module, NULL, g_bytes, g_size), said = -1;
    if (r)
        said = wm_last_reason() == WM_REASON_PROGRAM_TOO_BIG ? 0 : -1;
    else if (!wm_instance_new(&inst, test_store(), module, rt, NULL, NULL))
    {
        /* In slices: also where it stands is told and found again. */
        wm_set_fuel(rt, 7);
        r = wm_call(rt, export_func(inst, "run"), NULL, &result);
        while (r == WM_STOP_FUEL)
            wm_set_fuel(rt, 7), r = wm_resume(rt, &result);
        said = !r && result == 210 ? 1 : -1;
        wm_instance_free(inst);
    }
    wm_runtime_free(rt);
    if (module)
        wm_module_free(module);
    return said;
}

int main(void)
{
    static const WmPart* const loops[2] = {&wm_loop_tape, &wm_loop_place};
    static const char* const names[2] = {"the tape", "in place"};
    char what[120];
    g_bytes = (uint8_t*)malloc(4u << 20);
    for (uint32_t l = 0; l < 2; ++l)
    {
        test_set_loop(loops[l]);
        make(30, 2500);
        snprintf(what, sizeof(what), "%s: a program of %u bytes runs", names[l], g_size);
        check(runs() == 1, what);
        make(80, 2500);
        snprintf(what, sizeof(what), "%s: one of %u is refused as too big", names[l], g_size);
        check(runs() == 0, what);
    }
    free(g_bytes);
    return summary();
}
