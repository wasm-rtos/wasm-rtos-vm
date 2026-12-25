/* The loop of the tape: runs a fiber along its module's code (wm_tape_code.h) until it ends, traps or stops; and the loop as a part. */
#include "wm_tape_code.h"

/* What an operation computes, once, for every form of it. */
static inline uint32_t rotl32(uint32_t x, uint32_t n) { return n &= 31, x << n | x >> (-n & 31); }
static uint32_t clz32(uint32_t x) {
#if WM_HAS_BUILTIN(__builtin_clzl)
    return x ? (uint32_t)__builtin_clzl(x) - (sizeof(long) * 8 - 32) : 32;
#endif
    uint32_t n = 32; while (x) x >>= 1, --n; return n;
}
static uint32_t pop32(uint32_t x) { uint32_t n = 0; while (x) x &= x - 1, ++n; return n; }
static WM_ALWAYS_INLINE uint32_t alu(unsigned k, uint32_t x, uint32_t y)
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
#define FOR_BIN(X, F) \
    X(ADD, F) X(SUB, F) X(MUL, F) X(AND, F) X(OR, F) X(XOR, F) X(SHL, F) X(SHRS, F) X(SHRU, F) X(ROTL, F) X(ROTR, F) X(Y, F)
#define FOR_BIN2(X, F) \
    X(ADD, F) X(SUB, F) X(MUL, F) X(AND, F) X(OR, F) X(XOR, F) X(SHL, F) X(SHRS, F) X(SHRU, F) X(ROTL, F) X(ROTR, F)
#define FOR_ALU2(X, F) X(ADD, F) X(SUB, F) X(MUL, F) X(AND, F) X(OR, F) X(XOR, F) X(SHL, F) X(SHRU, F)
#define alu2_ADD(X, Y) ((X) + (Y))
#define alu2_SUB(X, Y) ((X) - (Y))
#define alu2_MUL(X, Y) ((X) * (Y))
#define alu2_AND(X, Y) ((X) & (Y))
#define alu2_OR(X, Y) ((X) | (Y))
#define alu2_XOR(X, Y) ((X) ^ (Y))
#define alu2_SHL(X, Y) ((X) << ((Y) & 63u))
#define alu2_SHRU(X, Y) ((X) >> ((Y) & 63u))
#define ADDR_2() uint32_t x_ = fp[A] + B; if (x_ < B || x_ >= mtop || mtop - x_ < 5) goto near2
#define FOR_FAR(X, Y) X(0, LD, uint32_t) X(1, LD8S, int8_t) X(2, LD8U, uint8_t) X(3, LD16S, int16_t) X(4, LD16U, uint16_t) Y(5, ST, uint32_t) Y(6, ST8, uint8_t) Y(7, ST16, uint16_t)
#define FOR_UN(X, F) X(CLZ, F) X(CTZ, F) X(POPCNT, F) X(EXT8, F) X(EXT16, F)
#define FOR_CMP(X, F) X(EQ, F) X(NE, F) X(LTS, F) X(GES, F) X(LTU, F) X(GEU, F) X(GTS, F) X(LES, F) X(GTU, F) X(LEU, F)
#define FOR_DIV(X, F) X(DIVS, F) X(DIVU, F) X(REMS, F) X(REMU, F)

#if WM_HAS_FLOAT
/* A float's bits; a result that is no number is always the same one. */
static inline float f32of(uint32_t x) { union { uint32_t x; float v; } u = {x}; return u.v; }
static inline uint32_t bits32(float v) { union { float v; uint32_t x; } u = {v}; uint32_t x = u.x; return (x & 0x7FFFFFFFu) > 0x7F800000u ? WM_NAN32 : x; }
#endif
#define GET2(P) ((uint64_t)(P)[1] << 32 | (P)[0])
#define PUT2(P, V) do { uint64_t v_ = (V); uint32_t* p_ = (P); p_[0] = (uint32_t)v_, p_[1] = (uint32_t)(v_ >> 32); } while (0)

static const WmLoop tape;

