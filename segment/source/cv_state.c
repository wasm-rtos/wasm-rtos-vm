/*
 * A stopped coroutine as numbers, and back. The tape gives every place: the
 * segment a frame stands in begins with its instruction's offset. What was
 * done of a segment since (fuel ran out in it, or memory is waited for) is
 * a count of words, the same on every board, as the tape is.
 *
 *   MAGIC, slots, frames, status, fuel kept, not paid yet of the segment
 *   for each frame, innermost first: instance | crossed << 16, function,
 *       place (from its body), words into the segment, slots below its frame
 *   the slots
 */
#include "cv.h"
#include <string.h>
enum { MAGIC = 0x31474553, HEAD = 6, FRAME = 5 }; /* "SEG1": also the tape's version, for CV_SEGMENT is in it */

static CvPlace ends_of(const CvModule* m) { return (CvPlace)(m->nimports + m->nfuncs); }
/* The SEG of function FN that begins with PC, 0: none. */
static CvPlace seek(const CvModule* m, uint32_t fn, uint32_t pc)
{
    CvPlace at = cv_entry(m, (CvPlace)fn), end = fn + 1 < ends_of(m) ? cv_entry(m, (CvPlace)(fn + 1)) : m->tape->n;
    for (at += 2; at < end; ++at)
        if (cv_cost(m->tape, at, NULL) != 15) {
            uint32_t w = cv_word(m->tape, at, NULL);
            if ((w & 255) == OP_SEG && w >> CV_SEG_AT == pc) return at;
        }
    return 0;
}
static CvInstance* peer_of(CvInstance* in, uint32_t id)
{
#if CV_LINKS
    if (id != in->id) return in->peers ? in->peers[id] : NULL;
#endif
    return id ? NULL : in;
}

uint32_t cv_save(const CvFiber* f, uint32_t* to, uint32_t max)
{
    CvFiber at = *f;
    uint32_t n = HEAD, frames = 0, slots, i;
    const uint32_t *rp = f->v + f->rp, *end = f->v + f->cap;
    CvWhere w;
    if (f->status == CV_OK || f->status >= CV_DONE) return 0;
#define PUT(V) do { if (n < max) to[n] = (V); ++n; } while (0)
    for (;; ++frames) {
        uint32_t crossed = 0, base = 0, id = 0, entry;
        if (cv_where(&at, &w)) return 0;
        entry = cv_entry(at.in->m, (CvPlace)w.fn);
        if (!frames) slots = at.fp + (cv_word(at.in->m->tape, (CvPlace)(entry + 1), NULL) & 0xFFFF);
#if CV_LINKS
        id = at.in->id;
#endif
        at.rest = 0;
        if (rp != end) {
            crossed = *rp >> 12 == ends_of(at.in->m);
            base = rp[crossed] & 4095;
        }
        PUT(id | crossed << 16); PUT(w.fn); PUT(at.pos == entry ? ~(uint32_t)0 : w.pc); PUT(w.words); PUT(base);
        if (rp == end) break;
        at.fp = (uint16_t)(at.fp - base);
        at.pos = (CvPlace)(rp[crossed] >> 12);
        if (crossed) { if (!(at.in = peer_of(at.in, rp[2]))) return 0; rp += 3; } else ++rp;
    }
    if (slots > f->rp) slots = f->rp;
    for (i = 0; i < slots; ++i) PUT(f->v[i]);
    if (max >= HEAD) to[0] = MAGIC + ((uint32_t)CV_SEGMENT << 25), to[1] = slots, to[2] = frames + 1, to[3] = f->status, to[4] = f->bank, to[5] = f->rest;
    return n;
}

int cv_restore(CvFiber* f, CvInstance* first, const uint32_t* from, uint32_t n)
{
    uint32_t i, frames, slots, rp = f->cap, fp = 0;
    f->status = CV_BAD_MODULE;
    if (n < HEAD || from[0] != MAGIC + ((uint32_t)CV_SEGMENT << 25)) return CV_BAD_MODULE;
    slots = from[1], frames = from[2];
    if (!frames || slots > f->cap || frames > f->cap || n != HEAD + frames * FRAME + slots || from[3] >= CV_DONE || !from[3]) return CV_BAD_MODULE;
    for (i = frames; i--;) { /* outermost first */
        const uint32_t* x = from + HEAD + i * FRAME;
        CvInstance* in = peer_of(first, x[0] & 0xFFFF);
        CvPlace at, end;
        if (!in || x[1] < in->m->nimports || x[1] >= ends_of(in->m)) return CV_BAD_MODULE;
        at = cv_entry(in->m, (CvPlace)x[1]);
        if (x[2] != ~(uint32_t)0) {
            if (!(at = seek(in->m, x[1], x[2]))) return CV_BAD_MODULE;
            end = x[1] + 1 < ends_of(in->m) ? cv_entry(in->m, (CvPlace)(x[1] + 1)) : in->m->tape->n;
            if (x[3] >= end - at || (x[3] && cv_cost(in->m->tape, (CvPlace)(at + x[3]), NULL) == 15 && i)) return CV_BAD_MODULE;
            at = (CvPlace)(at + x[3]);
        }
        if (i) { /* a caller: the way back to it from the frame above */
            const uint32_t* y = x - FRAME;
            uint32_t crossed = y[0] >> 16 & 1;
            if (y[4] > 4095 || fp + y[4] > slots || rp < fp + 4) return CV_BAD_MODULE;
            fp += y[4];
            rp -= crossed ? 3 : 1;
            f->v[rp + crossed] = (uint32_t)at << 12 | y[4];
            if (crossed) {
                CvInstance* callee = peer_of(first, y[0] & 0xFFFF);
                if (!callee) return CV_BAD_MODULE;
                f->v[rp] = (uint32_t)ends_of(callee->m) << 12, f->v[rp + 2] = x[0] & 0xFFFF;
            } else if ((x[0] ^ y[0]) & 0xFFFF) return CV_BAD_MODULE;
        } else f->in = in, f->pos = at;
    }
    if (slots > rp) return CV_TRAP_STACK;
    memcpy(f->v, from + HEAD + frames * FRAME, slots * sizeof *f->v);
    f->fp = (uint16_t)fp, f->rp = (uint16_t)rp;
    f->bank = from[4], f->rest = (CvPlace)from[5];
    f->requested = 0;
    f->status = (uint8_t)from[3];
    return CV_OK;
}
