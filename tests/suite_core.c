/*
 * suite_core.c — the original gpa suites, ported.
 *
 * These are the tests that shipped with gpa 0.1.0, updated for two API
 * changes and otherwise unchanged in intent:
 *
 *   - gpa_init_log(backing, path) is gone. Diagnostics are structured events
 *     now, so the leak tests assert on GPA_EVENT_LEAK and its fields rather
 *     than on a log file having been written. That is a stronger check: it
 *     verifies the reported size and call site, not merely that something
 *     was recorded.
 *   - Allocator.ctx is now Allocator.state, behind an allocator kind.
 *
 * The white-box tests at the end reach into internals deliberately; they
 * exist to catch layout regressions that a black-box test would miss.
 */

#include "support.h"

typedef struct {
  int x;
  int y;
} Point;

typedef struct {
  char name[32];
  int age;
} Person;

/* Defined in second_tu.c — see that file for why this test exists. */
size_t gpa_second_tu_probe(void);

/* =========================================================================
 * Suite: basics
 * ====================================================================== */

static TestResult test_clean_alloc_free(void) {
  Allocator allocator = quiet_allocator();

  Point *point = gpa_malloc(allocator, sizeof(Point), GPA_HERE);
  TestResult result = tc_assert_not_nil(point, "malloc returns non-null");

  point->x = 10;
  point->y = 20;
  result = tc_combine(result,
                      tc_assert_equal_int(10, point->x, "x written correctly"));
  result = tc_combine(result,
                      tc_assert_equal_int(20, point->y, "y written correctly"));

  gpa_free(allocator, point);
  result = tc_combine(
      result, tc_assert_false(gpa_deinit(&allocator), "no leaks after free"));
  return result;
}

static TestResult test_alloc_array(void) {
  Allocator allocator = quiet_allocator();

  Person *people = gpa_malloc(allocator, sizeof(Person) * 4, GPA_HERE);
  TestResult result = tc_assert_not_nil(people, "array alloc non-null");

  people[0].age = 30;
  people[3].age = 99;
  result = tc_combine(result,
                      tc_assert_equal_int(30, people[0].age, "first element"));
  result = tc_combine(result,
                      tc_assert_equal_int(99, people[3].age, "last element"));

  gpa_free(allocator, people);
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "no leaks"));
  return result;
}

static TestResult test_null_free_is_safe(void) {
  Allocator allocator = quiet_allocator();
  gpa_free(allocator, nullptr); /* must not crash */
  return tc_assert_false(gpa_deinit(&allocator), "null free does not leak");
}

static TestResult test_zero_size_is_freeable(void) {
  Allocator allocator = quiet_allocator();
  void *block = gpa_malloc(allocator, 0, GPA_HERE);
  TestResult result =
      tc_assert_not_nil(block, "malloc(0) returns a unique pointer");
  gpa_free(allocator, block);
  result = tc_combine(result, tc_assert_false(gpa_deinit(&allocator),
                                              "zero-size allocation frees"));
  return result;
}

/* =========================================================================
 * Suite: leak detection
 * ====================================================================== */

static TestResult test_leak_detected(void) {
  Allocator allocator = recording_allocator();

  Point *point = gpa_malloc(allocator, sizeof(Point), GPA_HERE);
  (void)point; /* intentionally not freed */

  bool leaked = gpa_deinit(&allocator);
  TestResult result =
      tc_assert_true(leaked, "unreleased allocation reported as leak");

  const GpaEvent *leak = log_find(GPA_EVENT_LEAK);
  result = tc_combine(result, tc_assert_not_nil(leak, "leak event raised"));
#if GPA_CALL_SITES
  /* Without the call-site table there is nowhere to record the requested
     size, so the event reports the size class instead. */
  if (leak) {
    result =
        tc_combine(result, tc_assert_equal_size(sizeof(Point), leak->size,
                                                "leak reports requested size"));
    result =
        tc_combine(result, tc_assert_not_nil((void *)leak->file,
                                             "leak names the allocating file"));
  }
#endif
  return result;
}

