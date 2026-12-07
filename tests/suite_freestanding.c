/*
 * suite_freestanding.c — the allocator compiled GPA_FREESTANDING=1.
 *
 * This translation unit configures gpa for a small device — 512-byte regions,
 * static storage for the state, an SRAM backing, static storage throughout —
 * and exercises those paths. It links into the same test binary as the other
 * suites because everything in gpa.h has internal linkage: this TU's copy of
 * the allocator, with its own region size and class table, coexists with the
 * hosted copy in suite_core.c without either being visible to the other.
 *
 * WHAT THIS DOES NOT PROVE
 * ------------------------
 * It runs on the host, so uintptr_t is 64-bit, max_align_t is 16 bytes, and
 * an MMU catches strays that a device would not. Three things go untested
 * until the code runs on real hardware:
 *
 *   - the 32-bit branch of _gpa_hash_region
 *   - layout tables computed against an 8-byte max_align_t
 *   - unaligned access faulting rather than merely being slow
 *
 * tests/qemu_cortex_m covers those. It is a stub and has never been run.
 *
 * The harness itself uses libc for printf and testcracks. That is the
 * harness, not the allocator: tests/freestanding_check.sh proves the
 * allocator alone references no libc symbol.
 */

#define GPA_FREESTANDING 1
#define GPA_REGION_SIZE 512u
#define GPA_MAX_REGIONS 128u
#define GPA_QUARANTINE_SLOT_COUNT 8u
#define GPA_QUARANTINE_LARGE_COUNT 2u

#include "gpa.h"
#include "testcracks.h"

/* The harness's own I/O, kept clear of the allocator. */
#include <stdio.h>
#include <string.h>

/* =========================================================================
 * A device-shaped sink: fixed ring, no formatting, no allocation.
 * ====================================================================== */

enum { DEVICE_LOG_CAPACITY = 32 };

static GpaEvent device_log[DEVICE_LOG_CAPACITY];
static size_t device_log_count;

static void device_sink(const GpaEvent *event, void *sink_context) {
  (void)sink_context;
  if (device_log_count < DEVICE_LOG_CAPACITY)
    device_log[device_log_count++] = *event;
}

static void device_log_reset(void) { device_log_count = 0; }

static const GpaEvent *device_log_find(GpaEventKind kind) {
  for (size_t index = 0; index < device_log_count; index++)
    if (device_log[index].kind == kind)
      return &device_log[index];
  return nullptr;
}

typedef struct {
  GpaEvent last;
  size_t count;
} DeviceFaultRecord;

static GpaFaultAction device_fault(const GpaEvent *event,
                                   void *handler_context) {
  DeviceFaultRecord *record = (DeviceFaultRecord *)handler_context;
  record->last = *event;
  record->count++;
  return GPA_FAULT_CONTINUE; /* latch and carry on, as a device would */
}

/* =========================================================================
 * Static storage, declared as it would be on a device.
 * ====================================================================== */

static uint8_t device_storage[GPA_STATE_BYTES];
alignas(GPA_REGION_SIZE) static uint8_t
    device_heap[GPA_REGION_SIZE * GPA_MAX_REGIONS];
static GpaSramBacking device_sram;

static Allocator device_allocator(void) {
  Allocator allocator = gpa_init_static(
      device_storage, sizeof(device_storage),
      sram_backing(&device_sram, device_heap, sizeof(device_heap)));
  device_log_reset();
  gpa_set_sink(allocator, device_sink, nullptr);
  return allocator;
}

/* =========================================================================
 * Tests
 * ====================================================================== */

static TestResult test_small_region_layout(void) {
  /* A 512-byte region cannot seat a 2048-byte class, so the class count
     shrinks with the granule. Confirm the derived table is coherent. */
  TestResult result = tc_assert_equal_size(
      5, GPA_NUM_SIZE_CLASSES, "512-byte regions derive five size classes");
  result = tc_combine(result, tc_assert_equal_size(256, GPA_LARGEST_CLASS,
                                                   "largest class is 256"));

  bool layouts_fit = true;
  for (unsigned index = 0; index < GPA_NUM_SIZE_CLASSES; index++) {
    size_t end = (size_t)_gpa_class_data_offset(index) +
                 (size_t)_gpa_class_slots(index) * _gpa_class_size(index);
    if (!_gpa_class_slots(index) || end > GPA_REGION_SIZE)
      layouts_fit = false;
  }
  result =
      tc_combine(result, tc_assert_true(layouts_fit,
                                        "every class fits a 512-byte region"));
  return result;
}

static TestResult test_static_init_and_use(void) {
  Allocator allocator = device_allocator();
  TestResult result =
      tc_assert_true(gpa_ok(allocator), "static init succeeds with no libc");

  uint8_t *block = gpa_malloc(allocator, 40, GPA_HERE);
  result = tc_combine(result, tc_assert_not_nil(block, "allocation succeeds"));
  if (block) {
    result = tc_combine(
        result, tc_assert_true(block >= device_heap &&
                                   block < device_heap + sizeof(device_heap),
                               "allocation lands in the device heap"));
    for (int index = 0; index < 40; index++)
      block[index] = (uint8_t)index;

    bool intact = true;
    for (int index = 0; index < 40; index++)
      if (block[index] != (uint8_t)index)
        intact = false;
    result =
        tc_combine(result, tc_assert_true(intact, "written bytes survive"));
    gpa_free(allocator, block);
  }

  result = tc_combine(result, tc_assert_equal_size(0, gpa_live_count(allocator),
                                                   "free returns the block"));
  result = tc_combine(
      result, tc_assert_false(gpa_deinit(&allocator), "teardown clean"));
  return result;
}

