/*
 * What the engine's files share: its structures and the functions each file
 * offers the others, in sections by topic, each naming the files that
 * implement it (docs/internals.md maps the files). How the engine is built
 * (its settings and the platform's attributes) is in wm_config.h; what a
 * host uses is wm.h.
 */
#ifndef WM_INTERNAL_H
#define WM_INTERNAL_H

#include "../include/wm.h"
#include "wm_config.h"

#include <stddef.h>
#include <string.h>

/* ---- Limits and bounds ------------------------------------------------------------------------------------------- */

#define WM_NONE 0xFFFFFFFFu

/* The most slots a function's parameters, or its results, take (WmFunc keeps them in 16 bits). */
#define WM_MAX_SLOTS 0xFFFFu
#define WM_PAGE_SIZE 65536u

/* Whether count items from start overrun size, without overflow. */
static inline int wm_out_of_bounds(uint32_t start, uint32_t count, wm_size size)
{
    return count > size || start > size - count;
}

/* ---- Failing (decision 37, wm_error.c) --------------------------------------------------------------------------- */

/* The code each reason fails with, from its line in wm_reasons.def. */
enum
{
#define WM_REASON(name, code, text) WM_CODE_OF_##name = WM_##code,
#include "../include/wm_reasons.def"
#undef WM_REASON
};
/*
 * Fails with a reason of wm_reasons.def: one argument at each of the
 * engine's many places of failure, its code from a table (wm_error.c). The
 * analyzer is shown the code as a constant, to see a failure is no success.
 */
int wm_fail_with(uint32_t reason);
#if defined(__clang_analyzer__)
#define WM_FAIL(name) (wm_fail_with(WM_REASON_##name), -WM_CODE_OF_##name)
#else
#define WM_FAIL(name) wm_fail_with(WM_REASON_##name)
#endif
/*
 * The same in the engine of the object that failed (wm_engine_of_store,
 * wm_engine_of_module), or of a call on an engine. Only with WM_STORE_BYTES
 * does an object have an engine other than the default one; without it,
 * the same code as WM_FAIL.
 */
#if WM_STORE_BYTES
int wm_fail_with_in(WmEngine* engine, uint32_t reason);
#if defined(__clang_analyzer__)
#define WM_FAIL_IN(engine, name) (wm_fail_with_in((engine), WM_REASON_##name), -WM_CODE_OF_##name)
#else
#define WM_FAIL_IN(engine, name) wm_fail_with_in((engine), WM_REASON_##name)
#endif
/* A code and reason in an engine (wm_fail_in), the reason kept there (wm_last_reason_in). */
#define wm_engine_fail(engine, code, reason) wm_fail_in((engine), (code), (reason))
#define wm_engine_reason(engine) wm_last_reason_in(engine)
#else
#define wm_fail_with_in(engine, reason) ((void)(engine), wm_fail_with(reason))
#define WM_FAIL_IN(engine, name) ((void)(engine), WM_FAIL(name))
#define wm_engine_fail(engine, code, reason) ((void)(engine), wm_fail((code), (reason)))
#define wm_engine_reason(engine) ((void)(engine), wm_last_reason())
#endif
/* The heap had no room: the one failure every part of the engine gives for it. */
#define E_MEMORY_IN(engine) WM_FAIL_IN(engine, OUT_OF_MEMORY)
/* Inside the engine only: an access the TLB cannot hold; a call that went into another instance. */
#define WM_STOP_EMULATE 13
#define WM_INTO 14
/* The trap a host function asked for (wm_trap) as it returns, its reason the last again: 0 for none. */
#define wm_host_trapped(rt)                                                                                    \
    ((rt)->host_trap ? wm_engine_fail(wm_runtime_engine(rt), -(rt)->host_trap, (rt)->host_reason) : 0)

/* ---- The engine's allocations, and what a store is charged (wm_store.c) ------------------------------------------ */

struct WmStore;
void* wm_malloc(size_t size);
void* wm_calloc(size_t count, size_t size);
void* wm_realloc(void* ptr, size_t size);
void wm_free(void* ptr);
#if WM_STORE_BYTES
/* Uncharged allocations that keep their engine through resize and free. */
void* wm_engine_malloc(WmEngine* engine, size_t size);
void* wm_engine_calloc(WmEngine* engine, size_t count, size_t size);
void* wm_engine_realloc(WmEngine* engine, void* ptr, size_t size);
/*
 * Allocations charged to a store (NULL: the engine's). Reallocation of an
 * existing pointer keeps its original charge. Only what goes with the
 * store, or before it, is charged to it.
 */
void* wm_store_malloc(struct WmStore* store, size_t size);
void* wm_store_calloc(struct WmStore* store, size_t count, size_t size);
void* wm_store_realloc(struct WmStore* store, void* ptr, size_t size);
#else
#define wm_engine_malloc(engine, size) ((void)(engine), wm_malloc(size))
#define wm_engine_calloc(engine, count, size) ((void)(engine), wm_calloc((count), (size)))
#define wm_engine_realloc(engine, ptr, size) ((void)(engine), wm_realloc((ptr), (size)))
#define wm_store_malloc(store, size) ((void)(store), wm_malloc(size))
#define wm_store_calloc(store, count, size) ((void)(store), wm_calloc((count), (size)))
#define wm_store_realloc(store, ptr, size) ((void)(store), wm_realloc((ptr), (size)))
#endif
/*
 * Whether a memory or table of store may grow by more bytes: the host is
 * asked (wm_set_store_growing) with what the store's memories and tables
 * then hold. Yes for an object of no store, or with no host function set:
 * the check is linked only into a build that sets one.
 */