static TestResult test_multiple_leaks(void) {
  Allocator allocator = recording_allocator();

  gpa_malloc(allocator, sizeof(Point), GPA_HERE);
  gpa_malloc(allocator, sizeof(Person), GPA_HERE);
  gpa_malloc(allocator, 128, GPA_HERE);

  TestResult result = tc_assert_equal_size(3, gpa_live_count(allocator),
                                           "three live allocations");
  bool leaked = gpa_deinit(&allocator);
  result = tc_combine(result, tc_assert_true(leaked, "leaks reported"));
  result =
      tc_combine(result, tc_assert_equal_size(3, log_count_of(GPA_EVENT_LEAK),
                                              "one event per leak"));
  return result;
}

static TestResult test_large_leak_detected(void) {
  Allocator allocator = recording_allocator();

  gpa_malloc(allocator, 8192, GPA_HERE); /* above the largest size class */

  bool leaked = gpa_deinit(&allocator);
  TestResult result = tc_assert_true(leaked, "large allocation leak detected");

  const GpaEvent *leak = log_find(GPA_EVENT_LEAK);
  result = tc_combine(result, tc_assert_not_nil(leak, "leak event raised"));
  if (leak)
    result = tc_combine(result,
                        tc_assert_equal_size(0, leak->size_class,
                                             "large leak has no size class"));
  return result;
}

static TestResult test_clean_run_reports_nothing(void) {
  Allocator allocator = recording_allocator();
  void *block = gpa_malloc(allocator, 64, GPA_HERE);
  gpa_free(allocator, block);
  bool leaked = gpa_deinit(&allocator);

  TestResult result = tc_assert_false(leaked, "clean run reports no leak");
  result =
      tc_combine(result, tc_assert_equal_size(0, log_count_of(GPA_EVENT_LEAK),
                                              "no leak events raised"));
  return result;
}

/* =========================================================================
 * Suite: snapshot and check
 * ====================================================================== */

static TestResult test_snapshot_no_leak(void) {
  Allocator allocator = quiet_allocator();

  Point *point = gpa_malloc(allocator, sizeof(Point), GPA_HERE);
  GpaSnapshot mark = gpa_snapshot(allocator);

  bool leaked = gpa_check(allocator, mark);
  TestResult result =
      tc_assert_false(leaked, "no allocations after snapshot means no leak");

  gpa_free(allocator, point);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_snapshot_catches_leak(void) {
  Allocator allocator = quiet_allocator();

  GpaSnapshot mark = gpa_snapshot(allocator);
  gpa_malloc(allocator, sizeof(Point),
             GPA_HERE); /* leaked after the snapshot */

  TestResult result =
      tc_assert_true(gpa_check(allocator, mark), "check catches the leak");
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_snapshot_brackets_clean_block(void) {
  Allocator allocator = quiet_allocator();

  GpaSnapshot mark = gpa_snapshot(allocator);
  void *first = gpa_malloc(allocator, 32, GPA_HERE);
  void *second = gpa_malloc(allocator, 64, GPA_HERE);
  gpa_free(allocator, first);
  gpa_free(allocator, second);

  TestResult result = tc_assert_false(gpa_check(allocator, mark),
                                      "balanced block leaves no residue");
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_snapshot_tracks_bytes(void) {
#if !GPA_CALL_SITES
  return tc_skip("byte accounting needs GPA_CALL_SITES to record sizes");
#else
  Allocator allocator = quiet_allocator();

  GpaSnapshot mark = gpa_snapshot(allocator);
  TestResult result =
      tc_assert_equal_size(0, mark.live_bytes, "fresh snapshot has no bytes");

  void *block = gpa_malloc(allocator, 100, GPA_HERE);
  GpaSnapshot later = gpa_snapshot(allocator);
  result = tc_combine(result,
                      tc_assert_equal_size(100, later.live_bytes,
                                           "snapshot records requested bytes"));

  gpa_free(allocator, block);
  gpa_deinit(&allocator);
  return result;
#endif
}

/* =========================================================================
 * Suite: realloc
 * ====================================================================== */

static TestResult test_realloc_grows(void) {
  Allocator allocator = quiet_allocator();

  uint8_t *block = gpa_malloc(allocator, 16, GPA_HERE);
  if (!block) { /* stop: the writes below would crash */
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }
  for (int index = 0; index < 16; index++)
    block[index] = (uint8_t)index;

  block = gpa_realloc(allocator, block, 1000, GPA_HERE);
  TestResult result = tc_assert_not_nil(block, "realloc returns non-null");

  bool preserved = true;
  for (int index = 0; index < 16; index++)
    if (block[index] != (uint8_t)index)
      preserved = false;
  result = tc_combine(result,
                      tc_assert_true(preserved, "contents survive the growth"));

  gpa_free(allocator, block);
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "no leaks"));
  return result;
}

static TestResult test_realloc_null_acts_as_malloc(void) {
  Allocator allocator = quiet_allocator();

  void *block = gpa_realloc(allocator, nullptr, 64, GPA_HERE);
  TestResult result = tc_assert_not_nil(block, "realloc(null) allocates");
  result = tc_combine(result, tc_assert_equal_size(1, gpa_live_count(allocator),
                                                   "one live allocation"));

  gpa_free(allocator, block);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_realloc_zero_acts_as_free(void) {
  Allocator allocator = quiet_allocator();

  void *block = gpa_malloc(allocator, 64, GPA_HERE);
  void *result_pointer = gpa_realloc(allocator, block, 0, GPA_HERE);

  TestResult result =
      tc_assert_nil(result_pointer, "realloc to zero returns null");
  result = tc_combine(result, tc_assert_equal_size(0, gpa_live_count(allocator),
                                                   "allocation was freed"));
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "no leaks"));
  return result;
}

