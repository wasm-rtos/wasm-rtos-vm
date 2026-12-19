/*
 * wasm-rtos-vm core: a small in-place WebAssembly interpreter.
 *
 * Modules run from their bytes as loaded: nothing is compiled. Loading
 * decodes and validates the whole module once and builds a side table
 * with the target of every branch, so execution never searches the code.
 * Values live in 32-bit slots (i64 and f64 take two), which keeps stacks
 * small on 8- and 32-bit chips.
 *
 * Every call that can fail returns an int: 0 done, a negative code
 * (-WM_E...) failed, why in wm_last_reason(); a call of a program also
 * returns a positive WM_STOP_... when it stopped to go on later.
 */
#ifndef WM_H
#define WM_H

#include <stddef.h>
#include <stdint.h>

/* Read the host's build settings before defining public defaults. */
#if defined(__has_include)
#if __has_include("wm_options.h")
#include "wm_options.h"
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Results (decision 37): one set of codes for every brick of wasm-rtos ---------------------------------------- */

/*
 * Failures: a call returns -code. The numbers are fixed, the same on every
 * device and the same as the programs' WR_E... (wasm-rtos ABI) for 1 to 24.
 */
#define WM_EFAULT 1        /* an address or range outside the memory it names */
#define WM_EINVAL 2        /* an argument is invalid */
#define WM_EBADH 3         /* not an open handle of the right kind */
#define WM_ENOMEM 4        /* out of memory, or of call stack */
#define WM_ELIMIT 5        /* too many of something */
#define WM_ENOTFOUND 6     /* no such name, file or object */
#define WM_ETIMEOUT 7      /* the time to wait ran out */
#define WM_EABORTED 8      /* the wait was cancelled */
#define WM_EBUSY 9         /* the wait was cancelled because the waiter was suspended */
#define WM_ENOTOWNER 10    /* held by another */
#define WM_EFULL 11        /* no room left */
#define WM_EEMPTY 12       /* nothing there */
#define WM_EUNSUPPORTED 13 /* not in this build, not listed, or not possible in this state */
#define WM_ETOOLONG 14     /* a string or buffer is too long, or too short for the answer */
#define WM_EBADPROGRAM 15  /* a module malformed or invalid */
#define WM_EISDIR 16       /* a directory */
#define WM_ENOTDIR 17      /* not a directory */
#define WM_EDEAD 18        /* it has ended already */
#define WM_EMISMATCH 19    /* it exists with other parameters */
#define WM_ETRAPPED 20     /* a program's call trapped */
#define WM_EKILLED 21      /* a program was ended by another */
#define WM_EINUSE 22       /* in use by another */
#define WM_ENACK 23        /* a bus: not acknowledged */
#define WM_EBUS 24         /* a bus failed */
#define WM_EUNLINKABLE 25  /* a module's imports cannot be linked (hosts only) */
#define WM_EINPROGRESS 26  /* started, it ends later (hosts only) */
#define WM_EROFS 27        /* read only (hosts only) */
#define WM_EIO 28          /* a device or store failed (hosts only) */

/* A call of a program that stopped where it stood: wm_resume goes on. */
#define WM_STOP_FUEL 1   /* its fuel ran out */
#define WM_STOP_YIELD 2  /* a host function yielded (wm_yield) */
#define WM_STOP_PAGE 3   /* a frame of its memory is on its way (paging) */
#define WM_STOP_MEMORY 4 /* waiting for heap for its code; a host that does not wait takes it as -WM_ENOMEM */

/*
 * Why the last call failed, as errno is: one value in each engine, kept by
 * the engine whose objects failed. A reason is 16 bits; each brick numbers its own
 * from its range: the engine 0x0000, the devices 0x1000, the kernel
 * 0x2000, dylink 0x3000. The engine's are listed in wm_reasons.def.
 */
enum
{
    WM_REASON_NONE = 0,
#define WM_REASON(name, code, text) WM_REASON_##name,
#include "wm_reasons.def"
#undef WM_REASON
    WM_REASON_COUNT
};
/* Keeps reason in the default engine and returns -code: how every brick fails. */
int wm_fail(int code, uint32_t reason);
uint32_t wm_last_reason(void);
/*
 * A reason's text from the tables attached (WmReasonTexts), "" when no
 * table has it: a build that lists none carries no text.
 */
const char* wm_reason_text(uint32_t reason);
/* A part (decision 35, below): a structure whose first field is its kind. */
typedef const struct WmPartKind* WmPart;
typedef struct WmEngine WmEngine;
/*
 * A method of a kind (decision 68, objects below): its name, and its
 * signature as for a host import ("i(ii)").
 */
typedef struct WmMethod
{
    const char* name;
    const char* signature;
} WmMethod;
/*
 * The same in a given engine: a part's callback fails in the engine it is
 * attached to. Without WM_STORE_BYTES every object is the default
 * engine's, and so are the engine's own reasons.
 */
int wm_fail_in(WmEngine* engine, int code, uint32_t reason);
uint32_t wm_last_reason_in(const WmEngine* engine);
/*
 * Engines besides the default one (decision 67), with WM_STORE_BYTES:
 * wm_engine_new makes an empty one (no part; NULL without memory, or
 * without WM_STORE_BYTES), its parts attached with wm_parts_attach_in.
 * wm_engine_free refuses (-WM_EBUSY, nothing freed) while a store or a
 * module of it lives, and the default engine (-WM_EINVAL); otherwise it
 * frees what the engine made for itself (WASI's and shared host
 * functions), detaches its parts, allocators last, and frees it. A detach
 * error stops shutdown and is returned. The engine stays allocated, with
 * earlier cleanup complete. Resolve the refusal and call wm_engine_free
 * again to retry the failed callback and finish. During shutdown a host
 * may read the engine's reason but must not otherwise use it or change
 * its parts. Not from a callback of that engine.
 */
WmEngine* wm_engine_new(void);
int wm_engine_free(WmEngine* engine);

