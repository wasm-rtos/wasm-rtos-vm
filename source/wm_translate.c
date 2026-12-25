/*
 * Functions checked and put on the tape (wm_tape.h), all of a module's in one pass.
 *
 * The operand stack holds where each value is: in its own slot, in a local
 * read later, or a constant. What reads it takes it from there, so local.get
 * and constants make no operations; what sets a local takes the result of the
 * operation just made straight into it. All that is pending is put in its
 * slots where control meets, and where a segment ends.
 */
#include "wm_internal.h"
#include "wm_code.h"

#include <setjmp.h>

typedef wm_place_t U;
enum { I32 = WM_I32, I64 = WM_I64, F32 = WM_F32, F64 = WM_F64, FUNCREF = WM_FUNCREF, EXTERNREF = WM_EXTERNREF, ANY = 0 };
enum { AT_HOME, AT_LOCAL, AT_CONST };
typedef struct { uint8_t type, where; uint16_t home; uint32_t v; } Val;
typedef struct {
    uint8_t op, dead;      /* block, loop, if, else, or 0: the function; what follows is never run */
    uint16_t height;       /* values below it */
    int32_t type;          /* a value type (< 0), or a type's index */
    U link;                /* a loop's SEG; else the last JMP that waits for its end */
    U other;               /* if: the JMP to else */
} Ctl;
typedef struct {
    WmReader r;
    WmModule* m;
    WmStore* store;        /* charged with the tape */
    WmTape* t;
    const WmDeclared* said;
    Ctl* c;                /* the innermost; c + depth - 1: the function */
    Val* s; U n;           /* operands up, controls down in one area of ROOM bytes */
    U room;
    U acc;                 /* instructions since the last operation */
    U seg, segcost, segat; /* the open segment's SEG, its cost so far and its place */
    U last, lastdst;       /* the last operation, its result in lastdst: may be changed; 0: none */
    U depth, nlocal_slots, nparam_slots, max;
    const WmType* type;    /* the function's; its bytes, and its groups of locals */
    const uint8_t *body, *locals;
    U from;                /* where it is on the tape */
    uint8_t wide, near;    /* a frame of over 250 slots, and which of its near ones is next */
    U now;                 /* the instruction at hand, from the body */
    U looked;              /* the last segment told of */
    U func;                /* its number in the module */
    WmSink sink;           /* where the code goes */
    jmp_buf fail;
} Tr;

/* Out of the whole module; or out of a function, to make it again as wide, or with more room. */
enum { FAILED = 1, WIDER, DEEPER };
static WM_COLD void fail(Tr* T, uint32_t reason)
{
    if (!T->r.error) T->r.error = wm_fail_with_in(wm_engine_of_module(T->m), reason);
    longjmp(T->fail, FAILED);
}
#define FAIL(NAME) fail(T, WM_REASON_##NAME)
#if WM_HAS_VALIDATION
#define CHECK(X, NAME) do { if (!(X)) FAIL(NAME); } while (0)
#else
#define CHECK(X, NAME) (void)(X) /* programs checked elsewhere */
#endif
#define NEED(X) CHECK(X, TYPE_MISMATCH)

/* ---- the reader's, a failure of which ends it all ---- */
static uint8_t u8(Tr* T) { uint8_t b = wm_read_u8(&T->r); if (T->r.error) longjmp(T->fail, FAILED); return b; }
static uint32_t leb(Tr* T) { uint32_t v = wm_read_leb(&T->r, 32u, 0); if (T->r.error) longjmp(T->fail, FAILED); return v; }
/* An index or a count; past what there can be, one there is never. */
static U num(Tr* T) { uint32_t v = leb(T); return v < (U)-1 ? (U)v : (U)-1; }
static int32_t sleb(Tr* T, uint8_t bits) { uint32_t v = wm_read_leb(&T->r, bits, 1); if (T->r.error) longjmp(T->fail, FAILED); return (int32_t)v; }
static uint8_t valtype(Tr* T) { uint8_t t = wm_read_value_type(&T->r); if (T->r.error) longjmp(T->fail, FAILED); return t; }
static void zero(Tr* T) { if (u8(T)) CHECK(0, ZERO_BYTE_EXPECTED); }
static unsigned width(uint8_t t) { return wm_type_slots(t); }

/* Words of the tape: A, B, C; A and 16 bits; 24 bits; two halves. */
static uint32_t WH(uint8_t op, U a, U h) { return op | (uint32_t)(uint8_t)a << 8 | (uint32_t)h << 16; }
static uint32_t W(uint8_t op, U a, U b, U c) { return WH(op, a, (U)((uint8_t)b | (uint16_t)(c << 8))); }
static uint32_t WX(uint8_t op, U x) { return op | (uint32_t)x << 8; }
static uint32_t WD(U l, U h) { return (uint32_t)h << 16 | l; }

/* ---- the tape ---- */
static uint32_t* word(Tr* T, U at) { return T->t->words + at; }
static void cost(Tr* T, U at, unsigned c)
{
    uint8_t* b = T->t->costs + at / 2;
    *b = (uint8_t)(at & 1 ? (*b & 15) | c << 4 : (*b & 0xF0) | c);
}
static void put1(Tr* T, uint32_t w, unsigned c)
{
    if (T->t->n + 4ul * WM_LINE > WM_TAPE_MOST) FAIL(PROGRAM_TOO_BIG);
    if (T->t->n == T->t->cap && !wm_tape_room(T->t, T->store, T->m, (uint32_t)T->t->cap + T->t->cap / 2 + 4 * WM_LINE)) FAIL(OUT_OF_MEMORY);
    *word(T, T->t->n) = w;
    cost(T, T->t->n++, c);
}
/* N words from here on are in one line; what is left of this one is leapt over. */
static void pad(Tr* T, unsigned n)
{
    unsigned left = WM_LINE - T->t->n % WM_LINE;
    if (n > left) while (left--) put1(T, W(OP_NOP, left, 0, 0), 0);
}
/* An operation of N words; costs what was read since the last. */
static U emit(Tr* T, unsigned n, uint32_t w, uint32_t w1, uint32_t w2)
{
    U at;
    if (T->c->dead) { T->acc = 0; T->last = 0; return 0; }
    while (T->acc > 14) { put1(T, OP_NOP, 14); T->acc -= 14; T->segcost += 14; }
    /* In one line, and with a branch the SEG it falls into. */
    pad(T, n + ((n > 2 ? w2 : w1) == OP_JMP));
    at = T->t->n;
    put1(T, w, T->acc);
    if (n > 1) put1(T, w1, 15);
    if (n > 2) put1(T, w2, 15);
    T->segcost += T->acc;
    T->acc = 0;
    T->last = 0;
    return at;
}
static U op1(Tr* T, uint8_t op, uint8_t a, uint8_t b, uint8_t c) { return emit(T, 1, W(op, a, b, c), 0, 0); }
static U op2(Tr* T, uint8_t op, uint8_t a, uint8_t b, uint8_t c, uint32_t next) { return emit(T, 2, W(op, a, b, c), next, 0); }
/* Tells who looks where function references are as the segment begins, HELD values more than the stack has. */
static void look(Tr* T, U held)
{
    WmReader r = T->r;
    U slot = T->nparam_slots + (T->wide ? WM_NEAR : 0), i;
    if (!T->said->look || !T->seg || !T->segat || T->looked == T->seg) return;
    T->looked = T->seg;
    T->said->look(T->said->context, T->m, T->func, T->segat, WM_NONE);
#define SAW(TYPE, SLOT) do { if ((TYPE) == WM_FUNCREF) T->said->look(T->said->context, T->m, T->func, T->segat, (uint32_t)(SLOT)); } while (0)
    for (i = 0; i < T->n + held; ++i) if (T->s[i].where == AT_HOME) SAW(T->s[i].type, T->s[i].home);
    { U s = 0; for (i = 0; i < T->type->param_count; ++i) { uint8_t t = WM_RD8(T->type->params + i); SAW(t, s); s += width(t); } }
    r.p = T->locals;
    for (U n = wm_read_leb(&r, 32u, 0); n; --n) {
        U c = wm_read_leb(&r, 32u, 0); uint8_t t = wm_read_u8(&r);
        for (; c; --c, slot += width(t)) SAW(t, slot);
    }
#undef SAW
}
/* AT: the instruction it begins with, from the function's body; 0: the middle of a jump, no place of the program's. */
static void seg_open_at(Tr* T, U at) { T->seg = T->t->n; T->segat = at; put1(T, OP_SEG, 0); T->segcost = 0; T->acc = 0; T->last = 0; }
static void seg_open(Tr* T) { seg_open_at(T, (U)(T->r.p - T->body)); }
static void seg_close(Tr* T)
{
    if (T->seg) {
        if (T->segcost > WM_SEG_COST || (uint32_t)T->segat >> (32 - WM_SEG_AT)) FAIL(FUNCTION_TOO_LARGE);
        *word(T, T->seg) = OP_SEG | (uint32_t)T->segcost << 8 | (uint32_t)T->segat << WM_SEG_AT;
    }
    T->seg = 0;
}
/* Control goes on into a new segment: its SEG ends the one before. Returns it. */
static U seg_next(Tr* T)
{
    U at;
    if (T->seg && !T->acc && T->t->n == T->seg + 1) return T->seg; /* it is empty: one segment for one place */
    if (T->seg) {
        while (T->acc > 14) { put1(T, OP_NOP, 14); T->acc -= 14; T->segcost += 14; }
        /* First in a line it could be come to and waited for both ways, by a jump and from above: only a jump's costs nothing. */
        if (T->acc && T->t->n % WM_LINE == 0) { put1(T, OP_NOP, T->acc); T->segcost += T->acc; T->acc = 0; }
        T->segcost += T->acc;
        seg_close(T);
        at = T->t->n;
        { unsigned c = T->acc; seg_open(T); cost(T, at, c); }
        return at;
    }
    at = T->t->n;
    seg_open(T);
    return at;
}
/* The JMPs chained from LINK now go to AT. */
/* A zero test addresses a low slot in four bits. Its other twenty bits
   are the entire allowed tape address, even for an unresolved forward edge. */
