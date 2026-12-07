/* freestanding_link.c — proves gpa reaches for nothing outside itself.
 *
 * This translation unit is compiled with -ffreestanding -nostdinc, so the only
 * headers on the include path are the compiler's own (stddef.h, stdint.h,
 * stdbool.h, stdalign.h). If gpa.h ever grows a call to malloc, printf,
 * memcpy, abort, or anything else from libc, the symbol shows up in `nm -u`
 * and the check below fails.
 *
 * MANUAL VERIFICATION
 * -------------------
 *   sh tests/freestanding_check.sh
 *
 * or, by hand:
 *
 *   gcc -std=gnu2x -ffreestanding -nostdinc \
 *       -isystem "$(gcc -print-file-name=include)" \
 *       -Wall -Wextra -Iinclude -c -o /tmp/fs.o tests/freestanding_link.c
 *   nm -u /tmp/fs.o          # must print nothing
 *
 * A non-empty list is the whole finding: whatever it names is a libc
 * dependency that will fail to link on a bare-metal target. Compilers may
 * legitimately emit calls to memcpy/memset from struct assignment even in
 * freestanding mode; if those two appear and nothing else, supply them from
 * your runtime and the result is still bare-metal clean.
 */
#define GPA_FREESTANDING 1
#define GPA_REGION_SIZE 512u
#define GPA_MAX_REGIONS 64u
#include "gpa.h"

static uint8_t storage[GPA_STATE_BYTES];
alignas(GPA_REGION_SIZE) static uint8_t heap[GPA_REGION_SIZE * GPA_MAX_REGIONS];
static GpaSramBacking sram;

static volatile uint32_t observed_events;
static volatile uint32_t observed_faults;

static void device_sink(const GpaEvent *event, void *context) {
  (void)context;
  (void)event;
  observed_events++;
}

static GpaFaultAction device_fault(const GpaEvent *event, void *context) {
  (void)context;
  (void)event;
  observed_faults++;
  return GPA_FAULT_CONTINUE;
}

/* Touches every public entry point, so nothing escapes the symbol check by
   being unreferenced and optimised away. */
int gpa_bare_metal_exercise(void) {
  Allocator allocator = gpa_init_static(
      storage, sizeof(storage), sram_backing(&sram, heap, sizeof(heap)));
  if (!gpa_ok(allocator))
    return 1;
  gpa_set_sink(allocator, device_sink, nullptr);
  gpa_set_fault_handler(allocator, device_fault, nullptr);

  GpaSnapshot mark = gpa_snapshot(allocator);

  uint8_t *small = gpa_malloc(allocator, 40, GPA_HERE);
  uint8_t *zeroed = gpa_calloc(allocator, 8, 4, GPA_HERE);
  uint8_t *spanning = gpa_malloc(allocator, GPA_REGION_SIZE * 2, GPA_HERE);
  void *aligned = gpa_malloc_aligned(allocator, GPA_REGION_SIZE, 32, GPA_HERE);

  if (small)
    for (int i = 0; i < 40; i++)
      small[i] = (uint8_t)i;

  small = gpa_realloc(allocator, small, 200, GPA_HERE);

  (void)gpa_check(allocator, mark);
  gpa_dump(allocator);
  GpaStats stats = gpa_stats(allocator);
  (void)stats;
  (void)gpa_live_count(allocator);

  gpa_free(allocator, small);
  gpa_free(allocator, zeroed);
  gpa_free(allocator, spanning);
  gpa_free(allocator, aligned);

  return gpa_deinit(&allocator) ? 1 : 0;
}