typedef struct WmPartKind
{
    /* For errors: "fast loop", "host imports", "spi bus". */
    const char* name;
    /* The engine the part is being attached to; part points to its first field. */
    int (*attach)(WmEngine* engine, const WmPart* part);
    /* NULL: attached until shutdown. On error leave the part attached and safe to retry. */
    int (*detach)(WmEngine* engine, const WmPart* part);
    /*
     * 1: attached before the other parts of a call, wherever it is listed
     * (an allocator, which comes before anything is allocated): the order of
     * a list does not matter.
     */
    uint8_t first;
    /*
     * 1: it sets what the host has once, for every engine (a kernel, a
     * device's port, a loader's settings, the texts of reasons): attached
     * to the default engine only; another engine refuses it
     * (WM_REASON_PART_DEFAULT_ENGINE_ONLY, in that engine).
     */
    uint8_t default_engine;
    /*
     * An interface (decision 68): the methods every part of the kind has,
     * method_count of them in the order of its calls (WmObject); none for a
     * kind of no methods. A method is only ever added at the end, so what
     * was made for fewer still finds the first ones where they were.
     */
    uint8_t method_count;
    const WmMethod* methods;
} WmPartKind;

typedef struct WmModule WmModule;
typedef struct WmInstance WmInstance;
typedef struct WmRuntime WmRuntime;
typedef struct WmFunc WmFunc;
typedef struct WmGlobal WmGlobal;
typedef struct WmTable WmTable;
typedef struct WmMemory WmMemory;
typedef struct WmStore WmStore;

/*
 * 1: a store counts every byte allocated for its objects (wm_store_bytes),
 * a header of a pointer and a size before each allocation; for a host that
 * reports them. 0, the default: stores own their objects and count none.
 */
#ifndef WM_STORE_BYTES
#define WM_STORE_BYTES 0
#endif

/* Value types, as encoded in the binary format. */
#define WM_I32 0x7F
#define WM_I64 0x7E
#define WM_F32 0x7D
#define WM_F64 0x7C
#define WM_FUNCREF 0x70
#define WM_EXTERNREF 0x6F

/* Import and export kinds. */
#define WM_EXTERN_FUNC 0
#define WM_EXTERN_TABLE 1
#define WM_EXTERN_MEMORY 2
#define WM_EXTERN_GLOBAL 3

typedef struct WmExtern
{
    uint8_t kind;
    union
    {
        WmFunc* func;
        WmTable* table;
        WmMemory* memory;
        WmGlobal* global;
    } as;
} WmExtern;

/* Slots one value of a type takes: 2 for i64 and f64, references as wide as a pointer. */
uint32_t wm_type_slots(uint8_t type);

/*
 * Every allocation the engine makes goes through allocator when one is
 * listed (WmAllocatorPart; none: the C library): it works as realloc, and a
 * size of 0 frees ptr. A host can count memory with it.
 */
typedef void* (*WmAllocator)(void* ptr, size_t size);
/* Allocate as the engine does, through that allocator (as realloc; size 0 frees): for a host's linker, counted alike. */
void* wm_allocate(void* ptr, size_t size);

/*
 * Decode and validate. The bytes must stay valid while the module is used.
 * In store, the module is that store's alone and goes with it; with store
 * NULL it is the engine's: any number of stores make instances of it, and
 * whoever loaded it frees it after its last instance (wm_module_on_unused
 * says when).
 */
int wm_module_load(WmModule** out, WmStore* store, const uint8_t* bytes, uint32_t size);
/*
 * The same, shared in engine (decision 66): any store of that engine makes
 * instances of it, a store of another engine refuses it. Without
 * WM_STORE_BYTES only the default engine.
 */
int wm_module_load_in(WmEngine* engine, WmModule** out, const uint8_t* bytes, uint32_t size);
/* The engine a module belongs to: its store's, or the one it is shared in (decision 66). */
WmEngine* wm_module_engine(const WmModule* module);
void wm_module_free(WmModule* module);
/* Bytes the module's code takes besides the module itself: side table, predecoded records, local offsets. */
uint32_t wm_module_code_bytes(const WmModule* module);
/*
 * 0 when the module's functions run predecoded, the fast way (done when
 * its first instance is made); otherwise why they run in place, two to
 * three times slower: built without it, no memory for the records, or an
 * interpreter too large for them (as UBSan makes it). Worth a warning.
 */
int wm_module_predecoded(const WmModule* module);

/*
 * The code cache: a predecoded function's records are made when it is first
 * called and dropped when they are needed for room: when an allocation for
 * records fails, when the cache is over its limit, or by
 * wm_code_cache_trim. Functions on a call stack keep theirs. One cache for
 * every module and runtime, used from one thread at a time.
 *
 * The records come from the code allocator when one is listed
 * (a WmAllocatorPart of kind wm_code_allocator; none: the engine's): a host that charges memory to its
 * programs can leave the cache, which they share, out of their accounts.
 */
/* Bytes of records the cache may hold before it drops some; 0 (the default): as many as memory allows. */
void wm_code_cache_limit(size_t bytes);
/* Bytes of records it holds. */
size_t wm_code_cache_bytes(void);
/* Bytes the area holding the records takes from the code allocator, holes and unused tops included (decision 18). */
size_t wm_code_area_bytes(void);
/*
 * Drop records until at most keep bytes are left, or only those of
 * functions on a call stack; the bytes left. Not from inside the engine's
 * calls other than a host function's.
 */
size_t wm_code_cache_trim(size_t keep);

/*
 * Finds what an import binds to. Returning an error fails the
 * instantiation; leaving a function import unresolved (out->as.func NULL)
 * makes calls to it trap until wm_instance_link_function binds it.
 */
typedef int (*WmResolver)(void* context, const char* module, uint32_t module_length, const char* name,
                               uint32_t name_length, uint8_t kind, WmExtern* out);
/*
 * The type a function import declares, for a resolver that makes the
 * function itself: name is the pointer the resolver was given. 0 when it
 * names no function import of the module.
 */
int wm_module_import_type(const WmModule* module, const char* name, const uint8_t** params, uint32_t* param_count,
                          const uint8_t** results, uint32_t* result_count);
/*
 * How deep the calls from export name can go: the stack's bytes and the
 * frames a runtime needs for them (wm_runtime_new). -WM_ELIMIT when they
 * have no bound: calls can come back to a function on their path, or go
 * through a table the host can fill.
 */
int wm_module_stack_need(const WmModule* module, const char* name, uint32_t length, uint32_t* stack_bytes,
                         uint32_t* frames);

/*
 * What a module imports or exports, for a host that links modules itself
 * (decision 23). Names, signatures and section bytes point into the
 * module's bytes: they are read as those are (WM_RD8 where a program is
 * in program memory) and live as long as they do.
 */
