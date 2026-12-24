/*
 * Instances: what they export, what they are linked with, how they begin;
 * and what the loop leaves to others as it is rare: memory and tables in
 * bulk, references, calls from one instance to another.
 */
#include "cv_load.h"

/* ---- exports and imports ---- */
/* The export of this name: its kind, its number to K; -1: none. WANT: of this kind only; ~0: any. */
static int find(const CvModule* m, const char* name, U len, uint8_t want, U* k)
{
    Tr tr, *T = &tr; U n;
    cv_reader(T, m, NULL);
    if (!m->exports || setjmp(T->fail)) return -1;
    T->p = m->exports;
    for (n = cv_leb(T); n; --n) {
        U l = cv_leb(T), at = T->p, i; uint8_t kind;
        cv_skip(T, l); kind = cv_u8(T); *k = cv_leb(T);
        if (l != len || (kind != want && want != 0xFF)) continue;
        for (i = 0; i < l && CV_BYTE(T->base + at + i) == (uint8_t)name[i]; ++i) {}
        if (i == l) return kind;
    }
    return -1;
}
int cv_export(const CvModule* m, const char* name, U len) { U k; return find(m, name, len, 0, &k) < 0 ? -1 : (int)k; }

#if CV_LINKS
static CvInstance* peer(CvInstance* in, uint32_t ref) { uint32_t id = ref >> 20 & 2047; return id == in->id ? in : in->peers[id]; }
#endif
#if CV_REFS
/* The type of a function, by its ENTER on the tape: as its module has it. */
static uint32_t type_of(CvInstance* in, uint32_t entry) { return cv_word(in->m->tape, (U)(entry & 0xFFFFF) + 1, NULL) >> 16; }
static const uint8_t* sig(CvInstance* in, U type, Tr* T) { cv_reader(T, in->m, NULL); cv_type_at(T, type); return T->base + T->p; }

int cv_extern(CvInstance* in, const char* name, U len, CvExtern* e)
{
    Tr tr, *T = &tr; U k, s; uint8_t how; int kind = find(in->m, name, len, 0xFF, &k);
    if (kind < 0) return -1;
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    if (kind == 0) e->ref = cv_ref(in, k);
    else if (kind == 1) e->table = in->tables[k];
    else if (kind == 2) e->mem = in->mem;
    else {
        cv_reader(T, in->m, NULL);
        if (setjmp(T->fail)) return -1;
        e->type = cv_global(T, k, &s, &how);
        e->mut = how & 1;
        e->global = how & 2 ? in->far[s] : in->globals + s;
    }
    return 0;
}

int cv_link(CvInstance* in, CvFind* give, void* ctx)
{
    Tr tr, other, *T = &tr; const CvModule* m = in->m; U n, f = 0, t = 0, g = 0; int r;
    cv_reader(T, m, NULL);
    if ((r = setjmp(T->fail))) return r;
    if (!m->imports) return CV_OK;
    T->p = m->imports;
    for (n = cv_leb(T); n; --n) {
        CvExtern e; U ml = cv_leb(T), mod = T->p, nl, name; uint8_t kind; uint32_t min, max;
        cv_skip(T, ml); nl = cv_leb(T); name = T->p; cv_skip(T, nl); kind = cv_u8(T);
        memset(&e, 0, sizeof e);
        e.kind = kind;
        if (give(ctx, T->base + mod, ml, T->base + name, nl, &e) || e.kind != kind) return CV_UNLINKABLE;
        if (kind == 0) {
            U type = cv_leb(T), p = T->p; const uint8_t* a = e.sig;
            if (e.ref >> 31) { CvInstance* o = peer(in, e.ref); a = sig(o, (U)(type_of(o, e.ref) - 1), &other); }
            cv_type_at(T, type);
            if (a && !cv_same_type(a, T->base + T->p)) return CV_UNLINKABLE;
            T->p = p;
            if (in->links) in->links[f] = e.ref; else if (e.ref) return CV_UNLINKABLE;
            ++f;
        } else if (kind == 1) {
            uint8_t type = cv_u8(T);
            cv_limits(T, &min, &max, NULL);
            if (type != e.table->type || e.table->len < min || e.table->max > max) return CV_UNLINKABLE;
            in->tables[t++] = e.table;
        } else if (kind == 2) {
            uint8_t log;
            cv_limits(T, &min, &max, &log);
            if (log != e.mem->pagelog || e.mem->len >> log < min || e.mem->max > max) return CV_UNLINKABLE;
            in->mem = e.mem;
        } else {
            uint8_t type = cv_u8(T);
            if (type != e.type || cv_u8(T) != e.mut) return CV_UNLINKABLE;
            in->far[g++] = e.global;
        }
    }
    return CV_OK;
}
#endif

