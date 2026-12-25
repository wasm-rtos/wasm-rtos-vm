/*
 * Swapping: with a pager every memory is paged, frames come into RAM when
 * touched, and the pager takes them out into its storage and brings them
 * back. Here RAM holds 3 frames, so nearly every access swaps.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test.h"
#include "../source/wm_internal.h"

/* Frames RAM holds: 3, or 1 when the memory is only a few large frames. */
#define BUDGET (FRAMES >= 16u ? 3u : 1u)
/* The 4 pages the test grows to, in frames. */
#define FRAMES (4u * 65536u / wm_frame_size())
/* The frames fill and sum touch: they go 4 KiB at a time. */
#define TOUCHED (wm_frame_size() < 4096u ? 64u : FRAMES)

/* Frames promised to memories, and how many the pager will promise. */
static int32_t g_reserved, g_reserve_limit = 1 << 30;
static unsigned long g_taken, g_back, g_written;
/* Dirty frames being written in the background: at most MAX_WRITES, ended by end_write. */
#define MAX_WRITES 4u
static struct
{
    uint8_t* to;
    const uint8_t* frame;
    WmMemory* memory;
    uint32_t index;
} g_writes[MAX_WRITES];
static uint32_t g_writing;
static unsigned long g_write_starts;
static uint32_t g_most_resident;
static void end_write(uint32_t i, int tell);

static int reserve(void* context, int32_t frames)
{
    (void)context;
    if (frames > 0 && g_reserved + frames > g_reserve_limit)
        return 0;
    g_reserved += frames;
    return 1;
}

/* CLOCK over every frame of every memory with the pager. */
static int take_one(void)
{
    WmMemory* m;
    uint32_t at;
    for (uint32_t step = 0; step < 3u * wm_pager_resident() && wm_pager_hand(&m, &at); ++step)
        if (wm_memory_frame_look(m, at) == 0)
        {
            int r = wm_memory_frame_take(m, at);
            if (!r || r == WM_STOP_PAGE)
                return (int)++g_taken;
        }
    return 0;
}

static int room(void* context, int again)
{
    (void)context;
    if (again)
    {
        /* No heap left: a write in flight ends, and its frame's RAM goes. */
        if (g_writing)
        {
            end_write(0, 1);
            return 1;
        }
        return take_one();
    }
    /* Frames being written are on their way out: they do not count against the budget. */
    while (wm_pager_resident() - g_writing >= BUDGET)
    {
        if (g_writing == MAX_WRITES)
            end_write(0, 1);
        else if (!take_one())
            break;
    }
    if (wm_pager_resident() + 1u > g_most_resident)
        g_most_resident = wm_pager_resident() + 1u;
    return 1;
}

static int store(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame)
{
    TestCopy* copy;
    (void)context;
    ++g_written;
    if (!(copy = test_copy(memory, index, 1)))
        return wm_fail(WM_ENOMEM, WM_REASON_NONE) /* storage full */;
    memcpy(copy->bytes, frame, wm_frame_size());
    return 0;
}

/* The storage gives nothing back. */
static int g_broken;

static int load(void* context, WmMemory* memory, uint32_t index, uint8_t* frame)
{
    (void)context;
    if (g_broken)
        return wm_fail(WM_EIO, WM_REASON_NONE);
    memcpy(frame, test_copy(memory, index, 0)->bytes, wm_frame_size());
    ++g_back;
    return 0;
}

static void drop(void* context, WmMemory* memory, uint32_t index)
{
    (void)context;
    test_copy_drop(memory, index);
}

/*
 * Reading in the background: read_start only notes the read, and the test
 * ends it later (as storage would, with DMA or another thread).
 */
static struct
{
    int on;
    uint8_t* frame;
    WmMemory* memory;
    uint32_t index;
} g_loading;
static unsigned long g_waits;

static int read_start(void* context, WmMemory* memory, uint32_t index, uint8_t* frame)
{
    (void)context;
    /* One read at a time in the background; another is made at once. */
    if (g_loading.on)
        return load(context, memory, index, frame);
    g_loading.on = 1;
    g_loading.frame = frame;
    g_loading.memory = memory;
    g_loading.index = index;
    return WM_STOP_PAGE;
}

