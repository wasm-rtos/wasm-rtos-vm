/* What the loops compute of 32 bits: once, for every form of an operation. */
#ifndef WM_NUM_H
#define WM_NUM_H
#include "wm_internal.h"

static inline uint32_t rotl32(uint32_t x, uint32_t n) { return n &= 31, x << n | x >> (-n & 31); }
static inline uint32_t clz32(uint32_t x) {
#if WM_HAS_BUILTIN(__builtin_clzl)
    return x ? (uint32_t)__builtin_clzl(x) - (sizeof(long) * 8 - 32) : 32;
#endif
    uint32_t n = 32; while (x) x >>= 1, --n; return n;
}
static inline uint32_t pop32(uint32_t x) { uint32_t n = 0; while (x) x &= x - 1, ++n; return n; }
static WM_ALWAYS_INLINE uint32_t wm_alu(unsigned k, uint32_t x, uint32_t y)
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
#endif