typedef struct WmExternType
{
    /* Imports only: the module named; NULL for an export. */
    const char* module;
    uint32_t module_length;
    const char* name;
    uint32_t name_length;
    uint8_t kind;
    /* In its kind's index space: an import's comes before the module's own. */
    uint32_t index;
    /* Functions: the signature. */
    const uint8_t* params;
    const uint8_t* results;
    uint32_t param_count;
    uint32_t result_count;
    /* Tables: the element type; globals: the value type, and whether it is mutable. */
    uint8_t type;
    uint8_t mutable_;
    /* Tables and memories: the limits; page_log2 for memories, 16 or 0 (custom page sizes). */
    uint32_t min;
    uint32_t max;
    uint8_t has_max;
    uint8_t page_log2;
} WmExternType;

/*
 * The imports and exports, in the module's order, as WebAssembly's JS API
 * gives them (Module.imports, Module.exports): how many there are, and out
 * filled when index is below that.
 */
uint32_t wm_module_imports(const WmModule* module, uint32_t index, WmExternType* out);
uint32_t wm_module_exports(const WmModule* module, uint32_t index, WmExternType* out);
/*
 * Every memory and table the module has, in their index space: the
 * imported ones first, with the names they are imported by, then its own
 * (module and name NULL).
 */
uint32_t wm_module_memories(const WmModule* module, uint32_t index, WmExternType* out);
uint32_t wm_module_tables(const WmModule* module, uint32_t index, WmExternType* out);
/*
 * The custom sections of that name (Module.customSections): how many there
 * are, and the contents of the one at index, after its name, when index is
 * below that.
 */
uint32_t wm_module_custom_sections(const WmModule* module, const char* name, uint32_t name_length, uint32_t index,
                                   const uint8_t** bytes, uint32_t* size);

/*
 * Stores (decision 25), as wasm-c-api's wasm_store_t: the owner of what a
 * process makes. Every instance, memory, table, global and runtime is made
 * in a store, and modules may be: they go with it, in whatever order they
 * were made and linked; one can still be freed alone with its own free
 * function. What is the engine's belongs to no store: modules loaded with
 * none, host functions. host is the owner's, for the owner's own use.
 */
WmStore* wm_store_new(void* host);
void wm_store_free(WmStore* store);
void* wm_store_host(const WmStore* store);
/* The engine a store belongs to; the default engine for NULL, and always without WM_STORE_BYTES. */
WmEngine* wm_store_engine(const WmStore* store);
/*
 * A store in engine (wm_store_new is the default engine's); NULL without
 * memory, or for another engine without WM_STORE_BYTES. The engine and its
 * allocator must outlive the store and its charged blocks.
 */
WmStore* wm_store_new_in(WmEngine* engine, void* host);
/*
 * With WM_STORE_BYTES, bytes allocated for the store's objects, and the
 * most it has held: its instances, memories (their frames in RAM from the
 * heap, not from a frame pool), tables, globals, runtimes, modules loaded
 * for it, and what a linker allocates for it (wm_store_allocate). What is
 * the engine's is charged to no store: modules loaded with no store,
 * predecoded code, host functions. 0 without it.
 */
size_t wm_store_bytes(const WmStore* store);
size_t wm_store_peak_bytes(const WmStore* store);
/*
 * Asked before a memory or a table of a store is made or grows (memory.grow,
 * table.grow, an instance's own, the host's wm_memory_grow): kind is
 * WM_EXTERN_MEMORY or WM_EXTERN_TABLE, bytes what the store's memories and
 * tables would then hold (a table's elements at a pointer's size). 0 says
 * no: memory.grow and table.grow give -1, an instance or a memory is not
 * made (-WM_ENOMEM). As the pager's reserve, the host decides how much a
 * program may have: what a program can grow by while it runs; what an
 * instance takes besides is fixed when it is made. None listed: yes.
 */
typedef int (*WmStoreGrowing)(void* host, WmStore* store, uint8_t kind, size_t bytes);
/* As a part (kind wm_store_limit): the host's answer; detached, yes again. */
typedef struct WmStoreLimit
{
    WmPart part;
    WmStoreGrowing growing;
} WmStoreLimit;
extern const WmPartKind wm_store_limit;
/* As wm_allocate, charged to store: for a linker's own records, freed before the store or with wm_allocate. */
void* wm_store_allocate(WmStore* store, void* ptr, size_t size);
/*
 * Everything in the store but its memories goes: instances, tables,
 * globals, runtimes, modules loaded for it. The memories stay, their frames
 * where they are (a swapped-out task leaves them to the pager), for
 * instances made again on them (wm_instance_new_with_memory).
 */
void wm_store_release(WmStore* store);
/* The store's memories, oldest first: NULL past the last. */
WmMemory* wm_store_memory(const WmStore* store, uint32_t index);

/*
 * Call unused(context, module) each time the module's last instance goes,
 * in any store: its owner may free it then, or keep it for the next. NULL
 * calls nothing.
 */
void wm_module_on_unused(WmModule* module, void (*unused)(void* context, WmModule* module), void* context);
/* Instances of the module now, in every store and none. */
uint32_t wm_module_instance_count(const WmModule* module);

/*
 * Instantiate in a store of the module's engine, with imports and segments
 * followed by the start function on a runtime of that engine. With runtime
 * NULL the start function waits for
 * wm_instance_start, so imports can be linked first. A memory the module
 * defines is made in the store, and stays there when the instance goes
 * (wm_store_release keeps it for an instance made again on it). A failure
 * once the imports are linked (a segment out of bounds, a trap in the start
 * function) leaves *out set: its functions may already be in imported
 * tables, so it stays in the store until the store goes, or until
 * wm_instance_free.
 */
int wm_instance_new(WmInstance** out, WmStore* store, WmModule* module, WmRuntime* runtime,
                         WmResolver resolver, void* context);
/*
 * An instance in store on memory, one of the store's (wm_store_memory) that
 * an earlier instance of the same module had: no data segments written into
 * it, no start function; the program goes on from a state snapshot
 * (wm_snapshot_write_state), a task back from swap. A module that imports
 * its memory has memory bound to that import instead (the resolver is not
 * asked for it), with no data segments written either: a library rebuilt
 * on a program's memory (decision 24).
 */
int wm_instance_new_with_memory(WmInstance** out, WmStore* store, WmModule* module, WmMemory* memory,
                                     WmResolver resolver, void* context);
int wm_instance_start(WmInstance* instance, WmRuntime* runtime);
void wm_instance_free(WmInstance* instance);
/* A function export's object is made the first time it is asked for (decision 33): -WM_ENOMEM short of heap. */
int wm_instance_export(WmInstance* instance, const char* name, uint32_t length, WmExtern* out);
/*
 * Bind a function import the resolver left unresolved (index in the
 * function index space) to a host function or a function of another
 * instance, of the import's type: calls go straight into it, and table
 * entries made of the import see it. A function import still unlinked is
 * refused as the target.
 */
