#define _DEFAULT_SOURCE
#define PICO_UNIT_IMPLEMENTATION

#include "../vendor/pico_unit/pico_unit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __aarch64__
#define ARCH "arm64"
#else
#define ARCH "x86_64"
#endif

#ifdef CHIBI_SIMD_GENERIC
#define SIMD ", generic SIMD"
#else
#define SIMD ""
#endif

#ifdef CHIBI_LEXER_BULK
#define PATH ", bulk lexer"
#else
#define PATH ""
#endif

TEST_SUITE(lexer_tests);
TEST_SUITE(parser_tests);
TEST_SUITE(check_tests);
TEST_SUITE(exact_tests);
TEST_SUITE(jit_tests);
TEST_SUITE(symfile_tests);
TEST_SUITE(c_source_tests);
TEST_SUITE(driver_tests);
TEST_SUITE(packages_tests);

#define RUN(suite)                                                             \
    if (argc < 2 || strcmp(argv[1], #suite) == 0) {                            \
        RUN_TEST_SUITE(suite);                                                 \
    }

static unsigned alarm_seconds = 30;

static void
restart_alarm(void)
{
    alarm(alarm_seconds);
}

int
main(int argc, char **argv)
{
    const char *seconds = getenv("CHIBI_TEST_SECONDS");
    if (seconds) {
        alarm_seconds = (unsigned)strtoul(seconds, NULL, 10);
    }
    alarm(alarm_seconds);
    pu_setup(restart_alarm, NULL);
    bool ci = getenv("CI") != NULL;
    if (ci) {
        setvbuf(stdout, NULL, _IONBF, 0);
        pu_display_time(true);
    }
    pu_display_quiet(!ci);

    RUN(lexer_tests)
    RUN(parser_tests)
    RUN(check_tests)
    RUN(exact_tests)
    RUN(jit_tests)
    RUN(symfile_tests)
    RUN(c_source_tests)
    RUN(driver_tests)
    RUN(packages_tests)

    printf("test: %s (" ARCH SIMD PATH ")\n", pu_test_failed() ? "FAILED" : "passed");
    return pu_test_failed();
}
