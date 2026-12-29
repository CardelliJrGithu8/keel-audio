// The test runner's own verdict (keel/testing/src/test.cpp): what a run exits with.

#include <keel/testing/test.hpp>

KEEL_TEST(testing_a_run_in_which_nothing_ran_is_not_a_pass) {
    // A filter no name contains - a typing error in a command, a test renamed under a script that still
    // asks for the old name - used to end "0 passed, 0 failed, 0 skipped" and exit 0, which a gate, or a
    // planted fault waiting to see a test fail, reads as green (found 2026-11-11, by a fault run whose
    // filter had a typing error in it). Running the runner from inside a test is safe here for the same
    // reason it is a failure: nothing matches, so nothing runs.
    char program[] = "tests";
    char flag[] = "--filter";
    char nothing[] = "no test anywhere has this in its name 7f3a91";
    char quiet[] = "--quiet";
    char* arguments[] = {program, flag, nothing, quiet};
    KEEL_CHECK_EQ(keel::testing::runAll(4, arguments), 2);
}