/* ---- tables ---- */
/* References as a table has them, and back. */
#if CV_REFS
static void put(CvInstance* in, CvTable* t, uint32_t i, uint32_t v)
{
    if (t->type == FUNCREF && v && (v >> 20 & 2047) == t->owner) v = type_of(peer(in, v), v) << 20 | (v & 0xFFFFF);
    t->at[i] = v;
}
static uint32_t get(const CvTable* t, uint32_t i)
{
    uint32_t v = t->at[i];
    return t->type == FUNCREF && v && !(v >> 31) ? (uint32_t)1 << 31 | (uint32_t)t->owner << 20 | (v & 0xFFFFF) : v;
}
#else
static void put(CvInstance* in, CvTable* t, uint32_t i, uint32_t v) { t->at[i] = cv_word(in->m->tape, (U)v + 1, NULL) >> 16 << 20 | v; }
#endif
static int beyond(uint32_t at, uint32_t n, uint32_t len) { return n > len || at > len - n; }

/* ---- segments ---- */
static int gone(const CvInstance* in, U k, int drop)
{
#if CV_REFS
    uint8_t *b, bit = (uint8_t)(1u << k % 8);
    if (k >= in->m->nsegs) return 0; /* the code asks for none */
    b = in->dropped + k / 8;
    if (drop) *b |= bit;
    return *b & bit;
#else
    return (void)in, (void)k, (void)drop, 0;
#endif
}
/* N items of the segment at the reader, from S on, to D of its table. */
static int init_table(Tr* T, CvSeg* g, CvTable* t, uint32_t d, uint32_t s, uint32_t n)
{
    if (beyond(s, n, g->n) || beyond(d, n, t->len)) return CV_TRAP_TABLE;
#if CV_REFS
    for (; s; --s) cv_item(T, g), --g->n; /* on to the first */
#endif
    for (; n; --n, --g->n) put(T->in, t, d++, cv_item(T, g));
    return CV_OK;
}
/*
 * memory.init (8, from LEN bytes at FROM), memory.copy (10), memory.fill (11):
 * to A[0], from A[1], A[2] bytes: a piece at a time, what is left kept in A,
 * so a wait, or a stop asked for, goes on from there. What it costs is paid
 * once, whatever the pieces.
 */
enum { PIECE = 256 };
static int bulk(CvMemory* m, uint32_t* a, unsigned op, const uint8_t* from, U len, const volatile uint8_t* stop)
{
    uint32_t n = a[2], d = a[0], s = a[1];
    CvBlock b = {0};
    if (beyond(d, n, m->len) || (op != 11 && beyond(s, n, op == 8 ? len : m->len))) return CV_TRAP_MEMORY;
    if (!m->page && op != 8)
        for (; n; ) {
            uint32_t k = n < PIECE ? n : PIECE, back = op == 10 && a[0] > a[1] ? n - k : 0; /* over itself upwards: from its end */
            if (op == 11) memset(m->at + a[0], (int)(s & 255), k); else memmove(m->at + a[0] + back, m->at + a[1] + back, k);
            if (!back && !(op == 10 && a[0] > a[1])) { a[0] += k; if (op == 10) a[1] += k; }
            a[2] = n -= k;
            if (n && stop && *stop) return CV_YIELD;
        }
    for (; n; a[2] = --n) {
        uint32_t k = op == 10 && d > s ? n - 1 : 0, v = s;
        int r;
        if (op == 8) v = CV_BYTE(from + a[1]);
        else if (op == 10 && (r = cv_access(m, a[1] + k, 0, 1, 0, &v, &b))) return r;
        if ((r = cv_access(m, a[0] + k, 0, 1, 1, &v, &b))) return r;
        if (!(op == 10 && d > s)) { ++a[0]; if (op != 11) ++a[1]; }
        if (!(n & 63) && stop && *stop) { a[2] = n - 1; if (n > 1) return CV_YIELD; }
    }
    return CV_OK;
}

