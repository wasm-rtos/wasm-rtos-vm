/*
 * The interpreter loop over the module's own bytes. Branches take their
 * target from the side table, which advances with the code: every
 * instruction that owns an entry either jumps by it or steps past it. Part
 * of wm_exec.c, which includes it after the helpers both loops share.
 */
/*
 * The dispatch: computed goto where the compiler has labels as values (GCC,
 * Clang), a switch elsewhere. Each instruction's code ends with NEXT.
 */
#if WM_COMPUTED_GOTO
#define SWITCH(op)
#define CASE(n) l_##n:
#define DEFAULT l_default:
#define NEXT continue
#define FALLTHROUGH
#else
#define SWITCH(op) switch (op)
#define CASE(n) case n:
#define DEFAULT default:
#define NEXT break
/* Before a case its code runs into: a comment would not reach the compiler through CASE. */
#define FALLTHROUGH __attribute__((fallthrough))
#endif

/*
 * The loop in place, short of heap for a frame of the memory it accesses:
 * the access runs again when resumed, its fuel given back (decision 26);
 * any other failure traps.
 */
#define WAIT_OR_TRAP(E)                                                                                        \
    do                                                                                                         \
    {                                                                                                          \
        if (__builtin_expect(!strncmp((E), "exhaustion", 10), 0))                                             \
        {                                                                                                      \
            pc = access_start(pc);                                                                             \
            ++fuel;                                                                                            \
            stop = wm_memory_wait;                                                                             \
            goto suspend;                                                                                      \
        }                                                                                                      \
        TRAP(E);                                                                                               \
    } while (0)

