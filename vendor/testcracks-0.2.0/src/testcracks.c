/*
 * TestCracks implementation. See testcracks.h for the API.
 */

#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#endif

#include "testcracks.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#ifndef TC_NO_THREADS
#include <pthread.h>
#endif
#endif

/* ============================================================
   TEXT HELPERS
   ============================================================ */

static const char *tc__text_or_empty(const char *text) {
  return text ? text : "";
}

/* Call after snprintf into buffer: when the text did not fit (written is
   snprintf's return), cuts at a UTF-8 boundary and ends with "..." so the
   truncation shows. */
static void tc__mark_cut(char *buffer, size_t capacity, int written) {
  size_t cut;

  if (capacity == 0 || (written >= 0 && (size_t)written < capacity))
    return;
  if (capacity < 4) {
    buffer[0] = '\0';
    return;
  }
  cut = written < 0 ? 0 : capacity - 4; /* negative: nothing usable */
  while (cut > 0 && ((unsigned char)buffer[cut] & 0xC0) == 0x80)
    cut--;
  memcpy(buffer + cut, "...", 4);
}

static void tc__copy_text(char *destination, size_t capacity,
                          const char *source) {
  int written;

  if (capacity == 0)
    return;
  written = snprintf(destination, capacity, "%s", tc__text_or_empty(source));
  tc__mark_cut(destination, capacity, written);
}

/* ============================================================
   RESULT CONSTRUCTORS AND PREDICATES
   ============================================================ */

static TestResult tc__result(ResultTag tag) {
  TestResult result;
  memset(&result, 0, sizeof(result));
  result.tag = tag;
  return result;
}

static void tc__append_error(TestResult *result, const char *message,
                             const char *expected, const char *actual) {
  TestError *error;

  if (result->error_count >= TC_MAX_ERRORS) {
    result->dropped_error_count++;
    return;
  }
  error = &result->errors[result->error_count];
  tc__copy_text(error->message, sizeof(error->message), message);
  tc__copy_text(error->expected, sizeof(error->expected), expected);
  tc__copy_text(error->actual, sizeof(error->actual), actual);
  result->error_count++;
}

TestResult tc_pass(void) { return tc__result(TC_PASS); }

TestResult tc_fail(const char *message) {
  return tc_fail_with(message, "", "");
}

TestResult tc_fail_with(const char *message, const char *expected,
                        const char *actual) {
  TestResult result = tc__result(TC_FAIL);
  tc__append_error(&result, message, expected, actual);
  return result;
}

TestResult tc_skip(const char *reason) {
  TestResult result = tc__result(TC_SKIP);
  tc__append_error(&result, reason, "", "");
  return result;
}

bool tc_is_pass(TestResult result) { return result.tag == TC_PASS; }
bool tc_is_fail(TestResult result) { return result.tag == TC_FAIL; }
bool tc_is_skip(TestResult result) { return result.tag == TC_SKIP; }

/* ============================================================
   COMPOSITION
   ============================================================ */

static int tc__rank(ResultTag tag) {
  switch (tag) {
  case TC_PASS:
    return 0;
  case TC_SKIP:
    return 1;
  case TC_FAIL:
    return 2;
  case TC_ERROR:
    return 3;
  }
  return 3;
}

static void tc__merge_errors(TestResult *target, const TestResult *source) {
  int index;
  for (index = 0; index < source->error_count; index++) {
    if (target->error_count < TC_MAX_ERRORS) {
      target->errors[target->error_count] = source->errors[index];
      target->error_count++;
    } else {
      target->dropped_error_count++;
    }
  }
  target->dropped_error_count += source->dropped_error_count;
}

TestResult tc_combine(TestResult first, TestResult second) {
  int first_rank = tc__rank(first.tag);
  int second_rank = tc__rank(second.tag);
  TestResult merged;

  if (first_rank != second_rank)
    return first_rank > second_rank ? first : second;
  if (first.tag == TC_PASS || first.tag == TC_SKIP)
    return first;
  merged = tc__result(first.tag);
  tc__merge_errors(&merged, &first);
  tc__merge_errors(&merged, &second);
  return merged;
}

TestResult tc_skip_if(bool condition, const char *reason) {
  return condition ? tc_skip(reason) : tc_pass();
}

TestResult tc_skip_unless(bool condition, const char *reason) {
  return condition ? tc_pass() : tc_skip(reason);
}

/* ============================================================
   ASSERTION HELPERS
   ============================================================ */

static TestResult tc__fail_long(const char *message, const char *prefix,
                                long expected, long actual) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  char actual_text[TC_MAX_VALUE_LENGTH];
  snprintf(expected_text, sizeof(expected_text), "%s%ld", prefix, expected);
  snprintf(actual_text, sizeof(actual_text), "%ld", actual);
  return tc_fail_with(message, expected_text, actual_text);
}

static TestResult tc__fail_size(const char *message, const char *prefix,
                                size_t expected, size_t actual) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  char actual_text[TC_MAX_VALUE_LENGTH];
  snprintf(expected_text, sizeof(expected_text), "%s%zu", prefix, expected);
  snprintf(actual_text, sizeof(actual_text), "%zu", actual);
  return tc_fail_with(message, expected_text, actual_text);
}

/* %.17g shows enough digits to tell 0.3 from 0.1 + 0.2. */
static TestResult tc__fail_double(const char *message, const char *prefix,
                                  double expected, double actual) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  char actual_text[TC_MAX_VALUE_LENGTH];
  snprintf(expected_text, sizeof(expected_text), "%s%.17g", prefix, expected);
  snprintf(actual_text, sizeof(actual_text), "%.17g", actual);
  return tc_fail_with(message, expected_text, actual_text);
}

static TestResult tc__fail_pointer(const char *message, const char *prefix,
                                   const void *expected, const void *actual) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  char actual_text[TC_MAX_VALUE_LENGTH];
  snprintf(expected_text, sizeof(expected_text), "%s%p", prefix, expected);
  snprintf(actual_text, sizeof(actual_text), "%p", actual);
  return tc_fail_with(message, expected_text, actual_text);
}

/* ============================================================
   ASSERTIONS - BOOLEAN, EQUALITY, NIL
   ============================================================ */

TestResult tc_assert_true(bool condition, const char *message) {
  return condition ? tc_pass() : tc_fail_with(message, "true", "false");
}

