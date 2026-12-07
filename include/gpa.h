/*
 * gpa.h — Zig-inspired General Purpose Allocator for C23
 * Copyright (c) 2026 QA3 Technologies LLC
 * SPDX-License-Identifier: MIT
 * https://github.com/qa3-tech/gpa
 *
 * Single header. Runs hosted (Linux, macOS, Windows) or freestanding (no
 * libc, no heap, no MMU).
 *
 * ---------------------------------------------------------------------------
 * HOSTED QUICK START
 * ---------------------------------------------------------------------------
 *   #include "gpa.h"
 *
 *   Allocator allocator = gpa_init(libc_backing());
 *   Point *point = gpa_malloc(allocator, sizeof(Point), GPA_HERE);
 *   gpa_free(allocator, point);
 *   gpa_deinit(&allocator);       // reports leaks, frees everything
 *
 * An Allocator is a small value (a kind and a state pointer) passed by
 * value. Only gpa_deinit takes its address, because it consumes the handle.
 * GPA_HERE records the calling file and line; (GpaSite){} records nothing.
 *
 * ---------------------------------------------------------------------------
 * FREESTANDING QUICK START
 * ---------------------------------------------------------------------------
 *   #define GPA_FREESTANDING 1
 *   #define GPA_REGION_SIZE  512      // granule; power of two
 *   #define GPA_MAX_REGIONS  64       // record ceiling; power of two
 *   #include "gpa.h"
 *
 *   static uint8_t storage[GPA_STATE_BYTES];
 *   alignas(GPA_REGION_SIZE) static uint8_t heap[GPA_REGION_SIZE * 64];
 *   static GpaSramBacking sram;
 *
 *   Allocator allocator = gpa_init_static(
 *       storage, sizeof(storage),
 *       sram_backing(&sram, heap, sizeof(heap)));
 *
 * Nothing above touches libc. No malloc, no stdio, no abort.
 *
 * ---------------------------------------------------------------------------
 * RELEASE SWAP
 * ---------------------------------------------------------------------------
 *   Allocator allocator = libc_allocator();   // hosted: plain malloc/free
 *
 * Every call site stays the same; inspection calls report nothing.
 *
 * ---------------------------------------------------------------------------
 * CONFIGURATION
 * ---------------------------------------------------------------------------
 *   GPA_FREESTANDING     no libc at all. Implied when __STDC_HOSTED__ == 0.
 *   GPA_REGION_SIZE      allocation granule (default 4096). Power of two.
 *   GPA_MAX_REGIONS      hard ceiling on records: one per slot region and one
 *                        per large allocation (default 65536 hosted, 64
 *                        freestanding). Power of two.
 *   GPA_CALL_SITES       record file, line and size per allocation.
 *   GPA_QUARANTINE       delay reuse to widen the use-after-free window.
 *   GPA_POISON           overwrite freed memory with GPA_POISON_BYTE.
 *   GPA_TRAP()           what a fatal fault does (default abort / trap).
 *
 * ---------------------------------------------------------------------------
 * THREADS
 * ---------------------------------------------------------------------------
 * There are no locks. Give each thread (and each ISR context) its own
 * allocator; allocators share no state. Free a block with the allocator
 * that issued it — to free across threads, send the pointer to its owner.
 *
 * ---------------------------------------------------------------------------
 * DIAGNOSTICS
 * ---------------------------------------------------------------------------
 * gpa reports through structured events, never strings:
 *
 *   void my_sink(const GpaEvent *event, void *context) { ... }
 *   gpa_set_sink(allocator, my_sink, nullptr);
 *
 * On hosted builds, gpa_format_event renders an event to text and
 * gpa_stderr_sink writes it to stderr. That is the default sink. Freestanding
 * builds have no default sink; events are dropped until you install one.
 *
 * ---------------------------------------------------------------------------
 * FAULTS
 * ---------------------------------------------------------------------------
 * Double-free, interior free, and unknown free raise a fault. The handler
 * decides what happens next:
 *
 *   GpaFaultAction on_fault(const GpaEvent *event, void *context) {
 *     latch_to_flash(event);
 *     return GPA_FAULT_TRAP;      // or GPA_FAULT_CONTINUE
 *   }
 *   gpa_set_fault_handler(allocator, on_fault, nullptr);
 *
 * The default handler traps on a double free and continues otherwise.
 *
 * ---------------------------------------------------------------------------
 * DESIGN
 * ---------------------------------------------------------------------------
 * State lives in one GpaState value of fixed capacity. Each operation runs
 * in three layers:
 *   decide  pure functions over a read-only state (_gpa_classify and kin)
 *   apply   the only functions that change the state; they return effects
 *           (release or protect a region) rather than performing them
 *   drive   the public entry points: they call decide and apply, then
 *           perform effects, deliver events and consult the fault handler
 *
 * ---------------------------------------------------------------------------
 * GUARANTEES
 * ---------------------------------------------------------------------------
 *   - malloc and free are O(1): a region-address hash map resolves owners,
 *     and per-class partial lists find room.
 *   - Double-free, interior free, and foreign free are all detected.
 *   - Every returned pointer is aligned for any standard type.
 *   - Size arithmetic is overflow-checked.
 *   - Capacity is fixed: running out returns null with an event, never grows.
 *     Freestanding builds make zero calls into libc.
 *   - Leaks are reported at deinit with requested size and call site.
 *
 * ---------------------------------------------------------------------------
 * BACKING CONTRACT
 * ---------------------------------------------------------------------------
 * A backing returns memory aligned to GPA_REGION_SIZE, in whole multiples of
 * GPA_REGION_SIZE. All three supplied backings (libc, mmap, sram) do.
 */

#pragma once

/* =========================================================================
 * Section 1 — configuration and host detection
 * ====================================================================== */

#if !defined(GPA_FREESTANDING)
#if defined(__STDC_HOSTED__) && __STDC_HOSTED__ == 0
#define GPA_FREESTANDING 1
#else
#define GPA_FREESTANDING 0
#endif
#endif

#define GPA_HOSTED (!GPA_FREESTANDING)

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if GPA_HOSTED
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

#if GPA_HOSTED && (defined(__unix__) || defined(__APPLE__))
#define GPA_POSIX 1
#include <sys/mman.h>
#include <unistd.h>
#else
#define GPA_POSIX 0
#endif

/* --- granule and ceilings ------------------------------------------------
 * GPA_REGION_SIZE is fixed at compile time so every layout table below is a
 * constant expression, which lets an allocator be constructed statically with
 * no init-time computation and no failure path. */
#ifndef GPA_REGION_SIZE
#define GPA_REGION_SIZE 4096u
#endif

/* GPA_MAX_REGIONS bounds every record gpa keeps: one per slot region and
   one per large allocation, live or quarantined. It is a hard limit; reaching
   it raises GPA_EVENT_CAPACITY_REACHED and the allocation returns null. The
   hosted default allows 256 MiB of small-object regions; its table is
   calloc'd, so untouched entries cost no physical memory. */
#ifndef GPA_MAX_REGIONS
#if GPA_FREESTANDING
#define GPA_MAX_REGIONS 64u
#else
#define GPA_MAX_REGIONS 65536u
#endif
#endif

/* --- feature switches ----------------------------------------------------
 * Cost of each, per the footprint test in tests/verify.c:
 *   GPA_CALL_SITES  16 bytes per slot, taken from the region itself
 *   GPA_QUARANTINE  one bitmap per region plus the ring below
 *   GPA_POISON      one memset per free; no memory
 */
#ifndef GPA_CALL_SITES
#define GPA_CALL_SITES 1
#endif
#ifndef GPA_QUARANTINE
#define GPA_QUARANTINE 1
#endif
#ifndef GPA_POISON
#define GPA_POISON 1
#endif

#ifndef GPA_QUARANTINE_SLOT_COUNT
#if GPA_FREESTANDING
#define GPA_QUARANTINE_SLOT_COUNT 16u
#else
#define GPA_QUARANTINE_SLOT_COUNT 256u
#endif
#endif
#ifndef GPA_QUARANTINE_LARGE_COUNT
#if GPA_FREESTANDING
#define GPA_QUARANTINE_LARGE_COUNT 2u
#else
#define GPA_QUARANTINE_LARGE_COUNT 32u
#endif
#endif
#ifndef GPA_POISON_BYTE
#define GPA_POISON_BYTE 0xDEu
#endif

/* --- trap ---------------------------------------------------------------- */
#ifndef GPA_TRAP
#if GPA_HOSTED
#define GPA_TRAP() abort()
#else
#define GPA_TRAP() __builtin_trap()
#endif
#endif

/* --- threads ------------------------------------------------------------
 * An Allocator is never shared between threads (or between an ISR and the
 * code it interrupts). Give each its own: allocators hold no global state,
 * so separate ones never touch the same memory. A block must be freed by
 * the allocator that issued it; to free across threads, send the pointer
 * back to its owner. */

#define GPA_ALIGNMENT (alignof(max_align_t))

static_assert(GPA_REGION_SIZE >= 256u,
              "region must hold its bitmaps and slots");
static_assert((GPA_REGION_SIZE & (GPA_REGION_SIZE - 1u)) == 0u,
              "GPA_REGION_SIZE must be a power of two");
static_assert((GPA_MAX_REGIONS & (GPA_MAX_REGIONS - 1u)) == 0u,
              "GPA_MAX_REGIONS must be a power of two");
