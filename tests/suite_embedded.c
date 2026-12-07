/*
 * suite_embedded.c — the eight changes that made gpa run on bare metal.
 *
 * One suite per numbered change, in the order they were made. These run on
 * the host: they exercise the freestanding code paths (table, events, faults,

 * SRAM backing) but with a 64-bit uintptr_t and an MMU underneath. What they
 * cannot cover is target behaviour — 32-bit pointers, 8-byte max_align_t,
 * faulting unaligned access. That gap is tests/qemu_cortex_m, which is a stub
 * and has never been run.
 */

#include "support.h"

#if GPA_POSIX
#include <pthread.h>
#endif

/* =========================================================================
 * 1. Fixed-capacity table — no libc heap in the allocation path
 * ====================================================================== */

static TestResult test_static_storage_serves_allocations(void) {
  static uint8_t storage[GPA_STATE_BYTES];
  alignas(GPA_REGION_SIZE) static uint8_t heap[GPA_REGION_SIZE * 32];
  static GpaSramBacking sram;

  Allocator allocator = gpa_init_static(
      storage, sizeof(storage), sram_backing(&sram, heap, sizeof(heap)));
  gpa_set_sink(allocator, silent_sink, nullptr);

  TestResult result =
      tc_assert_true(gpa_ok(allocator), "static init needs no malloc");

  void *held[64];
  size_t taken = 0;
  for (size_t index = 0; index < 64; index++) {
    held[index] = gpa_malloc(allocator, 64, GPA_HERE);
    if (held[index])
      taken++;
  }
  result = tc_combine(
      result, tc_assert_greater_int((int)taken, 0,
                                    "static storage serves allocations"));

  bool inside_heap = true;
  for (size_t index = 0; index < taken; index++)
    if ((uint8_t *)held[index] < heap ||
        (uint8_t *)held[index] >= heap + sizeof(heap))
      inside_heap = false;
  result = tc_combine(
      result,
      tc_assert_true(inside_heap, "allocations land in the supplied block"));

  for (size_t index = 0; index < 64; index++)
    gpa_free(allocator, held[index]);
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "ends clean"));
  return result;
}

