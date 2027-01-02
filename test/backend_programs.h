#ifndef CHIBI_BACKEND_PROGRAMS_H
#define CHIBI_BACKEND_PROGRAMS_H

#include "c/common.h"

extern const char ARITHMETIC[];
extern const char CONTROL[];
extern const char POINTERS[];
extern const char ARRAYS[];
extern const char STRUCTS[];
extern const char SLICES[];
extern const char STORED_SLICES[];
extern const char PASSED_STRUCTS[];
extern const char LEFT_TO_RIGHT[];
extern const char LARGE_STRUCTS[];
extern const char BY_ADDRESS[];
extern const char CONSTANT_CONDITIONS[];
extern const char CONSTANT_TABLES[];
extern const char SWITCHES[];
extern const char GLOBALS[];
extern const char EMPTY_GLOBALS[];
extern const char HIDDEN_CONTEXT[];
extern const char MANY_GRID[];
extern const char BIT_COUNTS[];
extern const char BIT_GRID[];
extern const char OVERFLOW_TESTS[];
extern const char OVERFLOW_GRID[];
extern const char MUL_HIGH[];
extern const char BITCASTS[];
extern const char OPTIONALS[];
extern const char STRINGS[];
extern const char VALUE_IFS[];
extern const char STRING_TABLES[];
extern const char STRUCT_IFS[];
extern const char OPTIONAL_FNS[];
extern const char REST_ARGS[];
extern const char INLINE_MARKS[];
extern const char ASSERTS[];
extern const char TARGETS[];
extern const char RELEASE_FAST_GRID[];
extern const char INT128_GRID[];
extern const char ARRAY_ARGS[];
extern const char STRING_VIEWS[];
extern const char TUPLES[];
extern const char NAMED_RESULTS[];
extern const char DEFERS[];
extern const char VALUE_OPTIONALS[];
extern const char STORED_OPTIONALS[];
extern const char OPTIONAL_BRANCHES[];
extern const char ERROR_UNIONS[];
extern const char LARGE_FAILURES[];
extern const char WIDE_OPTIONALS[];
extern const char ADDRESSED_OPTIONALS[];
extern const char STORED_FAILURES[];
extern const char TAGGED_UNIONS[];
extern const char NAMED_ARGUMENTS[];
extern const char UNNAMED_STRUCTS[];
extern const char RUN_TIME_TYPES[];
extern const char ANY_VALUES[];
extern const char PASSED_LISTS[];
extern const char ERROR_NAMES[];
extern const char ENUM_TABLES[];
extern const char EXTREMES[];
extern const char POINTER_DIFFERENCES[];
extern const char BOOL_NUMBERS[];
extern const char MEMBERSHIP[];
extern const char UNTYPED_ARMS[];
extern const char ARRAY_DEFAULTS[];
extern const char STRUCT_OPTIONALS[];
extern const char ODD_WIDTHS[];
extern const char PACKED_STRUCTS[];
extern const char OPEN_INDEX[];
extern const char STRING_DEFAULTS[];
extern const char COMPILE_TIME_CALLS[];
extern const char BLOCK_VALUES[];
extern const char METHOD_CALLS[];
extern const char UNNAMED_MEMBERS[];
extern const char CHECKED_OPTIONALS[];
extern const char EARLY_EXITS[];
extern const char CHECKED_PLACES[];
extern const char CALLED_PLACES[];
extern const char LANE_OPERATORS[];
extern const char MATH_FUNCTIONS[];
extern const char PACKED_LANES[];
extern const char LOOP_READS[];
extern const char NUMBER_FIELDS[];
extern const char FUNCTION_VALUES[];
extern const char FUNCTION_LITERALS[];
extern const char CAPTURED_LOCALS[];
extern const char ELEMENT_LOOPS[];
extern const char MOVED_ARGUMENTS[];
extern const char SORTED_ITEMS[];
extern const char WIDE_ERRORS[];

enum
{
    WIDE_ERROR_NAMES = 33000,
};

char *wide_errors_program(void);

extern const char *const BACKEND_PROGRAMS[];
extern const char FOLDED_ADDRESSES[];
extern const char OVERLAPPING_COPIES[];
extern const char SPLIT_LOCALS[];
extern const char LOOP_VECTORS[];
extern const char CONTEXT_CHANGES[];
extern const char KEPT_CONTEXT[];
extern const char CONSTANT_ADDRESSES[];
extern const char OWN_ALLOCATORS[];
extern const char ARENAS[];
extern const char VARIABLE_ADDRESSES[];
extern const char STRING_ORDERS[];
extern const char LOCAL_CONSTANTS[];
extern const char EQUAL_ARRAYS[];
extern const char WHOLE_BITCASTS[];
extern const char UNDEFINED_MARKS[];
extern const char REPEATED_ARMS[];
extern const char JUMPING_CALLS[];
extern const char JUMPING_ARGUMENTS[];
extern const char BRIEF_LOCALS[];
extern const char GENERATED_BODIES[];
extern const char FOLLOWED_CHECKS[];
extern const char COMMA_PROGRAM[];
extern const char CONVERTED_PROGRAM[];
extern const char VOID_VALUES[];
extern const char EMPTY_ARMS[];
extern const char LOGGED_ERRORS[];
extern const char NEVER_RETURNS[];
extern const char TEXT_ARMS[];
extern const char NAMED_CHECKS[];
extern const char DEFERRED_READS[];
extern const char CHECKED_ARGUMENTS[];
extern const u32 NBACKEND_PROGRAMS;

#endif
