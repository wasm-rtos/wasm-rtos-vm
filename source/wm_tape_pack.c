/* A module's words (wm_tape.h) as the bytes it runs (wm_tape_code.h). */
#include "wm_internal.h"
#include "wm_tape_code.h"
/* SIZE bytes of V, the lowest first. */
static WM_NOINLINE void put(uint8_t* to, unsigned size, uint32_t v) { for (; size--; v >>= 8) *to++ = (uint8_t)v; }
static int small(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v == v; }
static int tiny(uint32_t v) { return (uint32_t)(int32_t)(int8_t)v == v; }
/*
 * What is kept of each word on the way to bytes: how many its operation takes without its way, 0 for one that belongs to the word before;
 * of a segment, whether a SEG is before its cost; and how the way is said, in 1, 2 or 4 bytes, the last by a JMP_FAR.
 */
enum { SIZE = 15, SEG_BEFORE = 16, WAY_8 = 32, WAY_16 = 64, WAY_32 = 128, WAY = WAY_8 | WAY_16 | WAY_32 };
/* Before a way that is far a comparison, the opposite one, has these: 2 bytes that leap over the rest, a piece that costs nothing and jumps there. */
enum { LEAP = 6 };
/* The word an operation jumps to. */
static uint32_t target(const WmTape* t, uint32_t at)
{
    uint32_t w = t->words[at];
    uint8_t op = (uint8_t)w;
    return op == OP_JMP ? w >> 8 : op == OP_IF_ZERO || op == OP_IF_NONZERO ? w >> 12 : t->words[at + ((op & (F_IMM | F_LIT)) == F_LIT ? 2 : 1)] >> 8;
}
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
    uint32_t n = t->n, len = 0, bad = 0, no_heap = 0, lines = n / WM_LINE + 1u;
    /* Where each word's bytes are: a number for each line of words, and a byte for each word from there on, as no line makes over 255. */
    uint32_t* map = (uint32_t*)wm_module_malloc(sink->m, (size_t)lines * sizeof(uint32_t) + (size_t)(n + 1u) * 2u);
    uint8_t *in_line, *how, *out = NULL;
    /* A word makes 12 bytes at most: nothing in a short function is far. */
    const uint8_t longest = n - from < 32768u / 12u ? WAY_16 : WAY_32;
    if (!map) return 1;
    in_line = (uint8_t*)(map + lines), how = in_line + n + 1u;
    memset(map, 0, (size_t)lines * sizeof(uint32_t) + (size_t)(n + 1u) * 2u);
