#!/bin/sh
# object_tools.sh — read object files the same way on Linux and macOS.
# Sourced by tests/freestanding_check.sh and tests/config_matrix.sh.
#
# Two platform differences, both silent if ignored:
#   nm    GNU prints "U memcpy"; Apple prints "_memcpy". Mach-O also puts an
#         underscore in front of every C symbol; ELF does not.
#   size  GNU prints "text data bss"; Apple prints Mach-O segments
#         ("__TEXT __DATA __OBJC"), so a fixed column reads the wrong field.

# Prints the undefined C symbols of OBJECT, one per line, under their C
# names. Strips the Mach-O underscore only from non-ELF objects on Darwin, so
# ELF cross objects (__aeabi_memclr) keep their names.
undefined_symbols() {
  object=$1
  strip_underscore=0
  magic=$(od -An -tx1 -N4 "$object" | tr -d ' \n')
  if [ "$magic" != "7f454c46" ] && [ "$(uname -s)" = "Darwin" ]; then
    strip_underscore=1
  fi
  nm -u "$object" 2>/dev/null |
    awk -v strip="$strip_underscore" '
      NF == 0 || $NF ~ /:$/ { next }          # blank lines and file headers
      { name = $NF; if (strip == 1) sub(/^_/, "", name); print name }'
}

# Prints "TEXT BSS" for OBJECT in bytes, or nothing when no size tool here
# reports Berkeley format. Never guesses a column.
berkeley_size() {
  for tool in llvm-size llvm-size-18 size; do
    command -v "$tool" >/dev/null 2>&1 || continue
    output=$("$tool" -B "$1" 2>/dev/null) || continue
    [ "$(echo "$output" | awk 'NR == 1 { print $1 }')" = "text" ] || continue
    echo "$output" | awk 'NR == 2 { print $1, $3 }'
    return 0
  done
  return 1
}
