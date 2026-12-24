/*
 * A module checked and put on the tape in one pass.
 *
 * The operand stack holds where each value is: in its own slot, in a local
 * read later, or a constant. What reads it takes it from there, so local.get
 * and constants make no operations; what sets a local takes the result of the
 * operation just made straight into it. All that is pending is put in its
 * slots where control meets.
 */
#include "cv_load.h"
#ifndef SEG_STATE /* measuring only: 0, values may stay unplaced across a segment */
#define SEG_STATE 1
#endif

/* Words of the tape: A, B, C; A and 16 bits; 24 bits; two halves. */
static uint32_t WH(uint8_t op, U a, U h) { return op | (uint32_t)(uint8_t)a << 8 | (uint32_t)h << 16; }
static uint32_t W(uint8_t op, U a, U b, U c) { return WH(op, a, (U)((uint8_t)b | (uint16_t)(c << 8))); }
static uint32_t WX(uint8_t op, U x) { return op | (uint32_t)x << 8; }
static uint32_t WD(U l, U h) { return (uint32_t)h << 16 | l; }

/* ---- bytes ---- */
/* A name: of UTF-8. */
static void name(Tr* T)
{
    U n = cv_leb(T);
#if CV_CHECK
    U end = T->p;
    NEED(n <= T->end - T->p);
    for (end += n; T->p < end;) {
        uint8_t b = cv_u8(T), more = b < 0x80 ? 0 : b < 0xE0 ? 1 : b < 0xF0 ? 2 : 3, c;
        if (!more) continue;
        NEED(b >= 0xC2 && b < 0xF5 && more <= end - T->p);
        c = cv_u8(T); /* no longer than needed, no surrogates, up to 10FFFF */
        NEED((c & 0xC0) == 0x80 && !(b == 0xE0 && c < 0xA0) && !(b == 0xED && c >= 0xA0) && !(b == 0xF0 && c < 0x90) && !(b == 0xF4 && c >= 0x90));
        while (--more) NEED((cv_u8(T) & 0xC0) == 0x80);
    }
#else
    cv_skip(T, n);
#endif
}

