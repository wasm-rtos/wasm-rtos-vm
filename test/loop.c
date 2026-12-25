/*
 * Gives the default engine the loop the tests run in, before main: -DLOOP=wm_loop_tape (the default) or wm_loop_place, or with
 * -DLOOP=test_mixed one after the other, module by module, so that instances call across loops. By the part's own attach, without the
 * record of a list, as some tests count what is allocated.
 */
#include "../source/wm_internal.h"
#include "loop.h"

#ifndef LOOP
#define LOOP wm_loop_tape
#endif

/* A module takes the next loop as its code section comes. */
static int mixed_prepare(WmModule* m, WmStore* store, WmReader* r, const WmDeclared* said)
{
    static unsigned turn;
    static WmEngine tape, place;
    (void)wm_loop_tape->attach(&tape, &wm_loop_tape);
    (void)wm_loop_place->attach(&place, &wm_loop_place);
    m->loop = turn++ & 1u ? tape.loop : place.loop;
    return m->loop->prepare(m, store, r, said);
}
static const WmLoop mixed = {.prepare = mixed_prepare};
static int mixed_attach(WmEngine* engine, const WmPart* part)
{
    (void)part;
    engine->loop = &mixed;
    engine->beside = 1;
    return 0;
}
static const WmPartKind mixed_kind = {.name = "both loops", .attach = mixed_attach};
const WmPart test_mixed = &mixed_kind;

const WmPart* const test_loop = &LOOP;
__attribute__((constructor)) static void attach_loop(void) { (void)LOOP->attach(&wm_engine, &LOOP); }
void test_set_loop(const WmPart* loop) { (void)(*loop)->attach(&wm_engine, loop); }