TestResult tc_assert_false(bool condition, const char *message) {
  return condition ? tc_fail_with(message, "false", "true") : tc_pass();
}

TestResult tc_assert_equal_int(int expected, int actual, const char *message) {
  return expected == actual ? tc_pass()
                            : tc__fail_long(message, "", expected, actual);
}

TestResult tc_assert_not_equal_int(int unexpected, int actual,
                                   const char *message) {
  return unexpected != actual
             ? tc_pass()
             : tc__fail_long(message, "not ", unexpected, actual);
}

TestResult tc_assert_equal_long(long expected, long actual,
                                const char *message) {
  return expected == actual ? tc_pass()
                            : tc__fail_long(message, "", expected, actual);
}

TestResult tc_assert_not_equal_long(long unexpected, long actual,
                                    const char *message) {
  return unexpected != actual
             ? tc_pass()
             : tc__fail_long(message, "not ", unexpected, actual);
}

TestResult tc_assert_equal_size(size_t expected, size_t actual,
                                const char *message) {
  return expected == actual ? tc_pass()
                            : tc__fail_size(message, "", expected, actual);
}

TestResult tc_assert_not_equal_size(size_t unexpected, size_t actual,
                                    const char *message) {
  return unexpected != actual
             ? tc_pass()
             : tc__fail_size(message, "not ", unexpected, actual);
}

TestResult tc_assert_equal_double(double expected, double actual,
                                  const char *message) {
  return expected == actual ? tc_pass()
                            : tc__fail_double(message, "", expected, actual);
}

TestResult tc_assert_not_equal_double(double unexpected, double actual,
                                      const char *message) {
  return unexpected != actual
             ? tc_pass()
             : tc__fail_double(message, "not ", unexpected, actual);
}

TestResult tc_assert_equal_str(const char *expected, const char *actual,
                               const char *message) {
  if (expected == NULL && actual == NULL)
    return tc_pass();
  if (expected != NULL && actual != NULL && strcmp(expected, actual) == 0)
    return tc_pass();
  return tc_fail_with(message, expected ? expected : "(null)",
                      actual ? actual : "(null)");
}

TestResult tc_assert_not_equal_str(const char *unexpected, const char *actual,
                                   const char *message) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  bool both_null = unexpected == NULL && actual == NULL;
  bool same_text =
      unexpected != NULL && actual != NULL && strcmp(unexpected, actual) == 0;
  int written;

  if (!both_null && !same_text)
    return tc_pass();
  if (both_null) {
    tc__copy_text(expected_text, sizeof(expected_text), "not (null)");
  } else {
    written = snprintf(expected_text, sizeof(expected_text), "not \"%s\"",
                       unexpected);
    tc__mark_cut(expected_text, sizeof(expected_text), written);
  }
  return tc_fail_with(message, expected_text, actual ? actual : "(null)");
}

TestResult tc_assert_equal_ptr(const void *expected, const void *actual,
                               const char *message) {
  return expected == actual ? tc_pass()
                            : tc__fail_pointer(message, "", expected, actual);
}

TestResult tc_assert_not_equal_ptr(const void *unexpected, const void *actual,
                                   const char *message) {
  return unexpected != actual
             ? tc_pass()
             : tc__fail_pointer(message, "not ", unexpected, actual);
}

TestResult tc_assert_nil(const void *pointer, const char *message) {
  return pointer == NULL ? tc_pass()
                         : tc__fail_pointer(message, "", NULL, pointer);
}

TestResult tc_assert_not_nil(const void *pointer, const char *message) {
  return pointer != NULL ? tc_pass()
                         : tc_fail_with(message, "non-NULL", "NULL");
}

/* ============================================================
   ASSERTIONS - NUMERIC COMPARISONS
   ============================================================ */

TestResult tc_assert_greater_int(int actual, int than, const char *message) {
  return actual > than ? tc_pass() : tc__fail_long(message, "> ", than, actual);
}

TestResult tc_assert_greater_or_equal_int(int actual, int than,
                                          const char *message) {
  return actual >= than ? tc_pass()
                        : tc__fail_long(message, ">= ", than, actual);
}

TestResult tc_assert_less_int(int actual, int than, const char *message) {
  return actual < than ? tc_pass() : tc__fail_long(message, "< ", than, actual);
}

TestResult tc_assert_less_or_equal_int(int actual, int than,
                                       const char *message) {
  return actual <= than ? tc_pass()
                        : tc__fail_long(message, "<= ", than, actual);
}

TestResult tc_assert_greater_double(double actual, double than,
                                    const char *message) {
  return actual > than ? tc_pass()
                       : tc__fail_double(message, "> ", than, actual);
}

TestResult tc_assert_greater_or_equal_double(double actual, double than,
                                             const char *message) {
  return actual >= than ? tc_pass()
                        : tc__fail_double(message, ">= ", than, actual);
}

TestResult tc_assert_less_double(double actual, double than,
                                 const char *message) {
  return actual < than ? tc_pass()
                       : tc__fail_double(message, "< ", than, actual);
}

TestResult tc_assert_less_or_equal_double(double actual, double than,
                                          const char *message) {
  return actual <= than ? tc_pass()
                        : tc__fail_double(message, "<= ", than, actual);
}

TestResult tc_assert_in_delta(double expected, double actual, double delta,
                              const char *message) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  char actual_text[TC_MAX_VALUE_LENGTH];
  double difference = fabs(expected - actual);

  if (difference <= delta)
    return tc_pass();
  snprintf(expected_text, sizeof(expected_text), "%.17g +/- %g", expected,
           delta);
  snprintf(actual_text, sizeof(actual_text), "%.17g (diff: %g)", actual,
           difference);
  return tc_fail_with(message, expected_text, actual_text);
}

/* ============================================================
   ASSERTIONS - COLLECTIONS
   ============================================================ */

TcArray tc_array(const void *items, size_t count, size_t element_size) {
  TcArray array;
  array.items = items;
  array.count = count;
  array.element_size = element_size;
  return array;
}

static int tc__compare_numbers(double left_value, double right_value) {
  if (isnan(left_value) || isnan(right_value))
    return isnan(left_value) && isnan(right_value) ? 0 : 1;
  return (left_value > right_value) - (left_value < right_value);
}