static U point_link(uint32_t *p, U target)
{
    uint32_t w = *p;
    if ((uint8_t)w == OP_IF_ZERO || (uint8_t)w == OP_IF_NONZERO) {
        *p = (w & 4095u) | (uint32_t)target << 12;
        return (U)(w >> 12);
    }
    *p = WX(OP_JMP, target);
    return (U)(w >> 8);
}
static U guard(Tr* T, uint32_t j, uint32_t v)
{
    uint8_t op = (uint8_t)j;
    if ((j >> 8) < 16 && (op == (F_BR | F_IMM | K_EQ) || op == (F_BR | F_IMM | K_NE)) && T->acc <= 14) {
        pad(T, 2);
        return emit(T, 1, (j & 0xF00) | ((op & 1) ? OP_IF_NONZERO : OP_IF_ZERO), 0, 0);
    }
    return op & F_LIT ? emit(T, 3, j, v, OP_JMP) + 2 : emit(T, 2, j, OP_JMP, 0) + 1;
}
static void bind(Tr* T, U link, U at)
{
    while (link) link = point_link(word(T, link), at);
}
/* ---- operands ---- */
/*
 * A frame of over 250 slots has six near ones after its parameters: a value
 * in a far slot comes by one of them, a result for one goes by another. The
 * first operation has the cost of all, so nothing stops between them.
 */
static U near(Tr* T) { U d = T->nparam_slots + T->near; T->near = (uint8_t)((T->near + 2) % WM_NEAR); return d; }
static void far(Tr* T, uint8_t how, U far_slot, U near_slot) { emit(T, 1, W((uint8_t)(OP_FAR + how), far_slot, far_slot >> 8, near_slot), 0, 0); }
static U from_far(Tr* T, U s, uint8_t type) { U d; if (s < 256) return s; far(T, width(type) == 2 ? 2 : 0, s, d = near(T)); return d; }
static U top_slot(Tr* T) { return T->n ? T->s[T->n - 1].home + width(T->s[T->n - 1].type) : T->nlocal_slots; }
static Val* push(Tr* T, uint8_t type, uint8_t where, uint32_t v)
{
    Val* x; U home = top_slot(T);
    if ((uint8_t*)(T->s + T->n + 1) > (uint8_t*)T->c) longjmp(T->fail, DEEPER);
    if (type == WM_FUNCREF || type == WM_EXTERNREF) T->m->stack_refs = 1;
    x = T->s + T->n++;
    *x = (Val){type, where, (uint16_t)home, v};
    home += width(type);
    if (home > T->max) T->max = home;
    if (home > 255 && !T->wide) longjmp(T->fail, WIDER); /* slots are named by a byte */
    if (home > 4000) FAIL(FUNCTION_TOO_LARGE); /* 12 bits in a return address */
    return x;
}
enum { POLY = 2 }; /* with dead (no code is made): after a jump, so the stack has any types asked for */
static Val pop(Tr* T, uint8_t type)
{
    Val x;
    if (T->n == T->c->height) { NEED(T->c->dead & POLY); return (Val){type, AT_HOME, (uint16_t)top_slot(T), 0}; }
    x = T->s[--T->n];
    NEED(!type || !x.type || x.type == type);
    if (!x.type) x.type = type;
    return x;
}
/* X's value into slot D. */
static void move(Tr* T, const Val* x, U d)
{
    int two = width(x->type) == 2;
    U to = d < 256 ? d : near(T);
    if (x->where == AT_CONST) {
        int32_t v = (int32_t)x->v;
        if (WM_HAS_I64 && two) emit(T, 3, W(OP_LIT2, 0, 0, to), x->v, (uint32_t)(v >> 31));
        else if (v >= -128 && v < 128) op1(T, K_Y | F_IMM, 0, (uint8_t)v, to);
        else op2(T, K_Y | F_LIT, 0, 0, to, x->v);
    } else {
        U s = x->where == AT_LOCAL ? x->v : x->home;
        if (s >= 256) far(T, two ? 2 : 0, s, to);
        else if (d >= 256) to = s;
        else if (WM_HAS_I64 && two) op1(T, OP_MOV2, s, 0, to);
        else op1(T, K_Y, 0, s, to);
    }
    if (d >= 256) far(T, two ? 3 : 1, d, to);
}
static void home(Tr* T, Val* x) { if (x->where != AT_HOME) { move(T, x, x->home); x->where = AT_HOME; } }
static void flush(Tr* T) { if (!T->c->dead) for (U i = 0; i < T->n; ++i) home(T, T->s + i); else for (U i = 0; i < T->n; ++i) T->s[i].where = AT_HOME; }
/* The slot X can be read from. */
static U slot(Tr* T, Val* x)
{
    if (x->where == AT_CONST && x->home >= 255) { U d = near(T); move(T, x, d); return d; } /* one near slot each: there are three */
    if (x->where != AT_LOCAL) home(T, x);
    return from_far(T, x->where == AT_LOCAL ? x->v : x->home, x->type);
}
/* Where an operation's result goes, and then the result: a new value in its slot. */
static U dst(Tr* T) { U d = top_slot(T); return d < 255 ? d : (T->near = 0, near(T)); }
static void result(Tr* T, uint8_t type, U at)
{
    U d = T->lastdst = push(T, type, AT_HOME, 0)->home, by = T->nparam_slots;
    T->last = at;
    if (d >= 255) far(T, width(type) == 2 ? 3 : 1, d, by);
}