WM_HOT static int run(WmFiber* f)
{
    const uint8_t* ip;
    uint32_t x, y, *fp;
    int32_t fuel; /* of f->bank, which may be twice as much: the rest waits in f->more */
    uint8_t* mem; uint32_t mtop; /* memory in one block; mtop: addresses good for 4 bytes, 0 for all of a paged one */
    int r; unsigned k, n;
#if WM_COMPUTED_GOTO
    const void* const* labels; /* the operations; when a stop is asked for, `stops`, which is how a segment sees it at no cost */
#endif
#define A ip[1]
#define B ip[2]
#define C ip[3]
#define SB ((uint32_t)(int32_t)(int8_t)ip[2])
#define SH ((uint32_t)(int32_t)(int16_t)rd16(ip + 2))
#define HOLD_MEMORY() do { \
    const WmMemory* m_ = f->in->memory; \
    mem = m_ ? m_->data : NULL; \
    if (!mem) mtop = 0; \
    else { wm_size size_ = WM_MEMORY_SIZE(m_); mtop = size_ > 3 ? size_ > 0xFFFFFFFFu ? 0xFFFFFFFCu : (uint32_t)size_ - 3 : 0; } \
} while (0)
#define SAVE() (f->fp = (uint16_t)(fp - f->v), f->bank = (uint32_t)fuel + f->more)
#define HOLD_FUEL() (f->more = f->bank > INT32_MAX ? f->bank - INT32_MAX : 0, fuel = (int32_t)(f->bank - f->more))
#define MORE() do { f->bank = f->more + (uint32_t)fuel; HOLD_FUEL(); } while (0)
#define AT(P) ((wm_place_t)((P) - f->code))
/* Where the operations are no table: a stop asked for is looked at here, but not before a PAY (pay_first). */
#if WM_COMPUTED_GOTO
#define ASKED() (void)(labels = (const void* const*)WM_SEEN(f->table))
#else
#define ASKED() do { if (WM_UNLIKELY(WM_SEEN(f->requested)) && ip[1] != OP_PAY) { fuel -= *ip++; goto asked; } } while (0)
#endif
/* Into the segment whose cost is at ip. A stop asked for comes before anything is done; short of fuel it is not begun. */
#define ENTER_SEG() do { ASKED(); fuel -= *ip; if (WM_UNLIKELY(fuel < 0)) goto short_of; ++ip; } while (0)
#define JUMP() (ip += (int32_t)(int16_t)rd16(ip))
#define TRAP(NAME) do { r = WM_TRAP_OF(NAME); goto trap; } while (0)
#if WM_COMPUTED_GOTO
#define OP(name) L_##name
#define OP_F(name) L_F##name
#define OP_2(K) L_2##K
#define OP_F32X(N, name) L_OP_F32##name
#define OP_2I(K) L_I##K
#define OPS(name) L_##name
#define SPEC(K,F) L_##K##_##F
#define SPECB(K,F) L_B##K##_##F
#define NEXT(LEN) do { ip += (LEN); goto *labels[*ip]; } while (0)
#define LABEL(K, F) [K_##K + F] = &&L_##K##_##F,
#define LABELB(K, F) [K_##K + F + F_BR] = &&L_B##K##_##F,
#define LABELF(N, NAME, TYPE) [OP_LDF + N] = &&L_F##NAME,
#define LABEL2I(K, F) [OP_ALU2I + WM_ALU2I(K_##K)] = &&L_I##K,
#define LABEL2(K, F) [K_##K + OP_ALU2] = &&L_2##K,
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Winitializer-overrides"
    static const void* const stops[256] = {[0 ... 255] = &&asked, [OP_PAY] = &&pay_first};
    static const void* const runs[256] = {
        [0 ... 255] = &&L_bad,
        FOR_BIN(LABEL, 0) FOR_BIN(LABEL, 32) FOR_BIN(LABEL, 64) FOR_UN(LABEL, 0) FOR_CMP(LABEL, 0) FOR_CMP(LABEL, 32) FOR_CMP(LABEL, 64)
        FOR_DIV(LABEL, 0) FOR_DIV(LABEL, 32) FOR_DIV(LABEL, 64) FOR_CMP(LABELB, 0) FOR_CMP(LABELB, 32) FOR_CMP(LABELB, 64)
        [OP_WIDE] = &&L_OP_WIDE, [OP_WIDE_BR] = &&L_OP_WIDE_BR, [OP_LIT32] = &&L_OP_LIT32,
        [OP_MASK8] = &&L_OP_MASK8, [OP_EXTU8] = &&L_OP_EXTU8, [OP_EXTU16] = &&L_OP_EXTU16,
        [OP_IF_ZERO] = &&L_OP_IF_ZERO, [OP_IF_NONZERO] = &&L_OP_IF_NONZERO,
        [OP_SEG] = &&L_OP_SEG, [OP_PAY] = &&L_OP_PAY, [OP_SPARE] = &&L_OP_SPARE, [OP_IF_ZERO8] = &&L_OP_IF_ZERO8, [OP_IF_NONZERO8] = &&L_OP_IF_NONZERO8, [OP_JMP8] = &&L_OP_JMP8, [OP_ADDI2] = &&L_OP_ADDI2, [OP_CALL8] = &&L_OP_CALL8, [OP_JMP] = &&L_OP_JMP, [OP_BRTAB] = &&L_OP_BRTAB, [OP_CALL] = &&L_OP_CALL, [OP_CALL_FAR] = &&L_OP_CALL_FAR,
        [OP_CALLI] = &&L_OP_CALLI, [OP_ENTER] = &&L_OP_ENTER, [OP_ENTER_FAR] = &&L_OP_ENTER_FAR, [OP_RET] = &&L_OP_RET, [OP_RET_FAR] = &&L_OP_RET_FAR, [OP_TRAP] = &&L_OP_TRAP,
        [OP_PORT] = &&L_OP_PORT, [OP_BACK] = &&L_OP_BACK,
        [OP_GGET] = &&L_OP_GGET, [OP_GSET] = &&L_OP_GSET, [OP_SEL] = &&L_OP_SEL, [OP_COLD] = &&L_OP_COLD, [OP_FAR ... OP_FAR + 7] = &&L_OP_FAR,
        [OP_LD] = &&L_OP_LD, [OP_LD8S] = &&L_OP_LD8S, [OP_LD8U] = &&L_OP_LD8U, [OP_LD16S] = &&L_OP_LD16S, [OP_LD16U] = &&L_OP_LD16U,
        [OP_ST] = &&L_OP_ST, [OP_ST8] = &&L_OP_ST8, [OP_ST16] = &&L_OP_ST16, FOR_FAR(LABELF, LABELF) [OP_LDW] = &&L_OP_LDW,
#if WM_TWO_SLOTS
        [OP_FN] = &&L_OP_FN, [OP_MOV2] = &&L_OP_MOV2, [OP_GGET2] = &&L_OP_GGET2, [OP_GSET2] = &&L_OP_GSET2, [OP_SEL2] = &&L_OP_SEL2,
        [OP_LIT2] = &&L_OP_LIT2, [OP_LIT2S] = &&L_OP_LIT2S, [OP_MEMX] = &&L_OP_MEMX, [OP_LD2] = &&L_OP_LD2, [OP_ST2] = &&L_OP_ST2, [OP_EXTS2] = &&L_OP_EXTS2, [OP_EXTU2] = &&L_OP_EXTU2,
        [OP_ALU2 ... OP_ALU2 + 31] = &&L_OP_ALU2, FOR_ALU2(LABEL2, 0) FOR_ALU2(LABEL2I, 0)
#endif
#if WM_HAS_FLOAT
        [OP_F32] = &&L_OP_F32, [OP_F32 + 1] = &&L_OP_F32S, [OP_F32 + 2] = &&L_OP_F32M, [OP_F32 + 3] = &&L_OP_F32D, [OP_F32C ... OP_F32C + 5] = &&L_OP_F32C,
#endif
    };