static TestResult test_realloc_crosses_into_large(void) {
  Allocator allocator = quiet_allocator();

  uint8_t *block = gpa_malloc(allocator, 32, GPA_HERE);
  if (!block) { /* stop: the writes below would crash */
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }
  for (int index = 0; index < 32; index++)
    block[index] = (uint8_t)(index + 1);

  block = gpa_realloc(allocator, block, 40000, GPA_HERE);
  TestResult result =
      tc_assert_not_nil(block, "realloc into the large path succeeds");

  bool preserved = true;
  for (int index = 0; index < 32; index++)
    if (block[index] != (uint8_t)(index + 1))
      preserved = false;
  result = tc_combine(result,
                      tc_assert_true(preserved, "contents cross the boundary"));

  block = gpa_realloc(allocator, block, 24, GPA_HERE);
  preserved = true;
  for (int index = 0; index < 24; index++)
    if (block[index] != (uint8_t)(index + 1))
      preserved = false;
  result = tc_combine(result,
                      tc_assert_true(preserved, "contents survive shrinking"));

  gpa_free(allocator, block);
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "no leaks"));
  return result;
}

/* =========================================================================
 * Suite: large allocations
 * ====================================================================== */

static TestResult test_large_alloc_free(void) {
  Allocator allocator = quiet_allocator();

  size_t size = GPA_LARGEST_CLASS * 4;
  uint8_t *block = gpa_malloc(allocator, size, GPA_HERE);
  TestResult result = tc_assert_not_nil(block, "large alloc non-null");

  memset(block, 0xAB, size);
  bool intact = true;
  for (size_t index = 0; index < size; index++)
    if (block[index] != 0xAB)
      intact = false;
  result =
      tc_combine(result, tc_assert_true(intact, "full write survives intact"));

  gpa_free(allocator, block);
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "no leaks"));
  return result;
}

static TestResult test_large_is_region_aligned(void) {
  Allocator allocator = quiet_allocator();

  void *block = gpa_malloc(allocator, GPA_REGION_SIZE * 3, GPA_HERE);
  TestResult result = tc_assert_not_nil(block, "multi-region alloc non-null");
  result = tc_combine(
      result, tc_assert_equal_size(0, (uintptr_t)block % GPA_REGION_SIZE,
                                   "large allocations are region-aligned"));

  gpa_free(allocator, block);
  gpa_deinit(&allocator);
  return result;
}

/* =========================================================================
 * Suite: inspection
 * ====================================================================== */

