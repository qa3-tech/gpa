#!/bin/sh
# run_all.sh — everything verifiable on a hosted machine.
#
#   sh tests/run_all.sh
#   STD=-std=c2x sh tests/run_all.sh     # gcc 13 and older
#
# NOT covered here: bare-metal target behaviour. See tests/qemu_cortex_m/main.c,
# which is a stub and has never been run.
set -e
CC=${CC:-gcc}
STD=${STD:--std=gnu2x}
INCLUDE="-Iinclude -Itests -Ivendor/testcracks-0.2.0/include"
SUITE="tests/main.c tests/suite_core.c tests/suite_embedded.c tests/suite_freestanding.c tests/second_tu.c vendor/testcracks-0.2.0/src/testcracks.c"

echo "== test suite =="
$CC $STD -Wall -Wextra -Werror $INCLUDE $SUITE -o /tmp/gpa_test -pthread -lm
/tmp/gpa_test

echo
echo "== sanitizers =="
$CC $STD -Wall -Wextra -Werror -g $INCLUDE -fsanitize=address,undefined $SUITE -o /tmp/gpa_asan -pthread -lm
/tmp/gpa_asan >/dev/null && echo "  ASan + UBSan clean"
$CC $STD -Wall -Wextra -Werror -g $INCLUDE -fsanitize=thread $SUITE -o /tmp/gpa_tsan -pthread -lm
/tmp/gpa_tsan --parallel >/dev/null && echo "  TSan clean (suites in parallel)"

echo
echo "== freestanding link check =="
sh tests/freestanding_check.sh

echo
echo "== switch matrix =="
sh tests/config_matrix.sh

echo
echo "all hosted verification passed"
echo "NOT verified here: bare metal (see tests/qemu_cortex_m/main.c)"
