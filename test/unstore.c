/* A host empties a store: a frame's copy is forgotten, the frame comes back with its bytes and is written anew. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test.h"

static uint32_t g_writes, g_drops;

static int reserve(void* context, int32_t frames)
{
    (void)context, (void)frames;
    return 1;
}

static int room(void* context, int again)
{
    (void)context, (void)again;
    return 1;
}

static int write(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame)
{
    TestCopy* copy;
    (void)context;
    if (!(copy = test_copy(memory, index, 1)))
        return wm_fail(WM_ENOMEM, WM_REASON_NONE) /* no room */;
    memcpy(copy->bytes, frame, wm_frame_size());
    ++g_writes;
    return 0;
}

static int read(void* context, WmMemory* memory, uint32_t index, uint8_t* frame)
{
    (void)context;
    memcpy(frame, test_copy(memory, index, 0)->bytes, wm_frame_size());
    return 0;
}

static void drop(void* context, WmMemory* memory, uint32_t index)
{
    (void)context;
    test_copy_drop(memory, index);
    ++g_drops;
}

int main(void)
{
    wm_fast_add();
    wm_paging_add();
    static const WmPager pager = { &wm_pager, NULL, reserve, room, write, read, drop, NULL, NULL, NULL, NULL };
    WmMemory* memory;
    uint8_t byte = 0;
    wm_set_pager(&pager);
    memory = wm_memory_new(test_store(), 1, 4, 16);
    check(memory != NULL && wm_memory_frames(memory) > 1, "a paged memory");
    if (!memory)
        return 1;
    check(!wm_memory_write(memory, 5, "x", 1), "write to frame 0");
    check(!wm_memory_frame_take(memory, 0) && test_copy(memory, 0, 0) && g_writes == 1, "frame 0 leaves RAM into storage");
    check(wm_memory_stored(memory) == wm_frame_size(), "it is only in the store");
    check(!wm_memory_frame_unstore(memory, 0), "forget its copy");
    check(!test_copy(memory, 0, 0) && g_drops == 1, "the copy is dropped");
    check(wm_memory_stored(memory) == 0 && !wm_memory_read(memory, 5, &byte, 1) && byte == 'x',
          "the frame is back in RAM with its bytes");
    check(!wm_memory_frame_take(memory, 0) && test_copy(memory, 0, 0) && g_writes == 2,
          "it counts as dirty: leaving again, it is written anew");
    check(!wm_memory_read(memory, 5, &byte, 1) && byte == 'x', "and reads back the same");
    check(!wm_memory_frame_unstore(memory, 1) && g_drops == 1, "a frame without a copy: nothing to do");
    wm_memory_free(memory);
    check(test_copy_count() == 0 && g_drops == 2, "freeing the memory drops its copies");
    wm_set_pager(NULL);
    return summary();
}
