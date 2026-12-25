/* The code read back (wm_tape_code.h): how long an operation is, which function a place is in, and where in the .wasm a segment begins. */
#include "wm_internal.h"
#include "wm_tape_code.h"

static uint32_t length(const uint8_t* p)
{
    uint8_t op = *p, k = op & 31u, form = op & (F_IMM | F_LIT);
    if (op < 96u || (op >= F_BR && op < OP_ALU2 && k >= K_EQ && k <= K_LEU))
    {
        int br = op >= F_BR;
        if (form == F_LIT)
            return br ? 6u : k == K_Y ? 4u : 5u;
        if (br)
            return 5u;
        return k == K_Y || (!form && (k == K_CLZ || k == K_CTZ || k == K_POPCNT || k == K_EXT8 || k == K_EXT16)) ? 3u : 4u;
    }
    if (op >= OP_LDF && op < OP_LDF + 8)
        return 5u;
    switch (op)
    {
        case OP_SEG: case OP_BACK: case OP_TRAP: return 1u;
        case OP_PAY: case OP_SPARE: case OP_JMP8: return 2u;
        case OP_IF_ZERO8: case OP_IF_NONZERO8: case OP_ADDI2: case OP_CALL8: case OP_JMP: case OP_EXTU8: case OP_EXTU16: case OP_RET:
        case OP_MOV2: case OP_EXTS2: case OP_EXTU2: return 3u;
        case OP_CALL_FAR: case OP_PORT: case OP_SEL: case OP_SEL2: return 5u;
        case OP_ENTER_FAR: case OP_LIT32: case OP_FN: return 6u;
        case OP_WIDE: case OP_LDW: case OP_CALLI: case OP_COLD: case OP_MEMX: return 8u;
        case OP_WIDE_BR: return 9u;
        case OP_LIT2: return 10u;
        case OP_BRTAB: return 4u + 2u * (rd16(p + 2) + 1u);
        default: return 4u;
    }
}
/* Whether a segment's cost comes after it. */
static int ends(uint8_t op)
{
    switch (op)
    {
        case OP_SEG: case OP_JMP: case OP_JMP8: case OP_BRTAB: case OP_CALL: case OP_CALL8: case OP_CALL_FAR: case OP_CALLI: case OP_PORT:
        case OP_ENTER: case OP_ENTER_FAR: case OP_RET: case OP_RET_FAR: case OP_TRAP: case OP_WIDE_BR:
        case OP_IF_ZERO: case OP_IF_NONZERO: case OP_IF_ZERO8: case OP_IF_NONZERO8: return 1;
        default: return op >= F_BR && op < OP_ALU2 && (op & 31u) >= K_EQ && (op & 31u) <= K_LEU;
    }
}

/* Function number I of the pieces, in the order they lie: the module's own, then those made again. */
static uint32_t piece_at(const WmModule* m, uint32_t i)
{
    uint32_t own = m->func_count - m->func_imports;
    return i < own ? m->entries[i] : i - own < WM_TAPE_OF(m)->again_count ? WM_TAPE_OF(m)->again[i - own].at : WM_TAPE_OF(m)->code_size;
}
static uint32_t piece_of(const WmModule* m, uint32_t at)
{
    uint32_t low = 0, high = m->func_count - m->func_imports + WM_TAPE_OF(m)->again_count;
    while (high - low > 1u)
    {
        uint32_t k = low + (high - low) / 2u;
        if (piece_at(m, k) <= at)
            low = k;
        else
            high = k;
    }
    return low;
}
static uint32_t piece_func(const WmModule* m, uint32_t i)
{
    uint32_t own = m->func_count - m->func_imports;
    return i < own ? m->func_imports + i : WM_TAPE_OF(m)->again[i - own].func;
}
uint32_t wm_func_at(const WmModule* m, uint32_t at) { return piece_func(m, piece_of(m, at)); }

static WmCodeWalk begin(const WmModule* m, uint32_t i, const uint8_t* place)
{
    WmCodeWalk w = {m, 0, 0, piece_at(m, i), piece_at(m, i + 1u), 0, 0, place};
    return w;
}
WmCodeWalk wm_code_walk(const WmModule* m, uint32_t at)
{
    uint32_t i = 0, end = piece_of(m, at);
    const uint8_t* place = WM_TAPE_OF(m)->places;
    /* Every segment before it has its number of bytes in the map. */
    for (; i < end; ++i)
    {
        WmCodeWalk w = begin(m, i, place);
        while (wm_code_next(&w)) {}
        place = w.map;
    }
    return begin(m, end, place);
}
int wm_code_next(WmCodeWalk* w)
{
    const uint8_t* code = WM_TAPE_OF(w->m)->code;
    if (w->next >= w->end)
        return 0;
    w->before = w->at;
    w->at = w->next;
    w->next += length(code + w->at);
    w->seg = 0;
    if (ends(code[w->at]) && w->next < w->end)
    {
        w->seg = w->next++;
        if (code[w->seg])
            w->place += wm_leb_u32(&w->map);
    }
    return 1;
}

int wm_place_of(const WmModule* m, uint32_t at, uint32_t* place)
{
    WmCodeWalk w = wm_code_walk(m, at);
    while (wm_code_next(&w))
        if (w.seg == at && WM_TAPE_OF(m)->code[at])
        {
            *place = w.place;
            return 1;
        }
    return 0;
}
uint32_t wm_seg_of(const WmModule* m, uint32_t func, uint32_t place)
{
    /* One made again for that place is the last. */
    uint32_t own = m->func_count - m->func_imports, i = own + WM_TAPE_OF(m)->again_count;
    while (i--)
        if (piece_func(m, i) == func)
        {
            WmCodeWalk w = wm_code_walk(m, piece_at(m, i));
            while (wm_code_next(&w))
                if (w.seg && w.place == place && WM_TAPE_OF(m)->code[w.seg])
                    return w.seg;
        }
    return 0;
}
uint32_t wm_entry_at(const WmModule* m, uint32_t at) { return piece_at(m, piece_of(m, at)); }
uint32_t wm_frame_slots(const WmModule* m, uint32_t entry)
{
    const uint8_t* e = WM_TAPE_OF(m)->code + entry;
    return *e == OP_ENTER ? e[3] : rd16(e + 4) & ~(uint32_t)WM_WIDE;
}
int wm_frame_wide(const WmModule* m, uint32_t entry) { const uint8_t* e = WM_TAPE_OF(m)->code + entry; return *e == OP_ENTER_FAR && rd16(e + 4) & WM_WIDE; }
