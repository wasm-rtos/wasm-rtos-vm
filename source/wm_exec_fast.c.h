/*
 * The register loop (decision 16), the loop of predecoded functions.
 * Records name frame slots (wm_translate.c, reg_translate); there is no stack
 * pointer while it runs: a record that works on the stack gets its top as
 * an operand. Fuel is charged by segment (SEG); short of a segment, the
 * loop in place goes on with what is left. A paged memory is reached
 * through the TLB; a miss runs the access again once its frame is in.
 */
#if WM_PREDECODE
typedef struct WmFastDispatch
{
    const uint16_t* handlers;
    uint16_t offsets[WM_R_COUNT];
    ptrdiff_t shift;
} WmFastDispatch;

static WmFastDispatch fast_dispatch;

#if WM_HAS_MMU
/*
 * The register loop stopped at an access of a paged memory the TLB did not
 * have (rt->fault_*, the record at saved.pc): make the frame and fill the
 * TLB, the record runs again; or make the access here through the memory
 * functions, its operands and result in their slots, and step past it.
 * While a frame is read in the background, the stack is made the stack
 * machine's there and the loop in place goes on with the access.
 */
static int page_fault(WmRuntime* rt)
{
    WmCode* code = rt->saved.code;
    WmMemory* memory = rt->saved.inst->memory;
    const WmCell* rec = (const WmCell*)(const void*)rt->saved.pc;
    uint32_t* fp = rt->saved.fp;
    uint8_t op = rt->fault_op;
    uint8_t d = WM_ROM8(ACCESS + (op - WM_FIRST_ACCESS));
    uint8_t size = (uint8_t)(1u << (d & 3u));
    int store = op >= WM_OP_I32_STORE;
    const WmPaging* paging = wm_engine_of_store(memory->owned.store)->paging;
    int result = paging->fault(rt->tlb, memory, rt->fault_address, rt->fault_offset, size, store);
    if (result == WM_STOP_EMULATE)
    {
        uint64_t ea = (uint64_t)rt->fault_address + rt->fault_offset;
        uint32_t c1 = rec[1].u32;
        uint8_t bytes[4];
        uint32_t value = 0;
        if (ea > 0xFFFFFFFFu)
            return WM_FAIL_IN(wm_runtime_engine(rt), OUT_OF_BOUNDS_MEMORY_ACCESS);
        if (store)
        {
            value = fp[c1 >> 16];
            for (uint32_t i = 0; i < size; ++i)
                bytes[i] = (uint8_t)(value >> (8u * i));
            result = wm_memory_write(memory, (uint32_t)ea, bytes, size);
        }
        else if (!(result = wm_memory_read(memory, (uint32_t)ea, bytes, size)))
        {
            for (uint32_t i = 0; i < size; ++i)
                value |= (uint32_t)bytes[i] << (8u * i);
            fp[rec[0].u32 >> 16] = (uint32_t)((d & 4u) ? sign_extend(value, size) : value);
        }
        if (!result)
            rt->saved.pc = (const uint8_t*)(const void*)(rec + 2);
        return result;
    }
    if (result == WM_STOP_PAGE)
    {
        WmModule* m = rt->saved.inst->module;
        WmTail* tail;
        uint32_t offset, top;
        int made;
        if ((made = wm_reg_side(m, code, &tail)) ||
            (made = wm_reg_stack_at(m, code, (uint32_t)(rec - code->records), fp, &offset, &top)))
            return made;
        rt->saved.pc = m->bytes + offset;
        rt->saved.sp = fp + top;
        rt->saved.st = tail->side + wm_reg_sides_before(m, code, offset);
        rt->saved.inplace = 1;
    }
    return result;
}
#endif

