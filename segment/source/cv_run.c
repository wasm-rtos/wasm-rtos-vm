/* The loop. */
#include "cv.h"
#include <string.h>
#define CV_WIDE_OPS (!CV_SMALL || CV_REFS)

/* What an operation computes, once, for every form of it. */
static inline uint32_t rotl32(uint32_t x, uint32_t n) { return n &= 31, x << n | x >> (-n & 31); }
static uint32_t clz32(uint32_t x) {
#if defined(__has_builtin)
#if __has_builtin(__builtin_clzl)
    return x ? (uint32_t)__builtin_clzl(x) - (sizeof(long) * 8 - 32) : 32;
#endif
#endif
    uint32_t n = 32; while (x) x >>= 1, --n; return n;
}
static uint32_t pop32(uint32_t x) { uint32_t n = 0; while (x) x &= x - 1, ++n; return n; }
#if defined(__GNUC__) /* K is a constant at each use: only its case is left */
__attribute__((always_inline))
#endif
static inline uint32_t alu(unsigned k, uint32_t x, uint32_t y)
{
    switch (k) {
    case K_ADD: return x + y;
    case K_SUB: return x - y;
    case K_MUL: return x * y;
    case K_AND: return x & y;
    case K_OR: return x | y;
    case K_XOR: return x ^ y;
    case K_SHL: return x << (y & 31);
    case K_SHRS: return (uint32_t)((int32_t)x >> (y & 31));
    case K_SHRU: return x >> (y & 31);
    case K_ROTL: return rotl32(x, y);
    case K_ROTR: return rotl32(x, -y);
    case K_CLZ: return clz32(x);
    case K_CTZ: return x ? 31 - clz32(x & -x) : 32;
    case K_POPCNT: return pop32(x);
    case K_EXT8: return (uint32_t)(int32_t)(int8_t)x;
    case K_EXT16: return (uint32_t)(int32_t)(int16_t)x;
    case K_EQ: return x == y;
    case K_NE: return x != y;
    case K_LTS: return (int32_t)x < (int32_t)y;
    case K_GES: return (int32_t)x >= (int32_t)y;
    case K_LTU: return x < y;
    case K_GEU: return x >= y;
    case K_GTS: return (int32_t)x > (int32_t)y;
    case K_LES: return (int32_t)x <= (int32_t)y;
    case K_GTU: return x > y;
    case K_LEU: return x <= y;
    case K_DIVS: return (uint32_t)((int32_t)x / (int32_t)y);
    case K_DIVU: return x / y;
    case K_REMS: return y == ~0u ? 0 : (uint32_t)((int32_t)x % (int32_t)y);
    case K_REMU: return x % y;
    default: return y;
    }
}
#if CV_I64
uint64_t cv_alu64(unsigned k, uint64_t x, uint64_t y);
int cv_fn(uint32_t op, uint32_t* d, const uint32_t* a, const uint32_t* b);
#endif

/* Whether the segment ends with this operation. */
int cv_ends(uint8_t op) { return op == OP_IF_ZERO || op == OP_IF_NONZERO || op == OP_PORT || (op >= OP_SEG && op != OP_NOP && op <= OP_TRAP) || (op & 128 && (op & 31) >= K_EQ && (op & 31) <= K_LEU && op < OP_ALU2); }

/* Gives back what was paid from the operation at AT on: to END, or to the end of the segment. */
static void unpay(CvFiber* f, CvPlace at)
{
    CvTape* t = f->in->m->tape;
    int in_window = f->rest != 0;
    CvPlace sum = 0, end = f->pos, p = at;
    while (!in_window || p < end) {
        int c = cv_cost(t, p, NULL);
        if (c < 15) {
            sum = (CvPlace)(sum + c);
            if (!in_window && cv_ends((uint8_t)cv_word(t, p, NULL))) break;
        }
        ++p;
    }
    f->rest = (CvPlace)(f->rest + sum);
    f->bank += sum;
    f->pos = at;
}

/* The following real move remains independently enterable after any grant.
   Its source is the intermediate slot. A short slice never borrows a unit. */
