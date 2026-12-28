# Block-validation phase build (M0 + M1). Blocks are native C
# programs; the firmware is cross-compiled RISC-V (firmware/Makefile).
# -ffp-contract=off everywhere: the setup/interp float sequences are
# pinned op-by-op (calc_coef4, generate_viewport) and must not be
# silently contracted into FMAs by the host compiler.
CC ?= gcc
CFLAGS := -O2 -Wall -Wextra -Icommon -ffp-contract=off

# Berkeley SoftFloat (Release 3e) -- the fixed-function blocks'
# soft-FP core: a pinned third-party checkout, used unmodified and
# never vendored (third_party/PINS.yaml). Only the binary32 subset
# the blocks use is built, with SoftFloat's own host platform
# configuration (the 8086 specialization: generic C, so the library
# itself contains no host FP instructions). GEOM/TEX/RT/BE link
# it; SH, firmware, and host SW do not.
SOFTFLOAT_DIR ?= /Local/chenpeng/berkeley-softfloat-3
SF_INC := -I$(SOFTFLOAT_DIR)/build/Linux-x86_64-GCC \
          -I$(SOFTFLOAT_DIR)/source/8086 \
          -I$(SOFTFLOAT_DIR)/source/include
SF_LIB := build/liblgpu_softfloat.a
SF_SRC := f32_add f32_sub f32_mul f32_div f32_mulAdd f32_eq f32_le \
          f32_lt f32_roundToInt f32_to_i32_r_minMag i32_to_f32 \
          ui32_to_f32 softfloat_state softfloat_raiseFlags \
          s_addMagsF32 s_subMagsF32 s_mulAddF32 s_normRoundPackToF32 \
          s_roundPackToF32 s_normSubnormalF32Sig s_propagateNaNF32UI \
          s_approxRecip32_1 s_approxRecip_1Ks s_roundToI32 \
          s_shiftRightJam32 s_shiftRightJam64 s_shortShiftRightJam64
# Source resolution matches the validated build: the 8086
# specialization directory first, then the generic sources.
SF_SRCS := $(foreach n,$(SF_SRC),$(firstword \
             $(wildcard $(SOFTFLOAT_DIR)/source/8086/$(n).c) \
             $(SOFTFLOAT_DIR)/source/$(n).c))

