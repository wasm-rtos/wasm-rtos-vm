/*
 * The segment loop against the loop in place: at every segment's start the
 * two machines are the same - place, callers, every used slot, globals,
 * memory and fuel; and at the end the same result or trap.
 * GRANT=n: slices of n instead, the end alone and the fuel compared. MOVE=1:
 * at every stop the coroutine is written down, wiped and made again. TIMER=1:
 * another thread asks it to stop at any time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>
#include "wm.h"
#include "wm_internal.h"
#include "cv.h"
enum { SLOTS = 4096, TURNS = 400000 };
static uint8_t buf[1 << 20], memory[65536], work[1 << 18], costs[1 << 19];
static uint32_t words[1 << 20], slots[SLOTS], globals[64];
static uint64_t bounds, inside, moves, unmoved, asked, half;
static int move;
static CvFiber* volatile running;
static void* timer(void* x) { struct timespec t = {0, 1}; (void)x; for (;;) { CvFiber* f = running; if (f) f->requested = 1; nanosleep(&t, NULL); } return NULL; }
static uint32_t leb(const uint8_t** p) { uint32_t v = 0, s = 0; uint8_t b; do b = *(*p)++, v |= (uint32_t)(b & 127) << s, s += 7; while (b & 128); return v; }
static const uint8_t* body(const CvModule* m, uint32_t k) { const uint8_t* p = buf + m->code; uint32_t n; leb(&p); for (n = leb(&p); k--; n = leb(&p)) p += n; return p; }
#define BAD(...) do { printf("%s turn %u fuel %llu: ", path, turn, (unsigned long long)used); printf(__VA_ARGS__); putchar('\n'); goto out; } while (0)
static int moved(CvFiber* f, CvInstance* in)
{
    static uint32_t state[8192]; uint32_t n = cv_save(f, state, 8192);
    if (!n) return ++unmoved, 0;
    memset(f->v, 0xA5, f->cap * 4u); f->pos = f->rest = f->bank = ~0u; f->fp = f->rp = 65535; f->in = NULL;
    ++moves;
    return cv_restore(f, in, state, n);
}
static int run(const char* path, uint32_t grant)
{
    FILE* f = fopen(path, "rb"); size_t n; uint32_t turn = 0, result[4] = {0}; uint64_t used = 0; int bad = 1, r, q;
    WmModule* wm = NULL; WmStore* st = wm_store_new(NULL); WmRuntime* rt = wm_runtime_new(st, SLOTS * 4, 256); WmInstance* wi = NULL; WmExtern x;
    CvTape t = {.words = words, .costs = costs, .cap = 1 << 20}; CvModule m; CvMemory mm = {.at = memory, .len = sizeof memory, .pagelog = 16};
    CvInstance in = {.m = &m, .mem = &mm, .globals = globals}; CvFiber fb = {.v = slots, .cap = SLOTS};
    if (!f) exit(2);
    n = fread(buf, 1, sizeof buf, f); fclose(f);
    memset(memory, 0, sizeof memory); memset(slots, 0, sizeof slots); memset(globals, 0, sizeof globals);
    if (wm_module_load(&wm, st, buf, (uint32_t)n) || wm_instance_new(&wi, st, wm, rt, NULL, NULL) || wm_instance_export(wi, "run", 3, &x)) BAD("the reference does not load");
    if ((r = cv_install(&m, buf, (CvPlace)n, &t, work, sizeof work)) || (r = cv_instance_init(&in)) || (r = cv_start(&fb, &in, cv_entry(&m, (CvPlace)cv_export(&m, "run", 3)), NULL, 0))) BAD("does not install: %d", r);
    { /* one segment for one place */
        uint32_t k, at, last;
        for (k = 0; k < (uint32_t)m.nfuncs; ++k) for (last = 0, at = cv_entry(&m, k) + 2; at < (k + 1 < m.nfuncs ? cv_entry(&m, k + 1) : t.n); ++at)
            if (cv_cost(&t, at, NULL) != 15 && (words[at] & 255) == OP_SEG && words[at] >> CV_SEG_AT) { if (words[at] >> CV_SEG_AT <= last) BAD("two segments at %u of function %u", last, k); last = words[at] >> CV_SEG_AT; }
    }
    wm_set_fuel(rt, 0); q = wm_call(rt, x.as.func, NULL, result);
    for (;; ++turn) {
        uint32_t g = grant, left;
        CvWhere w;
        do fb.requested = 0, r = cv_run(&fb, 0); while (r == CV_YIELD); /* the timer may be late */
        if (!grant && r == CV_FUEL) g = fb.rest - fb.bank;
        if (r == CV_FUEL && move && moved(&fb, &in)) BAD("does not go on elsewhere");
        if (r == CV_FUEL) {
            running = getenv("TIMER") ? &fb : NULL;
            for (r = cv_run(&fb, g); r == CV_YIELD; r = cv_run(&fb, 0)) {
                ++asked; running = NULL; fb.requested = 0;
                if (!cv_where(&fb, &w)) { if (w.into) BAD("stopped by the timer inside of a segment"); if (w.words) ++half; } else BAD("stopped by the timer at no place");
                if (move && moved(&fb, &in)) BAD("does not go on elsewhere after the timer");
                running = &fb;
            }
            running = NULL; fb.requested = 0;
        }
        if (q == WM_STOP_FUEL) { wm_set_fuel(rt, g); q = wm_resume(rt, result); }
        left = wm_get_fuel(rt); used += g;
        if (r == CV_FUEL && q == WM_STOP_FUEL) {
            uint32_t depth = rt->depth, *rp = slots + fb.rp, fp = fb.fp, i, used_slots = (uint32_t)(rt->saved.sp - rt->stack), at;
            if (turn >= TURNS) { bad = 0; goto out; }
            if (grant) continue;
            if (fb.bank) BAD("%u of fuel kept", fb.bank);
            if (cv_where(&fb, &w)) { ++inside; continue; }
            if (w.into) BAD("%u operations into a segment", w.into);
            ++bounds;
            at = (uint32_t)(rt->saved.pc - body(&m, w.fn));
            if (at != w.pc) BAD("at %u of function %u, the reference at %u", w.pc, w.fn, at);
            if (rt->saved.fp - rt->stack != fp) BAD("frame at %u, the reference's at %u", fp, (unsigned)(rt->saved.fp - rt->stack));
            while (depth--) {
                uint32_t word = words[*rp >> 12] ; fp -= *rp & 4095; ++rp;
                if ((word & 255) != OP_SEG) BAD("a return to no segment");
                if (rt->frames[depth].fp - rt->stack != fp) BAD("caller %u: its frame at %u", depth, fp);
                { CvFiber up = fb; up.pos = rp[-1] >> 12; up.rest = 0; if (cv_where(&up, &w)) BAD("caller %u: no place", depth); }
                if (rt->frames[depth].pc - body(&m, w.fn) != w.pc) BAD("caller %u at %u, the reference at %d", depth, w.pc, (int)(rt->frames[depth].pc - body(&m, w.fn)));
            }
            if (rp != slots + SLOTS) BAD("not as many callers");
            for (i = 0; i < used_slots; ++i) if (slots[i] != rt->stack[i]) BAD("slot %u of %u (frame %u): %x, the reference %x; at %u", i, used_slots, fb.fp, slots[i], rt->stack[i], w.pc);
            { uint32_t size; const uint8_t* d = wi->memory ? wm_memory_data(wi->memory, &size) : NULL; if (d && memcmp(d, memory, sizeof memory)) BAD("memory"); }
            if (globals[0] != (uint32_t)wi->globals[0]->value || (globals[1] | (uint64_t)globals[2] << 32) != wi->globals[1]->value) BAD("globals");
            continue;
        }
        if (r == CV_DONE && !q) { if (slots[0] != result[0]) BAD("result %x, the reference %x", slots[0], result[0]); { uint32_t size; const uint8_t* d = wi->memory ? wm_memory_data(wi->memory, &size) : NULL; if (d && memcmp(d, memory, sizeof memory)) BAD("memory at the end"); } if (fb.bank != left) BAD("fuel left %u, the reference %u", fb.bank, left); }
        else if (!(r >= CV_TRAP_UNREACHABLE && q < 0)) BAD("ends with %d, the reference with %d (%u)", r, q, q < 0 ? wm_last_reason() : 0);
        break;
    }
    bad = 0;
out:
    wm_runtime_free(rt); wm_instance_free(wi); wm_module_free(wm); wm_store_free(st);
    return bad;
}
int main(int argc, char** argv)
{
    int bad = 0; const char* g = getenv("GRANT");
    pthread_t th; move = getenv("MOVE") != NULL; if (getenv("TIMER")) pthread_create(&th, NULL, timer, NULL);
    for (int i = 1; i < argc; ++i) bad += run(argv[i], g ? (uint32_t)atoi(g) : 0);
    printf("%d programs, %d differ; %llu boundaries the same; %llu without a place; moved %llu, not %llu; the timer stopped %llu, %llu of them in a segment entered\n", argc - 1, bad, (unsigned long long)bounds,
           (unsigned long long)inside, (unsigned long long)moves, (unsigned long long)unmoved, (unsigned long long)asked, (unsigned long long)half);
    return bad != 0;
}
