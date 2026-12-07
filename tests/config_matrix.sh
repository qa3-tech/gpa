#!/bin/sh
# config_matrix.sh — build and run the test suite under each feature switch.
#
#   sh tests/config_matrix.sh
#   STD=-std=c2x sh tests/config_matrix.sh     # gcc 13 and older
#
# A switch that only compiles in the default configuration is not a switch.
# This caught a real bug: with GPA_QUARANTINE=0 a double free degraded to an
# unknown-pointer report, because the region was unmapped the moment it
# emptied.
#
# SCOPE
# -----
# Only the feature switches vary here. Region size is deliberately NOT varied
# from the command line: tests/suite_freestanding.c fixes its own
# GPA_REGION_SIZE at 512, so a global -DGPA_REGION_SIZE would collide with it.
# Region sizes are covered instead by that suite (512) and by every other
# suite (the 4096 default). To test a third size, edit the define at the top
# of suite_freestanding.c and re-run.

set -e
. tests/object_tools.sh
CC=${CC:-gcc}
STD=${STD:--std=gnu2x}
FLAGS="$STD -Wall -Wextra -Wshadow -Werror -O1 -Iinclude -Itests -Ivendor/testcracks-0.2.0/include"
SUITE="tests/main.c tests/suite_core.c tests/suite_embedded.c tests/suite_freestanding.c tests/second_tu.c vendor/testcracks-0.2.0/src/testcracks.c"
FAILED=0

run() {
  name="$1"
  shift
  if ! $CC $FLAGS "$@" $SUITE -o /tmp/gpa_matrix -pthread -lm 2>/tmp/gpa_matrix_err; then
    printf '  FAIL  %s (did not compile)\n' "$name"
    head -10 /tmp/gpa_matrix_err | sed 's/^/          /'
    FAILED=1
    return
  fi
  if /tmp/gpa_matrix >/tmp/gpa_matrix_out 2>&1; then
    printf '  PASS  %-30s %s\n' "$name" "$(tail -1 /tmp/gpa_matrix_out)"
  else
    printf '  FAIL  %s\n' "$name"
    grep -E 'FAIL|Expected' /tmp/gpa_matrix_out | head -6 | sed 's/^/          /'
    FAILED=1
  fi
}

echo "Switch matrix"
run "all features (default)"
run "no call sites"           -DGPA_CALL_SITES=0
run "no quarantine"           -DGPA_QUARANTINE=0
run "no poison"               -DGPA_POISON=0
run "no sites, no quarantine" -DGPA_CALL_SITES=0 -DGPA_QUARANTINE=0
run "minimum viable"          -DGPA_CALL_SITES=0 -DGPA_QUARANTINE=0 -DGPA_POISON=0

echo
# Measured on the Cortex-M3 object: the figure that matters for embedded use,
# and one the same tool reads the same way on every host.
echo "Footprint — allocator alone, Cortex-M3, 512-byte regions, -Os"
if command -v clang >/dev/null 2>&1; then
  ARM="clang --target=thumbv7m-none-eabi -mcpu=cortex-m3 -std=c23 -ffreestanding -nostdinc"
  ARM="$ARM -isystem $(clang -print-file-name=include) -Os -Iinclude"
  printf '  %-46s %8s %8s\n' "configuration" "text" "bss"
  for cfg in "all:" \
             "no-sites:-DGPA_CALL_SITES=0" \
             "no-quarantine:-DGPA_QUARANTINE=0" \
             "minimal:-DGPA_CALL_SITES=0 -DGPA_QUARANTINE=0 -DGPA_POISON=0"
  do
    label=${cfg%%:*}
    defines=${cfg#*:}
    $ARM $defines -c tests/freestanding_link.c -o /tmp/gpa_fp.o 2>/dev/null
    if sizes=$(berkeley_size /tmp/gpa_fp.o); then
      printf '  %-46s %8s %8s\n' "$label" "${sizes% *}" "${sizes#* }"
    else
      printf '  %-46s %s\n' "$label" "size unavailable (no Berkeley-format size tool)"
    fi
  done
  echo "  (bss is the test's static storage: GpaState plus the device heap; the"
  echo "   heap's 512-byte alignment pads it, so small state changes do not show)"
else
  echo "  skipped: clang not found"
fi

echo
if [ "$FAILED" = 0 ]; then
  echo "matrix clean"
else
  echo "MATRIX FAILURES"
  exit 1
fi