#pragma GCC diagnostic pop
#else
#define OP(name) case name
#define OP_F(name) case OP_LDF + (OP_##name - OP_LD)
#define OP_2(K) case OP_ALU2 + K_##K
#define OP_F32X(N, name) case OP_F32 + N
#define OP_2I(K) case OP_ALU2I + WM_ALU2I(K_##K)
#define OPS(name) case_##name
#define SPEC(K,F) case K_##K + F
#define SPECB(K,F) case K_##K + F + F_BR
#define NEXT(LEN) do { ip += (LEN); goto next; } while (0)
#endif

#if WM_COMPUTED_GOTO
    WM_SAY(f->stops, stops); WM_SAY(f->table, runs);
    WM_ORDER(); /* as wm_ask_stop: one of the two sees the other */
    if (WM_SEEN(f->requested)) WM_SAY(f->table, stops);
#endif
again: /* what the loop holds, of the fiber and the instance it is in */
    if (f->in->module->loop != &tape)
        return f->status = WM_OTHER;
    f->code = WM_TAPE_OF(f->in->module)->code;
    WM_MEMORY_CHANGES(f->in->memory);
    fp = f->v + f->fp;
    HOLD_MEMORY();
    HOLD_FUEL();
    ip = f->code + f->pos;
    if (f->at_seg) { f->at_seg = 0; goto enter; }
#if WM_COMPUTED_GOTO
    labels = runs; /* a function's start, or inside of a segment: the next segment sees what is asked */
#endif
    NEXT(0);

asked: r = WM_STOP_YIELD;
back: /* the segment's first operation is still to do: what it cost comes back, so it stands before it, as WebAssembly would */
    fuel += *--ip;
    f->pos = AT(ip); f->at_seg = 1; goto stop;