int wm_store_may_grow(struct WmStore* store, uint8_t kind, size_t more);

/* ---- A module's bytes: numbers, opcodes, blocks (wm_exec.c, wm_module.c) ----------------------------------------- */

/*
 * LEB128 numbers of a validated (or trusted) module, read and stepped over:
 * no bounds or length checks (wm_module.c reads unchecked bytes itself).
 * Most fit in one byte: that case is in each file (as says), the rest one function.
 */
uint32_t wm_leb_u32_long(const uint8_t** p);
uint32_t wm_leb_s32_long(const uint8_t** p);
uint64_t wm_leb_s64(const uint8_t** p);
static inline uint32_t wm_leb_u32(const uint8_t** p)
{
    uint8_t byte = WM_RD8(*p);
    if (byte < 0x80u)
    {
        ++*p;
        return byte;
    }
    return wm_leb_u32_long(p);
}

/* WebAssembly's opcodes by name, and those after 0xFC (wm_defs.def). */
enum
{
#define WM_WASM(OP, NAME, name) WM_OP_##NAME = OP,
#define WM_WASM_ACCESS(OP, NAME, name, VALUE, SIZE, STORE, SIGNED) WM_OP_##NAME = OP,
#define WM_WASM_NUM(OP, NAME, name, OPERAND, ARITY, RESULT) WM_OP_##NAME = OP,
#include "wm_defs.def"
};
enum
{
#define WM_WASM_FC(SUB, NAME, name) WM_FC_##NAME = SUB,
#include "wm_defs.def"
};
/* Where the memory accesses and the numeric instructions start, unsigned as an index from an opcode is. */
#define WM_FIRST_ACCESS ((uint32_t)WM_OP_I32_LOAD)
#define WM_FIRST_NUMERIC ((uint32_t)WM_OP_I32_EQZ)

/* ---- A module: types, places in its functions (wm_module.c) ------------------------------------------------------ */

/* Counts of parameters, results and their slots: 16 bits with WM_SMALL_PROGRAMS (programs below 64 KiB). */
#if WM_SMALL_PROGRAMS
typedef uint16_t wm_count_t;
#else
typedef uint32_t wm_count_t;
#endif

/* A place in what a loop runs, as entries, return addresses and fibers have it: 16 bits with WM_SMALL_PROGRAMS. */
#if WM_SMALL_PROGRAMS
typedef uint16_t wm_place_t;
#else
typedef uint32_t wm_place_t;
#endif

#define WM_PROGRAM_MAX ((wm_count_t)~(wm_count_t)0)

typedef struct WmType
{
    const uint8_t* params;
    const uint8_t* results;
    wm_count_t param_count;
    wm_count_t result_count;
    wm_count_t param_slots;
    wm_count_t result_slots;
    /* The first type of the module equal to it: functions point there, so the same type is the same pointer. */
    wm_count_t canon;
} WmType;

typedef struct WmLimits
{
    uint32_t min;
    uint32_t max;
    uint8_t has_max;
    /* Memories only: log2 of the page size, 16 or (custom page sizes) 0. */
    uint8_t page_log2;
} WmLimits;

typedef struct WmTableType
{
    uint8_t type;
    WmLimits limits;
} WmTableType;

typedef struct WmGlobalType
{
    uint8_t type;
    uint8_t mutable_;
    /* Constant expression, NULL for imports. */
    const uint8_t* init;
} WmGlobalType;

typedef struct WmImport
{
    const uint8_t* module;
    const uint8_t* name;
    uint32_t module_length;
    uint32_t name_length;
    uint8_t kind;
    /* Index in the kind's index space. */
    uint32_t index;
} WmImport;

typedef struct WmExport
{
    const uint8_t* name;
    uint32_t name_length;
    uint8_t kind;
    uint32_t index;
} WmExport;

#define WM_SEGMENT_ACTIVE 0
#define WM_SEGMENT_PASSIVE 1
#define WM_SEGMENT_DECLARATIVE 2

typedef struct WmElemSegment
{
    uint8_t mode;
    uint8_t type;
    /* Items are constant expressions rather than function indices. */
    uint8_t expressions;
    uint32_t table;
    const uint8_t* offset;
    uint32_t count;
    const uint8_t* items;
} WmElemSegment;

typedef struct WmDataSegment
{
    uint8_t mode;
    const uint8_t* offset;
    const uint8_t* data;
    uint32_t size;
} WmDataSegment;

/* ---- Stores: what a process makes (wm_store.c) ------------------------------------------------------------------- */

/*
 * A store (decision 25): what a process made, freed with it. Each kind of
 * object in its own list, newest first; tables and globals made alone are
 * nodes around the object (WmStoreTable, WmStoreGlobal), so the ones an
 * instance embeds grow by nothing.
 */
/* First in every object a store can own: the store, and the next of its kind in the store's list. */
typedef struct WmOwned
{
    struct WmStore* store;
    struct WmOwned* next;
} WmOwned;

struct WmStore
{
    void* host;
    /* Each a list of WmOwned, first in WmInstance, WmMemory, WmRuntime, WmModule, WmStoreTable, WmStoreGlobal. */
    WmOwned* instances;
    WmOwned* memories;
    WmOwned* runtimes;
    WmOwned* modules;
    WmOwned* tables;
    WmOwned* globals;
#if WM_STORE_BYTES
    struct WmEngine* engine;
    size_t bytes;
    size_t peak;
    /* Freed while bytes were still charged to it: kept until they are, so nothing points at a store that is gone. */
    uint8_t freed;
#endif
};

/*
 * A store's lists (decision 25): an object joins the list of its kind in its
 * store, newest first, and leaves it when freed alone. list is the list's
 * place in WmStore (WM_LIST(instances)).
 */
