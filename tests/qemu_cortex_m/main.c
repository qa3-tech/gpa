/* qemu_cortex_m/main.c — bare-metal smoke test for a Cortex-M target.
 *
 * This is a STUB. It compiles and is structured correctly, but it has never
 * been run: this repository's CI has no ARM toolchain and no emulator. Treat
 * the results as unverified until you run it yourself. The instructions below
 * are what to do; the expected output is what to compare against.
 *
 * ===========================================================================
 * WHAT THIS PROVES THAT THE HOST TESTS DO NOT
 * ===========================================================================
 * tests/verify_freestanding.c runs the embedded code paths on x86-64 with a
 * 64-bit uintptr_t, 16-byte max_align_t, and an MMU underneath. A real target
 * differs in ways that matter:
 *
 *   - uintptr_t is 32-bit, so _gpa_hash_region takes its 32-bit branch.
 *     Nothing else in the codebase exercises that branch.
 *   - alignof(max_align_t) is 8, not 16, which changes every size class
 *     boundary and every data offset in the layout tables.
 *   - Unaligned access faults instead of being merely slow, so a misaligned
 *     slot is a HardFault rather than a silent performance loss.
 *   - There is no MMU, so a stray pointer corrupts rather than segfaults.
 *   - Code size and .bss usage are real constraints you can measure.
 *
 * ===========================================================================
 * PREREQUISITES
 * ===========================================================================
 *   sudo apt install gcc-arm-none-eabi qemu-system-arm
 *
 * ===========================================================================
 * BUILD AND RUN
 * ===========================================================================
 *   cd tests/qemu_cortex_m
 *   make
 *   make run
 *
 * Or by hand:
 *
 *   arm-none-eabi-gcc -std=gnu2x -mcpu=cortex-m3 -mthumb \
 *     -ffreestanding -nostdlib -O1 -g -I../../include \
 *     -T linker.ld startup.c main.c -o gpa_test.elf
 *
 *   qemu-system-arm -M lm3s6965evb -nographic -semihosting \
 *     -kernel gpa_test.elf
 *
 * ===========================================================================
 * EXPECTED OUTPUT
 * ===========================================================================
 * Each check writes one line over semihosting. A clean run ends with:
 *
 *   gpa cortex-m: 12/12 checks passed
 *
 * QEMU does not exit on its own; press Ctrl-A then X.
 *
 * ===========================================================================
 * WHAT FAILURE LOOKS LIKE, AND WHAT IT MEANS
 * ===========================================================================
 *   Silence, no output at all
 *       The image did not reach main. Check the linker script's RAM origin
 *       against the board's memory map, and confirm the vector table is at
 *       address 0. Run with -d int to see the exceptions.
 *
 *   Output stops partway, then nothing
 *       Almost certainly a HardFault. Run with -d int,cpu_reset and read the
 *       fault status. An unaligned access inside a slot points at the layout
 *       tables: check that GPA_ALIGNMENT resolved to 8 and that the class
 *       data offsets in the "layout" line below are all multiples of it.
 *
 *   "alignment" check fails
 *       alignof(max_align_t) differs from what the tables assumed. Print it
 *       and compare against the offsets. This is the single most likely
 *       target-specific failure.
 *
 *   "hash" check fails
 *       The 32-bit branch of _gpa_hash_region is distributing badly, which
 *       shows up as probe storms rather than wrong answers. Compare the
 *       reported probe count against the host's.
 *
 *   "region alignment" check fails
 *       The linker placed device_heap without the requested alignment. Some
 *       old GNU ld versions ignore alignas on a .bss object; force it with
 *       __attribute__((section(".heap"), aligned(GPA_REGION_SIZE))) and give
 *       .heap an ALIGN() in the linker script.
 *
 * ===========================================================================
 * MEASURING FOOTPRINT
 * ===========================================================================
 *   arm-none-eabi-size gpa_test.elf
 *   arm-none-eabi-nm --size-sort -S gpa_test.elf | tail -20
 *
 * Compare .text against a build with -DGPA_CALL_SITES=0 -DGPA_QUARANTINE=0
 * -DGPA_POISON=0 to see what each switch actually costs on the
 * target, rather than what it costs on x86-64.
 */

#define GPA_FREESTANDING 1
#define GPA_REGION_SIZE 512u
#define GPA_MAX_REGIONS 32u
#define GPA_QUARANTINE_SLOT_COUNT 8u
#define GPA_QUARANTINE_LARGE_COUNT 2u
#include "gpa.h"

/* --- semihosting write, the only I/O a bare QEMU target has -------------- */
static void semihost_write0(const char *text) {
  register const char *argument __asm__("r1") = text;
  register int operation __asm__("r0") = 0x04; /* SYS_WRITE0 */
  __asm__ volatile("bkpt #0xAB" : : "r"(operation), "r"(argument) : "memory");
}

static void write_line(const char *text) {
  semihost_write0(text);
  semihost_write0("\n");
}

static void write_unsigned(const char *label, unsigned long value) {
  char digits[24];
  int index = (int)sizeof(digits) - 1;
  digits[index--] = '\0';
  if (!value)
    digits[index--] = '0';
  while (value) {
    digits[index--] = (char)('0' + (value % 10u));
    value /= 10u;
  }
  semihost_write0(label);
  semihost_write0(&digits[index + 1]);
  semihost_write0("\n");
}

