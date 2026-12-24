/*
 * The segment loop: one tape, one loop.
 *
 * A module is translated once, in one pass that also checks it, into a tape of
 * 32-bit words for a register machine. The tape is the same on every chip.
 *
 *   op | A << 8 | B << 16 | C << 24       A, B: operands, C: the result's slot
 *
 * The tape is made of segments: up to CV_SEGMENT WebAssembly instructions in a
 * row, with one way in. A segment begins with a SEG word: its cost in fuel,
 * paid on entry, and the instruction it begins with. Between two segments the
 * machine is exactly WebAssembly's: every local and operand in its slot, every
 * caller at its place. So a stop asked for by a timer, a move to another board
 * and a snapshot need nothing but what is there (cv_where, cv_save).
 *
 * Inside of a segment values may be folded. Every word has a cost of 4 bits
 * beside the tape: how many instructions end with it (15: not an operation, a
 * literal of the one before). Short of a segment's cost, the operations that
 * fit run from a short window that ends in EDGE: the same words, the same loop.
 *
 * What may take long or wait (memory in bulk, a call of the host's) begins a
 * segment of its own and keeps what is left of it in its operands' slots.
 */
#ifndef CV_H
#define CV_H
#include <stddef.h>
#include <stdint.h>
#ifdef CV_OPTIONS
#include CV_OPTIONS
#endif
#ifndef CV_I64
#define CV_I64 1
#endif
#ifndef CV_FLOAT
#define CV_FLOAT CV_I64
#endif
#ifndef CV_REFS /* references, tables beyond one, segments kept for later, what modules share with each other */
#define CV_REFS 1
#endif
#ifndef CV_UNROLL /* a handler for each form of an operation (speed), or one that decodes (flash) */
#define CV_UNROLL 1
#endif
#ifndef CV_SMALL /* programs and tapes of less than 64 K bytes and words: 16 bits for places in them */
#define CV_SMALL 0
#endif
#ifndef CV_CHECK /* a module is checked as it is translated; 0: only programs checked before */
#define CV_CHECK 1
#endif
#ifndef CV_LINES /* the tape may be in a store, read by lines; 0: only where the processor addresses it */
#define CV_LINES 1
#endif
#ifndef CV_PAGED /* memory may be in blocks, through page(); 0: only in one */
#define CV_PAGED 1
#endif
#ifndef CV_LABELS /* computed goto, or a switch */
#define CV_LABELS CV_UNROLL
#endif
#ifndef CV_PARTS /* imports by ports: a part in C or in WebAssembly behind each, changed while programs run */
#define CV_PARTS 1
#endif
#define CV_LINKS (CV_REFS || CV_PARTS) /* instances that call each other */
#ifndef CV_BYTE /* a byte of the module at P (flash of an AVR: pgm_read_byte) */
#define CV_BYTE(P) (*(P))
#endif

#ifndef CV_ROM /* constants read with CV_BYTE: where they are (an AVR: PROGMEM) */
#define CV_ROM
#endif

#if CV_LABELS && !CV_UNROLL
#error computed goto needs specialized handlers
#endif
#if CV_FLOAT && !CV_I64
#error CV_FLOAT needs CV_I64
#endif

#if CV_SMALL
typedef uint16_t CvPlace;
#else
typedef uint32_t CvPlace;
#endif

enum { CV_WIDE = !CV_SMALL, CV_NEAR = 6 }; /* frames of over 250 slots, 1000 bytes: not in a small build. */ /* CV_NEAR: slots after the parameters of one, for what is on its way from or to the far ones */
#ifndef CV_SEGMENT /* a segment is at most so many WebAssembly instructions: how long a stop waits; not over 60 */
#define CV_SEGMENT 32
#endif
enum { CV_SEG_COST = 63, CV_SEG_AT = 14 }; /* a SEG: its cost in 6 bits, then its place */
enum { CV_LINE = 16 }; /* words; no operation crosses from one line to the next */