int tc_compare_int(const void *left, const void *right) {
  int left_value = *(const int *)left;
  int right_value = *(const int *)right;
  return (left_value > right_value) - (left_value < right_value);
}

int tc_compare_long(const void *left, const void *right) {
  long left_value = *(const long *)left;
  long right_value = *(const long *)right;
  return (left_value > right_value) - (left_value < right_value);
}

int tc_compare_size(const void *left, const void *right) {
  size_t left_value = *(const size_t *)left;
  size_t right_value = *(const size_t *)right;
  return (left_value > right_value) - (left_value < right_value);
}

int tc_compare_double(const void *left, const void *right) {
  return tc__compare_numbers(*(const double *)left, *(const double *)right);
}

int tc_compare_string(const void *left, const void *right) {
  const char *left_text = *(const char *const *)left;
  const char *right_text = *(const char *const *)right;
  if (left_text == NULL || right_text == NULL)
    return (left_text == NULL) && (right_text == NULL) ? 0 : 1;
  return strcmp(left_text, right_text);
}

static const void *tc__element(TcArray array, size_t index) {
  return (const unsigned char *)array.items + index * array.element_size;
}

static bool tc__is_valid_array(TcArray array) {
  return array.count == 0 || (array.items != NULL && array.element_size > 0);
}

static TestResult tc__invalid_array(const char *message, TcArray array) {
  char actual_text[TC_MAX_VALUE_LENGTH];
  snprintf(actual_text, sizeof(actual_text),
           "items %s, element size %zu, count %zu",
           array.items ? "set" : "NULL", array.element_size, array.count);
  return tc_fail_with(message, "a valid array", actual_text);
}

static bool tc__find(TcArray items, const void *element, TcCompare compare,
                     size_t *found_index) {
  size_t index;
  for (index = 0; index < items.count; index++) {
    if (compare(tc__element(items, index), element) == 0) {
      *found_index = index;
      return true;
    }
  }
  return false;
}

static size_t tc__occurrences(TcArray items, const void *element,
                              TcCompare compare) {
  size_t index;
  size_t occurrences = 0;
  for (index = 0; index < items.count; index++) {
    if (compare(tc__element(items, index), element) == 0)
      occurrences++;
  }
  return occurrences;
}

TestResult tc_assert_empty(TcArray items, const char *message) {
  char actual_text[TC_MAX_VALUE_LENGTH];
  if (items.count == 0)
    return tc_pass();
  snprintf(actual_text, sizeof(actual_text), "%zu elements", items.count);
  return tc_fail_with(message, "empty", actual_text);
}

TestResult tc_assert_not_empty(TcArray items, const char *message) {
  return items.count > 0 ? tc_pass()
                         : tc_fail_with(message, "non-empty", "0 elements");
}

TestResult tc_assert_count(size_t expected, TcArray items,
                           const char *message) {
  return expected == items.count
             ? tc_pass()
             : tc__fail_size(message, "count ", expected, items.count);
}

TestResult tc_assert_contains(const void *element, TcArray items,
                              TcCompare compare, const char *message) {
  char actual_text[TC_MAX_VALUE_LENGTH];
  size_t found_index;

  if (!tc__is_valid_array(items))
    return tc__invalid_array(message, items);
  if (tc__find(items, element, compare, &found_index))
    return tc_pass();
  snprintf(actual_text, sizeof(actual_text), "not found in %zu elements",
           items.count);
  return tc_fail_with(message, "contains element", actual_text);
}

TestResult tc_assert_not_contains(const void *element, TcArray items,
                                  TcCompare compare, const char *message) {
  char actual_text[TC_MAX_VALUE_LENGTH];
  size_t found_index;

  if (!tc__is_valid_array(items))
    return tc__invalid_array(message, items);
  if (!tc__find(items, element, compare, &found_index))
    return tc_pass();
  snprintf(actual_text, sizeof(actual_text), "found at index %zu", found_index);
  return tc_fail_with(message, "does not contain element", actual_text);
}

TestResult tc_assert_subset(TcArray subset, TcArray items, TcCompare compare,
                            const char *message) {
  char actual_text[TC_MAX_VALUE_LENGTH];
  size_t subset_index;
  size_t found_index;

  if (!tc__is_valid_array(subset))
    return tc__invalid_array(message, subset);
  if (!tc__is_valid_array(items))
    return tc__invalid_array(message, items);
  for (subset_index = 0; subset_index < subset.count; subset_index++) {
    if (!tc__find(items, tc__element(subset, subset_index), compare,
                  &found_index)) {
      snprintf(actual_text, sizeof(actual_text),
               "subset element at index %zu not found", subset_index);
      return tc_fail_with(message, "subset of items", actual_text);
    }
  }
  return tc_pass();
}

TestResult tc_assert_not_subset(TcArray subset, TcArray items,
                                TcCompare compare, const char *message) {
  char actual_text[TC_MAX_VALUE_LENGTH];

  if (!tc__is_valid_array(subset))
    return tc__invalid_array(message, subset);
  if (!tc__is_valid_array(items))
    return tc__invalid_array(message, items);
  if (!tc_is_pass(tc_assert_subset(subset, items, compare, message)))
    return tc_pass();
  snprintf(actual_text, sizeof(actual_text), "all %zu elements found",
           subset.count);
  return tc_fail_with(message, "not a subset of items", actual_text);
}

TestResult tc_assert_elements_match(TcArray first, TcArray second,
                                    TcCompare compare, const char *message) {
  char expected_text[TC_MAX_VALUE_LENGTH];
  char actual_text[TC_MAX_VALUE_LENGTH];
  size_t index;

  if (!tc__is_valid_array(first))
    return tc__invalid_array(message, first);
  if (!tc__is_valid_array(second))
    return tc__invalid_array(message, second);
  if (first.count != second.count)
    return tc__fail_size(message, "count ", first.count, second.count);
  for (index = 0; index < first.count; index++) {
    const void *element = tc__element(first, index);
    size_t in_first = tc__occurrences(first, element, compare);
    size_t in_second = tc__occurrences(second, element, compare);
    if (in_first != in_second) {
      snprintf(expected_text, sizeof(expected_text),
               "element at index %zu occurs %zu times", index, in_first);
      snprintf(actual_text, sizeof(actual_text), "occurs %zu times", in_second);
      return tc_fail_with(message, expected_text, actual_text);
    }
  }
  return tc_pass();
}

