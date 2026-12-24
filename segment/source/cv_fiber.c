/* A coroutine from outside: started, and run for as much fuel as it is given. */
#include "cv.h"

int cv_start(CvFiber* f, CvInstance* in, CvPlace entry, const uint32_t* args, uint32_t nslots)
{
    f->in = in;
    f->fp = 0;
    f->rp = f->cap;
    f->pos = entry;
    f->rest = f->bank = 0;
    f->status = CV_FUEL;
    f->requested = 0;
    if (nslots > f->cap) return f->status = CV_TRAP_STACK;
    for (uint32_t i = 0; i < nslots; ++i) f->v[i] = args[i];
    return CV_OK;
}

/*
 * The window for what fits of a segment is here and not in the loop's own
 * frame: with it there, what the loop keeps on the stack is past the 64
 * bytes an AVR reaches at once.
 */
int cv_run(CvFiber* f, uint32_t grant)
{
    uint32_t window[CV_LINE + 1];
    /* No instruction can retire before the first record is paid. Read-only
       direct storage needs no I/O; line-backed code still uses the normal path. */
    if (!f->requested && grant < 14 && f->status == CV_FUEL && f->rest && f->in->m->tape->words) {
        CvPlace pos = f->pos;
        const uint8_t *costs = f->in->m->tape->costs;
        uint32_t cost = costs[pos / 2] >> ((pos & 1) * 4) & 15u;
        uint32_t bank = grant + f->bank;
        if (cost != 15 && bank < cost && bank < f->rest) { f->bank = bank; return CV_FUEL; }
    }
    return cv_loop(f, grant, window);
}
