/* The loop the tests run in (test/loop.c), and an engine that has it: as the part's own attach gives it, with no record of a list. */
#ifndef TEST_LOOP_H
#define TEST_LOOP_H
#include "../include/wm.h"
extern const WmPart* const test_loop;
static inline void test_give_loop(WmEngine* engine) { (void)(*test_loop)->attach(engine, test_loop); }
static inline WmEngine* test_engine_new(void)
{
    WmEngine* engine = wm_engine_new();
    if (engine)
        test_give_loop(engine);
    return engine;
}
#endif
