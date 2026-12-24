/*
 * The spec suite's line protocol (tools/spec.py of the engine) over the commit
 * machine, and any mix of: CV_Q (fuel in slices of up to Q, at random; 1: one
 * at a time), CV_STORE=n (the tape in a store, n lines in RAM, half of the
 * reads answered with CV_WAIT first), CV_PAGES=n (memory in n blocks of 64
 * bytes, the same way). Modules are linked with each other and the suite's own by cv_link.
 */
#include "cv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCK = 64, FRAMES = 64 };
typedef struct { CvMemory m; uint8_t* back; uint8_t frame[FRAMES][BLOCK]; uint32_t tag[FRAMES], used[FRAMES], clock, asked; uint8_t dirty[FRAMES]; } Mem;
typedef struct { CvModule m; CvTape t; CvInstance in; uint8_t* bytes; uint8_t* store; char name[128]; int bad; uint32_t line_asked; } Inst;
static Inst* named[4096]; static int nnamed; static struct { char name[128]; Inst* i; } regs[256]; static int nregs; static Inst* current;
static CvInstance* peers[2048]; static uint16_t npeers;
static unsigned q, nlines, npages, seed = 1;
static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 16; }
static uint8_t work[1 << 18];
static uint64_t waits;

static int io(void* ctx, CvPlace line, CvLine* l, int write)
{
    Inst* i = ctx; uint8_t* at = i->store + (size_t)line * 72;
    if (write) { memcpy(at, l->w, 64); memcpy(at + 64, l->c, 8); return CV_OK; }
    if (i->line_asked != line + 1 && rnd() & 1) { i->line_asked = line + 1; ++waits; return CV_WAIT; }
    i->line_asked = 0;
    memcpy(l->w, at, 64); memcpy(l->c, at + 64, 8);
    return CV_OK;
}
static int page(void* ctx, uint32_t ea, int write, uint8_t** at, uint32_t* lo, uint32_t* len)
{
    Mem* i = ctx; uint32_t tag = ea / BLOCK + 1; unsigned k, v = 0;
    for (k = 0; k < npages && i->tag[k] != tag; ++k) if (i->used[k] < i->used[v]) v = k;
    if (k == npages) {
        if (i->asked != tag && rnd() & 1) { i->asked = tag; ++waits; return CV_WAIT; }
        i->asked = 0;
        k = v;
        if (i->tag[k] && i->dirty[k]) memcpy(i->back + (size_t)(i->tag[k] - 1) * BLOCK, i->frame[k], BLOCK);
        memcpy(i->frame[k], i->back + (size_t)(tag - 1) * BLOCK, BLOCK);
        i->tag[k] = tag;
    }
    i->dirty[k] = 1; (void)write; /* the loop stores to the block at hand without asking again */
    i->used[k] = ++i->clock;
    *at = i->frame[k]; *lo = (tag - 1) * BLOCK; *len = BLOCK;
    return CV_OK;
}
static int grow(CvMemory* m, uint32_t len)
{
    Mem* i = m->ctx;
    i->back = realloc(i->back, (size_t)len + 1);
    memset(i->back + m->len, 0, len - m->len);
    if (!npages) m->at = i->back;
    return 0;
}
static CvMemory* memory(uint32_t pages, uint32_t max, uint8_t log)
{
    Mem* i = calloc(1, sizeof *i);
    i->m = (CvMemory){.max = max, .grow = grow, .ctx = i, .pagelog = log};
    grow(&i->m, pages << log);
    i->m.len = pages << log;
    if (npages) i->m.page = page;
    return &i->m;
}
static int more(CvTable* t, uint32_t len) { if (len > 10000000) return 1; t->at = realloc(t->at, len * 4ul + 4); return 0; }
static CvTable* table(uint32_t len, uint32_t max) { CvTable* t = calloc(1, sizeof *t); *t = (CvTable){.at = calloc(len + 1ul, 4), .len = len, .max = max, .grow = more, .type = 0x70, .owner = 2047}; return t; }
static int host(void* ctx, uint32_t import, uint32_t* slots) { (void)ctx, (void)import, (void)slots; return rnd() & 1 ? CV_YIELD : CV_OK; }