static_assert((GPA_ALIGNMENT & (GPA_ALIGNMENT - 1u)) == 0u,
              "max_align_t alignment must be a power of two");

/* =========================================================================
 * Section 2 — freestanding replacements for the three libc calls used
 * ====================================================================== */

static inline void *_gpa_memset(void *destination, int value, size_t count) {
#if GPA_HOSTED
  return memset(destination, value, count);
#else
  uint8_t *cursor = (uint8_t *)destination;
  while (count--)
    *cursor++ = (uint8_t)value;
  return destination;
#endif
}

static inline void *_gpa_memcpy(void *destination, const void *source,
                                size_t count) {
#if GPA_HOSTED
  return memcpy(destination, source, count);
#else
  uint8_t *out = (uint8_t *)destination;
  const uint8_t *in = (const uint8_t *)source;
  while (count--)
    *out++ = *in++;
  return destination;
#endif
}

static inline size_t _gpa_round_up(size_t value, size_t multiple) {
  return (value + multiple - 1u) & ~(multiple - 1u);
}

static inline uintptr_t _gpa_region_base(const void *pointer) {
  return (uintptr_t)pointer & ~(uintptr_t)(GPA_REGION_SIZE - 1u);
}

/* =========================================================================
 * Section 3 — events
 * ====================================================================== */

typedef enum : uint8_t {
  GPA_EVENT_INIT = 0,
  GPA_EVENT_DEINIT,
  GPA_EVENT_LEAK,
  GPA_EVENT_LIVE,
  GPA_EVENT_CHECK,
  GPA_EVENT_DOUBLE_FREE,
  GPA_EVENT_INTERIOR_FREE,
  GPA_EVENT_UNKNOWN_FREE,
  GPA_EVENT_INVALID_REALLOC,
  GPA_EVENT_OUT_OF_MEMORY,
  GPA_EVENT_CAPACITY_REACHED,
  GPA_EVENT_BAD_BACKING,
} GpaEventKind;

/* A complete description of one diagnostic. Fields not relevant to a given
   kind are zero. Nothing here is a formatted string, so a freestanding sink
   can queue events, write them to flash, or ship them over a wire without
   ever linking a formatter. */
typedef struct {
  GpaEventKind kind;
  bool fatal;
  void *pointer;      /* the pointer the caller passed */
  void *base_pointer; /* the true base, when the caller passed an interior */
  size_t size; /* requested bytes; 0 when not recorded (GPA_CALL_SITES=0) */
  size_t size_class; /* 0 for large allocations */
  size_t slot;
  size_t count; /* leak counts, live counts */
  const char *file;
  uint32_t line;
} GpaEvent;

typedef void (*GpaSinkFunction)(const GpaEvent *event, void *sink_context);

typedef enum : uint8_t {
  GPA_FAULT_CONTINUE = 0,
  GPA_FAULT_TRAP = 1,
} GpaFaultAction;

typedef GpaFaultAction (*GpaFaultHandler)(const GpaEvent *event,
                                          void *handler_context);

/* =========================================================================
 * Section 4 — public types
 * ====================================================================== */

/* Where an allocation was requested. Passed explicitly to every allocating
   call, so no hidden state carries it between calls. GPA_HERE fills it in;
   (GpaSite){} records nothing. */
typedef struct {
  const char *file;
  uint32_t line;
} GpaSite;

#define GPA_HERE ((GpaSite){__FILE__, (uint32_t)__LINE__})

typedef struct Backing Backing;
typedef struct GpaState GpaState;
typedef struct Allocator Allocator;

typedef struct {
  size_t live_count;
  size_t live_bytes;
} GpaSnapshot;

typedef struct {
  size_t live_count;
  size_t live_bytes;
  size_t peak_count;
  size_t peak_bytes;
  size_t total_allocations;
  size_t total_frees;
  size_t regions_held;
  size_t records_live;     /* region records in use */
  size_t records_capacity; /* GPA_MAX_REGIONS */
} GpaStats;

/* A closed set of allocators, dispatched by switch. Swapping DEBUG for LIBC
   is the release swap: every call site stays the same. */
typedef enum : uint8_t {
  GPA_ALLOCATOR_DEBUG, /* gpa: tracking, faults, leak reports */
  GPA_ALLOCATOR_LIBC,  /* plain malloc and free (hosted only) */
} GpaAllocatorKind;

struct Allocator {
  GpaAllocatorKind kind;
  GpaState *state; /* GPA_ALLOCATOR_DEBUG only; null when init failed */
};

/* =========================================================================
 * Section 5 — size classes and region layout
 * ====================================================================== */

/* Classes are 16 << index. How many fit depends on the region: a 512-byte
   region cannot seat a 2048-byte slot alongside its header and bitmaps, so the
   count shrinks with the granule. Override GPA_NUM_SIZE_CLASSES to tune; the
   static_assert below rejects a count the region cannot hold. */
#ifndef GPA_NUM_SIZE_CLASSES
#if GPA_REGION_SIZE >= 4096u
#define GPA_NUM_SIZE_CLASSES 8u
#elif GPA_REGION_SIZE >= 2048u
#define GPA_NUM_SIZE_CLASSES 7u
#elif GPA_REGION_SIZE >= 1024u
#define GPA_NUM_SIZE_CLASSES 6u
#elif GPA_REGION_SIZE >= 512u
#define GPA_NUM_SIZE_CLASSES 5u
#else
#define GPA_NUM_SIZE_CLASSES 4u
#endif
#endif

#define GPA_LARGEST_CLASS (16u << (GPA_NUM_SIZE_CLASSES - 1u))

/* Class 8 is deliberately absent: an 8-byte stride cannot meet the alignment
   the standard requires of malloc on a 16-byte-aligned target. */

/* Each slot region (one GPA_REGION_SIZE page of same-size slots) carries its
   own bookkeeping in front of the slots:

     [used bitmap][quarantine bitmap][call sites][pad][slot 0][slot 1]...

   The region's record in GpaState holds everything else. Keeping bitmaps
   and call sites in the page means their memory grows with use rather than
   being reserved for every possible region. */

typedef struct {
  const char *file;
  uint32_t line;
  uint16_t requested;
} GpaSlotSite;

#if GPA_CALL_SITES
#define GPA_SITE_BYTES(slot_count) ((slot_count) * sizeof(GpaSlotSite))
#define GPA_ALIGN_GAPS 2u /* before the site table, and before the slots */
#else
#define GPA_SITE_BYTES(slot_count) 0u
#define GPA_ALIGN_GAPS 1u
#endif

#if GPA_QUARANTINE
#define GPA_BITMAP_COUNT 2u
#else
#define GPA_BITMAP_COUNT 1u
#endif

#define GPA_BITMAP_BYTES(slot_count) (((slot_count) + 7u) / 8u)
#define GPA_ALIGN_UP_CONST(value)                                              \
  ((((value) + GPA_ALIGNMENT - 1u) / GPA_ALIGNMENT) * GPA_ALIGNMENT)

/* Largest slot count n with n*(class + site) + bitmaps + gaps <= region.
   Bounding ceil(n/8) by (n+7)/8 and solving for n gives this closed form;
   it is conservative by at most one slot. */
#define GPA_SPARE_BYTES                                                        \
  (GPA_REGION_SIZE - GPA_ALIGN_GAPS * (GPA_ALIGNMENT - 1u))
#define GPA_SLOTS_FOR(size_class)                                              \
  ((8u * GPA_SPARE_BYTES - 7u * GPA_BITMAP_COUNT) /                            \
   (8u * ((size_class) + GPA_SITE_BYTES(1u)) + GPA_BITMAP_COUNT))
#define GPA_SITES_OFFSET(size_class)                                           \
  GPA_ALIGN_UP_CONST(                                                          \
      GPA_BITMAP_COUNT *GPA_BITMAP_BYTES(GPA_SLOTS_FOR(size_class)))
#define GPA_DATA_OFFSET(size_class)                                            \
  GPA_ALIGN_UP_CONST(GPA_SITES_OFFSET(size_class) +                            \
                     GPA_SITE_BYTES(GPA_SLOTS_FOR(size_class)))

/* Every class must seat at least one slot and stay inside the region. If the
   largest fails, lower GPA_NUM_SIZE_CLASSES or raise GPA_REGION_SIZE. */
static_assert(GPA_SLOTS_FOR(GPA_LARGEST_CLASS) >= 1u,
              "GPA_REGION_SIZE too small for the largest size class — lower "
              "GPA_NUM_SIZE_CLASSES or raise GPA_REGION_SIZE");
static_assert(GPA_DATA_OFFSET(16u) + GPA_SLOTS_FOR(16u) * 16u <=
                  GPA_REGION_SIZE,
              "smallest class layout overruns the region");
static_assert(GPA_DATA_OFFSET(GPA_LARGEST_CLASS) +
                      GPA_SLOTS_FOR(GPA_LARGEST_CLASS) * GPA_LARGEST_CLASS <=
                  GPA_REGION_SIZE,
              "largest class layout overruns the region");
static_assert(GPA_SLOTS_FOR(16u) <= UINT16_MAX, "slot index must fit uint16_t");
static_assert(GPA_SITES_OFFSET(16u) % alignof(GpaSlotSite) == 0u,
              "call-site table must be aligned for its pointer field");