/* ---- the tape ---- */
static uint32_t* word(Tr* T, U at)
{
    CvLine* l;
    if (T->t->words) return T->t->words + at;
    if (!(l = cv_line(T->t, at, 1, NULL))) FAIL(CV_IO);
    return l->w + at % CV_LINE;
}
static void cost(Tr* T, U at, unsigned c)
{
    uint8_t* b;
    if (T->t->words) b = T->t->costs + at / 2;
    else { CvLine* l = cv_line(T->t, at, 1, NULL); if (!l) FAIL(CV_IO); b = l->c + at % CV_LINE / 2; }
    *b = (uint8_t)(at & 1 ? (*b & 15) | c << 4 : (*b & 0xF0) | c);
}
static void put1(Tr* T, uint32_t w, unsigned c)
{
    if (T->t->n >= T->t->cap || (uint32_t)T->t->n >= 1ul << 20) FAIL(CV_TOO_BIG); /* a return address: 20 bits */
    *word(T, T->t->n) = w;
    cost(T, T->t->n++, c);
}
/* N words from here on are in one line; what is left of this one is leapt over. */
static void pad(Tr* T, unsigned n)
{
    unsigned left = CV_LINE - T->t->n % CV_LINE;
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
/* AT: the instruction it begins with, from the function's body; 0: the middle of a jump, no place of the program's. */
static void seg_open_at(Tr* T, U at) { T->seg = T->t->n; T->segat = at; put1(T, OP_SEG, 0); T->segcost = 0; T->acc = 0; T->last = 0; }
static void seg_open(Tr* T) { seg_open_at(T, (U)(T->p - T->body)); }
static void seg_close(Tr* T)
{
    if (T->seg) {
        if (T->segcost > CV_SEG_COST || T->segat >> (32 - CV_SEG_AT)) FAIL(CV_TOO_BIG);
        *word(T, T->seg) = OP_SEG | (uint32_t)T->segcost << 8 | (uint32_t)T->segat << CV_SEG_AT;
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
        if (T->acc && T->t->n % CV_LINE == 0) { put1(T, OP_NOP, T->acc); T->segcost += T->acc; T->acc = 0; }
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
enum { WIDER = 255 }; /* out of a function: again, as wide */
static U near(Tr* T) { U d = T->nparam_slots + T->near; T->near = (uint8_t)((T->near + 2) % CV_NEAR); return d; }
static void far(Tr* T, uint8_t how, U far_slot, U near_slot) { emit(T, 1, W((uint8_t)(OP_FAR + how), far_slot, far_slot >> 8, near_slot), 0, 0); }
static U from_far(Tr* T, U s, uint8_t type) { U d; if (!CV_WIDE || s < 256) return s; far(T, width(type) == 2 ? 2 : 0, s, d = near(T)); return d; }
static U top_slot(Tr* T) { return T->n ? T->s[T->n - 1].home + width(T->s[T->n - 1].type) : T->nlocal_slots; }
static Val* push(Tr* T, uint8_t type, uint8_t where, uint32_t v)
{
    Val* x; U home = top_slot(T);
    if ((uint8_t*)(T->s + T->n + 1) > (uint8_t*)T->c) FAIL(CV_TOO_BIG);
    x = T->s + T->n++;
    *x = (Val){type, where, (uint16_t)home, v};
    home += width(type);
    if (home > T->max) T->max = home;
    if (home > 255 && !T->wide) FAIL(CV_WIDE ? WIDER : CV_TOO_BIG); /* slots are named by a byte */
    if (CV_WIDE && home > 4000) FAIL(CV_TOO_BIG); /* 12 bits in a return address */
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
    U to = !CV_WIDE || d < 256 ? d : near(T);
    if (x->where == AT_CONST) {
        int32_t v = (int32_t)x->v;
        if (CV_I64 && two) emit(T, 3, W(OP_LIT2, 0, 0, to), x->v, (uint32_t)(v >> 31));
        else if (v >= -128 && v < 128) op1(T, K_Y | F_IMM, 0, (uint8_t)v, to);
        else op2(T, K_Y | F_LIT, 0, 0, to, x->v);
    } else {
        U s = x->where == AT_LOCAL ? x->v : x->home;
        if (CV_WIDE && s >= 256) far(T, two ? 2 : 0, s, to);
        else if (CV_WIDE && d >= 256) to = s;
        else if (CV_I64 && two) op1(T, OP_MOV2, s, 0, to);
        else op1(T, K_Y, 0, s, to);
    }
    if (CV_WIDE && d >= 256) far(T, two ? 3 : 1, d, to);
}
static void home(Tr* T, Val* x) { if (x->where != AT_HOME) { move(T, x, x->home); x->where = AT_HOME; } }
static void flush(Tr* T) { if (!T->c->dead) for (U i = 0; i < T->n; ++i) home(T, T->s + i); else for (U i = 0; i < T->n; ++i) T->s[i].where = AT_HOME; }
/* The slot X can be read from. */
static U slot(Tr* T, Val* x)
{
    if (CV_WIDE && x->where == AT_CONST && x->home >= 255) { U d = near(T); move(T, x, d); return d; } /* one near slot each: there are three */
    if (x->where != AT_LOCAL) home(T, x);
    return from_far(T, x->where == AT_LOCAL ? x->v : x->home, x->type);
}
/* Where an operation's result goes, and then the result: a new value in its slot. */
static U dst(Tr* T) { U d = top_slot(T); return !CV_WIDE || d < 255 ? d : (T->near = 0, near(T)); }
static void result(Tr* T, uint8_t type, U at)
{
    U d = T->lastdst = push(T, type, AT_HOME, 0)->home, by = T->nparam_slots;
    T->last = at;
    if (CV_WIDE && d >= 255) far(T, width(type) == 2 ? 3 : 1, d, by);
}

/* ---- types of blocks ---- */
typedef struct { U np, nr, params, results; } Sig; /* where their types are; results of a one-type block: 0 */
static Sig sig_of(Tr* T, int32_t type)
{
    Sig g = {0, 0, 0, 0}; U p = T->p;
    if (type < 0) { g.nr = type != -64; return g; }
    cv_type_at(T, (U)type);
    g.np = cv_leb(T); g.params = T->p; cv_skip(T, g.np); g.nr = cv_leb(T); g.results = T->p;
    T->p = p;
    return g;
}
static uint8_t sig_res(Tr* T, const Sig* g, int32_t type, U i) { return g->results ? CV_BYTE(T->base + g->results + i) : (uint8_t)(type & 0x7F); }
/* What a jump to C brings: how many values, and the type of one. */
static U brings(const Ctl* c, const Sig* g) { return c->op == 0x03 ? g->np : g->nr; }
static uint8_t brought(Tr* T, const Ctl* c, const Sig* g, U i) { return c->op == 0x03 ? CV_BYTE(T->base + g->params + i) : sig_res(T, g, c->type, i); }
static void open(Tr* T, uint8_t op, int32_t type)
{
    Sig g = sig_of(T, type);
    Ctl* c = T->c - 1;
    if ((uint8_t*)(T->s + T->n) > (uint8_t*)c) FAIL(CV_TOO_BIG);
    for (U i = g.np; i--;) { Val x = pop(T, CV_BYTE(T->base + g.params + i)); (void)x; }
    { uint8_t dead = T->c->dead;
      U h = T->n;
      T->c = c; ++T->depth;
      *c = (Ctl){op, dead & 1, (uint16_t)h, type, 0, 0}; }
    for (U i = 0; i < g.np; ++i) push(T, CV_BYTE(T->base + g.params + i), AT_HOME, 0);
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
            NEED(!t || t == brought(T, c, &g, n - 1 - i));
        }
        return 0;
    }
    NEED(T->n - T->c->height >= n);
    { U need = 0;
      /* The moves may write over what they move: in one line with the jump, so that nothing waits between them. */
      if (moves) pad(T, 2 * n + 1 < CV_LINE ? 2 * n + 1 : CV_LINE);
      for (i = 0; i < n; ++i) {
          Val* x = T->s + T->n - n + i;
          uint8_t t = brought(T, c, &g, i);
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
    for (i = 0; i < g.nr; ++i) { NEED(T->s[T->n - g.nr + i].type == sig_res(T, &g, f->type, i)); w += width(T->s[T->n - g.nr + i].type); }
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
static Ctl* label(Tr* T) { U k = cv_leb(T); NEED(k < T->depth); return T->c + k; }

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
            U at = T->last, c = (U)cv_cost(T->t, at, NULL) + T->acc, v = 0;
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
            U c = (U)cv_cost(T->t, T->last, NULL) + T->acc;
            if (c < 15) {
                *w ^= 1; cost(T, T->last, c); T->segcost += T->acc; T->acc = 0;
                return;
            }
        }
    }
    push(T, I32, AT_CONST, 0);
    bin(T, K_EQ);
}
#if CV_I64
static void bin2(Tr* T, uint8_t k)
{
    Val b = pop(T, I64), a = pop(T, I64);
    U sa = slot(T, &a), sb = slot(T, &b), at = op1(T, OP_ALU2 | k, sa, sb, dst(T));
    result(T, k >= K_EQ && k <= K_LEU ? I32 : I64, at);
}
static void una2(Tr* T, uint8_t k) { Val a = pop(T, I64); U s = slot(T, &a), at = op1(T, OP_ALU2 | k, s, s, dst(T)); result(T, I64, at); }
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
    static const uint8_t cmp[10] CV_ROM = {K_EQ, K_NE, K_LTS, K_LTU, K_GTS, K_GTU, K_LES, K_LEU, K_GES, K_GEU};
    static const uint8_t ari[18] CV_ROM = {K_CLZ, K_CTZ, K_POPCNT, K_ADD, K_SUB, K_MUL, K_DIVS, K_DIVU, K_REMS, K_REMU, K_AND, K_OR, K_XOR, K_SHL, K_SHRS, K_SHRU, K_ROTL, K_ROTR};
    if (op == 0x45) eqz(T);
    else if (op >= 0x46 && op <= 0x4F) bin(T, CV_BYTE(cmp + (op - 0x46)));
    else if (op >= 0x67 && op <= 0x69) una(T, CV_BYTE(ari + (op - 0x67)));
    else if (op >= 0x6A && op <= 0x78) bin(T, CV_BYTE(ari + (op - 0x67)));
    else if (op == 0xC0) una(T, K_EXT8);
    else if (op == 0xC1) una(T, K_EXT16);
#if CV_I64
    else if (op == 0x50) { push(T, I64, AT_CONST, 0); bin2(T, K_EQ); }
    else if (op >= 0x51 && op <= 0x5A) bin2(T, CV_BYTE(cmp + (op - 0x51)));
    else if (op >= 0x79 && op <= 0x7B) una2(T, CV_BYTE(ari + (op - 0x79)));
    else if (op >= 0x7C && op <= 0x8A) bin2(T, CV_BYTE(ari + (op - 0x79)));
    else if (op >= 0xC2 && op <= 0xC4) una2(T, op == 0xC2 ? K_EXT8 : op == 0xC3 ? K_EXT16 : K_EXT32);
    else if (op == 0xA7) fn(T, op, I64, 1, I32);
    else if (op == 0xAC || op == 0xAD) fn(T, op, I32, 1, I64);
#if CV_FLOAT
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
        static const uint8_t in[4] CV_ROM = {F32, F64, I32, I64}, out[4] = {I32, I64, F32, F64};
        Val a = pop(T, CV_BYTE(in + (op - 0xBC)));
        if (a.where != AT_LOCAL) home(T, &a);
        if (a.where == AT_LOCAL) push(T, CV_BYTE(out + (op - 0xBC)), AT_LOCAL, a.v); else push(T, CV_BYTE(out + (op - 0xBC)), AT_HOME, 0);
    }
