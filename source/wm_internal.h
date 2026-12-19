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
/*
 * Stops inside the engine, never returned to a host: positive as the
 * public WM_STOP_..., above them. A function without records here
 * (WM_STOP_CODE_MISS), one that runs in place by itself (WM_STOP_CODE_ALONE,
 * decision 21), an access the loop leaves to the code in place
 * (WM_STOP_EMULATE), a function of the register loop that returned to a
 * caller running in place (WM_STOP_CODE_BACK). Inside wm_execute only.
 */
#define WM_STOP_CODE_MISS 16
#define WM_STOP_CODE_ALONE 17
#define WM_STOP_EMULATE 18
#define WM_STOP_CODE_BACK 19
/* The register loop stopped: at a TLB miss, short of room for a call, short of fuel for a segment (wm_exec_fast.c.h). */
#define WM_STOP_PAGE_FAULT 20
#define WM_STOP_STACK_SHORT 21
#define WM_STOP_FUEL_SHORT 22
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
 * Most fit in one byte: that case is in each file (as WM_IMM says), the rest one function.
 */
uint32_t wm_leb_u32_long(const uint8_t** p);
uint64_t wm_leb_s64(const uint8_t** p);
static inline WM_IMM uint32_t wm_leb_u32(const uint8_t** p)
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

/* Block kinds while validating. */
#define WM_BLOCK 0x02
#define WM_LOOP 0x03
#define WM_IF 0x04
#define WM_ELSE 0x05
#define WM_FUNCTION 0x00

/* ---- A module: types, the side table, its functions' code (wm_module.c, wm_translate.c) -------------------------- */

/* Side entry fields: 16 bits with WM_SMALL_PROGRAMS (programs below 64 KiB), half the RAM. */
#if WM_SMALL_PROGRAMS
typedef uint16_t wm_side_t;
#else
typedef uint32_t wm_side_t;
#endif
#define WM_SIDE_MAX ((wm_side_t)~(wm_side_t)0)
/* Counts of parameters, results and their slots: 16 bits on AVR too. */
typedef wm_side_t wm_count_t;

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

/*
 * One branch-like instruction's entry: where execution goes when it is
 * taken (pc as an offset in the module's bytes, st the side table index
 * there), and how the operand stack changes: the top keep slots stay,
 * the drop slots under them go. drop and untyped select use keep for the
 * size of their operand.
 */

typedef struct WmSide
{
    wm_side_t pc;
    wm_side_t st;
    wm_side_t keep;
    wm_side_t drop;
} WmSide;

/*
 * A predecoded cell: 32 bits on every target. A record's first cell holds
 * its handler, as an offset from the first handler, in the low 16 bits and
 * a small operand in the high 16; the cells after it hold what does not fit.
 */
typedef union WmCell
{
    uint32_t u32;
    int32_t s32;
} WmCell;

/*
 * The register loop (decision 16): a place it can be entered at from the
 * stack machine's frame (a segment's start, a call or a return), as the
 * translator notes it for the records' map (decision 28).
 */
typedef struct WmTailEntry
{
    uint32_t offset;
    uint32_t cell;
    /* Side table entries of the instructions before it. */
    uint16_t sides;
    /* The stack's top there, fp-relative. */
    uint16_t top;
    /* A call or return: the loop in place has charged its fuel. */
    uint8_t charge;
} WmTailEntry;
/* A place read back from the records' map (decision 28): as WmTailEntry. */
typedef struct WmPlace
{
    uint32_t offset, cell, sides, top;
    uint8_t charge;
} WmPlace;
/*
 * What the loop in place needs to run part or all of a function of the
 * register loop: its side table entries (its own, from 0), made when first
 * needed and kept with its records.
 */
typedef struct WmTail
{
    WmSide* side;
} WmTail;