/* ---- types of blocks ---- */
typedef struct { U np, nr; const uint8_t *params, *results; } Sig; /* where their types are; results of a one-type block: NULL */
static Sig sig_of(Tr* T, int32_t type)
{
    Sig g = {0, 0, NULL, NULL};
    const WmType* t;
    if (type < 0) { g.nr = type != -64; return g; }
    if ((U)type >= T->m->type_count) FAIL(UNKNOWN_TYPE);
    t = T->m->types + type;
    g.np = t->param_count, g.nr = t->result_count, g.params = t->params, g.results = t->results;
    return g;
}
static uint8_t sig_res(const Sig* g, int32_t type, U i) { return g->results ? WM_RD8(g->results + i) : (uint8_t)(type & 0x7F); }
/* What a jump to C brings: how many values, and the type of one. */
static U brings(const Ctl* c, const Sig* g) { return c->op == 0x03 ? g->np : g->nr; }
static uint8_t brought(const Ctl* c, const Sig* g, U i) { return c->op == 0x03 ? WM_RD8(g->params + i) : sig_res(g, c->type, i); }
static void open(Tr* T, uint8_t op, int32_t type)
{
    Sig g = sig_of(T, type);
    Ctl* c = T->c - 1;
    if ((uint8_t*)(T->s + T->n) > (uint8_t*)c) longjmp(T->fail, DEEPER);
    for (U i = g.np; i--;) { Val x = pop(T, WM_RD8(g.params + i)); (void)x; }
    { uint8_t dead = T->c->dead;
      U h = T->n;
      T->c = c; ++T->depth;
      *c = (Ctl){op, dead & 1, (uint16_t)h, type, 0, 0}; }
    for (U i = 0; i < g.np; ++i) push(T, WM_RD8(g.params + i), AT_HOME, 0);
}
/* What a jump to C brings: its values, checked against the stack's top; put in their slots above C's height. */
static U carried(Tr* T, Ctl* c, int moves)
{
    Sig g = sig_of(T, c->type);
    U n = brings(c, &g), d, i;
    d = c->height ? T->s[c->height - 1].home + width(T->s[c->height - 1].type) : T->nlocal_slots;
    if (T->c->dead) {
        /* Types only. */
        NEED(T->c->dead & POLY || T->n - T->c->height >= n);
        for (i = 0; i < n && i < T->n - T->c->height; ++i) {
            uint8_t t = T->s[T->n - 1 - i].type;
            NEED(!t || t == brought(c, &g, n - 1 - i));
        }
        return 0;
    }
    NEED(T->n - T->c->height >= n);
    { U need = 0;
      /* The moves may write over what they move: in one line with the jump, so that nothing waits between them. */
      if (moves) pad(T, 2 * n + 1 < WM_LINE ? 2 * n + 1 : WM_LINE);
      for (i = 0; i < n; ++i) {
          Val* x = T->s + T->n - n + i;
          uint8_t t = brought(c, &g, i);
          NEED(x->type == t);
          if (x->where != AT_HOME || x->home != d) { need = 1; if (moves) move(T, x, d); }
          d += width(t);
      }
      return need; }
}
/* RET with the function's results. */
static void ret(Tr* T)
{
    Ctl* f = T->c + T->depth - 1;
    Sig g = sig_of(T, f->type);
    U i, w = 0, from = 0;
    if (T->c->dead) { carried(T, f, 0); return; }
    NEED(T->n - T->c->height >= g.nr);
    for (i = 0; i < g.nr; ++i) { NEED(T->s[T->n - g.nr + i].type == sig_res(&g, f->type, i)); w += width(T->s[T->n - g.nr + i].type); }
    if (g.nr == 1) from = slot(T, &T->s[T->n - 1]);
    else if (g.nr) { Val* x = T->s + T->n - g.nr; for (i = 0; i < g.nr; ++i) home(T, x + i); from = x->home; }
    emit(T, 1, WH(OP_RET, w, from), 0, 0);
}
/* A jump to C, from here: to be patched, or known (a loop). */
static void jump(Tr* T, Ctl* c)
{
    U at;
    if (T->c->dead) return;
    if (c == T->c + T->depth - 1) { ++T->acc; ret(T); return; } /* by way of the function's `end` */
    at = emit(T, 1, WX(OP_JMP, c->link), 0, 0);
    if (c->op != 0x03) c->link = at;
}
static void dead(Tr* T)
{
    if (!T->c->dead) seg_close(T);
    T->c->dead = 1 | POLY; T->n = T->c->height; T->acc = 0; T->last = 0;
}
/* A segment opens after this test: what is under the condition goes to its slots first. */
static void settle(Tr* T)
{
    U i, pend = 0;
    Val* x = T->n > T->c->height ? T->s + T->n - 1 : NULL;
    if (T->c->dead) return;
    for (i = 0; i + 1 < T->n; ++i) pend |= T->s[i].where != AT_HOME;
    if (!pend) return;
    if (T->last && x && x->where == AT_HOME && x->home == T->lastdst) home(T, x);
    for (i = 0; i + 1 < T->n; ++i) home(T, T->s + i);
}
static Ctl* label(Tr* T) { U k = num(T); if (k >= T->depth) FAIL(UNKNOWN_LABEL); return T->c + k; }

/* A jump when the condition holds (or not), and its JMP in the same line: the JMP's place. */
static U test(Tr* T, int holds)
{
    Val x = pop(T, I32);
    if (T->c->dead) return 0;
    /*
     * A jump that carries values may stop before they are moved, and is then seen from before the comparison: so one
     * that needed values moved to it stays an operation of its own, as what they were moved over is gone.
     */
    if (T->last && x.where == AT_HOME && T->lastdst == x.home
    ) {
        uint32_t* w = word(T, T->last), op = *w & 255;
        if (op < 96 && (op & 31) >= K_EQ && (op & 31) <= K_LEU) {
            /* The comparison just made becomes the jump, its cost and this one's together. */
            U at = T->last, c = (U)wm_tape_cost(T->t, at) + T->acc, v = 0;
            uint32_t j = (*w & 0x00FFFFFFu) | F_BR;
            if (!holds) j ^= 1;
            if (op & F_LIT) v = *word(T, at + 1);
            T->segcost -= c - T->acc;
            T->t->n = at;
            T->acc = c;
            return guard(T, j, v);
        }
    }
    { U s = slot(T, &x); return guard(T, W((holds ? K_NE : K_EQ) | F_IMM | F_BR, s, 0, 0), 0); }
}