/* Pure layout functions. With a constant index the compiler folds each one
   to a constant; they replace per-class lookup tables. */
static inline size_t _gpa_class_size(size_t class_index) {
  return (size_t)16u << class_index;
}
static inline size_t _gpa_class_slots(size_t class_index) {
  return GPA_SLOTS_FOR(_gpa_class_size(class_index));
}
static inline size_t _gpa_class_data_offset(size_t class_index) {
  return GPA_DATA_OFFSET(_gpa_class_size(class_index));
}

/* The smallest class that holds `size`, or -1 for the large path. */
static inline int _gpa_class_index(size_t size) {
  for (int index = 0; index < (int)GPA_NUM_SIZE_CLASSES; index++)
    if (_gpa_class_size((size_t)index) >= size)
      return index;
  return -1;
}

static inline uint8_t *_gpa_used_bits(uint8_t *base) { return base; }

static inline uint8_t *_gpa_quarantine_bits(uint8_t *base, size_t class_index) {
  return base + GPA_BITMAP_BYTES(_gpa_class_slots(class_index));
}

static inline GpaSlotSite *_gpa_sites(uint8_t *base, size_t class_index) {
  return (GpaSlotSite *)(void *)(base + GPA_SITES_OFFSET(
                                            _gpa_class_size(class_index)));
}

static inline uint8_t *_gpa_slot_pointer(uint8_t *base, size_t class_index,
                                         size_t slot) {
  return base + _gpa_class_data_offset(class_index) +
         slot * _gpa_class_size(class_index);
}

static inline bool _bit_get(const uint8_t *bits, size_t index) {
  return (bits[index / 8u] >> (index % 8u)) & 1u;
}
static inline void _bit_set(uint8_t *bits, size_t index) {
  bits[index / 8u] |= (uint8_t)(1u << (index % 8u));
}
static inline void _bit_clear(uint8_t *bits, size_t index) {
  bits[index / 8u] &= (uint8_t)~(1u << (index % 8u));
}

/* Rule 3: assert what only a bug could break. Freestanding has no assert.h,
   and this must not compile out, so it traps directly. */
static inline void _gpa_require(bool condition) {
  if (!condition)
    GPA_TRAP();
}

/* =========================================================================
 * Section 6 — backings: where regions come from
 *
 * A closed set, dispatched by switch. A new backing is a new case, and the
 * compiler's missing-case warning lists every switch that must name it.
 * ====================================================================== */

#define GPA_SRAM_BITMAP_BYTES ((GPA_MAX_REGIONS + 7u) / 8u)

/* One caller-supplied block carved into regions, no OS involved: what an MCU
   project uses. First fit over a bitmap; contiguous runs serve large
   allocations. */
typedef struct {
  uint8_t *base;
  size_t region_count;
  uint8_t in_use[GPA_SRAM_BITMAP_BYTES];
} GpaSramBacking;

typedef enum : uint8_t {
  GPA_BACKING_LIBC, /* aligned_alloc and free (hosted only) */
  GPA_BACKING_MMAP, /* mmap, munmap, mprotect; libc where POSIX is absent */
  GPA_BACKING_SRAM, /* a caller-supplied block */
} GpaBackingKind;

struct Backing {
  GpaBackingKind kind;
  GpaSramBacking *sram; /* GPA_BACKING_SRAM only */
};

static inline void *_gpa_sram_obtain(GpaSramBacking *sram, size_t size) {
  _gpa_require(sram != nullptr); /* sram_backing() always sets it */
  size_t wanted = size / GPA_REGION_SIZE;
  if (!wanted || wanted > sram->region_count)
    return nullptr;
  for (size_t start = 0; start + wanted <= sram->region_count; start++) {
    size_t run = 0;
    while (run < wanted && !_bit_get(sram->in_use, start + run))
      run++;
    if (run == wanted) {
      for (size_t index = 0; index < wanted; index++)
        _bit_set(sram->in_use, start + index);
      return sram->base + start * GPA_REGION_SIZE;
    }
    start += run; /* skip past the blocker */
  }
  return nullptr;
}

static inline void _gpa_sram_release(GpaSramBacking *sram, void *pointer,
                                     size_t size) {
  _gpa_require(sram != nullptr); /* sram_backing() always sets it */

  size_t start = (size_t)((uint8_t *)pointer - sram->base) / GPA_REGION_SIZE;
  size_t count = size / GPA_REGION_SIZE;
  for (size_t index = 0; index < count && start + index < sram->region_count;
       index++)
    _bit_clear(sram->in_use, start + index);
}