typedef struct WmCode
{
    const uint8_t* body;
    /* The function's final end. */
    const uint8_t* end;
    uint32_t side;
    uint32_t local_count;
    uint32_t local_slots;
    uint32_t max_stack;
    /* Slot offset of each local, then the total; NULL when every local takes one slot. */
    uint32_t* local_offsets;
    /*
     * Predecoded records, or NULL: made at the first call, dropped when the
     * code cache needs room (wm_code.c). They are the cache's own (own, the
     * same records) unless mapped: then they are in the module's code image.
     */
    union
    {
        const WmCell* records;
        WmCell* own;
    };
    /* At most 0x7FFF: a longer function is not predecoded. */
    uint16_t record_cells;
    /* Its type's, here as every call needs them (decision 33): a call within an instance has no WmFunc. */
    uint16_t param_slots;
    uint16_t result_slots;
    /* For the code cache's CLOCK: called since the hand last passed; pinned (a count): on a call stack, or being made. */
    uint8_t used;
    uint8_t pinned;
    /* fast points into the code image: nothing to free, not counted in the cache. */
    uint8_t mapped;
#if WM_PREDECODE
    /* Its records found no room when the module was predecoded (1): tried at its next call; 2: refused there too, in place for good. */
    uint8_t unchecked;
    /* How many cells its records take, once counted (wm_fast_predecode) or made: made at that size at once; 0 not yet. */
    uint16_t cells;
#endif
    /* What the loop in place needs to run part or all of it (wm_reg_side), or NULL. */
    WmTail* tail;
} WmCode;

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
    WmCode* codes;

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

    WmSide* side;
    uint32_t side_count;
    /* References can be on the value stack (in signatures, locals or operands): its layout follows WM_REF_SLOTS. */
    uint8_t stack_refs;
    uint8_t predecode_tried;
    /* Why predecoding failed and the functions run in place; NULL when it worked. */
    int predecode_result;
    /* The code section's first entry: functions are validated again from here (wm_code_side, wm_code_stack). */
    const uint8_t* code_entries;
#if WM_PREDECODE
    /* The next module in the code cache, when this one runs predecoded. */
    struct WmModule* cached_next;
    /* The code image the host mapped (wm_code_image_map), or NULL: its records, and where each function's start, then the end. */
    const WmCell* image;
    const uint32_t* image_index;
#endif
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
    WmCode* code;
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

/* One byte of a memory, reading an untouched frame as zero (WmPaging.byte). */
uint8_t wm_memory_byte(WmMemory* memory, uint32_t address);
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
    uint8_t (*byte)(WmMemory* memory, uint32_t address);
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

/* A caller's frame: where it goes on, and the function it runs, its code in an instance (decision 33). */
typedef struct WmFrame
{
    const uint8_t* pc;
    const WmSide* st;
    uint32_t* fp;
    WmCode* code;
    WmInstance* inst;
} WmFrame;

/* A host function's caller, kept while the host calls back in (wm_call), so the code cache leaves its records. */
typedef struct WmNest
{
    WmCode* caller;
    WmInstance* caller_inst;
    struct WmNest* up;
} WmNest;

/* Where a call stopped early (fuel, or a host function that yielded), to go on from. */
typedef struct WmSuspended
{
    WmFunc* entry;
    uint32_t* base;
    uint32_t entry_depth;
    /* The function it stopped in: its code, in its instance. */
    WmCode* code;
    WmInstance* inst;
    const uint8_t* pc;
    const WmSide* st;
    uint32_t* fp;
    uint32_t* sp;
    /*
     * Stopped in the loop in place in a module that runs predecoded: 1 inside
     * a function of the register loop (part of it), 2 in a function that runs
     * in place by itself (decision 21). Its frames' st is not NULL.
     */
    uint8_t inplace;
} WmSuspended;