int wm_instance_link_function(WmInstance* instance, uint32_t index, WmFunc* func);
WmMemory* wm_instance_memory(const WmInstance* instance);

/*
 * Host functions get the arguments in slots and leave the results there,
 * from slots[0]. memory is the calling instance's (NULL without one).
 * wm_host_function_new gives NULL without memory, or for more than 32767
 * parameters or results.
 */
typedef int (*WmHostFunction)(WmRuntime* runtime, void* user, uint32_t* slots, WmMemory* memory);

WmFunc* wm_host_function_new(const uint8_t* params, uint32_t param_count, const uint8_t* results,
                             uint32_t result_count, WmHostFunction function, void* user);
void wm_host_function_free(WmFunc* func);

/*
 * Parts (decision 35): a system is a list of parts, each a kind that knows
 * how to attach it and what it attaches; what no list names is not linked.
 * The kernel and the devices add kinds of their own on top of the engine's.
 *
 * A part is a constant structure whose first field is its kind (WmPart); a
 * part with nothing to say is the kind alone. A list is pointers to them:
 *
 *     static const WmHostImports env = { &wm_host_imports, "env", functions, WM_COUNT(functions), NULL };
 *     static const WmPart* const parts[] = { &wm_fast, &wm_paging, &env.part };
 *     wm_parts_attach(parts, WM_COUNT(parts));
 *
 * Attached in order, kinds marked first (allocators) before the others
 * wherever they are listed. The registry reserves its record after the
 * first pass, before attaching the other parts. On error, parts with
 * detach callbacks are detached in reverse order. Parts without detach
 * remain installed. wm_part_failed names the part whose callback failed.
 * A part attached later
 * (wm_part_attach) is seen by modules instantiated after it. Nothing is
 * copied: a list and its parts stay while attached (static const, in
 * flash). Not from an interrupt.
 */

#define WM_COUNT(array) ((uint32_t)(sizeof(array) / sizeof((array)[0])))

int wm_parts_attach(const WmPart* const* parts, uint32_t count);
/* The same for engine; wm_parts_attach is the default engine's. */
int wm_parts_attach_in(WmEngine* engine, const WmPart* const* parts, uint32_t count);
int wm_part_attach_in(WmEngine* engine, const WmPart* part);
int wm_part_detach_in(WmEngine* engine, const WmPart* part);
int wm_part_attach(const WmPart* part);
/*
 * One attached alone (wm_part_attach), whose kind can detach.
 * A pager or frame pool still in use returns -WM_EBUSY.
 */
int wm_part_detach(const WmPart* part);
/*
 * Everything attached, the last first (a host's shutdown).
 * Release memories and borrowed host frames before shutting paging down.
 */
void wm_parts_detach_all(void);
/* The part whose attach failed last (NULL: none); (*part)->name names its kind. */
const WmPart* wm_part_failed(void);
/* The same in engine. */
const WmPart* wm_part_failed_in(const WmEngine* engine);

/* A list of parts as one part: a board, a set of libraries. Kind: wm_part_list. */
typedef struct WmPartList
{
    WmPart part;
    const WmPart* const* parts;
    uint32_t count;
} WmPartList;
extern const WmPartKind wm_part_list;

/*
 * Objects (decision 68): a part of a kind with methods. Its calls hold one
 * function for each method, in the kind's order, NULL for one it has not
 * (the kind says which it may lack); a structure with data of its own has
 * the object as its first field. A method reads its arguments from args,
 * cells in the order of its signature (i32 and f32 one each, i64 and f64
 * two, low half first), and returns its answer: an i32 sign-extended, an
 * i64 as it is, an f32's or f64's bits; nothing (0) for none. An error is
 * a negative answer, where its kind says answers can be errors, and a call
 * that cannot be made (a trap) answers its negative WM_E code the same
 * way. method is the index of the method called, so one function may
 * stand for all of them (an object of a .wasm module's, one on another
 * chip).
 *
 * Buffers (decision 69): a method's signature names bytes of the caller's
 * with b (the method reads them) or B (it may also write them; what it
 * does not write stays as it was); each takes
 * WM_POINTER_CELLS cells for the pointer (wm_args_pointer,
 * wm_args_set_pointer), then one for its length in bytes. A native method
 * gets the caller's own bytes; a .wasm one gets them copied into its
 * memory, and B's copied back when it returns. The method uses them only
 * while it runs.
 *
 * Handles (decision 70): an object of the host's (a module, a store) is h
 * in a signature, H at its last use (the host is done with it); its
 * pointer in WM_POINTER_CELLS cells, NULL for none. A native method gets
 * the pointer; a .wasm one a number, the same for the same object until
 * its H, then given to another: a key it may keep, never an address.
 */
#define WM_POINTER_CELLS ((sizeof(void*) + 3u) / 4u)
/* The pointer through a union: each cell copied, as standard C reads one type's bytes as another's. */
static inline void* wm_args_pointer(const uint32_t* args)
{
    union { void* pointer; uint32_t cells[(sizeof(void*) + 3u) / 4u]; } at = {0};
    for (uint32_t i = 0u; i < WM_POINTER_CELLS; ++i)
        at.cells[i] = args[i];
    return at.pointer;
}
static inline void wm_args_set_pointer(uint32_t* args, const void* pointer)
{
    union { const void* pointer; uint32_t cells[(sizeof(void*) + 3u) / 4u]; } at = {0};
    at.pointer = pointer;
    for (uint32_t i = 0u; i < WM_POINTER_CELLS; ++i)
        args[i] = at.cells[i];
}

typedef struct WmObject WmObject;
typedef int64_t (*WmMethodCall)(const WmObject* self, uint32_t method, const uint32_t* args);
struct WmObject
{
    WmPart part;
    const WmMethodCall* calls;
};
static inline int64_t wm_object_call(const WmObject* object, uint32_t method, const uint32_t* args)
{
    return object->calls[method](object, method, args);
}

