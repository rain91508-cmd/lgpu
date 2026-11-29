# Block-validation phase build (M0). Blocks are native C programs;
# the firmware is cross-compiled RISC-V (firmware/Makefile).
CC ?= gcc
CFLAGS := -O2 -Wall -Wextra -Icommon

all: bin/lgpu_dma bin/lgpu_submit firmware/firmware.elf

bin/lgpu_dma: dma/lgpu_dma.c common/lgpu_block.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_submit: submission/lgpu_submit.c common/lgpu_block.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

firmware/firmware.elf:
	$(MAKE) -C firmware

clean:
	rm -rf bin
	$(MAKE) -C firmware clean

.PHONY: all clean
