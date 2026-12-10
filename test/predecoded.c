/*
 * A plain optimized build must predecode: otherwise every program runs in
 * place, two to three times slower, and nothing else would say so. Only
 * once the register loop is added (decision 29): a module instantiated
 * before runs in place for good, and has no code image.
 */
#include <stdio.h>
#include "../include/wm.h"
#include "../source/wm_internal.h" /* the engine's own test: its parts' functions too */

/* The store this program's objects are made in (decision 25): one for the whole run. */
static WmStore* test_store(void)
{
    static WmStore* store;
    if (!store)
        store = wm_store_new(NULL);
    return store;
}

int main(int argc, char** argv)
{
    static uint8_t bytes[4096];
    static const uint32_t image[64];
    FILE* f = fopen(argc > 1 ? argv[1] : "test/paged.wasm", "rb");
    uint32_t size = f ? (uint32_t)fread(bytes, 1, sizeof(bytes), f) : 0;
    WmModule* before = NULL;
    WmModule* module = NULL;
    WmInstance* first = NULL;
    WmInstance* inst = NULL;
    WmRuntime* rt = wm_runtime_new(test_store(), 64u * 1024u, 100u);
    int why;
    int failed = 0;
    if (f)
        fclose(f);
    if (!size || wm_module_load(&before, NULL, bytes, size) || wm_instance_new(&first, test_store(), before, rt, NULL, NULL))
    {
        printf("FAIL load the module\n");
        return 1;
    }
    why = wm_module_predecoded(before);
    failed |= !why;
    printf("%s in place without the register loop%s%s\n", why ? "PASS" : "FAIL", why ? ": " : "", why ? wm_reason_text(wm_last_reason()) : "");
    why = wm_code_image_map(before, image, sizeof(image));
    failed |= !why;
    printf("%s no code image without the register loop\n", why ? "PASS" : "FAIL");

    wm_fast_add();
    if (wm_module_load(&module, NULL, bytes, size) || wm_instance_new(&inst, test_store(), module, rt, NULL, NULL))
    {
        printf("FAIL load the module again\n");
        return 1;
    }
    why = wm_module_predecoded(module);
    failed |= why != 0;
    printf("%s predecoded%s%s\n", why ? "FAIL" : "PASS", why ? ": " : "", why ? wm_reason_text(wm_last_reason()) : "");
    failed |= !wm_module_predecoded(before);
    printf("%s one instantiated before stays in place\n", wm_module_predecoded(before) ? "PASS" : "FAIL");
    wm_instance_free(inst);
    wm_module_free(module);
    wm_instance_free(first);
    wm_module_free(before);
    wm_runtime_free(rt);
    return failed;
}