static uint32_t load_only(uint32_t w, uint32_t move)
{
    return (w & 0x00FFFF00u) | ((move & 0x00FF0000u) << 8) | (OP_LD + (uint8_t)w - OP_LOAD_WRITE);
}
int cv_where(const CvFiber* f, CvWhere* o)
{
    const CvModule* m = f->in->m;
    CvTape* t = m->tape;
    CvPlace at = f->pos, lo = 0, hi = (CvPlace)(m->nimports + m->nfuncs);
    uint32_t w;
    while (hi - lo > 1) { CvPlace k = lo + (hi - lo) / 2; if (cv_entry(m, k) <= at) lo = k; else hi = k; }
    if (lo < m->nimports) return CV_UNSUPPORTED; /* on its way to the host */
    o->fn = lo, o->into = 0;
    if (at == cv_entry(m, lo)) at += 2; /* called, not begun */
    else if (f->rest) --at; /* its segment is entered: a SEG here is the next one's */
    for (;; --at) { /* a segment is short: so is this */
        int c = cv_cost(t, at, NULL);
        if (c == 15) continue;
        w = cv_word(t, at, NULL);
        if ((w & 255) == OP_SEG) break;
        if (at != f->pos && (w & 255) != OP_NOP) ++o->into;
    }
    if (!(w >> CV_SEG_AT)) return CV_UNSUPPORTED;
    o->pc = w >> CV_SEG_AT;
    o->words = f->pos > at ? (uint32_t)(f->pos - at) : 0;
    return CV_OK;
}
/* Goes on at pos: CV_OK with the rest of the segment paid; WINDOW + the words that fit, copied to w; or a stop. */
enum { WINDOW = 256 };
static int step(CvFiber* f, uint32_t* w)
{
    CvTape* t = f->in->m->tape;
    unsigned n = 0;
    CvPlace at = f->pos, rest = f->rest;
    uint32_t fuel = f->bank;
    const uint32_t* from;
    const uint8_t* costs;
    /* One line at a time: no operation crosses to the next. Waited for before anything is paid: a wait is where nothing is owed. */
    if (t->words) from = t->words + at, costs = t->costs + at / CV_LINE * (CV_LINE / 2);
    else {
        int r = 0;
        CvLine* l = cv_line(t, at, 0, &r);
        if (!l) return r;
        from = l->w + at % CV_LINE, costs = l->c;
    }
    if (fuel >= rest) {
        f->bank = fuel - rest;
        f->rest = 0;
        return CV_OK;
    }
    /* One price byte covers two adjacent slots. If both fit their order and
       endpoints cannot affect the prefix length. Constants/immediates cost zero. */
    static const uint8_t price[256] CV_ROM = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,14,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,0};
    for (unsigned k = at % CV_LINE; k < CV_LINE; ++k) {
        if (!(k & 1) && fuel >= CV_BYTE(price + costs[k / 2])) {
            fuel -= CV_BYTE(price + costs[k / 2]);
            w[n] = from[n]; w[n + 1] = from[n + 1];
            n += 2; ++k; continue;
        }
        uint8_t c = (uint8_t)(costs[k / 2] >> (k & 1) * 4 & 15);
        if (c != 15) {
            if (c > fuel) break;
            fuel -= c;
        }
        w[n] = from[n];
        ++n;
    }
    if (!n) return CV_FUEL;
    /* Do not expand each load in a copied prefix. Only the last one may
       lose its receipt, because the two words are adjacent in one line. */
    { unsigned k = (unsigned)(at % CV_LINE) + n - 1;
      uint32_t last = w[n - 1];
      if ((uint8_t)last >= OP_LOAD_WRITE && (uint8_t)last <= OP_LOAD_WRITE + 4 &&
          (costs[k / 2] >> ((k & 1) * 4) & 15) != 15)
          w[n - 1] = load_only(last, from[n]);
    }
    w[n] = OP_EDGE;
    f->rest = (CvPlace)(rest - (f->bank - fuel));
    f->bank = fuel;
    f->pos = (CvPlace)(at + n);
    return WINDOW + (int)n;
}

/* An access outside the block at hand: makes it, and leaves the block for the next ones. */
int cv_access(CvMemory* m, uint32_t addr, uint32_t off, unsigned size, int write, uint32_t* v, CvBlock* b)
{
    uint32_t ea = addr + off;
    uint8_t* q = (uint8_t*)v;
    if (ea < addr || m->len < size || ea > m->len - size) return CV_TRAP_MEMORY;
    if (!m->page) { b->at = m->at; b->lo = 0; b->len = m->len; }
    else {
        /* The block with the last byte first: a wait comes before any effect. */
        int r;
        if ((r = m->page(m->ctx, ea + size - 1, write, &b->at, &b->lo, &b->len)) ||
            (r = m->page(m->ctx, ea, write, &b->at, &b->lo, &b->len))) return r;
    }
    for (unsigned i = 0; i < size; ++i, ++ea) {
        if (ea - b->lo >= b->len) { int r = m->page(m->ctx, ea, write, &b->at, &b->lo, &b->len); if (r) return r; }
        if (write) b->at[ea - b->lo] = q[i]; else q[i] = b->at[ea - b->lo];
    }
    return 0;
}