#endif
#endif
    else FAIL(op >= 0x46 && op <= 0xC4 ? CV_UNSUPPORTED : CV_BAD_MODULE);
}

/* ---- memory ---- */
static void memarg(Tr* T, unsigned size_log, uint32_t* off) { NEED(T->m->hasmem); NEED(cv_leb(T) <= size_log); *off = cv_leb32(T); }
static void mem_op(Tr* T, uint8_t op)
{
    static const uint8_t log2of[23] CV_ROM = {2, 3, 2, 3, 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 2, 3, 2, 3, 0, 1, 0, 1, 2};
    int store = op >= 0x36;
    uint8_t type = op == 0x2A || op == 0x38 ? F32 : op == 0x2B || op == 0x39 ? F64
                 : op == 0x29 || (op >= 0x30 && op <= 0x35) || op == 0x37 || op >= 0x3C ? I64 : I32;
    uint32_t off;
    U sa, sv = 0, at, k;
    Val v = {0}, a;
    memarg(T, CV_BYTE(log2of + (op - 0x28)), &off);
    if (store) v = pop(T, type);
    a = pop(T, I32);
    sa = slot(T, &a);
    if (store) sv = slot(T, &v);
    if (T->c->dead) { if (!store) push(T, type, AT_HOME, 0); return; }
    if (!store) sv = dst(T);
#if CV_I64
    if (type == I64 || type == F64) {
        at = op2(T, OP_MEMX, sa, op, sv, off);
    } else
#else
    if (type != I32) FAIL(CV_UNSUPPORTED);
#endif
    {
        k = store ? (op == 0x3A ? 6 : op == 0x3B ? 7 : 5) : op >= 0x2C ? op - 0x2Cu + 1 : 0;
        at = off < 256 ? op1(T, OP_LD + k, sa, (uint8_t)off, sv) : op2(T, OP_LDF + k, sa, 0, sv, off);
    }
    if (!store) result(T, type, at);
}