/* ============================================================
   CLOCK
   ============================================================ */

double tc_system_clock(void) {
#if defined(TC_NO_MONOTONIC)
  return (double)clock() * 1000.0 / (double)CLOCKS_PER_SEC;
#elif defined(_WIN32)
  LARGE_INTEGER frequency;
  LARGE_INTEGER counter;
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&counter);
  return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    return 0.0; /* durations read as 0 rather than mixing clocks */
  return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1.0e6;
#endif
}

/* ============================================================
   FILTERS AND COMMANDS
   ============================================================ */

bool tc_is_selected(TcFilter filter, const char *suite_name,
                    const char *test_name) {
  suite_name = tc__text_or_empty(suite_name);
  test_name = tc__text_or_empty(test_name);
  switch (filter.kind) {
  case TC_FILTER_ALL:
    return true;
  case TC_FILTER_SUITE:
    return strcmp(suite_name, tc__text_or_empty(filter.suite_name)) == 0;
  case TC_FILTER_TEST:
    return strcmp(suite_name, tc__text_or_empty(filter.suite_name)) == 0 &&
           strcmp(test_name, tc__text_or_empty(filter.test_name)) == 0;
  case TC_FILTER_MATCH:
    return strstr(test_name, tc__text_or_empty(filter.pattern)) != NULL;
  }
  return false;
}

size_t tc_count_selected(TcFilter filter, const Suite *suite) {
  size_t index;
  size_t selected = 0;
  for (index = 0; index < suite->tests.count; index++) {
    if (tc_is_selected(filter, suite->name, suite->tests.items[index].name))
      selected++;
  }
  return selected;
}

size_t tc_count_tests(SuiteList suites) {
  size_t index;
  size_t total = 0;
  for (index = 0; index < suites.count; index++)
    total += suites.items[index].tests.count;
  return total;
}

static TcCommand tc__command(TcCommandKind kind) {
  TcCommand command;
  memset(&command, 0, sizeof(command));
  command.kind = kind;
  command.filter.kind = TC_FILTER_ALL;
  return command;
}

static TcCommand tc__invalid_command(const char *prefix, const char *value,
                                     const char *suffix) {
  TcCommand command = tc__command(TC_COMMAND_INVALID);
  int written = snprintf(command.error, sizeof(command.error), "%s%s%s", prefix,
                         value, suffix);
  tc__mark_cut(command.error, sizeof(command.error), written);
  return command;
}

static bool tc__parse_milliseconds(const char *text, double *milliseconds) {
  char *end = NULL;
  double value = strtod(text, &end);
  if (end == text || *end != '\0' || !(value >= 0.0) || value > 1.0e12)
    return false;
  *milliseconds = value;
  return true;
}

static bool tc__is(const char *argument, const char *flag) {
  return strcmp(argument, flag) == 0;
}

TcCommand tc_parse_args(int argument_count, char **arguments) {
  TcCommand command = tc__command(TC_COMMAND_RUN);
  int index = 0;

  while (index < argument_count) {
    const char *argument = arguments[index];
    int remaining = argument_count - index;

    if (tc__is(argument, "--help") || tc__is(argument, "-h"))
      return tc__command(TC_COMMAND_HELP);
    if (tc__is(argument, "--list"))
      return tc__command(TC_COMMAND_LIST);
    if (tc__is(argument, "--parallel")) {
      command.parallel = true;
      index += 1;
    } else if (tc__is(argument, "--suite") && remaining >= 2) {
      command.filter.kind = TC_FILTER_SUITE;
      command.filter.suite_name = arguments[index + 1];
      index += 2;
    } else if (tc__is(argument, "--test") && remaining >= 3) {
      command.filter.kind = TC_FILTER_TEST;
      command.filter.suite_name = arguments[index + 1];
      command.filter.test_name = arguments[index + 2];
      index += 3;
    } else if (tc__is(argument, "--match") && remaining >= 2) {
      command.filter.kind = TC_FILTER_MATCH;
      command.filter.pattern = arguments[index + 1];
      index += 2;
    } else if ((tc__is(argument, "--junit") || tc__is(argument, "--xml")) &&
               remaining >= 2) {
      command.junit_file = arguments[index + 1];
      index += 2;
    } else if (tc__is(argument, "--slow") && remaining >= 2) {
      if (!tc__parse_milliseconds(arguments[index + 1],
                                  &command.slow.milliseconds))
        return tc__invalid_command(
            "--slow needs a number of milliseconds, got: ",
            arguments[index + 1], "");
      command.slow.enabled = true;
      index += 2;
    } else {
      return tc__invalid_command("Unknown or incomplete argument: ", argument,
                                 ". Use --help for usage.");
    }
  }
  return command;
}

/* ============================================================
   RUNNING
   ============================================================ */

typedef struct {
  const Suite *suite;
  TcFilter filter;
  TcClock clock;
  TestOutcome *outcomes;
  SuiteOutcome *suite_outcome;
} TcSuiteJob;

static TestOutcome tc__run_test(const Test *test, void *environment,
                                TcClock clock) {
  TestOutcome outcome;
  TestContext context;
  double start;

  outcome.test = test;
  outcome.elapsed_ms = 0.0;
  if (test->skip_reason != NULL) {
    outcome.result = tc_skip(test->skip_reason);
    return outcome;
  }
  if (test->check != NULL && test->with_context != NULL) {
    outcome.result = tc_fail("test sets both check and with_context");
    return outcome;
  }
  if (test->check == NULL && test->with_context == NULL) {
    outcome.result = tc_fail("test has no run function");
    return outcome;
  }
  context.environment = environment;
  context.case_data = test->case_data;
  start = clock();
  outcome.result =
      test->check != NULL ? test->check() : test->with_context(context);
  outcome.elapsed_ms = clock() - start;
  return outcome;
}

static SetupResult tc__run_setup(const Suite *suite) {
  SetupResult no_setup = {0, NULL};
  return suite->setup ? suite->setup() : no_setup;
}

static TestOutcome tc__errored_outcome(const Test *test, int setup_status) {
  TestOutcome outcome;
  char message[TC_MAX_MESSAGE_LENGTH];

  snprintf(message, sizeof(message), "setup failed (returned %d)",
           setup_status);
  outcome.test = test;
  outcome.elapsed_ms = 0.0;
  outcome.result = tc__result(TC_ERROR);
  tc__append_error(&outcome.result, message, "", "");
  return outcome;
}

