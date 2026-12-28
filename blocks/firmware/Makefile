# Firmware build — same toolchain pattern as the sim phase's
# Xlgpu Spike harnesses (clang from the lavapipe reference deps).
LLVM_BIN ?= /Local/chenpeng/lavapipe-demo/deps/llvm/bin
CLANG ?= $(LLVM_BIN)/clang

ISA := rv64imafd_zicsr
CFLAGS := --target=riscv64 -march=$(ISA) -mabi=lp64d -mcmodel=medany \
          -nostdlib -static -T link.ld -I.. -O2 -Wall

firmware.elf: firmware.c start.S link.ld hal.h ../common/lgpu_block.h ../common/lgpu_m1.h ../common/lgpu_m2.h ../common/lgpu_m3.h ../common/lgpu_m4.h ../common/lgpu_m5.h ../common/lgpu_stream.h ../common/lgpu_watch.h ../common/lgpu_tg.h
	$(CLANG) $(CFLAGS) firmware.c start.S -o $@

clean:
	rm -f firmware.elf

.PHONY: clean