#if WM_COMPUTED_GOTO
pay_first: labels = runs; /* a jump's values are not left half moved: at the next segment */
#else
next:
    switch (*ip) {
#endif
    OP(OP_PAY): fuel -= A; NEXT(2);
    OP(OP_SPARE): /* what the segment may still pay on its way out must be there: nothing stops half way */
        if (fuel >= (int32_t)A) NEXT(2);
        if (f->more) { MORE(); NEXT(2); }
        r = WM_STOP_FUEL; goto back;
short_of: /* not begun: what is left is kept for the next slice */
    fuel += *ip;
    if (f->more) { MORE(); goto enter; }
    r = WM_STOP_FUEL; f->pos = AT(ip); f->at_seg = 1; goto stop;

taken: JUMP();
enter: ENTER_SEG(); NEXT(0);

#define BIN_0(K) { uint32_t x_ = fp[A], y_ = fp[B]; fp[C] = alu(K_##K, x_, y_); NEXT(4); }
#define BIN_32(K) { uint32_t x_ = fp[A]; fp[C] = alu(K_##K, x_, SB); NEXT(4); }
#define BIN_64(K) { uint32_t x_ = fp[A]; uint32_t* d_ = fp + B; *d_ = alu(K_##K, x_, (uint32_t)(int32_t)(int16_t)rd16(ip + 3)); NEXT(5); }
#define BIN(K, F) SPEC(K,F): BIN_##F(K)
#define UN(K, F) SPEC(K,F): fp[B] = alu(K_##K, fp[A], 0); NEXT(3);
#define LEN_0 3
#define LEN_32 3
#define LEN_64 4
#define Y_0 fp[B]
#define Y_32 SB
#define Y_64 SH
#define CMPB(K, F) SPECB(K,F): if (alu(K_##K, fp[A], Y_##F)) { ip += LEN_##F; goto taken; } ip += LEN_##F + 2; ENTER_SEG(); NEXT(0);
    FOR_BIN2(BIN, 0) FOR_BIN2(BIN, 32) FOR_BIN2(BIN, 64) FOR_UN(UN, 0) FOR_CMP(BIN, 0) FOR_CMP(BIN, 32) FOR_CMP(BIN, 64)
    FOR_CMP(CMPB, 0) FOR_CMP(CMPB, 32) FOR_CMP(CMPB, 64)
    SPEC(Y, 0): fp[B] = fp[A]; NEXT(3);
    SPEC(Y, 32): fp[B] = (uint32_t)(int32_t)(int8_t)ip[1]; NEXT(3);
    SPEC(Y, 64): fp[A] = SH; NEXT(4);
    OP(OP_LIT32): fp[A] = rd32(ip + 2); NEXT(6);
#define DIV(K, F) SPEC(K,F):
    { uint32_t c;
    FOR_DIV(DIV, 0) y = fp[B]; c = C; n = 4; goto div;
    FOR_DIV(DIV, 32) y = SB; c = C; n = 4; goto div;
    FOR_DIV(DIV, 64) y = (uint32_t)(int32_t)(int16_t)rd16(ip + 3); c = B; n = 5;
    div: k = *ip & 31; x = fp[A];
    wide:
        if (k >= K_DIVS && (!y || (k == K_DIVS && x == 0x80000000u && y == ~0u))) { r = y ? WM_TRAP_OF(INTEGER_OVERFLOW) : WM_TRAP_OF(INTEGER_DIVIDE_BY_ZERO); goto trap; }
        fp[c] = alu(k, x, y); NEXT(n);
    OP(OP_WIDE): k = A; x = fp[B]; c = C; y = rd32(ip + 4); n = 8; goto wide;
    }
    OP(OP_WIDE_BR): if (alu(A, fp[B], rd32(ip + 3))) { ip += 7; goto taken; } ip += 9; goto enter;
#if !WM_COMPUTED_GOTO
    /* Operations in a row that one piece of code does. */
    default:
#if WM_TWO_SLOTS
        if (*ip >= OP_ALU2) goto case_OP_ALU2;
#endif
        if (*ip >= OP_FAR && *ip < OP_FAR + 8) goto case_OP_FAR;
#if WM_HAS_FLOAT
        if (*ip >= OP_F32C && *ip < OP_F32C + 6) goto case_OP_F32C;
#endif
#else
    L_bad:
#endif
        r = WM_TRAP_OF(ILLEGAL_INSTRUCTION); goto trap;

    OP(OP_MASK8): fp[C] = fp[A] & B; NEXT(4);
    OP(OP_EXTU8): fp[B] = (uint8_t)fp[A]; NEXT(3);
    OP(OP_EXTU16): fp[B] = (uint16_t)fp[A]; NEXT(3);
    OP(OP_IF_ZERO): if (!fp[A]) { ip += 2 + (int16_t)rd16(ip + 2); ENTER_SEG(); NEXT(0); } ip += 4; ENTER_SEG(); NEXT(0);
    OP(OP_IF_NONZERO): if (fp[A]) { ip += 2 + (int16_t)rd16(ip + 2); ENTER_SEG(); NEXT(0); } ip += 4; ENTER_SEG(); NEXT(0);
    OP(OP_IF_ZERO8): if (!fp[A]) { ip += 2 + (int8_t)ip[2]; ENTER_SEG(); NEXT(0); } ip += 3; ENTER_SEG(); NEXT(0);
    OP(OP_IF_NONZERO8): if (fp[A]) { ip += 2 + (int8_t)ip[2]; ENTER_SEG(); NEXT(0); } ip += 3; ENTER_SEG(); NEXT(0);
    OP(OP_JMP8): ip += 1 + (int8_t)ip[1]; goto enter;
    OP(OP_ADDI2): fp[A] += SB; NEXT(3);
    OP(OP_CALL8): y = A; x = f->in->module->entries[B]; ip += 3; goto call;
    OP(OP_JMP): ++ip; goto taken;
    OP(OP_SEG): ++ip; goto enter;
    OP(OP_BRTAB): x = fp[A]; y = rd16(ip + 2); ip += 4 + 2 * (x < y ? x : y); goto taken;
    OP(OP_CALLI): {
        uint32_t z = rd32(ip + 4);
        const WmTable* tb = f->in->tables[z >> 12];
        const WmFunc* fn;
        x = fp[A];
        if (x >= tb->size) TRAP(UNDEFINED_ELEMENT);
        if (!(fn = (const WmFunc*)tb->elems[x])) TRAP(UNINITIALIZED_ELEMENT);
        y = z & 4095;
        if (fn->instance == f->in && fn->entry && fn->type == f->in->module->types + (rd16(ip + 2))) { x = fn->entry; ip += 8; goto call; }
        if (!wm_func_has_type(fn, f->in->module->types + (rd16(ip + 2)))) TRAP(INDIRECT_CALL_TYPE_MISMATCH);
        SAVE(), n = 8, f->pos = AT(ip + 8);
        r = wm_call_out(f, fn, y);
        goto called;
    }
    OP(OP_CALL_FAR): y = rd16(ip + 1); x = f->in->module->entries[rd16(ip + 3)]; ip += 5; goto call;
    OP(OP_CALL):
        y = A;
        x = f->in->module->entries[rd16(ip + 2)];
        ip += 4;
    call:
        f->v[--f->rp] = (uint32_t)AT(ip) << 12 | y;
        fp += y;
        ip = f->code + x;
        NEXT(0);
    OP(OP_ENTER_FAR): x = rd16(ip + 2); y = rd16(ip + 4) & ~(uint32_t)WM_WIDE; n = 6; goto entered;
    OP(OP_ENTER): x = B; y = C; n = 4;
    entered: {
        uint32_t* z = fp + A;
        if (y + WM_CROSSED > (uint32_t)(f->v + f->rp - fp)) TRAP(CALL_STACK_EXHAUSTED);
        for (; x; --x) *z++ = 0;
        ip += n;
        goto enter;
    }
    OP(OP_RET_FAR): y = rd16(ip + 2); goto ret;
    OP(OP_RET): y = B;
    ret: {
        uint32_t *s = fp + y, *d = fp;
        for (x = A; x; --x) *d++ = *s++;
        if (f->rp == f->cap) { f->pos = AT(ip); r = WM_RAN; goto stop; }
        x = f->v[f->rp++];
        fp -= x & 4095;
        ip = f->code + (x >> 12);
        goto enter;
    }
    OP(OP_BACK): /* to the caller, in another instance */
        SAVE();
        wm_cross_back(f);
        goto again;
    OP(OP_PORT):
        y = rd16(ip + 1);
        x = rd16(ip + 3);
        n = 5;
        SAVE(), f->pos = AT(ip + 5);
        r = wm_call_out(f, f->in->funcs[x], y);
    called:
        if (r == WM_INTO) goto again;
        HOLD_FUEL();
        HOLD_MEMORY();
        if (r) {
            if (r == WM_STOP_YIELD) { f->pos = AT(ip + n); f->at_seg = 1; goto stop; }
            if (r > 0 && r < WM_RAN) { if (r == WM_MORE) r = WM_STOP_YIELD; goto back; } /* called again */
            goto trap;
        }
        ip += n;
        goto enter;
    OP(OP_TRAP): TRAP(UNREACHABLE);
    OP(OP_GGET): fp[C] = (uint32_t)f->in->own_globals[rd16(ip + 1)].value; NEXT(4);
    OP(OP_GSET): f->in->own_globals[rd16(ip + 1)].value = fp[C]; NEXT(4);
    OP(OP_SEL): fp[C] = fp[ip[4]] ? fp[A] : fp[B]; NEXT(5);
    OP(OP_COLD):
        SAVE();
        r = wm_cold(f, B, fp + (A | C << 8), rd32(ip + 4));
        HOLD_MEMORY();
        if (r > 0 && r < WM_RAN) goto back; /* in bulk: a segment of its own, what is left of it in its operands */
        if (r) goto trap;
        NEXT(8);
    OPS(OP_FAR): {
        uint32_t *g = fp + (rd16(ip + 1)), *s = fp + C;
        if (*ip & 4) {
            uint64_t* v = &f->in->globals[rd16(ip + 1)]->value;
            if (*ip & 1) *v = *ip & 2 ? (uint64_t)s[1] << 32 | s[0] : s[0];
            else { s[0] = (uint32_t)*v; if (*ip & 2) s[1] = (uint32_t)(*v >> 32); }
            NEXT(4);
        }
        if (*ip & 1) { uint32_t* z = s; s = g, g = z; }
        x = g[0];
        if (*ip & 2) s[1] = g[1];
        s[0] = x;
        NEXT(4);
    }
#define ADDR() uint32_t x_ = fp[A] + B; if (x_ < B || x_ >= mtop) goto access_near
#define IN(TYPE, P) ((TYPE)(sizeof(TYPE) == 4 ? rd32(P) : sizeof(TYPE) == 2 ? rd16(P) : *(P)))
#define PUT(TYPE, P, V) do { if (sizeof(TYPE) == 4) wr32(P, V); else if (sizeof(TYPE) == 2) wr16(P, V); else *(P) = (uint8_t)(V); } while (0)
#define LOAD(NAME, TYPE) OP(NAME): { TYPE v_; ADDR(); v_ = IN(TYPE, mem + x_); fp[C] = (uint32_t)(int32_t)v_; NEXT(4); }
#define LOADF(N, NAME, TYPE) OP_F(NAME): { TYPE v_; uint32_t o_ = rd16(ip + 3), x_ = fp[A] + o_; if (x_ < o_ || x_ >= mtop) goto far_slow; v_ = IN(TYPE, mem + x_); fp[B] = (uint32_t)(int32_t)v_; NEXT(5); }
#define STOREF(N, NAME, TYPE) OP_F(NAME): { uint32_t o_ = rd16(ip + 3), x_ = fp[A] + o_; if (x_ < o_ || x_ >= mtop) goto far_slow; PUT(TYPE, mem + x_, fp[B]); NEXT(5); }
#define STORE(NAME, TYPE) OP(NAME): { ADDR(); PUT(TYPE, mem + x_, fp[C]); NEXT(4); }
    LOAD(OP_LD, uint32_t) LOAD(OP_LD8S, int8_t) LOAD(OP_LD8U, uint8_t) LOAD(OP_LD16S, int16_t) LOAD(OP_LD16U, uint16_t)
    STORE(OP_ST, uint32_t) STORE(OP_ST8, uint8_t) STORE(OP_ST16, uint16_t)
    FOR_FAR(LOADF, STOREF)
    {   /* any access of up to 4 bytes: at y above fp[A] */
        static const uint8_t size[8] WM_ROM = {4, 1, 1, 2, 2, 4, 1, 2};
        uint32_t* d; unsigned len;
    far_slow: k = *ip & 7; x = fp[A]; d = fp + B; y = rd16(ip + 3); len = 5; goto access;
    OP(OP_LDW): k = A; x = fp[B]; d = fp + C; y = rd32(ip + 4); len = 8; goto access;
    access_near: k = *ip & 7; x = fp[A]; d = fp + C; y = B; len = 4;
    access:
        n = WM_ROM8(size + k);
        x += y;
        if (x >= y && x < mtop) {
            uint8_t* at = mem + x;
            if (k >= 5) { if (n == 4) wr32(at, *d); else if (n == 2) wr16(at, *d); else *at = (uint8_t)*d; }
            else { x = n == 4 ? rd32(at) : n == 2 ? rd16(at) : *at; *d = k == 1 ? (uint32_t)(int32_t)(int8_t)x : k == 3 ? (uint32_t)(int32_t)(int16_t)x : x; }
        } else {
            uint32_t v = k >= 5 ? *d : 0;
            SAVE();
            r = wm_access(f, x - y, y, n, k >= 5, &v);
            if (r) { if (r > 0 && r < WM_RAN) goto wait; goto trap; }
            if (k < 5) *d = k == 1 ? (uint32_t)(int32_t)(int8_t)v : k == 3 ? (uint32_t)(int32_t)(int16_t)v : v;
        }
        NEXT(len);
    }
#if WM_HAS_FLOAT
    OP(OP_F32): fp[C] = bits32(f32of(fp[A]) + f32of(fp[B])); NEXT(4);
    OP_F32X(1, S): fp[C] = bits32(f32of(fp[A]) - f32of(fp[B])); NEXT(4);
    OP_F32X(2, M): fp[C] = bits32(f32of(fp[A]) * f32of(fp[B])); NEXT(4);
    OP_F32X(3, D): fp[C] = bits32(f32of(fp[A]) / f32of(fp[B])); NEXT(4);
    OPS(OP_F32C): (void)wm_fn(*ip - OP_F32C + 0x5B, fp + C, fp + A, fp + B); NEXT(4);
#endif
#if WM_TWO_SLOTS
    OP(OP_MOV2): { uint32_t* d = fp + B; x = fp[A], y = fp[A + 1], d[0] = x, d[1] = y; NEXT(3); }
    OP(OP_LIT2): { uint32_t* d = fp + A; d[0] = rd32(ip + 2), d[1] = rd32(ip + 6); NEXT(10); }
    OP(OP_LIT2S): { uint32_t* d = fp + A; d[0] = SH, d[1] = (uint32_t)((int32_t)SH >> 31); NEXT(4); }
    OP(OP_EXTS2): { uint32_t* d = fp + B; x = fp[A]; d[0] = x, d[1] = (uint32_t)((int32_t)x >> 31); NEXT(3); }
    OP(OP_EXTU2): { uint32_t* d = fp + B; d[0] = fp[A], d[1] = 0; NEXT(3); }
    OP(OP_GGET2): PUT2(fp + C, f->in->own_globals[rd16(ip + 1)].value); NEXT(4);
    OP(OP_GSET2): f->in->own_globals[rd16(ip + 1)].value = GET2(fp + C); NEXT(4);
    OP(OP_SEL2): { uint32_t* s = fp + (fp[ip[4]] ? A : B); x = s[0], y = s[1], fp[C] = x, fp[C + 1] = y; NEXT(5); }
    OP(OP_FN): r = wm_fn(rd16(ip + 4), fp + C, fp + A, fp + B); if (r) goto trap; NEXT(6);
    { uint32_t v[2], *d; int st;
    OP(OP_LD2): { ADDR_2(); d = fp + C; v[0] = rd32(mem + x_), v[1] = rd32(mem + x_ + 4); d[0] = v[0], d[1] = v[1]; NEXT(4); }
    OP(OP_ST2): { ADDR_2(); d = fp + C; v[0] = d[0], v[1] = d[1]; wr32(mem + x_, v[0]), wr32(mem + x_ + 4, v[1]); NEXT(4); }
    near2: k = *ip == OP_LD2 ? 0x29 : 0x37; y = B; x = 4; goto memx;
    OP(OP_MEMX): k = B; y = rd32(ip + 4); x = 8;
    memx: {
        unsigned len = x;
        st = k >= 0x36, n = k == 0x30 || k == 0x31 || k == 0x3C ? 1 : k == 0x32 || k == 0x33 || k == 0x3D ? 2 : k == 0x34 || k == 0x35 || k == 0x3E ? 4 : 8;
        v[0] = v[1] = 0; d = fp + C;
        x = fp[A] + y;
        if (st) v[0] = d[0], v[1] = d[1];
        if (x >= y && x < mtop && n <= 4) { uint8_t* at = mem + x; if (st) { if (n == 4) wr32(at, v[0]); else if (n == 2) wr16(at, v[0]); else *at = (uint8_t)v[0]; } else v[0] = n == 4 ? rd32(at) : n == 2 ? rd16(at) : *at; }
        else {
            SAVE();
            r = wm_access(f, x - y, y, n, (int)st, v);
            if (r) { if (r > 0 && r < WM_RAN) goto wait; goto trap; }
        }
        if (!st) {
            if (k == 0x30) v[0] = (uint32_t)(int32_t)(int8_t)v[0];
            if (k == 0x32) v[0] = (uint32_t)(int32_t)(int16_t)v[0];
            if (k == 0x30 || k == 0x32 || k == 0x34) v[1] = (uint32_t)((int32_t)v[0] >> 31);
            d[0] = v[0], d[1] = v[1];
        }
        NEXT(len);
    } }
#define SPEC2I(K, F) OP_2I(K): { const uint32_t* a_ = fp + A; uint64_t v2_ = alu2_##K(GET2(a_), (uint64_t)(int64_t)(int8_t)ip[2]); PUT2(fp + C, v2_); NEXT(4); }
    FOR_ALU2(SPEC2I, 0)
#define SPEC2(K, F) OP_2(K): { const uint32_t *a_ = fp + A, *b_ = fp + B; uint64_t v2_ = alu2_##K(GET2(a_), GET2(b_)); PUT2(fp + C, v2_); NEXT(4); }
    FOR_ALU2(SPEC2, 0)
    OPS(OP_ALU2): {
        uint64_t a = GET2(fp + A), b = GET2(fp + B);
        k = *ip & 31;
        if (k >= K_DIVS && (!b || (k == K_DIVS && a == (uint64_t)1 << 63 && b == ~(uint64_t)0))) { r = b ? WM_TRAP_OF(INTEGER_OVERFLOW) : WM_TRAP_OF(INTEGER_DIVIDE_BY_ZERO); goto trap; }
        a = wm_alu64(k, a, b);
        if (k >= K_EQ && k <= K_LEU) fp[C] = (uint32_t)a; else PUT2(fp + C, a);
        NEXT(4);
    }
#endif
    /* ip is at an operation that did not happen; the segment stays paid. An access that waits stands inside of a segment: no place of the program's. */
#if !WM_COMPUTED_GOTO
    }