/* Runs one suite, writing only to its own outcome slice. Setup runs only
   when the filter selects a test; teardown runs whenever setup succeeded. */
static void tc__run_suite_job(const TcSuiteJob *job) {
  const Suite *suite = job->suite;
  SuiteOutcome *suite_outcome = job->suite_outcome;
  SetupResult setup;
  size_t test_index;
  size_t outcome_index = 0;
  double start = job->clock();

  memset(suite_outcome, 0, sizeof(*suite_outcome));
  suite_outcome->suite = suite;
  suite_outcome->outcomes = job->outcomes;
  if (tc_count_selected(job->filter, suite) == 0)
    return;

  setup = tc__run_setup(suite);
  suite_outcome->setup_status = setup.status;
  for (test_index = 0; test_index < suite->tests.count; test_index++) {
    const Test *test = &suite->tests.items[test_index];
    if (!tc_is_selected(job->filter, suite->name, test->name))
      continue;
    job->outcomes[outcome_index] =
        setup.status == 0 ? tc__run_test(test, setup.environment, job->clock)
                          : tc__errored_outcome(test, setup.status);
    outcome_index++;
  }
  if (setup.status == 0 && suite->teardown)
    suite->teardown(setup.environment);
  suite_outcome->outcome_count = outcome_index;
  suite_outcome->elapsed_ms = job->clock() - start;
}

#ifndef TC_NO_THREADS
#ifdef _WIN32
typedef HANDLE TcThread;

static DWORD WINAPI tc__thread_entry(LPVOID argument) {
  tc__run_suite_job((const TcSuiteJob *)argument);
  return 0;
}

static bool tc__start_thread(TcThread *thread, TcSuiteJob *job) {
  *thread =
      CreateThread(NULL, TC_THREAD_STACK_SIZE, tc__thread_entry, job, 0, NULL);
  return *thread != NULL;
}

static void tc__join_thread(TcThread thread) {
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
}
#else
typedef pthread_t TcThread;

static void *tc__thread_entry(void *argument) {
  tc__run_suite_job((const TcSuiteJob *)argument);
  return NULL;
}

static bool tc__start_thread(TcThread *thread, TcSuiteJob *job) {
  pthread_attr_t attributes;
  int status;

  if (pthread_attr_init(&attributes) != 0)
    return false;
  /* Keeps the default stack if the size is refused. */
  (void)pthread_attr_setstacksize(&attributes, TC_THREAD_STACK_SIZE);
  status = pthread_create(thread, &attributes, tc__thread_entry, job);
  pthread_attr_destroy(&attributes);
  return status == 0;
}

static void tc__join_thread(TcThread thread) { pthread_join(thread, NULL); }
#endif

/* Runs up to TC_MAX_PARALLEL suites at once. A suite whose thread cannot
   start runs on the calling thread, so results never depend on threads. */
static void tc__run_jobs_parallel(TcSuiteJob *jobs, size_t job_count) {
  size_t batch_start;
  for (batch_start = 0; batch_start < job_count;
       batch_start += TC_MAX_PARALLEL) {
    TcThread threads[TC_MAX_PARALLEL];
    bool started[TC_MAX_PARALLEL];
    size_t batch_size = job_count - batch_start;
    size_t index;

    if (batch_size > TC_MAX_PARALLEL)
      batch_size = TC_MAX_PARALLEL;
    for (index = 0; index < batch_size; index++) {
      started[index] =
          tc__start_thread(&threads[index], &jobs[batch_start + index]);
      if (!started[index])
        tc__run_suite_job(&jobs[batch_start + index]);
    }
    for (index = 0; index < batch_size; index++) {
      if (started[index])
        tc__join_thread(threads[index]);
    }
  }
}
#endif

static TcSuiteJob tc__job(const Suite *suite, TcFilter filter, TcClock clock,
                          TestOutcome *outcomes, SuiteOutcome *suite_outcome) {
  TcSuiteJob job;
  job.suite = suite;
  job.filter = filter;
  job.clock = clock;
  job.outcomes = outcomes;
  job.suite_outcome = suite_outcome;
  return job;
}

bool tc_run_suites(SuiteList suites, TcFilter filter, TcClock clock,
                   bool parallel, TestOutcome *test_outcomes,
                   size_t test_outcome_capacity, SuiteOutcome *suite_outcomes,
                   size_t suite_outcome_capacity) {
  size_t suite_index;
  size_t offset = 0;

  if (suite_outcome_capacity < suites.count ||
      test_outcome_capacity < tc_count_tests(suites))
    return false;
  if (clock == NULL)
    clock = tc_system_clock;

#ifndef TC_NO_THREADS
  if (parallel && suites.count > 1) {
    TcSuiteJob jobs[TC_MAX_PARALLEL];
    size_t batch_start;
    for (batch_start = 0; batch_start < suites.count;
         batch_start += TC_MAX_PARALLEL) {
      size_t batch_size = suites.count - batch_start;
      if (batch_size > TC_MAX_PARALLEL)
        batch_size = TC_MAX_PARALLEL;
      for (suite_index = 0; suite_index < batch_size; suite_index++) {
        const Suite *suite = &suites.items[batch_start + suite_index];
        jobs[suite_index] =
            tc__job(suite, filter, clock, test_outcomes + offset,
                    &suite_outcomes[batch_start + suite_index]);
        offset += suite->tests.count;
      }
      tc__run_jobs_parallel(jobs, batch_size);
    }
    return true;
  }
#else
  (void)parallel;
#endif

  for (suite_index = 0; suite_index < suites.count; suite_index++) {
    const Suite *suite = &suites.items[suite_index];
    TcSuiteJob job = tc__job(suite, filter, clock, test_outcomes + offset,
                             &suite_outcomes[suite_index]);
    tc__run_suite_job(&job);
    offset += suite->tests.count;
  }
  return true;
}