typedef enum {
    CV_OK, CV_FUEL, CV_YIELD, CV_WAIT, /* stops: cv_run again goes on */
    CV_DONE,
    CV_TRAP_UNREACHABLE = 16, CV_TRAP_MEMORY, CV_TRAP_DIV0, CV_TRAP_OVERFLOW, CV_TRAP_CONVERT, CV_TRAP_STACK,
    CV_TRAP_TABLE, CV_TRAP_NULL, CV_TRAP_TYPE, CV_TRAP_HOST,
    CV_BAD_MODULE = 32, CV_UNSUPPORTED, CV_TOO_BIG, CV_IO, CV_UNLINKABLE
} CvStatus;

/* A line of the tape in RAM: its words, an EDGE after them, their costs. */
typedef struct { uint32_t w[CV_LINE + 1]; uint8_t c[CV_LINE / 2]; uint16_t tag; uint8_t dirty; } CvLine;

/* The tape: words the processor addresses, or lines read from a store. */
typedef struct {
    uint32_t* words; uint8_t* costs; /* NULL: by lines */
    CvPlace cap, n;                  /* words */
    uint16_t first;                  /* its first line in the store: modules can share the lines in RAM */
    CvLine* lines; uint16_t nlines;
    int (*io)(void* ctx, CvPlace line, CvLine* l, int write); /* CV_OK, CV_WAIT (reads while running), CV_IO */
    void* ctx;
} CvTape;

typedef struct {
    const uint8_t* bytes; CvPlace len;
    CvPlace types, imports, funcs, tables, globals, exports, elems, code, datas; /* section bodies, 0: none */
    uint16_t nimports, nfuncs, nglobals, nimpglobals, ntables, nimptables; /* nimports: functions; ntables: with those */
    uint16_t gslots, nsegs, nelems;   /* slots of its own globals; segments, when any is kept or dropped by the code */
    uint32_t mempages, memmax;        /* memmax ~0: none said */
    CvPlace start;                    /* function, ~0: none */
    uint8_t hasmem, impmem, pagelog;  /* a page of memory: 1 << pagelog bytes */
    CvTape* tape;
} CvModule;

/* What instances have, and may have in common. */
typedef struct CvMemory {
    uint8_t* at; uint32_t len;        /* in one block; NULL: through page() */
    uint32_t max;                     /* pages, ~0: none said */
    /* The bytes at EA: *at, the block's first address and length. CV_OK, CV_WAIT, or CV_TRAP_MEMORY. */
    int (*page)(void* ctx, uint32_t ea, int write, uint8_t** at, uint32_t* lo, uint32_t* len);
    int (*grow)(struct CvMemory* m, uint32_t len); /* room for LEN bytes, the new ones 0: CV_OK; NULL: always refused */
    void* ctx; uint8_t pagelog;
    uint8_t resident_pin; /* backing block remains pinned across accesses */
    uint8_t* resident_at; /* optional immutable lease published before admission */
    uint32_t resident_lo, resident_len;
} CvMemory;

/*
 * A reference is one slot, 0: null. Of a function: 1 << 31 | instance << 20 |
 * entry on its tape; of the host: any other number. In a table a function of
 * the table's owner is type + 1 << 20 | entry: call_indirect compares once.
 */
typedef struct CvTable {
    uint32_t* at; uint32_t len;
#if CV_REFS
    uint32_t max;
    int (*grow)(struct CvTable* t, uint32_t len); /* room for LEN entries: CV_OK; NULL: always refused */
    uint16_t owner; uint8_t type;
#endif
} CvTable;

struct CvFiber;
#if CV_PARTS
/*
 * A part's method in C. A: its arguments, then its results, in the slots a
 * WebAssembly function would have them in. CV_OK: done. CV_YIELD: done, and
 * the program stops after it. CV_WAIT, CV_FUEL: not done, called again with
 * the same A when the program goes on; what it did already it keeps in A
 * (a buffer's address moved on, its length less), so that a stop in the
 * middle is all in the program's own slots. A trap: any code from 16 on.
 */
typedef int CvMethod(struct CvFiber* f, void* self, uint32_t* a);
/*
 * A port: where a kind of part is plugged in. A program's import is a
 * port's number and a method's; what answers is said here and nowhere else.
 */