static TestResult test_live_count_tracks_allocs(void) {
  Allocator allocator = quiet_allocator();

  TestResult result =
      tc_assert_equal_size(0, gpa_live_count(allocator), "starts empty");

  void *first = gpa_malloc(allocator, 32, GPA_HERE);
  void *second = gpa_malloc(allocator, 64, GPA_HERE);
  result = tc_combine(
      result, tc_assert_equal_size(2, gpa_live_count(allocator), "two live"));

  gpa_free(allocator, first);
  result = tc_combine(result, tc_assert_equal_size(1, gpa_live_count(allocator),
                                                   "one live after a free"));

  gpa_free(allocator, second);
  result = tc_combine(result, tc_assert_equal_size(0, gpa_live_count(allocator),
                                                   "empty again"));
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_dump_runs_without_crash(void) {
  Allocator allocator = recording_allocator();

  void *first = gpa_malloc(allocator, 32, GPA_HERE);
  void *second = gpa_malloc(allocator, 9000, GPA_HERE);
  gpa_dump(allocator);

  TestResult result =
      tc_assert_equal_size(2, log_count_of(GPA_EVENT_LIVE),
                           "dump reports one event per live allocation");

  gpa_free(allocator, first);
  gpa_free(allocator, second);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_stats_track_peak(void) {
#if !GPA_CALL_SITES
  return tc_skip("byte accounting needs GPA_CALL_SITES");
#else
  Allocator allocator = quiet_allocator();

  void *first = gpa_malloc(allocator, 100, GPA_HERE);
  void *second = gpa_malloc(allocator, 200, GPA_HERE);
  gpa_free(allocator, first);
  gpa_free(allocator, second);

  GpaStats stats = gpa_stats(allocator);
  TestResult result =
      tc_assert_equal_size(300, stats.peak_bytes, "peak bytes retained");
  result = tc_combine(
      result, tc_assert_equal_size(2, stats.peak_count, "peak count retained"));
  result =
      tc_combine(result, tc_assert_equal_size(0, stats.live_bytes,
                                              "live bytes return to zero"));
  result = tc_combine(
      result, tc_assert_equal_size(stats.total_allocations, stats.total_frees,
                                   "allocations and frees balance"));
  gpa_deinit(&allocator);
  return result;
#endif
}

/* =========================================================================
 * Suite: libc_allocator swap
 * ====================================================================== */

static TestResult test_libc_allocator_basic(void) {
  Allocator allocator = libc_allocator();

  int *value = gpa_malloc(allocator, sizeof(int), GPA_HERE);
  if (!value) /* stop here: the write below would crash */
    return tc_fail("libc malloc returned null");

  *value = 42;
  TestResult result = tc_assert_equal_int(42, *value, "value written");

  gpa_free(allocator, value);
  return result;
}

static TestResult test_libc_allocator_debug_noop(void) {
  Allocator allocator = libc_allocator();

  GpaSnapshot mark = gpa_snapshot(allocator);
  TestResult result =
      tc_assert_equal_size(0, mark.live_count, "snapshot is inert");
  result = tc_combine(
      result, tc_assert_false(gpa_check(allocator, mark), "check is inert"));
  result = tc_combine(result, tc_assert_equal_size(0, gpa_live_count(allocator),
                                                   "live_count is inert"));
  gpa_dump(allocator); /* must not crash */
  return result;
}

static TestResult test_swap_agrees_on_zero_size(void) {
  Allocator debug = quiet_allocator();
  Allocator release = libc_allocator();

  void *from_debug = gpa_malloc(debug, 0, GPA_HERE);
  void *from_release = gpa_malloc(release, 0, GPA_HERE);

  /* Debug and release must agree, or a null check behaves differently
     between builds — precisely what the swap promises not to do. */
  TestResult result =
      tc_assert_equal_int(from_debug != nullptr, from_release != nullptr,
                          "both allocators agree on malloc(0)");

  gpa_free(debug, from_debug);
  gpa_free(release, from_release);
  gpa_deinit(&debug);
  return result;
}

/* =========================================================================
 * Suite: linkage
 * ====================================================================== */

static TestResult test_multi_tu_link(void) {
  size_t probe = gpa_second_tu_probe();
  return tc_assert_equal_size(0, probe,
                              "second translation unit links and runs clean");
}

/* =========================================================================
 * Suite: robustness (white-box)
 * ====================================================================== */

static TestResult test_fill_region_keeps_bitmap(void) {
  Allocator allocator = quiet_allocator();

  /* Fill an entire region's worth of the smallest class and write every byte
     of every slot. The in-page bitmaps sit in front of the slots, so a
     layout error would let these writes corrupt them. */
  size_t slots = _gpa_class_slots(0);
  size_t size_class = _gpa_class_size(0);

  void **blocks = calloc(slots, sizeof(void *));
  TestResult result = tc_assert_not_nil(blocks, "harness allocation");
  if (!blocks) {
    gpa_deinit(&allocator);
    return result;
  }

  for (size_t index = 0; index < slots; index++) {
    blocks[index] = gpa_malloc(allocator, size_class, GPA_HERE);
    if (blocks[index])
      memset(blocks[index], 0xFF, size_class);
  }

  GpaState *state = allocator.state;
  uint32_t record_index = _gpa_map_find(state, _gpa_region_base(blocks[0]));
  result = tc_combine(
      result, tc_assert_true(record_index != GPA_NONE, "owning record found"));
  if (record_index != GPA_NONE) {
    const GpaRecord *record = &state->records[record_index];
    size_t marked = 0;
    for (size_t slot = 0; slot < slots; slot++)
      marked += _bit_get(_gpa_used_bits(record->base), slot);
    result = tc_combine(
        result,
        tc_assert_equal_size(slots, marked, "used bitmap survives the writes"));
    result = tc_combine(result,
                        tc_assert_equal_size(slots, record->slots.used_count,
                                             "record agrees with the bitmap"));
  }

  for (size_t index = 0; index < slots; index++)
    gpa_free(allocator, blocks[index]);
  free(blocks);

  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "no leaks"));
  return result;
}

