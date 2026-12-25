/* A module's words (wm_tape.h) as the bytes it runs (wm_tape_code.h). */
#include "wm_internal.h"
#include "wm_tape_code.h"
typedef struct { uint8_t* out; uint32_t n; } Out;
static void b1(Out* o, uint32_t v) { if (o->out) o->out[o->n] = (uint8_t)v; ++o->n; }
static void b2(Out* o, uint32_t v) { b1(o, v), b1(o, v >> 8); }
static void b4(Out* o, uint32_t v) { b2(o, v), b2(o, v >> 16); }
static int small(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v == v; }
/* Where the code goes: over the module's own bytes when they may be written, no further than was read; else a block of its own. */
int wm_sink_put(WmSink* k, const uint8_t* read)
{
    uint32_t room = k->over ? (uint32_t)(read - k->to) : WM_NONE, ready;
    if (!k->over && k->n + 3u > k->cap) {
        uint8_t* more = (uint8_t*)wm_module_realloc(k->m, k->to, k->n + 3u);
        if (!more) return 1;
        k->to = more; k->cap = k->n + 3u;
    }
    ready = k->n < room ? k->n : room;
    if (ready > k->put) {
        memcpy(k->to + k->put, k->held, ready - k->put);
        memmove(k->held, k->held + (ready - k->put), k->n - ready);
        k->put = ready;
    }
    return 0;
}
/* All read, up to END. Code longer than what it replaces moves to a block. */
int wm_sink_end(WmSink* k, const uint8_t* end)
{
    if (k->over && k->n + 3u > (uint32_t)(end - k->to)) {
        uint8_t* all = (uint8_t*)wm_module_malloc(k->m, k->n + 3u);
        if (!all) return 1;
        memcpy(all, k->to, k->put); memcpy(all + k->put, k->held, k->n - k->put);
        k->to = all; k->over = 0; k->put = k->n;
    } else {
        if (wm_sink_put(k, end)) return 1;
        if (!k->over) { uint8_t* less = (uint8_t*)wm_module_realloc(k->m, k->to, k->n + 3u); if (less) k->to = less; }
    }
    return 0;
}
static uint8_t* sink_room(WmSink* k, uint32_t len)
{
    uint32_t need = k->n - k->put + len;
    if (need > k->held_cap) {
        uint8_t* more = (uint8_t*)wm_module_realloc(k->m, k->held, need);
        if (!more) return NULL;
        k->held = more; k->held_cap = need;
    }
    return k->held + (k->n - k->put);
}
/* One more of the map of places (WmCodeWalk). */
static int told(WmSink* k, uint32_t far)
{
    if (k->map_n + 3u > k->map_cap) {
        uint8_t* more = (uint8_t*)wm_module_realloc(k->m, k->map, k->map_cap + k->map_cap / 2u + 32u);
        if (!more) return 0;
        k->map = more; k->map_cap += k->map_cap / 2u + 32u;
    }
    for (; far > 127u; far >>= 7) k->map[k->map_n++] = (uint8_t)(far | 128u);
    k->map[k->map_n++] = (uint8_t)far;
    return 1;
}
int wm_sink_begin(WmSink* k) { uint8_t* p = sink_room(k, 3); if (!p) return 1; p[0] = OP_TRAP, p[1] = 0, p[2] = OP_BACK; k->n = 3; return 0; }
/* What the pieces without a place that follow the segment before AT cost at most: jumps with values to move, to the function's end. */
static uint32_t spare(const WmTape* t, uint32_t at)
{
    uint32_t most = 0, c;
    for (; at < t->n; ++at) {
        uint32_t w = t->words[at];
        if ((uint8_t)w != OP_SEG || wm_tape_cost(t, at) == 15u) continue;
        if (w >> WM_SEG_AT) break;
        c = w >> 8 & WM_SEG_COST;
        if (c > most) most = c;
    }
    return most;
}
/* One function, words FROM on. 0, or 1: no memory, 2: too big. */
int wm_pack(const WmTape* t, uint32_t from, WmSink* sink)
{
    uint32_t n = t->n, len = 0, was = 0, bad = 0, no_heap = 0;
    uint16_t* map = (uint16_t*)wm_module_malloc(sink->m, (size_t)(n + 1u) * 3u); uint8_t* near;
    Out o = {NULL, 0};
    if (!map) return 1;
    near = (uint8_t*)(map + n + 1u);
    memset(map, 0, (size_t)(n + 1u) * 3u);
    /* First as if every way were long, then with what is near said in a byte, until nothing gets shorter; then written. */
    for (int pass = 0, more = 1; more; pass = pass == 2 ? 3 : pass == 0 ? 1 : was == len ? 2 : 1, more = pass != 3) {
        was = len;
        if (was > 65535u) { wm_free(map); return 2; }
        uint32_t locals = 0, place = 0;
        uint8_t prev = OP_SEG; /* the last operation: whether control goes on past it */
        if (pass == 2 && !(o.out = sink_room(sink, len))) { wm_free(map); return 1; }
        o.n = 0;
/* Once near always near: from then on everything only comes closer. */
#define NEAR_BY(TO, FROM) (near[at] || (pass == 1 && (int32_t)(map[TO] - (o.n + (FROM))) >= -128 && (int32_t)(map[TO] - (o.n + (FROM))) < 128 && (near[at] = 1)))
#define WAY(TO) do { uint32_t d_ = map[TO] - o.n; if (pass == 2 && !small(d_)) bad = 1; b2(&o, d_); } while (0)
        for (uint32_t at = from, k; at < n; at += k) {
            uint32_t w = t->words[at], w1 = at + 1 < n ? t->words[at + 1] : 0, w2 = at + 2 < n ? t->words[at + 2] : 0, a = w >> 8 & 255, b = w >> 16 & 255, c = w >> 24, h = w >> 16;
            uint8_t op = (uint8_t)w, kind = op & 31, form = op & (F_IMM | F_LIT); int was_nop = 0;
            k = 1; map[at] = (uint16_t)o.n;
            if (op < 96 || (op >= F_BR && kind >= K_EQ && kind <= K_LEU && op < OP_ALU2)) {
                int br = op >= F_BR, y = kind == K_Y, un = kind == K_CLZ || kind == K_CTZ || kind == K_POPCNT || kind == K_EXT8 || kind == K_EXT16;
                if (form == F_LIT) {
                    k = 2;
                    if (br) { k = 3; if (small(w1)) { b1(&o, op), b1(&o, a), b2(&o, w1); } else { b1(&o, OP_WIDE_BR), b1(&o, kind), b1(&o, a), b4(&o, w1); } WAY(w2 >> 8); }
                    else if (y) { if (small(w1)) b1(&o, op), b1(&o, c), b2(&o, w1); else b1(&o, OP_LIT32), b1(&o, c), b4(&o, w1); }
                    else if (small(w1)) b1(&o, op), b1(&o, a), b1(&o, c), b2(&o, w1);
                    else b1(&o, OP_WIDE), b1(&o, kind), b1(&o, a), b1(&o, c), b4(&o, w1);
                } else if (op == (K_ADD | F_IMM) && a == c) b1(&o, OP_ADDI2), b1(&o, a), b1(&o, b);
                else {
                    b1(&o, op); if (!y) b1(&o, a); if (!un) b1(&o, b);
                    if (br) { k = 2; WAY(w1 >> 8); } else b1(&o, c);
                }
            } else if (op >= OP_LOAD_WRITE && op < OP_LOAD_WRITE + 5) { b1(&o, OP_LD + op - OP_LOAD_WRITE), b1(&o, a), b1(&o, b), b1(&o, c); map[at + 1] = o.n; k = 2; }
            else if (op >= OP_LDF && op < OP_LDF + 8) { k = 2; if (w1 < 65536) b1(&o, op), b1(&o, a), b1(&o, c), b2(&o, w1); else b1(&o, OP_LDW), b1(&o, op & 7), b1(&o, a), b1(&o, c), b4(&o, w1); }
            else if (op >= OP_ALU2 || (op >= OP_FAR && op < OP_FAR + 8) || (op >= OP_LD && op < OP_LDF) || op == OP_MASK8) b4(&o, w);
            else switch (op) {
            case OP_EXTU8: case OP_EXTU16: b1(&o, op), b1(&o, a), b1(&o, c); break;
            case OP_IF_ZERO: case OP_IF_NONZERO:
                if (NEAR_BY(w >> 12, 2)) { b1(&o, op == OP_IF_ZERO ? OP_IF_ZERO8 : OP_IF_NONZERO8), b1(&o, a & 15); b1(&o, map[w >> 12] - o.n); break; }
                b1(&o, op), b1(&o, a & 15); WAY(w >> 12); break;
            case OP_SEG: {
                uint32_t cost = w >> 8 & WM_SEG_COST;
                if (!wm_op_ends(prev) || prev == OP_SEG) b1(&o, OP_SEG);
                map[at] = (uint16_t)o.n;
                if (pass == 2 && w >> WM_SEG_AT && cost) { if ((w >> WM_SEG_AT) < place) bad = 1; else if (!told(sink, (w >> WM_SEG_AT) - place)) no_heap = 1; place = w >> WM_SEG_AT; }
                if (w >> WM_SEG_AT || !cost) { uint32_t to_come = spare(t, at + 1u); b1(&o, cost); if (cost && to_come) b1(&o, OP_SPARE), b1(&o, to_come); } else b1(&o, 0), b1(&o, OP_PAY), b1(&o, cost); break; }
            case OP_NOP: was_nop = 1; break;
            case OP_JMP: if (NEAR_BY(w >> 8, 1)) { b1(&o, OP_JMP8); b1(&o, map[w >> 8] - o.n); break; } b1(&o, op); WAY(w >> 8); break;
            case OP_BRTAB: b1(&o, op), b1(&o, a), b2(&o, h); for (uint32_t i = 0; i <= h; ++i) { map[at + 1 + i] = o.n; WAY(t->words[at + 1 + i] >> 8); } k = h + 2; break;
            case OP_CALL: { uint32_t f = w1; k = 2; if (f > 65535) bad = 1; if (f < 256 && w >> 8 < 256) { b1(&o, OP_CALL8), b1(&o, a), b1(&o, f); break; } if (w >> 8 < 256) b1(&o, op), b1(&o, a); else b1(&o, OP_CALL_FAR), b2(&o, w >> 8); b2(&o, f); break; }
            case OP_CALLI: k = 2; b1(&o, op), b1(&o, a), b2(&o, h), b4(&o, w1); break;
            case OP_ENTER: k = 2; locals = a + h; if (h < 256 && (w1 & 0xFFFF) < 256) /* never a wide one */ b1(&o, op), b1(&o, a), b1(&o, h), b1(&o, w1); else b1(&o, OP_ENTER_FAR), b1(&o, a), b2(&o, h), b2(&o, w1); break;
            case OP_RET: if (h < 256) b1(&o, op), b1(&o, a), b1(&o, h); else b1(&o, OP_RET_FAR), b1(&o, a), b2(&o, h); break;
            case OP_BACK: case OP_TRAP: b1(&o, op); break;
            case OP_GGET: case OP_GSET: case OP_GGET2: case OP_GSET2: b4(&o, w); break;
            case OP_SEL: case OP_SEL2: k = 2; b4(&o, w), b1(&o, w1); break;
            case OP_COLD: k = 2; b4(&o, w), b4(&o, w1); break;
            case OP_PORT: k = 2; b1(&o, op), b2(&o, w >> 8), b2(&o, w1); break;
            case OP_FN: k = 2;
                if (w1 == 0xA7) b1(&o, K_Y), b1(&o, a), b1(&o, c);
                else if (w1 == 0xAC || w1 == 0xAD) b1(&o, w1 == 0xAC ? OP_EXTS2 : OP_EXTU2), b1(&o, a), b1(&o, c);
                else if (w1 >= 0x92 && w1 <= 0x95) b1(&o, OP_F32 + w1 - 0x92), b1(&o, a), b1(&o, b), b1(&o, c);
                else if (w1 >= 0x5B && w1 <= 0x60) b1(&o, OP_F32C + w1 - 0x5B), b1(&o, a), b1(&o, b), b1(&o, c);
                else b4(&o, w), b2(&o, w1);
                break;
            case OP_MOV2: b1(&o, op), b1(&o, a), b1(&o, c); break;
            case OP_LIT2: {
                uint32_t next = at + 3, z; /* a number only the next operation reads becomes a part of it */
                k = 3;
                while (next < n && (uint8_t)t->words[next] == OP_NOP) ++next;
                z = next < n ? t->words[next] : 0;
                if ((int32_t)w1 >= -128 && (int32_t)w1 < 128 && w2 == (uint32_t)((int32_t)w1 >> 31) && c >= locals && (z & 255) >= OP_ALU2 && (z >> 16 & 255) == c && (z >> 8 & 255) != c && ((z & 31) < K_SHRS || (z & 31) == K_SHRU)) {
                    b1(&o, OP_ALU2I + WM_ALU2I(z & 31)), b1(&o, z >> 8), b1(&o, w1), b1(&o, z >> 24); k = next + 1 - at; break; }
                if (small(w1) && w2 == (uint32_t)((int32_t)w1 >> 31)) b1(&o, OP_LIT2S), b1(&o, c), b2(&o, w1); else b1(&o, op), b1(&o, c), b4(&o, w1), b4(&o, w2); break; }
            case OP_MEMX: k = 2; if (w1 < 256 && (b == 0x29 || b == 0x2B || b == 0x37 || b == 0x39)) b1(&o, b < 0x36 ? OP_LD2 : OP_ST2), b1(&o, a), b1(&o, w1), b1(&o, c); else b4(&o, w), b4(&o, w1); break;
            default: bad = 1;
            }
            if (!was_nop) prev = op;
            if (op == OP_CALLI || op == OP_PORT) prev = OP_CALL;
        }
        len = o.n;
    }
    wm_free(map);
    if (no_heap) return 1; /* before the other: a host short of heap makes room and tries again */
    if (bad || len > 65535) return 2;
    sink->n += len;
    return 0;
}