$(SF_LIB): common/lgpu_sfp.h $(SF_SRCS)
	@mkdir -p build
	rm -rf build/sfobj && mkdir -p build/sfobj
	for f in $(SF_SRCS); do \
	  $(CC) -O2 -Werror-implicit-function-declaration \
	    -DSOFTFLOAT_FAST_INT64 $(SF_INC) -c $$f \
	    -o build/sfobj/$$(basename $$f .c).o || exit 1; \
	done
	ar rcs $@ build/sfobj/*.o

BINS := bin/lgpu_dma bin/lgpu_submit bin/lgpu_submit_draw \
        bin/lgpu_fe bin/lgpu_comp bin/lgpu_mem bin/lgpu_wsi \
        bin/lgpu_geom bin/lgpu_rast bin/lgpu_sh bin/lgpu_be \
        bin/lgpu_submit2 bin/lgpu_fe2 bin/lgpu_comp2 bin/lgpu_mem2 \
        bin/lgpu_geom2 bin/lgpu_rast2 bin/lgpu_be2 bin/lgpu_tex bin/lgpu_tex_refd \
        bin/lgpu_submit3 bin/lgpu_fe3 bin/lgpu_comp3 bin/lgpu_mem3 \
        bin/lgpu_submit4 bin/lgpu_fe4 bin/lgpu_comp4 bin/lgpu_mem4 \
        bin/lgpu_readback4 bin/lgpu_rt \
        bin/lgpu_submit5 bin/lgpu_fe5 bin/lgpu_comp5 bin/lgpu_mem5 \
        bin/lgpu_tg

all: $(BINS) firmware/firmware.elf

bin/lgpu_dma: dma/lgpu_dma.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m4.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_submit: submission/lgpu_submit.c common/lgpu_block.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

bin/lgpu_submit_draw: submission/lgpu_submit_draw.c common/lgpu_block.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

bin/lgpu_fe: host/lgpu_fe.c common/lgpu_block.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_comp: host/lgpu_comp.c common/lgpu_block.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_mem: host/lgpu_mem.c common/lgpu_block.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_wsi: host/lgpu_wsi.c host/stb_image_write.h common/lgpu_block.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) -Ihost $< -o $@

bin/lgpu_geom: geom/lgpu_geom.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h common/lgpu_sfp.h $(SF_LIB)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SF_INC) $< -o $@ $(SF_LIB) -lm

bin/lgpu_rast: rast/lgpu_rast.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_sh: sh/lgpu_sh.c sh/lp_lgpu_interp.c sh/lp_lgpu_interp.h sh/lgpu_enc.h common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h common/lgpu_m2.h common/lgpu_m3.h common/lgpu_m4.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) -Ish sh/lgpu_sh.c sh/lp_lgpu_interp.c -o $@ -lm

bin/lgpu_be: be/lgpu_be.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h common/lgpu_sfp.h $(SF_LIB)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SF_INC) $< -o $@ $(SF_LIB)

bin/lgpu_submit2: submission/lgpu_submit2.c common/lgpu_block.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

bin/lgpu_fe2: host/lgpu_fe2.c common/lgpu_block.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_comp2: host/lgpu_comp2.c common/lgpu_block.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_mem2: host/lgpu_mem2.c common/lgpu_block.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_submit3: submission/lgpu_submit3.c common/lgpu_block.h common/lgpu_m2.h common/lgpu_m3.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

bin/lgpu_fe3: host/lgpu_fe3.c common/lgpu_block.h common/lgpu_m2.h common/lgpu_m3.h
	@mkdir -p bin
	$(CC) $(CFLAGS) -Icommon $< -o $@

bin/lgpu_fe4: host/lgpu_fe4.c common/lgpu_block.h common/lgpu_m4.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_comp3: host/lgpu_comp3.c common/lgpu_block.h common/lgpu_m2.h common/lgpu_m3.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_mem3: host/lgpu_mem3.c common/lgpu_block.h common/lgpu_m2.h common/lgpu_m3.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_geom2: geom/lgpu_geom2.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h common/lgpu_sfp.h $(SF_LIB)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SF_INC) $< -o $@ $(SF_LIB) -lm

bin/lgpu_rast2: rast/lgpu_rast2.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_be2: be/lgpu_be2.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h common/lgpu_sfp.h $(SF_LIB)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SF_INC) $< -o $@ $(SF_LIB)

bin/lgpu_tex: tex/lgpu_tex.c tex/lgpu_tex_sample.c tex/lgpu_tex_sample.h tex/build_tex.py common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h common/lgpu_m3.h
	@mkdir -p bin
	tex/build_tex.sh

bin/lgpu_tex_refd: checker/tex_refd.c checker/build_refd.py common/lgpu_m2.h
	@mkdir -p bin
	checker/build_refd.sh

# Prerequisites mirror firmware/Makefile's list: without them
# this rule is satisfied by any stale elf and the sub-make never
# runs (a stale-firmware gate failure was chased to exactly this).
firmware/firmware.elf: firmware/firmware.c firmware/start.S \
		firmware/link.ld firmware/hal.h common/lgpu_block.h \
		common/lgpu_m1.h common/lgpu_m2.h common/lgpu_m3.h \
		common/lgpu_m4.h common/lgpu_m5.h common/lgpu_stream.h common/lgpu_watch.h \
		common/lgpu_tg.h
	$(MAKE) -C firmware

clean:
	rm -rf bin
	$(MAKE) -C firmware clean

.PHONY: all clean

bin/lgpu_submit4: submission/lgpu_submit4.c common/lgpu_block.h common/lgpu_m4.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

bin/lgpu_comp4: host/lgpu_comp4.c common/lgpu_block.h common/lgpu_m4.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_mem4: host/lgpu_mem4.c common/lgpu_block.h common/lgpu_m4.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_readback4: host/lgpu_readback4.c common/lgpu_block.h common/lgpu_m4.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_rt: rt/lgpu_rt.c rt/lgpu_trav.c rt/lgpu_trav.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m5.h common/lgpu_sfp.h $(SF_LIB)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SF_INC) -Irt rt/lgpu_rt.c rt/lgpu_trav.c -o $@ $(SF_LIB) -lm

bin/lgpu_fe5: host/lgpu_fe5.c common/lgpu_block.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lm

bin/lgpu_comp5: host/lgpu_comp5.c common/lgpu_block.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_mem5: host/lgpu_mem5.c host/invert_mat4x4.inc common/lgpu_block.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lm

bin/lgpu_submit5: submission/lgpu_submit5.c common/lgpu_block.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lpthread

# TG (ADR-0016): integer FXP core, no SoftFloat link.
bin/lgpu_tg: geom/lgpu_tg.c geom/lgpu_tg_core.h common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h common/lgpu_tg.h
	@mkdir -p bin
	$(CC) $(CFLAGS) geom/lgpu_tg.c -o $@
