/*
 * support.h — helpers shared by the gpa test suites.
 *
 * Included by every tests/suite_*.c. Header-only and static, so each
 * translation unit gets its own copy and nothing needs linking.
 */

#ifndef GPA_TEST_SUPPORT_H
#define GPA_TEST_SUPPORT_H

#include "gpa.h"
#include "testcracks.h"
#include <string.h>
#include <time.h>

/* ============================================================
   RECORDING SINK

   gpa reports through structured events rather than strings, so tests assert
   on event fields directly. Reset before the action, then query.
   ============================================================ */

#ifndef GPA_TEST_EVENT_CAPACITY
#define GPA_TEST_EVENT_CAPACITY 64
#endif

typedef struct {
  GpaEvent events[GPA_TEST_EVENT_CAPACITY];
  size_t count;
} EventLog;

/* Thread-local: under --parallel each suite runs on its own thread, and a
   shared log would mix one suite's events into another's assertions. */
[[maybe_unused]] static _Thread_local EventLog gpa_test_log;

[[maybe_unused]] static void recording_sink(const GpaEvent *event,
                                            void *sink_context) {
  (void)sink_context;
  if (gpa_test_log.count < GPA_TEST_EVENT_CAPACITY)
    gpa_test_log.events[gpa_test_log.count++] = *event;
}

[[maybe_unused]] static void silent_sink(const GpaEvent *event,
                                         void *sink_context) {
  (void)event;
  (void)sink_context;
}

[[maybe_unused]] static void log_reset(void) { gpa_test_log.count = 0; }

[[maybe_unused]] static const GpaEvent *log_find(GpaEventKind kind) {
  for (size_t index = 0; index < gpa_test_log.count; index++)
    if (gpa_test_log.events[index].kind == kind)
      return &gpa_test_log.events[index];
  return nullptr;
}

[[maybe_unused]] static size_t log_count_of(GpaEventKind kind) {
  size_t total = 0;
  for (size_t index = 0; index < gpa_test_log.count; index++)
    if (gpa_test_log.events[index].kind == kind)
      total++;
  return total;
}

/* ============================================================
   FAULT HANDLER

   The default policy traps on a double free, which would kill the runner.
   Tests that provoke a fault install this instead: it records and recovers,
   exactly as a device handler would.
   ============================================================ */

typedef struct {
  GpaEvent last;
  size_t count;
} FaultRecord;

[[maybe_unused]] static GpaFaultAction
record_and_continue(const GpaEvent *event, void *handler_context) {
  FaultRecord *record = (FaultRecord *)handler_context;
  record->last = *event;
  record->count++;
  return GPA_FAULT_CONTINUE;
}

/* ============================================================
   ALLOCATOR CONSTRUCTION
   ============================================================ */

/* Quiet by default: a passing test should print nothing.

   Inline on purpose. Several tests pass deliberately bad arguments (an
   interior pointer, SIZE_MAX). If the allocator's kind is opaque, gcc -O2
   also analyses the libc branch of each entry point's switch, and rightly
   warns that libc would misbehave there. Inlining makes the kind visible,
   so the dead branch is dropped. Ordinary code never passes compile-time
   constant bad pointers, so this is a test-only concern. */
[[maybe_unused]] static inline Allocator quiet_allocator(void) {
  Allocator allocator = gpa_init(libc_backing());
  gpa_set_sink(allocator, silent_sink, nullptr);
  return allocator;
}

[[maybe_unused]] static inline Allocator recording_allocator(void) {
  Allocator allocator = gpa_init(libc_backing());
  log_reset();
  gpa_set_sink(allocator, recording_sink, nullptr);
  return allocator;
}

/* ============================================================
   ASSERTION SHORTHAND
   ============================================================ */

#define TC_CHECK(result, expression, message)                                  \
  ((result) = tc_combine((result), tc_assert_true((expression), (message))))

#endif /* GPA_TEST_SUPPORT_H */