#define WM_LIST(kind) offsetof(struct WmStore, kind)
void wm_store_link(struct WmStore* store, size_t list, WmOwned* object);
void wm_store_unlink(WmOwned* object, size_t list);

/* ---- The module (wm_module.c) ------------------------------------------------------------------------------------ */

struct WmModule
{
    /* The store it was loaded for (its own), or NULL: its engine's, shared by any store of that engine. */
    WmOwned owned;
#if WM_STORE_BYTES
    /* Its engine (decision 66): its store's, or the one it was loaded in, shared. */
    struct WmEngine* engine;
#endif
    const uint8_t* bytes;
    uint32_t size;
    /* Its instances, in any store; told to unused when the last goes. */
    uint32_t instance_count;
    void (*unused)(void* context, struct WmModule* module);
    void* unused_context;

    WmType* types;
    uint32_t type_count;
    WmImport* imports;
    uint32_t import_count;

    /* Type index of every function, imported ones first. */
    uint32_t* func_types;
    uint32_t func_count;
    uint32_t func_imports;
    /* The loop that runs its functions, what that made of them, and where each of its own begins there. */
    const struct WmLoop* loop;
    void* made;
    wm_place_t* entries;
    /* The functions' own bytes are written over: source has them, if any; the hash of what they were. */
    uint8_t code_gone;
    WmModuleRead* source;
    void* source_context;
    uint32_t hash;

    WmTableType* tables;
    uint32_t table_count;
    uint32_t table_imports;
    WmLimits memory;
    uint32_t memory_count;
    uint32_t memory_imports;
    WmGlobalType* globals;
    uint32_t global_count;
    uint32_t global_imports;

    WmExport* exports;
    uint32_t export_count;
    uint32_t start;
    WmElemSegment* elems;
    uint32_t elem_count;
    WmDataSegment* datas;
    uint32_t data_count;

    /* References can be on the value stack (in signatures, locals or operands): its layout follows WM_REF_SLOTS. */
    uint8_t stack_refs;
};

/* A module's type by index, as functions point to it: the first of the module equal to it. */
#define WM_TYPE(m, index) (&(m)->types[(m)->types[index].canon])

int wm_types_equal(const uint8_t* a, uint32_t a_count, const uint8_t* b, uint32_t b_count);
/* Program bytes (read with WM_RD8) against bytes in RAM. */
int wm_bytes_equal(const uint8_t* program, uint32_t program_count, const uint8_t* ram, uint32_t ram_count);
int wm_func_has_type(const WmFunc* f, const WmType* t);
/* The module's last instance went: its owner is told (it may free it). */
void wm_module_instance_gone(WmModule* module);

/* ---- What instances hold: functions, globals, tables, memories (wm_instance.c, wm_memory.c) ---------------------- */

struct WmFunc
{
    /* NULL for host functions. */
    WmInstance* instance;
    /* Its place on its module's tape, 0 for a host's and for an import nothing was linked to; its index there. */
    wm_place_t entry;
    wm_count_t index;
    /* Its module's type (WM_TYPE), or a host function's own, after it in the same block. */
    const WmType* type;
    /* The type's, here as every call needs them; a type has at most WM_MAX_SLOTS (wm_module.c). */
    uint16_t param_slots;
    uint16_t result_slots;
    WmHostFunction host;
    void* user;
};

struct WmGlobal
{
    uint8_t type;
    uint8_t mutable_;
    /* Made alone in a store: inside a WmStoreGlobal (in padding, no room taken). */
    uint8_t in_store;
    uint64_t value;
};

typedef struct WmStoreGlobal
{
    WmOwned owned;
    struct WmGlobal global;
} WmStoreGlobal;

/* Elements are references: an WmFunc pointer for funcref, the host's value for externref, 0 for null. */
struct WmTable
{
    uint8_t type;
    /* Made alone in a store: inside a WmStoreTable (in padding, no room taken). */
    uint8_t in_store;
    /* The store whose host is asked before it grows: its own, or its instance's; NULL for none. */
    struct WmStore* store;
    uint32_t size;
    uint32_t max;
    uintptr_t* elems;
};

typedef struct WmStoreTable
{
    WmOwned owned;
    struct WmTable table;
} WmStoreTable;

struct WmMemory
{
    /* Its store. */
    WmOwned owned;
    /* The memory in one block; NULL when it is paged. */
    uint8_t* data;
    uint32_t pages;
    uint32_t max_pages;
    uint8_t page_log2;
#if WM_HAS_MMU
    /* Its address space number in TLB keys, 1..WM_SPACES-2; WM_SPACE_UNCACHED when none was free (never cached). */
    uint16_t space;
    /* Paged: its frames of WM_FRAME bytes, those in RAM in table (decision 71). */
    uint32_t frame_count;
    /*
     * The frames in RAM, and only those: a table that grows with what is in
     * RAM, not with the memory (wm_paging.c). A frame with no entry is
     * untouched (zeros) or, with a pager, in its storage.
     */
    struct WmFrameEntry* table;
    uint32_t table_size;
    uint32_t table_count;
    /* A former one-block memory: its first block_frames frames are in it. */
    uint8_t* block;
    uint32_t block_frames;
    /*
     * Swapped by a pager: frames are made when touched. copies has a bit
     * per frame: the pager holds a copy of it (where is the pager's), which
     * a clean frame in RAM keeps too; a frame not in RAM with a copy is in
     * storage. next links the memories with a pager.
     */
    const struct WmPager* pager;
    uint32_t* copies;
    struct WmMemory* next;
    /*
     * Counts what may have changed its bytes (a run of its instance's code,
     * a host write, growing): a memory in one block has no dirty frames, so
     * its first copied frames have their copy in storage only while changes
     * is still copied_at (wm_memory_clean).
     */
    uint32_t changes;
    uint32_t copied_at;
    uint32_t copied;
    /* Frames of a block with a pager the host has pinned (wm_memory_pin): it does not leave RAM while any are. */
    uint32_t block_pins;
#endif
};

