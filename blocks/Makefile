# Block-validation phase build (M0 + M1). Blocks are native C
# programs; the firmware is cross-compiled RISC-V (firmware/Makefile).
# -ffp-contract=off everywhere: the setup/interp float sequences are
# pinned op-by-op (calc_coef4, generate_viewport) and must not be
# silently contracted into FMAs by the host compiler.
CC ?= gcc
CFLAGS := -O2 -Wall -Wextra -Icommon -ffp-contract=off

BINS := bin/lgpu_dma bin/lgpu_submit bin/lgpu_submit_draw \
        bin/lgpu_fe bin/lgpu_comp bin/lgpu_mem bin/lgpu_wsi \
        bin/lgpu_geom bin/lgpu_rast bin/lgpu_sh bin/lgpu_be \
        bin/lgpu_submit2 bin/lgpu_fe2 bin/lgpu_comp2 bin/lgpu_mem2 \
        bin/lgpu_geom2 bin/lgpu_rast2 bin/lgpu_be2 bin/lgpu_tex bin/lgpu_tex_refd \
        bin/lgpu_submit3 bin/lgpu_fe3 bin/lgpu_comp3 bin/lgpu_mem3 \
        bin/lgpu_submit4 bin/lgpu_fe4 bin/lgpu_comp4 bin/lgpu_mem4 \
        bin/lgpu_readback4 bin/lgpu_rt \
        bin/lgpu_submit5 bin/lgpu_fe5 bin/lgpu_comp5 bin/lgpu_mem5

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

bin/lgpu_geom: geom/lgpu_geom.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lm

bin/lgpu_rast: rast/lgpu_rast.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_sh: sh/lgpu_sh.c sh/lp_lgpu_interp.c sh/lp_lgpu_interp.h sh/lgpu_enc.h common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h common/lgpu_m2.h common/lgpu_m3.h common/lgpu_m4.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) -Ish sh/lgpu_sh.c sh/lp_lgpu_interp.c -o $@ -lm

bin/lgpu_be: be/lgpu_be.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m1.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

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

bin/lgpu_geom2: geom/lgpu_geom2.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@ -lm

bin/lgpu_rast2: rast/lgpu_rast2.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

bin/lgpu_be2: be/lgpu_be2.c common/lgpu_block.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m2.h
	@mkdir -p bin
	$(CC) $(CFLAGS) $< -o $@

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
		common/lgpu_m4.h common/lgpu_m5.h common/lgpu_stream.h common/lgpu_watch.h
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

bin/lgpu_rt: rt/lgpu_rt.c rt/lgpu_trav.c rt/lgpu_trav.h common/lgpu_bus.h common/lgpu_stream.h common/lgpu_watch.h common/lgpu_log.h common/lgpu_m5.h
	@mkdir -p bin
	$(CC) $(CFLAGS) -Irt rt/lgpu_rt.c rt/lgpu_trav.c -o $@ -lm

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