#define WHERE(AT) (map[(AT) / WM_LINE] + in_line[AT])
/* The operation X with A and C; X with all that the word has. */
#define AC(X) ((uint32_t)(X) | a << 8 | c << 16)
#define AS(X) ((uint32_t)(X) | (w ^ op))
    /* First how long each is, and how short its way can be; then they are written. */
    for (int writes = 0; writes < 2; ++writes) {
        uint32_t made = 0, locals = 0, place = 0, told_of = 0;
        uint8_t prev = OP_SEG; /* the last operation: whether control goes on past it */
        for (uint32_t at = from, k; at < n; at += k) {
            uint32_t w = t->words[at], w1 = at + 1 < n ? t->words[at + 1] : 0, w2 = at + 2 < n ? t->words[at + 2] : 0, a = w >> 8 & 255, b = w >> 16 & 255, c = w >> 24, h = w >> 16;
            uint8_t op = (uint8_t)w, kind = op & 31, form = op & (F_IMM | F_LIT), way = how[at] & WAY, jumps = 0, before = 0;
            /* What it is in bytes: the word, unless said otherwise, and of the next so many. */
            uint32_t v = w, v1 = w1, size = 4, size1 = 0;
            k = 1;
            if (op >= F_BR && kind >= K_EQ && kind <= K_LEU && op < OP_ALU2) {
                uint32_t far = way == WAY_32; /* the opposite of its kind */
                k = 2, jumps = 1, v = w ^ far, size = 3;
                if (form == F_LIT) { k = 3; if (small(w1)) size = size1 = 2; else v = OP_WIDE_BR | (kind ^ far) << 8 | a << 16, size1 = 4; }
            } else if (op < 96) {
                int y = kind == K_Y, un = kind == K_CLZ || kind == K_CTZ || kind == K_POPCNT || kind == K_EXT8 || kind == K_EXT16;
                if (form == F_LIT) {
                    k = 2, size1 = small(w1) ? 2 : 4;
                    if (y) v = (size1 == 2 ? op : OP_LIT32) | c << 8, size = 2;
                    else if (size1 == 2) v = AC(op), size = 3;
                    else v = OP_WIDE | (uint32_t)kind << 8 | a << 16 | c << 24;
                } else if (op == (K_ADD | F_IMM) && a == c) v = AS(OP_ADDI2), size = 3;
                else if (y) v = op | h << 8, size = 3;
                else if (un) v = AC(op), size = 3;
            } else if (op >= OP_LOAD_WRITE && op < OP_LOAD_WRITE + 5) v = AS(OP_LD + op - OP_LOAD_WRITE), k = 2;
            else if (op >= OP_LDF && op < OP_LDF + 8) { k = 2; if (w1 < 65536) v = AC(op), size = 3, size1 = 2; else v = OP_LDW | (op & 7u) << 8 | a << 16 | c << 24, size1 = 4; }
            else if (op >= OP_ALU2 || (op >= OP_FAR && op < OP_FAR + 8) || (op >= OP_LD && op < OP_LDF) || op == OP_MASK8) {}
            else switch (op) {
            case OP_EXTU8: case OP_EXTU16: case OP_MOV2: v = AC(op), size = 3; break;
            case OP_IF_ZERO: case OP_IF_NONZERO: {
                uint8_t zero = (uint8_t)((op == OP_IF_ZERO) ^ (way == WAY_32));
                v = (way == WAY_8 ? zero ? OP_IF_ZERO8 : OP_IF_NONZERO8 : zero ? OP_IF_ZERO : OP_IF_NONZERO) | (a & 15) << 8, size = 2, jumps = 1; break; }
            case OP_JMP: v = way == WAY_8 ? OP_JMP8 : way == WAY_16 ? OP_JMP : OP_JMP_FAR, size = 1, jumps = 1; break;
            case OP_SEG: {
                uint32_t cost = w >> 8 & WM_SEG_COST, far = w >> WM_SEG_AT;
                before = !wm_op_ends(prev) || prev == OP_SEG;
                if (far) place += far - 1u;
                if (writes && far && cost) { if (!told(sink, place - told_of)) no_heap = 1; told_of = place; }
                /* Its cost; and for one without a place of the program's that a PAY has. */
                v = !far && cost ? (uint32_t)OP_PAY << 8 | cost << 16 : cost | (uint32_t)OP_SPARE << 8 | (cost ? spare(t, at + 1u) : 0) << 16;
                size = v >> 16 ? 3 : 1; break; }
            case OP_NOP: size = 0; break;
            case OP_BRTAB:
                v = AS(way == WAY_32 ? OP_BRTAB_FAR : OP_BRTAB), jumps = 1, k = h + 2; break;
            case OP_CALL:
                k = 2, bad |= w1 > 65535;
                if (w >> 8 > 255) v = AS(OP_CALL_FAR), size = 3, size1 = 2;
                else if (w1 < 256) v = OP_CALL8 | a << 8 | w1 << 16, size = 3;
                else v = w | w1 << 16;
                break;
            case OP_ENTER: k = 2; locals = a + h; if (h < 256 && (w1 & 0xFFFF) < 256) /* never a wide one */ v = w | w1 << 24; else v = AS(OP_ENTER_FAR), size1 = 2; break;
            case OP_RET: if (h < 256) size = 3; else v = AS(OP_RET_FAR); break;
            case OP_BACK: case OP_TRAP: size = 1; break;
            case OP_GGET: case OP_GSET: case OP_GGET2: case OP_GSET2: break;
            case OP_SEL: case OP_SEL2: k = 2, size1 = 1; break;
            case OP_CALLI: case OP_COLD: k = 2, size1 = 4; break;
            case OP_PORT: k = 2, size = 3, size1 = 2; break;
            case OP_FN: k = 2;
                if (w1 == 0xA7) v = AC(K_Y), size = 3;
                else if (w1 == 0xAC || w1 == 0xAD) v = AC(w1 == 0xAC ? OP_EXTS2 : OP_EXTU2), size = 3;
                else if (w1 >= 0x92 && w1 <= 0x95) v = AS(OP_F32 + w1 - 0x92);
                else if (w1 >= 0x5B && w1 <= 0x60) v = AS(OP_F32C + w1 - 0x5B);
                else size1 = 2;
                break;
            case OP_LIT2: {
                uint32_t next = at + 3, z; /* a number only the next operation reads becomes a part of it */
                k = 3;
                while (next < n && (uint8_t)t->words[next] == OP_NOP) ++next;
                z = next < n ? t->words[next] : 0;
                if ((int32_t)w1 >= -128 && (int32_t)w1 < 128 && w2 == (uint32_t)((int32_t)w1 >> 31) && c >= locals && (z & 255) >= OP_ALU2 && (z >> 16 & 255) == c && (z >> 8 & 255) != c && ((z & 31) < K_SHRS || (z & 31) == K_SHRU))
                    v = (OP_ALU2I + WM_ALU2I(z & 31)) | (z & 0xFF00FF00u) | (w1 & 255) << 16, k = next + 1 - at;
                else if (small(w1) && w2 == (uint32_t)((int32_t)w1 >> 31)) v = OP_LIT2S | c << 8 | w1 << 16;
                else { v = op | c << 8, size = 2, size1 = 8; } /* both words */
                break; }
            case OP_MEMX: k = 2; if (w1 < 256 && (b == 0x29 || b == 0x2B || b == 0x37 || b == 0x39)) v = (b < 0x36 ? OP_LD2 : OP_ST2) | a << 8 | w1 << 16 | c << 24; else size1 = 4; break;
            default: bad = 1;
            }
            if (op != OP_NOP) prev = op == OP_CALLI || op == OP_PORT ? OP_CALL : op;
            if (!writes) { how[at] = (uint8_t)((size + size1) | (before ? SEG_BEFORE : 0) | (jumps ? longest : 0)); continue; }
            if (before) out[made++] = OP_SEG;
            put(out + made, size, v), made += size;
            put(out + made, size1 < 4 ? size1 : 4, v1), made += size1;
            if (size1 == 8) put(out + made - 4, 4, w2);
            if (!jumps) continue;
            if (op == OP_BRTAB)
                for (uint32_t i = 0; i <= h; ++i) { v = WHERE(t->words[at + 1 + i] >> 8) - made; bad |= way != WAY_32 && !small(v); put(out + made, way == WAY_32 ? 4 : 2, v), made += way == WAY_32 ? 4 : 2; }
            else {
                if (way == WAY_32 && op != OP_JMP) { put(out + made, 2, 10), put(out + made + 2, 4, (uint32_t)OP_PAY << 8 | (uint32_t)OP_JMP_FAR << 24); made += LEAP; }
                v = WHERE(target(t, at)) - made, size = way == WAY_32 ? 4 : way == WAY_16 ? 2 : 1;
                bad |= size == 2 && !small(v);
                put(out + made, size, v), made += size;
            }
        }
        if (writes) break;
        /* Where all is; then each way as short as it can be, until nothing gets shorter. Short once is short for ever: everything only comes closer. */
        for (uint32_t was = ~len; was != len; len = made) {
            uint32_t line = WM_NONE, base = 0;
            was = len, made = 0;
            for (uint32_t at = from; at < n; ++at) {
                uint32_t it = how[at], ways = 1, each = 1;
                uint8_t op;
                if (!it) continue;
                if (it & SEG_BEFORE) ++made;
                if (line != at / WM_LINE) line = at / WM_LINE, map[line] = base = made;
                in_line[at] = (uint8_t)(made - base);
                made += it & SIZE;
                if (!(it & WAY)) continue;
                op = (uint8_t)t->words[at];
                if (op == OP_BRTAB) {
                    /* Its ways are all of a size: of two bytes when that is enough, and what comes after the table so much closer. */
                    uint32_t i = 0;
                    ways = (t->words[at] >> 16) + 1u;
                    while (was && it & WAY_32 && i < ways) {
                        uint32_t to = WHERE(t->words[at + 1 + i] >> 8);
                        if (!small(to - (to > made ? 2 * ways : 0) - (made + 2 * i))) break;
                        ++i;
                    }
                    if (i == ways) it ^= WAY_32 ^ WAY_16;
                } else if (was) {
                    uint32_t far = WHERE(target(t, at)) - made;
                    if (it & WAY_32 && small(far)) it ^= WAY_32 ^ WAY_16;
                    if (it & WAY_16 && tiny(far) && (op == OP_JMP || op == OP_IF_ZERO || op == OP_IF_NONZERO)) it ^= WAY_16 ^ WAY_8;
                }
                how[at] = (uint8_t)it;
                each = it & WAY_8 ? 1 : it & WAY_16 ? 2 : op == OP_JMP || op == OP_BRTAB ? 4 : LEAP + 4;
                made += ways * each;
            }
        }
        if (!(out = sink_room(sink, len))) { wm_free(map); return 1; }
    }
    wm_free(map);
    if (no_heap) return 1; /* before the other: a host short of heap makes room and tries again */
    if (bad) return 2;
    sink->n += len;
    return 0;
}
