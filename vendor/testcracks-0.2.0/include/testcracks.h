/*
 * TestCracks
 * Minimal C testing framework using Railway-Oriented Programming.
 *
 * Repository: https://github.com/qa3-tech/testcracks
 * License: MIT
 *
 * USAGE:
 *   #include "testcracks.h"
 *   Compile and link testcracks.c with your tests.
 *   POSIX: link with -pthread (or define TC_NO_THREADS).
 *
 * OPTIONAL DEFINES (when compiling testcracks.c):
 *   TC_NO_THREADS        - Build without --parallel support (embedded targets)
 *   TC_NO_MONOTONIC      - Time tests with clock() instead of a monotonic clock
 *   TC_NO_COLORS         - Never print ANSI colors
 *
 * COMPATIBILITY:
 *   C: C99 or later (C23 recommended)
 *   C++: any version (extern "C" guards)
 *   Platforms: Linux, macOS, BSD, Windows (MSVC, MinGW), embedded
 * (TC_NO_THREADS)
 */

#ifndef TESTCRACKS_H
#define TESTCRACKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================
   CONFIGURATION
   ============================================================ */

/* Errors kept per result; further errors are counted, never silently lost. */
#ifndef TC_MAX_ERRORS
#define TC_MAX_ERRORS 8
#endif

/* Longer text is cut and ends with "..." so truncation is visible. */
#ifndef TC_MAX_MESSAGE_LENGTH
#define TC_MAX_MESSAGE_LENGTH 256
#endif

#ifndef TC_MAX_VALUE_LENGTH
#define TC_MAX_VALUE_LENGTH 128
#endif

/* Suites that run at the same time under --parallel. */
#ifndef TC_MAX_PARALLEL
#define TC_MAX_PARALLEL 16
#endif

/* Stack size for each --parallel worker thread. */
#ifndef TC_THREAD_STACK_SIZE
#define TC_THREAD_STACK_SIZE (8u * 1024u * 1024u)
#endif

/* ============================================================
   ARRAY COUNT
   Uses C2y _Countof in C2y mode. __has_feature, unlike __has_extension,
   stays false in older modes, where _Countof warns under -pedantic.
   ============================================================ */

#if defined(__has_feature)
#if __has_feature(c_countof)
#define TC_COUNT(array) _Countof(array)
#endif
#endif

#ifndef TC_COUNT
#define TC_COUNT(array) (sizeof(array) / sizeof((array)[0]))
#endif

/* ============================================================
   RESULTS
   ============================================================ */

/* TC_ERROR marks tests that could not run because suite setup failed. */
typedef enum { TC_PASS, TC_FAIL, TC_SKIP, TC_ERROR } ResultTag;

typedef struct {
  char message[TC_MAX_MESSAGE_LENGTH];
  char expected[TC_MAX_VALUE_LENGTH];
  char actual[TC_MAX_VALUE_LENGTH];
} TestError;

typedef struct {
  ResultTag tag;
  int error_count;
  int dropped_error_count; /* errors beyond TC_MAX_ERRORS */
  TestError errors[TC_MAX_ERRORS];
} TestResult;

/* ============================================================
   TESTS AND SUITES
   ============================================================ */

/* environment: value from the suite's setup (NULL without setup).
   case_data: the test's case_data field (NULL unless data-driven). */
typedef struct {
  void *environment;
  const void *case_data;
} TestContext;

/* A test that needs nothing (TC_TEST). */
typedef TestResult (*CheckFn)(void);

/* A test that reads its context (TC_TEST_WITH, TC_TEST_CASE). */
typedef TestResult (*TestFn)(TestContext context);

/* status 0: setup succeeded and tests receive environment.
   Non-zero: every selected test in the suite is marked errored. */
typedef struct {
  int status;
  void *environment;
} SetupResult;

typedef SetupResult (*SetupFn)(void);

typedef void (*TeardownFn)(void *environment);

/* Exactly one of check and with_context is set; the macros below ensure
   it, and the runner fails a test that sets both or neither. Plain fields,
   not a union, keep the macros valid in every C++ version. */
typedef struct {
  const char *name;
  CheckFn check;       /* TC_TEST */
  TestFn with_context; /* TC_TEST_WITH, TC_TEST_CASE */
  const void *case_data;
  const char
      *skip_reason; /* non-NULL: the test is skipped, run is not called */
  const char *file; /* source location for --list; may be NULL */
  int line;
} Test;

typedef struct {
  const Test *items;
  size_t count;
} TestList;

typedef struct {
  const char *name;
  TestList tests;
  SetupFn setup;       /* may be NULL */
  TeardownFn teardown; /* may be NULL */
  const char *file;
  int line;
} Suite;

typedef struct {
  const Suite *items;
  size_t count;
} SuiteList;

/* Initializer for a TestList or SuiteList from a fixed-size array. */
#define TC_LIST(array) {(array), TC_COUNT(array)}

/* Initializers that record the source location for --list. */
#define TC_TEST(name_text, check_function)                                     \
  {(name_text), (check_function), NULL, NULL, NULL, __FILE__, __LINE__}

