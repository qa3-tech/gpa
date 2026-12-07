/*
 * main.c — the gpa test runner.
 *
 * Every suite registers here, so one binary covers tests/:
 *
 *   suite_core.c          the original 0.1.0 tests, ported
 *   suite_embedded.c      the eight embedded-readiness changes
 *   suite_freestanding.c  the same allocator compiled GPA_FREESTANDING=1
 *
 * Two things in tests/ are deliberately NOT part of this binary, and
 * project.yaml excludes them by name:
 *
 *   freestanding_link.c   no main; compiled alone with -nostdinc by
 *                         tests/freestanding_check.sh
 *   qemu_cortex_m/        bare-metal stub with its own Makefile
 *
 * Run:  ./build/debug/test_gpa              all suites
 *       ./build/debug/test_gpa --help       TestCracks options
 *       ./build/debug/test_gpa --parallel   suites on their own threads
 */

#include "testcracks.h"

SuiteList gpa_core_suites(void);
SuiteList gpa_embedded_suites(void);
SuiteList gpa_freestanding_suites(void);

enum { SUITE_CAPACITY = 32 };

int main(int argc, char **argv) {
  /* TestCracks takes one SuiteList; each file owns its own, so join them. */
  SuiteList parts[] = {gpa_core_suites(), gpa_embedded_suites(),
                       gpa_freestanding_suites()};
  static Suite all[SUITE_CAPACITY];
  size_t count = 0;

  for (size_t part = 0; part < TC_COUNT(parts); part++) {
    for (size_t index = 0; index < parts[part].count; index++) {
      if (count == SUITE_CAPACITY)
        return 1; /* raise SUITE_CAPACITY */
      all[count++] = parts[part].items[index];
    }
  }

  SuiteList suites = {all, count};
  return tc_main(argc, argv, suites);
}