/* ---- numbers ---- */
static uint8_t swapped(uint8_t k) { return k == K_LTS ? K_GTS : k == K_GTS ? K_LTS : k == K_LTU ? K_GTU : k == K_GTU ? K_LTU : k == K_LES ? K_GES : k == K_GES ? K_LES : k == K_LEU ? K_GEU : k == K_GEU ? K_LEU : k; }
static void bin(Tr* T, uint8_t k)
{
    Val b = pop(T, I32), a = pop(T, I32);
    U to, sa, sb = 0, at;
    if (T->c->dead) { push(T, I32, AT_HOME, 0); return; }
    if (a.where == AT_CONST && b.where != AT_CONST && (k == K_ADD || k == K_MUL || k == K_AND || k == K_OR || k == K_XOR || (k >= K_EQ && k <= K_LEU))) {
        Val x = a; a = b; b = x; k = swapped(k);
    }
    if (a.where == AT_CONST) a.home = (uint16_t)top_slot(T);
    sa = slot(T, &a);
    if (b.where != AT_CONST) sb = slot(T, &b);
    to = dst(T);
    if (b.where == AT_CONST) {
        int32_t v = (int32_t)b.v;
        if (v >= -128 && v < 128) at = op1(T, k | F_IMM, sa, (uint8_t)v, to);
        else if (k == K_AND && (b.v <= 255 || b.v == 65535))
            at = op1(T, b.v == 65535 ? OP_EXTU16 : b.v == 255 ? OP_EXTU8 : OP_MASK8, sa, (uint8_t)b.v, to);
        else at = op2(T, k | F_LIT, sa, 0, to, b.v);
    } else at = op1(T, k, sa, sb, to);
    result(T, I32, at);
}
static void una(Tr* T, uint8_t k) { Val a = pop(T, I32); U s = slot(T, &a), at = op1(T, k, s, 0, dst(T)); result(T, I32, at); }
static void eqz(Tr* T)
{
    if (T->last && T->n > T->c->height && T->s[T->n - 1].type == I32 && T->s[T->n - 1].where == AT_HOME && T->s[T->n - 1].home == T->lastdst) {
        uint32_t* w = word(T, T->last); uint8_t k = *w & 31;
        if ((*w & 255) < 96 && k >= K_EQ && k <= K_LEU) { /* of a comparison: the opposite one */
            U c = (U)wm_tape_cost(T->t, T->last) + T->acc;
            if (c < 15) {
                *w ^= 1; cost(T, T->last, c); T->segcost += T->acc; T->acc = 0;
                return;
            }
        }
    }
    push(T, I32, AT_CONST, 0);
    bin(T, K_EQ);
}
#if WM_HAS_I64
static void bin2(Tr* T, uint8_t k)
{
    Val b = pop(T, I64), a = pop(T, I64);
    U sa = slot(T, &a), sb = slot(T, &b), at = op1(T, OP_ALU2 | k, sa, sb, dst(T));
    result(T, k >= K_EQ && k <= K_LEU ? I32 : I64, at);
}
static void una2(Tr* T, uint8_t k) { Val a = pop(T, I64); U s = slot(T, &a), at = op1(T, OP_ALU2 | k, s, s, dst(T)); result(T, I64, at); }
#endif
#if WM_TWO_SLOTS
static void fn(Tr* T, U op, uint8_t in, unsigned n, uint8_t out)
{
    U sa, sb = 0, at;
    Val b = {0}, a;
    if (n == 2) b = pop(T, in);
    a = pop(T, in);
    sa = slot(T, &a);
    if (n == 2) sb = slot(T, &b);
    at = op2(T, OP_FN, sa, sb, dst(T), op);
    result(T, out, at);
}
#endif
static void numeric(Tr* T, uint8_t op)
{
    static const uint8_t cmp[10] WM_ROM = {K_EQ, K_NE, K_LTS, K_LTU, K_GTS, K_GTU, K_LES, K_LEU, K_GES, K_GEU};
    static const uint8_t ari[18] WM_ROM = {K_CLZ, K_CTZ, K_POPCNT, K_ADD, K_SUB, K_MUL, K_DIVS, K_DIVU, K_REMS, K_REMU, K_AND, K_OR, K_XOR, K_SHL, K_SHRS, K_SHRU, K_ROTL, K_ROTR};
    if (op == 0x45) eqz(T);
    else if (op >= 0x46 && op <= 0x4F) bin(T, WM_ROM8(cmp + (op - 0x46)));
    else if (op >= 0x67 && op <= 0x69) una(T, WM_ROM8(ari + (op - 0x67)));
    else if (op >= 0x6A && op <= 0x78) bin(T, WM_ROM8(ari + (op - 0x67)));
    else if (op == 0xC0) una(T, K_EXT8);
    else if (op == 0xC1) una(T, K_EXT16);
#if WM_HAS_I64
    else if (op == 0x50) { push(T, I64, AT_CONST, 0); bin2(T, K_EQ); }
    else if (op >= 0x51 && op <= 0x5A) bin2(T, WM_ROM8(cmp + (op - 0x51)));
    else if (op >= 0x79 && op <= 0x7B) una2(T, WM_ROM8(ari + (op - 0x79)));
    else if (op >= 0x7C && op <= 0x8A) bin2(T, WM_ROM8(ari + (op - 0x79)));
    else if (op >= 0xC2 && op <= 0xC4) una2(T, op == 0xC2 ? K_EXT8 : op == 0xC3 ? K_EXT16 : K_EXT32);
    else if (op == 0xA7) fn(T, op, I64, 1, I32);
    else if (op == 0xAC || op == 0xAD) fn(T, op, I32, 1, I64);
#if WM_HAS_FLOAT
    else if (op >= 0x5B && op <= 0x60) fn(T, op, F32, 2, I32);
    else if (op >= 0x61 && op <= 0x66) fn(T, op, F64, 2, I32);
    else if (op >= 0x8B && op <= 0x98) fn(T, op, F32, op >= 0x92 ? 2 : 1, F32);
    else if (op >= 0x99 && op <= 0xA6) fn(T, op, F64, op >= 0xA0 ? 2 : 1, F64);
    else if (op == 0xA8 || op == 0xA9) fn(T, op, F32, 1, I32);
    else if (op == 0xAA || op == 0xAB) fn(T, op, F64, 1, I32);
    else if (op == 0xAE || op == 0xAF) fn(T, op, F32, 1, I64);
    else if (op == 0xB0 || op == 0xB1) fn(T, op, F64, 1, I64);
    else if (op == 0xB2 || op == 0xB3) fn(T, op, I32, 1, F32);
    else if (op == 0xB4 || op == 0xB5) fn(T, op, I64, 1, F32);
    else if (op == 0xB6) fn(T, op, F64, 1, F32);
    else if (op == 0xB7 || op == 0xB8) fn(T, op, I32, 1, F64);
    else if (op == 0xB9 || op == 0xBA) fn(T, op, I64, 1, F64);
    else if (op == 0xBB) fn(T, op, F32, 1, F64);
    else if (op >= 0xBC && op <= 0xBF) {
        /* The bits as they are: only the type changes. */
        static const uint8_t in[4] WM_ROM = {F32, F64, I32, I64}, out[4] = {I32, I64, F32, F64};
        Val a = pop(T, WM_ROM8(in + (op - 0xBC)));
        if (a.where != AT_LOCAL) home(T, &a);
        if (a.where == AT_LOCAL) push(T, WM_ROM8(out + (op - 0xBC)), AT_LOCAL, a.v); else push(T, WM_ROM8(out + (op - 0xBC)), AT_HOME, 0);
    }
#endif
#endif
    else FAIL(ILLEGAL_OPCODE);
}

/* ---- memory ---- */
static void memory(Tr* T) { if (!T->m->memory_count) FAIL(UNKNOWN_MEMORY); }
static void memarg(Tr* T, unsigned size_log, uint32_t* off) { memory(T); CHECK(num(T) <= size_log, ALIGNMENT_LARGER_THAN_NATURAL); *off = leb(T); }
static void mem_op(Tr* T, uint8_t op)
{
    static const uint8_t log2of[23] WM_ROM = {2, 3, 2, 3, 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 2, 3, 2, 3, 0, 1, 0, 1, 2};
    int store = op >= 0x36;
    uint8_t type = op == 0x2A || op == 0x38 ? F32 : op == 0x2B || op == 0x39 ? F64
                 : op == 0x29 || (op >= 0x30 && op <= 0x35) || op == 0x37 || op >= 0x3C ? I64 : I32;
    uint32_t off;
    U sa, sv = 0, at, k;
    Val v = {0}, a;
    memarg(T, WM_ROM8(log2of + (op - 0x28)), &off);
    if (store) v = pop(T, type);
    a = pop(T, I32);
    sa = slot(T, &a);
    if (store) sv = slot(T, &v);
    if (T->c->dead) { if (!store) push(T, type, AT_HOME, 0); return; }
    if (!store) sv = dst(T);
#if WM_HAS_I64
    if (type == I64 || type == F64) {
        at = op2(T, OP_MEMX, sa, op, sv, off);
    } else
#else
    if (type != I32) FAIL(ILLEGAL_OPCODE);
#endif
    {
        k = store ? (op == 0x3A ? 6 : op == 0x3B ? 7 : 5) : op >= 0x2C ? op - 0x2Cu + 1 : 0;
        at = off < 256 ? op1(T, OP_LD + k, sa, (uint8_t)off, sv) : op2(T, OP_LDF + k, sa, 0, sv, off);
    }
    if (!store) result(T, type, at);
}

/* ---- locals and globals ---- */
/* Local K: its first slot and type. */
static U local(Tr* T, U k, uint8_t* type)
{
    const uint8_t* p = T->locals;
    U s = 0;
    for (U i = 0; i < T->type->param_count; ++i) { *type = WM_RD8(T->type->params + i); if (i == k) return s; s += width(*type); }
    k -= T->type->param_count;
    s = T->nparam_slots + (T->wide ? WM_NEAR : 0);
    for (U n = wm_leb_u32(&p); n; --n) {
        U c = wm_leb_u32(&p);
        *type = WM_RD8(p++);
        if (k < c) return s + k * width(*type);
        k -= c; s += c * width(*type);
    }
    FAIL(UNKNOWN_LOCAL);
    return 0;
}
/* A fault is an observable instruction boundary even if the following local.set is not.
   Only non-faulting operations can retire that write as part of themselves. */