int cv_instance_init(CvInstance* in)
{
    Tr tr, *T = &tr; const CvModule* m = in->m; U n, k; CvSeg g; int r;
    cv_reader(T, m, in);
    if ((r = setjmp(T->fail))) return r;
    if (m->nglobals) {
        U s = 0;
        T->p = m->globals;
        for (n = cv_leb(T); n; --n) { uint8_t t = cv_u8(T); cv_u8(T); cv_expr(T, t, in->globals + s); s += width(t); }
    }
    for (k = m->nimptables; k < m->ntables; ++k) {
        CvTable* t = in->tables[k];
#if CV_REFS
        t->type = cv_table_type(m, k, &t->len, &t->max);
        t->owner = in->id;
#else
        uint32_t max;
        cv_table_type(m, k, &t->len, &max);
#endif
        for (uint32_t i = 0; i < t->len; ++i) t->at[i] = 0;
    }
#if CV_REFS
    if (m->nsegs) memset(in->dropped, 0, (m->nsegs + 7u) / 8);
#endif
    if (m->elems) {
        T->p = m->elems;
        n = cv_leb(T);
        for (k = 0; k < n; ++k) {
            cv_elem(T, &g);
            if (!g.mode && (r = init_table(T, &g, in->tables[g.where], g.at, 0, g.n))) return r;
            if (g.mode) for (; g.n; --g.n) cv_item(T, &g);
            if (g.mode != 1) gone(in, k, 1);
        }
    }
    if (m->datas) {
        T->p = m->datas;
        n = cv_leb(T);
        for (k = 0; k < n; ++k) {
            cv_data(T, &g);
            if (!g.mode) {
                uint32_t a[3];
                a[0] = g.at, a[1] = 0, a[2] = g.n;
                do r = bulk(in->mem, a, 8, T->base + T->p, g.n, NULL); while (r == CV_WAIT);
                if (r) return r;
                gone(in, m->nelems + k, 1);
            }
            cv_skip(T, g.n);
        }
    }
    return CV_OK;
}

/* ---- rare instructions: operands and result from A on, IMM their immediates ---- */
static uint32_t grow_memory(CvMemory* m, uint32_t pages)
{
    uint32_t old = m->len >> m->pagelog, max = m->max, top = ~(uint32_t)0 >> m->pagelog; /* bytes counted in 32 bits */
    if (max > top) max = top;
    if (!pages) return old;
    if (old > max || pages > max - old || !m->grow || m->grow(m, (old + pages) << m->pagelog)) return ~(uint32_t)0;
    m->len = (old + pages) << m->pagelog;
    return old;
}
int cv_cold(CvFiber* f, unsigned op, uint32_t* a, uint32_t imm)
{
    CvInstance* in = f->in;
#if CV_REFS
    Tr tr, *T = &tr; CvSeg g; CvTable* t; uint32_t i, n; U k = (U)(imm & 0xFFFF);
#endif
    switch (op) {
    case 0x3F: *a = in->mem->len >> in->mem->pagelog; return CV_OK;
    case 0x40: *a = grow_memory(in->mem, *a); return CV_OK;
#if !CV_REFS
    default: (void)imm; return bulk(in->mem, a, op, NULL, 0, &f->requested);
#else
    case 10: case 11: return bulk(in->mem, a, op, NULL, 0, &f->requested);
    case 0xD2: *a = cv_ref(in, k); return CV_OK;
    case 9: k = (U)(k + in->m->nelems); /* fall through */
    case 13: gone(in, k, 1); return CV_OK;
    case 8:
        if (gone(in, in->m->nelems + k, 0)) return a[2] | a[1] || a[0] > in->mem->len ? CV_TRAP_MEMORY : CV_OK;
        cv_reader(T, in->m, NULL); T->p = in->m->datas; cv_leb(T);
        for (;; --k) { cv_data(T, &g); if (!k) break; cv_skip(T, g.n); }
        return bulk(in->mem, a, 8, T->base + T->p, g.n, &f->requested);
    case 12:
        t = in->tables[imm >> 16];
        if (gone(in, k, 0)) return a[2] | a[1] || a[0] > t->len ? CV_TRAP_TABLE : CV_OK;
        cv_reader(T, in->m, NULL); T->p = in->m->elems; cv_leb(T);
        for (;; --k) { cv_elem(T, &g); if (!k) break; for (; g.n; --g.n) cv_item(T, &g); }
        T->in = in;
        return init_table(T, &g, t, a[0], a[1], a[2]);
    }
    t = in->tables[k];
    switch (op) {
    case 0x25: if (*a >= t->len) return CV_TRAP_TABLE; *a = get(t, *a); break;
    case 0x26: if (*a >= t->len) return CV_TRAP_TABLE; put(in, t, *a, a[1]); break;
    case 14: {
        CvTable* from = in->tables[imm >> 16];
        uint32_t d = a[0], s = a[1];
        n = a[2];
        if (beyond(s, n, from->len) || beyond(d, n, t->len)) return CV_TRAP_TABLE;
        for (i = 0; i < n; ++i) { uint32_t j = d > s ? n - 1 - i : i; put(in, t, d + j, get(from, s + j)); }
        break;
    }
    case 15:
        i = t->len; n = a[1];
        if (n && (n > t->max - i || !t->grow || t->grow(t, i + n))) { *a = ~(uint32_t)0; break; }
        for (t->len = i + n; n; --n) put(in, t, i + n - 1, *a);
        *a = i;
        break;
    case 16: *a = t->len; break;
    default: /* table.fill */
        if (beyond(a[0], a[2], t->len)) return CV_TRAP_TABLE;
        for (i = 0; i < a[2]; ++i) put(in, t, a[0] + i, a[1]);
#endif
    }
    return CV_OK;
}

