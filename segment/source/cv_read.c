/* A module's bytes: numbers, types, imports, globals, constant expressions, heads of segments. */
#include "cv_load.h"

#if defined(__GNUC__)
__attribute__((noreturn, noinline))
#endif
void cv_fail(Tr* T, int e) { longjmp(T->fail, e); }

void cv_reader(Tr* T, const CvModule* m, CvInstance* in)
{
    memset(T, 0, sizeof *T);
    T->m = (CvModule*)(uintptr_t)m; T->in = in; T->t = m->tape; T->base = m->bytes; T->end = m->len; T->sought = (U)~0u;
}

#if CV_LINKS
uint32_t cv_ref(const CvInstance* in, U func) { return (uint32_t)1 << 31 | (uint32_t)in->id << 20 | cv_entry(in->m, func); }
#endif

/* ---- numbers ---- */
uint8_t cv_u8(Tr* T) { NEED(T->p < T->end); return CV_BYTE(T->base + T->p++); }
uint32_t cv_leb32(Tr* T)
{
    uint32_t v = 0; uint8_t b, s = 0;
    do { b = cv_u8(T); NEED(s < 28 || b < 16); v |= (uint32_t)(b & 127) << s; s += 7; } while (b & 128);
    return v;
}
U cv_leb(Tr* T) { uint32_t v = cv_leb32(T); if (v > (U)~0u) FAIL(CV_TOO_BIG); return (U)v; }
int32_t cv_sleb(Tr* T)
{
    uint32_t v = 0; uint8_t b, s = 0;
    do { b = cv_u8(T); NEED(s < 28 || (b & 0x80) == 0); if (s == 28) NEED((b & 0x78) == 0 || (b & 0x78) == 0x78); v |= (uint32_t)(b & 127) << s; s += 7; } while (b & 128);
    if (s < 32 && b & 64) v |= ~(uint32_t)0 << s;
    return (int32_t)v;
}
#if CV_I64
uint64_t cv_sleb64(Tr* T)
{
    uint64_t v = 0; uint8_t b, s = 0;
    do { b = cv_u8(T); NEED(s < 63 || b == 0 || b == 0x7F); v |= (uint64_t)(b & 127) << s; s += 7; } while (b & 128);
    return s < 64 && b & 64 ? v | ~(uint64_t)0 << s : v;
}
#endif
void cv_skip(Tr* T, U n) { NEED(n <= T->end - T->p); T->p += n; }

/* ---- types ---- */
uint8_t cv_valtype(Tr* T)
{
    uint8_t t = cv_u8(T);
    if (t == I32 || (CV_I64 && t == I64) || (CV_FLOAT && (t == F32 || t == F64)) || (CV_REFS && (t == FUNCREF || t == EXTERNREF))) return t;
    if (t == I64 || t == F32 || t == F64 || t == FUNCREF || t == EXTERNREF || t == 0x7B) FAIL(CV_UNSUPPORTED);
    FAIL(CV_BAD_MODULE);
}
/* Scans: loading only. */
void cv_type_at(Tr* T, U k)
{
    T->p = T->m->types;
    NEED(T->p && k < cv_leb(T));
    for (;;) {
        NEED(cv_u8(T) == 0x60);
        if (!k--) return;
        cv_skip(T, cv_leb(T)); cv_skip(T, cv_leb(T));
    }
}
static U count(const uint8_t** p) { U v = 0; uint8_t b, s = 0; do { b = CV_BYTE((*p)++); v |= (U)(b & 127) << s; s += 7; } while (b & 128); return v; }
int cv_same_type(const uint8_t* a, const uint8_t* b)
{
    for (uint8_t k = 0; k < 2; ++k) {
        U n = count(&a);
        if (n != count(&b)) return 0;
        for (; n; --n) if (CV_BYTE(a++) != CV_BYTE(b++)) return 0;
    }
    return 1;
}
U cv_canon(Tr* T, U k)
{
    U i = 0, p = T->p; const uint8_t* it;
    cv_type_at(T, k); it = T->base + T->p;
    for (;; ++i) { cv_type_at(T, i); if (i == k || cv_same_type(T->base + T->p, it)) break; }
    T->p = p;
    if (i > 2046) FAIL(CV_TOO_BIG); /* with one more: 11 bits in a table */
    return i;
}