/* ---- locals and globals ---- */
/* Local K: its first slot and type. K = count: past the last. */
static U local(Tr* T, U k, uint8_t* type)
{
    U p = T->p, s = 0, n;
    cv_type_at(T, T->ftype);
    if (CV_WIDE && T->wide && k >= (n = cv_leb(T))) s = CV_NEAR;
    cv_type_at(T, T->ftype);
    for (n = cv_leb(T); n; --n) { uint8_t t = cv_u8(T); if (!k--) { *type = t; T->p = p; return s; } s += width(t); }
    T->p = T->locals_at;
    for (n = cv_leb(T); n; --n) {
        U c = cv_leb(T); uint8_t t = cv_u8(T);
        if (k < c) { *type = t; T->p = p; return s + k * width(t); }
        k -= c; s += c * width(t);
    }
    FAIL(CV_BAD_MODULE);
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
    if (T->last && x.where == AT_HOME && T->lastdst == x.home && (!CV_WIDE || s < 256)) {
        U c = (U)cv_cost(T->t, T->last, NULL) + T->acc;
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
        if (last && last + 1 == end && T->t->n == end + 1 && end % CV_LINE && x.where == AT_HOME && x.home < 256 && s < 256) {
            uint32_t first = *word(T,last), second = *word(T,end);
            unsigned load = (uint8_t)first;
            if (load >= OP_LD && load <= OP_LD16U && first >> 24 == x.home && second == W(K_Y,0,x.home,s))
                *word(T,last) = (first & 0x00FFFF00u) | (uint32_t)s << 24 | (OP_LOAD_WRITE + load - OP_LD);
        }
    }
    if (tee) push(T, type, AT_LOCAL, s);
}
/* The instruction at hand begins a segment, all its operands in their slots: its place is one to stop at until it is done. */
static void begins(Tr* T) { seg_next(T); T->segat = (U)(T->now - T->body); T->acc = 1; pad(T, 3); }
static void call(Tr* T, U type, U f, int indirect)
{
    Val idx = {0};
    Sig g;
    U i, base, si = 0, target = 0;
    if (indirect) { idx = pop(T, I32); }
    g = sig_of(T, (int32_t)type);
    for (i = g.np; i--;) pop(T, CV_BYTE(T->base + g.params + i));
    if (!T->c->dead) {
        base = top_slot(T);
        if (CV_PARTS && !indirect && f < T->m->nimports) --T->acc;
        for (i = SEG_STATE ? 0 : T->n; i < T->n + g.np; ++i) home(T, T->s + i);
        if (CV_PARTS && !indirect && f < T->m->nimports) ++T->acc;
        if (indirect) si = slot(T, &idx);
        if (CV_PARTS && !indirect && f < T->m->nimports) {
            begins(T); /* what answers may stop half way, the rest in its arguments' slots */
            emit(T, 2, WX(OP_PORT, base), f, 0);
        } else if (indirect) emit(T, 2, WH(OP_CALLI, si, cv_canon(T, type) + 1), (uint32_t)f << 12 | base, 0);
        else {
            /* The directory's word: the function's place, or the calls that wait for it, chained. */
            U at; uint32_t e = *word(T, f);
            at = emit(T, 2, WX(OP_CALL, base), 0, 0);
            if (e >> 31) { target = (U)(e & 0x7FFFFFFFu); *word(T, at + 1) = target; }
            else { *word(T, at + 1) = e; *word(T, f) = at + 1; }
        }
        seg_close(T);
        seg_open(T);
    }
    for (i = 0; i < g.nr; ++i) push(T, sig_res(T, &g, (int32_t)type, i), AT_HOME, 0);
}

/* ---- what is rare: one operation, its N operands and its result in slots that follow ---- */
static void cold(Tr* T, uint8_t op, uint32_t imm, unsigned n, uint8_t a, uint8_t b, uint8_t c, uint8_t out)
{
    uint8_t types[3]; Val z[3]; U base, i;
    types[0] = a, types[1] = b, types[2] = c;
    for (i = n; i--;) z[i] = pop(T, types[i]);
    base = top_slot(T);
    if (n == 3 && op >= 8 && op <= 11) --T->acc;
    for (i = 0; i < n; ++i) { z[i].home = (uint16_t)(base + i); if (z[i].where != AT_HOME) home(T, z + i); }
    if (n == 3 && op >= 8 && op <= 11 && !T->c->dead) { for (i = 0; i < T->n; ++i) home(T, T->s + i); begins(T); } /* it stops half way, what is left in its operands' slots */
    emit(T, 2, W(OP_COLD, base, op, base >> 8), imm, 0);
    if (out) push(T, out, AT_HOME, 0);
}
#if CV_REFS
/* Function K is said outside of the code: only then may the code refer to it. */
static int declared(Tr* T, U k)
{
    U p = T->p, end = T->end, n; CvSeg g;
    NEED(k < (U)T->m->nimports + T->m->nfuncs);
    if (!CV_CHECK) return 1;
    T->sought = k; T->found = 0; T->end = T->m->len;
    if ((T->p = T->m->exports)) for (n = cv_leb(T); n; --n) { uint8_t kind; cv_skip(T, cv_leb(T)); kind = cv_u8(T); if (cv_leb(T) == k && !kind) T->found = 1; }
    if (T->m->nglobals) { T->p = T->m->globals; for (n = cv_leb(T); n; --n) { cv_skip(T, 2); cv_expr(T, ANY, NULL); } }
    if ((T->p = T->m->elems)) for (n = cv_leb(T); n; --n) for (cv_elem(T, &g); g.n; --g.n) cv_item(T, &g);
    T->p = p; T->end = end; T->sought = (U)~0u;
    return T->found;
}
static uint8_t segment(Tr* T, U k)
{
    U p = T->p, end = T->end; CvSeg g;
    T->end = T->m->len; T->p = T->m->elems; cv_leb(T);
    for (;; --k) { cv_elem(T, &g); if (!k) break; for (; g.n; --g.n) cv_item(T, &g); }
    T->p = p; T->end = end;
    return g.type;
}
#endif
static uint8_t table(Tr* T, U k) { uint32_t min, max; NEED(k < T->m->ntables); return cv_table_type(T->m, k, &min, &max); }