/* Effects: these three are the only calls that touch the backing. */
static inline void *_gpa_backing_obtain(Backing backing, size_t size) {
  size_t rounded = _gpa_round_up(size, GPA_REGION_SIZE);
  switch (backing.kind) {
  case GPA_BACKING_LIBC:
#if GPA_HOSTED
    return aligned_alloc(GPA_REGION_SIZE, rounded);
#else
    return nullptr;
#endif
  case GPA_BACKING_MMAP: {
#if GPA_POSIX
    void *mapped = mmap(nullptr, rounded, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (mapped == MAP_FAILED) ? nullptr : mapped;
#elif GPA_HOSTED
    return aligned_alloc(GPA_REGION_SIZE, rounded);
#else
    return nullptr;
#endif
  }
  case GPA_BACKING_SRAM:
    return _gpa_sram_obtain(backing.sram, rounded);
  }
  return nullptr; /* unreachable: every case returns */
}

static inline void _gpa_backing_release(Backing backing, void *pointer,
                                        size_t size) {
  size_t rounded = _gpa_round_up(size, GPA_REGION_SIZE);
  switch (backing.kind) {
  case GPA_BACKING_LIBC:
#if GPA_HOSTED
    free(pointer);
#endif
    return;
  case GPA_BACKING_MMAP:
#if GPA_POSIX
    munmap(pointer, rounded);
#elif GPA_HOSTED
    free(pointer);
#endif
    return;
  case GPA_BACKING_SRAM:
    _gpa_sram_release(backing.sram, pointer, rounded);
    return;
  }
}

/* Makes quarantined large regions unreadable, so a use-after-free faults
   where the mistake is. Only the mmap backing can; the others ignore it. */
static inline void _gpa_backing_protect(Backing backing, void *pointer,
                                        size_t size, bool readable) {
  switch (backing.kind) {
  case GPA_BACKING_MMAP:
#if GPA_POSIX
    mprotect(pointer, _gpa_round_up(size, GPA_REGION_SIZE),
             readable ? (PROT_READ | PROT_WRITE) : PROT_NONE);
#else
    (void)pointer;
    (void)size;
    (void)readable;
#endif
    return;
  case GPA_BACKING_LIBC:
  case GPA_BACKING_SRAM:
    return;
  }
}

#if GPA_HOSTED
static inline Backing libc_backing(void) {
  return (Backing){.kind = GPA_BACKING_LIBC, .sram = nullptr};
}
static inline Backing mmap_backing(void) {
  return (Backing){.kind = GPA_BACKING_MMAP, .sram = nullptr};
}
#endif

/* `base` must be GPA_REGION_SIZE-aligned. Declare it with
   alignas(GPA_REGION_SIZE) or carve it from an aligned linker section. */
static inline Backing sram_backing(GpaSramBacking *sram, void *base,
                                   size_t size) {
  uintptr_t aligned = _gpa_round_up((uintptr_t)base, GPA_REGION_SIZE);
  size_t lost = (size_t)(aligned - (uintptr_t)base);
  sram->base = (uint8_t *)aligned;
  sram->region_count = (size > lost) ? (size - lost) / GPA_REGION_SIZE : 0u;
  if (sram->region_count > GPA_MAX_REGIONS)
    sram->region_count = GPA_MAX_REGIONS;
  _gpa_memset(sram->in_use, 0, sizeof(sram->in_use));
  return (Backing){.kind = GPA_BACKING_SRAM, .sram = sram};
}

/* =========================================================================
 * Section 7 — the region table
 *
 * All bookkeeping lives in GpaState, in arrays of fixed capacity: one record
 * per slot region or large allocation, linked by uint32 index rather than by
 * pointer. Running out is an event and a null return, never growth.
 * ====================================================================== */

#define GPA_NONE UINT32_MAX
#define GPA_MAP_CAPACITY (2u * GPA_MAX_REGIONS) /* load factor <= 1/2 */

static_assert(GPA_MAX_REGIONS < GPA_NONE, "record indices must fit uint32_t");

typedef enum : uint8_t {
  GPA_RECORD_UNUSED = 0,
  GPA_RECORD_SLOTS,            /* a region of same-size slots */
  GPA_RECORD_LARGE,            /* one live allocation above the largest class */
  GPA_RECORD_LARGE_QUARANTINED /* freed, held back to catch a double free */
} GpaRecordKind;

typedef struct {
  uint32_t next_partial; /* partial list: regions of this class with room */
  uint32_t previous_partial;
  uint16_t class_index;
  uint16_t used_count;
  uint16_t quarantined_count;
  bool on_partial_list;
} GpaSlotRecord;

typedef struct {
  size_t mapped_size; /* region-rounded */
  size_t requested;
  GpaSite site;
} GpaLargeRecord;

/* A sum type: `kind` says which member of the union is meaningful. */
typedef struct {
  GpaRecordKind kind;
  uint8_t *base;
  union {
    uint32_t next_unused; /* GPA_RECORD_UNUSED: the free-record stack */
    GpaSlotRecord slots;  /* GPA_RECORD_SLOTS */
    GpaLargeRecord large; /* GPA_RECORD_LARGE, GPA_RECORD_LARGE_QUARANTINED */
  };
} GpaRecord;

/* Region base to record index. base 0 marks an empty entry; no region can
   start at address 0. */
typedef struct {
  uintptr_t base;
  uint32_t record;
} GpaMapEntry;

typedef struct {
  uint32_t record;
  uint16_t slot;
} GpaQuarantinedSlot;

struct GpaState {
  Backing backing;
  GpaSinkFunction sink;
  void *sink_context;
  GpaFaultHandler fault_handler;
  void *fault_context;
  bool owned_by_gpa; /* hosted: gpa allocated this state and frees it */

  GpaRecord records[GPA_MAX_REGIONS];
  uint32_t records_high; /* records[0, high) have been handed out before */
  uint32_t records_live;
  uint32_t first_unused; /* stack of returned records, via next_unused */
  uint32_t partial_head[GPA_NUM_SIZE_CLASSES];
  uint32_t class_regions[GPA_NUM_SIZE_CLASSES];
  GpaMapEntry map[GPA_MAP_CAPACITY];

#if GPA_QUARANTINE
  GpaQuarantinedSlot slot_quarantine[GPA_QUARANTINE_SLOT_COUNT];
  size_t slot_quarantine_head;
  size_t slot_quarantine_fill;
  uint32_t large_quarantine[GPA_QUARANTINE_LARGE_COUNT];
  size_t large_quarantine_head;
  size_t large_quarantine_fill;
#endif

  size_t live_count;
  size_t live_bytes;
  size_t peak_count;
  size_t peak_bytes;
  size_t total_allocations;
  size_t total_frees;
  size_t regions_held;
};

/* Bytes a static allocator needs. Declare storage with this:
     static uint8_t storage[GPA_STATE_BYTES]; */
#define GPA_STATE_BYTES (sizeof(GpaState) + GPA_ALIGNMENT)

static inline uint32_t _gpa_record_take(GpaState *state) {
  uint32_t index = GPA_NONE;
  if (state->first_unused != GPA_NONE) {
    index = state->first_unused;
    state->first_unused = state->records[index].next_unused;
  } else if (state->records_high < GPA_MAX_REGIONS) {
    index = state->records_high++;
  } else {
    return GPA_NONE;
  }
  state->records_live++;
  return index;
}

static inline void _gpa_record_return(GpaState *state, uint32_t index) {
  state->records[index] = (GpaRecord){.kind = GPA_RECORD_UNUSED,
                                      .base = nullptr,
                                      .next_unused = state->first_unused};
  state->first_unused = index;
  state->records_live--;
}

/* =========================================================================
 * Section 8 — region map: open addressing, backward-shift deletion
 * ====================================================================== */

/* A 32-bit host pays for a 64-bit multiply it does not need. */
static inline size_t _gpa_hash_region(uintptr_t base) {
#if UINTPTR_MAX <= 0xFFFFFFFFu
  uint32_t mixed = (uint32_t)(base / GPA_REGION_SIZE);
  mixed ^= mixed >> 16;
  mixed *= 0x7feb352du;
  mixed ^= mixed >> 15;
  mixed *= 0x846ca68bu;
  mixed ^= mixed >> 16;
  return (size_t)mixed;
#else
  uint64_t mixed = (uint64_t)(base / GPA_REGION_SIZE);
  mixed ^= mixed >> 33;
  mixed *= 0xff51afd7ed558ccdULL;
  mixed ^= mixed >> 33;
  mixed *= 0xc4ceb9fe1a85ec53ULL;
  mixed ^= mixed >> 33;
  return (size_t)mixed;
#endif
}

static inline size_t _gpa_map_home(uintptr_t base) {
  return _gpa_hash_region(base) & (GPA_MAP_CAPACITY - 1u);
}

/* Index of the map entry holding `base`, or GPA_MAP_CAPACITY when absent. */
static inline size_t _gpa_map_position(const GpaState *state, uintptr_t base) {
  size_t mask = GPA_MAP_CAPACITY - 1u;
  size_t home = _gpa_map_home(base);
  for (size_t probe = 0; probe < GPA_MAP_CAPACITY; probe++) {
    const GpaMapEntry *entry = &state->map[(home + probe) & mask];
    if (entry->base == 0)
      return GPA_MAP_CAPACITY;
    if (entry->base == base)
      return (home + probe) & mask;
  }
  return GPA_MAP_CAPACITY;
}

static inline uint32_t _gpa_map_find(const GpaState *state, uintptr_t base) {
  size_t position = _gpa_map_position(state, base);
  return position == GPA_MAP_CAPACITY ? GPA_NONE : state->map[position].record;
}

static inline bool _gpa_map_insert(GpaState *state, uintptr_t base,
                                   uint32_t record) {
  size_t mask = GPA_MAP_CAPACITY - 1u;
  size_t home = _gpa_map_home(base);
  for (size_t probe = 0; probe < GPA_MAP_CAPACITY; probe++) {
    GpaMapEntry *entry = &state->map[(home + probe) & mask];
    if (entry->base == 0 || entry->base == base) {
      *entry = (GpaMapEntry){.base = base, .record = record};
      return true;
    }
  }
  return false;
}

/* Backward-shift deletion: later entries of the same probe run move up to
   fill the hole, so lookups never need tombstones and a fixed-size map never
   silts up. */
static inline void _gpa_map_remove(GpaState *state, uintptr_t base) {
  size_t hole = _gpa_map_position(state, base);
  if (hole == GPA_MAP_CAPACITY)
    return;
  size_t mask = GPA_MAP_CAPACITY - 1u;
  size_t next = (hole + 1u) & mask;
  for (size_t probe = 0; probe < GPA_MAP_CAPACITY; probe++) {
    GpaMapEntry *entry = &state->map[next];
    if (entry->base == 0)
      break;
    size_t home = _gpa_map_home(entry->base);
    bool home_after_hole = (hole <= next) ? (home > hole && home <= next)
                                          : (home > hole || home <= next);
    if (!home_after_hole) {
      state->map[hole] = *entry;
      hole = next;
    }
    next = (next + 1u) & mask;
  }
  state->map[hole] = (GpaMapEntry){0};
}

/* =========================================================================
 * Section 9 — partial lists: slot regions with room, per class
 * ====================================================================== */

static inline bool _gpa_has_room(const GpaSlotRecord *slots) {
  return (size_t)slots->used_count + slots->quarantined_count <
         _gpa_class_slots(slots->class_index);
}

static inline void _gpa_partial_push(GpaState *state, uint32_t index) {
  GpaSlotRecord *slots = &state->records[index].slots;
  if (slots->on_partial_list)
    return;
  uint32_t head = state->partial_head[slots->class_index];
  slots->next_partial = head;
  slots->previous_partial = GPA_NONE;
  if (head != GPA_NONE)
    state->records[head].slots.previous_partial = index;
  state->partial_head[slots->class_index] = index;
  slots->on_partial_list = true;
}

static inline void _gpa_partial_remove(GpaState *state, uint32_t index) {
  GpaSlotRecord *slots = &state->records[index].slots;
  if (!slots->on_partial_list)
    return;
  if (slots->previous_partial != GPA_NONE)
    state->records[slots->previous_partial].slots.next_partial =
        slots->next_partial;
  else
    state->partial_head[slots->class_index] = slots->next_partial;
  if (slots->next_partial != GPA_NONE)
    state->records[slots->next_partial].slots.previous_partial =
        slots->previous_partial;
  slots->next_partial = slots->previous_partial = GPA_NONE;
  slots->on_partial_list = false;
}

/* =========================================================================
 * Section 10 — event delivery and faults
 * ====================================================================== */

static inline void _gpa_raise(GpaState *state, const GpaEvent *event) {
  if (state->sink)
    state->sink(event, state->sink_context);
}

/* Raises the event, then asks the fault handler what to do. */
static inline void _gpa_fault(GpaState *state, const GpaEvent *event) {
  _gpa_raise(state, event);
  GpaFaultAction action = GPA_FAULT_CONTINUE;
  if (state->fault_handler)
    action = state->fault_handler(event, state->fault_context);
  else if (event->fatal)
    action = GPA_FAULT_TRAP;
  if (action == GPA_FAULT_TRAP)
    GPA_TRAP();
}

/* =========================================================================
 * Section 11 — decide: pure functions over a read-only state
 *
 * Nothing in this section writes to the state, calls the backing, or raises
 * an event. Each answers a question, so each can be tested with plain values.
 * ====================================================================== */

static inline bool _gpa_records_available(const GpaState *state) {
  return state->first_unused != GPA_NONE ||
         state->records_high < GPA_MAX_REGIONS;
}

/* First slot neither in use nor quarantined, or SIZE_MAX when full. */
static inline size_t _gpa_first_free_slot(const GpaRecord *record) {
  size_t class_index = record->slots.class_index;
  size_t slots = _gpa_class_slots(class_index);
  const uint8_t *used = _gpa_used_bits(record->base);
  const uint8_t *quarantined = _gpa_quarantine_bits(record->base, class_index);
  for (size_t byte = 0; byte < GPA_BITMAP_BYTES(slots); byte++) {
    uint8_t unavailable =
        (uint8_t)(used[byte] | (GPA_QUARANTINE ? quarantined[byte] : 0u));
    if (unavailable == 0xFFu)
      continue;
    for (size_t bit = 0; bit < 8u; bit++) {
      size_t slot = byte * 8u + bit;
      if (slot >= slots)
        return SIZE_MAX;
      if (!(unavailable & (1u << bit)))
        return slot;
    }
  }
  return SIZE_MAX;
}

static inline GpaSlotSite _gpa_slot_site(const GpaRecord *record, size_t slot) {
  if (GPA_CALL_SITES)
    return _gpa_sites(record->base, record->slots.class_index)[slot];
  return (GpaSlotSite){0};
}

/* Bytes counted against live_bytes for a slot: what the caller asked for,
   or the class size when call sites are off and nothing recorded it. */
static inline size_t _gpa_slot_charge(const GpaRecord *record, size_t slot) {
  if (GPA_CALL_SITES)
    return _gpa_slot_site(record, slot).requested;
  return _gpa_class_size(record->slots.class_index);
}

/* What a pointer handed to free or realloc refers to. */
typedef enum : uint8_t {
  GPA_POINTER_SLOT,        /* a live slot */
  GPA_POINTER_LARGE,       /* a live large allocation */
  GPA_POINTER_DOUBLE_FREE, /* gpa issued it, and it is already free */
  GPA_POINTER_INTERIOR,    /* inside an allocation, not at its start */
  GPA_POINTER_UNKNOWN,     /* not the start or inside of anything gpa issued */
} GpaPointerKind;

typedef struct {
  GpaPointerKind kind;
  uint32_t record;    /* GPA_NONE for UNKNOWN */
  size_t slot;        /* slot regions only */
  void *base_pointer; /* INTERIOR: where the allocation starts */
} GpaPointerVerdict;

static inline GpaPointerVerdict _gpa_classify_slot(const GpaRecord *record,
                                                   uint32_t index,
                                                   const void *pointer) {
  size_t class_index = record->slots.class_index;
  size_t size_class = _gpa_class_size(class_index);
  uint8_t *data_start = record->base + _gpa_class_data_offset(class_index);
  if ((const uint8_t *)pointer < data_start) /* inside the bitmaps */
    return (GpaPointerVerdict){.kind = GPA_POINTER_UNKNOWN, .record = GPA_NONE};

  size_t byte_offset = (size_t)((const uint8_t *)pointer - data_start);
  size_t slot = byte_offset / size_class;
  if (slot >= _gpa_class_slots(class_index)) /* in the tail padding */
    return (GpaPointerVerdict){.kind = GPA_POINTER_UNKNOWN, .record = GPA_NONE};
  if (byte_offset % size_class != 0u)
    return (GpaPointerVerdict){.kind = GPA_POINTER_INTERIOR,
                               .record = index,
                               .slot = slot,
                               .base_pointer = data_start + slot * size_class};
  if (!_bit_get(_gpa_used_bits(record->base), slot))
    return (GpaPointerVerdict){
        .kind = GPA_POINTER_DOUBLE_FREE, .record = index, .slot = slot};
  return (GpaPointerVerdict){
      .kind = GPA_POINTER_SLOT, .record = index, .slot = slot};
}

/* The one place that decides what a pointer is. free and realloc both ask. */
static inline GpaPointerVerdict _gpa_classify(const GpaState *state,
                                              const void *pointer) {
  uint32_t index = _gpa_map_find(state, _gpa_region_base(pointer));
  if (index == GPA_NONE)
    return (GpaPointerVerdict){.kind = GPA_POINTER_UNKNOWN, .record = GPA_NONE};
  const GpaRecord *record = &state->records[index];
  switch (record->kind) {
  case GPA_RECORD_UNUSED:
    _gpa_require(false); /* the map never names an unused record */
    return (GpaPointerVerdict){.kind = GPA_POINTER_UNKNOWN, .record = GPA_NONE};
  case GPA_RECORD_LARGE_QUARANTINED:
    return (GpaPointerVerdict){.kind = GPA_POINTER_DOUBLE_FREE,
                               .record = index};
  case GPA_RECORD_LARGE:
    if (pointer == record->base)
      return (GpaPointerVerdict){.kind = GPA_POINTER_LARGE, .record = index};
    return (GpaPointerVerdict){.kind = GPA_POINTER_INTERIOR,
                               .record = index,
                               .base_pointer = record->base};
  case GPA_RECORD_SLOTS:
    return _gpa_classify_slot(record, index, pointer);
  }
  return (GpaPointerVerdict){.kind = GPA_POINTER_UNKNOWN, .record = GPA_NONE};
}

/* The facts an event reports about the allocation a verdict names. `size`
   is the requested size, or 0 when nothing recorded it (GPA_CALL_SITES=0). */
static inline GpaEvent _gpa_describe(const GpaState *state,
                                     GpaPointerVerdict verdict,
                                     GpaEventKind kind, const void *pointer) {
  GpaEvent event = {.kind = kind,
                    .pointer = (void *)pointer,
                    .base_pointer = verdict.base_pointer};
  if (verdict.record == GPA_NONE)
    return event;
  const GpaRecord *record = &state->records[verdict.record];
  if (record->kind == GPA_RECORD_SLOTS) {
    GpaSlotSite site = _gpa_slot_site(record, verdict.slot);
    event.size = site.requested;
    event.size_class = _gpa_class_size(record->slots.class_index);
    event.slot = verdict.slot;
    event.file = site.file;
    event.line = site.line;
  } else {
    event.size = record->large.requested;
    event.file = record->large.site.file;
    event.line = record->large.site.line;
  }
  return event;
}

/* Bytes a realloc may copy out of a live allocation. */
static inline size_t _gpa_capacity(const GpaState *state,
                                   GpaPointerVerdict verdict) {
  const GpaRecord *record = &state->records[verdict.record];
  if (verdict.kind == GPA_POINTER_LARGE)
    return record->large.mapped_size;
  return _gpa_class_size(record->slots.class_index);
}

static inline size_t _gpa_requested(const GpaState *state,
                                    GpaPointerVerdict verdict) {
  const GpaRecord *record = &state->records[verdict.record];
  if (verdict.kind == GPA_POINTER_LARGE)
    return record->large.requested;
  return _gpa_slot_charge(record, verdict.slot);
}

/* =========================================================================
 * Section 12 — apply: the only functions that change the state
 *
 * They never call the backing or raise events. Work the backing must do —
 * unmapping or protecting regions — comes back as effects for the driver.
 * ====================================================================== */

typedef enum : uint8_t {
  GPA_EFFECT_RELEASE,           /* return a region to the backing */
  GPA_EFFECT_RELEASE_PROTECTED, /* make it readable, then return it */
  GPA_EFFECT_PROTECT,           /* make it unreadable (quarantine) */
} GpaEffectKind;

typedef struct {
  GpaEffectKind kind;
  uint8_t *base;
  size_t size;
} GpaEffect;

/* A free produces at most two: protecting the freed region, and releasing
   the oldest one the quarantine evicts. */
enum { GPA_MAX_EFFECTS = 2 };

typedef struct {
  GpaEffect items[GPA_MAX_EFFECTS];
  size_t count;
} GpaEffects;

static inline void _gpa_effects_add(GpaEffects *effects, GpaEffect effect) {
  _gpa_require(effects->count < GPA_MAX_EFFECTS);
  effects->items[effects->count++] = effect;
}

static inline void _gpa_note_allocation(GpaState *state, size_t charge) {
  state->live_count++;
  state->live_bytes += charge;
  state->total_allocations++;
  if (state->live_count > state->peak_count)
    state->peak_count = state->live_count;
  if (state->live_bytes > state->peak_bytes)
    state->peak_bytes = state->live_bytes;
}

static inline void _gpa_note_free(GpaState *state, size_t charge) {
  state->live_count--;
  state->live_bytes -= charge;
  state->total_frees++;
}

/* Install a region the driver obtained. A record must be available. */
static inline uint32_t _gpa_apply_new_slot_region(GpaState *state,
                                                  uint8_t *base,
                                                  uint16_t class_index) {
  uint32_t index = _gpa_record_take(state);
  _gpa_require(index != GPA_NONE);
  _gpa_memset(base, 0, _gpa_class_data_offset(class_index));
  state->records[index] = (GpaRecord){
      .kind = GPA_RECORD_SLOTS,
      .base = base,
      .slots = {.next_partial = GPA_NONE,
                .previous_partial = GPA_NONE,
                .class_index = class_index},
  };
  /* At most GPA_MAX_REGIONS entries in a map of twice that: cannot fail. */
  _gpa_require(_gpa_map_insert(state, (uintptr_t)base, index));
  state->regions_held++;
  state->class_regions[class_index]++;
  _gpa_partial_push(state, index);
  return index;
}

/* Hand out the first free slot of the class's first region with room. */
static inline void *_gpa_apply_take_slot(GpaState *state, uint16_t class_index,
                                         size_t size, GpaSite site) {
  uint32_t index = state->partial_head[class_index];
  _gpa_require(index != GPA_NONE);
  GpaRecord *record = &state->records[index];
  size_t slot = _gpa_first_free_slot(record);
  _gpa_require(slot != SIZE_MAX); /* the partial list holds regions with room */

  _bit_set(_gpa_used_bits(record->base), slot);
  record->slots.used_count++;
  if (GPA_CALL_SITES)
    _gpa_sites(record->base, class_index)[slot] = (GpaSlotSite){
        .file = site.file, .line = site.line, .requested = (uint16_t)size};
  if (!_gpa_has_room(&record->slots))
    _gpa_partial_remove(state, index);
  _gpa_note_allocation(state, _gpa_slot_charge(record, slot));
  return _gpa_slot_pointer(record->base, class_index, slot);
}

static inline void *_gpa_apply_new_large(GpaState *state, uint8_t *base,
                                         size_t mapped_size, size_t size,
                                         GpaSite site) {
  uint32_t index = _gpa_record_take(state);
  _gpa_require(index != GPA_NONE);
  state->records[index] = (GpaRecord){
      .kind = GPA_RECORD_LARGE,
      .base = base,
      .large = {.mapped_size = mapped_size, .requested = size, .site = site},
  };
  _gpa_require(_gpa_map_insert(state, (uintptr_t)base, index));
  state->regions_held += mapped_size / GPA_REGION_SIZE;
  _gpa_note_allocation(state, size);
  return base;
}

static inline GpaEffect _gpa_apply_drop_slot_region(GpaState *state,
                                                    uint32_t index) {
  GpaRecord *record = &state->records[index];
  GpaEffect release = {.kind = GPA_EFFECT_RELEASE,
                       .base = record->base,
                       .size = GPA_REGION_SIZE};
  _gpa_partial_remove(state, index);
  _gpa_map_remove(state, (uintptr_t)record->base);
  state->regions_held--;
  state->class_regions[record->slots.class_index]--;
  _gpa_record_return(state, index);
  return release;
}

static inline GpaEffect _gpa_apply_drop_large(GpaState *state, uint32_t index) {
  GpaRecord *record = &state->records[index];
  GpaEffect release = {.kind = record->kind == GPA_RECORD_LARGE_QUARANTINED
                                   ? GPA_EFFECT_RELEASE_PROTECTED
                                   : GPA_EFFECT_RELEASE,
                       .base = record->base,
                       .size = record->large.mapped_size};
  _gpa_map_remove(state, (uintptr_t)record->base);
  state->regions_held -= record->large.mapped_size / GPA_REGION_SIZE;
  _gpa_record_return(state, index);
  return release;
}

#if GPA_QUARANTINE
/* The oldest quarantined slot becomes free; an emptied region goes back. */
static inline void _gpa_apply_evict_slot(GpaState *state, size_t position,
                                         GpaEffects *effects) {
  GpaQuarantinedSlot entry = state->slot_quarantine[position];
  GpaRecord *record = &state->records[entry.record];
  _bit_clear(_gpa_quarantine_bits(record->base, record->slots.class_index),
             entry.slot);
  record->slots.quarantined_count--;
  if (record->slots.used_count == 0 && record->slots.quarantined_count == 0)
    _gpa_effects_add(effects, _gpa_apply_drop_slot_region(state, entry.record));
  else
    _gpa_partial_push(state, entry.record); /* it has room again */
}
#endif

/* Hold a freed slot back from reuse. Without quarantine the slot is free at
   once, and an emptied region goes back unless it is the last of its class:
   unmapping that one would turn a later double free into an unknown-pointer
   report. */
static inline void _gpa_apply_retire_slot(GpaState *state, uint32_t index,
                                          size_t slot, GpaEffects *effects) {
  GpaRecord *record = &state->records[index];
#if GPA_QUARANTINE
  /* Claim the slot before evicting: eviction may drop an emptied region,
     and this quarantine count keeps the current one alive. */
  _bit_set(_gpa_quarantine_bits(record->base, record->slots.class_index), slot);
  record->slots.quarantined_count++;
  size_t position = state->slot_quarantine_head;
  if (state->slot_quarantine_fill == GPA_QUARANTINE_SLOT_COUNT)
    _gpa_apply_evict_slot(state, position, effects);
  else
    state->slot_quarantine_fill++;
  state->slot_quarantine[position] =
      (GpaQuarantinedSlot){.record = index, .slot = (uint16_t)slot};
  state->slot_quarantine_head = (position + 1u) % GPA_QUARANTINE_SLOT_COUNT;
#else
  (void)slot;
  if (record->slots.used_count == 0 &&
      state->class_regions[record->slots.class_index] > 1u)
    _gpa_effects_add(effects, _gpa_apply_drop_slot_region(state, index));
  else
    _gpa_partial_push(state, index);
#endif
}

static inline GpaEffects _gpa_apply_free_slot(GpaState *state,
                                              GpaPointerVerdict verdict,
                                              void *pointer) {
  GpaEffects effects = {0};
  GpaRecord *record = &state->records[verdict.record];
  _gpa_note_free(state, _gpa_slot_charge(record, verdict.slot));
  _bit_clear(_gpa_used_bits(record->base), verdict.slot);
  record->slots.used_count--;
  if (GPA_POISON)
    _gpa_memset(pointer, GPA_POISON_BYTE,
                _gpa_class_size(record->slots.class_index));
  _gpa_apply_retire_slot(state, verdict.record, verdict.slot, &effects);
  return effects;
}

/* A freed large allocation stays mapped but unreadable while quarantined,
   so its address is not recycled and a second free is recognised. */
static inline GpaEffects _gpa_apply_free_large(GpaState *state,
                                               GpaPointerVerdict verdict) {
  GpaEffects effects = {0};
  GpaRecord *record = &state->records[verdict.record];
  _gpa_note_free(state, record->large.requested);
#if GPA_QUARANTINE
  record->kind = GPA_RECORD_LARGE_QUARANTINED;
  _gpa_effects_add(&effects, (GpaEffect){.kind = GPA_EFFECT_PROTECT,
                                         .base = record->base,
                                         .size = record->large.mapped_size});
  size_t position = state->large_quarantine_head;
  if (state->large_quarantine_fill == GPA_QUARANTINE_LARGE_COUNT)
    _gpa_effects_add(&effects, _gpa_apply_drop_large(
                                   state, state->large_quarantine[position]));
  else
    state->large_quarantine_fill++;
  state->large_quarantine[position] = verdict.record;
  state->large_quarantine_head = (position + 1u) % GPA_QUARANTINE_LARGE_COUNT;
#else
  _gpa_effects_add(&effects, _gpa_apply_drop_large(state, verdict.record));
#endif
  return effects;
}

static inline void _gpa_apply_resize_in_place(GpaState *state,
                                              GpaPointerVerdict verdict,
                                              size_t new_size) {
  GpaRecord *record = &state->records[verdict.record];
  state->live_bytes -= _gpa_slot_charge(record, verdict.slot);
  if (GPA_CALL_SITES)
    _gpa_sites(record->base, record->slots.class_index)[verdict.slot]
        .requested = (uint16_t)new_size;
  state->live_bytes += _gpa_slot_charge(record, verdict.slot);
  if (state->live_bytes > state->peak_bytes)
    state->peak_bytes = state->live_bytes;
}

/* =========================================================================
 * Section 13 — drive: the only functions with effects
 *
 * They call decide and apply, then do what neither may: obtain and release
 * memory from the backing, deliver events, and consult the fault handler.
 * ====================================================================== */

static inline void _gpa_perform(Backing backing, GpaEffects effects) {
  for (size_t index = 0; index < effects.count; index++) {
    GpaEffect effect = effects.items[index];
    switch (effect.kind) {
    case GPA_EFFECT_PROTECT:
      _gpa_backing_protect(backing, effect.base, effect.size, false);
      break;
    case GPA_EFFECT_RELEASE_PROTECTED:
      _gpa_backing_protect(backing, effect.base, effect.size, true);
      _gpa_backing_release(backing, effect.base, effect.size);
      break;
    case GPA_EFFECT_RELEASE:
      _gpa_backing_release(backing, effect.base, effect.size);
      break;
    }
  }
}

/* Region-aligned memory from the backing, or null with the reason raised. */
static inline uint8_t *_gpa_obtain(GpaState *state, size_t size) {
  if (!_gpa_records_available(state)) {
    GpaEvent event = {.kind = GPA_EVENT_CAPACITY_REACHED,
                      .size = size,
                      .count = state->records_live};
    _gpa_raise(state, &event);
    return nullptr;
  }
  uint8_t *base = (uint8_t *)_gpa_backing_obtain(state->backing, size);
  if (!base) {
    GpaEvent event = {.kind = GPA_EVENT_OUT_OF_MEMORY, .size = size};
    _gpa_raise(state, &event);
    return nullptr;
  }
  if ((uintptr_t)base & (uintptr_t)(GPA_REGION_SIZE - 1u)) {
    _gpa_backing_release(state->backing, base, size);
    GpaEvent event = {.kind = GPA_EVENT_BAD_BACKING, .pointer = base};
    _gpa_raise(state, &event);
    return nullptr;
  }
  return base;
}

static inline void *_gpa_malloc(GpaState *state, size_t size, GpaSite site) {
  if (!state)
    return nullptr;
  if (!size)
    size = 1u; /* a unique, freeable pointer, matching libc */

  int class_index = _gpa_class_index(size);
  if (class_index < 0) {
    if (size > SIZE_MAX - GPA_REGION_SIZE)
      return nullptr; /* rounding must not wrap */
    size_t mapped_size = _gpa_round_up(size, GPA_REGION_SIZE);
    uint8_t *base = _gpa_obtain(state, mapped_size);
    return base ? _gpa_apply_new_large(state, base, mapped_size, size, site)
                : nullptr;
  }

  if (state->partial_head[class_index] == GPA_NONE) {
    uint8_t *base = _gpa_obtain(state, GPA_REGION_SIZE);
    if (!base)
      return nullptr;
    _gpa_apply_new_slot_region(state, base, (uint16_t)class_index);
  }
  return _gpa_apply_take_slot(state, (uint16_t)class_index, size, site);
}

/* Raise the event for a pointer that is not a live allocation. */
static inline void _gpa_reject(GpaState *state, GpaPointerVerdict verdict,
                               const void *pointer, bool reallocating) {
  GpaEventKind kind = GPA_EVENT_INVALID_REALLOC;
  if (!reallocating) {
    switch (verdict.kind) {
    case GPA_POINTER_DOUBLE_FREE:
      kind = GPA_EVENT_DOUBLE_FREE;
      break;
    case GPA_POINTER_INTERIOR:
      kind = GPA_EVENT_INTERIOR_FREE;
      break;
    case GPA_POINTER_UNKNOWN:
    case GPA_POINTER_SLOT:
    case GPA_POINTER_LARGE:
      kind = GPA_EVENT_UNKNOWN_FREE;
      break;
    }
  }
  GpaEvent event = _gpa_describe(state, verdict, kind, pointer);
  event.fatal = kind == GPA_EVENT_DOUBLE_FREE;
  _gpa_fault(state, &event);
}

static inline void _gpa_free_verdict(GpaState *state, GpaPointerVerdict verdict,
                                     void *pointer) {
  switch (verdict.kind) {
  case GPA_POINTER_SLOT:
    _gpa_perform(state->backing, _gpa_apply_free_slot(state, verdict, pointer));
    return;
  case GPA_POINTER_LARGE:
    _gpa_perform(state->backing, _gpa_apply_free_large(state, verdict));
    return;
  case GPA_POINTER_DOUBLE_FREE:
  case GPA_POINTER_INTERIOR:
  case GPA_POINTER_UNKNOWN:
    _gpa_reject(state, verdict, pointer, false);
    return;
  }
}

static inline void _gpa_free(GpaState *state, void *pointer) {
  if (!pointer || !state)
    return;
  _gpa_free_verdict(state, _gpa_classify(state, pointer), pointer);
}

static inline void *_gpa_realloc(GpaState *state, void *pointer,
                                 size_t new_size, GpaSite site) {
  if (!state)
    return nullptr;
  if (!pointer)
    return _gpa_malloc(state, new_size, site);
  if (!new_size) {
    _gpa_free(state, pointer);
    return nullptr;
  }

  GpaPointerVerdict verdict = _gpa_classify(state, pointer);
  switch (verdict.kind) {
  case GPA_POINTER_SLOT: {
    uint16_t class_index = state->records[verdict.record].slots.class_index;
    if (_gpa_class_index(new_size) == (int)class_index) {
      _gpa_apply_resize_in_place(state, verdict, new_size);
      return pointer; /* same class: the address stays */
    }
    break;
  }
  case GPA_POINTER_LARGE:
    break;
  case GPA_POINTER_DOUBLE_FREE:
  case GPA_POINTER_INTERIOR:
  case GPA_POINTER_UNKNOWN:
    _gpa_reject(state, verdict, pointer, true);
    return nullptr;
  }

  size_t old_requested = _gpa_requested(state, verdict);
  size_t old_capacity = _gpa_capacity(state, verdict);
  void *fresh = _gpa_malloc(state, new_size, site);
  if (!fresh)
    return nullptr; /* the original is left intact */
  size_t copy_bytes = old_requested < new_size ? old_requested : new_size;
  _gpa_memcpy(fresh, pointer,
              copy_bytes < old_capacity ? copy_bytes : old_capacity);
  /* Records never move, so the verdict still names the old allocation. */
  _gpa_free_verdict(state, verdict, pointer);
  return fresh;
}

/* =========================================================================
 * Section 14 — inspection
 * ====================================================================== */

static inline GpaSnapshot _gpa_snapshot(GpaState *state) {
  if (!state)
    return (GpaSnapshot){0};
  return (GpaSnapshot){.live_count = state->live_count,
                       .live_bytes = state->live_bytes};
}

static inline bool _gpa_check(GpaState *state, GpaSnapshot taken) {
  if (!state)
    return false;
  bool leaked = state->live_count > taken.live_count;
  if (leaked) {
    GpaEvent event = {.kind = GPA_EVENT_CHECK,
                      .count = state->live_count - taken.live_count,
                      .size = state->live_bytes - taken.live_bytes};
    _gpa_raise(state, &event);
  }
  return leaked;
}

/* One event per live allocation, in record order. */
static inline bool _gpa_report_live(GpaState *state, GpaEventKind kind) {
  bool any = false;
  for (uint32_t index = 0; index < state->records_high; index++) {
    const GpaRecord *record = &state->records[index];
    switch (record->kind) {
    case GPA_RECORD_UNUSED:
    case GPA_RECORD_LARGE_QUARANTINED:
      break;
    case GPA_RECORD_LARGE: {
      GpaPointerVerdict verdict = {.kind = GPA_POINTER_LARGE, .record = index};
      GpaEvent event = _gpa_describe(state, verdict, kind, record->base);
      _gpa_raise(state, &event);
      any = true;
      break;
    }
    case GPA_RECORD_SLOTS: {
      size_t class_index = record->slots.class_index;
      for (size_t slot = 0; slot < _gpa_class_slots(class_index); slot++) {
        if (!_bit_get(_gpa_used_bits(record->base), slot))
          continue;
        GpaPointerVerdict verdict = {
            .kind = GPA_POINTER_SLOT, .record = index, .slot = slot};
        GpaEvent event =
            _gpa_describe(state, verdict, kind,
                          _gpa_slot_pointer(record->base, class_index, slot));
        _gpa_raise(state, &event);
        any = true;
      }
      break;
    }
    }
  }
  return any;
}

static inline void _gpa_dump(GpaState *state) {
  if (state)
    _gpa_report_live(state, GPA_EVENT_LIVE);
}

static inline size_t _gpa_live_count(GpaState *state) {
  return state ? state->live_count : 0u;
}

static inline GpaStats _gpa_stats(GpaState *state) {
  if (!state)
    return (GpaStats){0};
  return (GpaStats){.live_count = state->live_count,
                    .live_bytes = state->live_bytes,
                    .peak_count = state->peak_count,
                    .peak_bytes = state->peak_bytes,
                    .total_allocations = state->total_allocations,
                    .total_frees = state->total_frees,
                    .regions_held = state->regions_held,
                    .records_live = state->records_live,
                    .records_capacity = GPA_MAX_REGIONS};
}

/* =========================================================================
 * Section 15 — hosted event rendering
 * ====================================================================== */

#if GPA_HOSTED
static inline const char *gpa_event_name(GpaEventKind kind) {
  switch (kind) {
  case GPA_EVENT_INIT:
    return "init";
  case GPA_EVENT_DEINIT:
    return "deinit";
  case GPA_EVENT_LEAK:
    return "leak";
  case GPA_EVENT_LIVE:
    return "live";
  case GPA_EVENT_CHECK:
    return "check";
  case GPA_EVENT_DOUBLE_FREE:
    return "DOUBLE-FREE";
  case GPA_EVENT_INTERIOR_FREE:
    return "interior free";
  case GPA_EVENT_UNKNOWN_FREE:
    return "unknown free";
  case GPA_EVENT_INVALID_REALLOC:
    return "invalid realloc";
  case GPA_EVENT_OUT_OF_MEMORY:
    return "out of memory";
  case GPA_EVENT_CAPACITY_REACHED:
    return "capacity reached";
  case GPA_EVENT_BAD_BACKING:
    return "bad backing";
  }
  return "unknown";
}

static inline int gpa_format_event(const GpaEvent *event, char *out,
                                   size_t out_size) {
  char origin[128] = "";
  if (event->file)
    snprintf(origin, sizeof(origin), " from %s:%u", event->file, event->line);

  switch (event->kind) {
  case GPA_EVENT_LEAK:
  case GPA_EVENT_LIVE:
    if (event->size_class)
      return snprintf(out, out_size,
                      "[gpa] %s: %p  %zu byte(s)  class %zu  slot %zu%s\n",
                      gpa_event_name(event->kind), event->pointer, event->size,
                      event->size_class, event->slot, origin);
    return snprintf(out, out_size, "[gpa] %s large: %p  %zu byte(s)%s\n",
                    gpa_event_name(event->kind), event->pointer, event->size,
                    origin);
  case GPA_EVENT_CHECK:
    return snprintf(out, out_size,
                    "[gpa] check: %zu live allocation(s), %zu byte(s)\n",
                    event->count, event->size);
  case GPA_EVENT_DEINIT:
    return snprintf(out, out_size, "[gpa] deinit: %s\n",
                    event->count ? "leaks detected — all memory freed"
                                 : "clean");
  case GPA_EVENT_INTERIOR_FREE:
    return snprintf(out, out_size, "[gpa] interior free: %p (base %p)%s\n",
                    event->pointer, event->base_pointer, origin);
  case GPA_EVENT_DOUBLE_FREE:
    return snprintf(out, out_size, "[gpa] DOUBLE-FREE: %p  %zu byte(s)%s\n",
                    event->pointer, event->size, origin);
  default:
    return snprintf(out, out_size, "[gpa] %s: %p  %zu byte(s)%s\n",
                    gpa_event_name(event->kind), event->pointer, event->size,
                    origin);
  }
}

static inline void gpa_stderr_sink(const GpaEvent *event, void *sink_context) {
  (void)sink_context;
  char line[512];
  gpa_format_event(event, line, sizeof(line));
  fputs(line, stderr);
}
#endif /* GPA_HOSTED */

/* =========================================================================
 * Section 16 — construction and teardown
 * ====================================================================== */

static inline Allocator _gpa_make(GpaState *state) {
  return (Allocator){.kind = GPA_ALLOCATOR_DEBUG, .state = state};
}

/* Fields whose zero value is not their starting value. */
static inline void _gpa_state_start(GpaState *state, Backing backing) {
  state->backing = backing;
  state->first_unused = GPA_NONE;
  for (size_t class_index = 0; class_index < GPA_NUM_SIZE_CLASSES;
       class_index++)
    state->partial_head[class_index] = GPA_NONE;
}

/* Lays GpaState into a caller-supplied block. */
static inline GpaState *_gpa_state_place(void *memory, size_t size,
                                         Backing backing) {
  uintptr_t start = _gpa_round_up((uintptr_t)memory, GPA_ALIGNMENT);
  size_t lost = (size_t)(start - (uintptr_t)memory);
  if (!memory || size < lost || size - lost < sizeof(GpaState))
    return nullptr;
  GpaState *state = (GpaState *)start;
  _gpa_memset(state, 0, sizeof(GpaState));
  _gpa_state_start(state, backing);
  return state;
}

/* Freestanding entry point. Owns nothing it was not given. */
static inline Allocator gpa_init_static(void *memory, size_t size,
                                        Backing backing) {
  return _gpa_make(_gpa_state_place(memory, size, backing));
}

#if GPA_HOSTED
/* calloc rather than malloc and memset: large zeroed blocks come from the
   OS as untouched pages, so a big fixed table costs memory only as it fills. */
static inline GpaState *_gpa_state_new(Backing backing) {
  GpaState *state = (GpaState *)calloc(1, sizeof(GpaState));
  if (!state)
    return nullptr;
  _gpa_state_start(state, backing);
  state->owned_by_gpa = true;
  state->sink = gpa_stderr_sink;
  return state;
}

/* A one-liner on purpose: the kind is visible at every call site, so the
   compiler knows which branch of each entry point's switch runs. */
static inline Allocator gpa_init(Backing backing) {
  return _gpa_make(_gpa_state_new(backing));
}
#endif

static inline bool gpa_ok(Allocator allocator) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return allocator.state != nullptr;
  case GPA_ALLOCATOR_LIBC:
    return GPA_HOSTED;
  }
  return false;
}

