/*
 * Running code. What both interpreter loops share is here: traps, reading
 * immediates, stack slots, memory accesses, the numeric instructions and
 * the bulk memory and table ones. The loops are in files of their own,
 * included at the end so that they and these helpers are one unit, as
 * CPython's ceval.c includes its cases: the compiler inlines the helpers
 * where it should (WM_INLINE_OPS) and keeps one copy where it should not.
 *
 * - wm_exec_fast.c.h: the fast loop over predecoded records (wm_translate.c).
 * - wm_exec_inplace.c.h: the loop over the module's own bytes.
 *
 * Numeric instructions share one path: wm_numeric says what each takes and
 * gives, so taking operands and pushing results is written once, and
 * small functions per operand type only compute.
 */
#include "wm_internal.h"

#include <math.h>
#include <stdlib.h>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "wasm-rtos-vm needs a little-endian target"
#endif

int wm_table_init(WmInstance* inst, uint32_t segment, WmTable* table, uint32_t dst, uint32_t src, uint32_t count);

/*
 * A numeric helper's trap (op_i32, op_i64, op_float). The helpers know no
 * runtime: with WM_STORE_BYTES the reason goes in *trap, below every code,
 * and the loop's numeric branch alone fails with it in the runtime's engine
 * (TRAP_NUMERIC); without it every object is the default engine's, and the
 * helper fails there at once.
 */
#if WM_STORE_BYTES
#define T_LATER 0x100
#define T_REASON(name) (-T_LATER - (int)WM_REASON_##name)
#else
#define T_REASON(name) WM_FAIL(name)
#endif
#define T_DIVIDE T_REASON(INTEGER_DIVIDE_BY_ZERO)
#define T_OVERFLOW T_REASON(INTEGER_OVERFLOW)