#define FOR_BIN(X, F) \
    X(ADD, F) X(SUB, F) X(MUL, F) X(AND, F) X(OR, F) X(XOR, F) X(SHL, F) X(SHRS, F) X(SHRU, F) X(ROTL, F) X(ROTR, F) X(Y, F)
#define FOR_UN(X, F) X(CLZ, F) X(CTZ, F) X(POPCNT, F) X(EXT8, F) X(EXT16, F)
#define FOR_CMP(X, F) X(EQ, F) X(NE, F) X(LTS, F) X(GES, F) X(LTU, F) X(GEU, F) X(GTS, F) X(LES, F) X(GTU, F) X(LEU, F)
#define FOR_DIV(X, F) X(DIVS, F) X(DIVU, F) X(REMS, F) X(REMU, F)

int cv_loop(CvFiber* f, uint32_t grant, uint32_t* window)
{
    CvInstance* in;
    CvTape* t;
    const uint32_t* ip;
    uintptr_t org;              /* org + 4 * ordinal: its word, in the window at hand */
    CvPlace lo, span;           /* the window's ordinals */
    uint32_t w, x, y, fuel, *fp, *rp;
    uint8_t* mem; uint32_t mlo, mtop; /* the block of memory at hand; mtop: addresses good for 4 bytes */
#if CV_UNROLL
    uint32_t top;               /* mtop when memory is one block; 0: every access looks at the block */
#define TOP(V) (top = (V))
#else
#define TOP(V) (void)0
#endif
    int r;
#if CV_LINES
    int lined;
#define LINED lined
#else
#define LINED 0
#endif
#define A (w >> 8 & 255)
#define B (w >> 16 & 255)
#define C (w >> 24)
#define SB ((uint32_t)(int32_t)(int8_t)(w >> 16))
/* In a build without paging the block starts at 0. */
#define MLO (CV_PAGED ? mlo : 0)
#define BLOCK(at_, lo_, len_) (mem = (at_), mlo = (lo_), mtop = (len_) > 3 ? (len_) - 3 : 0, TOP(CV_PAGED && in->mem && in->mem->page && !in->mem->resident_pin ? 0 : mtop))
#define HOLD_MEMORY() do { \
    if (in->mem && in->mem->resident_pin && in->mem->resident_at) \
        BLOCK(in->mem->resident_at, in->mem->resident_lo, in->mem->resident_len); \
    else if (!in->mem || in->mem->page) BLOCK(NULL, 0, 0); \
    else BLOCK(in->mem->at, 0, in->mem->len); \
} while (0)
/* The fiber as others see it. */
#define SAVE() (f->fp = (uint16_t)(fp - f->v), f->rp = (uint16_t)(rp - f->v), f->bank = fuel)
#define AT(P) ((CvPlace)(((uintptr_t)(P) - org) >> 2))
#define VIEW(ORD) do { \
        if (!LINED) org = (uintptr_t)t->words; \
        else { r = 0; CvLine* l_ = cv_line(t, (ORD), 0, &r); if (!l_) { f->pos = (ORD); goto stop; } \
               lo = (CvPlace)(l_->tag * CV_LINE); org = (uintptr_t)l_->w - (uintptr_t)lo * 4u; span = CV_LINE; } } while (0)