RunSummary tc_summarize(const SuiteOutcome *suite_outcomes,
                        size_t suite_count) {
  RunSummary summary;
  size_t suite_index;
  size_t outcome_index;

  memset(&summary, 0, sizeof(summary));
  for (suite_index = 0; suite_index < suite_count; suite_index++) {
    const SuiteOutcome *suite_outcome = &suite_outcomes[suite_index];
    summary.elapsed_ms += suite_outcome->elapsed_ms;
    for (outcome_index = 0; outcome_index < suite_outcome->outcome_count;
         outcome_index++) {
      switch (suite_outcome->outcomes[outcome_index].result.tag) {
      case TC_PASS:
        summary.passed++;
        break;
      case TC_FAIL:
        summary.failed++;
        break;
      case TC_SKIP:
        summary.skipped++;
        break;
      case TC_ERROR:
        summary.errored++;
        break;
      }
    }
  }
  return summary;
}

bool tc_is_slow(const TestOutcome *outcome, TcSlowThreshold slow) {
  return slow.enabled && outcome->result.tag != TC_SKIP &&
         outcome->elapsed_ms > slow.milliseconds;
}

size_t tc_count_slow(const SuiteOutcome *suite_outcomes, size_t suite_count,
                     TcSlowThreshold slow) {
  size_t suite_index;
  size_t outcome_index;
  size_t slow_count = 0;

  for (suite_index = 0; suite_index < suite_count; suite_index++) {
    const SuiteOutcome *suite_outcome = &suite_outcomes[suite_index];
    for (outcome_index = 0; outcome_index < suite_outcome->outcome_count;
         outcome_index++) {
      if (tc_is_slow(&suite_outcome->outcomes[outcome_index], slow))
        slow_count++;
    }
  }
  return slow_count;
}

/* ============================================================
   CONSOLE OUTPUT
   ============================================================ */

#define TC__SYMBOL_PASS "\xe2\x9c\x93" /* ✓ */
#define TC__SYMBOL_FAIL "\xe2\x9c\x95" /* ✕ */
#define TC__SYMBOL_SKIP "\xe2\x97\x8b" /* ○ */

const char *tc_format_duration(double milliseconds, char *buffer,
                               size_t capacity) {
  if (milliseconds < 1.0)
    snprintf(buffer, capacity, "%.2f ms", milliseconds);
  else if (milliseconds < 1000.0)
    snprintf(buffer, capacity, "%.0f ms", milliseconds);
  else
    snprintf(buffer, capacity, "%.2f s", milliseconds / 1000.0);
  return buffer;
}

bool tc_supports_color(FILE *stream) {
#if defined(TC_NO_COLORS)
  (void)stream;
  return false;
#elif defined(_WIN32)
  HANDLE handle;
  DWORD mode;
  if (!_isatty(_fileno(stream)))
    return false;
  handle = (HANDLE)_get_osfhandle(_fileno(stream));
  if (handle == INVALID_HANDLE_VALUE || !GetConsoleMode(handle, &mode))
    return false;
  return SetConsoleMode(handle, mode | 0x0004) != 0; /* virtual terminal */
#else
  return isatty(fileno(stream)) == 1;
#endif
}

static void tc__print_colored(FILE *stream, bool use_color,
                              const char *color_code, const char *text) {
  if (use_color)
    fprintf(stream, "\033[%sm%s\033[0m", color_code, text);
  else
    fputs(text, stream);
}

static void tc__print_errors(FILE *stream, const TestResult *result) {
  int index;
  for (index = 0; index < result->error_count; index++) {
    const TestError *error = &result->errors[index];
    fprintf(stream, "  %s\n", error->message);
    if (error->expected[0] != '\0' || error->actual[0] != '\0') {
      fprintf(stream, "    Expected: %s\n", error->expected);
      fprintf(stream, "    Actual:   %s\n", error->actual);
    }
  }
  if (result->dropped_error_count > 0)
    fprintf(stream, "  (+%d more errors not shown)\n",
            result->dropped_error_count);
}

static void tc__print_outcome(FILE *stream, const TestOutcome *outcome,
                              bool use_color, TcSlowThreshold slow) {
  const TestResult *result = &outcome->result;
  const char *name = tc__text_or_empty(outcome->test->name);
  char duration[32];

  if (result->tag == TC_SKIP) {
    tc__print_colored(stream, use_color, "90", TC__SYMBOL_SKIP);
    fprintf(stream, " %s (skipped: %s)\n", name,
            result->error_count > 0 ? result->errors[0].message : "skipped");
    return;
  }
  if (result->tag == TC_PASS)
    tc__print_colored(stream, use_color, "32", TC__SYMBOL_PASS);
  else
    tc__print_colored(stream, use_color, "31", TC__SYMBOL_FAIL);
  fprintf(stream, " %s (%s", name,
          tc_format_duration(outcome->elapsed_ms, duration, sizeof(duration)));
  if (tc_is_slow(outcome, slow)) {
    fputc(' ', stream);
    tc__print_colored(stream, use_color, "33", "[slow]");
  }
  fputs(")\n", stream);
  if (result->tag != TC_PASS)
    tc__print_errors(stream, result);
}

void tc_print_suite_outcome(FILE *stream, const SuiteOutcome *outcome,
                            bool use_color, TcSlowThreshold slow) {
  char duration[32];
  size_t index;

  if (outcome->outcome_count == 0)
    return;
  fprintf(stream, "\n=== %s (%s) ===\n",
          tc__text_or_empty(outcome->suite->name),
          tc_format_duration(outcome->elapsed_ms, duration, sizeof(duration)));
  for (index = 0; index < outcome->outcome_count; index++)
    tc__print_outcome(stream, &outcome->outcomes[index], use_color, slow);
}

void tc_print_summary(FILE *stream, RunSummary summary, size_t slow_count,
                      TcSlowThreshold slow) {
  char duration[32];
  char threshold[32];
  size_t total =
      summary.passed + summary.failed + summary.skipped + summary.errored;

  fprintf(stream,
          "\n%zu/%zu passed, %zu failed, %zu skipped, %zu errored (Total: %s)",
          summary.passed, total, summary.failed, summary.skipped,
          summary.errored,
          tc_format_duration(summary.elapsed_ms, duration, sizeof(duration)));
  if (slow.enabled)
    fprintf(
        stream, ", %zu slow (> %s)", slow_count,
        tc_format_duration(slow.milliseconds, threshold, sizeof(threshold)));
  fputc('\n', stream);
}