typedef struct CvPort {
    CvMethod* const* native; void* self; /* in C; or */
    const uint32_t* refs;                /* functions of an instance (cv_ref) */
} CvPort;
#define CV_PORT ((uint32_t)1 << 30) /* a link: CV_PORT | port << 8 | method */
int cv_uses(const struct CvFiber* f, unsigned id); /* it has a frame in instance ID, which can then not go */
#endif
typedef struct CvInstance {
    const CvModule* m;
    CvMemory* mem;
    uint32_t* globals;                /* its own: m->gslots */
    CvTable** tables;                 /* m->ntables, the imported ones first */
    int (*host)(void* ctx, uint32_t import, uint32_t* slots); /* CV_OK, CV_YIELD, CV_TRAP_HOST */
    void* ctx;
#if CV_REFS
    uint32_t** far;                   /* the imported globals */
    uint8_t* dropped;                 /* a bit for each of m->nsegs */
#endif
#if CV_LINKS
    uint32_t* links;                  /* the imported functions: references, by a port, 0: host(); NULL: all of them */
    struct CvInstance** peers;        /* those it is linked with, by their id; NULL: alone */
#if CV_PARTS
    CvPort* ports;
#endif
    uint16_t id;                      /* < 2048 */
#endif
} CvInstance;

/* What an import is given, and an export is. */
typedef struct {
    uint8_t kind, type, mut;          /* 0 function, 1 table, 2 memory, 3 global; the global's type */
    uint32_t ref;                     /* function; CV_PORT and what follows: by a port; 0: the host's */
    const uint8_t* sig;               /* the host's function: its type as in a module, after the 0x60; NULL: any */
    CvTable* table; CvMemory* mem; uint32_t* global;
} CvExtern;

/* One coroutine: frames grow up from v, return addresses down from its end. */
typedef struct CvFiber {
    CvInstance* in;
    uint32_t* v; uint16_t cap, fp, rp;
    CvPlace pos;    /* next operation */
    CvPlace rest;   /* cost of what is left of its segment, not paid yet */
    uint32_t bank;  /* fuel granted and not used */
    uint8_t status;
    volatile uint8_t requested; /* scheduler flag; clear only outside executor */
} CvFiber;

int cv_install(CvModule* m, const uint8_t* bytes, CvPlace len, CvTape* tape, void* work, CvPlace worklen);
int cv_export(const CvModule* m, const char* name, CvPlace len); /* a function, or -1 */
uint8_t cv_table_type(const CvModule* m, CvPlace k, uint32_t* min, uint32_t* max); /* of its elements; max ~0: none said */
int cv_instance_init(CvInstance* in);                             /* globals, tables, data */
#if CV_REFS
/* Every import from FIND (0: there is one), checked: fills far, links, tables and mem; before cv_instance_init. */
typedef int CvFind(void* ctx, const uint8_t* module, CvPlace mlen, const uint8_t* name, CvPlace nlen, CvExtern* e);
int cv_link(CvInstance* in, CvFind* find, void* ctx);
int cv_extern(CvInstance* in, const char* name, CvPlace len, CvExtern* e); /* an export of any kind; -1: none */
#endif
CvPlace cv_entry(const CvModule* m, CvPlace func);
int cv_start(CvFiber* f, CvInstance* in, CvPlace entry, const uint32_t* args, uint32_t nslots);
int cv_run(CvFiber* f, uint32_t grant);
/*
 * Where a stop is, read from the tape: function FN, the instruction PC (from
 * the function's body) its segment begins with, and the operations of the
 * segment done since (0: the frames are exactly the WebAssembly machine's).
 */
typedef struct { uint32_t fn, pc, into, words; } CvWhere; /* WORDS: of the tape, from its SEG */
int cv_where(const CvFiber* f, CvWhere* w);
/*
 * A stopped coroutine as numbers, for another board or after a reset: places
 * in the .wasm, slots, fuel; no address, nothing of the tape's. The memory,
 * globals and tables are the host's to move. cv_save says how many words it
 * is (more than MAX: not written), 0 where it cannot (run on, and ask again).
 * cv_restore takes them where the same modules are instances of the same
 * ids: CV_OK, or what is wrong, with F not to be run.
 */
uint32_t cv_save(const CvFiber* f, uint32_t* to, uint32_t max);
int cv_restore(CvFiber* f, CvInstance* first, const uint32_t* from, uint32_t n);
int cv_loop(CvFiber* f, uint32_t grant, uint32_t* window); /* cv_run's: window has CV_LINE + 1 words */