/* ---- a function ---- */
static void define(Tr* T, U f)
{
    U link = *word(T, f), at = T->t->n;
    while (link) { uint32_t* w = word(T, link); link = *w; *w = at; }
    *word(T, f) = at | 0x80000000u;
}
static void cv_body(Tr* T, U f)
{
    U enter, params = 0, i, n, stop = T->end;
    Sig g;
    T->ftype = cv_func_type(T, f);
    T->locals_at = T->p;
    g = sig_of(T, (int32_t)T->ftype);
    for (i = 0; i < g.np; ++i) params += width(CV_BYTE(T->base + g.params + i));
    if (params > 256 - CV_NEAR) FAIL(CV_TOO_BIG);
    T->nparam_slots = params;
    T->nlocal_slots = params + (CV_WIDE && T->wide ? CV_NEAR : 0);
    { uint32_t all = 0;
      for (n = cv_leb(T); n; --n) { uint32_t c = cv_leb32(T); uint8_t t = cv_valtype(T); NEED((all += c) >= c); T->nlocal_slots += (U)((c > 4000 ? 4000 : c) * width(t)); if (T->nlocal_slots > 4000) T->nlocal_slots = 4001; } }
    if (T->nlocal_slots > 4000) FAIL(CV_TOO_BIG);
    if (T->nlocal_slots > 250 && !T->wide) FAIL(CV_WIDE ? WIDER : CV_TOO_BIG);
    T->n = 0; T->depth = 1; T->max = T->nlocal_slots; T->acc = 0; T->last = 0; T->near = 0;
   
    T->c = (Ctl*)(void*)((uint8_t*)T->s + T->room) - 1;
    *T->c = (Ctl){0, 0, 0, (int32_t)T->ftype, 0, 0};
    enter = T->t->n;
    put1(T, WH(OP_ENTER, params, T->nlocal_slots - params), 0);
    put1(T, 0, 15);
    seg_open(T);
    while (T->depth) {
        /* Materialize every live stack value at a packet boundary. Use the same
           translator and tape whether the packet limit is small or large. */
        if (T->seg &&
            !T->c->dead && T->acc + T->segcost >= CV_SEGMENT) {
            flush(T); seg_next(T);
        }
        T->now = T->p;
        uint8_t op = cv_u8(T);
        ++T->acc;
        if (T->c->dead) T->acc = 0;
        if (op >= 0x45 && op <= 0xC4) { numeric(T, op); continue; }
        if (op >= 0x28 && op <= 0x3E) { mem_op(T, op); continue; }
        switch (op) {
        case 0x00: emit(T, 1, OP_TRAP, 0, 0); dead(T); break;
        case 0x01: T->last = 0; break;
        case 0x02: case 0x03: case 0x04: {
            int32_t type = cv_sleb(T);
            if (type < 0) {
                if (type != -64) { --T->p; cv_valtype(T); }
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
            NEED(c->op == 0x04);
            carried(T, c, 1);
            { Sig r = sig_of(T, c->type); if (!c->dead) { NEED(T->n - c->height == r.nr); } else { for (i = r.nr; i--;) pop(T, sig_res(T, &r, c->type, i)); NEED(T->n == c->height); } }
            if (!c->dead) { jump(T, c); seg_close(T); }
            T->n = c->height;
            s = sig_of(T, c->type);
            c->op = 0x05;
            c->dead = !c->other;
            if (c->other) { U at = T->t->n; seg_open(T); bind(T, c->other, at); c->other = 0; }
            for (i = 0; i < s.np; ++i) push(T, CV_BYTE(T->base + s.params + i), AT_HOME, 0);
            break;
        }
        case 0x0B: {
            Ctl* c = T->c; Sig s = sig_of(T, c->type);
            U meets = c->op == 0x03 ? 0 : c->link | c->other;
            if (c->op == 0x04) { /* no else: the same types in and out */
                NEED(s.np == s.nr);
                for (i = 0; i < s.np; ++i) NEED(CV_BYTE(T->base + s.params + i) == CV_BYTE(T->base + s.results + i));
            }
            if (c->op == 0) {
                /* the function: a value to return, checked as ret() does */
                if (!c->dead) { NEED(T->n == s.nr); ret(T); seg_close(T); }
                else { for (i = s.nr; i--;) pop(T, sig_res(T, &s, c->type, i)); NEED(T->n == 0); }
                --T->depth;
                break;
            }
            if (c->dead) { for (i = s.nr; i--;) pop(T, sig_res(T, &s, c->type, i)); NEED(T->n == c->height); }
            else {
                NEED(T->n - c->height == s.nr);
                for (i = 0; i < s.nr; ++i) NEED(T->s[c->height + i].type == sig_res(T, &s, c->type, i));
                if (meets) { --T->acc; flush(T); }
            }
            if (meets) {
                U at;
                /* A jump lands on the `end`, which counts in the piece after it. */
                if (c->dead) { seg_open(T); at = T->seg; } else at = seg_next(T);
                T->segat = (U)(T->now - T->body); /* before the `end` */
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
                for (i = 0; i < s.nr; ++i) push(T, sig_res(T, &s, c->type, i), AT_HOME, 0);
            } else { ++T->c; --T->depth; T->last = 0; }
            break;
        }
        case 0x0C: { Ctl* c = label(T); if (c != T->c + T->depth - 1) carried(T, c, 1); jump(T, c); dead(T); break; }
        case 0x0D: {
            Ctl* c = label(T);
            U at, need, fun = c == T->c + T->depth - 1;
            if (SEG_STATE) settle(T);
            if (T->c->dead) {
                Sig s = sig_of(T, c->type); U k = brings(c, &s);
                pop(T, I32);
                for (i = k; i--;) pop(T, brought(T, c, &s, i));
                for (i = 0; i < k; ++i) push(T, brought(T, c, &s, i), AT_HOME, 0);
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
            U count = cv_leb(T), first, k, arity = 0;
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
        case 0x10: { U k = cv_leb(T); NEED(k < (U)T->m->nimports + T->m->nfuncs); call(T, cv_func_type(T, k), k, 0); break; }
        case 0x11: { U k = cv_leb(T), t = cv_leb(T); NEED(table(T, t) == FUNCREF); call(T, k, t, 1); break; }
        case 0x1A: pop(T, ANY); T->last = 0; break;
        case 0x1B: case 0x1C: {
            uint8_t want = ANY; Val c, a, b; U at, sa, sb, sc;
            if (op == 0x1C) { NEED(cv_leb(T) == 1); want = cv_valtype(T); }
            c = pop(T, I32); b = pop(T, want); a = pop(T, want ? want : b.type);
            if (!a.type) a.type = b.type;
            NEED(want || (a.type != FUNCREF && a.type != EXTERNREF));
            if (T->c->dead) { push(T, a.type, AT_HOME, 0); break; }
            sa = slot(T, &a); sb = slot(T, &b); sc = slot(T, &c);
            at = op2(T, width(a.type) == 2 ? OP_SEL2 : OP_SEL, sa, sb, dst(T), sc);
            result(T, a.type, at);
            break;
        }
        case 0x20: { uint8_t t = 0; U s = local(T, cv_leb(T), &t); if (T->c->dead) push(T, t, AT_HOME, 0); else push(T, t, AT_LOCAL, s); break; }
        case 0x21: { uint8_t t = 0; U s = local(T, cv_leb(T), &t); set_local(T, s, t, 0); break; }
        case 0x22: { uint8_t t = 0; U s = local(T, cv_leb(T), &t); set_local(T, s, t, 1); break; }
        case 0x23: case 0x24: { /* its own have operations of their own, imported ones are one step further */
            U s, k = cv_leb(T), p = T->p; uint8_t how, t = cv_global(T, k, &s, &how), two = width(t) == 2;
            T->p = p;
            if (op == 0x23) {
                U d = dst(T), at = op1(T, how & 2 ? OP_FAR + 4 + 2 * two : two ? OP_GGET2 : OP_GGET, s, s >> 8, d);
                result(T, t, at);
            } else {
                Val x; U sx;
                NEED(how & 1);
                x = pop(T, t); sx = slot(T, &x);
                op1(T, how & 2 ? OP_FAR + 5 + 2 * two : two ? OP_GSET2 : OP_GSET, s, s >> 8, sx);
            }
            break;
        }
#if CV_REFS
        case 0x25: case 0x26: { U t = cv_leb(T); uint8_t e = table(T, t); if (op == 0x25) cold(T, op, t, 1, I32, 0, 0, e); else cold(T, op, t, 2, I32, e, 0, 0); break; }
        case 0xD0: { uint8_t t = cv_u8(T); NEED(t == FUNCREF || t == EXTERNREF); push(T, t, T->c->dead ? AT_HOME : AT_CONST, 0); break; }
        case 0xD1: {
            Val x = pop(T, ANY), *z;
            NEED(!x.type || x.type == FUNCREF || x.type == EXTERNREF);
            z = push(T, I32, x.where, x.v); (void)z; /* the same slot, a number: is it 0 */
            eqz(T);
            break;
        }
        case 0xD2: { U k = cv_leb(T); NEED(declared(T, k)); if (k > 0xFFFF) FAIL(CV_TOO_BIG); cold(T, op, k, 0, 0, 0, 0, FUNCREF); break; }
#endif
        case 0x3F: NEED(T->m->hasmem && cv_u8(T) == 0); cold(T, op, 0, 0, 0, 0, 0, I32); break;
        case 0x40: NEED(T->m->hasmem && cv_u8(T) == 0); cold(T, op, 0, 1, I32, 0, 0, I32); break;
        case 0x41: { int32_t v = cv_sleb(T); push(T, I32, T->c->dead ? AT_HOME : AT_CONST, (uint32_t)v); break; }
#if CV_I64
        case 0x42: case 0x44: case 0x43: {
            uint64_t v = 0; uint8_t t = op == 0x42 ? I64 : op == 0x43 ? F32 : F64;
            if (op == 0x42) v = cv_sleb64(T);
            else {
                if (!CV_FLOAT) FAIL(CV_UNSUPPORTED);
                for (i = 0; i < (op == 0x43 ? 4u : 8u); ++i) v |= (uint64_t)cv_u8(T) << 8 * i;
            }
            if (T->c->dead) push(T, t, AT_HOME, 0);
            else if (op == 0x43) push(T, t, AT_CONST, (uint32_t)v);
            else if ((uint64_t)(int64_t)(int32_t)v == v) push(T, t, AT_CONST, (uint32_t)v);
            else { U at = emit(T, 3, W(OP_LIT2, 0, 0, dst(T)), (uint32_t)v, (uint32_t)(v >> 32)); result(T, t, at); }
            break;
        }
#endif
        case 0xFC: {
            U sub = cv_leb(T);
#if CV_FLOAT
            if (sub < 8) { fn(T, 0x100 + sub, sub >> 1 & 1 ? F64 : F32, 1, sub >= 4 ? I64 : I32); break; }
#endif
            if (sub == 10) { NEED(T->m->hasmem && cv_u8(T) == 0 && cv_u8(T) == 0); cold(T, 10, 0, 3, I32, I32, I32, 0); break; }
            if (sub == 11) { NEED(T->m->hasmem && cv_u8(T) == 0); cold(T, 11, 0, 3, I32, I32, I32, 0); break; }
            if (!CV_REFS || sub > 17 || sub < 8) FAIL(sub <= 17 ? CV_UNSUPPORTED : CV_BAD_MODULE);
#if CV_REFS
            {
                uint32_t x = cv_leb(T), y = 0; uint8_t e = 0;
                if (sub == 8 || sub == 9) {
                    NEED(T->ndata >= 0 && x < (uint32_t)T->ndata);
                    if (sub == 8) NEED(T->m->hasmem && cv_u8(T) == 0);
                } else if (sub == 12 || sub == 13) {
                    NEED(x < T->m->nelems);
                    if (sub == 12) { y = cv_leb(T); e = table(T, (U)y); NEED(segment(T, (U)x) == e); }
                } else { e = table(T, (U)x); if (sub == 14) { y = cv_leb(T); NEED(table(T, (U)y) == e); } }
                if ((sub == 8 || sub == 9 || sub == 12 || sub == 13)) T->m->nsegs = 1;
                if (x > 0xFFFF || y > 0xFFFF) FAIL(CV_TOO_BIG);
                x |= y << 16;
                if (sub == 9 || sub == 13) cold(T, (uint8_t)sub, x, 0, 0, 0, 0, 0);
                else if (sub == 15) cold(T, 15, x, 2, e, I32, 0, I32);
                else if (sub == 16) cold(T, 16, x, 0, 0, 0, 0, I32);
                else cold(T, (uint8_t)sub, x, 3, I32, sub == 17 ? e : I32, I32, 0);
                break;
            }
#endif
        }
        default: FAIL((op >= 0xD0 && op <= 0xD2) || op == 0x25 || op == 0x26 || op == 0xFD ? CV_UNSUPPORTED : CV_BAD_MODULE);
        }
    }
    NEED(T->p == stop);
    *word(T, enter + 1) = WD(T->max, cv_canon(T, T->ftype) + 1);
}

/* ---- a module ---- */
/* No export before AT has its name. */
static void twice(Tr* T, U list, U at)
{
#if CV_CHECK
    U p = T->p, n;
    T->p = at; n = cv_leb(T) + (T->p - at);
    T->p = list; cv_leb(T);
    while (T->p < at) {
        U i = 0;
        while (i < n && CV_BYTE(T->base + T->p + i) == CV_BYTE(T->base + at + i)) ++i;
        NEED(i < n);
        cv_skip(T, cv_leb(T)); cv_u8(T); cv_leb(T);
    }
    T->p = p;
#else
    (void)T, (void)list, (void)at;
#endif
}

static void reftype(Tr* T) { uint8_t t = cv_u8(T); NEED(t == FUNCREF || t == EXTERNREF); if (!CV_REFS && t != FUNCREF) FAIL(CV_UNSUPPORTED); }
static void number(Tr* T, uint16_t* to, U n) { if (n > 0xFFFE) FAIL(CV_TOO_BIG); *to = (uint16_t)n; }
int cv_install(CvModule* m, const uint8_t* bytes, U len, CvTape* tape, void* work, U worklen)
{
    Tr tr, *T = &tr;
    U i, n, k, end;
    uint8_t seen = 0;
    int r;
    static const uint8_t magic[8] CV_ROM = {0, 'a', 's', 'm', 1, 0, 0, 0};
    memset(m, 0, sizeof *m);
    m->bytes = bytes; m->len = len; m->tape = tape; m->start = (CvPlace)~0u; m->pagelog = 16;
    cv_reader(T, m, NULL);
    T->s = work; T->room = worklen & ~7u; T->ndata = -1;
    if ((r = setjmp(T->fail))) { if (CV_WIDE && r == WIDER) goto wider; return r; }
    for (i = 0; i < 8; ++i) NEED(cv_u8(T) == CV_BYTE(magic + i));
    while (T->p < len) {
        static const uint8_t order[13] CV_ROM = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 10};
        uint8_t id = cv_u8(T), o;
        n = cv_leb(T); end = T->p; cv_skip(T, n); k = T->p; T->p = end; end = k;
        NEED(id < 13);
        if (id) { o = CV_BYTE(order + id); NEED(o > seen); seen = o; }
        if (!id) { T->end = end; name(T); T->end = len; T->p = end; continue; }
        if (id == 8) { Sig g; m->start = cv_leb(T); g = sig_of(T, (int32_t)cv_func_type(T, m->start)); NEED(!g.np && !g.nr && T->p == end); continue; }
        n = T->p; k = cv_leb(T);
        switch (id) {
        case 1: m->types = n; for (; k; --k) { NEED(cv_u8(T) == 0x60); for (i = cv_leb(T); i; --i) cv_valtype(T); for (i = cv_leb(T); i; --i) cv_valtype(T); } break;
        case 2:
            m->imports = n;
            for (; k; --k) {
                uint8_t kind; name(T); name(T); kind = cv_u8(T);
                NEED(kind < 4);
                if (kind == 0) { i = cv_leb(T); n = T->p; cv_type_at(T, i); T->p = n; number(T, &m->nimports, m->nimports + (U)1); }
                else if (kind == 3) { if (!CV_REFS) FAIL(CV_UNSUPPORTED); cv_valtype(T); NEED(cv_u8(T) < 2); number(T, &m->nimpglobals, m->nimpglobals + (U)1); }
                else if (kind == 2) { NEED(!m->hasmem); m->hasmem = m->impmem = 1; cv_limits(T, &m->mempages, &m->memmax, &m->pagelog); }
                else { uint32_t a, b; n = T->p; reftype(T); cv_limits(T, &a, &b, NULL); number(T, &m->nimptables, m->nimptables + (U)1); m->ntables = m->nimptables; }
            }
            break;
        case 3: m->funcs = n; number(T, &m->nfuncs, k); for (; k; --k) { i = cv_leb(T); n = T->p; cv_type_at(T, i); T->p = n; } break;
        case 4: m->tables = n; number(T, &m->ntables, m->ntables + k); for (; k; --k) { uint32_t a, b; reftype(T); cv_limits(T, &a, &b, NULL); } break;
        case 5: NEED(k + m->hasmem <= 1); if (k) { m->hasmem = 1; cv_limits(T, &m->mempages, &m->memmax, &m->pagelog); } break;
        case 6: m->globals = n; for (; k; --k) { uint8_t t = cv_valtype(T); NEED(cv_u8(T) < 2); cv_expr(T, t, NULL); number(T, &m->nglobals, m->nglobals + (U)1); number(T, &m->gslots, m->gslots + (U)width(t)); } break;
        case 7:
            m->exports = n;
            for (; k; --k) {
                uint8_t kind; n = T->p; name(T); kind = cv_u8(T); i = cv_leb(T); twice(T, m->exports, n);
                NEED(kind == 0 ? i < (U)m->nimports + m->nfuncs : kind == 1 ? i < m->ntables : kind == 2 ? i < m->hasmem : kind == 3 && i < (U)m->nglobals + m->nimpglobals);
            }
            break;
        case 9: m->elems = n; number(T, &m->nelems, k); for (; k; --k) { CvSeg g; for (cv_elem(T, &g); g.n; --g.n) cv_item(T, &g); } break;
        case 10: m->code = n; NEED(k == m->nfuncs); T->p = end; break;
        case 11: m->datas = n; NEED(T->ndata < 0 || k == (U)T->ndata); m->nsegs = (uint16_t)k; for (; k; --k) { CvSeg g; cv_data(T, &g); cv_skip(T, g.n); } break;
        case 12: T->ndata = (int32_t)k; break;
        }
        NEED(T->p == end);
    }
    NEED(T->ndata <= 0 || m->datas);
    NEED(m->code || !m->nfuncs);
    if (m->nfuncs) NEED(m->funcs);
    k = m->nsegs; m->nsegs = 0; /* set by the code that keeps or drops them */
    T->ndata = T->ndata < 0 ? -1 : (int32_t)k;
    /* The tape: a word a function, where it is; the way back to another instance; imports; functions. */
    tape->n = 0;
    n = (U)m->nimports + m->nfuncs;
    for (i = 0; i < n || i < 1; ++i) put1(T, 0, 15);
    if (CV_LINKS && n) { put1(T, OP_SEG, 0); put1(T, (uint32_t)CV_BACK << 8 | OP_HOST, 0); }
    for (i = 0; i < m->nimports; ++i) {
        U t = cv_func_type(T, i), w = 0, z = 0; Sig g = sig_of(T, (int32_t)t);
        for (k = 0; k < g.np; ++k) w += width(CV_BYTE(bytes + g.params + k));
        for (k = 0; k < g.nr; ++k) z += width(sig_res(T, &g, (int32_t)t, k));
        if (w > 255 || z > 255) FAIL(CV_TOO_BIG);
        pad(T, 3);
        define(T, i);
        put1(T, WH(OP_ENTER, w, 0), 0); put1(T, WD(w > z ? w : z, cv_canon(T, t) + 1), 15);
        put1(T, OP_SEG, 0); put1(T, WX(OP_HOST, i), 0);
        put1(T, OP_SEG, 0); put1(T, WH(OP_RET, z, 0), 0);
    }
    if (m->nfuncs) {
        T->p = m->code; cv_leb(T);
        for (T->func = 0; T->func < m->nfuncs; ++T->func) {
            n = cv_leb(T); NEED(n <= len - T->p);
            T->body = T->p; T->end = T->p + n;
            T->wide = 0;
            pad(T, 3);
            define(T, m->nimports + T->func);
            T->from = T->t->n;
        again:
            cv_body(T, m->nimports + T->func);
            T->p = T->end; T->end = len;
        }
    }
    if (m->nsegs) number(T, &m->nsegs, m->nelems + (U)(T->ndata < 0 ? 0 : T->ndata));
    if (!tape->words)
        for (i = 0; i < tape->nlines; ++i)
            if (tape->lines[i].dirty) { if (tape->io(tape->ctx, tape->lines[i].tag, tape->lines + i, 1)) return CV_IO; tape->lines[i].dirty = 0; }
    return CV_OK;
wider: /* what was made of the function is taken back, with the calls that wait for others */
    for (i = 0; i < (U)m->nimports + m->nfuncs; ++i) {
        uint32_t e = *word(T, i);
        while (!(e >> 31) && e >= T->from) e = *word(T, (U)e);
        *word(T, i) = e;
    }
    T->t->n = T->from; T->p = T->body; T->wide = 1; T->seg = 0;
    goto again;
}

CvPlace cv_entry(const CvModule* m, CvPlace f) { return (CvPlace)(cv_word(m->tape, f, NULL) & 0x7FFFFFFFu); }