static inline void gpa_set_sink(Allocator allocator, GpaSinkFunction sink,
                                void *sink_context) {
  if (allocator.kind != GPA_ALLOCATOR_DEBUG || !allocator.state)
    return;
  allocator.state->sink = sink;
  allocator.state->sink_context = sink_context;
}

static inline void gpa_set_fault_handler(Allocator allocator,
                                         GpaFaultHandler handler,
                                         void *handler_context) {
  if (allocator.kind != GPA_ALLOCATOR_DEBUG || !allocator.state)
    return;
  allocator.state->fault_handler = handler;
  allocator.state->fault_context = handler_context;
}

static inline bool _gpa_deinit(GpaState *state) {
  if (!state)
    return false;
  bool leaked = _gpa_report_live(state, GPA_EVENT_LEAK);

  for (uint32_t index = 0; index < state->records_high; index++) {
    GpaRecord *record = &state->records[index];
    switch (record->kind) {
    case GPA_RECORD_UNUSED:
      break;
    case GPA_RECORD_SLOTS:
      _gpa_backing_release(state->backing, record->base, GPA_REGION_SIZE);
      break;
    case GPA_RECORD_LARGE:
    case GPA_RECORD_LARGE_QUARANTINED:
      _gpa_backing_protect(state->backing, record->base,
                           record->large.mapped_size, true);
      _gpa_backing_release(state->backing, record->base,
                           record->large.mapped_size);
      break;
    }
  }

  GpaEvent event = {.kind = GPA_EVENT_DEINIT, .count = leaked ? 1u : 0u};
  _gpa_raise(state, &event);
#if GPA_HOSTED
  if (state->owned_by_gpa)
    free(state);
#endif
  return leaked;
}