/*
 * An object of a .wasm module (decision 68): method i of kind is the
 * export named methods[i].name of instance, of that signature, or NULL
 * when the module exports no such name; the same kind as a native object,
 * attached the same way (the kind's attach refuses one without a method it
 * needs). Its calls run on runtime, which is the object's alone, to their
 * end: a stop (a frame read in the background, a yield) is resumed at
 * once, so the runtime must not limit fuel. wm_object_wasm makes it in
 * object, which then stays where it is: 0; -WM_EUNLINKABLE for an export
 * of another type; -WM_EINVAL for a kind of no methods or of more than
 * WM_OBJECT_METHODS, a method's signature that is none, or a runtime with
 * fuel; object is then all zeros. The instance and the runtime stay the
 * host's, alive while the object is used.
 *
 * Handles (decision 70): the object numbers the host's objects it passes
 * from 1 (0 for NULL) in a table of its own, allocated when the first
 * comes and grown as needed; wm_object_wasm_free frees it, and the object
 * is then all zeros. A call whose table cannot grow fails
 * (-WM_ENOMEM).
 *
 * Buffers (decision 69): a module whose methods take any needs a memory
 * and the Component Model's export cabi_realloc (i(iiii): old address, old
 * size, alignment, new size; the new address, 0 for none), or it is
 * refused (-WM_EUNLINKABLE). The object keeps one area of the module's
 * memory, grown through cabi_realloc as a call needs, and copies each
 * call's bytes there.
 */
#define WM_OBJECT_METHODS 8u
typedef struct WmWasmObject
{
    WmObject object;
    WmRuntime* runtime;
    WmMethodCall calls[WM_OBJECT_METHODS];
    WmFunc* funcs[WM_OBJECT_METHODS];
    WmMemory* memory;     /* the module's, for buffers */
    WmFunc* realloc;      /* cabi_realloc; NULL when no method takes a buffer */
    uint32_t area, area_bytes;
    struct WmWasmObject* self; /* itself, as its calls change it (a call gets the object const) */
    const void** handles; /* the host's objects by number - 1; NULL where none */
    uint32_t handle_count;
    uint32_t walked;      /* a bit per method whose arguments have buffers or handles */
} WmWasmObject;
int wm_object_wasm(WmWasmObject* object, const WmPartKind* kind, WmInstance* instance, WmRuntime* runtime);
void wm_object_wasm_free(WmWasmObject* object);

/*
 * wm_fast, the register loop (decision 29): a module whose first instance
 * comes after it runs predecoded, two to three times faster than in place,
 * for RAM for its records (the code cache below). A host that does not
 * list it carries none of the loop, its translation or the cache
 * (Cortex-M4: about 37 KB of flash) and runs every module in place. It
 * stays. Unsupported where the engine cannot have it (WM_PREDECODE 0, AVR).
 *
 * wm_paging (decision 30): a memory the heap has no block for is made or
 * grows in frames anywhere in the heap, so it never needs a large free
 * block, and a pager can move frames to storage (below). A host that does
 * not list it, nor a pager or a frame pool, carries none of it (Cortex-M4:
 * about 7 KB of flash). Unsupported where it is not built (WM_FRAME_SIZE 0,
 * AVR).
 */
extern const WmPart wm_fast, wm_paging;

/*
 * Texts of reasons (wm_reason_text), a part: a brick's table of texts from
 * reason first on, count of them. The engine's is wm_error_texts; a build
 * that lists none has no text of any reason.
 */
typedef struct WmReasonTexts
{
    WmPart part;
    uint32_t first;
    uint32_t count;
    const char* const* texts;
} WmReasonTexts;
extern const WmPartKind wm_reason_texts;
extern const WmReasonTexts wm_error_texts;

/*
 * Every allocation of the engine from the host's heap (kind wm_allocator),
 * or its code's (wm_code_allocator): attached before the other parts of its
 * list wherever it is listed, and refused once anything was allocated, as
 * that would be freed by another allocator.
 */
typedef struct WmAllocatorPart
{
    WmPart part;
    WmAllocator allocator;
} WmAllocatorPart;
extern const WmPartKind wm_allocator, wm_code_allocator;

/*
 * Host imports: functions programs may import, by module and name, with
 * their signature: one result letter or v, then the parameters in
 * parentheses ("i(iI)": i i32, I i64, f f32, F f64). Each function is made
 * once and shared by every module that imports it. A table names its
 * module (NULL: any) and its functions, or finds them itself (find: several
 * modules, versions); asked in the order attached, the first that has a
 * name links it. With absent, find is asked again after every table found
 * none: what it answers then (WASI: ENOSYS). Kind wm_host_imports, or
 * wm_host_imports_first: asked before those attached earlier (the kernel's
 * own interfaces, attached after a host's list).
 */
typedef struct WmHostImport
{
    const char* name;
    const char* signature;
    WmHostFunction function;
} WmHostImport;

typedef int (*WmHostImportFind)(WmEngine* engine, const WmModule* program, const char* module, uint32_t module_length,
                                     const char* name, uint32_t name_length, int absent, WmFunc** out);

typedef struct WmHostImports
{
    WmPart part;
    const char* module;
    const WmHostImport* functions;
    uint32_t count;
    WmHostImportFind find;
} WmHostImports;
extern const WmPartKind wm_host_imports, wm_host_imports_first;

/*
 * The function a program's import binds to: the attached tables', made
 * once (NULL in *out when none has it). A host's own resolver calls it;
 * a host with no other imports gives wm_host_imports_resolve, the module as
 * its context: wm_instance_new(&i, store, module, rt, wm_host_imports_resolve, module).
 * Lookup uses the module's engine (its store's, or the one it is shared
 * in). A custom finder receives the same engine.
 */
int wm_host_import_find(const WmModule* program, const char* module, uint32_t module_length, const char* name,
                             uint32_t name_length, WmFunc** out);
int wm_host_imports_resolve(void* program, const char* module, uint32_t module_length, const char* name,
                                 uint32_t name_length, uint8_t kind, WmExtern* out);
/* The function for signature and function, made once and shared (as tables' are). */
int wm_host_function_shared(const char* signature, WmHostFunction function, WmFunc** out);
/* The same cache lookup for an explicit engine, as passed to a table's find callback. */
int wm_host_function_shared_in(WmEngine* engine, const char* signature, WmHostFunction function, WmFunc** out);
/* A signature's types: 0, or -1 when it is not one (more than 16 parameters, a letter that is no type). */
int wm_signature(const char* signature, uint8_t params[16], uint32_t* param_count, uint8_t* result,
                 uint32_t* result_count);
/*
 * The other way: the signature of function import name of module (name as
 * for wm_module_import_type), for a host function made to its type; 1, or
 * 0 when it names none or its type has none (a reference, two results,
 * more than 20 parameters).
 */
