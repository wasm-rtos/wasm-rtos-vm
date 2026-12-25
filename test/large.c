/*
 * Large programs: whatever fits the memory runs, in both loops. Megabytes of code, tens of thousands of functions, and one function whose
 * jumps, of every kind, all go further than 16 bits say; whole, in slices, and carried from loop to loop at each stop. What no loop takes
 * is refused by both, for the same reason.
 */
#include "test.h"
#include "loop.h"

enum
{
    TIMES = 2900, /* of a piece of 13 bytes: a jump over so many is far */
    SLICE = 40009
};

static uint8_t *g_bytes, *g_image;
static uint32_t g_size, g_length, g_at;

static void byte(uint32_t v)
{
    g_bytes[g_size++] = (uint8_t)v;
}
static void bytes(const char* b, uint32_t n)
{
    memcpy(g_bytes + g_size, b, n);
    g_size += n;
}
#define BYTES(LITERAL) bytes(LITERAL, sizeof(LITERAL) - 1u)
static void leb(uint32_t v)
{
    for (; v > 127u; v >>= 7)
        byte(v | 128u);
    byte(v);
}
static void sleb(int32_t v)
{
    for (; v < -64 || v > 63; v >>= 7)
        byte(((uint32_t)v & 127u) | 128u);
    byte((uint32_t)v & 127u);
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

/* The program: types i32 -> i32 and -> i32, count functions, the last one of the second type and exported. */
static uint32_t begin(uint32_t count)
{
    uint32_t section;
    g_size = 0;
    BYTES("\0asm\1\0\0\0\1\12\2\140\1\177\1\177\140\0\1\177");
    byte(3), section = size_at(), leb(count);
    for (uint32_t i = 0; i < count; ++i)
        byte(i == count - 1u);
    size_is(section);
    byte(7), section = size_at(), BYTES("\1\3run\0"), leb(count - 1u), size_is(section);
    byte(10), section = size_at(), leb(count);
    return section;
}

/* x = x * 100 ^ number, times over. */
static void piece(uint32_t local, int32_t number, uint32_t times)
{
    for (uint32_t i = 0; i < times; ++i)
        byte(0x20), leb(local), BYTES("\101\344\0\154\101"), sleb(number), byte(0x73), byte(0x21), leb(local);
}
static uint32_t pieces(uint32_t x, int32_t number)
{
    for (uint32_t i = 0; i < TIMES; ++i)
        x = x * 100u ^ (uint32_t)number;
    return x;
}

/* count functions of arithmetic; f(n) = n ? n + f(n - 1) : 0 after them; run() = f(20). */
static void many(uint32_t count, uint32_t times)
{
    const uint32_t section = begin(count + 2u);
    uint32_t body;
    for (uint32_t i = 0; i < count; ++i)
        body = size_at(), byte(0), piece(0, 126253, times), BYTES("\40\0\13"), size_is(body);
    body = size_at(), BYTES("\0\40\0\4\177\40\0\40\0\101\1\153\20"), leb(count), BYTES("\152\5\101\0\13\13"), size_is(body);
    body = size_at(), BYTES("\0\101\24\20"), leb(count), byte(11), size_is(body);
    size_is(section);
}

/* One function, n and x its locals: what far_right says. */
enum
{
    N = 0,
    X = 1,
    ROUNDS = 6
};
static void far(void)
{
    const uint32_t section = begin(1), body = size_at();
    BYTES("\1\2\177\101"), sleb(ROUNDS), BYTES("\41\0\3\100"); /* n = ROUNDS; loop */
    BYTES("\40\0\101\1\161\4\100"), piece(X, 1000001, TIMES);  /*   if (n & 1) */
    byte(5), piece(X, 1000002, TIMES), byte(11);               /*   else */
    BYTES("\2\100\2\100\2\100\40\0\101\3\161\16\2\0\1\2\13");  /*   by n & 3: 0, 1, any other */
    piece(X, 1000003, TIMES), BYTES("\14\1\13");
    piece(X, 1000004, TIMES), byte(11);
    BYTES("\2\100\40\0\101\3\111\15\0"), piece(X, 1000005, TIMES), byte(11);                      /*   unless n < 3 */
    BYTES("\2\100\40\0\101\350\7\107\15\0"), piece(X, 1000006, TIMES), byte(11);                  /*   unless n != 1000 */
    BYTES("\2\100\40\0\101\240\215\6\106\15\0"), piece(X, 1000007, TIMES), byte(11);              /*   unless n == 100000 */
    BYTES("\2\100\40\0\40\1\112\15\0"), piece(X, 1000008, TIMES), byte(11);                       /*   unless n > x */
    BYTES("\40\0\101\1\153\42\0\15\0\13\40\1\13");                                                 /*   while (--n); x */
    size_is(body), size_is(section);
}
static uint32_t far_right(void)
{
    uint32_t x = 0;
    for (uint32_t n = ROUNDS; n; --n)
    {
        x = pieces(x, n & 1u ? 1000001 : 1000002);
        if ((n & 3u) < 2u)
            x = pieces(x, n & 3u ? 1000004 : 1000003);
        x = n < 3u ? x : pieces(x, 1000005);
        x = pieces(x, 1000007);
        x = (int32_t)n > (int32_t)x ? x : pieces(x, 1000008);
    }
    return x;
}

static int put(void* context, const void* data, uint32_t size)
{
    (void)context;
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

typedef struct Ran
{
    int end;
    uint32_t reason, result, fuel, stops;
} Ran;

/* run() in one loop or the other, in slices; crossed: at each stop into the other one. */
static Ran runs(int in_place, uint32_t slice, int crossed)
{
    static const WmPart* const loops[2] = {&wm_loop_tape, &wm_loop_place};
    WmModule* module[2] = {NULL, NULL};
    WmInstance* inst[2] = {NULL, NULL};
    WmRuntime* rt = NULL;
    Ran o = {0};
    for (int i = 0; i < 2; ++i)
        if (i == in_place || crossed)
        {
            test_set_loop(loops[i]);
            if (!o.end && !(o.end = wm_module_load(&module[i], NULL, g_bytes, g_size)))
                o.end = wm_instance_new(&inst[i], test_store(), module[i], NULL, NULL, NULL);
        }
    test_set_loop(test_loop);
    if (!o.end)
    {
        int at = in_place;
        rt = wm_runtime_new(test_store(), 4096, 64);
        wm_set_fuel(rt, slice);
        o.end = wm_call(rt, export_func(inst[at], "run"), NULL, &o.result);
        while (o.end == WM_STOP_FUEL)
        {
            ++o.stops, o.fuel += slice;
            if (crossed)
            {
                g_length = g_at = 0;
                if ((o.end = wm_snapshot_write(rt, inst[at], put, NULL)))
                    break;
                wm_runtime_free(rt);
                rt = wm_runtime_new(test_store(), 4096, 64);
                at = !at;
                if ((o.end = wm_snapshot_read(rt, inst[at], get, NULL)))
                    break;
            }
            wm_set_fuel(rt, slice);
            o.end = wm_resume(rt, &o.result);
        }
        o.fuel += slice - wm_get_fuel(rt);
        wm_runtime_free(rt);
    }
    o.reason = o.end < 0 ? wm_last_reason() : 0;
    for (int i = 0; i < 2; ++i)
    {
        wm_instance_free(inst[i]);
        if (module[i])
            wm_module_free(module[i]);
    }
    return o;
}

/* The program there now: run() gives right in both loops, whole and in slices, and from loop to loop at each stop, for the same fuel. */
static void is(const char* what, uint32_t right)
{
    static const char* const how[] = {"the tape", "in place", "from the tape on", "from in place on"};
    const Ran whole = runs(0, 1u << 30, 0);
    char text[160];
    for (int i = 0; i < (WM_HAS_SNAPSHOTS ? 4 : 2); ++i)
    {
        const Ran o = runs(i & 1, i < 2 && right != 210 ? SLICE / 41 : right != 210 ? SLICE : 7, i > 1);
        snprintf(text, sizeof(text), "%s, %u bytes, %s: %u stops%s%s", what, g_size, how[i], o.stops, o.end ? ", " : "", o.end ? why(o.end) : "");
        check(!o.end && o.stops > 5u && o.result == right && o.fuel == whole.fuel && whole.result == right, text);
    }
}
static void refused(const char* what, uint32_t reason)
{
    const Ran a = runs(0, 1000, 0), b = runs(1, 1000, 0);
    char text[160];
    snprintf(text, sizeof(text), "%s, %u bytes: %s, in both", what, g_size, why(a.end));
    check(a.end < 0 && b.end < 0 && a.reason == reason && b.reason == reason, text);
}

int main(void)
{
    g_bytes = (uint8_t*)malloc(8u << 20);
    g_image = (uint8_t*)malloc(1u << 20);
    many(80, 2500);
    is("much code", 210);
    many(40000, 0);
    is("many functions", 210);
    far();
    is("a function whose jumps are far", far_right());
    many(65534, 0);
    refused("a function too many", WM_REASON_PROGRAM_TOO_BIG);
    many(1, (1u << 20) / 13u + 1u);
    refused("a function of over 1 MB", WM_REASON_FUNCTION_TOO_LARGE);
    free(g_bytes);
    free(g_image);
    return summary();
}