static int delays_fault(uint8_t op)
{
    if (op < 96 || op >= OP_ALU2) return (op & 31) >= K_DIVS;
    return (op >= OP_LD && op < OP_LDF + 8) || op == OP_MEMX || op == OP_FN;
}
static void set_local(Tr* T, U s, uint8_t type, int tee)
{
    Val x = pop(T, type);
    U i;
    if (T->c->dead) { if (tee) push(T, type, AT_HOME, 0); return; }
    for (i = 0; i < T->n; ++i) if (T->s[i].where == AT_LOCAL && T->s[i].v == s) home(T, T->s + i); /* they read it as it was */
    if (x.where == AT_LOCAL && x.v == s) { if (tee) push(T, type, AT_LOCAL, s); return; }
    if (T->last && x.where == AT_HOME && T->lastdst == x.home && (s < 256)) {
        U c = (U)wm_tape_cost(T->t, T->last) + T->acc;
        if (c < 15 && !delays_fault((uint8_t)*word(T, T->last))) {
            uint32_t* w = word(T, T->last);
            *w = (*w & 0x00FFFFFFu) | W(0, 0, 0, s);
            cost(T, T->last, c); T->segcost += T->acc; T->acc = 0; T->last = 0;
            if (tee) push(T, type, AT_LOCAL, s);
            return;
        }
    }
    {
        U last = T->last, end = T->t->n;
        move(T, &x, s);
        if (last && last + 1 == end && T->t->n == end + 1 && end % WM_LINE && x.where == AT_HOME && x.home < 256 && s < 256) {
            uint32_t first = *word(T,last), second = *word(T,end);
            unsigned load = (uint8_t)first;
            if (load >= OP_LD && load <= OP_LD16U && first >> 24 == x.home && second == W(K_Y,0,x.home,s))
                *word(T,last) = (first & 0x00FFFF00u) | (uint32_t)s << 24 | (OP_LOAD_WRITE + load - OP_LD);
        }
    }
    if (tee) push(T, type, AT_LOCAL, s);
}
/* The instruction at hand begins a segment, all its operands in their slots: its place is one to stop at until it is done. */
static void begins(Tr* T, U held) { seg_next(T); T->segat = T->now; look(T, held); T->acc = 1; pad(T, 3); }
static void call(Tr* T, U type, U f, int indirect)
{
    Val idx = {0};
    Sig g;
    U i, base, si = 0;
    if (indirect) { idx = pop(T, I32); }
    g = sig_of(T, (int32_t)type);
    for (i = g.np; i--;) pop(T, WM_RD8(g.params + i));
    if (!T->c->dead) {
        base = top_slot(T);
        if (indirect || f < T->m->func_imports) --T->acc;
        for (i = 0; i < T->n + g.np; ++i) home(T, T->s + i);
        if (indirect) { home(T, &idx); begins(T, g.np + 1u); si = slot(T, &idx); }
        if (!indirect && f < T->m->func_imports) {
            begins(T, g.np); /* what answers may stop half way, the rest in its arguments' slots */
            emit(T, 2, WX(OP_PORT, base), f, 0);
        } else if (indirect) { if ((uint32_t)f > 0xFFFFF || (uint32_t)type > 0xFFFF) FAIL(OPERAND_TOO_LARGE); emit(T, 2, WH(OP_CALLI, si, T->m->types[type].canon), (uint32_t)f << 12 | base, 0); }
        else {
            emit(T, 2, WX(OP_CALL, base), f - T->m->func_imports, 0);
        }
        seg_close(T);
        seg_open(T);
    }
    for (i = 0; i < g.nr; ++i) push(T, sig_res(&g, (int32_t)type, i), AT_HOME, 0);
}

/* ---- what is rare: one operation, its N operands and its result in slots that follow ---- */
static void cold(Tr* T, uint8_t op, uint32_t imm, unsigned n, uint8_t a, uint8_t b, uint8_t c, uint8_t out)
{
    uint8_t types[3]; Val z[3]; U base, i;
    types[0] = a, types[1] = b, types[2] = c;
    for (i = n; i--;) z[i] = pop(T, types[i]);
    base = top_slot(T);
    if (n == 3 && op >= 8 && op <= 11) --T->acc;
    { U at = base; for (i = 0; i < n; ++i) { z[i].home = (uint16_t)at; at += width(z[i].type); if (z[i].where != AT_HOME) home(T, z + i); } }
    if (n == 3 && op >= 8 && op <= 11 && !T->c->dead) { for (i = 0; i < T->n; ++i) home(T, T->s + i); begins(T, 0); } /* it stops half way, what is left in its operands' slots */
    emit(T, 2, W(OP_COLD, base, op, base >> 8), imm, 0);
    if (n == 3 && op >= 8 && op <= 11 && !T->c->dead) seg_next(T); /* nothing else in its segment */
    if (out) push(T, out, AT_HOME, 0);
}
static uint8_t table(Tr* T, U k) { if (k >= T->m->table_count) FAIL(UNKNOWN_TABLE); return T->m->tables[k].type; }