/* The read in flight ends: its bytes arrive. */
static void end_read(void)
{
    memcpy(g_loading.frame, test_copy(g_loading.memory, g_loading.index, 0)->bytes, wm_frame_size());
    ++g_back;
    g_loading.on = 0;
}

static int finish(void* context, WmMemory* memory, uint32_t index)
{
    (void)context;
    /* A write in flight: it ends now; the memory frees or keeps the frame itself. */
    for (uint32_t i = 0; i < g_writing; ++i)
        if (g_writes[i].memory == memory && g_writes[i].index == index)
        {
            end_write(i, 0);
            return 0;
        }
    if (!g_loading.on || g_loading.memory != memory || g_loading.index != index)
        return wm_fail(WM_ETRAPPED, WM_REASON_NONE) /* no such read */;
    end_read();
    return 0;
}

/* A write in the background: its place is taken now, the bytes go when it ends. */
static int write_start(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame)
{
    TestCopy* copy;
    (void)context;
    if (g_writing == MAX_WRITES)
        return store(context, memory, index, frame);
    if (!(copy = test_copy(memory, index, 1)))
        return wm_fail(WM_ENOMEM, WM_REASON_NONE) /* storage full */;
    g_writes[g_writing].to = copy->bytes;
    g_writes[g_writing].frame = frame;
    g_writes[g_writing].memory = memory;
    g_writes[g_writing].index = index;
    ++g_writing;
    ++g_write_starts;
    return WM_STOP_PAGE;
}

/* Write i ends: its bytes reach storage, and the memory hears of it if tell. */
static void end_write(uint32_t i, int tell)
{
    WmMemory* memory = g_writes[i].memory;
    uint32_t index = g_writes[i].index;
    memcpy(g_writes[i].to, g_writes[i].frame, wm_frame_size());
    ++g_written;
    for (--g_writing; i < g_writing; ++i)
        g_writes[i] = g_writes[i + 1];
    if (tell)
        wm_memory_frame_stored(memory, index, 0);
}

#if WM_HAS_SNAPSHOTS
static uint8_t g_image[1u << 20];
static uint32_t g_length, g_at;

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

/* A call of sum over pages of inst's memory, stopped after so much fuel: 1. */
static int stopped(WmRuntime* rt, WmInstance* inst, uint32_t pages, uint32_t fuel)
{
    wm_set_fuel(rt, fuel);
    return wm_call(rt, export_func(inst, "sum"), &pages, &pages) == WM_STOP_FUEL;
}

static int save(WmRuntime* rt, WmInstance* inst)
{
    g_length = g_at = 0;
    return wm_snapshot_write(rt, inst, put, NULL);
}

/* A snapshot reads a memory a frame at a time, wherever its frames are. */
static void snapshots(WmModule* module, WmInstance* inst)
{
    WmRuntime* rt = wm_runtime_new(test_store(), 64u * 1024u, 100u);
    WmRuntime* there = wm_runtime_new(test_store(), 64u * 1024u, 100u);
    WmInstance *to = NULL, *fresh = NULL;
    uint32_t same = 0;
    check(stopped(rt, inst, 4, 100) && !save(rt, inst) && wm_pager_resident() <= BUDGET, "a call over a swapped memory is saved, RAM within the budget");
    check(!wm_instance_new(&to, test_store(), module, there, NULL, NULL) && !wm_snapshot_read(there, to, get, NULL), "and read into another instance");
    for (uint32_t at = 0; to && at < 4u * 65536u; at += 4)
    {
        uint32_t a = 1, b = 2;
        same += !wm_memory_read(wm_instance_memory(inst), at, &a, 4) && !wm_memory_read(wm_instance_memory(to), at, &b, 4) && a == b;
    }
    check(same == 65536u, "whose memory is the same to the byte");
    g_broken = 1;
    check(save(rt, inst) < 0, "a frame that cannot come back fails the snapshot: it is not written as zeros");
    g_broken = 0;
    check(!save(rt, inst), "once it can the call is saved");
    check(!wm_instance_new(&fresh, test_store(), module, there, NULL, NULL) && stopped(rt, fresh, 1, 1) && !save(rt, fresh) &&
              wm_memory_resident(wm_instance_memory(fresh)) == 0,
          "a snapshot makes no frame of a memory never touched");
    test_instance_free(fresh);
    test_instance_free(to);
    wm_runtime_free(there);
    wm_runtime_free(rt);
}
#endif