static TestResult test_region_layout_is_sound(void) {
  /* Every class must place its slots clear of the bitmaps and the call-site
     table at the region base, and keep the last slot inside the region. */
  Allocator allocator = quiet_allocator();
  GpaState *state = allocator.state;
  TestResult result = tc_pass();

  for (uint16_t index = 0; index < GPA_NUM_SIZE_CLASSES; index++) {
    void *block = gpa_malloc(allocator, _gpa_class_size(index), GPA_HERE);
    result = tc_combine(result,
                        tc_assert_not_nil(block, "class allocation non-null"));
    if (!block)
      continue;

    uint32_t record_index = _gpa_map_find(state, _gpa_region_base(block));
    result = tc_combine(result, tc_assert_true(record_index != GPA_NONE,
                                               "region record found"));
    if (record_index != GPA_NONE)
      result = tc_combine(
          result,
          tc_assert_equal_size(
              0, (uintptr_t)state->records[record_index].base % GPA_REGION_SIZE,
              "record base sits on a region boundary"));

    result = tc_combine(
        result, tc_assert_equal_size(0, (uintptr_t)block % GPA_ALIGNMENT,
                                     "slot meets max_align_t"));

    size_t end = (size_t)_gpa_class_data_offset(index) +
                 (size_t)_gpa_class_slots(index) * _gpa_class_size(index);
    result = tc_combine(result,
                        tc_assert_less_or_equal_int((int)end, GPA_REGION_SIZE,
                                                    "last slot stays inside"));
    gpa_free(allocator, block);
  }

  gpa_deinit(&allocator);
  return result;
}

static TestResult test_size_class_boundary(void) {
  TestResult result = tc_assert_equal_int(GPA_NUM_SIZE_CLASSES - 1,
                                          _gpa_class_index(GPA_LARGEST_CLASS),
                                          "largest class serves its own size");
  result = tc_combine(
      result, tc_assert_equal_int(-1, _gpa_class_index(GPA_LARGEST_CLASS + 1),
                                  "one byte over goes to the large path"));

  /* Class 8 is deliberately absent: an 8-byte stride cannot meet the
     alignment the standard requires of malloc. */
  result =
      tc_combine(result, tc_assert_equal_int(16, _gpa_class_size(0),
                                             "smallest class is 16, not 8"));
  return result;
}