/* ============================================================
   LISTING FOR EDITORS
   testcracks-list 1
   suite <TAB> suite <TAB> file <TAB> line
   test  <TAB> suite <TAB> test <TAB> file <TAB> line
   error <TAB> suite <TAB> message
   ============================================================ */

static void tc__print_list_field(FILE *stream, const char *text) {
  const char *cursor;
  for (cursor = tc__text_or_empty(text); *cursor != '\0'; cursor++) {
    switch (*cursor) {
    case '\\':
      fputs("\\\\", stream);
      break;
    case '\t':
      fputs("\\t", stream);
      break;
    case '\n':
      fputs("\\n", stream);
      break;
    case '\r':
      fputs("\\r", stream);
      break;
    default:
      fputc(*cursor, stream);
      break;
    }
  }
}

static bool tc__same_name(const char *left, const char *right) {
  return strcmp(tc__text_or_empty(left), tc__text_or_empty(right)) == 0;
}

static bool tc__has_earlier_suite(SuiteList suites, size_t suite_index) {
  size_t index;
  for (index = 0; index < suite_index; index++) {
    if (tc__same_name(suites.items[index].name, suites.items[suite_index].name))
      return true;
  }
  return false;
}

static bool tc__has_earlier_test(TestList tests, size_t test_index) {
  size_t index;
  for (index = 0; index < test_index; index++) {
    if (tc__same_name(tests.items[index].name, tests.items[test_index].name))
      return true;
  }
  return false;
}

static void tc__print_list_suite(FILE *stream, SuiteList suites,
                                 size_t suite_index) {
  const Suite *suite = &suites.items[suite_index];
  size_t test_index;

  if (tc__has_earlier_suite(suites, suite_index)) {
    fputs("error\t", stream);
    tc__print_list_field(stream, suite->name);
    fputs("\tduplicate suite name\n", stream);
  }
  fputs("suite\t", stream);
  tc__print_list_field(stream, suite->name);
  fputc('\t', stream);
  tc__print_list_field(stream, suite->file);
  fprintf(stream, "\t%d\n", suite->line);

  for (test_index = 0; test_index < suite->tests.count; test_index++) {
    const Test *test = &suite->tests.items[test_index];
    if (tc__has_earlier_test(suite->tests, test_index)) {
      fputs("error\t", stream);
      tc__print_list_field(stream, suite->name);
      fputs("\tduplicate test name: ", stream);
      tc__print_list_field(stream, test->name);
      fputc('\n', stream);
    }
    fputs("test\t", stream);
    tc__print_list_field(stream, suite->name);
    fputc('\t', stream);
    tc__print_list_field(stream, test->name);
    fputc('\t', stream);
    tc__print_list_field(stream, test->file);
    fprintf(stream, "\t%d\n", test->line);
  }
}

void tc_print_list(FILE *stream, SuiteList suites) {
  size_t suite_index;
  fputs("testcracks-list 1\n", stream);
  for (suite_index = 0; suite_index < suites.count; suite_index++)
    tc__print_list_suite(stream, suites, suite_index);
}

/* ============================================================
   JUNIT XML
   ============================================================ */

/* Escapes XML special characters. Control characters other than tab, newline
   and carriage return are invalid in XML 1.0 even when escaped, so they
   become U+FFFD. */
static void tc__write_xml_text(FILE *stream, const char *text) {
  const char *cursor;
  for (cursor = tc__text_or_empty(text); *cursor != '\0'; cursor++) {
    unsigned char byte = (unsigned char)*cursor;
    switch (byte) {
    case '&':
      fputs("&amp;", stream);
      break;
    case '<':
      fputs("&lt;", stream);
      break;
    case '>':
      fputs("&gt;", stream);
      break;
    case '"':
      fputs("&quot;", stream);
      break;
    case '\'':
      fputs("&apos;", stream);
      break;
    case '\t':
    case '\n':
    case '\r':
      fputc(byte, stream);
      break;
    default:
      if (byte < 0x20)
        fputs("\xef\xbf\xbd", stream);
      else
        fputc(byte, stream);
      break;
    }
  }
}

static void tc__write_junit_failure(FILE *stream, const TestResult *result) {
  int index;
  char dropped[64];

  fputs("      <failure message=\"", stream);
  for (index = 0; index < result->error_count; index++) {
    if (index > 0)
      fputs("; ", stream);
    tc__write_xml_text(stream, result->errors[index].message);
  }
  fputs("\" type=\"AssertionError\">", stream);
  for (index = 0; index < result->error_count; index++) {
    const TestError *error = &result->errors[index];
    if (index > 0)
      fputc('\n', stream);
    fputs("  ", stream);
    tc__write_xml_text(stream, error->message);
    if (error->expected[0] != '\0' || error->actual[0] != '\0') {
      fputs("\n    Expected: ", stream);
      tc__write_xml_text(stream, error->expected);
      fputs("\n    Actual:   ", stream);
      tc__write_xml_text(stream, error->actual);
    }
  }
  if (result->dropped_error_count > 0) {
    snprintf(dropped, sizeof(dropped), "\n  (+%d more errors not shown)",
             result->dropped_error_count);
    fputs(dropped, stream);
  }
  fputs("</failure>\n", stream);
}

static void tc__write_junit_testcase(FILE *stream, const TestOutcome *outcome) {
  const TestResult *result = &outcome->result;
  const char *first_message =
      result->error_count > 0 ? result->errors[0].message : "";

  fputs("    <testcase name=\"", stream);
  tc__write_xml_text(stream, outcome->test->name);
  if (result->tag == TC_PASS) {
    fprintf(stream, "\" time=\"%.3f\"/>\n", outcome->elapsed_ms / 1000.0);
    return;
  }
  if (result->tag == TC_FAIL)
    fprintf(stream, "\" time=\"%.3f\">\n", outcome->elapsed_ms / 1000.0);
  else
    fputs("\" time=\"0\">\n", stream);

  if (result->tag == TC_FAIL) {
    tc__write_junit_failure(stream, result);
  } else {
    fputs(result->tag == TC_SKIP ? "      <skipped message=\""
                                 : "      <error message=\"",
          stream);
    tc__write_xml_text(stream, first_message);
    fputs(result->tag == TC_SKIP ? "\"/>\n" : "\" type=\"SetupError\"/>\n",
          stream);
  }
  fputs("    </testcase>\n", stream);
}