/* A memory's bytes may change: the copies wm_memory_clean made of a memory in one block may not hold. */
#if WM_HAS_MMU
#define WM_MEMORY_CHANGES(m) ((m) ? (void)++((WmMemory*)(m))->changes : (void)0)
#else
#define WM_MEMORY_CHANGES(m) ((void)0)
#endif

/* ---- Paged memory: frames, the TLB, the pager (wm_paging.c) ----------------------------------------------------- */

#if WM_HAS_MMU
#define WM_FRAME (1u << WM_FRAME_LOG2)
/* The address bits that name a frame. */
#define WM_FRAME_MASK ((uint32_t)~(WM_FRAME - 1u))
/*
 * Address space numbers fit the offset bits a frame address leaves free,
 * from bit 3 (an access's alignment bits are below). Two are kept back:
 * 0, which empty TLB entries carry, and WM_SPACE_UNCACHED, which a paged
 * memory gets when the others are all taken, and which no entry ever
 * carries: every key the fast loop makes can be a real one, so neither may
 * belong to a memory the TLB caches. That leaves 510 with 4 KiB frames, 30
 * with 256 bytes; a paged memory beyond them still works, without the TLB.
 */
#define WM_SPACE_BITS (WM_FRAME_LOG2 - 3u < 9u ? WM_FRAME_LOG2 - 3u : 9u)
#define WM_SPACES (1u << WM_SPACE_BITS)
#define WM_SPACE_UNCACHED (WM_SPACES - 1u)

/*
 * A TLB, as a CPU core has one: frames of paged memories, each entry tagged
 * with its memory's address space number in the key bits from 3 up, which
 * no frame address sets. An empty entry's tag is 0, which no key is, as
 * address space numbers start at 1. An engine shares one TLB among its
 * runtimes and runs on one thread at a time.
 */
#define WM_TLB_EMPTY 0u

/*
 * tag lets loads through, wtag stores: a frame a pager may store is entered
 * for stores only once it is dirty, so the first store to a clean frame
 * misses and marks it.
 */
typedef struct WmTlbEntry
{
    uint32_t tag;
    uint32_t wtag;
    /* The host address of an address ea in the frame is ea + addend, as in QEMU's TLB: no masking on a hit. */
    uintptr_t addend;
} WmTlbEntry;

typedef struct WmTlb
{
    WmTlbEntry entries[WM_TLB_ENTRIES];
} WmTlb;

/*
 * Paging is there once a host lists it (wm_paging, a pager or a frame pool;
 * decision 30): the memory functions reach paged memory only through
 * the owning engine's paging table, so a host that lists none links none of it, and every
 * memory is one block. NULL until then (but in a WM_MEMORY_ALWAYS_PAGED
 * build); a memory is paged only after it is set, so a paged memory means
 * it is.
 */
typedef struct WmPaging
{
    int (*make)(WmMemory* memory, WmStore* store, wm_size size);
    void (*release)(WmMemory* memory, WmEngine* engine);
    uint32_t (*grow)(WmMemory* memory, uint32_t old, uint32_t delta, uint32_t pages, wm_size size);
    uint32_t (*resident)(const WmMemory* memory);
    int (*pointer)(WmMemory* memory, uint32_t address, uint32_t length, uint8_t** out);
    int (*read)(WmMemory* memory, uint32_t address, uint8_t* to, uint32_t length);
    int (*write)(WmMemory* memory, uint32_t address, const uint8_t* from, uint32_t length);
    int (*fill)(WmMemory* memory, uint32_t address, uint8_t value, uint32_t length);
    /*
     * A frame to read from; NULL for one never touched (*untouched set), which reads as zeros and is not made, or for one that cannot
     * come into RAM (the pager's frame_error). It stays where it is until another is asked for or RAM is.
     */
    const uint8_t* (*peek)(WmMemory* memory, uint32_t index, int* untouched);
    int (*pin)(WmMemory* memory, uint32_t address, uint32_t length, int delta);
    /*
     * The interpreter's TLB miss, only ever on a paged memory: the frame of
     * the access made and put in the TLB (NULL: run it again),
     * WM_STOP_EMULATE when the TLB cannot hold it (unaligned, across frames,
     * no address space number), or a trap. fault_in_ram: the same for a frame
     * already in RAM or untouched; WM_STOP_EMULATE for one in storage or
     * being read, which it leaves.
     */
    int (*fault)(WmTlb* tlb, WmMemory* memory, uint32_t address, uint32_t offset, uint32_t size, int write);
    int (*fault_in_ram)(WmTlb* tlb, WmMemory* memory, uint32_t address, uint32_t offset, uint32_t size, int write);
} WmPaging;
#endif

/* memory.fill and memory.copy, one block or paged. */
int wm_memory_fill(WmMemory* memory, uint32_t address, uint8_t value, uint32_t length);
int wm_memory_copy(WmMemory* memory, uint32_t to, uint32_t from, uint32_t length);

/* A memory's size in bytes. */
#define WM_MEMORY_SIZE(mem) ((wm_size)(mem)->pages << (mem)->page_log2)

/* ---- Coroutines ------------------------------------------------------------------------------------------------- */