/* Takes a pointer, unlike every other entry point, because it consumes the
   handle: the state is gone afterwards, and nulling it makes a second deinit
   harmless instead of a use-after-free. */
static inline bool gpa_deinit(Allocator *allocator) {
  switch (allocator->kind) {
  case GPA_ALLOCATOR_DEBUG: {
    bool leaked = _gpa_deinit(allocator->state);
    allocator->state = nullptr;
    return leaked;
  }
  case GPA_ALLOCATOR_LIBC:
    return false;
  }
  return false;
}

/* =========================================================================
 * Section 17 — the release-swap allocator, then the public entry points
 * ====================================================================== */

/* Plain libc. Freestanding builds have no libc, so these refuse. */
static inline void *_gpa_libc_malloc(size_t size) {
#if GPA_HOSTED
  if (size > PTRDIFF_MAX)
    return nullptr; /* no object can be that large; matches the debug path */
  return malloc(size ? size : 1u); /* matches the debug allocator on zero */

#else
  (void)size;
  return nullptr;
#endif
}

static inline void *_gpa_libc_realloc(void *pointer, size_t new_size) {
#if GPA_HOSTED
  if (!new_size) {
    free(pointer);
    return nullptr;
  }
  return realloc(pointer, new_size);
#else
  (void)pointer;
  (void)new_size;
  return nullptr;
#endif
}

