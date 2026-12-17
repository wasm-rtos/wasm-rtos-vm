/*
 * Objects (decision 68): one kind, a counter, made natively and of a .wasm
 * module's exports (wm_object_wasm), attached the same way and driven by the
 * same client, which must see the same answers: an i32 and an i64, the
 * kind's own error, a trap that leaves the object usable, a stop the call
 * goes on from. A method the module does not export is NULL, as in
 * a native object without it, and the kind's attach refuses an object that
 * lacks one it needs. An export of another type is refused and leaves
 * nothing bound; so are a kind of no methods and a runtime with fuel.
 */
#include <stdlib.h>
#include "test.h"

/*
 * The kind: add(n) the total after it (-2 for a negative n), total(), scale(x, k) x * k, check(n) n (traps
 * for 0). scale may be missing (NULL); the others not.
 */
enum
{
    COUNTER_ADD,
    COUNTER_TOTAL,
    COUNTER_SCALE,
    COUNTER_CHECK
};
static const WmMethod counter_methods[] = {{"add", "i(i)"}, {"total", "i()"}, {"scale", "I(Ii)"}, {"check", "i(i)"}};

/* The client reaches the counter only as the part attached. */
static const WmObject* g_counter;

static int counter_attach(WmEngine* engine, const WmPart* part)
{
    const WmObject* object = (const WmObject*)part;
    (void)engine;
    if (!object->calls[COUNTER_ADD] || !object->calls[COUNTER_TOTAL] || !object->calls[COUNTER_CHECK])
        return -WM_EINVAL;
    g_counter = object;
    return 0;
}

static int counter_detach(WmEngine* engine, const WmPart* part)
{
    (void)engine;
    if (g_counter == (const WmObject*)part)
        g_counter = NULL;
    return 0;
}

static const WmPartKind counter = {.name = "counter", .attach = counter_attach, .detach = counter_detach,
                                   .methods = counter_methods, .method_count = WM_COUNT(counter_methods)};
static const WmPartKind nothing = {.name = "nothing", .attach = counter_attach, .detach = counter_detach};

/* ---- The native counter ---- */

static int32_t g_total;

static int64_t native_add(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    int32_t n = (int32_t)args[0];
    return n < 0 ? -2 : (g_total += n);
}

static int64_t native_total(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method, (void)args;
    return g_total;
}

static int64_t native_scale(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint64_t x = (uint64_t)args[0] | (uint64_t)args[1] << 32;
    return (int64_t)(x * (uint64_t)(int64_t)(int32_t)args[2]);
}

static int64_t native_check(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    return args[0] ? (int32_t)args[0] : wm_fail(WM_ETRAPPED, WM_REASON_UNREACHABLE);
}

static const WmMethodCall native_calls[] = {native_add, native_total, native_scale, native_check};
static const WmObject native = {&counter, native_calls};

/* ---- The client ---- */

/* The part attached as the counter, driven: each answer in trace (its low and high halves); its count, 0 when not
   attached. */
static uint32_t drive(const WmPart* part, uint32_t trace[24])
{
    uint32_t n = 0u, args[3];
    int64_t answer;
    if (wm_part_attach(part))
        return 0u;
#define CALL(method, a, b, c)                                                                                         \
    (args[0] = (a), args[1] = (b), args[2] = (c), answer = wm_object_call(g_counter, (method), args),                  \
     trace[n++] = (uint32_t)answer, trace[n++] = (uint32_t)((uint64_t)answer >> 32))
    CALL(COUNTER_ADD, 5u, 0u, 0u);
    CALL(COUNTER_ADD, 7u, 0u, 0u);
    CALL(COUNTER_ADD, (uint32_t)-1, 0u, 0u);
    CALL(COUNTER_TOTAL, 0u, 0u, 0u);
    /* 0x1_0000_0003 * -2, low cell first. */
    CALL(COUNTER_SCALE, 3u, 1u, (uint32_t)-2);
    CALL(COUNTER_CHECK, 0u, 0u, 0u);
    CALL(COUNTER_CHECK, 4u, 0u, 0u);
    CALL(COUNTER_TOTAL, 0u, 0u, 0u);
#undef CALL
    trace[n++] = (uint32_t)wm_part_detach(part);
    return n;
}

/* ---- The .wasm counter ---- */

static int g_pauses;

