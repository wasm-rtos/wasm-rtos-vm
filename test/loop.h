/* The loop the tests run in (test/loop.c), and an engine that has it: as the part's own attach gives it, with no record of a list. */
#ifndef TEST_LOOP_H
#define TEST_LOOP_H
#include "../include/wm.h"
extern const WmPart* const test_loop;
/* Modules of one engine run in both loops, one after the other. */
extern const WmPart test_mixed;
static inline int test_is_mixed(void) { return test_loop == &test_mixed; }
static inline void test_give_loop(WmEngine* engine) { (void)(*test_loop)->attach(engine, test_loop); }
/* What the default engine loads modules for from now on. */
void test_set_loop(const WmPart* loop);
static inline WmEngine* test_engine_new(void)
{
    WmEngine* engine = wm_engine_new();
    if (engine)
        test_give_loop(engine);
    return engine;
}
#endif