/* ---- imports ---- */
void cv_limits(Tr* T, uint32_t* min, uint32_t* max, uint8_t* pagelog)
{
    uint8_t f = cv_u8(T), page = 16;
    NEED((f & ~(pagelog ? 9 : 1)) == 0);
    *min = cv_leb32(T);
    *max = f & 1 ? cv_leb32(T) : ~(uint32_t)0;
    if (f & 8) { page = (uint8_t)cv_leb32(T); NEED(page == 0 || page == 16); }
    NEED(*min <= *max);
    if (pagelog) { *pagelog = page; if (page) NEED(*min <= 65536 && (!(f & 1) || *max <= 65536)); }
}
uint8_t cv_import(Tr* T) { cv_skip(T, cv_leb(T)); cv_skip(T, cv_leb(T)); return cv_u8(T); }
void cv_import_skip(Tr* T, uint8_t kind)
{
    if (kind == 0) cv_leb(T);
    else if (kind == 3) cv_skip(T, 2);
    else { uint32_t a, b; uint8_t l; if (kind == 1) cv_u8(T); cv_limits(T, &a, &b, kind == 2 ? &l : NULL); }
}
/* What the K-th import of this KIND says. */
static void import_at(Tr* T, uint8_t kind, U k)
{
    T->p = T->m->imports; cv_leb(T);
    for (;;) { uint8_t is = cv_import(T); if (is == kind && !k--) return; cv_import_skip(T, is); }
}
U cv_func_type(Tr* T, U f)
{
    U p = T->p, k;
    NEED(f < (U)T->m->nimports + T->m->nfuncs);
    if (f < T->m->nimports) { import_at(T, 0, f); k = cv_leb(T); }
    else {
        f -= T->m->nimports;
        T->p = T->m->funcs; cv_leb(T);
        do k = cv_leb(T); while (f--);
    }
    T->p = p;
    return k;
}
uint8_t cv_table_type(const CvModule* m, U k, uint32_t* min, uint32_t* max)
{
    Tr tr, *T = &tr; uint8_t t;
    cv_reader(T, m, NULL);
    if (k < m->nimptables) import_at(T, 1, k);
    else {
        T->p = m->tables; cv_leb(T);
        for (k -= m->nimptables; k; --k) { cv_u8(T); cv_limits(T, min, max, NULL); }
    }
    t = cv_u8(T);
    cv_limits(T, min, max, NULL);
    return t;
}