/* ---- a function ---- */
static void body(Tr* T, U f)
{
    U enter, params, i, n, ftype = T->m->func_types[f];
    T->type = T->m->types + ftype;
    T->locals = T->r.p;
    params = T->type->param_slots;
    if (params > 256 - WM_NEAR) FAIL(FRAME_TOO_LARGE);
    T->nparam_slots = params;
    T->nlocal_slots = params + (T->wide ? WM_NEAR : 0);
    { uint32_t all = 0;
      for (n = num(T); n; --n) {
          uint32_t c = leb(T); uint8_t t = valtype(T);
          if (t == WM_FUNCREF || t == WM_EXTERNREF) T->m->stack_refs = 1;
          if ((all += c) < c) FAIL(TOO_MANY_LOCALS);
          T->nlocal_slots += (c > 4000 ? 4000 : c) * width(t);
          if (T->nlocal_slots > 4000) FAIL(TOO_MANY_LOCALS); /* 12 bits in a return address */
      } }
    if (T->nlocal_slots > 250 && !T->wide) longjmp(T->fail, WIDER);
    T->func = f; T->n = 0; T->depth = 1; T->max = T->nlocal_slots; T->acc = 0; T->last = 0; T->near = 0; T->looked = 0;
    T->c = (Ctl*)(void*)((uint8_t*)T->s + T->room) - 1;
    *T->c = (Ctl){0, 0, 0, (int32_t)ftype, 0, 0};
    enter = T->t->n;
    put1(T, WH(OP_ENTER, params, T->nlocal_slots - params), 0);
    put1(T, 0, 15);
    seg_open(T);
    while (T->depth) {
        /* Materialize every live stack value at a packet boundary. Use the same
           translator and tape whether the packet limit is small or large. */
        if (T->seg &&
            !T->c->dead && T->acc + T->segcost >= WM_SEGMENT) {
            flush(T); seg_next(T);
        }
        if (T->seg && T->t->n == T->seg + 1 && !T->c->dead) look(T, 0);
        T->now = (U)(T->r.p - T->body);
        if (T->said->cut && T->now == T->said->cut && T->seg && !T->c->dead) { flush(T); seg_next(T); T->last = 0; if (T->said->look) look(T, 0); }
        uint8_t op = u8(T);
        ++T->acc;
        if (T->c->dead) T->acc = 0;
        if (op >= 0x45 && op <= 0xC4) { numeric(T, op); continue; }
        if (op >= 0x28 && op <= 0x3E) { mem_op(T, op); continue; }
        switch (op) {
        case 0x00: emit(T, 1, OP_TRAP, 0, 0); dead(T); break;
        case 0x01: T->last = 0; break;
        case 0x02: case 0x03: case 0x04: {
            int32_t type = sleb(T, 33);
            if (type < 0) {
                if (type != -64) { --T->r.p; valtype(T); }
            }
            if (op == 0x04) {
                Val* x = T->n > T->c->height ? T->s + T->n - 1 : NULL; /* the condition last: what is under it goes home first */
                if (!T->c->dead) {
                    if (T->last && x && x->where == AT_HOME && x->home == T->lastdst) {
                        U pend = 0;
                        for (i = 0; i + 1 < T->n; ++i) pend |= T->s[i].where != AT_HOME;
                        if (pend) for (i = 0; i < T->n; ++i) home(T, T->s + i);
                    } else for (i = 0; i + 1 < T->n; ++i) home(T, T->s + i);
                }
                { U at = test(T, 0);
                  if (!T->c->dead) { seg_close(T); seg_open(T); }
                  open(T, op, type);
                  T->c->other = at; }
            } else {
                flush(T);
                open(T, op, type);
                if (op == 0x03 && !T->c->dead) T->c->link = seg_next(T);
            }
            break;
        }
        case 0x05: {
            Ctl* c = T->c; Sig s;
            CHECK(c->op == 0x04, ELSE_WITHOUT_IF);
            carried(T, c, 1);
            { Sig r = sig_of(T, c->type); if (!c->dead) { NEED(T->n - c->height == r.nr); } else { for (i = r.nr; i--;) pop(T, sig_res(&r, c->type, i)); NEED(T->n == c->height); } }
            if (!c->dead) { jump(T, c); seg_close(T); }
            T->n = c->height;
            s = sig_of(T, c->type);
            c->op = 0x05;
            c->dead = !c->other;
            if (c->other) { U at = T->t->n; seg_open(T); bind(T, c->other, at); c->other = 0; }
            for (i = 0; i < s.np; ++i) push(T, WM_RD8(s.params + i), AT_HOME, 0);
            break;
        }
        case 0x0B: {
            Ctl* c = T->c; Sig s = sig_of(T, c->type);
            U meets = c->op == 0x03 ? 0 : c->link | c->other;
            if (c->op == 0x04) { /* no else: the same types in and out */
                NEED(s.np == s.nr);
                for (i = 0; i < s.np; ++i) NEED(WM_RD8(s.params + i) == WM_RD8(s.results + i));
            }
            if (c->op == 0) {
                /* the function: a value to return, checked as ret() does */
                if (!c->dead) { NEED(T->n == s.nr); ret(T); seg_close(T); }
                else { for (i = s.nr; i--;) pop(T, sig_res(&s, c->type, i)); NEED(T->n == 0); }
                --T->depth;
                break;
            }
            if (c->dead) { for (i = s.nr; i--;) pop(T, sig_res(&s, c->type, i)); NEED(T->n == c->height); }
            else {
                NEED(T->n - c->height == s.nr);
                for (i = 0; i < s.nr; ++i) NEED(T->s[c->height + i].type == sig_res(&s, c->type, i));
                if (meets) { --T->acc; flush(T); }
            }
            if (meets) {
                U at;
                /* A jump lands on the `end`, which counts in the piece after it. */
                if (c->dead) { seg_open(T); at = T->seg; } else at = seg_next(T);
                T->segat = T->now; /* before the `end` */
                T->acc = 1;
                bind(T, c->link, at);
                bind(T, c->other, at);
                c->dead = 0;
            }
            if (c->dead || meets) {
                T->n = c->height;
                { uint8_t d = c->dead & 1; U h = c->height;
                  ++T->c; --T->depth;
                  if (d && !T->c->dead) { T->c->dead = 1; }
                  T->n = h; }
                for (i = 0; i < s.nr; ++i) push(T, sig_res(&s, c->type, i), AT_HOME, 0);
            } else { ++T->c; --T->depth; T->last = 0; }
            break;
        }
        case 0x0C: { Ctl* c = label(T); if (c != T->c + T->depth - 1) carried(T, c, 1); jump(T, c); dead(T); break; }
        case 0x0D: {
            Ctl* c = label(T);
            U at, need, fun = c == T->c + T->depth - 1;
            settle(T);
            if (T->c->dead) {
                Sig s = sig_of(T, c->type); U k = brings(c, &s);
                pop(T, I32);
                for (i = k; i--;) pop(T, brought(c, &s, i));
                for (i = 0; i < k; ++i) push(T, brought(c, &s, i), AT_HOME, 0);
                break;
            }
            if (fun) { /* several results: at home before the jump, for both ways */
                Sig s = sig_of(T, c->type);
                if (s.nr > 1) { NEED(T->n - T->c->height > s.nr); for (i = 0; i < s.nr; ++i) home(T, T->s + T->n - 1 - s.nr + i); }
            }
            { Val x = pop(T, I32); need = fun || carried(T, c, 0); T->s[T->n++] = x; }
            if (!need) {
                at = test(T, 1);
                point_link(word(T, at), c->link);
                if (c->op != 0x03) c->link = at;
                seg_close(T); seg_open(T);
                break;
            }
            /* With values to carry: around them when it does not hold. Both ways leave the stack as it was. */
            at = test(T, 0);
            seg_close(T); seg_open_at(T, 0);
            { Val keep = {0}; U k = T->n;
              if (fun && k) keep = T->s[k - 1];
              if (!fun) carried(T, c, 1);
              jump(T, c);
              if (fun && k) T->s[k - 1] = keep; }
            seg_close(T);
            { U to = T->t->n; seg_open(T); bind(T, at, to); }
            break;
        }
        case 0x0E: {
            U count = num(T), first, k, arity = 0;
            Val x = pop(T, I32);
            int live = !T->c->dead;
            NEED(count < 65535);
            if (live) { flush(T); { U sx = slot(T, &x); emit(T, 1, WH(OP_BRTAB, sx, count), 0, 0); } seg_close(T); }
            first = T->t->n;
            if (live) for (k = 0; k <= count; ++k) put1(T, OP_JMP, 0);
            for (k = 0; k <= count; ++k) {
                Ctl* c = label(T);
                U need, fun = c == T->c + T->depth - 1;
                { Sig s = sig_of(T, c->type); U a = brings(c, &s); if (!k) arity = a; NEED(a == arity); }
                need = carried(T, c, 0);
                if (!live) continue;
                if (need || fun) {
                    /* its values moved on a piece of its own, that costs nothing */
                    U to = T->t->n;
                    seg_open_at(T, 0);
                    if (!fun) carried(T, c, 1);
                    jump(T, c);
                    seg_close(T);
                    *word(T, first + k) = WX(OP_JMP, to);
                } else {
                    *word(T, first + k) = WX(OP_JMP, c->link);
                    if (c->op != 0x03) c->link = first + k;
                }
            }
            T->seg = 0;
            dead(T);
            break;
        }
        case 0x0F: ret(T); dead(T); break;
        case 0x10: { U k = num(T); if (k >= T->m->func_count) FAIL(UNKNOWN_FUNCTION); call(T, T->m->func_types[k], k, 0); break; }
        case 0x11: { U k = num(T), t = num(T); NEED(table(T, t) == FUNCREF); if (k >= T->m->type_count) FAIL(UNKNOWN_TYPE); call(T, k, t, 1); break; }
        case 0x1A: pop(T, ANY); T->last = 0; break;
        case 0x1B: case 0x1C: {
            uint8_t want = ANY; Val c, a, b; U at, sa, sb, sc;
            if (op == 0x1C) { CHECK(num(T) == 1, INVALID_RESULT_ARITY); want = valtype(T); }
            c = pop(T, I32); b = pop(T, want); a = pop(T, want ? want : b.type);
            if (!a.type) a.type = b.type;
            NEED(want || (a.type != FUNCREF && a.type != EXTERNREF));
            if (T->c->dead) { push(T, a.type, AT_HOME, 0); break; }
            sa = slot(T, &a); sb = slot(T, &b); sc = slot(T, &c);
            at = op2(T, width(a.type) == 2 ? OP_SEL2 : OP_SEL, sa, sb, dst(T), sc);
            result(T, a.type, at);
            break;
        }
        case 0x20: { uint8_t t = 0; U s = local(T, num(T), &t); if (T->c->dead) push(T, t, AT_HOME, 0); else push(T, t, AT_LOCAL, s); break; }
        case 0x21: { uint8_t t = 0; U s = local(T, num(T), &t); set_local(T, s, t, 0); break; }
        case 0x22: { uint8_t t = 0; U s = local(T, num(T), &t); set_local(T, s, t, 1); break; }
        case 0x23: case 0x24: { /* its own have operations of their own, imported ones are one step further */
            U s, k = num(T); uint8_t how, t, two; const WmGlobalType* gl;
            if (k >= T->m->global_count) FAIL(UNKNOWN_GLOBAL);
            gl = T->m->globals + k; t = gl->type; two = width(t) == 2;
            how = gl->mutable_ | (k < T->m->global_imports) << 1;
            s = how & 2 ? k : k - T->m->global_imports;
            if (s > 0xFFFF) FAIL(OPERAND_TOO_LARGE);
            if (op == 0x23) {
                U d = dst(T), at = op1(T, how & 2 ? OP_FAR + 4 + 2 * two : two ? OP_GGET2 : OP_GGET, s, s >> 8, d);
                result(T, t, at);
            } else {
                Val x; U sx;
                CHECK(how & 1, GLOBAL_IS_IMMUTABLE);
                x = pop(T, t); sx = slot(T, &x);
                op1(T, how & 2 ? OP_FAR + 5 + 2 * two : two ? OP_GSET2 : OP_GSET, s, s >> 8, sx);
            }
            break;
        }
#if WM_HAS_REF_TYPES
        case 0x25: case 0x26: { U t = num(T); uint8_t e = table(T, t); if (op == 0x25) cold(T, op, t, 1, I32, 0, 0, e); else cold(T, op, t, 2, I32, e, 0, 0); break; }
        case 0xD0: { uint8_t t = u8(T); NEED(t == FUNCREF || t == EXTERNREF); push(T, t, T->c->dead ? AT_HOME : AT_CONST, 0); break; }
        case 0xD1: {
            Val x = pop(T, ANY), *z;
            NEED(!x.type || x.type == FUNCREF || x.type == EXTERNREF);
            z = push(T, WM_REF_SLOTS == 2 && x.type ? I64 : I32, x.where, x.v); /* the same slots, a number: is it 0 */
#if WM_TWO_SLOTS
            if (z->type == I64) { push(T, I64, AT_CONST, 0); bin2(T, K_EQ); break; }
#endif
            (void)z;
            eqz(T);
            break;
        }
        case 0xD2: { U k = num(T); if (k >= T->m->func_count) FAIL(UNKNOWN_FUNCTION);
            CHECK(T->said->look || (T->said->bits && (T->said->bits[k / 8u] & 1u << k % 8u)), UNDECLARED_FUNCTION_REFERENCE); cold(T, op, k, 0, 0, 0, 0, FUNCREF); break; }
#endif
        case 0x3F: memory(T); zero(T); cold(T, op, 0, 0, 0, 0, 0, I32); break;
        case 0x40: memory(T); zero(T); cold(T, op, 0, 1, I32, 0, 0, I32); break;
        case 0x41: { int32_t v = sleb(T, 32); push(T, I32, T->c->dead ? AT_HOME : AT_CONST, (uint32_t)v); break; }
#if WM_HAS_I64
        case 0x42: case 0x44: case 0x43: {
            uint64_t v = 0; uint8_t t = op == 0x42 ? I64 : op == 0x43 ? F32 : F64;
            if (op == 0x42) { const uint8_t* p = T->r.p; (void)sleb(T, 64); v = wm_leb_s64(&p); }
            else {
                if (!WM_HAS_FLOAT) FAIL(NO_FLOAT);
                for (i = 0; i < (op == 0x43 ? 4u : 8u); ++i) v |= (uint64_t)u8(T) << 8 * i;
            }
            if (T->c->dead) push(T, t, AT_HOME, 0);
            else if (op == 0x43) push(T, t, AT_CONST, (uint32_t)v);
            else if ((uint64_t)(int64_t)(int32_t)v == v) push(T, t, AT_CONST, (uint32_t)v);
            else { U at = emit(T, 3, W(OP_LIT2, 0, 0, dst(T)), (uint32_t)v, (uint32_t)(v >> 32)); result(T, t, at); }
            break;
        }
#endif
        case 0xFC: {
            U sub = num(T);
#if WM_HAS_FLOAT
            if (sub < 8) { fn(T, 0x100 + sub, sub >> 1 & 1 ? F64 : F32, 1, sub >= 4 ? I64 : I32); break; }
#endif
            if (sub == 10) { memory(T); zero(T); zero(T); cold(T, 10, 0, 3, I32, I32, I32, 0); break; }
            if (sub == 11) { memory(T); zero(T); cold(T, 11, 0, 3, I32, I32, I32, 0); break; }
            {
                U x, y = 0; uint8_t e = 0;
                if (sub > 17 || sub < 8) FAIL(ILLEGAL_OPCODE);
                if (!WM_HAS_REF_TYPES && sub > 9) FAIL(NO_REF_TYPES);
                x = num(T);
                if (sub == 8 || sub == 9) {
                    if (!T->said->has_data_count) FAIL(DATA_COUNT_REQUIRED);
                    if (x >= T->said->data_count) FAIL(UNKNOWN_DATA_SEGMENT);
                    if (sub == 8) { memory(T); zero(T); }
                } else if (sub == 12 || sub == 13) {
                    if (x >= T->m->elem_count) FAIL(UNKNOWN_ELEM_SEGMENT);
                    if (sub == 12) { y = num(T); e = table(T, y); NEED(T->m->elems[x].type == e); }
                } else { e = table(T, x); if (sub == 14) { y = num(T); NEED(table(T, y) == e); } }
                if (x > 0xFFFF || y > 0xFFFF) FAIL(OPERAND_TOO_LARGE);
                uint32_t both = x | (uint32_t)y << 16;
                if (sub == 9 || sub == 13) cold(T, (uint8_t)sub, both, 0, 0, 0, 0, 0);
                else if (sub == 15) cold(T, 15, both, 2, e, I32, 0, I32);
                else if (sub == 16) cold(T, 16, both, 0, 0, 0, 0, I32);
                else cold(T, (uint8_t)sub, both, 3, I32, sub == 17 ? e : I32, I32, 0);
                break;
            }
        }
        default: FAIL(ILLEGAL_OPCODE);
        }
    }
    CHECK(T->r.p == T->r.end, SECTION_SIZE_MISMATCH);
    *word(T, enter + 1) = WD(T->max | (T->wide ? WM_WIDE : 0u), T->m->types[ftype].canon + 1);
}