/* env.pause: a stop (WM_STOP_YIELD) the object's call goes on from. */
static int pause(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory)
{
    (void)user, (void)slots, (void)memory;
    ++g_pauses;
    return wm_yield(runtime);
}

static const WmHostImport env_functions[] = {{"pause", "v()", pause}};
static const WmHostImports env = {&wm_host_imports, "env", env_functions, WM_COUNT(env_functions), NULL};

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = (uint32_t)fread(bytes, 1, 4096, file);
    fclose(file);
    return bytes;
}

/* A module's process: its module, instance and runtime, in the test's store. */
typedef struct Process
{
    uint8_t* bytes;
    WmModule* module;
    WmInstance* instance;
    WmRuntime* runtime;
} Process;

static int start(Process* p, const char* path)
{
    uint32_t size = 0u;
    memset(p, 0, sizeof(*p));
    p->bytes = load(path, &size);
    p->runtime = wm_runtime_new(test_store(), 1024, 16);
    return p->runtime && !wm_module_load(&p->module, test_store(), p->bytes, size) &&
           !wm_instance_new(&p->instance, test_store(), p->module, p->runtime, wm_host_imports_resolve, p->module);
}

static void stop(Process* p)
{
    test_instance_free(p->instance);
    wm_module_free(p->module);
    wm_runtime_free(p->runtime);
    free(p->bytes);
}

/* An object left as it was refused: nothing bound. */
static int empty(const WmWasmObject* o)
{
    static const WmWasmObject zero;
    return !memcmp(o, &zero, sizeof(zero));
}

/* ---- Buffers (decision 69): a kind whose methods take the caller's bytes ---- */

enum
{
    BYTES_SUM,
    BYTES_FILL,
    BYTES_COPY
};
static const WmMethod bytes_methods[] = {{"sum", "i(b)"}, {"fill", "i(Bi)"}, {"copy", "i(bB)"}};
static int bytes_attach(WmEngine* engine, const WmPart* part)
{
    (void)engine, (void)part;
    return 0;
}
static const WmPartKind bytes = {.name = "bytes", .attach = bytes_attach, .methods = bytes_methods,
                                 .method_count = WM_COUNT(bytes_methods)};

static int64_t native_sum(const WmObject* self, uint32_t method, const uint32_t* args)
{
    const uint8_t* data = (const uint8_t*)wm_args_pointer(args);
    int32_t sum = 0;
    (void)self, (void)method;
    for (uint32_t i = 0u; i < args[WM_POINTER_CELLS]; ++i)
        sum += data[i];
    return sum;
}

static int64_t native_fill(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    memset(wm_args_pointer(args), (int)args[WM_POINTER_CELLS + 1u], args[WM_POINTER_CELLS]);
    return args[WM_POINTER_CELLS];
}

static int64_t native_copy(const WmObject* self, uint32_t method, const uint32_t* args)
{
    const uint8_t* from = (const uint8_t*)wm_args_pointer(args);
    uint32_t n = args[WM_POINTER_CELLS], m = args[2u * WM_POINTER_CELLS + 1u];
    uint8_t* to = (uint8_t*)wm_args_pointer(args + WM_POINTER_CELLS + 1u);
    (void)self, (void)method;
    if (n > m)
        return -7;
    for (uint32_t i = 0u; i < n; ++i)
        to[i] = from[n - 1u - i];
    return n;
}

static const WmMethodCall native_bytes_calls[] = {native_sum, native_fill, native_copy};
static const WmObject native_bytes = {&bytes, native_bytes_calls};