/*
 * One coroutine: frames grow up from v, return addresses down from its end.
 *
 * A call takes WM_CALLED words there: where its caller goes on, and the slots
 * between the two frames, as the loop says it (wm_way). Into another instance
 * it takes WM_CROSSED: WM_BACK, to which the called one's loop comes as to
 * any place, the slots between the frames, the caller's instance, and what
 * its fiber has when it goes on: pos, beside and the slots in use. A call
 * that a host function makes has a fiber above its caller's, and under it
 * WM_FROM_HOST words: WM_HOSTED, the caller's place and its instance.
 *
 * That is so in every loop and with every size of pointer: who needs less
 * leaves words empty. So calls go as deep in one loop as in another, and on
 * one chip as on another.
 */
enum { WM_CALLED = 2, WM_CROSSED = 7, WM_FROM_HOST = 4 };
/* The first of these words where it is not the caller's place: no place is so low. */
#define WM_HOSTED 0u
#define WM_BACK 1u
/* In a fiber's sp: its function, whose index is beside, has not begun. */
#define WM_TO_BEGIN 0xFFFFu
/*
 * A frame too is the same in every loop: the parameters, the locals, as many
 * operands as the function ever has. One of over WM_FRAME_NEAR slots has
 * WM_NEAR more after its parameters, zeros but while the tape, which names a
 * slot by a byte, takes what is far by them.
 */
enum { WM_FRAME_NEAR = 250, WM_NEAR = 6, WM_FRAME_MOST = 4000 /* 12 bits in a return address */ };
typedef struct WmFiber
{
    struct WmInstance* in;
    struct WmRuntime* rt;
    uint32_t* v;
    uint16_t cap, fp, rp;
    wm_place_t pos;  /* next operation */
    uint8_t at_seg;  /* set by whoever comes back into it from another instance; more by the tape: pos is a segment's cost, not paid */
    /* Of a loop with a word beside a place (WmLoop): that word where the fiber stopped, and the slots in use, from v. */
    uint32_t beside;
    uint16_t sp;
    uint32_t bank; /* fuel not used */
    uint32_t more;   /* the tape's: fuel over what it counts in, and its code */
    const uint8_t* code;
    WM_SHARED(const void*) table; WM_SHARED(const void*) stops; /* the loop's operations, and what is put there to stop it */
    WM_SHARED(uint8_t) requested; /* stop at the next segment: set by a timer, cleared outside of the loop */
} WmFiber;
/* What a loop answers: WM_STOP_..., WM_RAN, WM_TRAPS + a reason, a failure's code, or WM_OTHER: it goes on in a module of another loop. */
enum { WM_OTHER = 14, WM_RAN = 15, WM_TRAPS = 16 };
#define WM_TRAP_OF(name) (WM_TRAPS + (int)WM_REASON_##name)

/* ---- Instances and runtimes, and running them (wm_instance.c, wm_runtime.c, wm_exec.c) --------------------------- */

struct WmInstance
{
    /* Its store: its memory, made or kept, is the store's. */
    WmOwned owned;
    WmModule* module;
    /*
     * Each function's object: an import's (a host's, another instance's, or
     * its stub); an own function's only once it is a value (decision 33:
     * wm_instance_func), NULL before. A call within the instance needs none.
     */
    WmFunc** funcs;
    /* A stub for each function import nothing was linked to. */
    WmFunc* stubs;
    WmGlobal** globals;
    WmGlobal* own_globals;
    WmTable** tables;
    WmTable* own_tables;
    WmMemory* memory;
    uint8_t* elem_dropped;
    uint8_t* data_dropped;
    uint8_t started;
};

struct WmRuntime
{
    /* Its store selects the engine for the runtime's lifetime. */
    WmOwned owned;
#if WM_HAS_MMU
    struct WmTlb* tlb;
    /* Every runtime, for the frame pool to see what is on the call stacks. */
    struct WmRuntime* next;
#endif
    /* Frames from its start up, return addresses from its end down (WmFiber). */
    uint32_t* stack;
    uint32_t slots;
    /* What it may grow to (decision 27). */
    uint32_t limit;
    /* The outermost call's coroutine: the one that stops; and the one that runs now, NULL for none. */
    WmFiber first;
    WmFiber* fiber;
    /* While a host function runs: the room a call it makes has. */
    uint32_t* sp;
    uint32_t* top;
    /* The slot of the stack where the results of the host function called last go (wm_answer). */
    uint16_t answer;
    /* Fuel its last stop left, less than the next operation costs: given back with the next. */
    uint8_t kept;
    uint8_t fuel_on;
    /* A host function asked to stop after it returns (wm_yield). */
    uint8_t yielding;
    uint8_t suspended;
    /* Calls in progress: only the outermost one stops for fuel. */
    uint8_t nesting;
    /* A trap a host function asked for (wm_trap), taken when it returns (wm_host_trapped); its reason. */
    uint16_t host_reason;
    int host_trap;
    /* The function the outermost call is of. */
    WmFunc* entry;
    /* Where the last trap was, as the stack still has it; in is NULL for none. */
    WmFiber trapped;
};