int wm_module_import_signature(const WmModule* module, const char* name, char signature[24]);
/*
 * Whether two functions are the same one: the same object, or an import
 * wm_instance_link_function bound and its target (the import is a copy of
 * it), as a table entry made of either is.
 */
int wm_func_equal(const WmFunc* a, const WmFunc* b);
void wm_func_type(const WmFunc* func, const uint8_t** params, uint32_t* param_count, const uint8_t** results,
                  uint32_t* result_count);

/* Made in store (not NULL), for imports a host gives. */
WmGlobal* wm_global_new(WmStore* store, uint8_t type, uint8_t mutable_, uint64_t value);
void wm_global_free(WmGlobal* global);
uint8_t wm_global_type(const WmGlobal* global);
uint64_t wm_global_get(const WmGlobal* global);
/* For the host: a linker fills an immutable global it made before the module that imports it runs. */
void wm_global_set(WmGlobal* global, uint64_t value);

WmTable* wm_table_new(WmStore* store, uint8_t type, uint32_t size, uint32_t max);
void wm_table_free(WmTable* table);
/* Grow by delta entries (null): the old size, or 0xFFFFFFFF when it cannot grow. */
uint32_t wm_table_grow(WmTable* table, uint32_t delta);
/* Table.length, get and set of WebAssembly's JS API, for funcref tables; get gives NULL for null. */
uint32_t wm_table_size(const WmTable* table);
WmFunc* wm_table_get(const WmTable* table, uint32_t index);
int wm_table_set(WmTable* table, uint32_t index, WmFunc* func);

/* In store (not NULL); page_log2 16 for 64 KiB pages, 0 for 1-byte pages (custom page sizes). */
WmMemory* wm_memory_new(WmStore* store, uint32_t pages, uint32_t max_pages, uint8_t page_log2);
void wm_memory_free(WmMemory* memory);
uint32_t wm_memory_grow(WmMemory* memory, uint32_t delta);
/*
 * The memory's bytes in one block, and its size; NULL when it is paged (the
 * heap had no block that large), and then wm_memory_read and
 * wm_memory_write reach it. For reading: a host that writes a memory with
 * a pager writes through wm_memory_write or wm_memory_pointer, which count
 * the change (wm_memory_clean).
 */
uint8_t* wm_memory_data(const WmMemory* memory, uint32_t* size);
/* Copy bytes out of a memory or into it, one block or paged: a trap error when they are out of bounds. */
int wm_memory_read(WmMemory* memory, uint32_t address, void* out, uint32_t length);
int wm_memory_write(WmMemory* memory, uint32_t address, const void* data, uint32_t length);
/*
 * The length bytes at address as one piece of host memory, for a host that
 * works on them in place (a port reading a buffer, DMA): always in a
 * one-block memory, in a paged one when they lie in one frame or in the
 * block it grew out of. *out is NULL when they are split across frames
 * (copy them with wm_memory_read and wm_memory_write instead), and the
 * result is a trap error when they are out of bounds. The pointer holds
 * until the memory grows.
 */
int wm_memory_pointer(WmMemory* memory, uint32_t address, uint32_t length, uint8_t** out);
/* The bytes of a memory in RAM: all of a one-block memory, the frames of a paged one in RAM. */
uint32_t wm_memory_resident(const WmMemory* memory);

/*
 * Swapping (not on AVR). A host with storage for frames sets a pager before
 * it makes memories. Then every memory is paged and takes its frames only
 * when they are touched, as RAM a cache of what the memory holds: the host
 * may take a frame out of RAM into its storage (wm_memory_frame_take), and
 * a touch brings it back. Nothing is promised that cannot be kept: making
 * or growing a memory first reserves its frames with the host, which says
 * yes only for as many as its storage holds.
 *
 * The pager names a frame by its memory and index and places it in its
 * storage as it likes; the engine keeps only a bit per frame (whether the
 * pager has a copy). A frame keeps its copy from when it is first stored
 * until its memory goes, so a frame that came back and was not written
 * since (clean, as a store to it was never let through) leaves RAM without
 * being written again, and one that was never written leaves as zeros.
 */
typedef struct WmPager
{
    WmPart part;   /* wm_pager */
    void* context;
    /* Room for frames more (fewer when negative) in storage: nonzero says yes. */
    int (*reserve)(void* context, int32_t frames);
    /*
     * A frame is about to come into RAM: the host takes another out first
     * if it keeps RAM to a budget, and again (again nonzero) each time the
     * heap had no room for it. 0: it cannot make room.
     */
    int (*room)(void* context, int again);
    /*
     * Store the bytes of frame index of memory, in place of the copy it
     * had, if any. When it fails, the copy it had stays.
     */
    int (*write)(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame);
    /* Read the copy of frame index of memory. */
    int (*read)(void* context, WmMemory* memory, uint32_t index, uint8_t* frame);
    /* The copy of frame index of memory is not needed any more (its memory went, or the frame is zeros again). */
    void (*drop)(void* context, WmMemory* memory, uint32_t index);
    /*
     * Optional, for storage that reads in the background: start reading a
     * frame a program touched (frame index of memory). NULL: read already;
     * WM_STOP_PAGE: started, and the program's call stops with
     * WM_STOP_PAGE, to go on (wm_resume, the access runs again) once the
     * host has said wm_memory_frame_loaded. finish waits for a read in
     * flight to end, for anyone else who needs the frame; its result is the
     * read's, and no wm_memory_frame_loaded follows.
     */
    int (*read_start)(void* context, WmMemory* memory, uint32_t index, uint8_t* frame);
    int (*finish)(void* context, WmMemory* memory, uint32_t index);
    /*
     * Optional, for storage that writes in the background: start writing a
     * dirty frame that leaves RAM (in place of its copy, as write). NULL:
     * written already; WM_STOP_PAGE: started, and the frame stays in RAM,
     * out of the TLB, until the host says wm_memory_frame_stored; a touch
     * meanwhile keeps it in RAM. finish waits for such a write too.
     */
    int (*write_start)(void* context, WmMemory* memory, uint32_t index, const uint8_t* frame);
    /*
     * Optional: may a memory of this many frames more stay in RAM in one
     * block? Nonzero: yes. A memory in one block is reached as one without a
     * pager is, at full speed; all its frames count as in RAM, and its
     * storage is reserved as for any other. It leaves RAM whole, through
     * wm_memory_block_out, and goes on paged. NULL: every memory is paged.
     */
    int (*block)(void* context, uint32_t frames);
} WmPager;
/* As a part: the pager memories made from now on use, bringing in paging; detached, memories stay in RAM. */
extern const WmPartKind wm_pager;
/*
 * The region frames of memories with a pager come from (kind
 * wm_frame_pool): frames of wm_frame_size() bytes each, as many as the
 * host keeps in RAM for them (not listed: frames from the heap); it brings
 * in paging. Listed with the pager, before memories are made. Frames then
 * never cut up the heap, and a memory in one block is its frames in a row
 * in the pool: the engine moves frames, between calls, to make room for a
 * block (not those of a memory a call in progress uses, nor pinned ones).
 */
