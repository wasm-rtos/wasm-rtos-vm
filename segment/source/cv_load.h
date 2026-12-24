/* Between the files that read a module: its bytes, and what is said in them. */
#ifndef CV_LOAD_H
#define CV_LOAD_H
#include "cv.h"
#include <setjmp.h>
#include <string.h>

typedef CvPlace U;
enum { I32 = 0x7F, I64 = 0x7E, F32 = 0x7D, F64 = 0x7C, FUNCREF = 0x70, EXTERNREF = 0x6F, ANY = 0 };
enum { AT_HOME, AT_LOCAL, AT_CONST };
typedef struct CvVal { uint8_t type, where; uint16_t home; uint32_t v; } Val;
typedef struct {
    uint8_t op, dead;      /* block, loop, if, else, or 0: the function; what follows is never run */
    uint16_t height;       /* values below it */
    int32_t type;          /* a value type (< 0), or a type's index */
    U link;                /* a loop's SEG; else the last JMP that waits for its end */
    U other;               /* if: the JMP to else */
} Ctl;
typedef struct {
    U p, end;              /* the reader */
    const uint8_t* base;
    CvModule* m;
    CvInstance* in;        /* constant expressions have values; NULL: are checked */
    U sought; uint8_t found; /* a function's index, met in one of them or in a segment */
    /* the translator's */
    CvTape* t;
    Ctl* c;                /* the innermost; c + depth - 1: the function */
    Val* s; U n;           /* operands up, controls down in one area */
    U acc;                 /* instructions since the last operation */
    U seg, segcost, segat; /* the open segment's SEG, its cost so far and its place */
    U last, lastdst;       /* the last operation, its result in lastdst: may be changed; 0: none */
    U depth, nlocal_slots, nparam_slots, max, ftype, locals_at, room;
    U func, body, from;    /* the function at hand, its bytes and where it is on the tape */
    int32_t ndata;         /* segments of data, said ahead of the code; < 0: not said */
    uint8_t wide, near;    /* a frame of over 250 slots, and which of its near ones is next */
    U now;                 /* the instruction at hand */
    jmp_buf fail;
} Tr;

/* Out of the whole load: a module that is not right, or not supported. */
#if defined(__GNUC__)
__attribute__((noreturn))
#endif
void cv_fail(Tr* T, int e);
#define FAIL(E) cv_fail(T, (E))
#if CV_CHECK
#define NEED(X) do { if (!(X)) FAIL(CV_BAD_MODULE); } while (0)
#else
#define NEED(X) (void)(X) /* programs checked elsewhere */
#endif

void cv_reader(Tr* T, const CvModule* m, CvInstance* in);
uint8_t cv_u8(Tr* T);
uint32_t cv_leb32(Tr* T);
U cv_leb(Tr* T);
int32_t cv_sleb(Tr* T);
uint64_t cv_sleb64(Tr* T);
void cv_skip(Tr* T, U n);
uint8_t cv_valtype(Tr* T);
static inline unsigned width(uint8_t t) { return t == I64 || t == F64 ? 2 : 1; }

/* Type K at the reader: params next (count read). */
void cv_type_at(Tr* T, U k);
/* The types there, after their 0x60, in two modules or in one, are the same. */
int cv_same_type(const uint8_t* a, const uint8_t* b);
/* The first type that is the same as K: what the tape calls it. */
U cv_canon(Tr* T, U k);
U cv_func_type(Tr* T, U f);
void cv_limits(Tr* T, uint32_t* min, uint32_t* max, uint8_t* pagelog); /* PAGELOG: of a memory */
uint32_t cv_ref(const CvInstance* in, U func); /* a reference to it */
/* Past an import's names and kind: its kind; past what follows it. */
uint8_t cv_import(Tr* T);
void cv_import_skip(Tr* T, uint8_t kind);
/* Global K: its type, first slot (imported: its number among them), and whether it can be set (1) and is imported (2); the reader at its expression. */
uint8_t cv_global(Tr* T, U k, U* s, uint8_t* how);
/* A constant expression of TYPE (ANY: checked before), its value to V. */
void cv_expr(Tr* T, uint8_t type, uint32_t* v);

/* A segment's head; the reader at its N items or bytes. ITEM: the next one, its value with an instance. */
typedef struct { uint8_t mode, type, exprs; uint32_t where, at; U n; } CvSeg; /* mode 0: active, 1: kept, 3: only said */
void cv_elem(Tr* T, CvSeg* g);
uint32_t cv_item(Tr* T, const CvSeg* g);
void cv_data(Tr* T, CvSeg* g);
#endif