/* What the loops leave to others (wm_exec.c, wm_num.c). */
int wm_access(WmFiber* f, uint32_t addr, uint32_t off, unsigned size, int write, uint32_t* v);
int wm_cold(WmFiber* f, unsigned op, uint32_t* a, uint32_t imm);
int wm_call_out(WmFiber* f, const WmFunc* fn, uint32_t base);
void wm_cross_back(WmFiber* f);
void wm_begin(WmFiber* f, const WmFunc* fn);
/* What an integer operation computes, in every loop: 32 or 64 bits (wm_num.c). */
enum {
    K_ADD, K_SUB, K_MUL, K_AND, K_OR, K_XOR, K_SHL, K_SHRS, K_SHRU, K_ROTL, K_ROTR, K_CLZ, K_CTZ, K_POPCNT, K_EXT8, K_EXT16,
    K_EQ, K_NE, K_LTS, K_GES, K_LTU, K_GEU, K_GTS, K_LES, K_GTU, K_LEU, /* k ^ 1: the opposite */
    K_Y, K_EXT32, K_DIVS, K_DIVU, K_REMS, K_REMU
};
uint64_t wm_alu64(unsigned k, uint64_t x, uint64_t y);
/* The bits of the one NaN that operations give. */
#define WM_NAN32 0x7FC00000u
#define WM_NAN64_HIGH 0x7FF80000u
int wm_fn(uint32_t op, uint32_t* d, const uint32_t* a, const uint32_t* b);

/* The frames of a runtime, innermost first: set by wm_walk, each step one caller out; 0 past the last. */
typedef struct WmWalk
{
    const WmRuntime* rt;
    WmInstance* in;
    /* Where it stands, or goes on when the call it made returns; the slots from its frame to that of the one before. */
    uint32_t pos;
    uint32_t base;
    const uint32_t* rp;
} WmWalk;
/* The stack of a runtime that does nothing, at least so many slots: 0 or a failure. */
int wm_stack_room(WmRuntime* rt, uint32_t slots);
WmWalk wm_walk(const WmRuntime* rt, const WmFiber* from);
int wm_walk_out(WmWalk* w);

/* ---- Loops: what checks a module's functions, makes ready what runs and runs it ----------------------------------- */

/* Function index of the module, its own: where it begins in what its loop runs. */
#define WM_ENTRY(m, index) ((m)->entries[(index) - (m)->func_imports])
/* The hash of its bytes, by which a snapshot knows it. */
uint32_t wm_module_hash(const WmModule* m);

/* What the sections before the code say that it needs. */
typedef struct WmDeclared
{
    /* A bit for each function that ref.func may name; NULL for none. */
    const uint8_t* bits;
    uint8_t has_data_count;
    uint32_t data_count;
} WmDeclared;
typedef struct WmReader
{
    const uint8_t* p;
    const uint8_t* end;
    int error;
#if WM_STORE_BYTES
    /* The engine of the module read, which keeps the reason of a failure. */
    WmEngine* engine;
#endif
} WmReader;
/* The first failure of a read stays. */
void wm_read_fail(WmReader* r, uint32_t reason);
uint8_t wm_read_u8(WmReader* r);
uint32_t wm_read_leb(WmReader* r, uint8_t bits, uint8_t is_signed);
uint8_t wm_read_value_type(WmReader* r);
/* The size of the function body R is at, read; r->error for one past the end, or over WM_BODY_MOST. */
uint32_t wm_read_body_size(WmReader* r);
/* R at the body of func, its size first; where the code lies over the module's bytes, read from its source to READ, which the caller frees. */
int wm_body_open(const WmModule* m, uint32_t func, WmReader* r, uint8_t** read);

/* A call in a function: where its caller goes on, the slots between the frames, the function called (WM_NONE: any of type, through a table). */
typedef struct WmCalling
{
    uint32_t after;
    uint32_t base;
    uint32_t func;
    uint32_t type;
} WmCalling;
/* Told of each call; not 0 ends it. */
typedef int WmCallNote(void* context, const WmCalling* call);
/* Told of a slot of the frame where a function reference begins. */
typedef void WmRefNote(void* context, uint32_t slot);

/* Where a frame stands in a loop: its place, and for one that keeps them the word beside it and the slots in use, from the frame's start. */
typedef struct WmStand
{
    uint32_t pos;
    uint32_t beside;
    uint32_t slots;
} WmStand;

/*
 * A loop: a host lists the part of the one its programs run in (wm_loop_tape,
 * wm_loop_place), and a module keeps the one it was loaded with. Everything else, the stack, fuel, calls
 * out of an instance, traps, memory, snapshots, is the same for all. A place
 * (pos) is the loop's own: it begins at m->entries for a function that has
 * not begun. What snapshots say instead is an offset in the function's bytes,
 * which every loop knows: the instruction it goes on with.
 */
typedef struct WmLoop
{
    /* The code section from its first body on: every function checked, and m->entries and m->made filled. */
    int (*prepare)(WmModule* m, WmReader* r, const WmDeclared* said);
    void (*release)(WmModule* m);
    /* Runs f until it ends, stops, or is in a module of another loop: its status. */
    int (*run)(WmFiber* f);
    /* The function pos is in; NULL: as m->entries say, which lie in order. */
    uint32_t (*func_at)(const WmModule* m, uint32_t pos);
    /*
     * It has to know more of a caller than its place: a word beside that, in calls (wm_way) and in a fiber that stopped. In its upper
     * half is the function's number among the module's own.
     */
    uint8_t beside;
#if WM_HAS_SNAPSHOTS
    /* The bytes of RAM a module takes in it. */
    uint32_t (*bytes)(const WmModule* m);
    /* What snapshots and the stack bound ask. The slots of the frame of the function pos is in. */
    uint32_t (*frame)(const WmModule* m, uint32_t pos);
    /* The calls of the function pos is in, until note says so: what it said, or a failure. */
    int (*calls)(const WmModule* m, uint32_t pos, WmCallNote* note, void* context);
    /* The function references in a frame that stands at offset place of func. */
    int (*refs)(const WmModule* m, uint32_t func, uint32_t place, WmRefNote* note, void* context);
    /* pos as an offset in its function's bytes: 0 when the program does not stand there as WebAssembly has it. */
    int (*tell)(const WmModule* m, uint32_t pos, uint32_t* place);
    /* And back: where func goes on from place; inner: it is the innermost, which another loop may have stopped anywhere. */
    int (*find)(WmModule* m, uint32_t func, uint32_t place, int inner, WmStand* out);
#endif
} WmLoop;
/* The function a place is in. */
uint32_t wm_func_of(const WmModule* m, uint32_t pos);
/*
 * The words of a call: where the caller goes on, and the slots between the frames. A loop with a word beside has that as the second; the
 * first then holds both, the place from its function's start.
 */