static inline void _gpa_libc_free(void *pointer) {
#if GPA_HOSTED
  free(pointer);
#else
  (void)pointer;
#endif
}

#if GPA_HOSTED
static inline Allocator libc_allocator(void) {
  return (Allocator){.kind = GPA_ALLOCATOR_LIBC, .state = nullptr};
}
#endif

static inline void *gpa_malloc(Allocator allocator, size_t size, GpaSite site) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return _gpa_malloc(allocator.state, size, site);
  case GPA_ALLOCATOR_LIBC:
    return _gpa_libc_malloc(size);
  }
  return nullptr;
}

static inline void *gpa_realloc(Allocator allocator, void *pointer,
                                size_t new_size, GpaSite site) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return _gpa_realloc(allocator.state, pointer, new_size, site);
  case GPA_ALLOCATOR_LIBC:
    return _gpa_libc_realloc(pointer, new_size);
  }
  return nullptr;
}

static inline void gpa_free(Allocator allocator, void *pointer) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    _gpa_free(allocator.state, pointer);
    return;
  case GPA_ALLOCATOR_LIBC:
    _gpa_libc_free(pointer);
    return;
  }
}

static inline void *gpa_calloc(Allocator allocator, size_t count, size_t size,
                               GpaSite site) {
  if (count && size > SIZE_MAX / count)
    return nullptr; /* overflow-checked, unlike a bare multiply */
  size_t total = count * size;
  void *block = gpa_malloc(allocator, total, site);
  if (block)
    _gpa_memset(block, 0, total);
  return block;
}