WM_HOT static int run_fast(WmRuntime* rt, WmCode* start_code, WmInstance* start_inst, int resume)
{
    static const void* const labels[WM_R_COUNT] = {
#define WM_REC(NAME, name) [WM_R_##NAME] = &&r_##name,
#include "wm_defs.def"
    };
    uint32_t entry_depth;
    WmCode* code;
    WmInstance* inst;
    const uint8_t* bytes;
    const WmCell* ip;
    uint32_t* fp;
    uint32_t* sp;
    uint8_t* mem;
    wm_size mem_size;
    WmFunc* callee;
    /* The code a call within the instance goes into. */
    WmCode* callee_code;
    int trap = 0;
    int stop;
    uint8_t fuel_on;
    uint32_t fuel;
    const WmCell* target;
    uint32_t keep, drop, top;
    uint32_t cell = 0;
    char* base;

    if (!rt)
    {
        const char* lowest = NULL;
        const char* highest = NULL;
        for (uint32_t k = 0; k < WM_R_COUNT; ++k)
        {
            if (!lowest || (const char*)labels[k] < lowest)
                lowest = (const char*)labels[k];
            if (!highest || (const char*)labels[k] > highest)
                highest = (const char*)labels[k];
        }
        if (!lowest || highest - lowest > 0xFFFF)
            return 0;
        for (uint32_t k = 0; k < WM_R_COUNT; ++k)
            fast_dispatch.offsets[k] = (uint16_t)((const char*)labels[k] - lowest);
        fast_dispatch.shift = lowest - (const char*)&&r_unreachable;
        fast_dispatch.handlers = fast_dispatch.offsets;
#if WM_PROFILE
        for (uint32_t k = 0; k < WM_R_COUNT; ++k)
            instruction_profile.kinds[fast_dispatch.offsets[k]] = (uint8_t)k;
#endif
        return 0;
    }
    base = (char*)&&r_unreachable + fast_dispatch.shift;
    entry_depth = rt->depth;
    fuel_on = rt->fuel_on && rt->nesting == 1u;
    fuel = fuel_on ? rt->fuel : WM_NONE;

#define REFRESH()                                                                                              \
    do                                                                                                         \
    {                                                                                                          \
        bytes = inst->module->bytes;                                                                           \
        mem = inst->memory ? inst->memory->data : NULL;                                                        \
        mem_size = mem ? WM_MEMORY_SIZE(inst->memory) : 0;                                                     \
    } while (0)
/* The caller's frame, where it goes on (the frames have one more than max_frames: a call past them stops, for them to grow). */
#define PUSH_FRAME()                                                                                           \
    do                                                                                                         \
    {                                                                                                          \
        WmFrame* frame_ = &rt->frames[rt->depth++];                                                            \
        frame_->pc = (const uint8_t*)(const void*)ip;                                                          \
        frame_->st = NULL;                                                                                     \
        frame_->fp = fp;                                                                                       \
        frame_->code = code;                                                                                   \
        frame_->inst = inst;                                                                                   \
    } while (0)
/* On to the next record; fuel is charged by segments (r_seg). */
#define NEXT()                                                                                                 \
    do                                                                                                         \
    {                                                                                                          \
        cell = (ip++)->u32;                                                                                    \
        WM_PROFILE_RECORD(cell & 0xFFFFu);                                                                     \
        goto *(void*)(base + (cell & 0xFFFFu));                                                                \
    } while (0)
/*
 * On into the segment whose SEG record is at T, charging its fuel there
 * instead of dispatching the SEG: what branches do. Short of fuel, stop at
 * the SEG, where the frame is the stack machine's.
 */
#define ENTER(T)                                                                                               \
    do                                                                                                         \
    {                                                                                                          \
        const WmCell* t_ = (T);                                                                                \
        uint32_t n_ = t_->u32 >> 16;                                                                           \
        if (WM_UNLIKELY(fuel < n_))                                                                            \
        {                                                                                                      \
            if (fuel_on)                                                                                       \
            {                                                                                                  \
                ip = t_;                                                                                       \
                stop = WM_STOP_FUEL_SHORT;                                                                          \
                goto suspend;                                                                                  \
            }                                                                                                  \
            fuel = WM_NONE;                                                                                    \
        }                                                                                                      \
        fuel -= n_;                                                                                            \
        ip = t_ + 1;                                                                                           \
        NEXT();                                                                                                \
    } while (0)
#define IMM (cell >> 16)
#define SIMM ((int32_t)cell >> 16)
#define LO(C) ((C) & 0xFFFFu)
#define HI(C) ((C) >> 16)
#if WM_HAS_MMU
/*
 * HOST = the place of SIZE bytes at ADDRESS + OFFSET: a memory in one block
 * first and directly; a paged one through the TLB, and when it is not
 * there the loop stops at the record (ip - 2) for page_fault.
 */
#define ADDR(ADDRESS, OFFSET, SIZE, HOST, OP, STORE)                                                           \
    do                                                                                                         \
    {                                                                                                          \
        if (WM_LIKELY(!((OFFSET) > mem_size || wm_out_of_bounds((ADDRESS), (OFFSET) + (SIZE), mem_size))))     \
            HOST = mem + (ADDRESS) + (OFFSET);                                                                 \
        else                                                                                                   \
        {                                                                                                      \
            uint32_t ea_ = (ADDRESS) + (OFFSET);                                                               \
            HOST = !mem && inst->memory && ea_ >= (OFFSET)                                                     \
                       ? tlb_host(rt->tlb, ea_, (SIZE), inst->memory->space, (STORE))                          \
                       : NULL;                                                                                 \
            if (!HOST)                                                                                         \
            {                                                                                                  \
                if (mem || !inst->memory)                                                                      \
                    TRAP_WITH(WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS);                                                                        \
                rt->fault_address = (ADDRESS);                                                                 \
                rt->fault_offset = (OFFSET);                                                                   \
                rt->fault_op = (OP);                                                                           \
                rt->fault_cells = 2u;                                                                          \
                ip -= 2;                                                                                       \
                stop = WM_STOP_PAGE_FAULT;                                                                           \
                goto suspend;                                                                                  \
            }                                                                                                  \
        }                                                                                                      \
    } while (0)
#else
#define ADDR(ADDRESS, OFFSET, SIZE, HOST, OP, STORE)                                                           \
    do                                                                                                         \
    {                                                                                                          \
        if ((OFFSET) > mem_size || wm_out_of_bounds((ADDRESS), (OFFSET) + (SIZE), mem_size))                   \
            TRAP_WITH(WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS);                                                                                \
        HOST = mem + (ADDRESS) + (OFFSET);                                                                     \
    } while (0)
#endif

    if (resume)
    {
        const WmSuspended* saved = &rt->saved;
        entry_depth = saved->entry_depth;
        code = saved->code;
        inst = saved->inst;
        ip = (const WmCell*)(const void*)saved->pc;
        fp = saved->fp;
        rt->suspended = 0;
        REFRESH();
        NEXT();
    }
    code = start_code;
    inst = start_inst;
    fp = rt->sp;
    sp = fp + code->param_slots;
    REFRESH();
    if (WM_UNLIKELY(sp + code->local_slots + code->max_stack > rt->stack_end))
    {
        ip = NULL;
        stop = WM_STOP_STACK_SHORT;
        goto suspend;
    }
    zero_slots(sp, code->local_slots);
    ip = code->records;
    NEXT();

r_unreachable:
    TRAP_WITH(WM_REASON_UNREACHABLE);
r_seg:
    if (WM_UNLIKELY(fuel < IMM))
    {
        if (fuel_on)
        {
            --ip;
            stop = WM_STOP_FUEL_SHORT;
            goto suspend;
        }
        fuel = WM_NONE;
    }
    fuel -= IMM;
    NEXT();
r_mov:
    fp[IMM] = fp[(ip++)->u32];
    NEXT();
r_movc:
    fp[IMM] = (ip++)->u32;
    NEXT();
r_movc64:
    fp[IMM] = ip[0].u32;
    fp[IMM + 1u] = ip[1].u32;
    ip += 2;
    NEXT();
r_jump:
r_br0:
    ENTER(ip - 1 + SIMM);
r_br_if0:
    if (!fp[IMM])
        ENTER(ip + 1);
    ENTER(ip - 1 + ip[0].s32);
r_br_unless:
    ENTER(fp[IMM] ? ip + 1 : ip - 1 + ip[0].s32);
r_br_if:
    if (!fp[IMM])
        ENTER(ip + 3);
    target = ip - 1 + ip[0].s32;
    keep = LO(ip[1].u32);
    drop = HI(ip[1].u32);
    top = ip[2].u32;
    goto take;
r_br:
    target = ip - 1 + ip[0].s32;
    keep = LO(ip[1].u32);
    drop = HI(ip[1].u32);
    top = IMM;
take:
    if (drop && keep)
        copy_slots(fp + top - keep - drop, fp + top - keep, keep);
    ENTER(target);
r_br_table:
{
    uint32_t count = ip[0].u32;
    uint32_t index = fp[IMM];
    const WmCell* e = ip + 2 + 2u * (index < count ? index : count);
    top = ip[1].u32;
    target = ip - 1 + e[0].s32;
    keep = LO(e[1].u32);
    drop = HI(e[1].u32);
    goto take;
}
r_return:
{
    uint32_t n = code->result_slots;
    WmFrame* frame;
    copy_slots(fp, fp + IMM - n, n);
    if (rt->depth == entry_depth)
    {
        if (fuel_on)
            rt->fuel = fuel;
        return 0;
    }
    frame = &rt->frames[--rt->depth];
    if (WM_UNLIKELY(frame->st != NULL))
    {
        /* The caller runs in place by itself (decision 21): the loop in place goes on in it. */
        rt->saved.entry_depth = entry_depth;
        rt->saved.code = frame->code;
        rt->saved.inst = frame->inst;
        rt->saved.pc = frame->pc;
        rt->saved.st = frame->st;
        rt->saved.fp = frame->fp;
        rt->saved.sp = fp + n;
        rt->saved.inplace = 2;
        if (fuel_on)
            rt->fuel = fuel;
        rt->suspended = 1;
        return WM_STOP_CODE_BACK;
    }
    fp = frame->fp;
    code = frame->code;
    /*
     * The caller's instance loaded again whether it changed or not: a test
     * here cost every record an instruction on x86 (the compiler stopped
     * giving each its own dispatch), more than the loads it saves.
     */
    inst = frame->inst;
    REFRESH();
    /* The caller's segment after the call. */
    ENTER((const WmCell*)(const void*)frame->pc);
}
r_call:
    callee = inst->funcs[IMM];
    sp = fp + (ip++)->u32;
    goto call;
r_call_own:
    /* Within the instance: its code, and no object (decision 33). */
    callee_code = inst->module->codes + IMM;
    sp = fp + (ip++)->u32;
    goto call_code;
r_call_indirect:
{
    const WmType* type = &inst->module->types[IMM];
    WmTable* table = inst->tables[ip[0].u32];
    uint32_t index;
    sp = fp + ip[1].u32;
    index = *--sp;
    ip += 2;
    if (index >= table->size)
        TRAP_WITH(WM_REASON_UNDEFINED_ELEMENT);
    callee = (WmFunc*)table->elems[index];
    if (!callee)
        TRAP_WITH(WM_REASON_UNINITIALIZED_ELEMENT);
    if (callee->type != type && !wm_func_has_type(callee, type))
        TRAP_WITH(WM_REASON_INDIRECT_CALL_TYPE_MISMATCH);
    goto call;
}
r_select1:
{
    uint32_t c1 = ip[0].u32;
    fp[IMM] = fp[ip[1].u32] ? fp[LO(c1)] : fp[HI(c1)];
    ip += 2;
    NEXT();
}
r_select:
{
    uint32_t n = IMM;
    sp = fp + (ip++)->u32;
    if (!*--sp)
        copy_slots(sp - 2u * n, sp - n, n);
    NEXT();
}
r_local_get_w:
    copy_slots(fp + ip[1].u32, fp + IMM, ip[0].u32);
    ip += 2;
    NEXT();
r_local_set_w:
    copy_slots(fp + IMM, fp + ip[1].u32 - ip[0].u32, ip[0].u32);
    ip += 2;
    NEXT();
r_global_get1:
    fp[IMM] = (uint32_t)inst->globals[(ip++)->u32]->value;
    NEXT();
r_global_set1:
    inst->globals[IMM]->value = fp[(ip++)->u32];
    NEXT();
r_global_get:
    keep = 1;
    goto global;
r_global_set:
    keep = 0;
global:
{
    WmGlobal* g = inst->globals[IMM];
    uint32_t n = wm_type_slots(g->type);
    sp = fp + (ip++)->u32;
    if (keep)
        memcpy(sp, &g->value, n * 4u);
    else
        memcpy(&g->value, sp - n, n * 4u);
    NEXT();
}
r_table_get:
    keep = 0;
    goto table;
r_table_set:
    keep = 1;
table:
#if WM_HAS_REF_TYPES
{
    WmTable* t = inst->tables[IMM];
    int set = keep != 0;
    uintptr_t r = 0;
    uint32_t i;
    sp = fp + (ip++)->u32;
    if (set)
    {
        sp -= WM_REF_SLOTS;
        r = get_ref(sp);
    }
    i = *--sp;
    if (i >= t->size)
        TRAP_WITH(WM_REASON_OUT_OF_BOUNDS_TABLE_ACCESS);
    if (set)
        t->elems[i] = r;
    else
        put_ref(sp, t->elems[i]);
    NEXT();
}
#else
    TRAP_WITH(WM_REASON_ILLEGAL_INSTRUCTION);
#endif
r_access_far:
    keep = ip[1].u32;
    sp = fp + ip[0].u32;
    ip += 2;
    goto access;
r_access:
    keep = HI(ip[0].u32);
    sp = fp + LO(ip[0].u32);
    ++ip;
access:
{
    /* Any other access, on the slots below its top (sp), the offset in keep: in one block here, a paged memory through its functions. */
    uint8_t op = (uint8_t)IMM;
    uint8_t d = WM_ROM8(ACCESS + (op - WM_FIRST_ACCESS));
    uint8_t size = (uint8_t)(1u << (d & 3u));
    uint32_t offset = keep;
    uint32_t above = op >= WM_OP_I32_STORE ? ((d & 8u) ? 2u : 1u) : 0u;
    uint8_t* host;
    WM_PROFILE_SHARED(op);
#if WM_HAS_MMU
    if (!mem && inst->memory)
    {
        /* It may make a frame, and the heap give up code for it: this function keeps its records (pin_stacks). */
        rt->caller = code, rt->caller_inst = inst;
        if (WM_UNLIKELY(!paged_access(rt->tlb, inst->memory, op, offset, sp, &trap)))
        {
            /* No heap for the frame: the record (r_access's two cells or r_access_far's three) runs again (decision 26). */
            if (trap == -WM_ENOMEM)
            {
                ip = (ip[-2].u32 & 0xFFFFu) == fast_dispatch.offsets[WM_R_ACCESS] && (ip[-2].u32 >> 16) == op ? ip - 2 : ip - 3;
                stop = WM_STOP_MEMORY;
                goto suspend;
            }
            TRAP(trap);
        }
        NEXT();
    }
#endif
    if (offset > mem_size || wm_out_of_bounds(sp[-1 - (int32_t)above], offset + size, mem_size))
        TRAP_WITH(WM_REASON_OUT_OF_BOUNDS_MEMORY_ACCESS);
    host = mem + sp[-1 - (int32_t)above] + offset;
    if (above)
        store_bytes(host, above == 2u ? get64(sp - 2) : sp[-1], size);
    else
    {
        uint64_t value = load_bytes(host, size);
        if (d & 4u)
            value = sign_extend(value, size);
        if (d & 8u)
            put64(sp - 1, value);
        else
            sp[-1] = (uint32_t)value;
    }
    NEXT();
}
#define WM_REC_LOAD(NAME, name, TYPE, OP)                                                                         \
    r_##name:                                                                                                  \
    {                                                                                                          \
        uint32_t c1 = (ip++)->u32;                                                                             \
        TYPE value;                                                                                            \
        uint8_t* host;                                                                                         \
        ADDR(fp[LO(c1)], HI(c1), sizeof(TYPE), host, (OP), 0);                                                \
        memcpy(&value, host, sizeof(TYPE));                                                                    \
        fp[IMM] = (uint32_t)(int32_t)value;                                                                    \
        NEXT();                                                                                                \
    }
#define WM_REC_STORE(NAME, name, TYPE, OP)                                                                        \
    r_##name:                                                                                                  \
    {                                                                                                          \
        uint32_t c1 = (ip++)->u32;                                                                             \
        TYPE value = (TYPE)fp[HI(c1)];                                                                         \
        uint8_t* host;                                                                                         \
        ADDR(fp[LO(c1)], IMM, sizeof(TYPE), host, (OP), 1);                                                    \
        memcpy(host, &value, sizeof(TYPE));                                                                    \
        NEXT();                                                                                                \
    }
#include "wm_defs.def"
r_memory_size:
    fp[IMM] = inst->memory->pages;
    NEXT();
r_memory_grow:
    rt->caller = code, rt->caller_inst = inst;
    fp[IMM] = wm_memory_grow(inst->memory, fp[IMM]);
    REFRESH();
    NEXT();
r_numeric:
{
    uint8_t op = (uint8_t)IMM;
    uint8_t d = WM_ROM8(wm_numeric + (op - WM_FIRST_NUMERIC));
    WM_PROFILE_SHARED(op);
    sp = fp + (ip++)->u32;
    switch (d & 3u)
    {
        case WM_NUM_I32: sp = op_i32(op, d, sp, &trap); break;
#if WM_HAS_I64
        case WM_NUM_I64: sp = op_i64(op, d, sp, &trap); break;
#endif
#if WM_HAS_FLOAT
        default: sp = op_float(op, d, sp, &trap); break;
#endif
    }
    if (!sp)
        TRAP_NUMERIC(trap);
    NEXT();
}
r_sat:
#if WM_HAS_FLOAT
{
    uint32_t sub = IMM;
    uint8_t d = (uint8_t)(((sub & 2u) ? WM_NUM_F64 : WM_NUM_F32) | (sub >= 4u ? WM_NUM_WIDE : 0));
    sp = fp + (ip++)->u32;
    if (!op_float((uint8_t)(0xE0u + sub), d, sp, &trap))
        TRAP_NUMERIC(trap);
    NEXT();
}
#else
    TRAP_WITH(WM_REASON_ILLEGAL_INSTRUCTION);
#endif
r_misc:
{
    const uint8_t* immediates = bytes + ip[0].u32;
    sp = fp + ip[1].u32;
    ip += 2;
    rt->caller = code, rt->caller_inst = inst;
    if (!misc(inst, IMM, &immediates, sp, &trap))
        TRAP(trap);
    REFRESH();
    NEXT();
}
#if WM_HAS_REF_TYPES
r_ref_null:
    put_ref(fp + (ip++)->u32, 0);
    NEXT();
r_ref_is_null:
    sp = fp + (ip++)->u32 - WM_REF_SLOTS;
    *sp = get_ref(sp) == 0;
    NEXT();
r_ref_func:
{
    /* Its object, made the first time it is a value (decision 33). */
    WmFunc* f = wm_instance_func(inst, IMM);
    if (!f)
        TRAP_WITH(WM_REASON_OUT_OF_MEMORY);
    put_ref(fp + (ip++)->u32, (uintptr_t)f);
    NEXT();
}
#else
r_ref_null:
r_ref_is_null:
r_ref_func:
    TRAP_WITH(WM_REASON_ILLEGAL_INSTRUCTION);
#endif
#define WM_REC_I32(NAME, name)                                                                                    \
    r_ss_##name:                                                                                               \
    {                                                                                                          \
        uint32_t c1 = (ip++)->u32;                                                                             \
        fp[IMM] = i32_##name(fp[LO(c1)], fp[HI(c1)]);                                                          \
        NEXT();                                                                                                \
    }                                                                                                          \
    r_sc_##name:                                                                                               \
    {                                                                                                          \
        uint32_t c1 = (ip++)->u32;                                                                             \
        fp[IMM] = i32_##name(fp[LO(c1)], (uint32_t)((int32_t)c1 >> 16));                                       \
        NEXT();                                                                                                \
    }
#define WM_REC(NAME, name)
#include "wm_defs.def"
#define WM_REC_CMP(NAME, name)                                                                                 \
    r_brif_ss_##name:                                                                                          \
    {                                                                                                          \
        uint32_t c1 = ip[0].u32;                                                                               \
        if (!i32_##name(fp[LO(c1)], fp[HI(c1)]))                                                               \
            ENTER(ip + 1);                                                                                     \
        ENTER(ip - 1 + SIMM);                                                                                  \
    }                                                                                                          \
    r_brif_sc_##name:                                                                                          \
    {                                                                                                          \
        uint32_t c1 = ip[0].u32;                                                                               \
        if (!i32_##name(fp[LO(c1)], (uint32_t)((int32_t)c1 >> 16)))                                            \
            ENTER(ip + 1);                                                                                     \
        ENTER(ip - 1 + SIMM);                                                                                  \
    }
#define WM_REC(NAME, name)
#include "wm_defs.def"

call:
    if (callee->code)
    {
        callee_code = callee->code;
        if (callee->instance == inst)
            goto call_code;
        if (wm_engine_of_store(callee->instance->owned.store) != wm_engine_of_store(inst->owned.store))
            TRAP_WITH(WM_REASON_CALL_ENGINE_MISMATCH);
        /* Into another instance: its memory may change too (wm_memory_clean), and the loop loads its own. */
        PUSH_FRAME();
        WM_MEMORY_CHANGES(callee->instance->memory);
        inst = callee->instance;
        REFRESH();
        code = callee_code;
        goto call_enter;
    }
    if (callee->host)
    {
        uint32_t* args = sp - callee->param_slots;
        uint32_t room = callee->param_slots > callee->result_slots ? callee->param_slots : callee->result_slots;
        /* Within the caller's stack, which counts the call's results: this never traps, and never needs to grow. */
        if (args + room > rt->stack_end)
            TRAP_WITH(WM_REASON_CALL_STACK_EXHAUSTED);
        rt->sp = args + room;
        if (fuel_on)
            rt->fuel = fuel;
        TRACE_CLEAR();
        rt->host_trap = 0;
        rt->caller = code, rt->caller_inst = inst;
        if ((trap = callee->host(rt, callee->user, args, inst->memory)) || (trap = wm_host_trapped(rt)))
            TRAP_AFTER_HOST(trap);
        fuel_on = rt->fuel_on && rt->nesting == 1u;
        fuel = fuel_on ? rt->fuel : WM_NONE;
        REFRESH();
        if (rt->yielding && rt->nesting == 1u)
        {
            rt->yielding = 0;
            stop = WM_STOP_YIELD;
            goto suspend;
        }
        NEXT();
    }
    TRAP_WITH(WM_REASON_UNLINKED_IMPORT);

call_code:
    /* Within the instance: nothing of it to load again. */
    PUSH_FRAME();
    code = callee_code;
call_enter:
    fp = sp - code->param_slots;
    if (WM_UNLIKELY(rt->depth > rt->max_frames || sp + code->local_slots + code->max_stack > rt->stack_end))
    {
        ip = NULL;
        stop = WM_STOP_STACK_SHORT;
        goto suspend;
    }
    zero_slots(sp, code->local_slots);
    if (WM_UNLIKELY(!code->records))
    {
        ip = NULL;
        stop = WM_STOP_CODE_MISS;
        goto suspend;
    }
    code->used = 1;
    ENTER(code->records);

suspend:
    /*
     * A slice ends at the start of the first segment its fuel does not
     * cover, the rest of its fuel left: it goes on here, in this loop, with
     * nothing to look up. Only when it ran nothing since it last took its
     * fuel (rt->fuel) does the loop in place count the segment down to the
     * exact instruction, so a slice smaller than a segment still moves on.
     */
    if (stop == WM_STOP_FUEL_SHORT && (fuel != rt->fuel || fuel == 0u))
        stop = WM_STOP_FUEL;
    rt->saved.entry_depth = entry_depth;
    rt->saved.code = code;
    rt->saved.inst = inst;
    rt->saved.pc = (const uint8_t*)(const void*)ip;
    rt->saved.st = NULL;
    rt->saved.fp = fp;
    /*
     * Stops come at a segment's SEG or at a function's start. Where the
     * stack's top is at a SEG the records' map says (wm_place_at_cell),
     * when something needs it: the frame's locals end here.
     */
    rt->saved.sp = fp + code->param_slots + code->local_slots;
    rt->saved.inplace = 0;
    if (fuel_on)
        rt->fuel = fuel;
    rt->suspended = 1;
    return stop;
#undef IMM
#undef SIMM
#undef ENTER
#undef LO
#undef HI
#undef ADDR
#undef NEXT
#undef REFRESH
#undef PUSH_FRAME
}

const uint16_t* wm_fast_handlers(void)
{
    if (!fast_dispatch.handlers)
        run_fast(NULL, NULL, NULL, 0);
    return fast_dispatch.handlers;
}

/* Only wm_fast_add, which the part wm_fast attaches through, names these: a host that does not list it links none (decision 29). */
static const WmFast g_fast = {wm_fast_predecode, run_fast,         wm_code_load,       wm_reg_side,
                              wm_reg_sides_before, wm_place_at_cell, wm_place_near,      wm_fast_position,
                              wm_fast_handlers,  wm_code_remove_module, wm_fast_drop_one,
#if WM_HAS_MMU
                              page_fault,
#endif
};

int wm_fast_add_in(WmEngine* engine)
{
    engine->fast = &g_fast;
    return 0;
}
#else
int wm_fast_add_in(WmEngine* engine)
{
    engine->last_reason = WM_REASON_NO_PREDECODING;
    return -WM_EUNSUPPORTED;
}
#endif

int wm_fast_add(void) { return wm_fast_add_in(&wm_engine); }