/* ---- globals ---- */
uint8_t cv_global(Tr* T, U k, U* s, uint8_t* how)
{
    uint8_t t;
    *s = 0;
    NEED(k < (U)T->m->nglobals + T->m->nimpglobals);
    if (k < T->m->nimpglobals) { import_at(T, 3, k); *s = k; t = cv_u8(T); *how = cv_u8(T) | 2; return t; }
    T->p = T->m->globals; cv_leb(T);
    for (k -= T->m->nimpglobals;; --k) {
        t = cv_u8(T); *how = cv_u8(T);
        if (!k) return t;
        *s += width(t);
        cv_expr(T, ANY, NULL);
    }
}
void cv_expr(Tr* T, uint8_t type, uint32_t* v)
{
    enum { DEEP = CV_REFS ? 8 : 1 }; /* operands at once */
    uint32_t x[DEEP][2]; uint8_t is[DEEP]; unsigned n = 0;
    for (;;) {
        uint8_t op = cv_u8(T), got = ANY; uint32_t y[2] = {0, 0};
        switch (op) {
        case 0x0B:
            NEED(n == 1 && (!type || is[0] == type));
            if (v) { v[0] = x[0][0]; if (width(type) == 2) v[1] = x[0][1]; }
            return;
        case 0x41: y[0] = (uint32_t)cv_sleb(T); got = I32; break;
#if CV_I64
        case 0x42: { uint64_t z = cv_sleb64(T); y[0] = (uint32_t)z, y[1] = (uint32_t)(z >> 32); got = I64; break; }
        case 0x43: case 0x44: for (unsigned i = 0; i < (op - 0x42u) * 4; ++i) y[i / 4] |= (uint32_t)cv_u8(T) << 8 * (i % 4); got = op == 0x43 ? F32 : F64; break;
#else
        case 0x42: case 0x43: case 0x44: FAIL(CV_UNSUPPORTED);
#endif
#if CV_REFS
        case 0x23: {
            U k = cv_leb(T), s, p = T->p; uint8_t how;
            if (!type) break;
            got = cv_global(T, k, &s, &how); T->p = p;
            NEED(how == 2); /* imported, never set */
            if (T->in) {
                const uint32_t* g = T->in->far[s];
                y[0] = g[0]; if (width(got) == 2) y[1] = g[1];
            }
            break;
        }
        case 0xD0: got = cv_u8(T); NEED(got == FUNCREF || got == EXTERNREF); break;
        case 0xD2: {
            U k = cv_leb(T);
            NEED(k < (U)T->m->nimports + T->m->nfuncs);
            if (k == T->sought) T->found = 1;
            if (T->in && type) y[0] = cv_ref(T->in, k);
            got = FUNCREF;
            break;
        }
        case 0x6A: case 0x6B: case 0x6C: case 0x7C: case 0x7D: case 0x7E: {
            uint32_t *a, *b;
            got = op < 0x70 ? I32 : I64;
            NEED(n >= 2 && (!type || (is[n - 1] == got && is[n - 2] == got)));
            n -= 2; a = x[n], b = x[n + 1];
            if (got == I32) { op -= 0x6A; y[0] = !op ? a[0] + b[0] : op == 1 ? a[0] - b[0] : a[0] * b[0]; }
#if CV_I64
            else {
                uint64_t l = (uint64_t)a[1] << 32 | a[0], r = (uint64_t)b[1] << 32 | b[0];
                op -= 0x7C; l = !op ? l + r : op == 1 ? l - r : l * r;
                y[0] = (uint32_t)l, y[1] = (uint32_t)(l >> 32);
            }
#endif
            break;
        }
#endif
        default: FAIL(op == 0xFD ? CV_UNSUPPORTED : CV_BAD_MODULE);
        }
        if (n == DEEP) FAIL(CV_TOO_BIG);
        x[n][0] = y[0], x[n][1] = y[1]; is[n++] = got;
    }
}

/* ---- segments ---- */
void cv_elem(Tr* T, CvSeg* g)
{
    uint32_t f = cv_leb32(T);
    memset(g, 0, sizeof *g);
    g->type = FUNCREF;
#if CV_REFS
    NEED(f < 8);
    if (f & 1) g->mode = f & 3;
    g->exprs = f >> 2;
#else
    if (f) FAIL(CV_UNSUPPORTED);
#endif
    if (!g->mode) { if (f & 2) g->where = cv_leb32(T); NEED(g->where < T->m->ntables); cv_expr(T, I32, &g->at); }
#if CV_REFS
    if (f & 3) { uint8_t b = cv_u8(T); if (g->exprs) NEED((g->type = b) == FUNCREF || b == EXTERNREF); else NEED(b == 0); }
    if (!g->mode) { uint32_t min, max; NEED(cv_table_type(T->m, (U)g->where, &min, &max) == g->type); }
#endif
    g->n = cv_leb(T);
}
uint32_t cv_item(Tr* T, const CvSeg* g)
{
    U k;
#if CV_REFS
    uint32_t v = 0;
    if (g->exprs) { cv_expr(T, g->type, &v); return v; }
#endif
    (void)g;
    k = cv_leb(T);
    NEED(k < (U)T->m->nimports + T->m->nfuncs);
    if (!T->in) { if (k == T->sought) T->found = 1; return 0; }
#if CV_REFS
    return cv_ref(T->in, k);
#else
    return cv_entry(T->m, k);
#endif
}
void cv_data(Tr* T, CvSeg* g)
{
    uint32_t f = cv_leb32(T);
    NEED(f < 3);
    if (!CV_REFS && f) FAIL(CV_UNSUPPORTED);
    memset(g, 0, sizeof *g);
    g->mode = f & 1;
    if (!g->mode) { if (f) NEED(cv_leb(T) == 0); NEED(T->m->hasmem); cv_expr(T, I32, &g->at); }
    g->n = cv_leb(T);
}