/* One client through an object of the bytes kind: its answers and the bytes it got back, in trace. */
static uint32_t drive_bytes(const WmObject* object, uint32_t trace[64])
{
    static const uint8_t text[] = "objects";
    uint8_t big[300], out[16], back[8];
    uint32_t args[2u * WM_POINTER_CELLS + 2u], n = 0u, sum = 0u;

    for (uint32_t i = 0u; i < sizeof(big); ++i)
        big[i] = (uint8_t)i, sum += (uint8_t)i;
    wm_args_set_pointer(args, text), args[WM_POINTER_CELLS] = 7u;
    trace[n++] = (uint32_t)wm_object_call(object, BYTES_SUM, args);
    /* Bigger than any call before: the area grows. */
    wm_args_set_pointer(args, big), args[WM_POINTER_CELLS] = sizeof(big);
    trace[n++] = (uint32_t)wm_object_call(object, BYTES_SUM, args) == sum;
    wm_args_set_pointer(args, NULL), args[WM_POINTER_CELLS] = 0u;
    trace[n++] = (uint32_t)wm_object_call(object, BYTES_SUM, args);
    memset(out, 0, sizeof(out));
    wm_args_set_pointer(args, out), args[WM_POINTER_CELLS] = 5u, args[WM_POINTER_CELLS + 1u] = 0xA5u;
    trace[n++] = (uint32_t)wm_object_call(object, BYTES_FILL, args);
    for (uint32_t i = 0u; i < 6u; ++i)
        trace[n++] = out[i];
    wm_args_set_pointer(args, text), args[WM_POINTER_CELLS] = 7u;
    wm_args_set_pointer(args + WM_POINTER_CELLS + 1u, back), args[2u * WM_POINTER_CELLS + 1u] = sizeof(back);
    memset(back, 0, sizeof(back));
    trace[n++] = (uint32_t)wm_object_call(object, BYTES_COPY, args);
    for (uint32_t i = 0u; i < sizeof(back); ++i)
        trace[n++] = back[i];
    args[WM_POINTER_CELLS] = 7u, args[2u * WM_POINTER_CELLS + 1u] = 3u;
    trace[n++] = (uint32_t)wm_object_call(object, BYTES_COPY, args);
    return n;
}