#endif
wait:
trap: f->pos = AT(ip);
stop:
    SAVE();
    return f->status = r;
}

/* ---- The loop as the rest of the engine knows it ---- */

static int prepare(WmModule* m, WmStore* store, WmReader* r, const WmDeclared* said)
{
    static const WmMaking all = {0, 0, NULL, NULL};
    WmTapeCode* made = (WmTapeCode*)wm_engine_calloc(wm_engine_of_module(m), 1, sizeof(*made));
    if (!(m->made = made))
        return r->error = E_MEMORY_IN(wm_engine_of_module(m));
    made->code_over = m->code_gone;
    return wm_tape_translate(m, store, r, said, &all);
}

static void release(WmModule* m)
{
    WmTapeCode* made = WM_TAPE_OF(m);
    if (!made->code_over)
        wm_free(made->code);
    wm_free(made->places);
    wm_free(made->again);
}

static uint32_t bytes(const WmModule* m)
{
    const WmTapeCode* made = WM_TAPE_OF(m);
    return (made->code_over ? 0 : made->code_size) + made->places_size;
}

static uint32_t frame(const WmModule* m, uint32_t pos, uint32_t* own)
{
    uint32_t entry = wm_entry_at(m, pos);
    *own = wm_frame_wide(m, entry) ? WM_NEAR : 0;
    return wm_frame_slots(m, entry);
}