WM_HOT WmResult wm_execute(WmRuntime* rt, WmCode* start_code, WmInstance* start_inst, int resume)
{
#if WM_PROFILE
    profile_start();
#endif
#if WM_PREDECODE
    /*
     * The loop in place runs part of a function of the register loop: where
     * fuel ends inside a segment, or a snapshot stopped. It keeps to that
     * function and hands back at the first place the register loop can
     * take over (the records' map, decision 28).
     */
    int mixed = 0;
    /* In the loop in place inside a function of the register loop: no place from near_from up to near, the next one. */
    uint32_t near_from = UINT32_MAX;
    WmPlace near;
    near.offset = UINT32_MAX;
    WmTail* tail = NULL;
    WmResult result = NULL;
#endif
#if WM_PREDECODE
    if (WM_RUNS_FAST((resume ? rt->saved.inst : start_inst)->module))
    {
#if !WM_PREDECODE
        WmResult result = NULL;
#endif
#if WM_PREDECODE
        /*
         * In a function that runs in place by itself: its side table stayed
         * with it, pinned on the stack. When the runtime may make records and
         * they fit, it moves to them on the way (decision 21, as engines with
         * two tiers replace a running function on its stack): the loop in
         * place goes on as part of the register loop and hands over at the
         * next segment, with the side table it has.
         */
        if (resume && rt->saved.inplace == 2u)
        {
            WmModule* m = rt->saved.inst->module;
            if (rt->makes_code && !wm_fast->load(m, rt->saved.code) && !wm_fast->side(m, rt->saved.code, &tail))
            {
                rt->saved.inplace = 1;
                mixed = 1;
            }
            goto in_place;
        }
        if (resume && rt->saved.inplace)
        {
            if ((result = wm_fast->side(rt->saved.inst->module, rt->saved.code, &tail)))
                return result;
            mixed = 1;
            goto in_place;
        }
#endif
        /* Back after waiting for memory at a callee's start (wm_memory_wait): room for it again, then its code. */
        if (resume && !rt->saved.pc && !rt->saved.inplace)
            result = wm_stack_stop;
        else
        {
            result = resume ? NULL : code_or_alone(rt, start_code, start_inst);
            if (result == wm_code_alone)
                goto in_place;
            if (result)
                return rt->nesting == 1u && !strncmp(result, "exhaustion", 10)
                           ? wait_at_start(rt, start_code, start_inst)
                           : result;
            result = wm_fast->run(rt, start_code, start_inst, resume);
        }
#if WM_PREDECODE
    fast_checked:
#endif
        for (;;)
        {
            /* A call the register loop stopped for room (decision 27): grown, it starts as a call of code it lacked. */
            if (result == wm_stack_stop && !(result = grow_for_call(rt)))
                result = wm_code_stop;
#if WM_HAS_MMU
            if (result == wm_page_stop)
            {
                if ((result = wm_fast->page_fault(rt)))
                {
                    /* Waiting for a frame, or for heap to make it in: still suspended at the access, which runs again. */
                    if (!strncmp(result, "exhaustion", 10))
                        return wm_memory_wait;
                    if (result != wm_page_wait)
                        rt->suspended = 0;
                    return result;
                }
            }
            else
#endif
            if (result == wm_code_back)
            {
                /* A function of the register loop returned to a caller running in place by itself. */
                mixed = 0;
                resume = 1;
                goto in_place;
            }
            else if (result == wm_code_stop)
            {
                if ((result = code_or_alone(rt, rt->saved.code, rt->saved.inst)) == wm_code_alone)
                {
                    /* Its frame is made, locals zeroed: it runs in place by itself, from its start. */
                    rt->saved.pc = rt->saved.code->body;
                    rt->saved.st = rt->saved.code->tail->side;
                    rt->saved.inplace = 2;
                    mixed = 0;
                    resume = 1;
                    goto in_place;
                }
                /* No heap for its code: it stays at the callee's start, and tries again when resumed. */
                if (result && !strncmp(result, "exhaustion", 10))
                    return wm_memory_wait;
                if (result)
                {
                    rt->suspended = 0;
#if WM_HAS_TRACE
                    rt->trap_code = rt->saved.code;
                    rt->trap_inst = rt->saved.inst;
                    rt->trap_depth = rt->depth;
#endif
                    return result;
                }
                rt->saved.pc = (const uint8_t*)(const void*)rt->saved.code->records;
            }
#if WM_PREDECODE
            else if (result == wm_fuel_short)
            {
                /* Stopped at a segment's SEG, its frame the stack machine's: the loop in place counts what fuel is left. */
                WmModule* m = rt->saved.inst->module;
                WmCode* c = rt->saved.code;
                WmPlace e;
                if (rt->fuel == 0)
                    return wm_fuel_exhausted;
                if ((result = wm_fast->side(m, c, &tail)))
                {
                    /*
                     * No heap for its side table: the slice ends here, a little
                     * early, its fuel left; a slice with fuel enough runs the
                     * segment whole and needs none (decision 28).
                     */
                    if (!strncmp(result, "exhaustion", 10))
                        return wm_fuel_exhausted;
                    rt->suspended = 0;
                    return result;
                }
                /* The loop in place starts the segment, and hands over at the next place: at once if it is a call or return here. */
                if (!wm_fast->place_at_cell(m, c, (uint32_t)((const WmCell*)(const void*)rt->saved.pc - c->records), &e, &near))
                {
                    rt->suspended = 0;
                    return wm_snapshot_invalid;
                }
                rt->saved.pc = m->bytes + e.offset;
                rt->saved.sp = rt->saved.fp + e.top;
                rt->saved.st = tail->side + e.sides;
                rt->saved.inplace = 1;
                mixed = 1;
                near_from = e.offset;
                resume = 1;
                goto in_place;
            }
#endif
            else
                return result;
            result = wm_fast->run(rt, NULL, NULL, 1);
        }
    }
#endif
#if WM_PREDECODE
in_place:;
#endif
    uint32_t entry_depth = rt->depth;
    WmCode* code;
    WmInstance* inst;
    const uint8_t* bytes;
    const uint8_t* pc;
    const WmSide* side;
    const WmSide* st;
    const WmSide* taken;
    uint32_t* fp;
    uint32_t* sp;
    uint8_t* mem;
    wm_size mem_size;
    WmFunc* callee;
    /* The function a call goes into: its code, in its instance. */
    WmCode* callee_code;
    WmInstance* callee_inst;
    WmResult trap = NULL;
    WmResult stop;
    /*
     * Only the outermost call stops for fuel: a host function's own calls run
     * to the end. Without fuel the counter still runs, from its top, so each
     * instruction costs one decrement and one test either way.
     */
    uint8_t fuel_on = rt->fuel_on && rt->nesting == 1u;
    uint32_t fuel = fuel_on ? rt->fuel : WM_NONE;

#if WM_PREDECODE
/* In a module that runs predecoded each function has its own side table, from 0, in its tail. */
#define INPLACE_SIDE (WM_RUNS_FAST(inst->module) ? (code->tail ? code->tail->side : NULL) : inst->module->side)
#define SIDE_BASE (WM_RUNS_FAST(inst->module) ? 0u : code->side)
#else
#define INPLACE_SIDE (inst->module->side)
#define SIDE_BASE (code->side)
#endif
#define REFRESH()                                                                                              \
    do                                                                                                         \
    {                                                                                                          \
        bytes = inst->module->bytes;                                                                           \
        side = INPLACE_SIDE;                                                                                   \
        mem = inst->memory ? inst->memory->data : NULL;                                                        \
        mem_size = mem ? WM_MEMORY_SIZE(inst->memory) : 0;                                                     \
    } while (0)

#define LOCAL(i) (code->local_offsets ? fp + code->local_offsets[i] : fp + (i))
#define LOCAL_SLOTS(i) (code->local_offsets ? code->local_offsets[(i) + 1u] - code->local_offsets[i] : 1u)

    if (resume)
    {
        const WmSuspended* saved = &rt->saved;
        entry_depth = saved->entry_depth;
        code = saved->code;
        inst = saved->inst;
        pc = saved->pc;
        st = saved->st;
        fp = saved->fp;
        sp = saved->sp;
        rt->suspended = 0;
        REFRESH();
    }
    else
    {
        code = start_code;
        inst = start_inst;
        fp = rt->sp;
        sp = fp + code->param_slots;
        REFRESH();
        pc = code->body;
        st = side + SIDE_BASE;
        goto enter;
    }

    for (;;)
    {
        uint8_t op;
#if WM_PREDECODE
        if (mixed && ((uint32_t)(pc - bytes) < near_from || (uint32_t)(pc - bytes) >= near.offset))
        {
            /*
             * Off the way from near_from to the next place: reaching it, or a
             * branch. The map is read only after a branch (wm_place_near).
             */
            uint32_t at = (uint32_t)(pc - bytes);
            WmPlace place;
            const WmPlace* e = at == near.offset ? &place : NULL;
            if (e)
                place = near;
            else if (wm_fast->place_near(inst->module, code, at, &place, &near))
                e = &place;
            near_from = at + 1u;
            if (e)
            {
                /* A call or a return: its fuel is charged here, the register loop runs it. */
                if (e->charge && fuel-- == 0)
                {
                    if (fuel_on)
                    {
                        fuel = 0;
                        stop = wm_fuel_exhausted;
                        goto suspend;
                    }
                    fuel = WM_NONE - 1u;
                }
                rt->saved.entry_depth = entry_depth;
                rt->saved.code = code;
                rt->saved.inst = inst;
                rt->saved.pc = (const uint8_t*)(const void*)(code->records + e->cell);
                rt->saved.st = NULL;
                rt->saved.fp = fp;
                rt->saved.sp = sp;
                rt->saved.inplace = 0;
                if (fuel_on)
                    rt->fuel = fuel;
                rt->suspended = 1;
                result = wm_fast->run(rt, NULL, NULL, 1);
                goto fast_checked;
            }
        }
#endif
        if (fuel-- == 0)
        {
            if (fuel_on)
            {
                fuel = 0;
                stop = wm_fuel_exhausted;
                goto suspend;
            }
            fuel = WM_NONE - 1u;
        }
        op = WM_RD8(pc++);
        WM_PROFILE_OP(op);
#if WM_COMPUTED_GOTO
        {
            /* One jump per instruction, straight to its code; the numeric ones share a path. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Winitializer-overrides"
            static const void* const dispatch[256] = {
                [0 ... 255] = &&l_default, [WM_OP_I32_EQZ ... WM_OP_I64_EXTEND32_S] = &&l_numeric, [WM_OP_UNREACHABLE] = &&l_WM_OP_UNREACHABLE, [WM_OP_NOP] = &&l_WM_OP_NOP, [WM_OP_BLOCK] = &&l_WM_OP_BLOCK, [WM_OP_LOOP] = &&l_WM_OP_LOOP, [WM_OP_IF] = &&l_WM_OP_IF, [WM_OP_BR_IF] = &&l_WM_OP_BR_IF, [WM_OP_ELSE] = &&l_WM_OP_ELSE, [WM_OP_BR] = &&l_WM_OP_BR, [WM_OP_BR_TABLE] = &&l_WM_OP_BR_TABLE, [WM_OP_END] = &&l_WM_OP_END, [WM_OP_RETURN] = &&l_WM_OP_RETURN, [WM_OP_CALL] = &&l_WM_OP_CALL, [WM_OP_CALL_INDIRECT] = &&l_WM_OP_CALL_INDIRECT, [WM_OP_DROP] = &&l_WM_OP_DROP, [WM_OP_SELECT] = &&l_WM_OP_SELECT, [WM_OP_SELECT_T] = &&l_WM_OP_SELECT_T, [WM_OP_LOCAL_GET] = &&l_WM_OP_LOCAL_GET, [WM_OP_LOCAL_SET] = &&l_WM_OP_LOCAL_SET, [WM_OP_LOCAL_TEE] = &&l_WM_OP_LOCAL_TEE, [WM_OP_GLOBAL_GET] = &&l_WM_OP_GLOBAL_GET, [WM_OP_GLOBAL_SET] = &&l_WM_OP_GLOBAL_SET, [WM_OP_I32_LOAD] = &&l_WM_OP_I32_LOAD, [WM_OP_I64_LOAD] = &&l_WM_OP_I64_LOAD, [WM_OP_F32_LOAD] = &&l_WM_OP_F32_LOAD, [WM_OP_F64_LOAD] = &&l_WM_OP_F64_LOAD, [WM_OP_I32_LOAD8_S] = &&l_WM_OP_I32_LOAD8_S, [WM_OP_I32_LOAD8_U] = &&l_WM_OP_I32_LOAD8_U, [WM_OP_I32_LOAD16_S] = &&l_WM_OP_I32_LOAD16_S, [WM_OP_I32_LOAD16_U] = &&l_WM_OP_I32_LOAD16_U, [WM_OP_I64_LOAD8_S] = &&l_WM_OP_I64_LOAD8_S, [WM_OP_I64_LOAD8_U] = &&l_WM_OP_I64_LOAD8_U, [WM_OP_I64_LOAD16_S] = &&l_WM_OP_I64_LOAD16_S, [WM_OP_I64_LOAD16_U] = &&l_WM_OP_I64_LOAD16_U, [WM_OP_I64_LOAD32_S] = &&l_WM_OP_I64_LOAD32_S, [WM_OP_I64_LOAD32_U] = &&l_WM_OP_I64_LOAD32_U, [WM_OP_I32_STORE] = &&l_WM_OP_I32_STORE, [WM_OP_I64_STORE] = &&l_WM_OP_I64_STORE, [WM_OP_F32_STORE] = &&l_WM_OP_F32_STORE, [WM_OP_F64_STORE] = &&l_WM_OP_F64_STORE, [WM_OP_I32_STORE8] = &&l_WM_OP_I32_STORE8, [WM_OP_I32_STORE16] = &&l_WM_OP_I32_STORE16, [WM_OP_I64_STORE8] = &&l_WM_OP_I64_STORE8, [WM_OP_I64_STORE16] = &&l_WM_OP_I64_STORE16, [WM_OP_I64_STORE32] = &&l_WM_OP_I64_STORE32, [WM_OP_MEMORY_SIZE] = &&l_WM_OP_MEMORY_SIZE, [WM_OP_MEMORY_GROW] = &&l_WM_OP_MEMORY_GROW, [WM_OP_I32_CONST] = &&l_WM_OP_I32_CONST, [WM_OP_F32_CONST] = &&l_WM_OP_F32_CONST, [WM_OP_F64_CONST] = &&l_WM_OP_F64_CONST, [WM_OP_PREFIX_FC] = &&l_WM_OP_PREFIX_FC,
#if WM_HAS_I64
                [WM_OP_I64_CONST] = &&l_WM_OP_I64_CONST,
#endif
#if WM_HAS_REF_TYPES
                [WM_OP_TABLE_GET] = &&l_WM_OP_TABLE_GET, [WM_OP_TABLE_SET] = &&l_WM_OP_TABLE_SET, [WM_OP_REF_NULL] = &&l_WM_OP_REF_NULL, [WM_OP_REF_IS_NULL] = &&l_WM_OP_REF_IS_NULL, [WM_OP_REF_FUNC] = &&l_WM_OP_REF_FUNC,
#endif
                /* The short paths last, so they win over the general code of the same opcodes. */
#define WM_RECORD_I32(NAME, name, OP, ARITY, EXPR) [OP] = &&l_i32_##name,
#include "wm_defs.def"
                [WM_OP_I32_LOAD] = &&f_WM_OP_I32_LOAD, [WM_OP_I32_STORE] = &&f_WM_OP_I32_STORE, [WM_OP_LOCAL_GET] = &&f_WM_OP_LOCAL_GET, [WM_OP_LOCAL_SET] = &&f_WM_OP_LOCAL_SET, [WM_OP_I32_CONST] = &&f_WM_OP_I32_CONST,};
#pragma GCC diagnostic pop
            goto *dispatch[op];
        }
    l_numeric:
#else
        if (op >= WM_OP_I32_EQZ && op <= WM_OP_I64_EXTEND32_S)
#endif
        {
            uint8_t d = WM_ROM8(wm_numeric + (op - WM_FIRST_NUMERIC));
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
                TRAP(trap);
            continue;
        }
#if WM_COMPUTED_GOTO
        /*
         * The most common instructions each with a short path, past the shared
         * numeric code: the i32 ones of wm_defs.def, then memory accesses.
         */
#define INPLACE_I32(name, ARITY)                                                                               \
    l_i32_##name:                                                                                              \
    {                                                                                                          \
        uint32_t b = sp[-1];                                                                                   \
        uint32_t a = (ARITY) == 2 ? sp[-2] : b;                                                                \
        sp -= (ARITY) - 1;                                                                                     \
        sp[-1] = i32_##name(a, b);                                                                             \
        continue;                                                                                              \
    }
#define WM_RECORD_I32(NAME, name, OP, ARITY, EXPR) INPLACE_I32(name, ARITY)
#include "wm_defs.def"
#undef INPLACE_I32
        /*
         * The commonest pairs run without a dispatch in between: the next
         * instruction is looked at, and taken here if there is fuel for it, so
         * fuel still counts every instruction and a stop falls where it would.
         */
#if WM_FUSE
#define TAKE_NEXT(OPCODE) (WM_RD8(pc) == (OPCODE) && fuel != 0 && (--fuel, ++pc, 1))
#else
#define TAKE_NEXT(OPCODE) 0
#endif
    f_WM_OP_LOCAL_GET:
        if (code->local_offsets)
            goto l_WM_OP_LOCAL_GET;
        *sp++ = fp[wm_leb_u32(&pc)];
        if (TAKE_NEXT(WM_OP_LOCAL_GET))
            *sp++ = fp[wm_leb_u32(&pc)];
        else if (TAKE_NEXT(WM_OP_I32_CONST))
            *sp++ = imm_s32(&pc);
        continue;
    f_WM_OP_LOCAL_SET:
        if (code->local_offsets)
            goto l_WM_OP_LOCAL_SET;
        fp[wm_leb_u32(&pc)] = *--sp;
        if (TAKE_NEXT(WM_OP_LOCAL_GET))
            *sp++ = fp[wm_leb_u32(&pc)];
        continue;
    f_WM_OP_I32_CONST:
    {
        uint32_t c = imm_s32(&pc);
        /* A constant is usually an operand: add, and, subtract and compare it at once. */
        if (TAKE_NEXT(WM_OP_I32_ADD))
            sp[-1] += c;
        else if (TAKE_NEXT(WM_OP_I32_AND))
            sp[-1] &= c;
        else if (TAKE_NEXT(WM_OP_I32_SUB))
            sp[-1] -= c;
        else if (TAKE_NEXT(WM_OP_I32_EQ))
            sp[-1] = sp[-1] == c;
        else if (TAKE_NEXT(WM_OP_I32_SHR_U))
            sp[-1] >>= c & 31u;
        else if (TAKE_NEXT(WM_OP_I32_SHL))
            sp[-1] <<= c & 31u;
        else
            *sp++ = c;
        continue;
    }
#undef TAKE_NEXT
    f_WM_OP_I32_LOAD:
    {
        uint32_t offset;
        uint32_t address = sp[-1];
        uint32_t value;
        wm_leb_u32(&pc);
        offset = wm_leb_u32(&pc);
        if (offset > mem_size || wm_out_of_bounds(address, offset + 4u, mem_size))
        {
#if WM_HAS_MMU
            if (!mem && inst->memory)
            {
                /* It may make a frame, and the heap give up code for it: this function keeps its records (pin_stacks). */
                rt->caller = code, rt->caller_inst = inst;
                {
                    uint32_t* moved = paged_access(rt->tlb, inst->memory, WM_OP_I32_LOAD, offset, sp, &trap);
                    if (__builtin_expect(!moved, 0))
                        WAIT_OR_TRAP(trap);
                    sp = moved;
                }
                continue;
            }
#endif
            TRAP(T_OOB_MEMORY);
        }
        __builtin_memcpy(&value, mem + address + offset, 4);
        sp[-1] = value;
        continue;
    }
    f_WM_OP_I32_STORE:
    {
        uint32_t offset;
        uint32_t address = sp[-2];
        wm_leb_u32(&pc);
        offset = wm_leb_u32(&pc);
        if (offset > mem_size || wm_out_of_bounds(address, offset + 4u, mem_size))
        {
#if WM_HAS_MMU
            if (!mem && inst->memory)
            {
                /* It may make a frame, and the heap give up code for it: this function keeps its records (pin_stacks). */
                rt->caller = code, rt->caller_inst = inst;
                {
                    uint32_t* moved = paged_access(rt->tlb, inst->memory, WM_OP_I32_STORE, offset, sp, &trap);
                    if (__builtin_expect(!moved, 0))
                        WAIT_OR_TRAP(trap);
                    sp = moved;
                }
                continue;
            }
#endif
            TRAP(T_OOB_MEMORY);
        }
        __builtin_memcpy(mem + address + offset, &sp[-1], 4);
        sp -= 2;
        continue;
    }
#endif
        SWITCH(op)
        {
            CASE(WM_OP_UNREACHABLE) TRAP(WM_ERR_TRAP("trap: unreachable"));
            CASE(WM_OP_NOP) NEXT;
            CASE(WM_OP_BLOCK)
            CASE(WM_OP_LOOP) skip_block_type(&pc); NEXT;
            CASE(WM_OP_IF)
                skip_block_type(&pc);
                if (*--sp)
                {
                    ++st;
                    NEXT;
                }
                taken = st;
                goto take;
            CASE(WM_OP_BR_IF)
                wm_leb_u32(&pc);
                if (!*--sp)
                {
                    ++st;
                    NEXT;
                }
                FALLTHROUGH;
            CASE(WM_OP_ELSE)
            CASE(WM_OP_BR)
                taken = st;
                goto take;
            CASE(WM_OP_BR_TABLE)
            {
                uint32_t count = wm_leb_u32(&pc);
                uint32_t index = *--sp;
                taken = st + (index < count ? index : count);
                goto take;
            }
            CASE(WM_OP_END)
                if (pc - 1 != code->end)
                    NEXT;
                /* The function's own end returns. */
                FALLTHROUGH;
            CASE(WM_OP_RETURN)
            {
                uint32_t n = code->result_slots;
                WmFrame* frame;
                copy_slots(fp, sp - n, n);
                sp = fp + n;
                if (rt->depth == entry_depth)
                {
                    if (fuel_on)
                        rt->fuel = fuel;
                    return NULL;
                }
                frame = &rt->frames[--rt->depth];
#if WM_PREDECODE
                if (!frame->st && WM_RUNS_FAST(frame->inst->module))
                {
                    /* Back to a caller of the register loop (decision 21): its records stayed, pinned on the stack. */
                    rt->saved.entry_depth = entry_depth;
                    rt->saved.code = frame->code;
                    rt->saved.inst = frame->inst;
                    rt->saved.pc = frame->pc;
                    rt->saved.st = NULL;
                    rt->saved.fp = frame->fp;
                    rt->saved.sp = sp;
                    rt->saved.inplace = 0;
                    if (fuel_on)
                        rt->fuel = fuel;
                    rt->suspended = 1;
                    result = wm_fast->run(rt, NULL, NULL, 1);
                    goto fast_checked;
                }
#endif
                pc = frame->pc;
                st = frame->st;
                fp = frame->fp;
                code = frame->code;
                /* Back from another instance: its memory and bytes again; within one they stayed. */
                if (frame->inst != inst)
                {
                    inst = frame->inst;
                    REFRESH();
                }
                else
                    side = INPLACE_SIDE;
                NEXT;
            }
            CASE(WM_OP_CALL)
            {
                uint32_t index = wm_leb_u32(&pc);
                const WmModule* m = inst->module;
                /* Within the instance: its code, and no object (decision 33). */
                if (index >= m->func_imports)
                {
                    callee_code = m->codes + (index - m->func_imports);
                    callee_inst = inst;
                    goto call_code;
                }
                callee = inst->funcs[index];
                goto call;
            }
            CASE(WM_OP_CALL_INDIRECT)
            {
                const WmType* type = WM_TYPE(inst->module, wm_leb_u32(&pc));
                WmTable* table = inst->tables[wm_leb_u32(&pc)];
                uint32_t index = *--sp;
                if (index >= table->size)
                    TRAP(WM_ERR_TRAP("trap: undefined element"));
                callee = (WmFunc*)table->elems[index];
                if (!callee)
                    TRAP(WM_ERR_TRAP("trap: uninitialized element"));
                if (callee->type != type && !wm_func_has_type(callee, type))
                    TRAP(WM_ERR_TRAP("trap: indirect call type mismatch"));
                goto call;
            }
            CASE(WM_OP_DROP)
                sp -= st->keep;
                ++st;
                NEXT;
            CASE(WM_OP_SELECT)
            CASE(WM_OP_SELECT_T)
            {
                uint32_t n;
                if (op == WM_OP_SELECT)
                    n = (st++)->keep;
                else
                {
                    wm_leb_u32(&pc);
                    n = wm_type_slots(WM_RD8(pc++));
                }
                if (!*--sp)
                    copy_slots(sp - 2u * n, sp - n, n);
                sp -= n;
                NEXT;
            }
            CASE(WM_OP_LOCAL_GET)
            CASE(WM_OP_LOCAL_SET)
            CASE(WM_OP_LOCAL_TEE)
            {
                uint32_t i = wm_leb_u32(&pc);
                uint32_t n;
                /* Most functions have only one-slot locals: a plain word each. */
                if (!code->local_offsets)
                {
                    if (op == WM_OP_LOCAL_GET)
                        *sp++ = fp[i];
                    else
                    {
                        fp[i] = sp[-1];
                        if (op == WM_OP_LOCAL_SET)
                            --sp;
                    }
                    NEXT;
                }
                n = LOCAL_SLOTS(i);
                if (op == WM_OP_LOCAL_GET)
                {
                    copy_slots(sp, LOCAL(i), n);
                    sp += n;
                }
                else
                {
                    copy_slots(LOCAL(i), sp - n, n);
                    if (op == WM_OP_LOCAL_SET)
                        sp -= n;
                }
                NEXT;
            }
            CASE(WM_OP_GLOBAL_GET)
            CASE(WM_OP_GLOBAL_SET)
            {
                WmGlobal* g = inst->globals[wm_leb_u32(&pc)];
                uint32_t n = wm_type_slots(g->type);
                /* The value as one or two slots, the way it lies in memory. */
                if (op == WM_OP_GLOBAL_GET)
                {
                    if (n == 1u)
                        *sp = (uint32_t)g->value;
                    else
                        __builtin_memcpy(sp, &g->value, 8);
                    sp += n;
                }
                else
                {
                    sp -= n;
                    if (n == 1u)
                        g->value = *sp;
                    else
                        __builtin_memcpy(&g->value, sp, 8);
                }
                NEXT;
            }
#if WM_HAS_REF_TYPES
            CASE(WM_OP_TABLE_GET)
            CASE(WM_OP_TABLE_SET)
            {
                WmTable* t = inst->tables[wm_leb_u32(&pc)];
                uintptr_t r = 0;
                uint32_t i;
                if (op == WM_OP_TABLE_SET)
                {
                    sp -= WM_REF_SLOTS;
                    r = get_ref(sp);
                }
                i = *--sp;
                if (i >= t->size)
                    TRAP(T_OOB_TABLE);
                if (op == WM_OP_TABLE_SET)
                    t->elems[i] = r;
                else
                {
                    put_ref(sp, t->elems[i]);
                    sp += WM_REF_SLOTS;
                }
                NEXT;
            }
#endif
            CASE(WM_OP_I32_LOAD) CASE(WM_OP_I64_LOAD) CASE(WM_OP_F32_LOAD) CASE(WM_OP_F64_LOAD) CASE(WM_OP_I32_LOAD8_S) CASE(WM_OP_I32_LOAD8_U) CASE(WM_OP_I32_LOAD16_S) CASE(WM_OP_I32_LOAD16_U)
            CASE(WM_OP_I64_LOAD8_S) CASE(WM_OP_I64_LOAD8_U) CASE(WM_OP_I64_LOAD16_S) CASE(WM_OP_I64_LOAD16_U) CASE(WM_OP_I64_LOAD32_S) CASE(WM_OP_I64_LOAD32_U)
            CASE(WM_OP_I32_STORE) CASE(WM_OP_I64_STORE) CASE(WM_OP_F32_STORE) CASE(WM_OP_F64_STORE) CASE(WM_OP_I32_STORE8) CASE(WM_OP_I32_STORE16) CASE(WM_OP_I64_STORE8) CASE(WM_OP_I64_STORE16) CASE(WM_OP_I64_STORE32)
            {
                uint8_t d = WM_ROM8(ACCESS + (op - WM_FIRST_ACCESS));
                uint8_t size = (uint8_t)(1u << (d & 3u));
                uint64_t value = 0;
                uint32_t address;
                uint32_t offset;
#if WM_HAS_MMU
                if (!mem && inst->memory)
                {
                    wm_leb_u32(&pc);
                    offset = wm_leb_u32(&pc);
                    /* It may make a frame, and the heap give up code for it: this function keeps its records (pin_stacks). */
                    rt->caller = code, rt->caller_inst = inst;
                    {
                        uint32_t* moved = paged_access(rt->tlb, inst->memory, op, offset, sp, &trap);
                        if (__builtin_expect(!moved, 0))
                            WAIT_OR_TRAP(trap);
                        sp = moved;
                    }
                    NEXT;
                }
#endif
                if (op >= WM_OP_I32_STORE)
                {
                    if (d & 8u)
                    {
                        sp -= 2;
                        value = get64(sp);
                    }
                    else
                        value = *--sp;
                }
                wm_leb_u32(&pc);
                offset = wm_leb_u32(&pc);
                address = *--sp;
                if (offset > mem_size || wm_out_of_bounds(address, offset + size, mem_size))
                    TRAP(T_OOB_MEMORY);
                address += offset;
                if (op >= WM_OP_I32_STORE)
                {
                    store_bytes(mem + address, value, size);
                    NEXT;
                }
                value = load_bytes(mem + address, size);
                if (d & 4u)
                    value = sign_extend(value, size);
                if (d & 8u)
                {
                    put64(sp, value);
                    sp += 2;
                }
                else
                    *sp++ = (uint32_t)value;
                NEXT;
            }
            CASE(WM_OP_MEMORY_SIZE)
                ++pc;
                *sp++ = inst->memory->pages;
                NEXT;
            CASE(WM_OP_MEMORY_GROW)
                ++pc;
#if WM_TRACKS_CALLERS
                rt->caller = code, rt->caller_inst = inst;
#endif
                sp[-1] = wm_memory_grow(inst->memory, sp[-1]);
                REFRESH();
                NEXT;
            CASE(WM_OP_I32_CONST) *sp++ = imm_s32(&pc); NEXT;
#if WM_HAS_I64
            CASE(WM_OP_I64_CONST)
                put64(sp, wm_leb_s64(&pc));
                sp += 2;
                NEXT;
#endif
            CASE(WM_OP_F32_CONST)
            CASE(WM_OP_F64_CONST)
            {
                uint8_t n = op == WM_OP_F32_CONST ? 4u : 8u;
                for (uint8_t i = 0; i < n; ++i)
                    ((uint8_t*)sp)[i] = WM_RD8(pc + i);
                pc += n;
                sp += n / 4u;
                NEXT;
            }
#if WM_HAS_REF_TYPES
            CASE(WM_OP_REF_NULL)
            CASE(WM_OP_REF_FUNC)
                if (op == WM_OP_REF_NULL)
                    ++pc, put_ref(sp, 0);
                else
                {
                    /* Its object, made the first time it is a value (decision 33). */
                    WmFunc* f = wm_instance_func(inst, wm_leb_u32(&pc));
                    if (!f)
                        TRAP(E_MEMORY);
                    put_ref(sp, (uintptr_t)f);
                }
                sp += WM_REF_SLOTS;
                NEXT;
            CASE(WM_OP_REF_IS_NULL)
                sp -= WM_REF_SLOTS;
                *sp = get_ref(sp) == 0;
                ++sp;
                NEXT;
#endif
            CASE(WM_OP_PREFIX_FC)
            {
                uint32_t sub = wm_leb_u32(&pc);
#if WM_HAS_FLOAT
                if (sub <= 7u)
                {
                    /* Saturating conversions: f32 or f64 to i32 (0-3) or i64 (4-7). */
                    uint8_t d = (uint8_t)(((sub & 2u) ? WM_NUM_F64 : WM_NUM_F32) | (sub >= 4u ? WM_NUM_WIDE : 0));
                    sp = op_float((uint8_t)(0xE0u + sub), d, sp, &trap);
                    NEXT;
                }
#endif
#if WM_TRACKS_CALLERS
                rt->caller = code, rt->caller_inst = inst;
#endif
                if (!(sp = misc(inst, sub, &pc, sp, &trap)))
                    TRAP(trap);
                REFRESH();
                NEXT;
            }
            DEFAULT TRAP(WM_ERR_TRAP("trap: illegal opcode"));
        }
        continue;

    take:
        if (taken->drop)
        {
            copy_slots(sp - taken->keep - taken->drop, sp - taken->keep, taken->keep);
            sp -= taken->drop;
        }
        pc = bytes + taken->pc;
        st = side + taken->st;
        continue;

    call:
        if (callee->code)
        {
            callee_code = callee->code;
            callee_inst = callee->instance;
            goto call_code;
        }
        if (callee->host)
        {
            uint32_t* args = sp - callee->param_slots;
            uint32_t room = callee->param_slots > callee->result_slots ? callee->param_slots : callee->result_slots;
            /* Within the caller's stack, which counts the call's results: this never traps, and never needs to grow. */
            if (args + room > rt->stack_end)
                TRAP(WM_ERR_EXHAUSTION("exhaustion: call stack exhausted"));
            rt->sp = args + room;
            /* The host may read the fuel, set it, or set it to 0 to stop the program. */
            if (fuel_on)
                rt->fuel = fuel;
            TRACE_CLEAR();
            rt->host_trap = NULL;
#if WM_TRACKS_CALLERS
            rt->caller = code, rt->caller_inst = inst;
#endif
            if ((trap = callee->host(rt, callee->user, args, inst->memory)) || (trap = rt->host_trap))
                TRAP_AFTER_HOST(trap);
            fuel_on = rt->fuel_on && rt->nesting == 1u;
            fuel = fuel_on ? rt->fuel : WM_NONE;
            sp = args + callee->result_slots;
            REFRESH();
            if (rt->yielding && rt->nesting == 1u)
            {
                rt->yielding = 0;
                stop = wm_yielded;
                goto suspend;
            }
        }
        else
            TRAP(WM_ERR_TRAP("trap: unlinked import"));
        continue;

    call_code:
        {
            /* The frames have one more than max_frames: a call past them grows them below. */
            WmFrame* frame = &rt->frames[rt->depth++];
            frame->pc = pc;
            frame->st = st;
            frame->fp = fp;
            frame->code = code;
            frame->inst = inst;
            code = callee_code;
            /* Into another instance: its memory may change too (wm_memory_clean); within one, only its side table. */
            if (callee_inst != inst)
            {
                WM_MEMORY_CHANGES(callee_inst->memory);
                inst = callee_inst;
                REFRESH();
            }
            else
                side = INPLACE_SIDE;
            fp = sp - code->param_slots;
#if WM_PREDECODE
            if (WM_RUNS_FAST(inst->module))
            {
                /*
                 * A call from a function running in place by itself (decision
                 * 21): the callee runs on its records when it has them, or
                 * where making them is safe, outside this loop, it gets them
                 * or runs in place too (code_or_alone).
                 */
                NEED_ROOM(sp + code->local_slots + code->max_stack);
                zero_slots(sp, code->local_slots);
                rt->saved.entry_depth = entry_depth;
                rt->saved.code = code;
                rt->saved.inst = inst;
                rt->saved.st = NULL;
                rt->saved.fp = fp;
                rt->saved.sp = sp + code->local_slots;
                rt->saved.inplace = 0;
                if (fuel_on)
                    rt->fuel = fuel;
                rt->suspended = 1;
                if (code->records)
                {
                    code->used = 1;
                    rt->saved.pc = (const uint8_t*)(const void*)code->records;
                    result = wm_fast->run(rt, NULL, NULL, 1);
                }
                else
                {
                    rt->saved.pc = NULL;
                    result = wm_code_stop;
                }
                goto fast_checked;
            }
#endif
            pc = code->body;
            st = side + SIDE_BASE;
        enter:
            NEED_ROOM(sp + code->local_slots + code->max_stack);
            zero_slots(sp, code->local_slots);
            sp += code->local_slots;
        }
        continue;

    suspend:
        /* Everything the loop needs to go on lies in plain data. */
        rt->saved.entry_depth = entry_depth;
        rt->saved.code = code;
        rt->saved.inst = inst;
        rt->saved.pc = pc;
        rt->saved.st = st;
        rt->saved.fp = fp;
        rt->saved.sp = sp;
#if WM_PREDECODE
        rt->saved.inplace = (uint8_t)(mixed ? 1u : WM_RUNS_FAST(inst->module) ? 2u : 0u);
#endif
        if (fuel_on)
            rt->fuel = fuel;
        rt->suspended = 1;
        return stop;
    }
}