/* ---- a module ---- */

/* Rounded up to whole lines: a slice short of a segment's cost looks at one line at a time. */
int wm_tape_room(WmTape* t, WmStore* store, WmModule* m, uint32_t cap)
{
    uint32_t* words;
    uint8_t* costs;
    cap = (cap + WM_LINE - 1u) / WM_LINE * WM_LINE;
    if (cap > WM_TAPE_MOST / WM_LINE * WM_LINE)
        cap = WM_TAPE_MOST / WM_LINE * WM_LINE;
#if WM_STORE_BYTES
    if (!store)
    {
        WmEngine* engine = wm_engine_of_module(m);
        if ((words = (uint32_t*)wm_engine_realloc(engine, t->words, (size_t)cap * sizeof(uint32_t))))
            t->words = words;
        if ((costs = (uint8_t*)wm_engine_realloc(engine, t->costs, cap / 2u)))
            t->costs = costs;
    }
    else
#endif
    {
        (void)m;
        if ((words = (uint32_t*)wm_store_realloc(store, t->words, (size_t)cap * sizeof(uint32_t))))
            t->words = words;
        if ((costs = (uint8_t*)wm_store_realloc(store, t->costs, cap / 2u)))
            t->costs = costs;
    }
    if (!words || !costs)
        return 0;
    for (uint32_t i = t->n; i < cap; ++i)
    {
        t->words[i] = OP_TRAP;
        t->costs[i / 2u] = (uint8_t)(i & 1u ? t->costs[i / 2u] & 15u : t->costs[i / 2u] & 0xF0u);
    }
    t->cap = (wm_place_t)cap;
    return 1;
}