/* What the loop leaves for others: rare, in cv_inst.c. */
typedef struct { uint8_t* at; uint32_t lo, len; } CvBlock;
int cv_access(CvMemory* m, uint32_t addr, uint32_t off, unsigned size, int write, uint32_t* v, CvBlock* b);
int cv_cold(CvFiber* f, unsigned op, uint32_t* a, uint32_t imm);
int cv_out(CvFiber* f, uint32_t import);
int cv_cross(CvFiber* f, uint32_t ref, uint32_t ret);
int cv_calli(CvFiber* f, uint32_t index, uint32_t type, uint32_t table);
enum { CV_BACK = 0xFFFFFF, CV_SPARE = CV_LINKS ? 3 : 1 }; /* the import that is a return to another instance; return words above any frame */

/* The tape, for both the translator and the loop. ERR NULL: a store that says CV_WAIT is asked until it has the line. */
CvLine* cv_line(CvTape* t, CvPlace ord, int write, int* err);
int cv_ends(uint8_t op); /* the operation ends a segment */
int cv_cost(CvTape* t, CvPlace ord, int* err);
uint32_t cv_word(CvTape* t, CvPlace ord, int* err);

/*
 * Operations. 0..95: C = alu(low 5 bits, fp[A], y), y by the form: fp[B], the
 * signed byte B, or the next word. A comparison with bit 7 set jumps instead:
 * the word after it is a JMP, run when it holds and skipped when not.
 */
enum {
    K_ADD, K_SUB, K_MUL, K_AND, K_OR, K_XOR, K_SHL, K_SHRS, K_SHRU, K_ROTL, K_ROTR, K_CLZ, K_CTZ, K_POPCNT, K_EXT8, K_EXT16,
    K_EQ, K_NE, K_LTS, K_GES, K_LTU, K_GEU, K_GTS, K_LES, K_GTU, K_LEU, /* k ^ 1: the opposite */
    K_Y, K_EXT32, K_DIVS, K_DIVU, K_REMS, K_REMU,
    F_IMM = 32, F_LIT = 64, F_BR = 128,
    OP_MASK8 = 116, OP_EXTU8, OP_EXTU16,
    OP_IF_ZERO = 122, OP_IF_NONZERO,
    OP_LOAD_WRITE = 96, /* original load kind in low five positions; move remains a slow entry */
    OP_SEG = 128, /* cost << 8 | the instruction it begins with, from its function's body << 14; 0 there: in the middle of a jump */
    OP_NOP, OP_JMP /* target << 8 */, OP_BRTAB /* A: index, B|C: count; its JMPs follow */,
    OP_CALL /* argbase << 8, entry */, OP_CALLI /* A: index, B|C: type + 1; argbase | table << 12 */,
    OP_ENTER /* A: params, B|C: slots to zero; frame | type + 1 << 16; then SEG */, OP_RET /* A: slots, B|C: from */, OP_HOST /* import << 8, or CV_BACK */,
    OP_TRAP, OP_EDGE, OP_GGET, OP_GSET /* A|B: slot of the globals */, OP_SEL /* C = cond ? A : B; cond */,
    OP_COLD /* A|C: base of what it takes and gives, B: the WebAssembly opcode; its immediates */, OP_FN /* C = fn(A, B); the WebAssembly opcode */,
    OP_LD = 160, OP_LD8S, OP_LD8U, OP_LD16S, OP_LD16U, OP_ST, OP_ST8, OP_ST16, /* C at [A] + B */
    OP_LDF = 168, /* the same, the offset in the next word */
    OP_PORT = 158 /* base << 8, import; then SEG */,
    OP_MOV2 = 186, OP_GGET2, OP_GSET2, OP_SEL2, OP_LIT2 /* C, then two words */, OP_MEMX /* as LDF, opcode in B */,
    OP_FAR = 192, /* A|B: far slot, C: near one; + 1: to the far one, + 2: two slots, + 4: an imported global */
    OP_ALU2 = 224 /* 64 bits: C = alu(low 5 bits, A, B) */
};
#endif