static WmPager g_pager = {&wm_pager, NULL, reserve, room, store, load, drop, NULL, NULL, NULL};

/* A call that waits for frames: each time, the read ends and the call goes on. */
static uint32_t call_waiting(WmRuntime* rt, WmInstance* inst, const char* name, uint32_t a)
{
    WmExtern f;
    uint32_t args[3] = {a, 0, 0};
    uint32_t result = 0xDEADBEEFu;
    int r;
    if (wm_instance_export(inst, name, (uint32_t)strlen(name), &f))
        return 0xDEADBEEFu;
    for (r = wm_call(rt, f.as.func, args, &result); r == WM_STOP_PAGE; r = wm_resume(rt, &result))
    {
        WmMemory* memory = g_loading.memory;
        uint32_t index = g_loading.index;
        ++g_waits;
        if (!g_loading.on)
            return 0xDEADBEEFu;
        end_read();
        wm_memory_frame_loaded(memory, index, 0);
    }
    if (r)
        printf("  %s: %s\n", name, why(r));
    return result;
}

static uint32_t call1(WmRuntime* rt, WmInstance* inst, const char* name, uint32_t a, uint32_t b, uint32_t c)
{
    WmExtern f;
    uint32_t args[3] = {a, b, c};
    uint32_t result = 0xDEADBEEFu;
    int r;
    if (wm_instance_export(inst, name, (uint32_t)strlen(name), &f))
        return 0xDEADBEEFu;
    if ((r = wm_call(rt, f.as.func, args, &result)))
        printf("  %s: %s\n", name, why(r));
    return result;
}