#define TC_TEST_WITH(name_text, function)                                      \
  {(name_text), NULL, (function), NULL, NULL, __FILE__, __LINE__}

#define TC_TEST_CASE(name_text, function, data)                                \
  {(name_text), NULL, (function), (data), NULL, __FILE__, __LINE__}

#define TC_SKIP_TEST(name_text, reason)                                        \
  {(name_text), NULL, NULL, NULL, (reason), __FILE__, __LINE__}

#define TC_SUITE(name_text, test_array)                                        \
  {(name_text), TC_LIST(test_array), NULL, NULL, __FILE__, __LINE__}

#define TC_SUITE_WITH(name_text, setup_function, teardown_function,            \
                      test_array)                                              \
  {(name_text),      TC_LIST(test_array),                                      \
   (setup_function), (teardown_function),                                      \
   __FILE__,         __LINE__}

/* ============================================================
   RESULT CONSTRUCTORS AND PREDICATES
   ============================================================ */

TestResult tc_pass(void);
TestResult tc_fail(const char *message);
TestResult tc_fail_with(const char *message, const char *expected,
                        const char *actual);
TestResult tc_skip(const char *reason);

bool tc_is_pass(TestResult result);
bool tc_is_fail(TestResult result);
bool tc_is_skip(TestResult result);

/* ============================================================
   COMPOSITION
   Accumulate: result = tc_combine(result, next_check);
   Short-circuit: if (!tc_is_pass(result)) return result;
   ============================================================ */

/* Error outranks Fail, Fail outranks Skip, Skip outranks Pass.
   Errors from both sides are kept. */
TestResult tc_combine(TestResult first, TestResult second);

TestResult tc_skip_if(bool condition, const char *reason);
TestResult tc_skip_unless(bool condition, const char *reason);

/* ============================================================
   ASSERTIONS - BOOLEAN, EQUALITY, NIL
   ============================================================ */

TestResult tc_assert_true(bool condition, const char *message);
TestResult tc_assert_false(bool condition, const char *message);

TestResult tc_assert_equal_int(int expected, int actual, const char *message);
TestResult tc_assert_not_equal_int(int unexpected, int actual,
                                   const char *message);
TestResult tc_assert_equal_long(long expected, long actual,
                                const char *message);
TestResult tc_assert_not_equal_long(long unexpected, long actual,
                                    const char *message);
TestResult tc_assert_equal_size(size_t expected, size_t actual,
                                const char *message);
TestResult tc_assert_not_equal_size(size_t unexpected, size_t actual,
                                    const char *message);
TestResult tc_assert_equal_double(double expected, double actual,
                                  const char *message);
TestResult tc_assert_not_equal_double(double unexpected, double actual,
                                      const char *message);
TestResult tc_assert_equal_str(const char *expected, const char *actual,
                               const char *message);
TestResult tc_assert_not_equal_str(const char *unexpected, const char *actual,
                                   const char *message);
TestResult tc_assert_equal_ptr(const void *expected, const void *actual,
                               const char *message);
TestResult tc_assert_not_equal_ptr(const void *unexpected, const void *actual,
                                   const char *message);

TestResult tc_assert_nil(const void *pointer, const char *message);
TestResult tc_assert_not_nil(const void *pointer, const char *message);

/* ============================================================
   ASSERTIONS - NUMERIC COMPARISONS
   ============================================================ */

TestResult tc_assert_greater_int(int actual, int than, const char *message);
TestResult tc_assert_greater_or_equal_int(int actual, int than,
                                          const char *message);
TestResult tc_assert_less_int(int actual, int than, const char *message);
TestResult tc_assert_less_or_equal_int(int actual, int than,
                                       const char *message);
TestResult tc_assert_greater_double(double actual, double than,
                                    const char *message);
TestResult tc_assert_greater_or_equal_double(double actual, double than,
                                             const char *message);
TestResult tc_assert_less_double(double actual, double than,
                                 const char *message);
TestResult tc_assert_less_or_equal_double(double actual, double than,
                                          const char *message);
TestResult tc_assert_in_delta(double expected, double actual, double delta,
                              const char *message);

/* ============================================================
   ASSERTIONS - COLLECTIONS (any element type)
   ============================================================ */

/* Returns 0 when equal, like the comparison function for qsort. */
typedef int (*TcCompare)(const void *left, const void *right);

typedef struct {
  const void *items;
  size_t count;
  size_t element_size;
} TcArray;

/* View of a fixed-size array; use tc_array for pointers. */
#define TC_ARRAY(array) tc_array((array), TC_COUNT(array), sizeof((array)[0]))

TcArray tc_array(const void *items, size_t count, size_t element_size);

int tc_compare_int(const void *left, const void *right);
int tc_compare_long(const void *left, const void *right);
int tc_compare_size(const void *left, const void *right);
int tc_compare_double(const void *left, const void *right);
int tc_compare_string(const void *left, const void *right); /* const char * */

