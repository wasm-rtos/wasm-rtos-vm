/*
 * Gives the default engine the loop the tests run in, before main: -DLOOP=wm_loop_tape (the default) or wm_loop_place. By the part's own
 * attach, without the record of a list, as some tests count what is allocated.
 */
#include "../source/wm_internal.h"
#include "loop.h"

#ifndef LOOP
#define LOOP wm_loop_tape
#endif

const WmPart* const test_loop = &LOOP;
__attribute__((constructor)) static void attach_loop(void) { (void)LOOP->attach(&wm_engine, &LOOP); }