int main(int argc, char** argv)
{
    wm_paging_add();
    static uint8_t bytes[4096];
    FILE* f = fopen(argc > 1 ? argv[1] : "test/paged.wasm", "rb");
    uint32_t size = f ? (uint32_t)fread(bytes, 1, sizeof(bytes), f) : 0;
    WmModule* module = NULL;
    WmInstance* inst = NULL;
    WmInstance* other = NULL;
    WmRuntime* rt = wm_runtime_new(test_store(), 64u * 1024u, 100u);
    WmMemory* memory;
    uint32_t sum, value = 0;
    uint8_t* p = NULL;
    if (f)
        fclose(f);

    wm_set_pager(&g_pager);
    check(size && !wm_module_load(&module, NULL, bytes, size), "load the module");
    check(module && !wm_instance_new(&inst, test_store(), module, rt, NULL, NULL), "instantiate");
    if (!inst)
        return 1;
    memory = wm_instance_memory(inst);
    check(wm_memory_data(memory, NULL) == NULL && g_reserved == (int32_t)(65536u / wm_frame_size()),
          "the memory is paged, its frames reserved");
    check(wm_memory_resident(memory) == 0, "no frame is in RAM before it is touched");

    /* 4 pages, 64 frames, through 3 frames of RAM. */
    check(call1(rt, inst, "grow", 3, 0, 0) == 1 && g_reserved == (int32_t)FRAMES, "memory.grow reserves the new frames");
    check(wm_memory_resident(memory) == 0, "growing makes no frame");
    call1(rt, inst, "fill", 4, 0, 0);
    check(wm_pager_resident() <= BUDGET && g_taken > 0, "filling the memory keeps RAM to the budget");
    sum = call1(rt, inst, "sum", 4, 0, 0);
    check(sum == call1(rt, inst, "sum", 4, 0, 0) && g_back > 0, "frames come back with what was written");
    check(wm_memory_stored(memory) > 0 && wm_memory_stored(memory) + wm_memory_resident(memory) <= 4 * 65536,
          "the memory is part in RAM, part stored");
    check(call1(rt, inst, "peek", 4 * 65536 - 4, 0, 0) == 0, "an untouched page reads as zeros");
    {
        /* Reading only: frames leave RAM clean, so nothing is written but the few dirty at the start. */
        unsigned long written = g_written, taken = g_taken;
        call1(rt, inst, "sum", 4, 0, 0);
        check(g_taken - taken > TOUCHED / 2u && g_written - written <= BUDGET, "frames that were only read leave without a write");
    }

    {
        /* Frames the host fills with zeros leave without a write, give their copies back, and read as zeros. */
        static const uint8_t zeros[4096];
        unsigned long written;
        uint32_t used = test_copy_count();
        written = g_written;
        for (uint32_t at = 65536; at < 2u * 65536u; at += sizeof(zeros))
            wm_memory_write(memory, at, zeros, sizeof(zeros));
        call1(rt, inst, "sum", 4, 0, 0);
        check(g_written - written <= BUDGET, "frames of zeros leave RAM without a write");
        check(test_copy_count() < used, "and give their copies back");
        check(call1(rt, inst, "peek", 65536 + 8, 0, 0) == 0 && call1(rt, inst, "peek", 2 * 65536 - 4, 0, 0) == 0,
              "they read back as zeros");
        sum = call1(rt, inst, "sum", 4, 0, 0);
    }

#if WM_HAS_SNAPSHOTS
    snapshots(module, inst);
#endif

    /* A second memory shares the same RAM. */
    check(!wm_instance_new(&other, test_store(), module, rt, NULL, NULL), "instantiate a second memory");
    call1(rt, other, "fill", 1, 0, 0);
    check(call1(rt, inst, "sum", 4, 0, 0) == sum, "the first memory's contents survive the second one's use");
    check(wm_pager_resident() <= BUDGET, "both memories together keep to the budget");

    /* The host reads and writes swapped frames, and copies run across them. */
    value = 0x5EEDF00Du;
    check(!wm_memory_write(memory, 3 * 65536 + 4094, &value, 4) && call1(rt, inst, "peek", 3 * 65536 + 4094, 0, 0) == value,
          "a host write across swapped frames reads back");
    call1(rt, inst, "copy", 65536, 2 * 65536, 3 * 4096);
    check(call1(rt, inst, "peek", 65536, 0, 0) == call1(rt, inst, "peek", 2 * 65536, 0, 0),
          "memory.copy between swapped frames");

    /* A pinned frame stays in RAM: a host may keep a pointer into it. */
    check(!wm_memory_pin(memory, 100, 8, 1) && !wm_memory_pointer(memory, 100, 8, &p) && p, "pin a range");
    memcpy(p, "PINNED!!", 8);
    call1(rt, inst, "sum", 4, 0, 0);
    check(memcmp(p, "PINNED!!", 8) == 0 && wm_memory_frame_look(memory, 0) < 0, "a pinned frame is never taken");
    check(!wm_memory_pin(memory, 100, 8, -1) && wm_memory_frame_look(memory, 0) >= 0, "unpinned, it may go again");

    /* The pager may say no: memory.grow fails and nothing changes. */
    g_reserve_limit = g_reserved;
    check(call1(rt, inst, "grow", 1, 0, 0) == 0xFFFFFFFFu, "memory.grow fails when the pager reserves no more");
    g_reserve_limit = 1 << 30;
    check(call1(rt, inst, "sum", 4, 0, 0) != 0xDEADBEEFu, "the memory still works");

    /*
     * Frames read in the background: the call waits for each and goes on.
     */
    {
        WmExtern f;
        uint32_t expected = call1(rt, inst, "sum", 4, 0, 0);
        unsigned long back = g_back;
        /* A word fill wrote: its frame goes to storage. */
        uint32_t args[3] = {3 * 65536, 0, 0};
        uint32_t result = 0;
        uint32_t direct = 0;
        g_pager.read_start = read_start;
        g_pager.finish = finish;
        check(call_waiting(rt, inst, "sum", 4) == expected && g_waits > TOUCHED / 2u && g_back - back > TOUCHED / 2u,
              "a call that waits for frames read in the background gets the same sum");
        /* The host needs a frame still being read: it waits for that read. */
        call_waiting(rt, inst, "sum", 1); /* the end of the memory goes to storage */
        wm_instance_export(inst, "peek", 4, &f);
        check(wm_call(rt, f.as.func, args, &result) == WM_STOP_PAGE && g_loading.on,
              "a touch of a stored frame starts a read and waits");
        check(!wm_memory_read(memory, 3 * 65536, &direct, 4) && !g_loading.on,
              "a host read of that frame finishes the read first");
        check(wm_resume(rt, &result) == 0 && result == direct, "the waiting call then goes on and reads the same");
        check(!g_loading.on, "no read is left in flight");
        g_pager.read_start = NULL;
        g_pager.finish = NULL;
    }

    /* Dirty frames written in the background: the program goes on while they are written. */
    {
        uint32_t expected;
        unsigned long starts;
        WmMemory* writing_memory;
        uint32_t writing_index, word = 0;
        call1(rt, inst, "fill", 4, 0, 0);
        expected = call1(rt, inst, "sum", 4, 0, 0);
        g_pager.write_start = write_start;
        g_pager.finish = finish;
        g_most_resident = 0;
        starts = g_write_starts;
        call1(rt, inst, "fill", 4, 0, 0);
        check(call1(rt, inst, "sum", 4, 0, 0) == expected && g_write_starts - starts > TOUCHED / 2u,
              "frames written in the background read back the same");
        check(g_most_resident <= BUDGET + MAX_WRITES, "RAM holds the budget plus the frames being written");
        /* A frame being written that is touched stays in RAM. */
        call1(rt, inst, "fill", 4, 0, 0);
        check(g_writing > 0, "some writes are in flight");
        if (!g_writing)
            return 1;
        writing_memory = g_writes[g_writing - 1].memory;
        writing_index = g_writes[g_writing - 1].index;
        check(!wm_memory_read(writing_memory, writing_index * wm_frame_size(), &word, 4), "a frame being written reads");
        while (g_writing)
            end_write(0, 1);
        {
            uint32_t again = 0;
            check(!wm_memory_read(writing_memory, writing_index * wm_frame_size(), &again, 4) && again == word,
                  "and keeps what it had once its write ends");
        }
        check(wm_memory_frame_look(writing_memory, writing_index) >= 0, "touched while written, it stayed in RAM");
        /* Writes still in flight when the memory goes: they end first (below). */
        call1(rt, inst, "fill", 4, 0, 0);
        /* With a few large frames all may have been written: take one more out. */
        while (!g_writing && take_one())
            ;
        check(g_writing > 0, "writes are in flight as the memory is freed");
    }

    /*
     * More paged memories than address space numbers: the last ones get no
     * number and are never in the TLB, and still read and write right, page
     * 0 too (an empty TLB entry once passed for page 0 of such a memory).
     */
    {
        uint32_t spaces = wm_frame_size() / 8u < 512u ? wm_frame_size() / 8u : 512u;
        uint32_t count = spaces + 4u;
        WmInstance** many = (WmInstance**)calloc(count, sizeof(WmInstance*));
        uint32_t made = 0, right = 0;
        for (; many && made < count && !wm_instance_new(&many[made], test_store(), module, rt, NULL, NULL); ++made)
            ;
        for (uint32_t i = 0; i < made; ++i)
        {
            call1(rt, many[i], "fill", 1, 0, 0);
            right += call1(rt, many[i], "peek", 0, 0, 0) == 0 && call1(rt, many[i], "sum", 1, 0, 0) == call1(rt, many[0], "sum", 1, 0, 0);
        }
        check(made == count && right == count, "more memories than address space numbers all work, page 0 too");
        for (uint32_t i = 0; i < made; ++i)
            test_instance_free(many[i]);
        free(many);
    }

    /* Freeing a memory lets its RAM, copies and reservation go. */
    test_instance_free(other);
    test_instance_free(inst);
    check(g_reserved == 0 && wm_pager_resident() == 0 && test_copy_count() == 0 && !wm_memory_next(NULL),
          "freed memories leave no frames, copies or reservations");
    printf("  %lu frames taken out, %lu written, %lu brought back\n", g_taken, g_written, g_back);
    wm_module_free(module);
    wm_runtime_free(rt);
    wm_set_pager(NULL);
    return summary();
}
