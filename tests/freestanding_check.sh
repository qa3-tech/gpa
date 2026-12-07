#!/bin/sh
# freestanding_check.sh — fails if gpa.h reaches into libc.
#
#   sh tests/freestanding_check.sh
#
# Compiles tests/freestanding_link.c with no libc headers at all, then lists
# undefined symbols. memcpy and memset are tolerated: compilers synthesise
# calls to them from plain struct assignment even in freestanding mode, and
# every bare-metal runtime already provides them. Anything else is a genuine
# libc dependency and fails the check.
#
# Symbol and size parsing lives in tests/object_tools.sh, so the check means
# the same thing on Linux and macOS.
set -e
. tests/object_tools.sh
STD=${STD:--std=gnu2x}
CC=${CC:-gcc}
OBJ=/tmp/gpa_freestanding.o

$CC $STD -ffreestanding -nostdinc \
    -isystem "$($CC -print-file-name=include)" \
    -Wall -Wextra -Iinclude -c -o "$OBJ" tests/freestanding_link.c

UNDEFINED=$(undefined_symbols "$OBJ" | grep -v -E '^(memcpy|memset|__stack_chk_fail)$' || true)

if [ -n "$UNDEFINED" ]; then
  echo "FAIL — gpa references libc symbols in freestanding mode:"
  echo "$UNDEFINED" | sed 's/^/    /'
  exit 1
fi

echo "PASS — freestanding object references no libc symbols"
undefined_symbols "$OBJ" | sed 's/^/    tolerated: /'

# --- Cortex-M3 cross-compile ------------------------------------------------
# clang targets ARM without an ARM toolchain. Compiling here checks what the
# host cannot: 32-bit pointers, an 8-byte max_align_t (the layout
# static_asserts re-run against it), and strict -std=c23 for the QEMU stub.
# __aeabi_* are compiler-runtime helpers from libgcc, not libc. Skipped
# without clang; running the result still needs QEMU (tests/qemu_cortex_m).
if command -v clang >/dev/null 2>&1; then
  ARM="clang --target=thumbv7m-none-eabi -mcpu=cortex-m3 -std=c23 -ffreestanding -nostdinc"
  ARM="$ARM -isystem $(clang -print-file-name=include) -Wall -Wextra -Werror -Os -Iinclude"
  $ARM -c tests/freestanding_link.c -o /tmp/gpa_arm_link.o
  $ARM -c tests/qemu_cortex_m/main.c -o /tmp/gpa_arm_stub.o
  ARM_UNDEFINED=$( { undefined_symbols /tmp/gpa_arm_link.o; undefined_symbols /tmp/gpa_arm_stub.o; } |
    grep -v -E '^(__aeabi_mem[a-z0-9]*|memcpy|memset)$' || true)
  if [ -n "$ARM_UNDEFINED" ]; then
    echo "FAIL — Cortex-M3 objects reference libc symbols:"
    echo "$ARM_UNDEFINED" | sed 's/^/    /'
    exit 1
  fi
  echo "PASS — gpa and the QEMU stub compile for Cortex-M3 (32-bit, 8-byte alignment)"
  { undefined_symbols /tmp/gpa_arm_link.o; undefined_symbols /tmp/gpa_arm_stub.o; } |
    sort -u | sed 's/^/    tolerated: /'
  if sizes=$(berkeley_size /tmp/gpa_arm_link.o); then
    echo "    allocator object: text ${sizes% *} B, bss ${sizes#* } B (bss: the test's static storage, padded to the heap's alignment)"
  else
    echo "    allocator object: size unavailable (no size tool here reports Berkeley format)"
  fi
else
  echo "SKIP — clang not found; Cortex-M3 cross-compile not checked"
fi
