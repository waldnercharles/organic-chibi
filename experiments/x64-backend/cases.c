#define _DEFAULT_SOURCE
#define PICO_UNIT_IMPLEMENTATION

#include "../../vendor/pico_unit/pico_unit.h"

#include <stdio.h>

TEST_SUITE(arm64_tests);

int
main(void)
{
    pu_display_quiet(true);
    RUN_TEST_SUITE(arm64_tests);
    printf(
        "x64 cases: %u of arm64's backend test cases passed, %u failed\n",
        pu_num_passed,
        pu_num_failed
    );
    return pu_test_failed();
}