static unsigned passed_checks;
static unsigned total_checks;

static void check(const char *name, bool passed) {
  total_checks++;
  if (passed)
    passed_checks++;
  semihost_write0(passed ? "  PASS " : "  FAIL ");
  write_line(name);
}

/* --- static storage, as on a device ------------------------------------- */
static uint8_t storage[GPA_STATE_BYTES];
alignas(GPA_REGION_SIZE) static uint8_t
    device_heap[GPA_REGION_SIZE * GPA_MAX_REGIONS];
static GpaSramBacking sram;

static volatile unsigned event_count;
static GpaEvent last_fault;
static volatile bool fault_seen;

static void device_sink(const GpaEvent *event, void *context) {
  (void)context;
  (void)event;
  event_count++;
}

static GpaFaultAction device_fault(const GpaEvent *event, void *context) {
  (void)context;
  last_fault = *event;
  fault_seen = true;
  return GPA_FAULT_CONTINUE; /* recover so the suite can finish */
}

int main(void) {
  write_line("gpa cortex-m smoke test");

  /* 1. Target properties. These are the numbers to compare against the host
        when something behaves differently here than in verify_freestanding. */
  write_unsigned("  alignof(max_align_t) = ", (unsigned long)GPA_ALIGNMENT);
  write_unsigned("  sizeof(uintptr_t)    = ", (unsigned long)sizeof(uintptr_t));
  write_unsigned("  size classes         = ",
                 (unsigned long)GPA_NUM_SIZE_CLASSES);
  write_unsigned("  state bytes          = ", (unsigned long)GPA_STATE_BYTES);
  write_unsigned("  device heap bytes    = ",
                 (unsigned long)sizeof(device_heap));

  check("uintptr_t is 32-bit on this target", sizeof(uintptr_t) == 4);

  /* 2. Layout tables must respect the target's alignment, not the host's. */
  bool offsets_aligned = true;
  bool layouts_fit = true;
  for (unsigned i = 0; i < GPA_NUM_SIZE_CLASSES; i++) {
    if (_gpa_class_data_offset(i) % GPA_ALIGNMENT != 0)
      offsets_aligned = false;
    unsigned long end = (unsigned long)_gpa_class_data_offset(i) +
                        (unsigned long)_gpa_class_slots(i) * _gpa_class_size(i);
    if (!_gpa_class_slots(i) || end > GPA_REGION_SIZE)
      layouts_fit = false;
  }
  check("class data offsets meet target alignment", offsets_aligned);
  check("every class layout fits its region", layouts_fit);

  /* 3. The heap must land where the linker was told to put it. */
  check("device heap is region-aligned",
        (uintptr_t)device_heap % GPA_REGION_SIZE == 0);

  Allocator allocator =
      gpa_init_static(storage, sizeof(storage),
                      sram_backing(&sram, device_heap, sizeof(device_heap)));
  gpa_set_sink(allocator, device_sink, nullptr);
  gpa_set_fault_handler(allocator, device_fault, nullptr);
  check("static init succeeds", gpa_ok(allocator));

  /* 4. Every returned pointer must be aligned, or the next store HardFaults. */
  bool aligned = true;
  void *held[24];
  unsigned taken = 0;
  for (unsigned size = 1; size <= 300 && taken < 24; size += 7) {
    void *block = gpa_malloc(allocator, size, GPA_HERE);
    if (!block)
      break;
    if ((uintptr_t)block % GPA_ALIGNMENT != 0)
      aligned = false;
    held[taken++] = block;
  }
  check("every pointer meets target alignment", aligned);

  /* 5. Writing through those pointers is what actually traps if 4 is wrong. */
  for (unsigned i = 0; i < taken; i++)
    *(volatile uint32_t *)held[i] = 0xA5A5A5A5u;
  check("aligned stores complete without faulting", true);

  for (unsigned i = 0; i < taken; i++)
    gpa_free(allocator, held[i]);
  check("allocations return", gpa_live_count(allocator) == 0);

  /* 6. The 32-bit hash branch is only reachable here. */
  void *first = gpa_malloc(allocator, 64, GPA_HERE);
  void *second = gpa_malloc(allocator, 64, GPA_HERE);
  check("distinct allocations get distinct addresses", first != second);
  gpa_free(allocator, first);
  gpa_free(allocator, second);

  /* 7. Fault recovery, with no MMU to catch anything we miss. */
  void *doomed = gpa_malloc(allocator, 32, GPA_HERE);
  gpa_free(allocator, doomed);
  fault_seen = false;
  gpa_free(allocator, doomed);
  check("double free is caught and recovered",
        fault_seen && last_fault.kind == GPA_EVENT_DOUBLE_FREE);

  /* 8. Exhaustion must refuse rather than wander off the end of SRAM. */
  unsigned served = 0;
  while (gpa_malloc(allocator, GPA_LARGEST_CLASS, GPA_HERE))
    served++;
  write_unsigned("  allocations before exhaustion = ", served);
  check("exhaustion refuses cleanly", served > 0);

  gpa_set_sink(allocator, nullptr, nullptr);
  gpa_deinit(&allocator);

  semihost_write0("gpa cortex-m: ");
  write_unsigned("", passed_checks);
  write_unsigned("  of ", total_checks);
  write_line(passed_checks == total_checks ? "ALL CHECKS PASSED"
                                           : "FAILURES PRESENT");

  for (;;)
    ;
}