struct WmRuntime
{
    /* Its store selects the engine for the runtime's lifetime. */
    WmOwned owned;
    uint32_t* stack;
#if WM_HAS_MMU
    struct WmTlb* tlb;
    /* A TLB miss the fast loop stopped for: the access of the record it stopped at. */
    uint32_t fault_address;
    uint32_t fault_offset;
    uint32_t fault_cells;
    uint8_t fault_op;
#endif
    uint32_t* stack_end;
    uint32_t* sp;
    WmFrame* frames;
    uint32_t max_frames;
    uint32_t depth;
    /* What the stack (slots) and the frames may grow to (decision 27). */
    uint32_t stack_limit;
    uint32_t frames_limit;
    /* Instructions left before the call stops, when fuel_on. */
    uint32_t fuel;
    uint8_t fuel_on;
    /* A host function asked to stop after it returns (wm_yield). */
    uint8_t yielding;
    /* A trap a host function asked for (wm_trap), taken when it returns (wm_host_trapped). */
    int host_trap;
    uint8_t suspended;
    /* Calls in progress: only the outermost one stops for fuel. */
    uint8_t nesting;
#if WM_PREDECODE
    /* Calls may make records (wm_set_makes_code, decision 21); otherwise a function without them runs in place. */
    uint8_t makes_code;
#endif
    WmSuspended saved;
#if WM_TRACKS_CALLERS
    /* Every runtime, for the code cache and the frame pool to see what is on the call stacks. */
    struct WmRuntime* next;
    /*
     * The function that called the running host function (or runs
     * memory.grow, init, copy or fill, which may make frames); the callers
     * of outer ones, while calls nest.
     */
    WmCode* caller;
    WmInstance* caller_inst;
    WmNest* nest;
#endif
    /* Where the last trap was: its function, with frames[0..trap_depth) the calls it was in. */
    const WmCode* trap_code;
    WmInstance* trap_inst;
    uint32_t trap_depth;
    /* The reason of host_trap, kept with it (last: the loops' fields keep their places). */
    uint16_t host_reason;
};

int wm_execute(WmRuntime* runtime, WmCode* code, WmInstance* inst, int resume);
/* The object of function index of inst (decision 33), made the first time it is a value; NULL short of memory. */
WmFunc* wm_instance_func(WmInstance* inst, uint32_t index);
/* The export of inst's module named name, or NULL: none (no reason set). */
const WmExport* wm_instance_find_export(const WmInstance* inst, const char* name, uint32_t length);

/*
 * What the engine's parts attach (wm_part.c, decision 35): hosts list the
 * parts (wm_fast, wm_paging, WmAllocatorPart...), the engine's own tests
 * call these. Each stays once attached.
 *
 * wm_fast_add, the register loop (decision 29): a module whose first
 * instance comes after it runs predecoded, two to three times faster than
 * in place, for RAM for its records (the code cache below). A host that
 * does not list wm_fast carries none of the loop, its translation or the
 * cache (Cortex-M4: about 37 KB of flash) and runs every module in place.
 * Unsupported where the engine cannot have it (WM_PREDECODE 0, as on AVR).
 */
int wm_fast_add(void);
int wm_fast_add_in(WmEngine* engine);
/*
 * wm_paging_add, paging (decision 30): a memory the heap has no block for
 * is made or grows in frames anywhere in the heap, so it never needs a
 * large free block, and a pager can move frames to storage (below). A host
 * that lists neither wm_paging, a pager nor a frame pool carries none of it
 * (Cortex-M4: about 7 KB of flash) and every memory is one block, or is not
 * made. Unsupported where it is not built (WM_FRAME_SIZE 0, as on AVR).
 */
int wm_paging_add_in(WmEngine* engine);
/*
 * The code cache: a predecoded function's records are made when it is first
 * called and dropped when they are needed for room: when an allocation for
 * records fails, when the cache is over its limit, or by
 * wm_code_cache_trim. Functions on a call stack keep theirs. The current
 * execution path uses the default engine's cache from one thread at a time.
 *
 * The records come from allocator when one is set (NULL: the engine's, see
 * wm_set_allocator): a host that charges memory to its programs can leave
 * the cache, which they share, out of their accounts.
 */
void wm_set_code_allocator(WmAllocator allocator);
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

/*
 * Room for slots of stack and frames calls deep (decision 27): each doubled
 * until it holds them, within its limit. The stack moves, and so do the
 * pointers into it the runtime keeps: the frames', the saved call's, rt->sp
 * (the running loop moves its own). Not the stack while a host function
 * runs (nesting past 1): its pointers into it would go stale; the frames,
 * which nothing points into across a call, may. A trap when it cannot.
 */
#if WM_STACK_START
int wm_stack_room(WmRuntime* rt, size_t slots, uint32_t frames);
#else
#define wm_stack_room(rt, slots, frames) WM_FAIL_IN(wm_runtime_engine(rt), CALL_STACK_EXHAUSTED)
#endif