#define WM_WAY_BITS (WM_SMALL_PROGRAMS ? 16u : 12u) /* for the slots; half of the word is taken apart for nothing on a small chip */
#define WM_WAY(place, slots) ((uint32_t)(place) << WM_WAY_BITS | (uint32_t)(slots))
#define WM_WAY_PLACE(word) ((word) >> WM_WAY_BITS)
#define WM_WAY_SLOTS(word) ((uint16_t)((word) & (((uint32_t)1 << WM_WAY_BITS) - 1u)))
/* So a function is up to 1 MB, in every loop: what one takes the others do too. */
#define WM_BODY_MOST WM_WAY_PLACE(~(uint32_t)0)
static inline uint32_t wm_way(const WmModule* m, const uint32_t* a, uint32_t* slots)
{
    *slots = m->loop->beside ? WM_WAY_SLOTS(a[0]) : a[1];
    return m->loop->beside ? m->entries[a[1] >> 16] + WM_WAY_PLACE(a[0]) : a[0];
}
#if WM_HAS_SNAPSHOTS
#define WM_ASKED_BY_SNAPSHOTS(...) __VA_ARGS__
#else
#define WM_ASKED_BY_SNAPSHOTS(...)
#endif

/* The object of function index of inst (decision 33), made the first time it is a value; NULL short of memory. */
WmFunc* wm_instance_func(WmInstance* inst, uint32_t index);
/* The export of inst's module named name, or NULL: none (no reason set). */
const WmExport* wm_instance_find_export(const WmInstance* inst, const char* name, uint32_t length);

/*
 * What the engine's parts attach (wm_part.c, decision 35): hosts list the
 * parts (wm_paging, WmAllocatorPart...), the engine's own tests call these.
 * Each stays once attached.
 */
/*
 * wm_paging_add, paging (decision 30): a memory the heap has no block for
 * is made or grows in frames anywhere in the heap, so it never needs a
 * large free block, and a pager can move frames to storage (below). A host
 * that lists neither wm_paging, a pager nor a frame pool carries none of it
 * (Cortex-M4: about 7 KB of flash) and every memory is one block, or is not
 * made. Unsupported where it is not built (WM_FRAME_SIZE 0, as on AVR).
 */
int wm_paging_add_in(WmEngine* engine);
/* NULL: the C library's. A test may wrap the C library's after allocations; a host lists a WmAllocatorPart. */
void wm_set_allocator(WmAllocator allocator);
void wm_set_profile(WmEngine* engine, const WmProfile* profile);
void wm_set_pager(const WmPager* pager);
int wm_set_pager_in(WmEngine* engine, const WmPager* pager);
uint32_t wm_pager_resident_in(const WmEngine* engine);
int wm_pager_hand_in(WmEngine* engine, WmMemory** memory, uint32_t* index);
WmMemory* wm_memory_next_in(const WmEngine* engine, WmMemory* after);
void wm_set_frame_pool(uint8_t* memory, uint32_t frames);
int wm_set_frame_pool_in(WmEngine* engine, uint8_t* memory, uint32_t frames);
void wm_set_store_growing(WmStoreGrowing growing);
void wm_set_store_growing_in(WmEngine* engine, WmStoreGrowing growing);
void wm_clear_store_growing_in(WmEngine* engine, WmStoreGrowing growing);

typedef struct WmContextAllocator
{
    void* (*resize)(void* context, void* ptr, size_t size);
    void* context;
} WmContextAllocator;

enum
{
    WM_ALLOCATOR_USED_C_HEAP = 1,
    WM_ALLOCATOR_HAS_CONTEXT = 2
};

typedef struct WmAllocatorState
{
    union
    {
        /* NULL selects the C heap. */
        WmAllocator resize;
        const WmContextAllocator* port;
    };
    uint8_t flags;
} WmAllocatorState;

/* The engine used by the current host API. Optional caches and registries retain their own storage. */
typedef struct WmPartRegistry
{
    struct WmAttached* attached;
    const WmPart* failed;
#if WM_STORE_BYTES
    /* 0 until shutdown; then one plus the callbacks completed in the head record. */
    size_t shutdown;
#endif
} WmPartRegistry;

typedef struct WmImportRegistry
{
    struct WmTableNode* tables;
    struct WmShared* shared;
} WmImportRegistry;

typedef struct WmCallProfile
{
    const WmProfile* port;
    /* Installed with the first profile and kept for functions already counted. */
    WmHostFunction call;
} WmCallProfile;

#if WM_HAS_MMU
typedef struct WmPagerState
{
    const WmPager* port;
    /* Why the last frame could not come into RAM. */
    int frame_error;
    WmMemory* memories;
    /* Frames in RAM, including host frames held across configuration calls. */
    uint32_t resident;
} WmPagerState;

/*
 * A frame of a paged memory in RAM (its entry in the memory's table): where
 * it is, its index, its place in the pager's ring (WM_NONE: not in it), and
 * its marks: touched, dirty, read or written in the background, a pin count.
 */
