#define _DEFAULT_SOURCE
#define PICO_UNIT_IMPLEMENTATION

#include "../vendor/pico_unit/pico_unit.h"

#include <stdio.h>
#include <stdlib.h>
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

int
main(void)
{
    const char *seconds = getenv("CHIBI_TEST_SECONDS");
    alarm(seconds ? (unsigned)strtoul(seconds, NULL, 10) : 30);
    bool ci = getenv("CI") != NULL;
    if (ci) {
        setvbuf(stdout, NULL, _IONBF, 0);
        pu_display_time(true);
    }
    pu_display_quiet(!ci);

    RUN_TEST_SUITE(lexer_tests);
    RUN_TEST_SUITE(parser_tests);
    RUN_TEST_SUITE(check_tests);
    RUN_TEST_SUITE(exact_tests);
    RUN_TEST_SUITE(jit_tests);
    RUN_TEST_SUITE(symfile_tests);
    RUN_TEST_SUITE(c_source_tests);
    RUN_TEST_SUITE(driver_tests);

    printf("test: %s (" ARCH SIMD PATH ")\n", pu_test_failed() ? "FAILED" : "passed");
    return pu_test_failed();
}