static void tc__write_junit_suite(FILE *stream, const SuiteOutcome *outcome) {
  RunSummary counts = tc_summarize(outcome, 1);
  size_t index;

  fputs("  <testsuite name=\"", stream);
  tc__write_xml_text(stream, outcome->suite->name);
  fprintf(stream,
          "\" tests=\"%zu\" failures=\"%zu\" errors=\"%zu\" skipped=\"%zu\" "
          "time=\"%.3f\">\n",
          outcome->outcome_count, counts.failed, counts.errored, counts.skipped,
          outcome->elapsed_ms / 1000.0);
  for (index = 0; index < outcome->outcome_count; index++)
    tc__write_junit_testcase(stream, &outcome->outcomes[index]);
  fputs("  </testsuite>\n", stream);
}

int tc_write_junit(FILE *stream, const SuiteOutcome *suite_outcomes,
                   size_t suite_count) {
  RunSummary summary = tc_summarize(suite_outcomes, suite_count);
  size_t total =
      summary.passed + summary.failed + summary.skipped + summary.errored;
  size_t index;

  fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n", stream);
  fprintf(stream,
          "<testsuites tests=\"%zu\" failures=\"%zu\" errors=\"%zu\" "
          "skipped=\"%zu\" time=\"%.3f\">\n",
          total, summary.failed, summary.errored, summary.skipped,
          summary.elapsed_ms / 1000.0);
  for (index = 0; index < suite_count; index++) {
    if (suite_outcomes[index].outcome_count > 0)
      tc__write_junit_suite(stream, &suite_outcomes[index]);
  }
  fputs("</testsuites>\n", stream);
  return ferror(stream) ? -1 : 0;
}

/* ============================================================
   ENTRY POINT
   ============================================================ */

static const char tc__help_text[] =
    "Usage:\n"
    "  <no args>                   Run all suites sequentially\n"
    "  --suite <name>              Run specific suite\n"
    "  --test <suite> <test>       Run specific test\n"
    "  --match <pattern>           Run tests matching pattern\n"
    "  --parallel                  Run suites in parallel (combines with the "
    "above)\n"
    "  --junit <file>              Write JUnit XML to file instead of console "
    "output (alias: --xml)\n"
    "  --slow <ms>                 Mark tests slower than <ms> milliseconds\n"
    "  --list                      List suites and tests with source "
    "locations\n"
    "  --help, -h                  Show this help\n";

static int tc__write_junit_file(FILE *junit_stream, const char *path,
                                const SuiteOutcome *suite_outcomes,
                                size_t suite_count) {
  int write_status = tc_write_junit(junit_stream, suite_outcomes, suite_count);
  int close_status = fclose(junit_stream);
  if (write_status != 0 || close_status != 0) {
    fprintf(stderr, "Cannot write '%s'\n", path);
    return 1;
  }
  printf("Results written to %s\n", path);
  return 0;
}

static int tc__report(const TcCommand *command, FILE *junit_stream,
                      const SuiteOutcome *suite_outcomes, size_t suite_count) {
  RunSummary summary = tc_summarize(suite_outcomes, suite_count);
  size_t total =
      summary.passed + summary.failed + summary.skipped + summary.errored;
  size_t index;
  int exit_code = (summary.failed > 0 || summary.errored > 0) ? 1 : 0;

  if (junit_stream != NULL) {
    if (tc__write_junit_file(junit_stream, command->junit_file, suite_outcomes,
                             suite_count) != 0)
      exit_code = 1;
  } else {
    bool use_color = tc_supports_color(stdout);
    for (index = 0; index < suite_count; index++)
      tc_print_suite_outcome(stdout, &suite_outcomes[index], use_color,
                             command->slow);
    tc_print_summary(stdout, summary,
                     tc_count_slow(suite_outcomes, suite_count, command->slow),
                     command->slow);
  }
  if (total == 0) {
    fflush(stdout);
    fprintf(stderr, "No tests matched the filter.\n");
    exit_code = 1;
  }
  return exit_code;
}

static int tc__run_command(const TcCommand *command, SuiteList suites) {
  size_t test_count = tc_count_tests(suites);
  TestOutcome *test_outcomes;
  SuiteOutcome *suite_outcomes;
  FILE *junit_stream = NULL;
  int exit_code;

  /* Open the report first so a bad path fails before a long run. */
  if (command->junit_file != NULL) {
    junit_stream = fopen(command->junit_file, "w");
    if (junit_stream == NULL) {
      fprintf(stderr, "Cannot write '%s'\n", command->junit_file);
      return 1;
    }
  }
#ifdef TC_NO_THREADS
  if (command->parallel)
    fprintf(stderr, "Built with TC_NO_THREADS: running suites in order.\n");
#endif

  test_outcomes = (TestOutcome *)calloc(test_count > 0 ? test_count : 1,
                                        sizeof(*test_outcomes));
  suite_outcomes = (SuiteOutcome *)calloc(suites.count > 0 ? suites.count : 1,
                                          sizeof(*suite_outcomes));
  if (test_outcomes == NULL || suite_outcomes == NULL) {
    fprintf(stderr, "Out of memory for %zu test outcomes\n", test_count);
    exit_code = 1;
  } else {
    tc_run_suites(suites, command->filter, tc_system_clock, command->parallel,
                  test_outcomes, test_count, suite_outcomes, suites.count);
    exit_code = tc__report(command, junit_stream, suite_outcomes, suites.count);
    junit_stream = NULL; /* closed by tc__report */
  }
  if (junit_stream != NULL)
    fclose(junit_stream);
  free(test_outcomes);
  free(suite_outcomes);
  return exit_code;
}

int tc_main(int argc, char **argv, SuiteList suites) {
  TcCommand command =
      argc > 1 ? tc_parse_args(argc - 1, argv + 1) : tc_parse_args(0, NULL);

  switch (command.kind) {
  case TC_COMMAND_HELP:
    fputs(tc__help_text, stdout);
    return 0;
  case TC_COMMAND_LIST:
    tc_print_list(stdout, suites);
    return 0;
  case TC_COMMAND_INVALID:
    fprintf(stderr, "%s\n", command.error);
    return 1;
  case TC_COMMAND_RUN:
    break;
  }
  return tc__run_command(&command, suites);
}