static TestResult test_device_fault_recovery(void) {
  Allocator allocator = device_allocator();
  DeviceFaultRecord faults = {0};
  gpa_set_fault_handler(allocator, device_fault, &faults);

  void *block = gpa_malloc(allocator, 32, GPA_HERE);
  gpa_free(allocator, block);
  gpa_free(allocator, block);

  TestResult result =
      tc_assert_equal_size(1, faults.count, "double free is latched");
  result = tc_combine(
      result, tc_assert_equal_int(GPA_EVENT_DOUBLE_FREE, faults.last.kind,
                                  "classified as a double free"));
  result = tc_combine(result, tc_assert_equal_ptr(block, faults.last.pointer,
                                                  "event names the pointer"));

  /* Reaching this line at all is the point: a device recovers and reports
     rather than dying where it stands. */
  result = tc_combine(
      result, tc_assert_true(true, "execution continued past the fault"));
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_device_heap_exhaustion(void) {
  Allocator allocator = device_allocator();

  size_t served = 0;
  while (gpa_malloc(allocator, GPA_LARGEST_CLASS, GPA_HERE))
    served++;

  TestResult result =
      tc_assert_greater_int((int)served, 0, "heap fills before refusing");
  result = tc_combine(
      result,
      tc_assert_true(device_log_find(GPA_EVENT_OUT_OF_MEMORY) != nullptr ||
                         device_log_find(GPA_EVENT_CAPACITY_REACHED) != nullptr,
                     "exhaustion raises an event"));

  gpa_set_sink(allocator, nullptr, nullptr);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_device_multi_region(void) {
  Allocator allocator = device_allocator();

  uint8_t *span = gpa_malloc(allocator, GPA_REGION_SIZE * 4, GPA_HERE);
  TestResult result =
      tc_assert_not_nil(span, "multi-region allocation succeeds");
  if (span) {
    for (size_t index = 0; index < GPA_REGION_SIZE * 4; index++)
      span[index] = 0x42;
    result = tc_combine(
        result, tc_assert_equal_size(0, (uintptr_t)span % GPA_REGION_SIZE,
                                     "run is region-aligned"));
    gpa_free(allocator, span);
  }
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_device_churn(void) {
  Allocator allocator = device_allocator();
  gpa_set_sink(allocator, nullptr, nullptr);

  enum { SLOTS = 24 };
  void *held[SLOTS] = {nullptr};
  uint32_t seed = 7;
  size_t served = 0;

  for (int step = 0; step < 100000; step++) {
    seed = seed * 1103515245u + 12345u;
    size_t index = (seed >> 8) % SLOTS;
    if (held[index]) {
      gpa_free(allocator, held[index]);
      held[index] = nullptr;
    } else {
      size_t size = 1 + ((seed >> 16) % 900);
      held[index] = gpa_malloc(allocator, size, GPA_HERE);
      if (held[index]) {
        _gpa_memset(held[index], 0xC3, size);
        served++;
      }
    }
  }
  for (int index = 0; index < SLOTS; index++)
    gpa_free(allocator, held[index]);

  /* Refusals are expected on a 64 KB heap and are not a failure; what matters
     is that pressure never corrupts the allocator. Counting successes keeps
     the test from passing vacuously if every allocation were refused. */
  TestResult result =
      tc_assert_true(served > 0, "allocations succeed under pressure");
  return tc_combine(result,
                    tc_assert_false(gpa_deinit(&allocator),
                                    "100k cycles under pressure end clean"));
}

static TestResult test_no_libc_in_allocator(void) {
  /* A runtime test cannot prove absence of libc calls; only the link check
     can. This records the expectation and points at the real verification. */
  return tc_skip("proven by tests/freestanding_check.sh, not at runtime");
}

/* =========================================================================
 * Registration
 * ====================================================================== */

static const Test freestanding_tests[] = {
    TC_TEST("small region layout", test_small_region_layout),
    TC_TEST("static init and use", test_static_init_and_use),
    TC_TEST("fault recovery", test_device_fault_recovery),
    TC_TEST("heap exhaustion", test_device_heap_exhaustion),
    TC_TEST("multi-region allocation", test_device_multi_region),
    TC_TEST("churn under pressure", test_device_churn),
    TC_TEST("no libc in the allocator", test_no_libc_in_allocator),
};

static const Suite suites[] = {
    TC_SUITE("Freestanding (512-byte regions, SRAM backing)",
             freestanding_tests),
};

SuiteList gpa_freestanding_suites(void);

SuiteList gpa_freestanding_suites(void) {
  SuiteList list = TC_LIST(suites);
  return list;
}