/* ---- from one instance to another, in the same coroutine ---- */
#if CV_LINKS
/*
 * The function REF with its arguments at fp; the way back to RET, a return
 * address, lies under one that leads to the callee's CV_BACK. An ENTER has
 * made sure there is room (CV_SPARE).
 */
int cv_cross(CvFiber* f, uint32_t ref, uint32_t ret)
{
    CvInstance* to = peer(f->in, ref);
    uint32_t* rp = f->v + (f->rp = (uint16_t)(f->rp - 3));
    rp[2] = f->in->id;
    rp[1] = ret;
    rp[0] = ((uint32_t)to->m->nimports + to->m->nfuncs) << 12;
    f->fp = (uint16_t)(f->fp + (ret & 4095));
    f->pos = (U)(ref & 0xFFFFF);
    f->in = to;
    return CV_OK;
}
#endif
int cv_out(CvFiber* f, uint32_t import)
{
    CvInstance* in = f->in;
#if CV_LINKS
    if (import == CV_BACK) {
        uint32_t* rp = f->v + f->rp;
        f->rp = (uint16_t)(f->rp + 2);
        f->fp = (uint16_t)(f->fp - (rp[0] & 4095));
        f->pos = (U)(rp[0] >> 12);
        f->in = peer(in, rp[1] << 20);
        return CV_OK;
    }
    if (in->links && in->links[import]) {
        uint32_t l = in->links[import];
#if CV_PARTS
        if (l >> 30 == 1) {
            const CvPort* p = in->ports + (l >> 8 & 0xFFFF);
            if (p->native) {
                int r = p->native[l & 255](f, p->self, f->v + f->fp);
                if (r == CV_WAIT || r == CV_FUEL) --f->pos; /* asked again; it costs nothing here */
                return r;
            }
            l = p->refs[l & 255];
        }
#endif
        return cv_cross(f, l, (uint32_t)f->pos << 12);
    }
#endif
    return in->host ? in->host(in->ctx, import, f->v + f->fp) : CV_TRAP_HOST;
}
#if CV_PARTS
int cv_uses(const CvFiber* f, unsigned id)
{
    const CvInstance* in = f->in; const uint32_t *rp = f->v + f->rp, *end = f->v + f->cap;
    if (f->status >= CV_DONE) return 0;
    for (;;) {
        if (in->id == id) return 1;
        while (rp < end && *rp >> 12 != (uint32_t)in->m->nimports + in->m->nfuncs) ++rp;
        if (rp >= end) return 0;
        in = peer((CvInstance*)(uintptr_t)in, rp[2] << 20);
        rp += 3;
    }
}
#endif
/* A call by a table that is not to its owner's function of this type: to another's, or a trap. f->pos: at the second word. */
int cv_calli(CvFiber* f, uint32_t i, uint32_t type, uint32_t table)
{
    CvInstance* in = f->in; CvTable* t = in->tables[table >> 12];
    if (i >= t->len) return CV_TRAP_TABLE;
    if (!t->at[i]) return CV_TRAP_NULL;
#if CV_REFS
    {
        uint32_t ref = get(t, i), is; CvInstance* to = peer(in, ref); Tr a, b;
        is = type_of(to, ref);
        if (to == in ? is == type : cv_same_type(sig(in, (U)(type - 1), &a), sig(to, (U)(is - 1), &b))) return cv_cross(f, ref, (uint32_t)(f->pos + 1) << 12 | (table & 4095));
    }
#else
    (void)type;
#endif
    return CV_TRAP_TYPE;
}
