/* The tape: words the processor addresses, or lines of a store kept in RAM. */
#include "cv.h"

CvLine* cv_line(CvTape* t, CvPlace ord, int write, int* err)
{
    uint16_t tag = (uint16_t)(ord / CV_LINE + t->first);
    CvLine* l = t->lines + tag % t->nlines;
    if (l->tag != tag) {
        int r = 0;
        /* A pending write still owns its old line. Do not clear the dirty
           flag or recycle its tag before the backend has accepted it. */
        if (l->dirty) {
            do r = t->io(t->ctx, l->tag, l, 1); while (r == CV_WAIT && !err);
            if (r) { if (err) *err = r; return NULL; }
            l->dirty = 0;
        }
        do r = t->io(t->ctx, tag, l, 0); while (r == CV_WAIT && !err);
        if (r) { l->tag = 0xFFFF; if (err) *err = r; return NULL; }
        l->tag = tag;
        l->w[CV_LINE] = OP_EDGE;
    }
    l->dirty |= (uint8_t)write;
    return l;
}

uint32_t cv_word(CvTape* t, CvPlace ord, int* err)
{
    if (t->words) return t->words[ord];
    CvLine* l = cv_line(t, ord, 0, err);
    return l ? l->w[ord % CV_LINE] : 0;
}

int cv_cost(CvTape* t, CvPlace ord, int* err)
{
    const uint8_t* c = t->costs;
    if (!t->words) {
        CvLine* l = cv_line(t, ord, 0, err);
        if (!l) return 0;
        c = l->c;
        ord %= CV_LINE;
    }
    return c[ord / 2] >> (ord & 1 ? 4 : 0) & 15;
}