#define GOTO(ORD) do { CvPlace o_ = (CvPlace)(ORD); if (LINED && (CvPlace)(o_ - lo) >= span) VIEW(o_); ip = (const uint32_t*)(org + (uintptr_t)o_ * 4u); } while (0)
/* A stop asked for (another thread, an interrupt) comes before anything is paid. */
#define POLL(ORD) do { if (f->requested) { f->pos = (ORD); r = CV_YIELD; goto stop; } } while (0)
/* Into the segment at ip: its cost is paid here, or what fits is run. */
#define SEG_POLL() do { if (f->requested && w >> CV_SEG_AT) { f->pos = AT(ip - 1); r = CV_YIELD; goto stop; } } while (0)
#define SEG_PAY() do { x = w >> 8 & CV_SEG_COST; if (fuel < x) goto short_of; fuel -= x; } while (0)
#define ENTER_SEG() do { w = *ip++; SEG_POLL(); SEG_PAY(); } while (0)
#if CV_REFS
#define OWN(TB) && (TB)->owner == in->id
#else
#define OWN(TB)
#endif
#define TRAP(CODE) do { r = (CODE); goto trap; } while (0)
#if CV_LABELS
#define OP(name) L_##name
#define NEXT() do { w = *ip++; goto *labels[w & 255]; } while (0)
#define LABEL(K, F) [K_##K + F] = &&L_##K##_##F,
#define LABELB(K, F) [K_##K + F + F_BR] = &&L_B##K##_##F,
    static const void* const labels[256] = {
        [0 ... 255] = &&L_bad,
        FOR_BIN(LABEL, 0) FOR_BIN(LABEL, 32) FOR_BIN(LABEL, 64) FOR_UN(LABEL, 0) FOR_CMP(LABEL, 0) FOR_CMP(LABEL, 32) FOR_CMP(LABEL, 64)
        FOR_DIV(LABEL, 0) FOR_DIV(LABEL, 32) FOR_DIV(LABEL, 64) FOR_CMP(LABELB, 0) FOR_CMP(LABELB, 32) FOR_CMP(LABELB, 64)
        [OP_MASK8] = &&L_OP_MASK8, [OP_EXTU8] = &&L_OP_EXTU8, [OP_EXTU16] = &&L_OP_EXTU16,
        [OP_IF_ZERO] = &&L_OP_IF_ZERO, [OP_IF_NONZERO] = &&L_OP_IF_NONZERO,
        [OP_LOAD_WRITE] = &&L_WLD, [OP_LOAD_WRITE+1] = &&L_WLDS8, [OP_LOAD_WRITE+2] = &&L_WLDU8,
        [OP_LOAD_WRITE+3] = &&L_WLDS16, [OP_LOAD_WRITE+4] = &&L_WLDU16,
        [OP_SEG] = &&L_OP_SEG, [OP_NOP] = &&L_OP_NOP, [OP_JMP] = &&L_OP_JMP, [OP_BRTAB] = &&L_OP_BRTAB, [OP_CALL] = &&L_OP_CALL,
        [OP_CALLI] = &&L_OP_CALLI, [OP_ENTER] = &&L_OP_ENTER, [OP_RET] = &&L_OP_RET, [OP_HOST] = &&L_OP_HOST, [OP_TRAP] = &&L_OP_TRAP,
        [OP_EDGE] = &&L_OP_EDGE,
#if CV_PARTS
        [OP_PORT] = &&L_OP_PORT,
#endif
        [OP_GGET] = &&L_OP_GGET, [OP_GSET] = &&L_OP_GSET, [OP_SEL] = &&L_OP_SEL, [OP_COLD] = &&L_OP_COLD, 
#if CV_WIDE_OPS
        [OP_FAR ... OP_FAR + (CV_REFS ? 7 : 3)] = &&L_far_slot,
#endif
       
        [OP_LD] = &&L_OP_LD, [OP_LD8S] = &&L_OP_LD8S, [OP_LD8U] = &&L_OP_LD8U, [OP_LD16S] = &&L_OP_LD16S, [OP_LD16U] = &&L_OP_LD16U,
        [OP_ST] = &&L_OP_ST, [OP_ST8] = &&L_OP_ST8, [OP_ST16] = &&L_OP_ST16, [OP_LDF ... OP_LDF + 7] = &&L_far,
#if CV_I64
        [OP_FN] = &&L_OP_FN, [OP_MOV2] = &&L_OP_MOV2, [OP_GGET2] = &&L_OP_GGET2, [OP_GSET2] = &&L_OP_GSET2, [OP_SEL2] = &&L_OP_SEL2,
        [OP_LIT2] = &&L_OP_LIT2, [OP_MEMX] = &&L_OP_MEMX, [OP_ALU2 ... OP_ALU2 + 31] = &&L_alu2,
#endif
    };
#else
#define OP(name) case name
#define NEXT() goto next
#endif

    if (f->status >= CV_DONE) return f->status;
    f->bank += grant;
again: /* what the loop holds, of the fiber and the instance it is in */
    in = f->in;
    t = in->m->tape;
#if CV_LINES
    lined = !t->words;
#endif
    fp = f->v + f->fp;
    rp = f->v + f->rp;
    HOLD_MEMORY();
    lo = 0, span = 0;
    fuel = f->bank;
    POLL(f->pos);
    if (f->rest) goto resume;
    VIEW(f->pos); GOTO(f->pos); /* nothing owed: into another instance or back is a jump */
    NEXT();

short_of:
    f->bank = fuel;
    f->rest = (CvPlace)(w >> 8 & CV_SEG_COST);
    f->pos = AT(ip);