/* Memory accesses 0x28-0x3E: log2 of the size, 4 sign-extends, 8 is a 64-bit value (i64 and f64 are odd). */
static const uint8_t WM_ROM ACCESS[WM_OP_I64_STORE32 - WM_OP_I32_LOAD + 1] = {
#define WM_WASM_ACCESS(OP, NAME, name, VALUE, SIZE, STORE, SIGNED)                                            \
    [(OP) - WM_OP_I32_LOAD] = (SIZE) | ((SIGNED) << 2) | ((WM_NUM_##VALUE & 1u) << 3),
#include "wm_defs.def"
};

/* Immediates of a validated module: no checks needed. Most fit in one byte, so that case comes first. */
WM_NOINLINE uint32_t wm_leb_u32_long(const uint8_t** p)
{
    uint32_t value = 0;
    uint8_t shift = 0;
    uint8_t byte;
    do
    {
        byte = WM_RD8((*p)++);
        if (shift < 32u)
            value |= (uint32_t)(byte & 0x7Fu) << shift;
        shift += 7u;
    } while (byte & 0x80u);
    return value;
}

static WM_NOINLINE uint32_t imm_s32_long(const uint8_t** p);

uint64_t wm_leb_s64(const uint8_t** p)
{
    /* Without i64 no value needs more than 32 bits: read it in 32, as a small chip shifts 64 bits slowly. */
    if (!WM_HAS_I64)
        return (uint64_t)(int64_t)(int32_t)imm_s32_long(p);
    uint64_t value = 0;
    uint8_t shift = 0;
    uint8_t byte;
    do
    {
        byte = WM_RD8((*p)++);
        if (shift < 64u)
            value |= (uint64_t)(byte & 0x7Fu) << shift;
        shift += 7u;
    } while (byte & 0x80u);
    if (shift < 64u && (byte & 0x40u))
        value |= ~(uint64_t)0 << shift;
    return value;
}

/* i32.const in 32-bit arithmetic: no 64-bit work on 32- and 8-bit chips. */
static WM_NOINLINE uint32_t imm_s32_long(const uint8_t** p)
{
    uint32_t value = 0;
    uint8_t shift = 0;
    uint8_t byte;
    do
    {
        byte = WM_RD8((*p)++);
        if (shift < 32u)
            value |= (uint32_t)(byte & 0x7Fu) << shift;
        shift += 7u;
    } while (byte & 0x80u);
    if (shift < 32u && (byte & 0x40u))
        value |= ~(uint32_t)0 << shift;
    return value;
}

static WM_IMM uint32_t imm_s32(const uint8_t** p)
{
    uint8_t byte = WM_RD8(*p);
    if (byte < 0x80u)
    {
        ++*p;
        return (byte & 0x40u) ? (uint32_t)byte | 0xFFFFFF80u : byte;
    }
    return imm_s32_long(p);
}

static WM_IMM void skip_block_type(const uint8_t** p)
{
    /* 0x40 and value types are one byte from 0x40 up; a type index is a LEB number. */
    if (WM_RD8(*p) >= 0x40u && WM_RD8(*p) < 0x80u)
        ++*p;
    else
        wm_leb_s64(p);
}

static WM_IMM uint64_t get64(const uint32_t* p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static WM_IMM void put64(uint32_t* p, uint64_t v) { memcpy(p, &v, 8); }

#if WM_HAS_REF_TYPES
static WM_IMM uintptr_t get_ref(const uint32_t* p)
{
    uintptr_t r;
    memcpy(&r, p, sizeof(r));
    return r;
}

static WM_IMM void put_ref(uint32_t* p, uintptr_t r)
{
    for (uint32_t i = 0; i < WM_REF_SLOTS; ++i)
        p[i] = 0;
    memcpy(p, &r, sizeof(r));
}

#endif

/*
 * Slot copies are a few words: plain loops, not library calls, which some
 * ports cannot inline (ESP32 builds with -fno-builtin-memcpy). Moves only
 * ever go down the stack, so copying forward is safe.
 */
static WM_IMM void copy_slots(uint32_t* dst, const uint32_t* src, uint32_t n)
{
    while (n-- > 0)
        *dst++ = *src++;
}

static WM_IMM void zero_slots(uint32_t* dst, uint32_t n)
{
    while (n-- > 0)
        *dst++ = 0;
}

/* A signed load's value from its SIZE low bytes (a 64-bit load needs nothing). */
static WM_IMM uint64_t sign_extend(uint64_t value, uint8_t size)
{
    switch (size)
    {
        case 1: return (uint64_t)(int64_t)(int8_t)value;
        case 2: return (uint64_t)(int64_t)(int16_t)value;
        case 4: return (uint64_t)(int64_t)(int32_t)value;
        default: return value;
    }
}

/* Little-endian memory of any access size, aligned or not. */
static WM_IMM uint64_t load_bytes(const uint8_t* p, uint8_t size)
{
    uint64_t v = 0;
    switch (size)
    {
        case 1: v = *p; break;
        case 2: { uint16_t x; memcpy(&x, p, 2); v = x; break; }
        case 4: { uint32_t x; memcpy(&x, p, 4); v = x; break; }
        default: memcpy(&v, p, 8);
    }
    return v;
}

static WM_IMM void store_bytes(uint8_t* p, uint64_t v, uint8_t size)
{
    switch (size)
    {
        case 1: *p = (uint8_t)v; break;
        case 2: { uint16_t x = (uint16_t)v; memcpy(p, &x, 2); break; }
        case 4: { uint32_t x = (uint32_t)v; memcpy(p, &x, 4); break; }
        default: memcpy(p, &v, 8);
    }
}

#if WM_HAS_MMU
/* The host address of size bytes at ea of a paged memory, through the TLB, or NULL (as the fast loop's). */
static WM_ALWAYS_INLINE uint8_t* tlb_host(const WmTlb* tlb, uint32_t ea, uint32_t size, uint32_t space, int store)
{
    const WmTlbEntry* e = &tlb->entries[(ea >> WM_FRAME_LOG2) & (WM_TLB_ENTRIES - 1u)];
    uint32_t want = (ea & (WM_FRAME_MASK | (size - 1u))) | (space << 3);
    return (store ? e->wtag : e->tag) == want ? (uint8_t*)((uintptr_t)ea + e->addend) : NULL;
}

/*
 * An access of a paged memory off the register loop's own records (the
 * loop in place, and the register loop's other accesses): through the TLB,
 * filled once on a miss, else through the memory functions (unaligned,
 * across frames, no address space number). sp is before the access; the
 * result is sp after it, or NULL with *trap set.
 */
static WM_NOINLINE uint32_t* paged_access(WmTlb* tlb, WmMemory* memory, uint8_t op, uint32_t offset, uint32_t* sp,
                                          int* trap)
{
    uint8_t d = WM_ROM8(ACCESS + (op - WM_FIRST_ACCESS));
    uint8_t size = (uint8_t)(1u << (d & 3u));
    int store = op >= WM_OP_I32_STORE;
    uint8_t bytes[8];
    uint8_t* host;
    uint64_t value = 0;
    uint64_t ea;
    if (store)
    {
        if (d & 8u)
        {
            sp -= 2;
            value = get64(sp);
        }
        else
            value = *--sp;
    }
    ea = (uint64_t)*--sp + offset;
    if (ea > 0xFFFFFFFFu)
    {
        *trap = WM_FAIL_IN(wm_engine_of_store(memory->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS);
        return NULL;
    }
    /* Filled on a miss and looked up again, once. */
    for (int filled = 0;; filled = 1)
        if ((host = tlb_host(tlb, (uint32_t)ea, size, memory->space, store)) || filled ||
            wm_engine_of_store(memory->owned.store)->paging->fault_in_ram(tlb, memory, *sp, offset, size, store))
            break;
    if (store)
    {
        for (uint32_t i = 0; i < size; ++i)
            bytes[i] = (uint8_t)(value >> (8u * i));
        if (host)
            memcpy(host, bytes, size);
        else
            *trap = wm_memory_write(memory, (uint32_t)ea, bytes, size);
        return host || !*trap ? sp : NULL;
    }
    if (host)
        memcpy(bytes, host, size);
    else if ((*trap = wm_memory_read(memory, (uint32_t)ea, bytes, size)))
        return NULL;
    for (uint32_t i = 0; i < size; ++i)
        value |= (uint64_t)bytes[i] << (8u * i);
    if (d & 4u)
        value = sign_extend(value, size);
    if (d & 8u)
    {
        put64(sp, value);
        sp += 2;
    }
    else
        *sp++ = (uint32_t)value;
    return sp;
}

/* The start of a memory access whose memarg ends at pc: its opcode, back over the memarg's two LEB128 numbers. */
WM_COLD static const uint8_t* access_start(const uint8_t* pc)
{
    for (int n = 0; n < 2; ++n)
        for (--pc; WM_RD8(pc - 1) & 0x80u;)
            --pc;
    return pc - 1;
}
#endif

/* Counting bits: the compiler's builtins where it has them (an instruction on most processors), plain C elsewhere. */
#if WM_HAS_BUILTIN(__builtin_clzl) && WM_HAS_BUILTIN(__builtin_ctzl) && WM_HAS_BUILTIN(__builtin_popcountl) && \
    WM_HAS_BUILTIN(__builtin_clzll) && WM_HAS_BUILTIN(__builtin_ctzll) && WM_HAS_BUILTIN(__builtin_popcountll)
static uint32_t clz32(uint32_t x) { return x ? (uint32_t)__builtin_clzl(x) - (uint32_t)(sizeof(long) * 8u - 32u) : 32u; }
static uint32_t ctz32(uint32_t x) { return x ? (uint32_t)__builtin_ctzl(x) : 32u; }
/* The builtins in place (a function around them, inlined, changed the registers of the loop around it). */
#define popcnt32(x) ((uint32_t)__builtin_popcountl(x))
#define clz64(x) ((x) ? (uint64_t)__builtin_clzll(x) : 64u)
#define ctz64(x) ((x) ? (uint64_t)__builtin_ctzll(x) : 64u)
#define popcnt64(x) ((uint64_t)__builtin_popcountll(x))
#else
static inline uint64_t clz64(uint64_t x)
{
    uint64_t n = 0;
    for (uint64_t bit = (uint64_t)1 << 63; bit && !(x & bit); bit >>= 1)
        ++n;
    return n;
}
static inline uint64_t ctz64(uint64_t x)
{
    uint64_t n = 0;
    for (uint64_t bit = 1; bit && !(x & bit); bit <<= 1)
        ++n;
    return n;
}
static inline uint64_t popcnt64(uint64_t x)
{
    uint64_t n = 0;
    for (; x; x &= x - 1)
        ++n;
    return n;
}
static uint32_t clz32(uint32_t x) { return (uint32_t)clz64(x) - 32u; }
static uint32_t ctz32(uint32_t x) { return x ? (uint32_t)ctz64(x) : 32u; }
static inline uint32_t popcnt32(uint32_t x) { return (uint32_t)popcnt64(x); }
#endif

/* The i32 instructions with records of their own (wm_defs.def): the one definition both loops run. */
#define WM_RECORD_I32(NAME, name, OP, ARITY, EXPR)                                                             \
    static WM_ALWAYS_INLINE uint32_t i32_##name(uint32_t a, uint32_t b)                                        \
    {                                                                                                          \
        (void)b;                                                                                               \
        return (uint32_t)(EXPR);                                                                               \
    }
#include "wm_defs.def"

/* Ops whose operands are i32: results by wm_numeric. */
WM_OP uint32_t* op_i32(uint8_t op, uint8_t d, uint32_t* sp, int* trap)
{
    uint32_t b = (d & WM_NUM_BINARY) ? *--sp : 0;
    uint32_t a = *--sp;
    uint64_t r;
    uint8_t n = (uint8_t)(b & 31u);
    switch (op)
    {
#define WM_RECORD_I32(NAME, name, OP, ARITY, EXPR)                                                             \
    case OP: r = i32_##name(a, b); break;
#include "wm_defs.def"
        case WM_OP_I32_CLZ: r = clz32(a); break;
        case WM_OP_I32_CTZ: r = ctz32(a); break;
        case WM_OP_I32_POPCNT: r = popcnt32(a); break;
        case WM_OP_I32_DIV_S:
        case WM_OP_I32_DIV_U:
        case WM_OP_I32_REM_S:
        case WM_OP_I32_REM_U:
            if (b == 0)
            {
                *trap = T_DIVIDE;
                return NULL;
            }
            if (op == WM_OP_I32_DIV_S && a == 0x80000000u && b == 0xFFFFFFFFu)
            {
                *trap = T_OVERFLOW;
                return NULL;
            }
            if (op == WM_OP_I32_DIV_S)
                r = (uint32_t)((int32_t)a / (int32_t)b);
            else if (op == WM_OP_I32_DIV_U)
                r = a / b;
            else if (op == WM_OP_I32_REM_S)
                r = b == 0xFFFFFFFFu ? 0 : (uint32_t)((int32_t)a % (int32_t)b);
            else
                r = a % b;
            break;
        case WM_OP_I32_ROTL: r = (uint32_t)(a << n) | (n ? a >> (32u - n) : 0); break;
        case WM_OP_I32_ROTR: r = (uint32_t)(a >> n) | (n ? a << (32u - n) : 0); break;
        case WM_OP_I64_EXTEND_I32_S: r = (uint64_t)(int64_t)(int32_t)a; break;
        case WM_OP_I32_EXTEND8_S: r = (uint32_t)(int32_t)(int8_t)a; break;
        case WM_OP_I32_EXTEND16_S: r = (uint32_t)(int32_t)(int16_t)a; break;
#if WM_HAS_FLOAT
        case WM_OP_F32_CONVERT_I32_S:
        case WM_OP_F32_CONVERT_I32_U:
        {
            float f = op == WM_OP_F32_CONVERT_I32_S ? (float)(int32_t)a : (float)a;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            r = bits;
            break;
        }
        case WM_OP_F64_CONVERT_I32_S:
        case WM_OP_F64_CONVERT_I32_U:
        {
            double f = op == WM_OP_F64_CONVERT_I32_S ? (double)(int32_t)a : (double)a;
            memcpy(&r, &f, 8);
            break;
        }
#endif
        default: r = a; /* i64.extend_i32_u, f32.reinterpret_i32 */
    }
    if (d & WM_NUM_WIDE)
    {
        put64(sp, r);
        return sp + 2;
    }
    *sp = (uint32_t)r;
    return sp + 1;
}

#if WM_HAS_I64
/* Ops whose operands are i64. */
WM_OP uint32_t* op_i64(uint8_t op, uint8_t d, uint32_t* sp, int* trap)
{
    uint64_t b = 0;
    uint64_t a;
    uint64_t r;
    uint8_t n;
    if (d & WM_NUM_BINARY)
    {
        sp -= 2;
        b = get64(sp);
    }
    sp -= 2;
    a = get64(sp);
    n = (uint8_t)(b & 63u);
    switch (op)
    {
        /*
         * The comparisons as one == and one unsigned <: a signed one with
         * both sign bits flipped, gt and le with the operands swapped, le and
         * ge the opposite of gt and lt. On a chip of 8 bits each 64-bit
         * comparison is long code of its own; one serves them all.
         */
        case WM_OP_I64_EQZ:
        case WM_OP_I64_EQ: r = a == b; break;
        case WM_OP_I64_NE: r = a != b; break;
        case WM_OP_I64_LT_S:
        case WM_OP_I64_LT_U:
        case WM_OP_I64_GT_S:
        case WM_OP_I64_GT_U:
        case WM_OP_I64_LE_S:
        case WM_OP_I64_LE_U:
        case WM_OP_I64_GE_S:
        case WM_OP_I64_GE_U:
        {
            /* Wasm's order: lt, gt, le, ge, each signed then unsigned. */
            _Static_assert(WM_OP_I64_GE_U - WM_OP_I64_LT_S == 7 && WM_OP_I64_LE_S - WM_OP_I64_LT_S == 4, "i64 comparisons in order");
            uint8_t k = (uint8_t)(op - WM_OP_I64_LT_S);
            uint64_t t;
            if (!(k & 1u))
            {
                a ^= (uint64_t)1 << 63;
                b ^= (uint64_t)1 << 63;
            }
            k >>= 1; /* 0 lt, 1 gt, 2 le, 3 ge */
            if (k == 1u || k == 2u)
            {
                t = a;
                a = b;
                b = t;
            }
            r = (a < b) ^ (k >= 2u);
            break;
        }
        case WM_OP_I64_CLZ: r = clz64(a); break;
        case WM_OP_I64_CTZ: r = ctz64(a); break;
        case WM_OP_I64_POPCNT: r = popcnt64(a); break;
        case WM_OP_I64_ADD: r = a + b; break;
        case WM_OP_I64_SUB: r = a - b; break;
        case WM_OP_I64_MUL: r = a * b; break;
        case WM_OP_I64_DIV_S:
        case WM_OP_I64_DIV_U:
        case WM_OP_I64_REM_S:
        case WM_OP_I64_REM_U:
            if (b == 0)
            {
                *trap = T_DIVIDE;
                return NULL;
            }
            if (op == WM_OP_I64_DIV_S && a == 0x8000000000000000u && b == UINT64_MAX)
            {
                *trap = T_OVERFLOW;
                return NULL;
            }
            if (op == WM_OP_I64_DIV_S)
                r = (uint64_t)((int64_t)a / (int64_t)b);
            else if (op == WM_OP_I64_DIV_U)
                r = a / b;
            else if (op == WM_OP_I64_REM_S)
                r = b == UINT64_MAX ? 0 : (uint64_t)((int64_t)a % (int64_t)b);
            else
                r = a % b;
            break;
        case WM_OP_I64_AND: r = a & b; break;
        case WM_OP_I64_OR: r = a | b; break;
        case WM_OP_I64_XOR: r = a ^ b; break;
        case WM_OP_I64_SHL: r = a << n; break;
        case WM_OP_I64_SHR_S: r = (uint64_t)((int64_t)a >> n); break;
        case WM_OP_I64_SHR_U: r = a >> n; break;
        case WM_OP_I64_ROTR:
            /* Rotating right by n is rotating left by 64 - n. */
            n = (uint8_t)((64u - n) & 63u);
            WM_FALLTHROUGH;
        case WM_OP_I64_ROTL: r = (a << n) | (n ? a >> (64u - n) : 0); break;
        case WM_OP_I64_EXTEND8_S: r = (uint64_t)(int64_t)(int8_t)a; break;
        case WM_OP_I64_EXTEND16_S: r = (uint64_t)(int64_t)(int16_t)a; break;
        case WM_OP_I64_EXTEND32_S: r = (uint64_t)(int64_t)(int32_t)a; break;
#if WM_HAS_FLOAT
        case WM_OP_F32_CONVERT_I64_S:
        case WM_OP_F32_CONVERT_I64_U:
        {
            float f = op == WM_OP_F32_CONVERT_I64_S ? (float)(int64_t)a : (float)a;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            r = bits;
            break;
        }
        case WM_OP_F64_CONVERT_I64_S:
        case WM_OP_F64_CONVERT_I64_U:
        {
            double f = op == WM_OP_F64_CONVERT_I64_S ? (double)(int64_t)a : (double)a;
            memcpy(&r, &f, 8);
            break;
        }
#endif
        default: r = a; /* i32.wrap_i64, f64.reinterpret_i64 */
    }
    if (d & WM_NUM_WIDE)
    {
        put64(sp, r);
        return sp + 2;
    }
    *sp = (uint32_t)r;
    return sp + 1;
}

#endif
#if WM_HAS_FLOAT
/* Float to integer by kind: 0 i32, 1 u32, 2 i64, 3 u64. NaN and values out of range trap or saturate. */
static int to_integer(double x, uint8_t kind, int saturate, uint64_t* out)
{
    static const double low[] = {-2147483649.0, -1.0, 0.0, -1.0};
    static const double high[] = {2147483648.0, 4294967296.0, 9223372036854775808.0, 18446744073709551616.0};
    static const uint64_t min[] = {0x80000000u, 0, 0x8000000000000000u, 0};
    static const uint64_t max[] = {0x7FFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFFFFFFFFFu, UINT64_MAX};
    if (x != x)
    {
        if (!saturate)
            return T_REASON(INVALID_CONVERSION_TO_INTEGER);
        *out = 0;
        return 0;
    }
    /* i64's lower bound is itself representable, so it is the one compared with <. */
    if (kind == 2u ? x < -9223372036854775808.0 : x <= low[kind])
    {
        if (!saturate)
            return T_OVERFLOW;
        *out = min[kind];
        return 0;
    }
    if (x >= high[kind])
    {
        if (!saturate)
            return T_OVERFLOW;
        *out = max[kind];
        return 0;
    }
    if (kind == 0u)
        *out = (uint32_t)(int32_t)x;
    else if (kind == 1u)
        *out = (uint32_t)x;
    else if (kind == 2u)
        *out = (uint64_t)(int64_t)x;
    else
        *out = (uint64_t)x;
    return 0;
}

/* min and max: a NaN in gives a NaN out, and -0 is less than +0. */
static double min_max(double a, double b, int max)
{
    if (a != a || b != b)
        return a + b;
    if (a == 0.0 && b == 0.0)
        return (signbit(a) != 0) == max ? b : a;
    return (a < b) != max ? a : b;
}

/*
 * Ops whose operands are f32 or f64. f32 values are widened to double,
 * which is exact, and every f32 result is computed in float. Saturating
 * conversions come as 0xE0 plus their 0xFC sub-opcode.
 */
WM_OP uint32_t* op_float(uint8_t op, uint8_t d, uint32_t* sp, int* trap)
{
    int wide = (d & 3u) == WM_NUM_F64;
    uint64_t ab = 0;
    uint64_t aa;
    double a;
    double b = 0;
    uint64_t r = 0;
    double f = 0;
    int is_float = 0;
    uint8_t kind = 0;
    int saturate = 0;
    if (d & WM_NUM_BINARY)
    {
        sp -= wide ? 2 : 1;
        ab = wide ? get64(sp) : *sp;
    }
    sp -= wide ? 2 : 1;
    aa = wide ? get64(sp) : *sp;
    if (wide)
    {
        memcpy(&a, &aa, 8);
        memcpy(&b, &ab, 8);
    }
    else
    {
        float fa, fb;
        uint32_t ua = (uint32_t)aa, ub = (uint32_t)ab;
        memcpy(&fa, &ua, 4);
        memcpy(&fb, &ub, 4);
        a = fa;
        b = fb;
    }
    /* f64 compares and arithmetic sit a fixed distance after f32's. */
    switch (wide && op >= WM_OP_F64_EQ && op <= WM_OP_F64_GE ? op - 6u : wide && op >= WM_OP_F64_ABS && op <= WM_OP_F64_COPYSIGN ? op - 14u : op)
    {
        case WM_OP_F32_EQ: r = a == b; break;
        case WM_OP_F32_NE: r = a != b; break;
        case WM_OP_F32_LT: r = a < b; break;
        case WM_OP_F32_GT: r = a > b; break;
        case WM_OP_F32_LE: r = a <= b; break;
        case WM_OP_F32_GE: r = a >= b; break;
        case WM_OP_F32_ABS: r = aa & (wide ? 0x7FFFFFFFFFFFFFFFu : 0x7FFFFFFFu); break;
        case WM_OP_F32_NEG: r = aa ^ (wide ? 0x8000000000000000u : 0x80000000u); break;
        case WM_OP_F32_COPYSIGN:
        {
            uint64_t sign = wide ? 0x8000000000000000u : 0x80000000u;
            r = (aa & ~sign) | (ab & sign);
            break;
        }
        case WM_OP_F32_CEIL: f = wide ? ceil(a) : ceilf((float)a), is_float = 1; break;
        case WM_OP_F32_FLOOR: f = wide ? floor(a) : floorf((float)a), is_float = 1; break;
        case WM_OP_F32_TRUNC: f = wide ? trunc(a) : truncf((float)a), is_float = 1; break;
        case WM_OP_F32_NEAREST: f = wide ? nearbyint(a) : nearbyintf((float)a), is_float = 1; break;
        case WM_OP_F32_SQRT: f = wide ? sqrt(a) : sqrtf((float)a), is_float = 1; break;
        case WM_OP_F32_ADD: f = wide ? a + b : (double)((float)a + (float)b), is_float = 1; break;
        case WM_OP_F32_SUB: f = wide ? a - b : (double)((float)a - (float)b), is_float = 1; break;
        case WM_OP_F32_MUL: f = wide ? a * b : (double)((float)a * (float)b), is_float = 1; break;
        case WM_OP_F32_DIV: f = wide ? a / b : (double)((float)a / (float)b), is_float = 1; break;
        case WM_OP_F32_MIN: f = min_max(a, b, 0), is_float = 1; break;
        case WM_OP_F32_MAX: f = min_max(a, b, 1), is_float = 1; break;
        case WM_OP_I32_TRUNC_F32_S: case WM_OP_I32_TRUNC_F64_S: kind = 0; goto convert;
        case WM_OP_I32_TRUNC_F32_U: case WM_OP_I32_TRUNC_F64_U: kind = 1; goto convert;
        case WM_OP_I64_TRUNC_F32_S: case WM_OP_I64_TRUNC_F64_S: kind = 2; goto convert;
        case WM_OP_I64_TRUNC_F32_U: case WM_OP_I64_TRUNC_F64_U: kind = 3; goto convert;
        case 0xE0: case 0xE2: kind = 0, saturate = 1; goto convert;
        case 0xE1: case 0xE3: kind = 1, saturate = 1; goto convert;
        case 0xE4: case 0xE6: kind = 2, saturate = 1; goto convert;
        case 0xE5: case 0xE7: kind = 3, saturate = 1; goto convert;
        case WM_OP_F32_DEMOTE_F64: /* f32.demote_f64 */
        case WM_OP_F64_PROMOTE_F32: /* f64.promote_f32 */
            f = a, is_float = 1;
            break;
        default: r = aa; /* reinterpret */
    }
    if (0)
    {
    convert:
        if ((*trap = to_integer(a, kind, saturate, &r)))
            return NULL;
    }
    if (is_float)
    {
        /* The result type decides the width. */
        if (d & WM_NUM_WIDE)
            memcpy(&r, &f, 8);
        else
        {
            float g = (float)f;
            uint32_t bits;
            memcpy(&bits, &g, 4);
            r = bits;
        }
    }
    if (d & WM_NUM_WIDE)
    {
        put64(sp, r);
        return sp + 2;
    }
    *sp = (uint32_t)r;
    return sp + 1;
}
#endif

static uint32_t grow_table(WmTable* t, uint32_t delta, uintptr_t init)
{
    uint32_t old = t->size;
    uint32_t size = old + delta;
    uintptr_t* elems;
    if (delta > 10000000u || size > 10000000u || (t->max != WM_NONE && size > t->max))
        return WM_NONE;
    /* The store's host says how much its programs may have (decision 25). */
    if (!wm_store_may_grow(t->store, WM_EXTERN_TABLE, (size_t)delta * sizeof(uintptr_t)))
        return WM_NONE;
    elems = (uintptr_t*)wm_realloc(t->elems, ((size_t)size + 1u) * sizeof(uintptr_t));
    if (!elems)
        return WM_NONE;
    for (uint32_t i = old; i < size; ++i)
        elems[i] = init;
    t->elems = elems;
    t->size = size;
    return old;
}

uint32_t wm_table_grow(WmTable* table, uint32_t delta) { return grow_table(table, delta, 0); }

/* A helper's trap: noted in *trap, and NULL for the stack. */
static uint32_t* trapped(int* trap, int e)
{
    *trap = e;
    return NULL;
}

/*
 * The bulk memory and table instructions after 0xFC: all but the saturating
 * conversions. The stack after it, or NULL and *trap, as the numeric helpers.
 */
static uint32_t* misc(WmInstance* inst, uint32_t sub, const uint8_t** pc, uint32_t* sp, int* trap)
{
    WmMemory* memory = inst->memory;
    wm_size mem_size = memory ? WM_MEMORY_SIZE(memory) : 0;
    uint32_t a = 0;
    int result = 0;
#if WM_HAS_REF_TYPES
    uint32_t b;
    WmTable* t = NULL;
#endif
    if (sub == WM_FC_MEMORY_INIT || sub == WM_FC_DATA_DROP || sub == WM_FC_TABLE_INIT || sub == WM_FC_ELEM_DROP)
        a = wm_leb_u32(pc);
#if WM_HAS_REF_TYPES
    if (sub >= WM_FC_TABLE_INIT && sub != WM_FC_ELEM_DROP)
        t = inst->tables[wm_leb_u32(pc)];
#endif
    switch (sub)
    {
        case WM_FC_MEMORY_INIT:
        {
            const WmDataSegment* s = &inst->module->datas[a];
            uint32_t n = sp[-1], src = sp[-2], dst = sp[-3];
            uint32_t size = inst->data_dropped[a] ? 0 : s->size;
            ++*pc;
            sp -= 3;
            if (wm_out_of_bounds(src, n, size) || wm_out_of_bounds(dst, n, mem_size))
                return trapped(trap, WM_FAIL_IN(wm_engine_of_store(inst->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS));
#if WM_HAS_MMU
            if ((result = wm_memory_write(memory, dst, s->data + src, n)))
                return trapped(trap, result);
#else
            for (uint32_t i = 0; i < n; ++i)
                memory->data[dst + i] = WM_RD8(s->data + src + i);
#endif
            break;
        }
        case WM_FC_DATA_DROP: inst->data_dropped[a] = 1; break;
        case WM_FC_MEMORY_COPY:
        case WM_FC_MEMORY_FILL:
        {
            uint32_t n = sp[-1], src = sp[-2], dst = sp[-3];
            *pc += sub == WM_FC_MEMORY_COPY ? 2 : 1;
            sp -= 3;
            if (wm_out_of_bounds(dst, n, mem_size) || (sub == WM_FC_MEMORY_COPY && wm_out_of_bounds(src, n, mem_size)))
                return trapped(trap, WM_FAIL_IN(wm_engine_of_store(inst->owned.store), OUT_OF_BOUNDS_MEMORY_ACCESS));
#if WM_HAS_MMU
            if ((result = sub == WM_FC_MEMORY_COPY ? wm_memory_copy(memory, dst, src, n) : wm_memory_fill(memory, dst, (uint8_t)src, n)))
                return trapped(trap, result);
#else
            if (sub == WM_FC_MEMORY_COPY)
                memmove(memory->data + dst, memory->data + src, n);
            else
                memset(memory->data + dst, (int)(uint8_t)src, n);
#endif
            break;
        }
#if WM_HAS_REF_TYPES
        case WM_FC_TABLE_INIT:
            sp -= 3;
            result = wm_table_init(inst, a, t, sp[0], sp[1], sp[2]);
            break;
        case WM_FC_ELEM_DROP: inst->elem_dropped[a] = 1; break;
        case WM_FC_TABLE_COPY:
        {
            WmTable* src_table = inst->tables[wm_leb_u32(pc)];
            uint32_t n = sp[-1], src = sp[-2], dst = sp[-3];
            sp -= 3;
            if (wm_out_of_bounds(src, n, src_table->size) || wm_out_of_bounds(dst, n, t->size))
                return trapped(trap, WM_FAIL_IN(wm_engine_of_store(inst->owned.store), OUT_OF_BOUNDS_TABLE_ACCESS));
            memmove(t->elems + dst, src_table->elems + src, (size_t)n * sizeof(uintptr_t));
            break;
        }
        case WM_FC_TABLE_GROW:
            b = *--sp;
            sp -= WM_REF_SLOTS;
            *sp = grow_table(t, b, get_ref(sp));
            ++sp;
            break;
        case WM_FC_TABLE_SIZE: *sp++ = t->size; break;
        case WM_FC_TABLE_FILL:
        {
            uintptr_t value;
            b = *--sp;
            sp -= WM_REF_SLOTS;
            value = get_ref(sp);
            a = *--sp;
            if (wm_out_of_bounds(a, b, t->size))
                return trapped(trap, WM_FAIL_IN(wm_engine_of_store(inst->owned.store), OUT_OF_BOUNDS_TABLE_ACCESS));
            for (uint32_t k = 0; k < b; ++k)
                t->elems[a + k] = value;
            break;
        }
#endif
    }
    return result ? trapped(trap, result) : sp;
}

/*
 * A trap's exit: one cold function notes the function and the calls it was
 * in (wm_trace) and returns the failure. After a host function, a trap in a
 * call it made is already noted.
 */
static WM_COLD int trapped_at(WmRuntime* rt, const WmCode* code, WmInstance* inst, int e)
{
    rt->trap_code = code;
    rt->trap_inst = inst;
    rt->trap_depth = rt->depth;
    return e;
}
#define TRAP(e) return trapped_at(rt, code, inst, (e))

/*
 * A trap of a loop's own, by its reason: each place calls this one cold
 * function, which notes where and fails with the reason, so a place is a
 * constant and a call, with nothing shared between the places for the
 * compiler to keep in a register across the loop. The failure is taken
 * here, not at the place: a call there keeps the place in the loop's way
 * (decision 39). A reason fits 16 bits, two registers fewer on 8 bits.
 */
static WM_COLD int trapped_with(WmRuntime* rt, const WmCode* code, WmInstance* inst, uint16_t reason)
{
    rt->trap_code = code;
    rt->trap_inst = inst;
    rt->trap_depth = rt->depth;
    return wm_fail_with_in(wm_runtime_engine(rt), reason);
}
#define TRAP_WITH(reason) return trapped_with(rt, code, inst, (reason))
/* A numeric helper's trap (T_REASON): its reason, or its failure as it is. */
#if WM_STORE_BYTES
#define TRAP_NUMERIC(trap) TRAP_WITH((uint16_t)(-T_LATER - (trap)))
#else
#define TRAP_NUMERIC(trap) TRAP(trap)
#endif
#define TRACE_CLEAR() (rt->trap_code = NULL)
#define TRAP_AFTER_HOST(e)                                                                                     \
    do                                                                                                         \
    {                                                                                                          \
        if (!rt->trap_code)                                                                                    \
            TRAP(e);                                                                                           \
        return (e);                                                                                            \
    } while (0)

/*
 * The loop in place: room for the frame just made (the frames have one more
 * than max_frames) and the stack below END, grown when there is none
 * (decision 27); fp and sp go through rt->saved, which the growing moves,
 * so nothing more lives across the call. A trap when it cannot grow.
 */
#if WM_STACK_START
#define NEED_ROOM(END)                                                                                         \
    do                                                                                                         \
    {                                                                                                          \
        if (WM_UNLIKELY(rt->depth > rt->max_frames || (END) > rt->stack_end))                                  \
        {                                                                                                      \
            rt->saved.fp = fp;                                                                                 \
            rt->saved.sp = sp;                                                                                 \
            if ((trap = wm_stack_room(rt, (size_t)((END) - rt->stack), rt->depth)))                            \
                TRAP(trap);                                                                                    \
            fp = rt->saved.fp;                                                                                 \
            sp = rt->saved.sp;                                                                                 \
        }                                                                                                      \
    } while (0)
#else
#define NEED_ROOM(END)                                                                                         \
    do                                                                                                         \
    {                                                                                                          \
        if (rt->depth > rt->max_frames || (END) > rt->stack_end)                                               \
            TRAP(WM_FAIL_IN(wm_runtime_engine(rt), CALL_STACK_EXHAUSTED));                                     \
    } while (0)
#endif

#if WM_PROFILE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#if WM_PREDECODE
static const char* const g_record_names[WM_R_COUNT] = {
#define WM_REC(NAME, name) #name,
#include "wm_defs.def"
};
#endif

typedef struct WmInstructionProfile
{
    uint64_t ops[256];
    /* Opcodes run by the fast loop's shared numeric and access records. */
    uint64_t shared[256];
    int started;
#if WM_PREDECODE
    uint64_t records[WM_R_COUNT];
    /* The previous record's kind first, WM_R_COUNT for none yet. */
    uint64_t pairs[WM_R_COUNT + 1u][WM_R_COUNT];
    /* Kinds by their handler's offset (wm_exec_fast.c.h). */
    uint8_t kinds[65536];
    uint8_t previous;
#endif
} WmInstructionProfile;

static WmInstructionProfile instruction_profile;

static void profile_write(void)
{
    const char* name = getenv("WM_PROFILE_FILE");
    char path[512];
    FILE* f;
    if (!name)
        return;
    snprintf(path, sizeof(path), "%s.%ld", name, (long)getpid());
    if (!(f = fopen(path, "w")))
        return;
#if WM_PREDECODE
    for (uint32_t k = 0; k < WM_R_COUNT; ++k)
        if (instruction_profile.records[k])
            fprintf(f, "record %s %llu\n", g_record_names[k], (unsigned long long)instruction_profile.records[k]);
    for (uint32_t a = 0; a < WM_R_COUNT; ++a)
        for (uint32_t b = 0; b < WM_R_COUNT; ++b)
            if (instruction_profile.pairs[a][b])
                fprintf(f, "pair %s %s %llu\n", g_record_names[a], g_record_names[b],
                        (unsigned long long)instruction_profile.pairs[a][b]);
#endif
    for (uint32_t op = 0; op < 256; ++op)
        if (instruction_profile.ops[op])
            fprintf(f, "op 0x%02X %llu\n", (unsigned)op, (unsigned long long)instruction_profile.ops[op]);
    for (uint32_t op = 0; op < 256; ++op)
        if (instruction_profile.shared[op])
            fprintf(f, "shared 0x%02X %llu\n", (unsigned)op, (unsigned long long)instruction_profile.shared[op]);
    fclose(f);
}

static void profile_start(void)
{
    if (!instruction_profile.started)
    {
        instruction_profile.started = 1;
#if WM_PREDECODE
        instruction_profile.previous = WM_R_COUNT;
#endif
        atexit(profile_write);
    }
}

#define WM_PROFILE_OP(op) (++instruction_profile.ops[op])
#define WM_PROFILE_SHARED(op) (++instruction_profile.shared[op])
#define WM_PROFILE_RECORD(offset)                                                                              \
    do                                                                                                         \
    {                                                                                                          \
        uint8_t kind_ = instruction_profile.kinds[offset];                                                   \
        ++instruction_profile.records[kind_];                                                                \
        ++instruction_profile.pairs[instruction_profile.previous][kind_];                                    \
        instruction_profile.previous = kind_;                                                                \
    } while (0)
#else
#define WM_PROFILE_OP(op) ((void)0)
#define WM_PROFILE_SHARED(op) ((void)0)
#define WM_PROFILE_RECORD(offset) ((void)0)
#endif

#if WM_PREDECODE
/*
 * Records for a function about to run, in a module that runs predecoded
 * (decision 21): NULL when it has them; WM_STOP_CODE_ALONE when it runs in place
 * by itself, its side table made, because the runtime makes no code or its
 * records found no room after the cache let go what it could. Any other
 * error ends the call.
 */
static int code_or_alone(const WmFast* fast, WmRuntime* rt, WmCode* code, WmInstance* inst)
{
    WmTail* tail;
    int result;
    if (code->records || rt->makes_code)
    {
        result = fast->load(inst->module, code);
        if (result != -WM_ENOMEM)
            return result;
    }
    if ((result = fast->side(inst->module, code, &tail)))
        return result;
    return WM_STOP_CODE_ALONE;
}
#endif

#if WM_PREDECODE
/*
 * A call the register loop stopped at the callee's start for want of room
 * (decision 27), or resumed there after a wait for memory: the frames and
 * the stack grown to hold it, the callee's locals zeroed as the loop would
 * have; it goes on from its start. Past the limits, or in a call a host
 * function made (its pointers into the stack), the call stack is exhausted;
 * short of heap, it stays there and waits (WM_STOP_MEMORY, decision 26).
 */
static int grow_for_call(WmRuntime* rt)
{
    const WmCode* c = rt->saved.code;
    size_t need = (size_t)(rt->saved.sp - rt->stack) + c->max_stack;
    int short_stack = rt->saved.sp + c->max_stack > rt->stack_end;
    if (need > rt->stack_limit || rt->depth > rt->frames_limit || (short_stack && rt->nesting > 1u))
        return WM_FAIL_IN(wm_runtime_engine(rt), CALL_STACK_EXHAUSTED);
    if ((short_stack || rt->depth > rt->max_frames) && wm_stack_room(rt, need, rt->depth))
        return WM_STOP_MEMORY;
    zero_slots(rt->saved.fp + c->param_slots, c->local_slots);
    return 0;
}

/*
 * The outermost call's function found no heap for its code at its start:
 * it stays there, as a call the register loop stopped for room, and waits
 * (WM_STOP_MEMORY, decision 26); resumed, it is grown for and tries again.
 */
static int wait_at_start(WmRuntime* rt, WmCode* code, WmInstance* inst)
{
    rt->saved.entry_depth = rt->depth;
    rt->saved.code = code;
    rt->saved.inst = inst;
    rt->saved.pc = NULL;
    rt->saved.st = NULL;
    rt->saved.fp = rt->sp;
    rt->saved.sp = rt->sp + code->param_slots + code->local_slots;
    rt->saved.inplace = 0;
    rt->suspended = 1;
    return WM_STOP_MEMORY;
}
#endif

#include "wm_exec_fast.c.h"
#include "wm_exec_inplace.c.h"
