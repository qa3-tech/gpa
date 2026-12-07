# gpa.h

Zig-inspired general purpose allocator for C23. One header. Runs hosted (Linux, macOS, Windows) or freestanding (no libc, no heap, no MMU).

---

## Motivation

Zig's `std.heap.DebugAllocator` gives you leak detection, double-free detection and use-after-free hardening as a swappable allocator, not a tool bolted on from outside. `gpa.h` brings that pattern to C.

Your code receives an `Allocator` and calls `gpa_malloc` and `gpa_free` through it. In development you pass `gpa_init(...)` and get full diagnostics: leaks with file and line, double frees, interior frees, foreign frees. In release you pass `libc_allocator()` and nothing else changes.

Every function is `static inline`, so any number of translation units can include `gpa.h`. There is no `.c` file to build and no duplicate-symbol error to hit.

---

## Files

| Path                       | Purpose                                                                        |
| -------------------------- | ------------------------------------------------------------------------------ |
| `include/gpa.h`            | The allocator: drop it into your project                                       |
| `tests/main.c`             | Test runner; joins the suites below                                            |
| `tests/suite_*.c`          | Core, embedded and freestanding suites                                         |
| `tests/second_tu.c`        | Second translation unit; guards multi-TU linkage                               |
| `tests/qemu_cortex_m/`     | Bare-metal smoke test for Cortex-M3 under QEMU (not run by CI)                 |
| `vendor/testcracks-0.2.0/` | Test framework ([TestCracks](https://github.com/qa3-tech/TestCracks) 0.2.0)    |
| `project.yaml`             | Build and editor config for [c2](https://github.com/qa3-tech/compile-commands) |
| `Makefile`                 | Fallback build, sanitizers, freestanding check, switch matrix                  |

---

## Quick Start

```c
#include "gpa.h"

typedef struct { int x; int y; } Point;

int main(void) {
  Allocator allocator = gpa_init(libc_backing());

  Point *point = gpa_malloc(allocator, sizeof(Point), GPA_HERE);
  point->x = 10;
  point->y = 20;
  gpa_free(allocator, point);

  return gpa_deinit(&allocator); /* true when anything leaked */
}
```

```
cc -std=c23 -Wall -Wextra -o myapp myapp.c
```

Three things to know:

- **`Allocator` is a value.** It holds a kind and a state pointer, so you pass it by value like an integer. Only `gpa_deinit` takes its address, because it destroys the state and nulls the handle.
- **`GPA_HERE` records the call site.** Leak reports then name the file and line that allocated. Pass `(GpaSite){}` to record nothing.
- **`gpa_deinit` frees everything,** leaked or not, after reporting each leak.

### Freestanding

```c
#define GPA_FREESTANDING 1
#define GPA_REGION_SIZE  512      /* allocation granule; power of two */
#define GPA_MAX_REGIONS  64       /* record ceiling; power of two */
#include "gpa.h"

static uint8_t storage[GPA_STATE_BYTES];
alignas(GPA_REGION_SIZE) static uint8_t heap[GPA_REGION_SIZE * 64];
static GpaSramBacking sram;

void start(void) {
  Allocator allocator = gpa_init_static(storage, sizeof(storage),
                                        sram_backing(&sram, heap, sizeof(heap)));
  /* ... */
}
```

Nothing here touches libc: no `malloc`, no stdio, no `abort`. `tests/freestanding_check.sh` proves it by compiling with `-ffreestanding -nostdinc` and listing undefined symbols.

---

## API

### Construction

```c
Allocator gpa_init       (Backing backing);                          /* hosted */
Allocator gpa_init_static(void *memory, size_t size, Backing backing);
Allocator libc_allocator (void);                                     /* hosted: the release swap */
bool      gpa_ok         (Allocator allocator);                      /* false if init failed */
bool      gpa_deinit     (Allocator *allocator);                     /* true = leaks found */
```

`gpa_init_static` needs `GPA_STATE_BYTES` of storage. It owns nothing it was not given.

### Backings: where regions come from

```c
Backing libc_backing(void);                                       /* aligned_alloc; hosted */
Backing mmap_backing(void);                                       /* mmap; libc where POSIX is absent */
Backing sram_backing(GpaSramBacking *sram, void *base, size_t size);  /* a fixed block */
```

`sram_backing` carves one block into regions with no OS involved: the backing for a microcontroller. Its `base` must be `GPA_REGION_SIZE`-aligned.

### Allocation

```c
void *gpa_malloc        (Allocator allocator, size_t size, GpaSite site);
void *gpa_calloc        (Allocator allocator, size_t count, size_t size, GpaSite site);
void *gpa_realloc       (Allocator allocator, void *pointer, size_t new_size, GpaSite site);
void *gpa_malloc_aligned(Allocator allocator, size_t alignment, size_t size, GpaSite site);
void  gpa_free          (Allocator allocator, void *pointer);   /* no size needed */
```

These follow libc where it is defined: `gpa_malloc(…, 0, …)` returns a unique pointer you can free, `gpa_realloc` with a null pointer allocates, and with size 0 it frees and returns null. On failure the original allocation is left intact. `gpa_calloc` checks `count * size` for overflow.

### Inspection

```c
GpaSnapshot gpa_snapshot  (Allocator allocator);                     /* mark a known-clean point */
bool        gpa_check     (Allocator allocator, GpaSnapshot taken);  /* true = live since the mark */
void        gpa_dump      (Allocator allocator);                     /* one event per live allocation */
size_t      gpa_live_count(Allocator allocator);
GpaStats    gpa_stats     (Allocator allocator);                     /* live, peak and total counts */
```

Under `libc_allocator()` these report nothing: zeros, `false`, no events.

### Diagnostics

```c
void gpa_set_sink         (Allocator allocator, GpaSinkFunction sink, void *sink_context);
void gpa_set_fault_handler(Allocator allocator, GpaFaultHandler handler, void *handler_context);

/* hosted only */
int  gpa_format_event(const GpaEvent *event, char *out, size_t out_size);
void gpa_stderr_sink (const GpaEvent *event, void *sink_context);   /* the hosted default */
```

---

## Events and Faults

gpa reports through structured events, never strings. A `GpaEvent` carries the kind, the pointer, the true base for an interior pointer, the requested size, the size class, the slot, and the file and line that allocated. A sink receives each one:

```c
static void my_sink(const GpaEvent *event, void *context) {
  /* queue it, write it to flash, send it over a wire */
}

gpa_set_sink(allocator, my_sink, nullptr);
```

On a hosted build, `gpa_stderr_sink` is installed by default and renders each event with `gpa_format_event`. A freestanding build has no default sink, so events are dropped until you install one. Pass `nullptr` to silence diagnostics.

A double free, an interior free or a free of a pointer gpa never issued raises a fault. The handler decides what happens next:

```c
static GpaFaultAction on_fault(const GpaEvent *event, void *context) {
  latch_to_flash(event);
  return GPA_FAULT_TRAP; /* or GPA_FAULT_CONTINUE */
}

gpa_set_fault_handler(allocator, on_fault, nullptr);
```

Without a handler, a double free traps (`abort()` hosted, `__builtin_trap()` freestanding) and every other fault continues. Override the trap with `#define GPA_TRAP() ...`.

---

## Guarantees

| Situation                 | Behaviour                                                                                                                                                                                                              |
| ------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Leak at `gpa_deinit`      | One `GPA_EVENT_LEAK` per allocation, with size and call site; all memory freed; returns `true`                                                                                                                         |
| Double free               | `GPA_EVENT_DOUBLE_FREE`; traps unless the fault handler continues                                                                                                                                                      |
| Interior free             | `GPA_EVENT_INTERIOR_FREE` naming the true base; the allocation stays live                                                                                                                                              |
| Free of a foreign pointer | `GPA_EVENT_UNKNOWN_FREE`; execution continues                                                                                                                                                                          |
| Use after free            | Freed memory is overwritten with `0xDE` and held in quarantine, so reuse is delayed and stale reads are recognisable. Under `mmap_backing`, a freed large allocation becomes unreadable and touching it faults at once |
| Size overflow             | Rejected: the call returns null                                                                                                                                                                                        |
| Capacity reached          | `GPA_EVENT_CAPACITY_REACHED`; the call returns null; nothing grows                                                                                                                                                     |
| Speed                     | `malloc` and `free` take constant time however many allocations are live                                                                                                                                               |
| Alignment                 | Every pointer is aligned for any standard type (`max_align_t`)                                                                                                                                                         |

Quarantine is what makes double-free detection reliable. It holds the last 256 freed slots (16 freestanding) and the last 32 freed large allocations (2 freestanding) out of circulation. Once a slot leaves quarantine and is handed out again, a stale free of the old pointer frees the new owner. gpa cannot tell those apart.

---

## Finding a Leak

When `gpa_deinit` reports leaks, bracket the suspect code with `gpa_snapshot` and `gpa_check`:

```c
GpaSnapshot mark = gpa_snapshot(allocator);

Point *point = gpa_malloc(allocator, sizeof(Point), GPA_HERE);
/* ... forgot to free point ... */

if (gpa_check(allocator, mark))
  gpa_dump(allocator); /* every live allocation, with its call site */
```

Wrap smaller blocks in their own snapshot and check until one allocation remains.

### Reading the output

These lines come from a real run of the default stderr sink:

```
[gpa] check: 1 live allocation(s), 100 byte(s)
[gpa] interior free: 0x55f312338804 (base 0x55f312338800) from facts.c:8
[gpa] leak: 0x55f312338800  8 byte(s)  class 16  slot 0 from facts.c:8
[gpa] leak large: 0x55f31233a000  9000 byte(s) from facts.c:9
[gpa] deinit: leaks detected — all memory freed
```

- **address**: the pointer that was never freed.
- **bytes**: what the caller asked for, not the class size.
- **class and slot**: the size class it landed in and its position in that class's region. Consecutive slots in one class usually come from one code path.
- **from file:line**: where it was allocated. For an interior free, this names the allocation that contains the pointer.
- **large**: an allocation above the largest class, with no class or slot.

Build with `GPA_CALL_SITES=0` and the size reads `0` and the call site disappears, because nothing recorded them.

---

## Size Classes

An allocation goes to the smallest class that holds it. Classes are powers of two from 16 bytes: 16, 32, 64, 128, 256, 512, 1024 and 2048 with the default 4096-byte region. A smaller region seats fewer classes; a 512-byte region stops at 256. Anything larger goes to the large path and is rounded up to whole regions.

There is no 8-byte class. An 8-byte stride cannot keep every slot aligned for `max_align_t`.

Each region carries its bookkeeping in front of the slots: a used-slot bitmap, a quarantine bitmap and, with call sites on, a 16-byte record per slot. Slots per 4096-byte region:

| Class | With call sites | Without |
| ----: | --------------: | ------: |
|    16 |             126 |     251 |
|    32 |              84 |     126 |
|    64 |              50 |      63 |
|   128 |              28 |      31 |
|   256 |              14 |      15 |
|   512 |               7 |       7 |
|  1024 |               3 |       3 |
|  2048 |               1 |       1 |

The 2048 class seats one slot per region, so its regions are half empty. If your program makes many allocations of 1025 to 2048 bytes, a larger `GPA_REGION_SIZE` packs them better.

---

## Alignment

Every pointer from `gpa_malloc`, `gpa_calloc` and `gpa_realloc` is aligned to `alignof(max_align_t)`, 16 bytes on common 64-bit targets and 8 on Cortex-M. Large allocations are aligned to `GPA_REGION_SIZE`.

For more, call `gpa_malloc_aligned`. It serves alignments up to `GPA_REGION_SIZE` from the large path, so each such allocation takes at least one whole region. It refuses alignments that are not powers of two or that exceed the region size.

`gpa_malloc` does not zero memory; `gpa_calloc` does.

---

## Capacity and Memory

All bookkeeping lives in one `GpaState` of fixed size. `GPA_MAX_REGIONS` caps the records it holds: one per slot region and one per large allocation, live or quarantined. Reaching the cap raises `GPA_EVENT_CAPACITY_REACHED` and the allocation returns null. Nothing grows.

| Build        | `GPA_MAX_REGIONS` | Small-object memory it covers |    `GpaState` size |
| ------------ | ----------------: | ----------------------------- | -----------------: |
| Hosted       |            65,536 | 256 MiB of 4096-byte regions  |             ~5 MiB |
| Freestanding |                64 | 32 KiB of 512-byte regions    | ~3 KiB on Cortex-M |

On a hosted build `gpa_init` gets its state from `calloc`. Large zeroed blocks arrive as untouched pages, so the 5 MiB costs physical memory only as the table fills. Raise or lower the ceiling with `-DGPA_MAX_REGIONS=…` (a power of two).

---

## Configuration

Define these before including `gpa.h`.

| Define             | Effect                                                                            |
| ------------------ | --------------------------------------------------------------------------------- |
| `GPA_FREESTANDING` | No libc at all. Implied when `__STDC_HOSTED__ == 0`                               |
| `GPA_REGION_SIZE`  | Allocation granule, default 4096. Power of two, at least 256                      |
| `GPA_MAX_REGIONS`  | Record ceiling, default 65536 hosted and 64 freestanding. Power of two            |
| `GPA_CALL_SITES`   | Record file, line and size per allocation (default on). Costs 16 bytes per slot   |
| `GPA_QUARANTINE`   | Delay reuse of freed memory (default on). Costs a bitmap per region and two rings |
| `GPA_POISON`       | Overwrite freed memory with `GPA_POISON_BYTE`, default `0xDE` (default on)        |
| `GPA_TRAP()`       | What a fatal fault does: `abort()` hosted, `__builtin_trap()` freestanding        |

A `static_assert` rejects a configuration the region cannot hold and names the fix.

---

## Threads

gpa has no locks. Give each thread its own allocator, and each interrupt context too: allocators share no state, so separate ones never touch the same memory. Free a block with the allocator that issued it. To free across threads, send the pointer back to its owner. Another allocator reports it as an unknown free.

The "Share Nothing" suite runs eight threads, each with its own allocator, under ThreadSanitizer.

---

## Design

The design follows the _Ten Rules for Robust Programs_: data and functions, no objects.

- **One state value.** Everything lives in one `GpaState` of fixed capacity. Records link to each other by `uint32_t` index, not by pointer.
- **Closed sum types.** `Allocator`, `Backing`, region records, pointer verdicts and effects are tagged structs dispatched with `switch`. There are no function-pointer tables, so a new case makes the compiler list every switch that must handle it.
- **Decide, apply, drive.** Each operation runs in three layers:
  - _decide_: pure functions over a read-only state. `_gpa_classify` says what a pointer is: a live slot, a live large allocation, a double free, an interior pointer, or unknown.
  - _apply_: the only functions that change the state. They return effects (release or protect a region) rather than calling the backing.
  - _drive_: the public entry points. They call decide and apply, then perform the effects, deliver events and consult the fault handler.

Because decide is pure, the tests classify pointers and check that the state is unchanged. Because apply returns effects, the tests inspect what the backing would be asked to do before it happens.

---

## Building Tests

With [c2](https://github.com/qa3-tech/compile-commands):

```
c2 generate                     # compile_commands.json for clangd
c2 build -m debug               # build/debug/test_gpa
./build/debug/test_gpa
./build/debug/test_gpa --parallel
c2 build -m tsan                # same suites under ThreadSanitizer
./build/tsan/test_gpa --parallel
```

Without c2, or for the checks c2 does not run:

```
make test                       # same binary, built by make
make check                      # test, sanitizers (ASan, UBSan, TSan),
                                # freestanding and Cortex-M3 checks, switch matrix
```

gcc 13 and older lack `-std=c23`: use `make STD=-std=c2x`, or override c2 with `CC` and `CFLAGS`. `CFLAGS` replaces the mode's flags too, so restate `-O0 -g`.

TestCracks 0.2.0 needs threads and `fabs`, so every link takes `-pthread -lm`.

Linking `main.c` and `second_tu.c` together guards the `static inline` design. If `gpa.h` ever reverts to external linkage, the build fails with `multiple definition of ...` before any test runs.

`tests/freestanding_check.sh` also cross-compiles gpa and the QEMU stub for Cortex-M3 with clang. That checks 32-bit pointers and 8-byte alignment, but nothing runs on the target until you run `tests/qemu_cortex_m` under QEMU yourself.

---

## Limitations

- **Overruns inside a slot go unseen.** gpa checks what you pass to `free`, not what you write. Run your tests under AddressSanitizer as well.
- **Interior pointers deep in a large allocation read as unknown.** gpa recognises an interior pointer only within a large allocation's first region; one further in reports as an unknown free.
- **Without quarantine, some double frees read as unknown.** With `GPA_QUARANTINE=0`, a freed region can go straight back to the backing. A second free of a large allocation, or of a slot whose region was released, then reports as an unknown free, which does not trap by default.
- **Reused slots hide stale frees.** See [Guarantees](#guarantees).
- **Capacity is fixed.** See [Capacity and Memory](#capacity-and-memory).
- **No stack traces.** Call sites record one file and line; capturing a stack needs platform unwinding, which is out of scope.
- **`mmap_backing` needs POSIX.** Elsewhere it falls back to `aligned_alloc`, and freed large allocations are not made unreadable.
