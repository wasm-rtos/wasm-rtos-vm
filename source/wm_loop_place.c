/*
 * The loop in place: WebAssembly's instructions run from the module's own
 * bytes, wherever they lie, with the operand stack in memory. Every case here
 * is what an instruction does. Beside the bytes there is only the side table
 * (wm_place.h): where branches go.
 *
 * What an instruction shares with the other loop it leaves to the same
 * functions: 64-bit integers and floats (wm_num.c), memory out of the common
 * way, memory and tables in bulk, calls out of the instance (wm_exec.c).
 */
#include "wm_place.h"
#include "wm_num.h"

/* Fuel is taken from the slice a bite at a time; between bites the loop looks whether it is asked to stop: at most so many instructions after. */
enum { BITE = 32 };
/* Words below any frame: a call's return address and the word beside it, and into another instance. */
#define ROOM_BELOW (WM_CROSSED + 2u)

/* Of a memory access (0x28-0x3E): bits 0-1 log2 of its bytes, 2 a load that extends the sign, 3 a value of 64 bits. */
static const uint8_t WM_ROM ACCESS[WM_OP_I64_STORE32 - WM_OP_I32_LOAD + 1] = {
#define WM_WASM_ACCESS(OP, NAME, name, VALUE, SIZE, STORE, SIGNED) \
    [(OP) - WM_OP_I32_LOAD] = (SIZE) | ((SIGNED) << 2) | (((WM_NUM_##VALUE) & 1) << 3),
#include "wm_defs.def"
};

/* The integer instructions as wm_alu and wm_alu64 number them: the comparisons after eqz, the rest from clz on. */
static const uint8_t WM_ROM COMPARES[10] = {K_EQ, K_NE, K_LTS, K_LTU, K_GTS, K_GTU, K_LES, K_LEU, K_GES, K_GEU};
static const uint8_t WM_ROM ARITHMETIC[18] = {K_CLZ, K_CTZ, K_POPCNT, K_ADD, K_SUB, K_MUL, K_DIVS, K_DIVU, K_REMS,
                                              K_REMU, K_AND, K_OR, K_XOR, K_SHL, K_SHRS, K_SHRU, K_ROTL, K_ROTR};

#define GET2(P) ((uint64_t)(P)[1] << 32 | (P)[0])
#define PUT2(P, V) do { uint64_t v_ = (V); uint32_t* p_ = (P); p_[0] = (uint32_t)v_, p_[1] = (uint32_t)(v_ >> 32); } while (0)

/* A numeric instruction: its operands end at sp. Its result's end, or NULL and why in *trap. */
static WM_NOINLINE uint32_t* numeric(uint8_t op, uint32_t* sp, int* trap)
{
    uint8_t d = WM_ROM8(wm_numeric + (op - WM_FIRST_NUMERIC)), k;
    /* Operands of two slots: i64 and f64. */
    uint8_t two = WM_TWO_SLOTS && d & 1u;
    uint32_t *b = sp - 1 - two, *a = b;
    if (d & WM_NUM_BINARY)
        a -= 1 + two;
    if (op <= (two ? WM_OP_I64_GE_U : WM_OP_I32_GE_U))
    {
        k = (uint8_t)(op - (two ? WM_OP_I64_EQZ : WM_OP_I32_EQZ));
        if (!k)
        {
            *a = !(two ? a[0] | a[1] : a[0]);
            return a + 1;
        }
        k = WM_ROM8(COMPARES + k - 1u);
    }
    else if (op >= WM_OP_I32_CLZ && op <= (WM_HAS_I64 ? WM_OP_I64_ROTR : WM_OP_I32_ROTR))
        k = WM_ROM8(ARITHMETIC + (op - (two ? WM_OP_I64_CLZ : WM_OP_I32_CLZ)));
    else if (op >= WM_OP_I32_EXTEND8_S)
        k = (uint8_t)(!WM_HAS_I64 || op <= WM_OP_I32_EXTEND16_S ? K_EXT8 + (op - WM_OP_I32_EXTEND8_S)
                      : op == WM_OP_I64_EXTEND32_S ? K_EXT32 : K_EXT8 + (op - WM_OP_I64_EXTEND8_S));
    else if (!WM_TWO_SLOTS || op >= WM_OP_I32_REINTERPRET_F32)
        return sp;
#if WM_TWO_SLOTS
    else
    {
        if ((*trap = wm_fn(op, a, a, b)))
            return NULL;
        return a + (d & WM_NUM_WIDE ? 2 : 1);
    }
    if (two)
    {
        uint64_t x = GET2(a), y = GET2(b);
        if (k >= K_DIVS && (!y || (k == K_DIVS && x == (uint64_t)1 << 63 && y == ~(uint64_t)0)))
        {
            *trap = y ? WM_TRAP_OF(INTEGER_OVERFLOW) : WM_TRAP_OF(INTEGER_DIVIDE_BY_ZERO);
            return NULL;
        }
        x = wm_alu64(k, x, y);
        if (d & WM_NUM_WIDE)
            PUT2(a, x);
        else
            *a = (uint32_t)x;
        return a + (d & WM_NUM_WIDE ? 2 : 1);
    }
#endif
    {
        uint32_t y = *b;
        if (k >= K_DIVS && (!y || (k == K_DIVS && *a == 0x80000000u && y == ~0u)))
        {
            *trap = y ? WM_TRAP_OF(INTEGER_OVERFLOW) : WM_TRAP_OF(INTEGER_DIVIDE_BY_ZERO);
            return NULL;
        }
        *a = wm_alu(k, *a, y);
        return a + 1;
    }
}

#define WIDE_LOCALS(FN) (ANY_WIDE && (FN)->locals)

/*
 * Immediates: most are of one byte. The long way gets a copy of pc, so that pc itself is no variable another function may write, and stays
 * in a register; a small build reads them the short way.
 */
#if WM_UNROLL
static WM_ALWAYS_INLINE uint32_t immediate(const uint8_t** pc, uint32_t (*rest)(const uint8_t**), uint32_t sign)
{
    const uint8_t* p = *pc;
    uint32_t value = WM_RD8(p);
    if (WM_LIKELY(value < 0x80u))
        ++p;
    else
    {
        const uint8_t* q = p;
        value = rest(&q);
        p = q;
        sign = 0;
    }
    *pc = p;
    return value & sign ? value | ~(uint32_t)0x7F : value;
}
#define number(PC) immediate(PC, wm_leb_u32_long, 0)
#define constant(PC) immediate(PC, wm_leb_s32_long, 0x40u)
#else
#define number(PC) wm_leb_u32(PC)
static uint32_t constant(const uint8_t** pc)
{
    uint8_t byte = WM_RD8(*pc);
    if (byte >= 0x80u)
        return wm_leb_s32_long(pc);
    ++*pc;
    return byte & 0x40u ? byte | ~(uint32_t)0x7F : byte;
}
#endif

/* None: the slice is at its end, or a stop is asked for (of the outermost call alone, wm_ask_stop). */
static WM_NOINLINE uint_fast8_t bite(WmFiber* f)
{
    uint_fast8_t k = BITE;
    if (WM_SEEN(f->requested))
        return 0;
    if (f->bank < BITE)
        k = (uint_fast8_t)f->bank;
    f->bank -= k;
    return k;
}

/* The 1, 2, 4 or 8 bytes of a memory access. */
static inline void bytes_to(uint8_t* to, const uint8_t* from, uint8_t n)
{
    if (!WM_UNROLL)
        do
            *to++ = *from++;
        while (--n);
    else if (n == 1u)
        *to = *from;
    else if (n == 2u)
        WM_COPY(to, from, 2);
    else if (n == 4u)
        WM_COPY(to, from, 4);
    else
        WM_COPY(to, from, 8);
}

static WM_NOINLINE void copy(uint32_t* to, const uint32_t* from, uint16_t n)
{
    while (n--)
        *to++ = *from++;
}

static const WmLoop place;

WM_HOT static int run(WmFiber* f)
{
    const uint8_t *pc, *bytes;
    /* The side table: this function's first line, the next branch's, the one taken. */
    const WmSide *first, *st, *taken;
    const WmPlaceFunc *fn, *funcs;
    const WmModule* m;
    uint32_t *fp, *sp;
    uint8_t* mem;
    wm_size mem_size;
    uint_fast8_t fuel;
    int r = 0;

#define AT(P) ((wm_place_t)((P) - bytes))
#define FIRST() (first = WM_PLACE_OF(m)->side + fn->side)
#define HOLD_MEMORY() (mem = f->in->memory ? f->in->memory->data : NULL, mem_size = mem ? WM_MEMORY_SIZE(f->in->memory) : 0)
#define TRAP(NAME) do { r = WM_TRAP_OF(NAME); goto trap; } while (0)
/* The instruction is still to do, or what is left of it: its fuel comes back, and it is where the program stands. */
#define AGAIN(START) do { pc = (START); ++fuel; goto stop; } while (0)
#define BESIDE() WM_BESIDE((uint16_t)(fn - funcs), (uint16_t)(st - first))

again: /* what the loop holds, of the fiber and the instance it is in */
    m = f->in->module;
    if (m->loop != &place)
        return WM_OTHER;
    WM_MEMORY_CHANGES(f->in->memory);
    bytes = m->bytes;
    funcs = WM_PLACE_OF(m)->funcs;
    fp = f->v + f->fp;
    pc = bytes + f->pos;
    HOLD_MEMORY();
    fuel = bite(f);
    {
        uint32_t beside = f->beside;
        if (f->at_seg)
        {
            /* Back from another instance: what the call left beside the way back. */
            f->at_seg = 0;
            beside = f->v[f->rp++] & ~WM_BESIDE_SLOTS;
            sp = fp + f->v[f->rp++];
        }
        else if (beside & WM_BESIDE_SLOTS)
        {
            fn = funcs + ((beside & ~WM_BESIDE_SLOTS) - m->func_imports);
            sp = fp + fn->param_slots;
            goto enter;
        }
        else
            sp = f->v + f->sp;
        fn = funcs + (beside >> 16);
        st = FIRST() + (beside & 0xFFFFu);
    }

    for (;;)
    {
        uint8_t op;
        if (fuel-- == 0)
        {
            fuel = bite(f);
            if (!fuel)
            {
                r = WM_SEEN(f->requested) ? WM_STOP_YIELD : WM_STOP_FUEL;
                goto stop;
            }
            --fuel;
        }
        op = WM_RD8(pc++);
#if WM_COMPUTED_GOTO
        {
            /* The most common instructions by a jump of their own. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Winitializer-overrides"
#define FOR_I32(X) \
    X(EQ, EQ) X(NE, NE) X(LT_S, LTS) X(LT_U, LTU) X(GT_S, GTS) X(GT_U, GTU) X(LE_S, LES) X(LE_U, LEU) X(GE_S, GES) X(GE_U, GEU) X(ADD, ADD) X(SUB, SUB) \
    X(MUL, MUL) X(AND, AND) X(OR, OR) X(XOR, XOR) X(SHL, SHL) X(SHR_S, SHRS) X(SHR_U, SHRU) X(ROTL, ROTL) X(ROTR, ROTR)
#define JUMP(OP, K) [WM_OP_I32_##OP] = &&i32_##OP,
#if WM_HAS_I64
#define FOR_I64(X) X(ADD, x + y) X(SUB, x - y) X(MUL, x * y) X(AND, x & y) X(OR, x | y) X(XOR, x ^ y) X(SHL, x << (y & 63)) X(SHR_U, x >> (y & 63))
#define FOR_I64_COMPARE(X) X(EQ, x == y) X(NE, x != y) X(LT_U, x < y) X(LT_S, (int64_t)x < (int64_t)y)
#else
#define FOR_I64(X)
#define FOR_I64_COMPARE(X)
#endif
#define JUMP2(OP, EXPR) [WM_OP_I64_##OP] = &&i64_##OP,
            static const void* const jumps[256] = {
                [0 ... 255] = &&rest, [WM_OP_I32_EQZ ... WM_OP_I64_EXTEND32_S] = &&number, FOR_I32(JUMP) FOR_I64(JUMP2) FOR_I64_COMPARE(JUMP2)
                [WM_OP_I32_EQZ] = &&i32_eqz, [WM_OP_LOCAL_GET] = &&local_get, [WM_OP_LOCAL_SET] = &&local_set, [WM_OP_LOCAL_TEE] = &&local_tee,
                [WM_OP_I32_CONST] = &&i32_const, [WM_OP_I32_LOAD] = &&i32_load, [WM_OP_I32_STORE] = &&i32_store,
                [WM_OP_BR_IF] = &&br_if, [WM_OP_BR] = &&br, [WM_OP_END] = &&end, [WM_OP_CALL] = &&call,
            };
#pragma GCC diagnostic pop
            goto *jumps[op];
        }
#if WM_HAS_I64
#define DO2(OP, EXPR) i64_##OP: { uint64_t y = GET2(sp - 2), x = GET2(sp - 4); sp -= 2; PUT2(sp - 2, EXPR); continue; }
#define DO1(OP, EXPR) i64_##OP: { uint64_t y = GET2(sp - 2), x = GET2(sp - 4); sp -= 3; sp[-1] = EXPR; continue; }
        FOR_I64(DO2) FOR_I64_COMPARE(DO1)
#endif
#define DO(OP, K) i32_##OP: { uint32_t y = *--sp; sp[-1] = wm_alu(K_##K, sp[-1], y); continue; }
        FOR_I32(DO)
    i32_eqz:
        sp[-1] = !sp[-1];
        continue;
/* The commonest pairs run without a dispatch in between, while there is fuel for both. */
#define TAKE_NEXT(OPCODE) (WM_RD8(pc) == (OPCODE) && fuel && (--fuel, ++pc, 1))
    local_get:
        if (WIDE_LOCALS(fn))
            goto rest;
        *sp++ = fp[number(&pc)];
        if (TAKE_NEXT(WM_OP_LOCAL_GET))
            *sp++ = fp[number(&pc)];
        else if (TAKE_NEXT(WM_OP_I32_CONST))
            *sp++ = constant(&pc);
        continue;
    local_set:
        if (WIDE_LOCALS(fn))
            goto rest;
        fp[number(&pc)] = *--sp;
        if (TAKE_NEXT(WM_OP_LOCAL_GET))
            *sp++ = fp[number(&pc)];
        continue;
    local_tee:
        if (WIDE_LOCALS(fn))
            goto rest;
        fp[number(&pc)] = sp[-1];
        continue;
    i32_const:
    {
        uint32_t c = constant(&pc);
        if (TAKE_NEXT(WM_OP_I32_ADD))
            sp[-1] += c;
        else if (TAKE_NEXT(WM_OP_I32_AND))
            sp[-1] &= c;
        else if (TAKE_NEXT(WM_OP_I32_SHR_U))
            sp[-1] >>= c & 31u;
        else if (TAKE_NEXT(WM_OP_I32_SHL))
            sp[-1] <<= c & 31u;
        else
            *sp++ = c;
        continue;
    }
    i32_load:
    {
        uint32_t offset, ea = sp[-1];
        const uint8_t* start = pc - 1;
        (void)number(&pc);
        offset = number(&pc);
        if (WM_UNLIKELY((ea += offset) < offset || mem_size < 4u || ea > mem_size - 4u))
        {
            pc = start + 1;
            goto access;
        }
        WM_COPY(&sp[-1], mem + ea, 4);
        continue;
    }
    i32_store:
    {
        uint32_t offset, ea = sp[-2];
        const uint8_t* start = pc - 1;
        (void)number(&pc);
        offset = number(&pc);
        if (WM_UNLIKELY((ea += offset) < offset || mem_size < 4u || ea > mem_size - 4u))
        {
            pc = start + 1;
            goto access;
        }
        WM_COPY(mem + ea, &sp[-1], 4);
        sp -= 2;
        continue;
    }
    rest:
#endif
        if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S)
        {
#if WM_COMPUTED_GOTO
        number:
#endif
            if (!(sp = numeric(op, sp, &r)))
                goto trap;
            continue;
        }
        if (op >= WM_OP_I32_LOAD && op <= WM_OP_I64_STORE32)
        {
            uint8_t d, n, wide;
            const uint8_t* start;
            uint32_t offset, ea, v[2], *a;
#if WM_COMPUTED_GOTO
        access:
#endif
            start = pc - 1;
            d = WM_ROM8(ACCESS + (op - WM_FIRST_ACCESS)), n = (uint8_t)(1u << (d & 3u)), wide = WM_TWO_SLOTS && d >> 3;
            (void)number(&pc);
            offset = number(&pc);
            a = sp - 1;
            if (op >= WM_OP_I32_STORE)
            {
                v[0] = *a--;
                if (wide)
                    v[1] = v[0], v[0] = *a--;
            }
            ea = *a + offset;
            if (WM_LIKELY(ea >= offset && n <= mem_size && ea <= mem_size - n))
            {
                uint8_t* at = mem + ea;
                WM_ASSERT(mem); /* without one in a block mem_size is 0 */
                if (op >= WM_OP_I32_STORE)
                    bytes_to(at, (const uint8_t*)v, n);
                else
                {
                    v[0] = 0;
                    bytes_to((uint8_t*)v, at, n);
                }
            }
            else
            {
                v[0] = op >= WM_OP_I32_STORE ? v[0] : 0;
#if WM_HAS_MMU
                r = mem ? WM_TRAP_OF(OUT_OF_BOUNDS_MEMORY_ACCESS) : wm_access(f, *a, offset, n, op >= WM_OP_I32_STORE, v);
#else
                r = WM_TRAP_OF(OUT_OF_BOUNDS_MEMORY_ACCESS);
#endif
                if (r)
                {
                    if (r < WM_RAN && r > 0)
                        AGAIN(start);
                    goto trap;
                }
            }
            sp = a;
            if (op >= WM_OP_I32_STORE)
                continue;
            if (d & 4u)
            {
                if (n < 4u)
                    v[0] = n == 1u ? (uint32_t)(int32_t)(int8_t)v[0] : (uint32_t)(int32_t)(int16_t)v[0];
                if (wide)
                    v[1] = (uint32_t)((int32_t)v[0] >> 31);
            }
            else if (wide && n < 8u)
                v[1] = 0;
            *sp++ = v[0];
            if (wide)
                *sp++ = v[1];
            continue;
        }
        switch (op)
        {
            case WM_OP_UNREACHABLE: TRAP(UNREACHABLE);
            case WM_OP_NOP: continue;
            case WM_OP_BLOCK:
            case WM_OP_LOOP: (void)number(&pc); continue;
            case WM_OP_IF:
                (void)number(&pc);
                if (*--sp)
                {
                    ++st;
                    continue;
                }
                taken = st;
                goto take;
            case WM_OP_BR_IF:
#if WM_COMPUTED_GOTO
            br_if:
#endif
                (void)number(&pc);
                if (!*--sp)
                {
                    ++st;
                    continue;
                }
                /* fall through */
            case WM_OP_ELSE:
            case WM_OP_BR:
#if WM_COMPUTED_GOTO
            br:
#endif
                taken = st;
                goto take;
            case WM_OP_BR_TABLE:
            {
                uint32_t count = number(&pc), index = *--sp;
                taken = st + (index < count ? index : count);
                goto take;
            }
            case WM_OP_END:
#if WM_COMPUTED_GOTO
            end:
#endif
                if (AT(pc) - 1u != fn->end)
                    continue;
                /* The function's own end returns. */
                /* fall through */
            case WM_OP_RETURN:
            {
                uint16_t n = fn->result_slots;
                uint32_t back;
                copy(fp, sp - n, n);
                sp = fp + n;
                if (f->rp == f->cap)
                {
                    r = WM_RAN;
                    goto stop;
                }
                back = f->v[f->rp++];
                if (WM_RETURN_POS(back) == WM_BACK(m))
                {
                    f->fp = (uint16_t)(fp - f->v);
                    f->bank += fuel;
                    wm_cross_back(f);
                    goto again;
                }
                pc = bytes + WM_RETURN_POS(back);
                fp -= WM_RETURN_BASE(back);
                back = f->v[f->rp++];
                fn = funcs + (back >> 16);
                st = FIRST() + (back & 0xFFFFu);
                continue;
            }
            case WM_OP_CALL:
#if WM_COMPUTED_GOTO
            call:
#endif
            case WM_OP_CALL_INDIRECT:
            {
                const uint8_t* start = pc - 1;
                uint32_t index = number(&pc), func;
                const WmFunc* callee;
                if (op == WM_OP_CALL)
                {
                    if (index >= m->func_imports)
                    {
                        func = index - m->func_imports;
                        goto own;
                    }
                    callee = f->in->funcs[index];
                }
                else
                {
                    const WmType* type = WM_TYPE(m, index);
                    const WmTable* t = f->in->tables[number(&pc)];
                    index = sp[-1];
                    if (index >= t->size)
                        TRAP(UNDEFINED_ELEMENT);
                    if (!(callee = (const WmFunc*)t->elems[index]))
                        TRAP(UNINITIALIZED_ELEMENT);
                    if (callee->type != type && !wm_func_has_type(callee, type))
                        TRAP(INDIRECT_CALL_TYPE_MISMATCH);
                    --sp;
                    if (callee->instance == f->in && callee->entry)
                    {
                        func = callee->index - m->func_imports;
                    own:
                        /* Within the instance: a return address, and the callee's frame where its arguments are. */
                        f->v[--f->rp] = BESIDE();
                        fn = funcs + func;
                        sp -= fn->param_slots;
                        f->v[--f->rp] = WM_RETURN(AT(pc), (uint16_t)(sp - fp));
                        fp = sp;
                        sp += fn->param_slots;
                        goto enter;
                    }
                }
                {
                    uint16_t base = (uint16_t)(sp - fp - callee->param_slots);
                    f->pos = AT(pc);
                    f->fp = (uint16_t)(fp - f->v);
                    if (!callee->host)
                    {
                        f->v[--f->rp] = base + callee->result_slots;
                        f->v[--f->rp] = BESIDE() | WM_BESIDE_SLOTS;
                    }
                    f->bank += fuel;
                    fuel = 0;
                    r = wm_call_out(f, callee, base);
                    if (r == WM_INTO)
                        goto again;
                    HOLD_MEMORY();
                    if (r > 0 && r < WM_RAN && r != WM_STOP_YIELD)
                    {
                        /* Not done: called again when the program goes on, with what its slots say then. */
                        if (r == WM_MORE)
                            r = WM_STOP_YIELD;
                        sp += op != WM_OP_CALL; /* the index is still there */
                        AGAIN(start);
                    }
                    if (r && r != WM_STOP_YIELD)
                    {
                        if (!callee->host)
                            f->rp = (uint16_t)(f->rp + 2u);
                        goto trap;
                    }
                    sp = fp + base + callee->result_slots;
                    if (r)
                        goto stop;
                }
                continue;
            }
            case WM_OP_DROP:
                sp -= st->keep;
                ++st;
                continue;
            case WM_OP_SELECT:
            case WM_OP_SELECT_T:
            {
                uint16_t n;
                if (op == WM_OP_SELECT)
                    n = (st++)->keep;
                else
                {
                    ++pc;
                    n = SLOTS_OF(WM_RD8(pc++));
                }
                if (!*--sp)
                    copy(sp - 2u * n, sp - n, n);
                sp -= n;
                continue;
            }
            case WM_OP_LOCAL_GET:
            case WM_OP_LOCAL_SET:
            case WM_OP_LOCAL_TEE:
            {
                uint16_t i = (uint16_t)number(&pc), n = 1;
                uint32_t* local;
                if (WIDE_LOCALS(fn))
                    n = (uint16_t)(fn->locals[i + 1u] - fn->locals[i]), i = fn->locals[i];
                local = fp + i;
                if (op == WM_OP_LOCAL_GET)
                {
                    copy(sp, local, n);
                    sp += n;
                    continue;
                }
                copy(local, sp - n, n);
                if (op == WM_OP_LOCAL_SET)
                    sp -= n;
                continue;
            }
            case WM_OP_GLOBAL_GET:
            case WM_OP_GLOBAL_SET:
            {
                WmGlobal* g = f->in->globals[number(&pc)];
                uint8_t n = (uint8_t)SLOTS_OF(g->type);
                if (op == WM_OP_GLOBAL_GET)
                {
                    *sp = (uint32_t)g->value;
                    if (ANY_WIDE && n == 2u)
                        PUT2(sp, g->value);
                    sp += n;
                    continue;
                }
                sp -= n;
                g->value = ANY_WIDE && n == 2u ? GET2(sp) : *sp;
                continue;
            }
            case WM_OP_I32_CONST:
#if WM_COMPUTED_GOTO
                goto i32_const;
#else
                *sp++ = constant(&pc);
                continue;
#endif
#if WM_HAS_I64
            case WM_OP_I64_CONST:
            {
                const uint8_t* q = pc;
                uint64_t value = wm_leb_s64(&q);
                pc = q;
                PUT2(sp, value);
                sp += 2;
                continue;
            }
#endif
            case WM_OP_F32_CONST:
            case WM_OP_F64_CONST:
            {
                uint8_t n = op == WM_OP_F32_CONST ? 1u : 2u;
                for (; n; --n, pc += 4)
                    *sp++ = WM_RD8(pc) | (uint32_t)WM_RD8(pc + 1) << 8 | (uint32_t)WM_RD8(pc + 2) << 16 | (uint32_t)WM_RD8(pc + 3) << 24;
                continue;
            }
#if WM_HAS_REF_TYPES
            case WM_OP_REF_NULL:
            {
                ++pc;
                for (uint32_t i = 0; i < WM_REF_SLOTS; ++i)
                    *sp++ = 0;
                continue;
            }
            case WM_OP_REF_IS_NULL:
            {
                uint32_t any = 0;
                for (uint32_t i = 0; i < WM_REF_SLOTS; ++i)
                    any |= *--sp;
                *sp++ = !any;
                continue;
            }
#endif
            default:
            {
                /* What is rare (wm_cold): its operands and its result from a on, its immediates in one word. */
                const uint8_t* start = pc - 1;
                uint32_t sub = op, imm, takes, gives = 0;
                if (op == WM_OP_PREFIX_FC)
                {
                    sub = number(&pc);
#if WM_HAS_FLOAT
                    if (sub <= 7u)
                    {
                        /* Saturating conversions: f32 or f64 to i32 (0-3) or i64 (4-7). */
                        uint32_t* a = sp - (sub & 2u ? 2 : 1);
                        (void)wm_fn(0x100u + sub, a, a, a);
                        sp = a + (sub >= 4u ? 2 : 1);
                        continue;
                    }
#endif
                }
                imm = number(&pc);
                switch (sub)
                {
                    case WM_OP_MEMORY_SIZE: takes = 0, gives = 1; break;
                    case WM_OP_MEMORY_GROW: takes = 1, gives = 1; break;
                    case WM_FC_MEMORY_INIT:
                    case WM_FC_MEMORY_COPY: ++pc; /* fall through */
                    case WM_FC_MEMORY_FILL: takes = 3; break;
                    case WM_FC_DATA_DROP: takes = 0; break;
#if WM_HAS_REF_TYPES
                    case WM_FC_ELEM_DROP: takes = 0; break;
                    case WM_FC_TABLE_INIT:
                    case WM_FC_TABLE_COPY: imm |= number(&pc) << 16, takes = 3; break;
                    case WM_FC_TABLE_GROW: takes = 1u + WM_REF_SLOTS, gives = 1; break;
                    case WM_FC_TABLE_SIZE: takes = 0, gives = 1; break;
                    case WM_FC_TABLE_FILL: takes = 2u + WM_REF_SLOTS; break;
                    case WM_OP_TABLE_GET: takes = 1, gives = WM_REF_SLOTS; break;
                    case WM_OP_TABLE_SET: takes = 1u + WM_REF_SLOTS; break;
                    case WM_OP_REF_FUNC: takes = 0, gives = WM_REF_SLOTS; break;
#endif
                    default: TRAP(ILLEGAL_INSTRUCTION);
                }
                r = wm_cold(f, sub, sp - takes, imm);
                HOLD_MEMORY();
                if (r > 0 && r < WM_RAN)
                    AGAIN(start); /* in bulk: what is left of it is in its operands */
                if (r)
                    goto trap;
                sp += gives, sp -= takes;
                continue;
            }
        }

    take:
        /* The values that go along move down over those dropped. */
        if (taken->drop)
        {
            copy(sp - taken->keep - taken->drop, sp - taken->keep, taken->keep);
            sp -= taken->drop;
        }
        pc = bytes + taken->pc;
        st = first + taken->st;
        continue;

    enter:
        if ((uint16_t)(f->v + f->rp - sp) < (uint16_t)(fn->local_slots + fn->max_stack + ROOM_BELOW))
        {
            /* It stands at the function's start, nothing done. */
            pc = bytes + m->entries[fn - funcs];
            f->beside = WM_BESIDE_SLOTS | (uint32_t)(fn - funcs + m->func_imports);
            TRAP(CALL_STACK_EXHAUSTED);
        }
        for (uint16_t n = fn->local_slots; n; --n)
            *sp++ = 0;
        pc = bytes + fn->body;
        st = FIRST();
    }

trap:
    goto save;
stop:
    f->beside = BESIDE();
    f->sp = (uint16_t)(sp - f->v);
save:
    f->pos = AT(pc);
    f->fp = (uint16_t)(fp - f->v);
    f->bank += fuel;
    return r;
}

/* ---- The loop as the rest of the engine knows it ---- */

static int prepare(WmModule* m, WmStore* store, WmReader* r, const WmDeclared* said)
{
    (void)store;
    if (!(m->made = wm_engine_calloc(wm_engine_of_module(m), 1, sizeof(WmPlaceCode))))
        return r->error = E_MEMORY_IN(wm_engine_of_module(m));
    m->code_gone = 0; /* the bytes stay as they are */
    return wm_place_check(m, r, said);
}

static void release(WmModule* m)
{
    WmPlaceCode* made = WM_PLACE_OF(m);
    for (uint32_t i = 0; ANY_WIDE && made->funcs && i < m->func_count - m->func_imports; ++i)
        wm_free(made->funcs[i].locals);
    wm_free(made->funcs);
    wm_free(made->side);
}

#if WM_HAS_SNAPSHOTS
static uint32_t made_bytes(const WmModule* m)
{
    return WM_PLACE_OF(m)->side_count * (uint32_t)sizeof(WmSide) + (m->func_count - m->func_imports) * (uint32_t)sizeof(WmPlaceFunc);
}

static uint32_t frame(const WmModule* m, uint32_t pos, uint32_t* own)
{
    const WmPlaceFunc* fn = &WM_PLACE_OF(m)->funcs[wm_func_of(m, pos) - m->func_imports];
    *own = 0;
    return (uint32_t)fn->param_slots + fn->local_slots + fn->max_stack;
}

static int calls(const WmModule* m, uint32_t pos, WmCallNote* note, void* context)
{
    return wm_place_stand(m, wm_func_of(m, pos), WM_NONE, NULL, NULL, note, context);
}

static int refs(const WmModule* m, uint32_t func, uint32_t at, WmRefNote* note, void* context)
{
    return wm_place_stand(m, func, WM_ENTRY(m, func) + at, NULL, note, NULL, context);
}

static int tell(const WmModule* m, uint32_t pos, uint32_t* at)
{
    *at = pos - WM_ENTRY(m, wm_func_of(m, pos));
    return 1;
}

static int find(WmModule* m, uint32_t func, uint32_t at, int inner, WmStand* out)
{
    WmPlaceStand stand;
    int result;
    (void)inner;
    out->pos = WM_ENTRY(m, func) + at;
    if (at > WM_PLACE_OF(m)->funcs[func - m->func_imports].end - WM_ENTRY(m, func))
        return WM_FAIL_IN(wm_engine_of_module(m), SNAPSHOT_MISMATCH);
    if (!(result = wm_place_stand(m, func, out->pos, &stand, NULL, NULL, NULL)))
        out->beside = WM_BESIDE(func - m->func_imports, stand.st), out->slots = stand.slots;
    return result;
}
#endif

static const WmLoop place = {prepare, release, run, NULL, 1, WM_ASKED_BY_SNAPSHOTS(made_bytes, frame, calls, refs, tell, find)};

static int attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    engine->loop = &place;
    engine->beside = 1;
    return 0;
}
static const WmPartKind kind = {.name = "loop in place", .attach = attach};
const WmPart wm_loop_place = &kind;