resume:
    r = step(f, window);
    fuel = f->bank;
    if (r == CV_OK) { VIEW(f->pos); GOTO(f->pos); }
    else if (r >= WINDOW) { ip = window; org = (uintptr_t)window - (uintptr_t)(CvPlace)(f->pos - (r - WINDOW)) * 4u; }
    else goto stop;
    NEXT();

#if !CV_LABELS
next:
    w = *ip++;
    switch (w & 255) {
#endif
#if CV_UNROLL
#define Y_0 fp[B]
#define Y_32 SB
#define Y_64 (*ip++)
#if CV_LABELS
#define SPEC(K,F) L_##K##_##F
#define SPECB(K,F) L_B##K##_##F
#else
#define SPEC(K,F) case K_##K + F
#define SPECB(K,F) case K_##K + F + F_BR
#endif
#define BIN(K, F) SPEC(K,F): { uint32_t x_ = fp[A], y_ = Y_##F; fp[C] = alu(K_##K, x_, y_); NEXT(); }
#define UN(K, F) SPEC(K,F): fp[C] = alu(K_##K, fp[A], 0); NEXT();
#define CMPB(K, F) SPECB(K,F): { uint32_t x_ = fp[A], y_ = Y_##F; if (alu(K_##K, x_, y_)) goto taken; ++ip; ENTER_SEG(); NEXT(); }
    FOR_BIN(BIN, 0) FOR_BIN(BIN, 32) FOR_BIN(BIN, 64) FOR_UN(UN, 0) FOR_CMP(BIN, 0) FOR_CMP(BIN, 32) FOR_CMP(BIN, 64)
    FOR_CMP(CMPB, 0) FOR_CMP(CMPB, 32) FOR_CMP(CMPB, 64)
#define DIV(K, F) SPEC(K,F):
    FOR_DIV(DIV, 0) FOR_DIV(DIV, 32) FOR_DIV(DIV, 64)
#else
#if CV_LABELS
    L_bad:
#else
    default:
#endif
#endif
    {   /* any form, decoded */
        unsigned k = w & 31;
        y = w & F_LIT ? *ip++ : w & F_IMM ? SB : fp[B];
        x = fp[A];
        if (k >= K_DIVS && (!y || (k == K_DIVS && x == 0x80000000u && y == ~0u))) {
            if (w & F_LIT) --ip;
            --ip;
            TRAP(y ? CV_TRAP_OVERFLOW : CV_TRAP_DIV0);
        }
        x = alu(k, x, y);
        if (w & F_BR) { if (x) goto taken; ++ip; ENTER_SEG(); }
        else fp[C] = x;
        NEXT();
    }
#if CV_UNROLL
    #if CV_LABELS
    L_bad:
#else
    default:
#endif
    r = CV_BAD_MODULE; goto stop;
#endif

    OP(OP_MASK8): fp[C] = fp[A] & B; NEXT();
    OP(OP_EXTU8): fp[C] = (uint8_t)fp[A]; NEXT();
    OP(OP_EXTU16): fp[C] = (uint16_t)fp[A]; NEXT();
    OP(OP_IF_ZERO): if (!fp[w >> 8 & 15]) { GOTO(w >> 12); } ENTER_SEG(); NEXT();
    OP(OP_IF_NONZERO): if (fp[w >> 8 & 15]) { GOTO(w >> 12); } ENTER_SEG(); NEXT();
    taken: w = *ip;
    OP(OP_JMP): GOTO(w >> 8); ENTER_SEG(); NEXT();
    OP(OP_SEG): SEG_POLL(); SEG_PAY(); NEXT();
    OP(OP_NOP): ip += A; NEXT();
    OP(OP_EDGE):
        --ip;
        x = AT(ip);
        if (f->rest) { f->bank = fuel; f->pos = (CvPlace)x; goto resume; }
        GOTO(x);
        NEXT();
    OP(OP_BRTAB): x = fp[A]; y = w >> 16; GOTO(AT(ip) + (x < y ? x : y)); NEXT();
    OP(OP_CALLI): {
        const CvTable* tb = in->tables[*ip >> 12];
        x = fp[A];
        if (x < tb->len && (y = tb->at[x]) >> 20 == w >> 16 OWN(tb)) { x = y & 0xFFFFF; y = *ip & 4095; goto call; }
        SAVE(), f->pos = AT(ip);
        if ((r = cv_calli(f, x, w >> 16, *ip))) goto stop;
        goto again;
    }
    OP(OP_CALL):
        y = w >> 8;
        x = *ip;
    call:
        *--rp = (uint32_t)AT(ip + 1) << 12 | y;
        fp += y;
        GOTO(x);
        NEXT();
    OP(OP_ENTER): {
        POLL(AT(ip - 1));
        uint32_t* z = fp + A;
        y = *ip++ & 0xFFFF;
        if (y + CV_SPARE > (uint32_t)(rp - fp)) { ip -= 2; TRAP(CV_TRAP_STACK); }
        for (x = w >> 16; x; --x) *z++ = 0;
        ENTER_SEG();
        NEXT();
    }
    OP(OP_RET): {
        uint32_t *s = fp + (w >> 16), *d = fp;
        for (x = A; x; --x) *d++ = *s++;
        if (rp == f->v + f->cap) { f->pos = AT(ip); r = CV_DONE; goto stop; }
        w = *rp++;
        fp -= w & 4095;
        GOTO(w >> 12);
        ENTER_SEG();
        NEXT();
    }
    OP(OP_HOST): /* to the host or another instance, or back from it */
        SAVE(), f->pos = AT(ip);
        if ((r = cv_out(f, w >> 8))) { fuel = f->bank; goto stop; }
        goto again;
#if CV_PARTS
    OP(OP_PORT): {
        const CvPort* p;
        y = w >> 8;
        x = *ip++;
        w = in->links ? in->links[x] : 0;
        SAVE();
        if (w >> 30 == 1) { /* by a port */
            p = in->ports + (w >> 8 & 0xFFFF);
            if (p->native) r = p->native[w & 255](f, p->self, fp + y);
            else { cv_cross(f, p->refs[w & 255], (uint32_t)AT(ip) << 12 | y); goto again; }
        } else if (w) { cv_cross(f, w, (uint32_t)AT(ip) << 12 | y); goto again; }
        else r = in->host ? in->host(in->ctx, x, fp + y) : CV_TRAP_HOST;
        fuel = f->bank;
        HOLD_MEMORY();
        if (r) {
            if (r == CV_YIELD) { f->pos = AT(ip); goto stop; }
            ip -= 2;
            if (r == CV_WAIT || r == CV_FUEL) goto wait;
            goto trap;
        }
        if (LINED) { x = AT(ip); span = 0; GOTO(x); } /* it may have read other lines */
        ENTER_SEG();
        NEXT();
    }
#endif
    OP(OP_TRAP): --ip; TRAP(CV_TRAP_UNREACHABLE);
#if CV_UNROLL
#if CV_LABELS
#define WLD_CASE(NAME,N) L_##NAME
#else
#define WLD_CASE(NAME,N) case OP_LOAD_WRITE + N
#endif
#define WRITE_LOAD(NAME,TYPE,N) WLD_CASE(NAME,N): { uint32_t addr = fp[A] + B; TYPE value; if (addr < B || addr - MLO >= top) goto unfold_load;         memcpy(&value,mem + (addr - MLO),sizeof value); fp[C] = (uint32_t)(int32_t)value; ++ip; NEXT(); }
    WRITE_LOAD(WLD,uint32_t,0) WRITE_LOAD(WLDS8,int8_t,1) WRITE_LOAD(WLDU8,uint8_t,2)
    WRITE_LOAD(WLDS16,int16_t,3) WRITE_LOAD(WLDU16,uint16_t,4)
    unfold_load:
#else
    case OP_LOAD_WRITE: case OP_LOAD_WRITE + 1: case OP_LOAD_WRITE + 2: case OP_LOAD_WRITE + 3: case OP_LOAD_WRITE + 4:
#endif
        w = load_only(w,*ip); y = B; goto access;
    OP(OP_GGET): fp[C] = in->globals[w >> 8 & 0xFFFF]; NEXT();
    OP(OP_GSET): in->globals[w >> 8 & 0xFFFF] = fp[C]; NEXT();
    OP(OP_SEL): fp[C] = fp[*ip++] ? fp[A] : fp[B]; NEXT();
    OP(OP_COLD):
        r = cv_cold(f, B, fp + (A | C << 8), *ip++);
        if (r) ip -= 2;
        HOLD_MEMORY();
        if (LINED && !f->rest) { y = (uint32_t)r; x = AT(ip); span = 0; GOTO(x); r = (int)y; } /* it may have read other lines */
        if (r == CV_WAIT || r == CV_YIELD) goto wait;
        if (r) goto trap;
        NEXT();
#if CV_WIDE_OPS
#if CV_LABELS
    L_far_slot:
#else
    case OP_FAR: case OP_FAR + 1: case OP_FAR + 2: case OP_FAR + 3:
#if CV_REFS
    case OP_FAR + 4: case OP_FAR + 5: case OP_FAR + 6: case OP_FAR + 7:
#endif
#endif
    {
        uint32_t *g = fp + (w >> 8 & 0xFFFF), *n = fp + C;
#if CV_REFS
        if (w & 4) g = in->far[w >> 8 & 0xFFFF];
#endif
        if (w & 1) { uint32_t* s = n; n = g, g = s; }
        x = g[0];
        if (w & 2) n[1] = g[1];
        n[0] = x;
        NEXT();
    }
#endif

#if CV_UNROLL
#define ADDR() uint32_t x_ = fp[A] + B; if (x_ < B || x_ - MLO >= top) goto access_near; x_ -= MLO
#define LOAD(NAME, TYPE) OP(NAME): { TYPE v_; ADDR(); memcpy(&v_, mem + x_, sizeof v_); fp[C] = (uint32_t)(int32_t)v_; NEXT(); }
#define STORE(NAME, TYPE) OP(NAME): { TYPE v_; ADDR(); v_ = (TYPE)fp[C]; memcpy(mem + x_, &v_, sizeof v_); NEXT(); }
    LOAD(OP_LD, uint32_t) LOAD(OP_LD8S, int8_t) LOAD(OP_LD8U, uint8_t) LOAD(OP_LD16S, int16_t) LOAD(OP_LD16U, uint16_t)
    STORE(OP_ST, uint32_t) STORE(OP_ST8, uint8_t) STORE(OP_ST16, uint16_t)
#if CV_LABELS
    L_far:
#else
    case OP_LDF: case OP_LDF + 1: case OP_LDF + 2: case OP_LDF + 3:
    case OP_LDF + 4: case OP_LDF + 5: case OP_LDF + 6: case OP_LDF + 7:
#endif
    y = *ip++; goto access;
    access_near: y = B;
#else
#if CV_LABELS
    L_far: L_OP_LD: L_OP_LD8S: L_OP_LD8U: L_OP_LD16S: L_OP_LD16U: L_OP_ST: L_OP_ST8: L_OP_ST16:
#else
    case OP_LD: case OP_LD8S: case OP_LD8U: case OP_LD16S: case OP_LD16U: case OP_ST: case OP_ST8: case OP_ST16:
    case OP_LDF: case OP_LDF + 1: case OP_LDF + 2: case OP_LDF + 3: case OP_LDF + 4: case OP_LDF + 5: case OP_LDF + 6: case OP_LDF + 7:
#endif
        y = w & 8 ? *ip++ : B;
#endif
    access:
    {   /* any access of up to 4 bytes: at y above fp[A] */
        static const uint8_t size[8] CV_ROM = {4, 1, 1, 2, 2, 4, 1, 2};
        unsigned k = w & 7, n = CV_BYTE(size + k);
        uint32_t* d = fp + C;
        x = fp[A] + y;
        if (x >= y && x - MLO < mtop) {
            uint8_t* at = mem + (x - MLO);
            if (k >= 5) memcpy(at, d, n);
            else { x = 0; memcpy(&x, at, n); *d = k == 1 ? (uint32_t)(int32_t)(int8_t)x : k == 3 ? (uint32_t)(int32_t)(int16_t)x : x; }
        } else {
            CvBlock b = {mem, mlo, mtop ? mtop + 3 : 0};
            uint32_t v = k >= 5 ? *d : 0;
            r = cv_access(in->mem, x - y, y, n, k >= 5, &v, &b);
            BLOCK(b.at, b.lo, b.len);
            if (r) { ip -= w & 8 ? 2 : 1; if (r == CV_WAIT) goto wait; goto trap; }
            if (k < 5) *d = k == 1 ? (uint32_t)(int32_t)(int8_t)v : k == 3 ? (uint32_t)(int32_t)(int16_t)v : v;
        }
        NEXT();
    }
#if CV_I64
#define GET2(P) ((uint64_t)(P)[1] << 32 | (P)[0])
#define PUT2(P, V) do { uint64_t v_ = (V); uint32_t* p_ = (P); p_[0] = (uint32_t)v_, p_[1] = (uint32_t)(v_ >> 32); } while (0)
    OP(OP_MOV2): x = fp[A], y = fp[A + 1], fp[C] = x, fp[C + 1] = y; NEXT();
    OP(OP_LIT2): fp[C] = ip[0], fp[C + 1] = ip[1], ip += 2; NEXT();
    OP(OP_GGET2): { uint32_t* g = in->globals + (w >> 8 & 0xFFFF); fp[C] = g[0], fp[C + 1] = g[1]; NEXT(); }
    OP(OP_GSET2): { uint32_t* g = in->globals + (w >> 8 & 0xFFFF); g[0] = fp[C], g[1] = fp[C + 1]; NEXT(); }
    OP(OP_SEL2): { uint32_t* s = fp + (fp[*ip++] ? A : B); x = s[0], y = s[1], fp[C] = x, fp[C + 1] = y; NEXT(); }
    OP(OP_FN): r = cv_fn(*ip++, fp + C, fp + A, fp + B); if (r) { ip -= 2; goto trap; } NEXT();
    OP(OP_MEMX): {
        unsigned k = B, st = k >= 0x36, n = k == 0x30 || k == 0x31 || k == 0x3C ? 1 : k == 0x32 || k == 0x33 || k == 0x3D ? 2
                                            : k == 0x34 || k == 0x35 || k == 0x3E ? 4 : 8;
        uint32_t v[2] = {0, 0}, *d = fp + C;
        CvBlock b;
        y = *ip++;
        x = fp[A] + y;
        if (st) v[0] = d[0], v[1] = d[1];
        if (x >= y && x - MLO < mtop && n <= 4) { if (st) memcpy(mem + (x - MLO), v, n); else memcpy(v, mem + (x - MLO), n); }
        else if (in->mem->at && x >= y && in->mem->len >= n && x <= in->mem->len - n) { if (st) memcpy(in->mem->at + x, v, n); else memcpy(v, in->mem->at + x, n); }
        else {
            b = (CvBlock){mem, mlo, mtop ? mtop + 3 : 0};
            r = cv_access(in->mem, x - y, y, n, (int)st, v, &b);
            BLOCK(b.at, b.lo, b.len);
            if (r) { ip -= 2; if (r == CV_WAIT) goto wait; goto trap; }
        }
        if (!st) {
            if (k == 0x30) v[0] = (uint32_t)(int32_t)(int8_t)v[0];
            if (k == 0x32) v[0] = (uint32_t)(int32_t)(int16_t)v[0];
            if (k == 0x30 || k == 0x32 || k == 0x34) v[1] = (uint32_t)((int32_t)v[0] >> 31);
            d[0] = v[0], d[1] = v[1];
        }
        NEXT();
    }
#if CV_LABELS
    L_alu2:
#else
    case OP_ALU2: case OP_ALU2 + 1: case OP_ALU2 + 2: case OP_ALU2 + 3: case OP_ALU2 + 4: case OP_ALU2 + 5: case OP_ALU2 + 6:
    case OP_ALU2 + 7: case OP_ALU2 + 8: case OP_ALU2 + 9: case OP_ALU2 + 10: case OP_ALU2 + 11: case OP_ALU2 + 12: case OP_ALU2 + 13:
    case OP_ALU2 + 14: case OP_ALU2 + 15: case OP_ALU2 + 16: case OP_ALU2 + 17: case OP_ALU2 + 18: case OP_ALU2 + 19: case OP_ALU2 + 20:
    case OP_ALU2 + 21: case OP_ALU2 + 22: case OP_ALU2 + 23: case OP_ALU2 + 24: case OP_ALU2 + 25: case OP_ALU2 + 27: case OP_ALU2 + 28:
    case OP_ALU2 + 29: case OP_ALU2 + 30: case OP_ALU2 + 31:
#endif
    {
        unsigned k = w & 31;
        uint64_t a = GET2(fp + A), b = GET2(fp + B);
        if (k >= K_DIVS && (!b || (k == K_DIVS && a == (uint64_t)1 << 63 && b == ~(uint64_t)0))) { --ip; TRAP(b ? CV_TRAP_OVERFLOW : CV_TRAP_DIV0); }
        a = cv_alu64(k, a, b);
        if (k >= K_EQ && k <= K_LEU) fp[C] = (uint32_t)a; else PUT2(fp + C, a);
        NEXT();
    }
#endif
#if !CV_LABELS
    }
#endif

    /* ip is at an operation that did not happen: what was paid for it and after it comes back. */
wait:
    if (!f->rest) { f->pos = AT(ip); goto stop; } /* stays paid */
    f->bank = fuel;
    unpay(f, AT(ip));
    fuel = f->bank;
    goto stop;
trap:
    f->bank = fuel;
    if (!cv_ends((uint8_t)*ip) || (*ip & 255) == OP_TRAP) {
        x = AT(ip);
        unpay(f, (CvPlace)x);
        fuel = f->bank - (uint32_t)cv_cost(t, (CvPlace)x, NULL); /* the one that trapped counts */
    } else f->pos=AT(ip); /* a trapping call also names its own instruction */
stop:
    SAVE();
    return f->status = (uint8_t)r;
}
