/*
 * What every test here shares: a check that prints PASS or FAIL and counts
 * failures, an export by name, and the last line with the exit code.
 * Included once, by the test's own .c file.
 */
#ifndef WM_TEST_H
#define WM_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../include/wm.h"
/* The engine's own tests: what its parts attach too (wm_paging_add, wm_set_allocator, ...). */
#include "../source/wm_internal.h"

static int g_failures;

/* What a result says, for a message: the last reason's text (the engine's texts attached), or ok or stopped. */
static inline const char* why(int r)
{
    static int attached;
    if (!attached)
        attached = 1, wm_part_attach(&wm_error_texts.part);
    return r < 0 ? wm_reason_text(wm_last_reason()) : r > 0 ? "stopped" : "ok";
}

static inline void check(int ok, const char* what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    g_failures += !ok;
}

/*
 * The store a test's objects are made in when it needs no store of its own
 * (decision 25): made on first use, freed when the program exits.
 */
static inline WmStore* test_store(void)
{
    static WmStore* store;
    if (!store)
        store = wm_store_new(NULL);
    return store;
}

/* An instance and the memory it made, for a test that counts what is freed: an instance's memory is its store's. */
static inline void test_instance_free(WmInstance* instance)
{
    WmMemory* memory = instance ? wm_instance_memory(instance) : NULL;
    wm_instance_free(instance);
    wm_memory_free(memory);
}

/* The function an instance exports by that name, or NULL. */
static inline WmFunc* export_func(WmInstance* inst, const char* name)
{
    WmExtern f;
    return wm_instance_export(inst, name, (uint32_t)strlen(name), &f) ? NULL : f.as.func;
}

/*
 * A test pager's storage: a copy of each frame it is given, found by the
 * frame's memory and index (a pager places frames as it likes; here, the
 * heap and a table by hash, linear probing, entries moved back on delete).
 */
typedef struct TestCopy
{
    WmMemory* memory; /* NULL: a free entry */
    uint32_t index;
    uint8_t* bytes;
} TestCopy;
#define TEST_COPIES 16384u

static inline TestCopy* test_copies(void)
{
    static TestCopy copies[TEST_COPIES];
    return copies;
}

static inline uint32_t test_copy_home(const WmMemory* memory, uint32_t index)
{
    return (uint32_t)(((uintptr_t)memory >> 4) * 31u + index) * 2654435761u % TEST_COPIES;
}

/* The copy of frame index of memory; with make, a new one when it has none. NULL: none, or no room. */
static inline TestCopy* test_copy(WmMemory* memory, uint32_t index, int make)
{
    TestCopy* copies = test_copies();
    uint32_t at = test_copy_home(memory, index);
    for (uint32_t n = 0; n < TEST_COPIES; ++n, at = (at + 1u) % TEST_COPIES)
    {
        if (copies[at].memory == memory && copies[at].index == index)
            return &copies[at];
        if (!copies[at].memory)
        {
            if (!make || !(copies[at].bytes = (uint8_t*)malloc(wm_frame_size())))
                return NULL;
            copies[at].memory = memory, copies[at].index = index;
            return &copies[at];
        }
    }
    return NULL;
}

/* The copy of frame index of memory goes, if it has one; the entries after it move back to keep the probes whole. */
static inline void test_copy_drop(WmMemory* memory, uint32_t index)
{
    TestCopy* copies = test_copies();
    TestCopy* copy = test_copy(memory, index, 0);
    uint32_t hole, at;
    if (!copy)
        return;
    free(copy->bytes);
    hole = (uint32_t)(copy - copies);
    for (at = (hole + 1u) % TEST_COPIES; copies[at].memory; at = (at + 1u) % TEST_COPIES)
    {
        uint32_t home = test_copy_home(copies[at].memory, copies[at].index);
        if ((at - home + TEST_COPIES) % TEST_COPIES >= (at - hole + TEST_COPIES) % TEST_COPIES)
        {
            copies[hole] = copies[at];
            hole = at;
        }
    }
    copies[hole].memory = NULL;
    copies[hole].bytes = NULL;
}

/* Copies held now. */
static inline uint32_t test_copy_count(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < TEST_COPIES; ++i)
        n += test_copies()[i].memory != NULL;
    return n;
}

/* The last line, and main's return value. */
static inline int summary(void)
{
    printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures != 0;
}

#endif