static TestResult test_table_reports_usage(void) {
  Allocator allocator = quiet_allocator();
  void *small = gpa_malloc(allocator, 64, GPA_HERE);
  void *large = gpa_malloc(allocator, GPA_REGION_SIZE * 2, GPA_HERE);

  GpaStats stats = gpa_stats(allocator);
  TestResult result = tc_assert_equal_size(
      2, stats.records_live, "one record per slot region and large allocation");
  result = tc_combine(result, tc_assert_equal_size(GPA_MAX_REGIONS,
                                                   stats.records_capacity,
                                                   "capacity is the ceiling"));
  gpa_free(allocator, small);
  gpa_free(allocator, large);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_map_survives_removal(void) {
  /* Backward-shift deletion is the subtle part of the map. Fill it to its
     design load, remove every third entry, and check every lookup: a wrong
     shift strands an entry behind an empty slot, where lookups stop. */
  Allocator allocator = quiet_allocator();
  GpaState *state = allocator.state;
  const uint32_t entries = GPA_MAX_REGIONS;

  bool inserted = true;
  for (uint32_t index = 1; index <= entries; index++)
    inserted &=
        _gpa_map_insert(state, (uintptr_t)index * GPA_REGION_SIZE, index);
  for (uint32_t index = 1; index <= entries; index += 3)
    _gpa_map_remove(state, (uintptr_t)index * GPA_REGION_SIZE);

  size_t wrong = 0;
  for (uint32_t index = 1; index <= entries; index++) {
    bool removed = (index - 1u) % 3u == 0u;
    uint32_t found = _gpa_map_find(state, (uintptr_t)index * GPA_REGION_SIZE);
    if (found != (removed ? GPA_NONE : index))
      wrong++;
  }

  for (uint32_t index = 1; index <= entries; index++)
    _gpa_map_remove(state, (uintptr_t)index * GPA_REGION_SIZE);
  size_t left = 0;
  for (size_t position = 0; position < GPA_MAP_CAPACITY; position++)
    left += state->map[position].base != 0;

  TestResult result = tc_assert_true(inserted, "map accepts its full load");
  result = tc_combine(result,
                      tc_assert_equal_size(0, wrong, "every lookup is right"));
  result = tc_combine(result,
                      tc_assert_equal_size(0, left, "removing all empties it"));
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_exhaustion_refuses_gracefully(void) {
  static uint8_t storage[GPA_STATE_BYTES];
  alignas(GPA_REGION_SIZE) static uint8_t heap[GPA_REGION_SIZE * 8];
  static GpaSramBacking sram;

  Allocator allocator = gpa_init_static(
      storage, sizeof(storage), sram_backing(&sram, heap, sizeof(heap)));
  log_reset();
  gpa_set_sink(allocator, recording_sink, nullptr);

  size_t served = 0;
  for (size_t attempt = 0; attempt < 20000; attempt++)
    if (gpa_malloc(allocator, GPA_LARGEST_CLASS, GPA_HERE))
      served++;

  /* The point is that it refuses rather than traps or overruns. */
  TestResult result =
      tc_assert_greater_int((int)served, 0, "serves until the block is full");
  result = tc_combine(
      result,
      tc_assert_true(log_find(GPA_EVENT_OUT_OF_MEMORY) != nullptr ||
                         log_find(GPA_EVENT_CAPACITY_REACHED) != nullptr,
                     "exhaustion raises an event"));

  gpa_set_sink(allocator, silent_sink, nullptr);
  gpa_deinit(&allocator);
  return result;
}

/* =========================================================================
 * 2. Structured events
 * ====================================================================== */

static TestResult test_event_carries_fields_not_text(void) {
#if !GPA_CALL_SITES
  return tc_skip("event size and call site need GPA_CALL_SITES");
#else
  Allocator allocator = recording_allocator();
  void *leaked = gpa_malloc(allocator, 40, GPA_HERE);
  (void)leaked;
  gpa_deinit(&allocator);

  const GpaEvent *leak = log_find(GPA_EVENT_LEAK);
  TestResult result = tc_assert_not_nil(leak, "leak event raised");
  if (!leak)
    return result;

  result = tc_combine(
      result,
      tc_assert_equal_size(40, leak->size, "requested size, not class size"));
  result = tc_combine(result,
                      tc_assert_equal_size(64, leak->size_class,
                                           "class size reported separately"));
  result = tc_combine(result,
                      tc_assert_not_nil((void *)leak->file, "file recorded"));
  result = tc_combine(
      result, tc_assert_greater_int((int)leak->line, 0, "line recorded"));
  return result;
#endif
}

static TestResult test_hosted_renderer(void) {
  GpaEvent event = {.kind = GPA_EVENT_LEAK,
                    .pointer = (void *)0x1234,
                    .size = 48,
                    .size_class = 64,
                    .slot = 3,
                    .file = "server.c",
                    .line = 212};
  char line[256];
  int written = gpa_format_event(&event, line, sizeof(line));

  TestResult result =
      tc_assert_greater_int(written, 0, "renderer produces output");
  result = tc_combine(result,
                      tc_assert_not_nil(strstr(line, "server.c:212"),
                                        "rendered text names the call site"));
  result =
      tc_combine(result, tc_assert_not_nil(strstr(line, "48 byte"),
                                           "rendered text names the size"));
  return result;
}

static TestResult test_null_sink_is_silent(void) {
  Allocator allocator = gpa_init(libc_backing());
  gpa_set_sink(allocator, nullptr, nullptr);
  gpa_malloc(allocator, 32, GPA_HERE); /* leaks, and must print nothing */

  /* Freestanding builds have no default sink; events are simply dropped. */
  return tc_assert_true(gpa_deinit(&allocator),
                        "a null sink drops events without failing");
}

/* =========================================================================
 * 3. Fault policy
 * ====================================================================== */

static TestResult test_handler_can_continue(void) {
  Allocator allocator = quiet_allocator();
  FaultRecord faults = {0};
  gpa_set_fault_handler(allocator, record_and_continue, &faults);

  void *block = gpa_malloc(allocator, 32, GPA_HERE);
  gpa_free(allocator, block);
  gpa_free(allocator, block); /* the default policy would trap here */

  TestResult result =
      tc_assert_equal_size(1, faults.count, "double free reached the handler");
  result = tc_combine(
      result, tc_assert_equal_int(GPA_EVENT_DOUBLE_FREE, faults.last.kind,
                                  "classified as a double free"));
  result = tc_combine(result, tc_assert_equal_ptr(block, faults.last.pointer,
                                                  "event names the pointer"));
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_interior_free_is_rejected(void) {
  Allocator allocator = quiet_allocator();
  FaultRecord faults = {0};
  gpa_set_fault_handler(allocator, record_and_continue, &faults);

  uint8_t *block = gpa_malloc(allocator, 64, GPA_HERE);
  if (!block) { /* stop: the writes below would crash */
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }
  /* The debug driver directly: this tests its rejection path, and calling
     it keeps sanitizer builds (which inline differently) from analysing the
     libc branch of gpa_free with an interior pointer. */
  _gpa_free(allocator.state, block + 8);

  TestResult result =
      tc_assert_equal_int(GPA_EVENT_INTERIOR_FREE, faults.last.kind,
                          "interior free is classified correctly");
  result =
      tc_combine(result, tc_assert_equal_ptr(block, faults.last.base_pointer,
                                             "event names the true base"));
  result = tc_combine(result, tc_assert_equal_size(1, gpa_live_count(allocator),
                                                   "allocation stays live"));

  gpa_free(allocator, block);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_foreign_free_is_reported(void) {
  Allocator allocator = quiet_allocator();
  FaultRecord faults = {0};
  gpa_set_fault_handler(allocator, record_and_continue, &faults);

  void *foreign = malloc(64);
  gpa_free(allocator, foreign);

  TestResult result =
      tc_assert_equal_int(GPA_EVENT_UNKNOWN_FREE, faults.last.kind,
                          "a pointer gpa never issued is reported");
  free(foreign);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_large_double_free_is_caught(void) {
  Allocator allocator = quiet_allocator();
  FaultRecord faults = {0};
  gpa_set_fault_handler(allocator, record_and_continue, &faults);

  void *block = gpa_malloc(allocator, GPA_REGION_SIZE * 2, GPA_HERE);
  gpa_free(allocator, block);
  gpa_free(allocator, block);

  TestResult result = tc_assert_equal_size(1, faults.count,
                                           "large double free reaches handler");
#if GPA_QUARANTINE
  /* Quarantine holds the region, so the second free is recognisable as a
     double free rather than as an unknown pointer. */
  result = tc_combine(
      result, tc_assert_equal_int(GPA_EVENT_DOUBLE_FREE, faults.last.kind,
                                  "classified as a double free"));
#endif
  gpa_deinit(&allocator);
  return result;
}

/* =========================================================================
 * 4. Feature switches
 * ====================================================================== */

static TestResult test_footprint_ceilings(void) {
  /* If these creep upward, the embedded story degrades quietly. The matrix
     script reports the same numbers per configuration. */
  TestResult result = tc_assert_less_or_equal_int(
      (int)sizeof(GpaRecord), 48, "a region record stays small");

  bool layouts_fit = true;
  for (unsigned index = 0; index < GPA_NUM_SIZE_CLASSES; index++) {
    size_t end = (size_t)_gpa_class_data_offset(index) +
                 (size_t)_gpa_class_slots(index) * _gpa_class_size(index);
    if (!_gpa_class_slots(index) || end > GPA_REGION_SIZE)
      layouts_fit = false;
  }
  result =
      tc_combine(result, tc_assert_true(layouts_fit,
                                        "every class layout fits its region"));
  return result;
}

static TestResult test_poison_and_quarantine(void) {
#if !GPA_POISON
  return tc_skip("built with GPA_POISON=0");
#else
  Allocator allocator = quiet_allocator();
  uint8_t *block = gpa_malloc(allocator, 64, GPA_HERE);
  if (!block) { /* stop: the writes below would crash */
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }
  memset(block, 0x77, 64);
  gpa_free(allocator, block);

  bool poisoned = true;
  for (size_t index = 0; index < 64; index++)
    if (block[index] != GPA_POISON_BYTE)
      poisoned = false;
  TestResult result = tc_assert_true(poisoned, "freed memory is poisoned");

#if GPA_QUARANTINE
  bool reused = false;
  for (int attempt = 0; attempt < 16; attempt++)
    if (gpa_malloc(allocator, 64, GPA_HERE) == block)
      reused = true;
  result =
      tc_combine(result, tc_assert_false(reused, "quarantine delays reuse"));
#endif
  gpa_deinit(&allocator);
  return result;
#endif
}

/* =========================================================================
 * 5. Region abstraction and the SRAM backing
 * ====================================================================== */

static TestResult test_sram_serves_contiguous_runs(void) {
  static uint8_t storage[GPA_STATE_BYTES];
  alignas(GPA_REGION_SIZE) static uint8_t heap[GPA_REGION_SIZE * 40];
  static GpaSramBacking sram;

  Allocator allocator = gpa_init_static(
      storage, sizeof(storage), sram_backing(&sram, heap, sizeof(heap)));
  gpa_set_sink(allocator, silent_sink, nullptr);

  uint8_t *spanning = gpa_malloc(allocator, GPA_REGION_SIZE * 3, GPA_HERE);
  TestResult result =
      tc_assert_not_nil(spanning, "multi-region allocation succeeds");
  if (spanning) {
    memset(spanning, 0x5A, GPA_REGION_SIZE * 3);
    result = tc_combine(
        result, tc_assert_equal_size(0, (uintptr_t)spanning % GPA_REGION_SIZE,
                                     "run is region-aligned"));
    result =
        tc_combine(result, tc_assert_true(spanning >= heap &&
                                              spanning + GPA_REGION_SIZE * 3 <=
                                                  heap + sizeof(heap),
                                          "run stays inside the SRAM block"));
    gpa_free(allocator, spanning);
  }

  /* Freeing must return the run, or the pool fragments permanently. */
  void *again = gpa_malloc(allocator, GPA_REGION_SIZE * 3, GPA_HERE);
  result = tc_combine(result,
                      tc_assert_not_nil(again, "freed regions return to pool"));
  gpa_free(allocator, again);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_regions_are_reclaimed(void) {
  Allocator allocator = quiet_allocator();
  enum { COUNT = 3000 };
  static void *blocks[COUNT];

  for (int index = 0; index < COUNT; index++)
    blocks[index] = gpa_malloc(allocator, 128, GPA_HERE);
  size_t peak = gpa_stats(allocator).regions_held;

  for (int index = 0; index < COUNT; index++)
    gpa_free(allocator, blocks[index]);
  size_t settled = gpa_stats(allocator).regions_held;

  TestResult result = tc_assert_less_int(
      (int)settled, (int)peak / 4, "emptied regions go back to the backing");
  gpa_deinit(&allocator);
  return result;
}

/* =========================================================================
 * 6/7. Integer discipline and static construction
 * ====================================================================== */

static TestResult test_layout_is_compile_time_constant(void) {
  /* A constant initialiser proves the layout is compile-time: GPA_SLOTS_FOR
     folds to a constant, and _gpa_class_slots agrees with it. That is what
     lets a static allocator skip init-time computation entirely. */
  static const uint16_t expected_slots = GPA_SLOTS_FOR(16u);
  TestResult result =
      tc_assert_equal_size(expected_slots, _gpa_class_slots(0),
                           "slot counts are compile-time constants");
  result =
      tc_combine(result, tc_assert_greater_int(expected_slots, 0,
                                               "smallest class seats slots"));
  result = tc_combine(result, tc_assert_less_or_equal_int(
                                  (int)GPA_SLOTS_FOR(16u), UINT16_MAX,
                                  "slot counts fit their 16-bit field"));
  return result;
}

static TestResult test_failed_init_is_survivable(void) {
  /* Storage too small to hold GpaState must fail cleanly, not crash. */
  static uint8_t too_small[16];
  Allocator broken =
      gpa_init_static(too_small, sizeof(too_small), libc_backing());

  TestResult result =
      tc_assert_false(gpa_ok(broken), "gpa_ok reports the failure");
  result = tc_combine(result, tc_assert_nil(gpa_malloc(broken, 16, GPA_HERE),
                                            "malloc returns null"));
  gpa_free(broken, nullptr); /* must not crash */
  result = tc_combine(
      result, tc_assert_false(gpa_deinit(&broken), "deinit is harmless"));
  return result;
}

/* =========================================================================
 * 8. Share nothing: one allocator per thread, no locks
 *
 * Run the suite under -fsanitize=thread (make sanitize) to prove it: each
 * worker owns its allocator and writes only its own report.
 * ====================================================================== */

enum { SHARE_NOTHING_WORKERS = 8, SHARE_NOTHING_STEPS = 20000 };

typedef struct {
  size_t allocations;
  bool started;
  bool clean;
} WorkerReport;

#if GPA_POSIX
static void *share_nothing_worker(void *argument) {
  WorkerReport *report = (WorkerReport *)argument;
  Allocator allocator = quiet_allocator(); /* this thread's own */
  for (int step = 0; step < SHARE_NOTHING_STEPS; step++) {
    size_t size = 1 + (size_t)(step % 3000);
    void *block = gpa_malloc(allocator, size, GPA_HERE);
    if (!block)
      continue;
    memset(block, 0x5A, size);
    gpa_free(allocator, block);
    report->allocations++;
  }
  report->clean = !gpa_deinit(&allocator);
  return nullptr;
}
#endif

static TestResult test_one_allocator_per_thread(void) {
#if !GPA_POSIX
  return tc_skip("needs POSIX threads");
#else
  pthread_t threads[SHARE_NOTHING_WORKERS];
  WorkerReport reports[SHARE_NOTHING_WORKERS] = {0};

  for (int index = 0; index < SHARE_NOTHING_WORKERS; index++)
    reports[index].started =
        pthread_create(&threads[index], nullptr, share_nothing_worker,
                       &reports[index]) == 0;
  for (int index = 0; index < SHARE_NOTHING_WORKERS; index++)
    if (reports[index].started)
      pthread_join(threads[index], nullptr);

  TestResult result = tc_pass();
  for (int index = 0; index < SHARE_NOTHING_WORKERS; index++) {
    result = tc_combine(result, tc_assert_true(reports[index].started,
                                               "worker thread started"));
    result =
        tc_combine(result, tc_assert_equal_size(SHARE_NOTHING_STEPS,
                                                reports[index].allocations,
                                                "every allocation succeeded"));
    result = tc_combine(
        result, tc_assert_true(reports[index].clean, "worker ends clean"));
  }
  return result;
#endif
}

/* =========================================================================
 * 9. Pure core: decide, apply, drive
 *
 * The classifier is a pure function, so it is tested with plain values and
 * no faults. Apply returns effects instead of performing them, so a test can
 * inspect what the backing would be asked to do.
 * ====================================================================== */

static bool stats_equal(GpaStats first, GpaStats second) {
  return first.live_count == second.live_count &&
         first.live_bytes == second.live_bytes &&
         first.total_frees == second.total_frees &&
         first.records_live == second.records_live &&
         first.regions_held == second.regions_held;
}

static TestResult test_classify_slot_pointers(void) {
  Allocator allocator = quiet_allocator();
  GpaState *state = allocator.state;
  uint8_t *live = gpa_malloc(allocator, 40, GPA_HERE);
  uint8_t *freed = gpa_malloc(allocator, 40, GPA_HERE);
  if (!live || !freed) {
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }
  gpa_free(allocator, freed);

  int foreign = 0;
  GpaStats before = gpa_stats(allocator);
  GpaPointerVerdict at_start = _gpa_classify(state, live);
  GpaPointerVerdict inside = _gpa_classify(state, live + 8);
  GpaPointerVerdict already_freed = _gpa_classify(state, freed);
  GpaPointerVerdict not_ours = _gpa_classify(state, &foreign);
  GpaStats after = gpa_stats(allocator);

  TestResult result =
      tc_assert_equal_int(GPA_POINTER_SLOT, at_start.kind, "a live slot");
  result = tc_combine(result, tc_assert_equal_int(GPA_POINTER_INTERIOR,
                                                  inside.kind, "an interior"));
  result = tc_combine(result, tc_assert_equal_ptr(live, inside.base_pointer,
                                                  "names the true base"));
  result = tc_combine(result,
                      tc_assert_equal_int(GPA_POINTER_DOUBLE_FREE,
                                          already_freed.kind, "a double free"));
  result = tc_combine(result, tc_assert_equal_int(GPA_POINTER_UNKNOWN,
                                                  not_ours.kind, "a stranger"));
  result = tc_combine(result, tc_assert_true(stats_equal(before, after),
                                             "classifying changes nothing"));
  gpa_free(allocator, live);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_classify_large_pointers(void) {
  Allocator allocator = quiet_allocator();
  GpaState *state = allocator.state;
  uint8_t *live = gpa_malloc(allocator, GPA_REGION_SIZE * 2, GPA_HERE);
  uint8_t *freed = gpa_malloc(allocator, GPA_REGION_SIZE * 2, GPA_HERE);
  if (!live || !freed) {
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }
  gpa_free(allocator, freed);

  GpaPointerVerdict at_start = _gpa_classify(state, live);
  GpaPointerVerdict inside = _gpa_classify(state, live + 100);
  GpaPointerVerdict already_freed = _gpa_classify(state, freed);

  TestResult result = tc_assert_equal_int(GPA_POINTER_LARGE, at_start.kind,
                                          "a live large allocation");
  result = tc_combine(result, tc_assert_equal_int(GPA_POINTER_INTERIOR,
                                                  inside.kind, "an interior"));
  result = tc_combine(result, tc_assert_equal_ptr(live, inside.base_pointer,
                                                  "names the true base"));
  /* Quarantine keeps the freed region on record; without it the region is
     gone and the pointer is simply unknown. */
  result = tc_combine(
      result, tc_assert_equal_int(GPA_QUARANTINE ? GPA_POINTER_DOUBLE_FREE
                                                 : GPA_POINTER_UNKNOWN,
                                  already_freed.kind, "a freed large block"));
  gpa_free(allocator, live);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_apply_returns_effects(void) {
  Allocator allocator = quiet_allocator();
  GpaState *state = allocator.state;
  uint8_t *large = gpa_malloc(allocator, GPA_REGION_SIZE * 2, GPA_HERE);
  if (!large) {
    gpa_deinit(&allocator);
    return tc_fail("allocation failed");
  }

  GpaEffects effects =
      _gpa_apply_free_large(state, _gpa_classify(state, large));
  TestResult result = tc_assert_equal_size(0, gpa_live_count(allocator),
                                           "apply updated the state");
  result = tc_combine(result, tc_assert_equal_size(1, effects.count,
                                                   "and asked for one effect"));
  if (effects.count == 1) {
    result = tc_combine(
        result, tc_assert_equal_int(GPA_QUARANTINE ? GPA_EFFECT_PROTECT
                                                   : GPA_EFFECT_RELEASE,
                                    effects.items[0].kind,
                                    "protect if quarantined, else release"));
    result =
        tc_combine(result, tc_assert_equal_ptr(large, effects.items[0].base,
                                               "on the freed region"));
  }
  _gpa_perform(state->backing, effects); /* the driver's job, done by hand */
  result =
      tc_combine(result, tc_assert_false(gpa_deinit(&allocator), "ends clean"));
  return result;
}

/* =========================================================================
 * Regressions from the first round of fixes
 * ====================================================================== */

static TestResult test_overflow_is_rejected(void) {
  Allocator allocator = quiet_allocator();

  TestResult result =
      tc_assert_nil(gpa_malloc(allocator, SIZE_MAX - 100, GPA_HERE),
                    "malloc(SIZE_MAX - 100) fails");
  result = tc_combine(result,
                      tc_assert_nil(gpa_malloc(allocator, SIZE_MAX, GPA_HERE),
                                    "malloc(SIZE_MAX) fails"));
  result = tc_combine(
      result, tc_assert_nil(gpa_calloc(allocator, SIZE_MAX / 2, 4, GPA_HERE),
                            "calloc overflow fails"));
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_calloc_zeroes(void) {
  Allocator allocator = quiet_allocator();
  uint8_t *block = gpa_calloc(allocator, 100, 4, GPA_HERE);

  bool zeroed = true;
  for (int index = 0; index < 400; index++)
    if (block[index])
      zeroed = false;

  TestResult result = tc_assert_true(zeroed, "calloc zeroes its memory");
  gpa_free(allocator, block);
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_aligned_allocation(void) {
  Allocator allocator = quiet_allocator();

  void *block = gpa_malloc_aligned(allocator, GPA_REGION_SIZE, 100, GPA_HERE);
  TestResult result = tc_assert_not_nil(block, "aligned request succeeds");
  if (block)
    result = tc_combine(
        result, tc_assert_equal_size(0, (uintptr_t)block % GPA_REGION_SIZE,
                                     "requested alignment is honoured"));
  gpa_free(allocator, block);

  result = tc_combine(
      result, tc_assert_nil(gpa_malloc_aligned(allocator, 24, 100, GPA_HERE),
                            "non-power-of-two alignment is refused"));
  gpa_deinit(&allocator);
  return result;
}

static TestResult test_free_is_constant_time(void) {
  /* Before the region map this was O(n^2): 393 us per free at n=32000 against
     8.4 us at n=2000. The ratio is the assertion; absolute times vary by
     machine and by build flags. */
  Allocator allocator = quiet_allocator();
  enum { SMALL = 2000, LARGE = 32000 };
  static void *blocks[LARGE];
  size_t served = 0;

  /* Count successes: an earlier version passed while most allocations
     returned null, timing free(NULL) instead of free. */
  for (int index = 0; index < SMALL; index++)
    served += (blocks[index] = gpa_malloc(allocator, GPA_LARGEST_CLASS,
                                          GPA_HERE)) != nullptr;
  clock_t started = clock();
  for (int index = 0; index < SMALL; index++)
    gpa_free(allocator, blocks[index]);
  double small_cost = (double)(clock() - started) / SMALL;

  for (int index = 0; index < LARGE; index++)
    served += (blocks[index] = gpa_malloc(allocator, GPA_LARGEST_CLASS,
                                          GPA_HERE)) != nullptr;
  started = clock();
  for (int index = 0; index < LARGE; index++)
    gpa_free(allocator, blocks[index]);
  double large_cost = (double)(clock() - started) / LARGE;

  gpa_deinit(&allocator);
  TestResult result =
      tc_assert_equal_size(SMALL + LARGE, served, "every allocation succeeded");
  return tc_combine(
      result, tc_assert_less_double(large_cost, small_cost * 4.0 + 1.0,
                                    "free cost does not grow with heap size"));
}

static TestResult test_random_churn(void) {
  Allocator allocator = quiet_allocator();
  enum { SLOTS = 512 };
  static void *held[SLOTS];
  unsigned seed = 12345;

  for (int step = 0; step < 200000; step++) {
    seed = seed * 1103515245u + 12345u;
    size_t index = (seed >> 8) % SLOTS;
    if (held[index]) {
      gpa_free(allocator, held[index]);
      held[index] = nullptr;
    } else {
      size_t size = 1 + ((seed >> 16) % 6000);
      held[index] = gpa_malloc(allocator, size, GPA_HERE);
      if (held[index])
        memset(held[index], 0xAB, size);
    }
  }
  for (int index = 0; index < SLOTS; index++)
    gpa_free(allocator, held[index]);

  return tc_assert_false(gpa_deinit(&allocator),
                         "200k random cycles end clean");
}

/* =========================================================================
 * Registration
 * ====================================================================== */

static const Test table_tests[] = {
    TC_TEST("static storage serves allocations",
            test_static_storage_serves_allocations),
    TC_TEST("table reports usage", test_table_reports_usage),
    TC_TEST("map survives heavy removal", test_map_survives_removal),
    TC_TEST("exhaustion refuses gracefully",
            test_exhaustion_refuses_gracefully),
};

static const Test events_tests[] = {
    TC_TEST("events carry fields, not text",
            test_event_carries_fields_not_text),
    TC_TEST("hosted renderer formats events", test_hosted_renderer),
    TC_TEST("null sink is silent", test_null_sink_is_silent),
};

static const Test faults_tests[] = {
    TC_TEST("handler can continue", test_handler_can_continue),
    TC_TEST("interior free is rejected", test_interior_free_is_rejected),
    TC_TEST("foreign free is reported", test_foreign_free_is_reported),
    TC_TEST("large double free is caught", test_large_double_free_is_caught),
};

static const Test switches_tests[] = {
    TC_TEST("footprint ceilings hold", test_footprint_ceilings),
    TC_TEST("poison and quarantine", test_poison_and_quarantine),
};

static const Test regions_tests[] = {
    TC_TEST("SRAM serves contiguous runs", test_sram_serves_contiguous_runs),
    TC_TEST("regions are reclaimed", test_regions_are_reclaimed),
};

static const Test construction_tests[] = {
    TC_TEST("layout is compile-time constant",
            test_layout_is_compile_time_constant),
    TC_TEST("failed init is survivable", test_failed_init_is_survivable),
};

static const Test share_nothing_tests[] = {
    TC_TEST("one allocator per thread", test_one_allocator_per_thread),
};

static const Test regressions_tests[] = {
    TC_TEST("overflow is rejected", test_overflow_is_rejected),
    TC_TEST("calloc zeroes", test_calloc_zeroes),
    TC_TEST("aligned allocation", test_aligned_allocation),
    TC_TEST("free is constant time", test_free_is_constant_time),
    TC_TEST("random churn", test_random_churn),
};

static const Test pure_core_tests[] = {
    TC_TEST("classify slot pointers", test_classify_slot_pointers),
    TC_TEST("classify large pointers", test_classify_large_pointers),
    TC_TEST("apply returns effects", test_apply_returns_effects),
};

static const Suite suites[] = {
    TC_SUITE("1. Fixed-Capacity Table", table_tests),
    TC_SUITE("2. Structured Events", events_tests),
    TC_SUITE("3. Fault Policy", faults_tests),
    TC_SUITE("4. Feature Switches", switches_tests),
    TC_SUITE("5. Region Abstraction", regions_tests),
    TC_SUITE("6/7. Static Construction", construction_tests),
    TC_SUITE("8. Share Nothing", share_nothing_tests),
    TC_SUITE("9. Pure Core", pure_core_tests),

    TC_SUITE("Regressions", regressions_tests),
};

SuiteList gpa_embedded_suites(void);

SuiteList gpa_embedded_suites(void) {
  SuiteList list = TC_LIST(suites);
  return list;
}
