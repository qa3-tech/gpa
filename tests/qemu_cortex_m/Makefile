# Makefile — STUB. Requires gcc-arm-none-eabi and qemu-system-arm.
#   make        build gpa_test.elf
#   make run    run under QEMU (Ctrl-A then X to quit)
#   make size   report footprint
#   make debug  run halted, ready for arm-none-eabi-gdb on :1234
CC      = arm-none-eabi-gcc
CFLAGS  = -std=gnu2x -mcpu=cortex-m3 -mthumb -ffreestanding -nostdlib \
          -O1 -g -Wall -Wextra -I../../include
# -lgcc: -nostdlib drops libgcc, but the compiler still emits calls to its
# helpers (__aeabi_memclr and friends) for struct initialisation.
LDFLAGS = -T linker.ld
LDLIBS  = -lgcc
SOURCES = startup.c main.c

gpa_test.elf: $(SOURCES) linker.ld ../../include/gpa.h
	$(CC) $(CFLAGS) $(LDFLAGS) $(SOURCES) $(LDLIBS) -o $@

run: gpa_test.elf
	qemu-system-arm -M lm3s6965evb -nographic -semihosting -kernel $<

debug: gpa_test.elf
	qemu-system-arm -M lm3s6965evb -nographic -semihosting -kernel $< -S -s

size: gpa_test.elf
	arm-none-eabi-size $<
	arm-none-eabi-nm --size-sort -S $< | tail -20

# Footprint of each switch, on the target rather than on x86-64.
minimal: $(SOURCES)
	$(CC) $(CFLAGS) -DGPA_CALL_SITES=0 -DGPA_QUARANTINE=0 -DGPA_POISON=0 $(LDFLAGS) $(SOURCES) $(LDLIBS) -o gpa_test_minimal.elf
	arm-none-eabi-size gpa_test.elf gpa_test_minimal.elf

clean:
	rm -f *.elf