/* FUNC made again (wm_code.h). */
int wm_code_again(WmModule* m, uint32_t func, uint32_t place)
{
    WmEngine* engine = wm_engine_of_module(m);
    WmDeclared said = {NULL, 1, m->data_count, func - m->func_imports + 1u, place, NULL, NULL};
    WmReader r;
    uint8_t* read;
    struct WmAgain* again;
    uint32_t size = m->code_size, places = m->places_size;
    int result;
    if (!(again = (struct WmAgain*)wm_engine_realloc(engine, m->again, (size_t)(m->again_count + 1u) * sizeof(*again))))
        return E_MEMORY_IN(engine);
    m->again = again;
    if ((result = wm_body_open(m, func, &r, &read)))
        return result;
    result = wm_translate(m, NULL, &r, &said);
    wm_free(read);
    if (result)
        return result;
    again[m->again_count].at = size;
    again[m->again_count++].func = func;
    if (wm_seg_of(m, func, place))
        return 0;
    --m->again_count, m->code_size = size, m->places_size = places;
    return wm_fail_with_in(engine, WM_REASON_SNAPSHOT_MISMATCH);
}

/*
 * R at FUNC's body, its size first: in the module's own bytes; where the code lies over them, read from its source to READ, which the
 * caller frees.
 */
int wm_body_open(const WmModule* m, uint32_t func, WmReader* r, uint8_t** read)
{
    WmEngine* engine = wm_engine_of_module(m);
    uint32_t left = func - m->func_imports, at, end;
    *read = NULL;
    memset(r, 0, sizeof(*r));
    r->p = m->bytes + 8;
    r->end = m->bytes + m->size;
#if WM_STORE_BYTES
    r->engine = m->engine;
#endif
    for (;;)
    {
        uint8_t id = wm_read_u8(r);
        uint32_t size = wm_read_leb(r, 32u, 0);
        if (r->error)
            return r->error;
        if (id == 10u)
        {
            r->end = r->p + size;
            (void)wm_read_leb(r, 32u, 0);
            break;
        }
        r->p += size;
    }
    if (!m->code_gone)
    {
        for (; left; --left)
        {
            uint32_t size = wm_read_leb(r, 32u, 0);
            r->p += size;
        }
        return r->error;
    }
    if (!m->source)
        return wm_fail_with_in(engine, WM_REASON_SNAPSHOT_NEEDS_SOURCE);
    at = (uint32_t)(r->p - m->bytes);
    end = (uint32_t)(r->end - m->bytes);
    for (;; --left)
    {
        uint8_t head[5] = {0};
        uint32_t size = 0, n = 0;
        int result = at < end ? m->source(m->source_context, at, head, end - at < 5u ? end - at : 5u) : wm_fail_with_in(engine, WM_REASON_SNAPSHOT_MISMATCH);
        if (result)
            return result;
        do
            size |= (uint32_t)(head[n] & 127u) << 7u * n;
        while (head[n++] & 128u && n < 5u);
        if (size > end - at || n > end - at - size)
            return wm_fail_with_in(engine, WM_REASON_SNAPSHOT_MISMATCH);
        if (!left)
        {
            if (!(*read = (uint8_t*)wm_engine_malloc(engine, n + size)))
                return E_MEMORY_IN(engine);
            if ((result = m->source(m->source_context, at, *read, n + size)))
            {
                wm_free(*read);
                *read = NULL;
                return result;
            }
            r->p = *read;
            r->end = *read + n + size;
            return 0;
        }
        at += n + size;
    }
}

/*
 * The functions of M put on its tape, from the code section's first body on. The tape: a word for each of the module's own
 * functions, where it is; the way back to another instance (WM_BACK); the functions.
 */
int wm_translate(WmModule* m, WmStore* store, WmReader* r, const WmDeclared* said)
{
    Tr tr, *T = &tr;
    WmEngine* engine = wm_engine_of_module(m);
    U count = m->func_count - m->func_imports;
    WmSink* const sink = &tr.sink;
    volatile U f = said->only ? said->only - 1u : 0; /* one alone: R is at it */
    int how;
    memset(T, 0, sizeof *T);
    T->r = *r; T->m = m; T->store = store; T->t = &m->tape; T->said = said;
    T->room = 512;
    T->s = (Val*)wm_engine_malloc(engine, T->room);
    if (!T->s) { r->error = E_MEMORY_IN(engine); return r->error; }
    if ((how = setjmp(T->fail)) == FAILED) goto done;
    if (how) {
        /* What was made of the function is taken back. */
        T->t->n = T->from; T->r.p = T->body; T->seg = 0;
        if (how == WIDER) T->wide = 1;
        else {
            Val* more = T->room < ((U)-1 >> 1) / sizeof(Val) ? (Val*)wm_engine_realloc(engine, T->s, T->room * 2) : NULL;
            if (!more) { T->r.error = E_MEMORY_IN(engine); goto done; }
            T->s = more; T->room *= 2;
        }
        body(T, m->func_imports + f);
        goto made;
    }
    sink->engine = engine;
    if (said->only && !said->look) {
        /* After the others: over the module's bytes too, while there is room. */
        sink->over = m->code_over;
        sink->to = m->code; sink->n = sink->put = sink->cap = m->code_size; sink->map = m->places; sink->map_n = sink->map_cap = m->places_size;
    } else if (!said->look) {
        sink->over = m->code_over;
        if (count && !(m->entries = (uint32_t*)wm_engine_malloc(engine, count * 4u))) FAIL(OUT_OF_MEMORY);
        if (sink->over) sink->to = (uint8_t*)(uintptr_t)r->p;
        else if (!(sink->to = (uint8_t*)wm_engine_malloc(engine, sink->cap = (uint32_t)(r->end - r->p) + 8u))) FAIL(OUT_OF_MEMORY);
        m->code = sink->to;
        if (wm_sink_begin(sink)) FAIL(OUT_OF_MEMORY);
    }
    put1(T, 0, 15); put1(T, 0, 15); /* no operation has the place 0 */
    for (; f < count;) {
        U size;
        int bad;
        T->r.end = r->end;
        size = num(T);
        if (size > (U)(r->end - T->r.p)) FAIL(UNEXPECTED_END);
        T->body = T->r.p; T->r.end = T->r.p + size;
        T->wide = 0;
        T->t->n = T->from = 2;
        body(T, m->func_imports + f);
    made:
        if (said->look) break;
        if (!said->only) m->entries[f] = sink->n;
        if ((bad = wm_pack(T->t, T->from, sink)) == 2) FAIL(FUNCTION_TOO_LARGE);
        if (bad) FAIL(OUT_OF_MEMORY);
        if (said->only) break;
        if (wm_sink_put(sink, T->r.p)) FAIL(OUT_OF_MEMORY);
        m->code = sink->to;
        ++f;
    }
    if (!said->look && wm_sink_end(sink, said->only ? sink->to + (sink->over ? m->code_room : 0) : r->end)) FAIL(OUT_OF_MEMORY);
    if (sink->over && !said->only) m->code_room = (uint32_t)(r->end - sink->to);
    if (!said->look) { m->code = sink->to; m->code_size = sink->n; m->code_over = sink->over; }
done:
    wm_free(T->s); wm_free(sink->held); wm_free(m->tape.words); wm_free(m->tape.costs); memset(&m->tape, 0, sizeof m->tape);
    if (!said->look) {
        uint8_t* less = sink->map && sink->map_cap > sink->map_n ? (uint8_t*)wm_engine_realloc(engine, sink->map, sink->map_n) : NULL;
        m->places = less ? less : sink->map; m->places_size = sink->map_n;
    }
    r->p = T->r.p; r->error = T->r.error;
    return r->error;
}