static int calls(const WmModule* m, uint32_t pos, WmCallNote* note, void* context)
{
    WmCodeWalk w = wm_code_walk(m, pos);
    while (wm_code_next(&w))
    {
        const uint8_t* p = WM_TAPE_OF(m)->code + w.at;
        WmCalling call = {w.seg, 0, WM_NONE, 0};
        int said;
        switch (*p)
        {
            case OP_CALL8: call.base = p[1], call.func = m->func_imports + p[2]; break;
            case OP_CALL: call.base = p[1], call.func = m->func_imports + rd16(p + 2); break;
            case OP_CALL_FAR: call.base = rd16(p + 1), call.func = m->func_imports + rd16(p + 3); break;
            case OP_PORT: call.base = rd16(p + 1), call.func = rd16(p + 3); break;
            case OP_CALLI: call.base = rd32(p + 4) & 0xFFFu, call.type = rd16(p + 2); break;
            default: continue;
        }
        if ((said = note(context, &call)))
            return said;
    }
    return 0;
}

/* What the translator says of every segment, told on for the one asked about. */
typedef struct Seen
{
    uint32_t func;
    uint32_t place;
    WmRefNote* note;
    void* context;
} Seen;

static void saw(void* context, const WmModule* m, uint32_t func, uint32_t place, uint32_t slot)
{
    const Seen* s = (const Seen*)context;
    (void)m;
    if (func == s->func && place == s->place)
        s->note(s->context, slot);
}