typedef struct WmFramePool
{
    WmPart part;
    uint8_t* memory;
    uint32_t frames;
} WmFramePool;
extern const WmPartKind wm_frame_pool;
/* Paged memories with a pager, one after another from NULL. */
WmMemory* wm_memory_next(WmMemory* after);
/*
 * The pager's CLOCK hand: the next frame in RAM, going round the frames in
 * RAM of all memories with a pager (only those, however much is in
 * storage). 0 when none is in RAM. The host looks at the frame and may take
 * it out (wm_memory_frame_look, wm_memory_frame_take).
 */
int wm_pager_hand(WmMemory** memory, uint32_t* index);
/* A memory's frames, of wm_frame_size() bytes each. */
uint32_t wm_memory_frames(const WmMemory* memory);
/*
 * Whether frame index may be taken out of RAM: -1 when it is not in RAM or
 * must stay (pinned, in the block the memory grew out of), else 1 when it
 * was touched since the last look and 0 when not. Looking clears the mark,
 * so the next touch sets it again (a CLOCK hand).
 */
int wm_memory_frame_look(WmMemory* memory, uint32_t index);
/*
 * Take frame index out of RAM into the pager's storage: 0 when it is
 * out, WM_STOP_PAGE when it is being written in the background (its RAM
 * goes once the write ends).
 */
int wm_memory_frame_take(WmMemory* memory, uint32_t index);
/*
 * Keep the frames of a range in RAM (delta 1) while the host works on them
 * through a pointer, or let them go again (delta -1).
 */
int wm_memory_pin(WmMemory* memory, uint32_t address, uint32_t length, int delta);
/* Frames in RAM across all memories with a pager. */
uint32_t wm_pager_resident(void);
/* The size of a frame in bytes, as built (WM_FRAME_SIZE); 0 when memory is always one block. */
uint32_t wm_frame_size(void);
/*
 * A zeroed frame for the host's own use, such as a program's state on its
 * way to the pager's storage: made as a memory's frame is, from the frame
 * pool or the heap, the pager making room when there is none (it counts in
 * wm_pager_resident until given back). NULL when there is none to be had.
 */
uint8_t* wm_frame_get(void);
void wm_frame_put(uint8_t* frame);
/* A background read the pager started has ended: the frame is in RAM (result NULL) or back in storage. */
void wm_memory_frame_loaded(WmMemory* memory, uint32_t index, int result);
/* A background write the pager started has ended: the frame's RAM goes (result NULL), or it stays, dirty. */
void wm_memory_frame_stored(WmMemory* memory, uint32_t index, int result);
/* The bytes of a memory that are only in the pager's storage, not in RAM. */
uint32_t wm_memory_stored(const WmMemory* memory);
/*
 * Forget frame index's copy: the frame comes into RAM (if it was out), the
 * pager drops the copy, and the frame counts as dirty, so it is written
 * anew when it leaves again. For a host that empties one of its stores.
 * 0 when done or when the frame had no copy.
 */
int wm_memory_frame_unstore(WmMemory* memory, uint32_t index);
/*
 * Write one more frame of a memory with a pager to storage ahead of need,
 * keeping it in RAM, so that it leaves RAM later with no write: the next
 * frame of a memory in one block not copied since its bytes last could
 * change (a run of its code, a host write), or a dirty frame of a paged
 * memory, which is clean then. A frame all zero is not written, its copy
 * let go. *out_written is 1 when a frame was written, 0 when all have their
 * copy. For the host between runs, one frame at a time, for memories of
 * programs that will not run soon (as Linux writes back dirty pages ahead).
 */
int wm_memory_clean(WmMemory* memory, uint32_t* out_written);
/* The frames of a memory with a pager that are in RAM in one block (see block in WmPager); 0 when it is paged. */
uint32_t wm_memory_block_frames(const WmMemory* memory);
/*
 * A memory in one block leaves RAM whole: its frames go to the pager's
 * storage (those still all zero need none), the block is freed and the
 * memory goes on paged, its frames coming back when touched. 0 when it
 * is done or there was no block; an error (the block stays) when a write
 * failed or a host has a range of it pinned. Not for the memory of a
 * program that is running (its calls hold the block's address): from the
 * host between calls, or while another program's call is in a host
 * function or the pager.
 */
int wm_memory_block_out(WmMemory* memory);
/*
 * A paged memory with a pager goes back into one block, reached at full
 * speed again: its frames in RAM are copied in, those in storage read back
 * (an untouched one is zero), and their RAM and copies in storage go; its
 * frames stay reserved. The host calls it when RAM has room for the block
 * (all its frames then count in RAM). 0 when done or it was a block
 * already; WM_STOP_PAGE when a frame is on its way in or out in the
 * background or pinned (try later); an error when the heap has no block
 * that large or a read failed, and the memory stays paged. Not for the
 * memory of a program that is running, as wm_memory_block_out.
 */
int wm_memory_block_in(WmMemory* memory);

/*
 * An execution stack in store (not NULL): stack_bytes for values and locals,
 * max_frames calls deep. It starts small (WM_STACK_START) and grows as calls
 * need, up to these.
 */
WmRuntime* wm_runtime_new(WmStore* store, uint32_t stack_bytes, uint32_t max_frames);
void wm_runtime_free(WmRuntime* runtime);
/* The value stack as it is now: bytes long, growing up from the start; it moves when it grows. */
uint8_t* wm_runtime_stack(const WmRuntime* runtime, uint32_t* bytes);
/* The most bytes of the value stack calls have written so far. */
uint32_t wm_runtime_stack_peak(const WmRuntime* runtime);

/*
 * Call with arguments in slots; results are written to results, in slots.
 * Returns WM_STOP_... when the call stopped early: it is then suspended where it stood, and
 * wm_resume goes on from there.
 */