typedef struct WmFrameEntry
{
    uint8_t* frame;
    uint32_t index;
    uint32_t ring_place;
    uint16_t marks;
} WmFrameEntry;

typedef struct WmRingEntry
{
    WmMemory* memory;
    uint32_t index;
} WmRingEntry;

typedef struct WmPageRing
{
    WmRingEntry* entries;
    uint32_t count, size, hand;
} WmPageRing;

typedef struct WmPoolOwner
{
    /* NULL: the frame is free. */
    WmMemory* memory;
    uint32_t index;
} WmPoolOwner;

typedef struct WmPagePool
{
    uint8_t* frames;
    WmPoolOwner* owners;
    uint32_t count, hint;
} WmPagePool;
#endif

struct WmEngine
{
    /* What modules are loaded for: the loop attached last. */
    const WmLoop* loop;
    uint8_t load_over; /* the load at hand may write its bytes */
    WmAllocatorState allocator;
    WmPartRegistry parts;
    WmImportRegistry imports;
    WmCallProfile profile;
#if WM_HAS_MMU
    WmTlb tlb;
    const WmPaging* paging;
#endif
#if WM_HAS_MMU
    /* Every runtime, newest first, linked through next. */
    WmRuntime* runtimes;
#endif
    uint32_t last_reason;
#if WM_STORE_BYTES
    struct WmWasiMade* wasi_functions;
    /* Frees them, set by WASI once it made one: an engine freed takes them, with WASI linked only where used. */
    void (*free_wasi)(WmEngine* engine);
    uint32_t wasi_random;
    WmStoreGrowing store_growing;
    /* Its stores and modules alive (decision 67): while any is, wm_engine_free refuses. */
    uint32_t stores;
    uint32_t modules;
#endif
    int (*check_growth)(WmStore* store, uint8_t kind, size_t more);
#if WM_HAS_MMU
    /* Address space numbers in use, one bit each. */
    uint32_t spaces[(WM_SPACES + 31u) / 32u];
    WmPagerState pager;
    WmPageRing page_ring;
    WmPagePool page_pool;
#endif
};

extern WmEngine wm_engine;

static inline int wm_paging_add(void) { return wm_paging_add_in(&wm_engine); }

static inline WmEngine* wm_engine_of_store(const WmStore* store)
{
#if WM_STORE_BYTES
    if (store)
        return store->engine;
#else
    (void)store;
#endif
    return &wm_engine;
}

/* The engine of a runtime: its store's. */
static inline WmEngine* wm_runtime_engine(const WmRuntime* rt) { return wm_engine_of_store(rt->owned.store); }

/* The engine of a module (decision 66): the one place a module's engine is found. */
static inline WmEngine* wm_engine_of_module(const WmModule* module)
{
#if WM_STORE_BYTES
    return module->engine;
#else
    (void)module;
    return &wm_engine;
#endif
}

/*
 * Memory for a module, what its loop makes of its code included: charged to
 * the store it is of; for one shared in its engine (no store), the engine's,
 * uncharged. A block keeps whose it is when it is resized.
 */
#if WM_STORE_BYTES
static inline void* wm_module_malloc(const WmModule* m, size_t size)
{
    return m->owned.store ? wm_store_malloc(m->owned.store, size) : wm_engine_malloc(m->engine, size);
}
static inline void* wm_module_calloc(const WmModule* m, size_t count, size_t size)
{
    return m->owned.store ? wm_store_calloc(m->owned.store, count, size) : wm_engine_calloc(m->engine, count, size);
}
static inline void* wm_module_realloc(const WmModule* m, void* ptr, size_t size)
{
    return ptr ? wm_engine_realloc(m->engine, ptr, size) : wm_module_malloc(m, size);
}
#else
#define wm_module_malloc(m, size) ((void)(m), wm_malloc(size))
#define wm_module_calloc(m, count, size) ((void)(m), wm_calloc((count), (size)))
#define wm_module_realloc(m, ptr, size) ((void)(m), wm_realloc((ptr), (size)))
#endif

/* Uncharged storage directly from the selected engine allocator. */
void* wm_allocator_resize(WmAllocatorState* allocator, void* ptr, size_t size);
/* Select before the first allocation. The port and its context outlive all allocations. */
int wm_allocator_check_bind(WmEngine* engine);
int wm_allocator_bind(WmEngine* engine, WmAllocator resize, const WmContextAllocator* port);
WmFunc* wm_host_function_new_in(WmEngine* engine, const uint8_t* params, uint32_t param_count,
                               const uint8_t* results, uint32_t result_count, WmHostFunction function, void* user);
void wm_host_function_free_in(WmEngine* engine, WmFunc* func);
int wm_host_function_counts_in(const WmEngine* engine, const WmFunc* func, uint32_t* calls, uint64_t* time);
/* Use a non-default engine only with parts whose callbacks use that engine. */
void wm_parts_detach_all_in(WmEngine* engine);
#if WM_STORE_BYTES
/* Resume shutdown of an owned engine, stopping at the first detach refusal. */
int wm_parts_shutdown(WmEngine* engine);
/* The shared host functions an engine made (wm_host_function_shared_in), freed (wm_host_import.c). */
void wm_host_imports_free_shared(WmEngine* engine);
#endif


#if WM_HAS_MMU && WM_MEMORY_ALWAYS_PAGED
extern const WmPaging wm_default_paging;
#endif

/* ---- Shared helpers ---------------------------------------------------------------------------------------------- */

/* CRC-32 (the polynomial of zlib and Ethernet) of data added to crc; start from 0xFFFFFFFF and invert at the end. */
uint32_t wm_crc32(uint32_t crc, const void* data, uint32_t size);

#endif