/* ---- The numeric instructions (wm_exec.c) ------------------------------------------------------------------------ */

/*
 * The numeric instructions 0x45-0xC4, one byte each: bits 0-1 the operand
 * type, bit 2 a second operand, bits 3-4 the result type. Types are 0 i32,
 * 1 i64, 2 f32, 3 f64, so bit 3 alone says the result takes two slots.
 */
#define WM_NUM_I32 0u
#define WM_NUM_I64 1u
#define WM_NUM_F32 2u
#define WM_NUM_F64 3u
#define WM_NUM_BINARY 4u
#define WM_NUM_WIDE 8u
extern const uint8_t wm_numeric[128];

/* ---- Predecoding, the register loop and the code cache (wm_translate.c, wm_exec_fast.c.h, wm_code.c) ------------- */

/* Predecoding: the handlers' addresses, writing a function's records, and positions both ways. */
/* Each handler's offset from the first, by kind; NULL when they span more than 16 bits can reach. */
const uint16_t* wm_fast_handlers(void);
/* side: the function's side table entries. */
int wm_predecode(WmEngine* engine, WmModule* module, WmCode* code, const WmSide* side, int keep);
void wm_module_predecode(WmModule* module);
void wm_fast_predecode(WmModule* module);
/* The module's functions run predecoded: their records come from the code cache. */
#define WM_RUNS_FAST(module) ((module)->predecode_tried && !(module)->predecode_result)

/*
 * The code cache (wm_code.c): records made for a function when it is called,
 * dropped by CLOCK when memory runs short or the cache is over its limit,
 * except for functions on a call stack. Making room happens only outside
 * the fast loop, where every running function is known.
 */
int wm_code_load(WmModule* m, WmCode* code);
int wm_code_make(WmModule* module, WmCode* code, const WmSide* side, int keep);
int wm_code_side(const WmModule* module, uint32_t index, WmSide** out);
#if WM_PREDECODE
enum
{
#define WM_REC(NAME, name) WM_R_##NAME,
#include "wm_defs.def"
    WM_R_COUNT
};
/* The register loop (decision 16): the stack's height in slots before each instruction, in their order. */
int wm_code_heights(const WmModule* module, uint32_t index, uint16_t* heights);
/* Side table entries of the instructions of code before offset (in the module). */
uint32_t wm_reg_sides_before(const WmModule* module, const WmCode* code, uint32_t offset);
/* What the loop in place needs to run part or all of a function (decision 21): its side table, in its tail. */
int wm_reg_side(WmModule* module, WmCode* code, WmTail** out);
void wm_reg_tail_free(WmCode* code);
/*
 * Places from the map after a function's records (decision 28), without
 * heap: the segment whose SEG is at cell; the place at offset. 1 when there
 * is one; next (unless NULL) gets the first place after it, or after
 * offset when there is none at it (offset UINT32_MAX: none).
 */
int wm_place_at_cell(const WmModule* module, const WmCode* code, uint32_t cell, WmPlace* out, WmPlace* next);
int wm_place_near(const WmModule* module, const WmCode* code, uint32_t offset, WmPlace* out, WmPlace* next);
/* The stack machine's frame at the memory access whose record is at cell; its offset and top. */
int wm_reg_stack_at(WmModule* module, WmCode* code, uint32_t cell, uint32_t* fp, uint32_t* offset, uint32_t* top);
/*
 * The register loop is there once a host lists it (wm_fast, decision 29):
 * the rest of the engine reaches it, its translation and the code cache
 * through the engine's fast table, so a host that does not list it carries
 * none of them and every module runs in place. A module runs predecoded
 * (WM_RUNS_FAST) only when its engine had the table before its first instance.
 */