/* The function is translated again, looking; nothing is made. */
static int refs(const WmModule* m, uint32_t func, uint32_t place, WmRefNote* note, void* context)
{
    WmModule again = *m;
    Seen seen = {func, place, note, context};
    WmDeclared said = {NULL, 1, m->data_count};
    WmMaking making = {func - m->func_imports + 1u, place, saw, &seen};
    WmReader r;
    uint8_t* read;
    int result = wm_body_open(m, func, &r, &read);
    if (result)
        return result;
    result = wm_tape_translate(&again, NULL, &r, &said, &making);
    wm_free(read);
    return result;
}

static int find(WmModule* m, uint32_t func, uint32_t place, int inner, uint32_t* pos)
{
    int result = 0;
    *pos = place ? wm_seg_of(m, func, place) : 0;
    /* The innermost may stand where another loop stopped it and the code has no segment: then it is made with one. */
    if (!*pos && inner && place && !(result = wm_code_again(m, func, place)))
        *pos = wm_seg_of(m, func, place);
    return *pos || result ? result : WM_FAIL_IN(wm_engine_of_module(m), SNAPSHOT_MISMATCH);
}

static const WmLoop tape = {prepare, release, bytes, run, wm_func_at, frame, calls, refs, wm_place_of, find};

static int attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    engine->loop = &tape;
    return 0;
}
static const WmPartKind kind = {.name = "loop of the tape", .attach = attach};
const WmPart wm_loop_tape = &kind;