static TestResult test_every_size_is_aligned(void) {
  Allocator allocator = quiet_allocator();
  bool aligned = true;

  for (size_t size = 1; size <= GPA_REGION_SIZE; size++) {
    void *block = gpa_malloc(allocator, size, GPA_HERE);
    if (block && (uintptr_t)block % GPA_ALIGNMENT != 0)
      aligned = false;
    gpa_free(allocator, block);
  }

  TestResult result =
      tc_assert_true(aligned, "every size returns an aligned pointer");
  gpa_deinit(&allocator);
  return result;
}

/* =========================================================================
 * Registration
 * ====================================================================== */

static const Test basics_tests[] = {
    TC_TEST("clean alloc and free", test_clean_alloc_free),
    TC_TEST("array allocation", test_alloc_array),
    TC_TEST("null free is safe", test_null_free_is_safe),
    TC_TEST("zero size is freeable", test_zero_size_is_freeable),
};

static const Test leaks_tests[] = {
    TC_TEST("single leak detected", test_leak_detected),
    TC_TEST("multiple leaks counted", test_multiple_leaks),
    TC_TEST("large leak detected", test_large_leak_detected),
    TC_TEST("clean run reports nothing", test_clean_run_reports_nothing),
};

static const Test snapshots_tests[] = {
    TC_TEST("no leak after snapshot", test_snapshot_no_leak),
    TC_TEST("catches a leak", test_snapshot_catches_leak),
    TC_TEST("brackets a clean block", test_snapshot_brackets_clean_block),
    TC_TEST("tracks bytes", test_snapshot_tracks_bytes),
};

static const Test reallocs_tests[] = {
    TC_TEST("grows and preserves data", test_realloc_grows),
    TC_TEST("null acts as malloc", test_realloc_null_acts_as_malloc),
    TC_TEST("zero acts as free", test_realloc_zero_acts_as_free),
    TC_TEST("crosses into the large path", test_realloc_crosses_into_large),
};

static const Test large_tests[] = {
    TC_TEST("large alloc and free", test_large_alloc_free),
    TC_TEST("region aligned", test_large_is_region_aligned),
};

static const Test inspection_tests[] = {
    TC_TEST("live_count tracks allocations", test_live_count_tracks_allocs),
    TC_TEST("dump reports live allocations", test_dump_runs_without_crash),
    TC_TEST("stats track peak", test_stats_track_peak),
};

static const Test swap_tests[] = {
    TC_TEST("basic malloc and free", test_libc_allocator_basic),
    TC_TEST("debug functions are no-ops", test_libc_allocator_debug_noop),
    TC_TEST("agrees on malloc(0)", test_swap_agrees_on_zero_size),
};

static const Test linkage_tests[] = {
    TC_TEST("multi-TU include links and runs", test_multi_tu_link),
};

static const Test robustness_tests[] = {
    TC_TEST("full region write leaves bitmap intact",
            test_fill_region_keeps_bitmap),
    TC_TEST("region layout is sound", test_region_layout_is_sound),
    TC_TEST("size class boundary", test_size_class_boundary),
    TC_TEST("every size is aligned", test_every_size_is_aligned),
};

static const Suite suites[] = {
    TC_SUITE("Basics", basics_tests),
    TC_SUITE("Leak Detection", leaks_tests),
    TC_SUITE("Snapshot", snapshots_tests),
    TC_SUITE("Realloc", reallocs_tests),
    TC_SUITE("Large Allocations", large_tests),
    TC_SUITE("Inspection", inspection_tests),
    TC_SUITE("libc_allocator Swap", swap_tests),
    TC_SUITE("Linkage", linkage_tests),
    TC_SUITE("Robustness", robustness_tests),
};

SuiteList gpa_core_suites(void);

SuiteList gpa_core_suites(void) {
  SuiteList list = TC_LIST(suites);
  return list;
}