typedef struct WmFast
{
    void (*predecode)(WmModule* module);
    int (*run)(WmRuntime* rt, WmCode* code, WmInstance* inst, int resume);
    int (*load)(WmModule* m, WmCode* code);
    int (*side)(WmModule* module, WmCode* code, WmTail** out);
    uint32_t (*sides_before)(const WmModule* module, const WmCode* code, uint32_t offset);
    int (*place_at_cell)(const WmModule* module, const WmCode* code, uint32_t cell, WmPlace* out, WmPlace* next);
    int (*place_near)(const WmModule* module, const WmCode* code, uint32_t offset, WmPlace* out, WmPlace* next);
    int (*position)(const WmModule* module, const WmCode* code, const WmCell* ip, uint32_t* offset,
                         uint32_t* side);
    const uint16_t* (*handlers)(void);
    void (*remove_module)(WmEngine* engine, WmModule* module);
    int (*drop_one)(WmEngine* engine);
#if WM_HAS_MMU
    int (*page_fault)(WmRuntime* rt);
#endif
} WmFast;
#endif
/* What a function's operand stack and locals hold at one of its instructions (wm_code_stack). */
typedef struct WmCodeStack
{
    /* The side table entry the instruction is at, in the module's table. */
    uint32_t side;
    /* Offset of the instruction before it in the module, WM_NONE for the first. */
    uint32_t prev;
    /* Operand types, the bottom first, and their slots; the locals' types, parameters first (both wm_free). */
    uint8_t* types;
    uint32_t count;
    uint32_t slots;
    uint8_t* locals;
    uint32_t local_count;
} WmCodeStack;
int wm_code_stack(const WmModule* module, uint32_t index, uint32_t offset, WmCodeStack* out);
/* One function's records dropped, by CLOCK, for an allocation the heap refused; 0 when none can go. */
int wm_code_drop_one(void);
#if WM_STORE_BYTES
int wm_code_drop_one_in(WmEngine* engine);
#else
static inline int wm_code_drop_one_in(WmEngine* engine)
{
    (void)engine;
    return wm_code_drop_one();
}
#endif
#if WM_PREDECODE
int wm_fast_drop_one(WmEngine* engine);
#endif
/*
 * The code area (decision 18, wm_code.c): records in chunks of the code
 * allocator, moved together when there are holes. A span of cells, or
 * NULL when nothing can make room; one span being written at a time
 * (begin, grow: it may move, take its address back; end: cut to count,
 * its owner takes it, then settle).
 */
WmCell* wm_area_alloc(WmEngine* engine, WmCode* owner, uint32_t cells);
void wm_area_free(WmEngine* engine, WmCell* records);
WmCell* wm_area_begin(WmEngine* engine, uint32_t cells);
WmCell* wm_area_grow(WmEngine* engine, uint32_t cells);
WmCell* wm_area_end(WmEngine* engine, WmCode* owner, uint32_t count);
void wm_area_cancel(WmEngine* engine);
void wm_area_settle(WmEngine* engine);
void* wm_code_allocate(WmEngine* engine, void* ptr, size_t size);
void wm_code_add_module(WmModule* module);
void wm_code_remove_module(WmEngine* engine, WmModule* module);
/* Where the register loop stopped (a segment's SEG): its instruction's offset and side table entry, from the map. */
int wm_fast_position(const WmModule* module, const WmCode* code, const WmCell* ip, uint32_t* offset, uint32_t* side);

/* ---- State shared by the engine's files (wm_runtime.c) ----------------------------------------------------------- */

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

#if WM_PREDECODE
typedef struct WmCodeCache
{
    WmModule* modules;
    size_t bytes;
    size_t limit;
    /* The CLOCK hand: a function of one of the modules. */
    WmModule* hand_module;
    uint32_t hand;
    WmAllocator allocator;
} WmCodeCache;

typedef struct WmCodeArea
{
    struct WmChunk* chunks;
    size_t bytes;
    /* The span being written: its chunk (NULL: none) and where its header is. */
    struct WmChunk* build;
    uint32_t build_at;
} WmCodeArea;
#endif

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
    WmAllocatorState allocator;
    WmPartRegistry parts;
    WmImportRegistry imports;
    WmCallProfile profile;
    const WmObject* code_images;
#if WM_HAS_MMU
    WmTlb tlb;
    const WmPaging* paging;
#endif
#if WM_PREDECODE
    const WmFast* fast;
    WmCodeCache code_cache;
    WmCodeArea code_area;
#endif
#if WM_TRACKS_CALLERS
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
