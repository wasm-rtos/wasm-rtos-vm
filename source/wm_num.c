/* 64-bit integers, floats and conversions: numbers of the WebAssembly opcodes, one function each. */
#include "wm_internal.h"
#if WM_TWO_SLOTS
uint64_t wm_alu64(unsigned k, uint64_t x, uint64_t y)
{
    uint64_t n = 0;
    unsigned s = (unsigned)y & 63;
    switch (k) {
    case K_ADD: return x + y;
    case K_SUB: return x - y;
    case K_MUL: return x * y;
    case K_AND: return x & y;
    case K_OR: return x | y;
    case K_XOR: return x ^ y;
    case K_SHL: return x << s;
    case K_SHRS: return (uint64_t)((int64_t)x >> s);
    case K_SHRU: return x >> s;
    case K_ROTR: s = -s & 63; /* fall through */
    case K_ROTL: return x << s | x >> (-s & 63);
    case K_CLZ: for (n = 64; x; x >>= 1) --n; return n;
    case K_CTZ: if (!x) return 64; for (; !(x & 1); x >>= 1) ++n; return n;
    case K_POPCNT: for (; x; x &= x - 1) ++n; return n;
    case K_EXT8: return (uint64_t)(int64_t)(int8_t)x;
    case K_EXT16: return (uint64_t)(int64_t)(int16_t)x;
    case K_EXT32: return (uint64_t)(int64_t)(int32_t)x;
    case K_EQ: return x == y;
    case K_NE: return x != y;
    case K_LTS: return (int64_t)x < (int64_t)y;
    case K_GES: return (int64_t)x >= (int64_t)y;
    case K_LTU: return x < y;
    case K_GEU: return x >= y;
    case K_GTS: return (int64_t)x > (int64_t)y;
    case K_LES: return (int64_t)x <= (int64_t)y;
    case K_GTU: return x > y;
    case K_LEU: return x <= y;
    case K_DIVS: return (uint64_t)((int64_t)x / (int64_t)y);
    case K_DIVU: return x / y;
    case K_REMS: return y == ~(uint64_t)0 ? 0 : (uint64_t)((int64_t)x % (int64_t)y);
    case K_REMU: return x % y;
    default: return y;
    }
}
#if WM_HAS_FLOAT
#include <math.h>
/* Floats and their bits; a result that is no number is always the same one, so that programs give the same bits on every chip. */
static float f32(const uint32_t* p) { union { uint32_t x; float v; } u = {*p}; return u.v; }
static double f64(const uint32_t* p) { union { uint64_t x; double v; } u = {(uint64_t)p[1] << 32 | p[0]}; return u.v; }
/* Seen by the bits: a compiler was met that drops v != v after a square root. */
static void put32(uint32_t* p, float v) { union { float v; uint32_t x; } u = {v}; *p = (u.x & 0x7FFFFFFFu) > 0x7F800000u ? WM_NAN32 : u.x; }
static void put64(uint32_t* p, double v)
{
    union { double v; uint64_t x; } u = {v};
    if ((u.x & 0x7FFFFFFFFFFFFFFFu) > 0x7FF0000000000000u)
        u.x = (uint64_t)WM_NAN64_HIGH << 32;
    p[0] = (uint32_t)u.x, p[1] = (uint32_t)(u.x >> 32);
}
/* A float to an integer of BITS bits; trap: WM_TRAP_OF, or saturate. */
static int to_int(double v, unsigned bits, int is_signed, int sat, uint64_t* out)
{
    double top = bits == 32 ? 4294967296.0 : 18446744073709551616.0, low = -1.0;
    uint64_t max = bits == 32 ? 0xFFFFFFFFu : ~(uint64_t)0, min = 0;
    if (is_signed) { top /= 2; low = -top; max >>= 1; min = max + 1; }
    if (v != v) { *out = 0; return sat ? 0 : WM_TRAP_OF(INVALID_CONVERSION_TO_INTEGER); }
    v = trunc(v);
    if (v >= top) { *out = max; return sat ? 0 : WM_TRAP_OF(INTEGER_OVERFLOW); }
    if (is_signed ? v < low : v <= low) { *out = min; return sat ? 0 : WM_TRAP_OF(INTEGER_OVERFLOW); }
    *out = is_signed ? (uint64_t)(int64_t)v : (uint64_t)v;
    return 0;
}
#endif
int wm_fn(uint32_t op, uint32_t* d, const uint32_t* a, const uint32_t* b)
{
    uint64_t v;
    switch (op) {
    case 0xA7: d[0] = a[0]; return 0;
    case 0xAC: v = (uint64_t)(int64_t)(int32_t)a[0]; break;
    case 0xAD: v = a[0]; break;
#if WM_HAS_FLOAT
#define CMPF(N, G) case N: *d = G(a) == G(b); return 0; case N + 1: *d = G(a) != G(b); return 0; case N + 2: *d = G(a) < G(b); return 0; \
    case N + 3: *d = G(a) > G(b); return 0; case N + 4: *d = G(a) <= G(b); return 0; case N + 5: *d = G(a) >= G(b); return 0;
    CMPF(0x5B, f32) CMPF(0x61, f64)
    case 0x8B: *d = a[0] & 0x7FFFFFFFu; return 0;
    case 0x8C: *d = a[0] ^ 0x80000000u; return 0;
    case 0x98: *d = (a[0] & 0x7FFFFFFFu) | (b[0] & 0x80000000u); return 0;
    case 0x99: { uint32_t l = a[0], h = a[1] & 0x7FFFFFFFu; d[0] = l, d[1] = h; return 0; }
    case 0x9A: { uint32_t l = a[0], h = a[1] ^ 0x80000000u; d[0] = l, d[1] = h; return 0; }
    case 0xA6: { uint32_t l = a[0], h = (a[1] & 0x7FFFFFFFu) | (b[1] & 0x80000000u); d[0] = l, d[1] = h; return 0; }
#define ARITH(N, G, PUT, SFX) case N: PUT(d, ceil##SFX(G(a))); return 0; case N + 1: PUT(d, floor##SFX(G(a))); return 0; \
    case N + 2: PUT(d, trunc##SFX(G(a))); return 0; case N + 3: PUT(d, rint##SFX(G(a))); return 0; case N + 4: PUT(d, sqrt##SFX(G(a))); return 0; \
    case N + 5: PUT(d, G(a) + G(b)); return 0; case N + 6: PUT(d, G(a) - G(b)); return 0; case N + 7: PUT(d, G(a) * G(b)); return 0; \
    case N + 8: PUT(d, G(a) / G(b)); return 0; \
    case N + 9: PUT(d, G(a) != G(a) || G(b) != G(b) ? G(a) + G(b) : G(a) == G(b) ? (signbit(G(a)) ? G(a) : G(b)) : G(a) < G(b) ? G(a) : G(b)); return 0; \
    case N + 10: PUT(d, G(a) != G(a) || G(b) != G(b) ? G(a) + G(b) : G(a) == G(b) ? (signbit(G(a)) ? G(b) : G(a)) : G(a) > G(b) ? G(a) : G(b)); return 0;
    ARITH(0x8D, f32, put32, f) ARITH(0x9B, f64, put64, )
    case 0xB2: put32(d, (float)(int32_t)a[0]); return 0;
    case 0xB3: put32(d, (float)a[0]); return 0;
    case 0xB4: put32(d, (float)(int64_t)((uint64_t)a[1] << 32 | a[0])); return 0;
    case 0xB5: put32(d, (float)((uint64_t)a[1] << 32 | a[0])); return 0;
    case 0xB6: put32(d, (float)f64(a)); return 0;
    case 0xB7: put64(d, (int32_t)a[0]); return 0;
    case 0xB8: put64(d, a[0]); return 0;
    case 0xB9: put64(d, (double)(int64_t)((uint64_t)a[1] << 32 | a[0])); return 0;
    case 0xBA: put64(d, (double)((uint64_t)a[1] << 32 | a[0])); return 0;
    case 0xBB: put64(d, f32(a)); return 0;
    default: {
        /* A8..B1 trap, and 0x100 + 0..7 (FC 0..7) saturate. */
        int sat = op >= 0x100, i64, from64, r;
        unsigned n = sat ? op - 0x100 : op >= 0xAE ? op - 0xAE + 4 : op - 0xA8;
        i64 = n >= 4, from64 = n >> 1 & 1;
        r = to_int(from64 ? f64(a) : f32(a), i64 ? 64 : 32, !(n & 1), sat, &v);
        if (r) return r;
        if (!i64) { d[0] = (uint32_t)v; return 0; }
        break;
    }
#else
    default: return WM_TRAP_OF(ILLEGAL_INSTRUCTION);
#endif
    }
    d[0] = (uint32_t)v, d[1] = (uint32_t)(v >> 32);
    return 0;
}
#endif
