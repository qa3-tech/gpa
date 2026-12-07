# Makefile — fallback build for anyone without c2, plus the steps c2 does
# not run: sanitizers, the freestanding link check and the switch matrix.
# With c2 installed:  c2 build -m debug && ./build/debug/test_gpa
# Mirrors what project.yaml describes (https://github.com/qa3-tech/compile-commands).
CC      ?= gcc
# gcc 14+ accepts -std=c23; gcc 13 needs -std=c2x. Override: make STD=-std=c2x
STD      ?= -std=c23
WARN     = -Wall -Wextra -Werror
INCLUDE  = -Iinclude -Itests -Ivendor/testcracks-0.2.0/include
SOURCES  = tests/main.c tests/suite_core.c tests/suite_embedded.c \
           tests/suite_freestanding.c tests/second_tu.c \
           vendor/testcracks-0.2.0/src/testcracks.c

# freestanding_link.c and qemu_cortex_m/ are deliberately absent: the first
# has no main, the second targets bare metal. See tests/main.c.

.PHONY: all test sanitize freestanding matrix check clean

all: build/test_gpa

build/test_gpa: $(SOURCES) include/gpa.h
	@mkdir -p build
	$(CC) $(STD) $(WARN) $(INCLUDE) $(SOURCES) -o $@ -pthread -lm

test: build/test_gpa
	./build/test_gpa

sanitize: $(SOURCES) include/gpa.h
	@mkdir -p build
	$(CC) $(STD) $(WARN) $(INCLUDE) -g -fsanitize=address,undefined $(SOURCES) -pthread -lm \
	  -o build/test_gpa_asan
	./build/test_gpa_asan
	$(CC) $(STD) $(WARN) $(INCLUDE) -g -fsanitize=thread $(SOURCES) \
	  -o build/test_gpa_tsan -pthread -lm
	./build/test_gpa_tsan --parallel

freestanding:
	sh tests/freestanding_check.sh

matrix:
	sh tests/config_matrix.sh

# Everything verifiable on a hosted machine.
check: test sanitize freestanding matrix
	@echo
	@echo "all hosted verification passed"
	@echo "NOT verified here: bare metal (see tests/qemu_cortex_m/main.c)"

clean:
	rm -rf build