int main(void)
{
    static const uint32_t expected[] = {5u, 0u, 12u, 0u, (uint32_t)-2, 0xFFFFFFFFu, 12u, 0u, 0xFFFFFFFAu, 0xFFFFFFFDu,
                                        (uint32_t)-WM_ETRAPPED, 0xFFFFFFFFu, 4u, 0u, 12u, 0u, 0u};
    uint32_t from_native[24], from_wasm[24], native_count, wasm_count;
    WmWasmObject object, refused;
    Process p, bad;

    check(!wm_part_attach(&env.part), "the host's env.pause");

    native_count = drive(&native.part, from_native);
    check(native_count == WM_COUNT(expected) && !memcmp(from_native, expected, sizeof(expected)),
          "a native object: answers of an i32 and an i64, the kind's error, a trap, then on");

    check(start(&p, "test/objects.wasm") && !wm_object_wasm(&object, &counter, p.instance, p.runtime) &&
              object.object.part == &counter,
          "a .wasm module's exports made an object of the same kind");
    wasm_count = drive(&object.object.part, from_wasm);
    check(wasm_count == native_count && !memcmp(from_wasm, from_native, native_count * sizeof(uint32_t)),
          "the same client through the .wasm object: the same answers");
    check(g_pauses == 2, "each total paused, a stop the call went on from");
    check(!wm_is_suspended(p.runtime), "the runtime is left with no call suspended");

    check(wm_object_wasm(&refused, &nothing, p.instance, p.runtime) == -WM_EINVAL &&
              wm_last_reason() == WM_REASON_OBJECT_METHODS && empty(&refused),
          "a kind of no methods: refused, nothing bound");
    wm_set_fuel(p.runtime, 1000u);
    check(wm_object_wasm(&refused, &counter, p.instance, p.runtime) == -WM_EINVAL &&
              wm_last_reason() == WM_REASON_OBJECT_RUNTIME_FUEL && empty(&refused),
          "a runtime that limits fuel: refused, nothing bound");
    stop(&p);

    {
        static const WmMethodCall no_add_calls[] = {NULL, native_total, native_scale, native_check};
        static const WmObject no_add = {&counter, no_add_calls};
        uint32_t reason = 0u;
        check(start(&bad, "test/objects_missing.wasm") && (reason = wm_last_reason(), 1) &&
                  !wm_object_wasm(&refused, &counter, bad.instance, bad.runtime) && wm_last_reason() == reason &&
                  refused.calls[COUNTER_ADD] && !refused.calls[COUNTER_SCALE] && !refused.funcs[COUNTER_SCALE] &&
                  !wm_part_attach(&refused.object.part) && !wm_part_detach(&refused.object.part),
              "a method not exported: NULL, as in a native object, and the kind takes it");
        stop(&bad);
        check(wm_part_attach(&no_add.part) == -WM_EINVAL, "an object without a method its kind needs: refused");
    }
    check(start(&bad, "test/objects_mismatch.wasm") &&
              wm_object_wasm(&refused, &counter, bad.instance, bad.runtime) == -WM_EUNLINKABLE &&
              wm_last_reason() == WM_REASON_OBJECT_EXPORT_TYPE && empty(&refused),
          "an export of another type: refused, nothing bound");
    stop(&bad);

    {
        static const uint32_t expected[] = {7u * 0u + 'o' + 'b' + 'j' + 'e' + 'c' + 't' + 's', 1u, 0u, 5u, 0xA5u, 0xA5u,
                                            0xA5u, 0xA5u, 0xA5u, 0u, 7u, 's', 't', 'c', 'e', 'j', 'b', 'o', 0u,
                                            (uint32_t)-7};
        uint32_t from_native_bytes[64], from_wasm_bytes[64], count, area = 0u;
        WmWasmObject wasm_bytes;
        count = drive_bytes(&native_bytes, from_native_bytes);
        check(count == WM_COUNT(expected) && !memcmp(from_native_bytes, expected, sizeof(expected)),
              "a native object's buffers: bytes read, written, both, none, and the kind's error");
        check(start(&p, "test/objects_bytes.wasm") && !wm_object_wasm(&wasm_bytes, &bytes, p.instance, p.runtime) &&
                  wasm_bytes.realloc && wasm_bytes.memory,
              "a .wasm module's exports with buffers made an object, its cabi_realloc and memory bound");
        count = drive_bytes(&wasm_bytes.object, from_wasm_bytes);
        area = wasm_bytes.area_bytes;
        check(count == WM_COUNT(expected) && !memcmp(from_wasm_bytes, expected, sizeof(expected)),
              "the same client through the .wasm object: the same answers and bytes, copied in and out");
        check(area == 304u, "the area grew once to the biggest call (300 bytes, 8-aligned) and was kept");
        stop(&p);
        check(start(&bad, "test/objects_bytes_norealloc.wasm") &&
                  wm_object_wasm(&wasm_bytes, &bytes, bad.instance, bad.runtime) == -WM_EUNLINKABLE &&
                  wm_last_reason() == WM_REASON_OBJECT_NO_REALLOC && empty(&wasm_bytes),
              "buffers without cabi_realloc: refused, nothing bound");
        stop(&bad);
    }

    {
        /* Handles (decision 70): code images as a .wasm object, told of modules by number. */
        uint32_t size = 0u, arg, answer[1];
        uint8_t* bytes = load("test/objects.wasm", &size);
        WmModule *a = NULL, *b = NULL, *c = NULL;
        WmWasmObject images;
        WmFunc *kept, *live;
        check(start(&p, "test/objects_images.wasm") && !wm_object_wasm(&images, &wm_code_images, p.instance, p.runtime) &&
                  !wm_part_attach(&images.object.part),
              "code images of a .wasm module's exports attached");
        kept = export_func(p.instance, "size"), live = export_func(p.instance, "live");
        check(!wm_module_load(&a, test_store(), bytes, size) && !wm_module_load(&b, test_store(), bytes, size) &&
                  images.handle_count >= 2u && images.handles[0] == a && images.handles[1] == b,
              "two modules loaded: numbers 1 and 2");
        wm_module_free(a);
        check(!images.handles[0] && images.handles[1] == b, "the first freed (H): its number free again");
        check(!wm_module_load(&c, test_store(), bytes, size) && images.handles[0] == c, "a third takes number 1");
        arg = 1u;
        check(!wm_call(p.runtime, kept, &arg, answer) && answer[0] == size && !wm_call(p.runtime, live, NULL, answer) &&
                  answer[0] == 2u,
              "the module kept the bytes' size by number, and two live");
        wm_module_free(b), wm_module_free(c);
        check(!wm_call(p.runtime, live, NULL, answer) && answer[0] == 0u && !images.handles[0] && !images.handles[1],
              "all freed: none kept, every number free");
        check(!wm_part_detach(&images.object.part), "detached");
        wm_object_wasm_free(&images);
        check(empty(&images), "its table freed, the object zeros");
        stop(&p);
        free(bytes);
    }
    {
        static const WmMethodCall lacking[] = {NULL, NULL};
        WmObject images = {&wm_code_images, lacking};
        check(wm_part_attach(&images.part) == -WM_EINVAL && wm_last_reason() == WM_REASON_OBJECT_METHOD_MISSING,
              "code images without its methods refused");
    }

    wm_part_detach(&env.part);
    return summary();
}