/* Alignment beyond GPA_ALIGNMENT comes from the large path, whose regions are
   region-aligned. Alignments above GPA_REGION_SIZE are refused. */
static inline void *gpa_malloc_aligned(Allocator allocator, size_t alignment,
                                       size_t size, GpaSite site) {
  if (!alignment || (alignment & (alignment - 1u)))
    return nullptr;
  if (alignment <= GPA_ALIGNMENT)
    return gpa_malloc(allocator, size, site);
  if (alignment > GPA_REGION_SIZE)
    return nullptr;
  size_t padded = size < GPA_REGION_SIZE ? GPA_REGION_SIZE : size;
  return gpa_malloc(allocator, padded, site);
}

/* Inspection. The libc allocator tracks nothing, so it reports nothing. */
static inline GpaSnapshot gpa_snapshot(Allocator allocator) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return _gpa_snapshot(allocator.state);
  case GPA_ALLOCATOR_LIBC:
    return (GpaSnapshot){0};
  }
  return (GpaSnapshot){0};
}

static inline bool gpa_check(Allocator allocator, GpaSnapshot taken) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return _gpa_check(allocator.state, taken);
  case GPA_ALLOCATOR_LIBC:
    return false;
  }
  return false;
}

static inline void gpa_dump(Allocator allocator) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    _gpa_dump(allocator.state);
    return;
  case GPA_ALLOCATOR_LIBC:
    return;
  }
}

static inline size_t gpa_live_count(Allocator allocator) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return _gpa_live_count(allocator.state);
  case GPA_ALLOCATOR_LIBC:
    return 0u;
  }
  return 0u;
}

static inline GpaStats gpa_stats(Allocator allocator) {
  switch (allocator.kind) {
  case GPA_ALLOCATOR_DEBUG:
    return _gpa_stats(allocator.state);
  case GPA_ALLOCATOR_LIBC:
    return (GpaStats){0};
  }
  return (GpaStats){0};
}