/* A small reader of the module, for what the prototype does not give: types. */
static uint32_t leb(const uint8_t** p) { uint32_t v = 0; int s = 0; uint8_t b; do b = *(*p)++, v |= (uint32_t)(b & 127) << s, s += 7; while (b & 128); return v; }
static const uint8_t* functype(Inst* i, uint32_t f)
{
    const uint8_t* p; uint32_t t = 0;
    if (f < i->m.nimports) {
        p = i->bytes + i->m.imports;
        for (leb(&p);;) {
            uint32_t l = leb(&p); p += l; l = leb(&p); p += l;
            uint8_t k = *p++;
            if (k == 0) { t = leb(&p); if (!f--) break; } else if (k == 3) p += 2; else { if (k == 1) ++p; l = *p++; leb(&p); if (l) leb(&p); }
        }
    } else { p = i->bytes + i->m.funcs; leb(&p); for (f -= i->m.nimports; ; --f) { t = leb(&p); if (!f) break; } }
    p = i->bytes + i->m.types; leb(&p);
    while (t--) { ++p; uint32_t k = leb(&p); p += k; k = leb(&p); p += k; }
    return p + 1;
}
static const char* text(int r)
{
    if (r == CV_TRAP_STACK) return "exhaustion:";
    if (r >= CV_TRAP_UNREACHABLE && r < CV_BAD_MODULE) return "trap:";
    if (r == CV_BAD_MODULE) return "invalid:";
    if (r == CV_UNLINKABLE) return "unlinkable:";
    return "unsupported:";
}
static int run(Inst* i, uint32_t f, uint32_t* v, uint32_t nargs, const uint32_t* args)
{
    CvFiber b = {.v = v, .cap = 4000}; int r;
    cv_start(&b, &i->in, cv_entry(&i->m, f), args, nargs);
    do r = cv_run(&b, q ? 1 + (q > 1 ? rnd() % q : 0) : 1u << 30), b.bank = q ? b.bank : 0; while (r < CV_DONE);
    return r;
}
/* An import: of a registered module, or what the suite's own gives. */
static CvMemory* spec_memory; static CvTable* spec_table;
static int find_import(void* ctx, const uint8_t* mod, CvPlace ml, const uint8_t* name, CvPlace nl, CvExtern* e)
{
    static const struct { const char *name, *sig; } prints[] = {{"print", "\0\0"}, {"print_i32", "\1\x7F\0"}, {"print_i64", "\1\x7E\0"}, {"print_f32", "\1\x7D\0"}, {"print_f64", "\1\x7C\0"}, {"print_i32_f32", "\2\x7F\x7D\0"}, {"print_f64_f64", "\2\x7C\x7C\0"}};
    static const struct { const char* name; uint8_t type; } globals[] = {{"global_i32", 0x7F}, {"global_i64", 0x7E}, {"global_f32", 0x7D}, {"global_f64", 0x7C}};
    static uint32_t values[4][2] = {{666}, {666}};
    char m[256], n[256]; float a = 666.6f; double d = 666.6; (void)ctx;
    if (ml > 255 || nl > 255) return 1;
    memcpy(m, mod, ml), m[ml] = 0, memcpy(n, name, nl), n[nl] = 0;
    for (int r = nregs; r--;) if (!strcmp(regs[r].name, m)) return !regs[r].i || regs[r].i->bad || cv_extern(&regs[r].i->in, n, nl, e);
    if (strcmp(m, "spectest")) return 1;
    memcpy(values[2], &a, 4), memcpy(values[3], &d, 8);
    for (unsigned k = 0; k < 7; ++k) if (!strcmp(n, prints[k].name)) { e->kind = 0; e->sig = (const uint8_t*)prints[k].sig; return 0; }
    for (unsigned k = 0; k < 4; ++k) if (!strcmp(n, globals[k].name)) { e->kind = 3; e->type = globals[k].type; e->global = values[k]; return 0; }
    if (!strcmp(n, "table")) { e->kind = 1; e->table = spec_table ? spec_table : (spec_table = table(10, 20)); return 0; }
    if (!strcmp(n, "memory")) { e->kind = 2; e->mem = spec_memory ? spec_memory : (spec_memory = memory(1, 2, 16)); return 0; }
    return 1;
}
static int load(Inst* i, const char* path)
{
    FILE* f = fopen(path, "rb"); long n; int r;
    enum { CAP = 1 << 17 };
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    i->bytes = malloc((size_t)n + 1); n = (long)fread(i->bytes, 1, (size_t)n, f); fclose(f);
    i->t.cap = CAP;
    if (nlines) {
        i->store = calloc(CAP / 16 + 1, 72); i->t.lines = calloc(nlines, sizeof(CvLine)); i->t.nlines = (uint16_t)nlines; i->t.io = io; i->t.ctx = i;
        for (unsigned k = 0; k < nlines; ++k) i->t.lines[k].tag = 0xFFFF;
    } else { i->t.words = malloc(CAP * 4); i->t.costs = calloc(CAP / 2, 1); }
    r = cv_install(&i->m, i->bytes, (CvPlace)n, &i->t, work, sizeof work);
    if (!r && !nlines) { i->t.words = realloc(i->t.words, i->t.n * 4u + 4); }
    return r;
}
static Inst* find(const char* name)
{
    if (!strcmp(name, "-")) return current;
    for (int k = nnamed; k--;) if (!strcmp(named[k]->name, name)) return named[k];
    return NULL;
}
static uint32_t unhex(const char* h, char* out) { uint32_t n = 0; unsigned v; if (*h == '-') return 0; for (; h[0] && h[1]; h += 2) sscanf(h, "%2x", &v), out[n++] = (char)v; return n; }
static uint32_t show(uint8_t t, const uint32_t* s)
{
    if (t == 0x70 || t == 0x6F) { /* one of the host: its number and one, as 0 is null */
        printf(" %s:", t == 0x70 ? "funcref" : "externref");
        if (!*s) printf("null"); else printf("%u", t == 0x70 ? 0 : *s - 1);
        return 1;
    }
    const char* n = t == 0x7F ? "i32" : t == 0x7E ? "i64" : t == 0x7D ? "f32" : "f64"; int two = t == 0x7E || t == 0x7C;
    printf(" %s:%llu", n, two ? (unsigned long long)s[1] << 32 | s[0] : (unsigned long long)s[0]);
    return two ? 2 : 1;
}
static void command(char* line)
{
    char* w[300]; int n = 0;
    for (char* s = strtok(line, " \n"); s && n < 300; s = strtok(NULL, " \n")) w[n++] = s;
    if (!n) return;
    if (!strcmp(w[0], "reset")) { nnamed = nregs = npeers = 0; current = NULL; spec_memory = NULL; spec_table = NULL; printf("ok\n"); }
    else if (!strcmp(w[0], "register")) { regs[nregs].name[unhex(w[1], regs[nregs].name)] = 0; regs[nregs++].i = find(w[2]); printf("ok\n"); }
    else if (!strcmp(w[0], "module") || !strcmp(w[0], "check")) {
        Inst* i = calloc(1, sizeof *i); int r = load(i, w[1]);
        if (w[0][0] == 'c') { printf(r ? "error %s\n" : "ok\n", text(r)); return; }
        if (!r) {
            CvModule* m = &i->m;
            i->in = (CvInstance){.m = m, .globals = calloc(m->gslots + 1u, 4), .tables = calloc(m->ntables + 1u, sizeof(void*)), .host = host, .ctx = i,
                                 .far = calloc(m->nimpglobals + 1u, sizeof(void*)), .links = calloc(m->nimports + 1u, 4), .dropped = malloc((m->nsegs + 7u) / 8 + 1), .peers = peers, .id = npeers};
            peers[npeers++] = &i->in;
            for (uint32_t k = m->nimptables; k < m->ntables; ++k) { uint32_t min, max; cv_table_type(m, k, &min, &max); i->in.tables[k] = table(min, max); }
            if (m->hasmem && !m->impmem) i->in.mem = memory(m->mempages, m->memmax, m->pagelog);
            r = cv_link(&i->in, find_import, NULL);
            if (!r) r = cv_instance_init(&i->in);
            if (!r && i->m.start != (CvPlace)~0u) { static uint32_t v[4000]; r = run(i, i->m.start, v, 0, NULL); if (r == CV_DONE) r = 0; }
        }
        i->bad = r;
        if (!strcmp(w[3], "1")) { current = i; snprintf(i->name, sizeof i->name, "%s", w[2]); named[nnamed++] = i; }
        printf(r ? "error %s\n" : "ok\n", text(r));
    } else {
        Inst* i = find(w[1]); char name[1024]; uint32_t l = unhex(w[2], name), na = 0, args[300]; static uint32_t v[4000]; int f, r;
        if (!i || i->bad) { printf("error unsupported:\n"); return; }
        if (w[0][0] == 'g') {
            CvExtern e;
            if (cv_extern(&i->in, name, l, &e) != 0 || e.kind != 3) { printf("error unknown\n"); return; }
            printf("ok"); show(e.type, e.global); printf("\n");
            return;
        }
        f = cv_export(&i->m, name, l);
        if (f < 0) { printf("error unknown\n"); return; }
        for (int k = 3; k < n; ++k) {
            if (strstr(w[k], "ref:")) { const char* v = strchr(w[k], ':') + 1; args[na++] = *v == 'n' ? 0 : (uint32_t)strtoul(v, NULL, 10) + 1; continue; }
            unsigned long long x = strtoull(w[k] + 4, NULL, 10);
            args[na++] = (uint32_t)x; if (!strncmp(w[k], "i64", 3) || !strncmp(w[k], "f64", 3)) args[na++] = (uint32_t)(x >> 32);
        }
        r = run(i, (uint32_t)f, v, na, args);
        if (r != CV_DONE) { printf("error %s\n", text(r)); return; }
        const uint8_t* p = functype(i, (uint32_t)f); uint32_t k = leb(&p); p += k;
        printf("ok"); for (k = leb(&p), l = 0; k; --k) l += show(*p++, v + l); printf("\n");
    }
}
int main(void)
{
    static char line[1 << 16];
    q = getenv("CV_Q") ? (unsigned)atoi(getenv("CV_Q")) : 0; nlines = getenv("CV_STORE") ? (unsigned)atoi(getenv("CV_STORE")) : 0; npages = getenv("CV_PAGES") ? (unsigned)atoi(getenv("CV_PAGES")) : 0;
    while (fgets(line, sizeof line, stdin)) command(line), fflush(stdout);
    fprintf(stderr, "waits %llu\n", (unsigned long long)waits);
    return 0;
}