int wm_call(WmRuntime* runtime, WmFunc* func, const uint32_t* args, uint32_t* results);
int wm_resume(WmRuntime* runtime, uint32_t* results);
int wm_is_suspended(const WmRuntime* runtime);
/* Calls in progress below the current one: deep inside a recursion, many. */
uint32_t wm_call_depth(const WmRuntime* runtime);

/*
 * Fuel: one unit is one WebAssembly instruction. With fuel set, a call
 * stops before the instruction that finds none left. A host function may
 * set it to 0 to stop the program once it returns. After a call that
 * trapped, the fuel left is not defined: the loops keep it in a register
 * and write it back only where the program can go on.
 */
void wm_set_fuel(WmRuntime* runtime, uint32_t fuel);
/*
 * Whether calls on this runtime may make records (decision 21); 1 by
 * default. With 0 they use the records other runtimes made and run the
 * rest in place, taking no memory and no time from the others for code.
 * The same results and fuel either way. Can change at any time, also from
 * a host function or between slices of a suspended call; takes effect at
 * the next call of a function without records. Does nothing in builds
 * without predecoding, where everything runs in place.
 *
 * Whatever this says, a function whose records find no room runs in place
 * by itself instead of failing the call.
 */
void wm_set_makes_code(WmRuntime* runtime, int makes);
void wm_disable_fuel(WmRuntime* runtime);
uint32_t wm_get_fuel(const WmRuntime* runtime);
int wm_is_fuel_enabled(const WmRuntime* runtime);

/* From a host function: stop the program once this call returns, its results still to come (WM_STOP_YIELD). */
int wm_yield(WmRuntime* runtime);
/*
 * From a host function: end the program's call with trap once the host
 * function returns, whatever it returns (the first trap said counts). For
 * an error in the program's memory the host met on the program's behalf,
 * such as a frame its pager could not bring back, which the program would
 * have trapped on itself, trap a failure (wm_fail). Returns trap.
 */
int wm_trap(WmRuntime* runtime, int trap);

/*
 * Profiling (decision 34), a part of kind wm_profile: host functions made
 * after it count their calls and the time spent in them, read on now, the
 * host's clock in its own units (processor cycles, say), before and after
 * each call; time in wasm a host function calls back into counts as its
 * own. Not listed: functions are made as before, and none of it is linked.
 * The loops are not touched: a counted function is one call deeper. The
 * profile must outlive the functions made under it.
 */
typedef struct WmProfile
{
    WmPart part;
    void* context;
    uint32_t (*now)(void* context);
} WmProfile;
extern const WmPartKind wm_profile;
/* A host function's calls and time since it was made, 1; 0 for one made without a profile. */
int wm_host_function_counts(const WmFunc* func, uint32_t* calls, uint64_t* time);

/* A function a trace names: its module, and its index in the module's function index space. */
typedef struct WmTraceFrame
{
    const WmModule* module;
    uint32_t index;
} WmTraceFrame;
/*
 * After a call ends in a trap: the functions it was in, innermost first.
 * Returns how many there are and writes the first max of them to out; kept
 * until the runtime's next call.
 */
uint32_t wm_trace(const WmRuntime* runtime, WmTraceFrame* out, uint32_t max);
/*
 * The functions a suspended call stands in now (fuel ran out, it yielded,
 * it waits), innermost first, as wm_trace gives a trap's: how many there
 * are, the first max of them in out; 0 when nothing is suspended. A
 * profiler samples where programs spend their instructions with it.
 */
uint32_t wm_frames(const WmRuntime* runtime, WmTraceFrame* out, uint32_t max);
/* The name of function index of module in its name section, length bytes, not terminated; NULL if it has none. */
const char* wm_func_name(const WmModule* module, uint32_t index, uint32_t* length);


/*
 * Snapshots of a suspended call, portable between builds and chips: they
 * load into a fresh runtime and an instance of the same module, which then
 * goes on with wm_resume. The streams return NULL or an error.
 */
typedef int (*WmSnapshotWrite)(void* context, const void* data, uint32_t size);
typedef int (*WmSnapshotRead)(void* context, void* data, uint32_t size);
int wm_snapshot_write(const WmRuntime* runtime, const WmInstance* instance, WmSnapshotWrite write, void* context);
/*
 * A state snapshot: all of it but the memory's bytes, which stay in the
 * memory. It loads only with the same memory, kept in the store when the
 * instance went (wm_store_release) and given to the new one
 * (wm_instance_new_with_memory): a program swapped out, its memory left
 * to the pager.
 */
int wm_snapshot_write_state(const WmRuntime* runtime, const WmInstance* instance, WmSnapshotWrite write,
                                 void* context);
int wm_snapshot_read(WmRuntime* runtime, WmInstance* instance, WmSnapshotRead read, void* context);

/*
 * Code images (decision 15): a module's predecoded records, written once to
 * storage the processor reads as memory (internal flash, PSRAM) and mapped
 * from there. A function whose records are not in RAM then runs from the
 * image instead of being validated and predecoded again: the code cache
 * copies records in from it while there is room and drops them back to it.
 * A function that found no room runs from the image until the cache is
 * trimmed (wm_code_cache_trim), when RAM may have room again.
 * An image fits only the module and the build that wrote it; anything
 * else is refused (-WM_EMISMATCH) and the module goes on
 * without it (write a new one).
 *
 * wm_code_image_write: through write as a snapshot is, one function in RAM
 * at a time; refused for a module that cannot be predecoded.
 * wm_code_image_map: image 4-byte aligned, valid until wm_module_free;
 * before the first instance it also saves predecoding every function to
 * start. With validation each function's records are made again and
 * compared, so an image is never trusted unchecked.
 */
int wm_code_image_write(WmModule* module, WmSnapshotWrite write, void* context);
int wm_code_image_map(WmModule* module, const void* image, uint32_t size);
/*
 * Images of every module (decision 31): whoever keeps code images is told
 * of each module the engine loads, whoever loads it (a host, a loader, a
 * library of its own), and of each it frees. loaded comes once the module
 * is parsed, before any instance: the place to map its image or to note it
 * wants one; freed, before its records go, the place to forget it. Which
 * storage, which image and when to write one stay the host's.
 * Not listed: no one is told. An object (decision 68) of these methods,
 * native or a .wasm module's, both needed:
 *   loaded(module, bytes)  v(hb)  the module, and the bytes it was loaded from,
 *                                 which live as long as it does
 *   freed(module)          v(H)   the module, its last use
 */
enum { WM_CODE_LOADED, WM_CODE_FREED };
extern const WmPartKind wm_code_images;

#ifdef __cplusplus
}
#endif

#endif