TestResult tc_assert_empty(TcArray items, const char *message);
TestResult tc_assert_not_empty(TcArray items, const char *message);
TestResult tc_assert_count(size_t expected, TcArray items, const char *message);
TestResult tc_assert_contains(const void *element, TcArray items,
                              TcCompare compare, const char *message);
TestResult tc_assert_not_contains(const void *element, TcArray items,
                                  TcCompare compare, const char *message);
TestResult tc_assert_subset(TcArray subset, TcArray items, TcCompare compare,
                            const char *message);
TestResult tc_assert_not_subset(TcArray subset, TcArray items,
                                TcCompare compare, const char *message);
/* Same elements, same number of times each, any order. */
TestResult tc_assert_elements_match(TcArray first, TcArray second,
                                    TcCompare compare, const char *message);

/* ============================================================
   CLOCK
   ============================================================ */

/* Milliseconds on a monotonic clock. Pass your own for deterministic timing. */
typedef double (*TcClock)(void);

double tc_system_clock(void);

/* ============================================================
   FILTERS AND COMMANDS (pure)
   ============================================================ */

typedef enum {
  TC_FILTER_ALL,
  TC_FILTER_SUITE, /* exact suite name */
  TC_FILTER_TEST,  /* exact suite and test names */
  TC_FILTER_MATCH  /* test name contains the pattern */
} TcFilterKind;

typedef struct {
  TcFilterKind kind;
  const char *suite_name;
  const char *test_name;
  const char *pattern;
} TcFilter;

typedef struct {
  bool enabled;
  double milliseconds;
} TcSlowThreshold;

typedef enum {
  TC_COMMAND_RUN,
  TC_COMMAND_HELP,
  TC_COMMAND_LIST,
  TC_COMMAND_INVALID
} TcCommandKind;

typedef struct {
  TcCommandKind kind;
  TcFilter filter;
  bool parallel;
  const char *junit_file; /* NULL: print to the console */
  TcSlowThreshold slow;
  char error[TC_MAX_MESSAGE_LENGTH]; /* set when kind is TC_COMMAND_INVALID */
} TcCommand;

/* Parses the arguments after the program name: tc_parse_args(argc - 1, argv +
 * 1). */
TcCommand tc_parse_args(int argument_count, char **arguments);

bool tc_is_selected(TcFilter filter, const char *suite_name,
                    const char *test_name);
size_t tc_count_selected(TcFilter filter, const Suite *suite);
size_t tc_count_tests(SuiteList suites);

/* ============================================================
   RUNNING
   ============================================================ */

typedef struct {
  const Test *test;
  TestResult result;
  double elapsed_ms;
} TestOutcome;

typedef struct {
  const Suite *suite;
  TestOutcome *outcomes; /* points into the caller's outcome buffer */
  size_t outcome_count;  /* 0: no test selected, setup did not run */
  double elapsed_ms;
  int setup_status; /* non-zero: setup failed */
} SuiteOutcome;

typedef struct {
  size_t passed;
  size_t failed;
  size_t skipped;
  size_t errored;
  double elapsed_ms;
} RunSummary;

/*
 * Runs the selected tests. The caller owns both buffers:
 *   test_outcomes:  at least tc_count_tests(suites) elements
 *   suite_outcomes: at least suites.count elements, one per suite, same order
 * Each suite writes only its own slice, so --parallel shares nothing mutable.
 * Returns false, running nothing, when a buffer is too small.
 */
bool tc_run_suites(SuiteList suites, TcFilter filter, TcClock clock,
                   bool parallel, TestOutcome *test_outcomes,
                   size_t test_outcome_capacity, SuiteOutcome *suite_outcomes,
                   size_t suite_outcome_capacity);

RunSummary tc_summarize(const SuiteOutcome *suite_outcomes, size_t suite_count);
bool tc_is_slow(const TestOutcome *outcome, TcSlowThreshold slow);
size_t tc_count_slow(const SuiteOutcome *suite_outcomes, size_t suite_count,
                     TcSlowThreshold slow);

/* ============================================================
   OUTPUT
   ============================================================ */

/* Writes "0.25 ms", "12 ms" or "1.50 s" into buffer; returns buffer. */
const char *tc_format_duration(double milliseconds, char *buffer,
                               size_t capacity);

bool tc_supports_color(FILE *stream);

void tc_print_suite_outcome(FILE *stream, const SuiteOutcome *outcome,
                            bool use_color, TcSlowThreshold slow);
void tc_print_summary(FILE *stream, RunSummary summary, size_t slow_count,
                      TcSlowThreshold slow);

/* Machine-readable listing for editors (tab-separated, see readme). */
void tc_print_list(FILE *stream, SuiteList suites);

/* One JUnit XML document for every suite that ran. Returns 0 on success. */
int tc_write_junit(FILE *stream, const SuiteOutcome *suite_outcomes,
                   size_t suite_count);

/* ============================================================
   ENTRY POINT
   ============================================================ */

/* Parses arguments, runs, prints or writes the report.
   Returns 0 when nothing failed or errored, 1 otherwise. */
int tc_main(int argc, char **argv, SuiteList suites);

#ifdef __cplusplus
}
#endif

#endif /* TESTCRACKS_H */
