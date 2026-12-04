// lgpu_be.c — Render Backends block (ZS.ROP.WB), M1 form.
//
// Consumes lgpu_be_req from Q_BE:
//   CLEAR (from the firmware): fill the framebuffer region in GPU
//     space with the packed clear color (the load action of the
//     render pass, in the backend's hands at this partition).
//   FRAG (from SH): one stamp of rtwrite results. ZS runs first:
//     the triangle pipeline has NO depth attachment and depth test
//     disabled, so ZS passes every covered lane and the depth tile
//     region is untouched (zero depth traffic — recorded in stats
//     and the M1 report; depth-tested draws are later scope).
//     ROP then packs R8G8B8A8_UNORM (no blending: blend disabled,
//     write mask RGBA — the S2-supported state) and writes the
//     resident tile color buffer. When a tile's fragment count
//     reaches the tileinfo stamp count, WB flushes the tile buffer
//     to the framebuffer region and marks the tile done.
//
// Tiles are resident one at a time: the firmware's D2 queue is
// drained sequentially at M1 (single slice instance), and this
// block loads the resident tile from the framebuffer on first
// touch after a flush.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m1.h"
#include "../common/lgpu_sfp.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"

/* Bus v2: the stats counters live in GPU space and are reached
 * by typed read-modify-write transactions at their offsets. */
static uint64_t stats_off;

static uint64_t stat_get(unsigned i) {
  return lgpu_bus_rd64(LGPU_BUS_GPU,
                       stats_off + offsetof(struct lgpu_stats, c) + 8u * i);
}
static void stat_set(unsigned i, uint64_t v) {
  lgpu_bus_wr64(LGPU_BUS_GPU,
                stats_off + offsetof(struct lgpu_stats, c) + 8u * i, v);
}
static void stat_inc(unsigned i) { stat_set(i, stat_get(i) + 1); }
static void stat_add(unsigned i, uint64_t d) {
  stat_set(i, stat_get(i) + d);
}

// R8G8B8A8_UNORM pack, util_format_pack_rgba semantics for UNORM:
// clamp to [0,1], scale by 255, round to nearest. All arithmetic
// is soft-FP (lgpu_sfp.h): this block has no FPU.
static uint8_t pack_unorm(float f) {
  const uint32_t fb = lgpu_sfp_bits(f);
  if (!lgpu_sf_lt(LGPU_SF_0, fb)) return 0;      // NaN and <= 0 -> 0
  if (!lgpu_sf_lt(fb, LGPU_SF_1)) return 255;
  /* llvmpipe's float->unorm conversion (gallivm lp_bld_conv.c)
   * scales by 255 and rounds with lp_build_iround --
   * round-to-nearest-EVEN (SSE2). The M2-era (f*255 + 0.5f)
   * truncation rounds half-UP and differs on exact .5 ties
   * (f*255 landing on k+0.5 in f32): the M3 fractal gate met
   * seven such pixels. lgpu_sf_rint_i32 uses SoftFloat's
   * nearest-even round-to-int, mirroring gallivm. */
  return (uint8_t)lgpu_sf_rint_i32(lgpu_sf_mul(fb, LGPU_SF_255));
}

static int resident_tile = -1;  // tile_id currently in the tile buffer

static void tile_load(uint32_t tile_id, uint32_t tx, uint32_t ty) {
  for (uint32_t y = 0; y < LGPU_TILE; y++) {
    uint32_t gy = ty * LGPU_TILE + y;
    if (gy >= LGPU_FB_H) break;
    lgpu_bus_copy(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC + (uint64_t)y * LGPU_TILE * 4,
                  LGPU_BUS_GPU,
                  LGPU_GPU_OFF_FB + ((uint64_t)gy * LGPU_FB_W + (uint64_t)tx * LGPU_TILE) * 4,
                  LGPU_TILE * 4);
  }
  resident_tile = (int)tile_id;
}

static void tile_flush(uint32_t tx, uint32_t ty) {
  const uint32_t w = (tx + 1) * LGPU_TILE <= LGPU_FB_W
                         ? LGPU_TILE : LGPU_FB_W - tx * LGPU_TILE;
  for (uint32_t y = 0; y < LGPU_TILE; y++) {
    uint32_t gy = ty * LGPU_TILE + y;
    if (gy >= LGPU_FB_H) break;
    lgpu_bus_copy(LGPU_BUS_GPU,
                  LGPU_GPU_OFF_FB + ((uint64_t)gy * LGPU_FB_W + (uint64_t)tx * LGPU_TILE) * 4,
                  LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC + (uint64_t)y * LGPU_TILE * 4,
                  (uint64_t)w * 4);
  }
  resident_tile = -1;
}

static void do_clear(const struct lgpu_be_req *r) {
  uint8_t px[4];
  for (int c = 0; c < 4; c++) {
    float f;
    memcpy(&f, &r->colors[0][c], 4);
    px[c] = pack_unorm(f);
  }
  uint32_t word;
  memcpy(&word, px, 4);
  // Fill through a bounded staging buffer of the packed word.
  {
    uint32_t stage[64];
    for (unsigned i = 0; i < 64; i++) stage[i] = word;
    const uint64_t total = (uint64_t)LGPU_FB_W * LGPU_FB_H * 4;
    uint64_t done = 0;
    while (done < total) {
      uint64_t n = total - done;
      if (n > sizeof(stage)) n = sizeof(stage);
      lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_FB + done, stage, n);
      done += n;
    }
  }
  // Depth region: the pass has no depth attachment; the depth tile
  // buffer is initialized to 1.0f for form (never read at M1).
  {
    float stage[64];
    for (unsigned i = 0; i < 64; i++) stage[i] = 1.0f;
    const uint64_t total = (uint64_t)LGPU_TILE * LGPU_TILE * 4;
    uint64_t done = 0;
    while (done < total) {
      uint64_t n = total - done;
      if (n > sizeof(stage)) n = sizeof(stage);
      lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_TILED + done, stage, n);
      done += n;
    }
  }
  resident_tile = -1;
  stat_inc(LGPU_STAT_REQ);
}

static void do_frag(const struct lgpu_be_req *r) {
  const uint64_t ti_off = LGPU_GPU_OFF_TILEINFO +
      (uint64_t)r->tile_id * sizeof(struct lgpu_tileinfo);
  if (lgpu_bus_rd32(LGPU_BUS_GPU,
                    ti_off + offsetof(struct lgpu_tileinfo, state)) !=
      LGPU_TILE_OPEN) {
    LGPU_ERR("lgpu_be: FRAG for non-open tile %u\n", r->tile_id);
    stat_inc(LGPU_STAT_ERR);
    return;
  }
  const uint32_t ti_tx = lgpu_bus_rd32(LGPU_BUS_GPU,
      ti_off + offsetof(struct lgpu_tileinfo, tx));
  const uint32_t ti_ty = lgpu_bus_rd32(LGPU_BUS_GPU,
      ti_off + offsetof(struct lgpu_tileinfo, ty));
  if (resident_tile != (int)r->tile_id) tile_load(r->tile_id, ti_tx, ti_ty);
  // ZS: depth test disabled in this pipeline — every covered lane
  // passes; counted so the gate can see the stage ran.
  uint32_t lanes = 0;
  for (unsigned l = 0; l < 16; l++) {
    if (!(r->mask & (1u << l))) continue;
    lanes++;
    const unsigned dx = (l & 1) + ((l & 4) >> 1);
    const unsigned dy = ((l & 2) >> 1) + ((l & 8) >> 2);
    const uint64_t dst_off = LGPU_GPU_OFF_TILEC +
        ((uint64_t)(r->stamp_y - ti_ty * LGPU_TILE + dy) * LGPU_TILE +
         (r->stamp_x - ti_tx * LGPU_TILE + dx)) * 4;
    uint8_t px[4];
    for (int c = 0; c < 4; c++) {
      float f;
      memcpy(&f, &r->colors[l][c], 4);
      px[c] = pack_unorm(f);
    }
    lgpu_bus_write(LGPU_BUS_GPU, dst_off, px, sizeof(px));
  }
  stat_add(LGPU_STAT_STAMPS, lanes);   // ZS-passed + ROP-committed lanes
  stat_inc(LGPU_STAT_ITEMS);
  uint32_t seen = lgpu_bus_rd32(LGPU_BUS_GPU,
      ti_off + offsetof(struct lgpu_tileinfo, frags_seen)) + 1;
  lgpu_bus_wr32(LGPU_BUS_GPU,
                ti_off + offsetof(struct lgpu_tileinfo, frags_seen), seen);
  lgpu_bus_fence();
  if (seen == lgpu_bus_rd32(LGPU_BUS_GPU,
                            ti_off + offsetof(struct lgpu_tileinfo, n_stamps))) {
    tile_flush(ti_tx, ti_ty);
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ti_off + offsetof(struct lgpu_tileinfo, state),
                  LGPU_TILE_DONE);
    stat_inc(LGPU_STAT_TILES);
  }
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_be <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_sfp_init();
  lgpu_bus_watch_set_self(LGPU_BLK_BE);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_BE;

  const uint64_t ring_off = LGPU_GPU_OFF_Q_BE;
  const uint64_t slots_base = ring_off + sizeof(struct lgpu_ring_hdr);

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 1);
  LGPU_LOG(BE, "lgpu_be: ready\n");
  for (;;) {
    // Work arrives on two paths (fabric stage 1): firmware
    // requests (CLEAR) on the Q_BE residue ring below, and SH
    // fragments on the FRAG1 stream tunnel. The residue ring is
    // checked first each pass; whichever path produced a record,
    // it is fully processed before the next look. When both are
    // empty the loop sleeps in the fabric watch on the residue
    // head (stage 2): a firmware CLEAR post trips it through
    // the Spike hook, and the backstop bounds how long a FRAG1
    // arrival can go unnoticed.
    uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, tail));
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, head));
    if (tail == head) {
      struct lgpu_be_req fr;
      if (!lgpu_bus_stream_try_pop(LGPU_TUN_FRAG1, &fr)) {
        lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_BE_QBE));
        continue;
      }
      if (fr.type != LGPU_BE_FRAG) {
        LGPU_ERR("lgpu_be: HARD ERROR: non-FRAG record %u on FRAG1 "
                 "tunnel\n", fr.type);
        stat_inc(LGPU_STAT_ERR);
        lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4,
                        0xDEAD);
        return 1;
      }
      do_frag(&fr);
      continue;
    }
    uint32_t n_entries = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
    struct lgpu_be_req r;
    lgpu_bus_read(LGPU_BUS_GPU,
                  slots_base + (uint64_t)(tail % n_entries) * sizeof(r),
                  &r, sizeof(r));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ring_off + offsetof(struct lgpu_ring_hdr, tail), tail + 1);
    if (r.type == LGPU_BE_CLEAR) {
      do_clear(&r);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 55);  // CLEAR dispatch seq (firmware-side)
    } else if (r.type == LGPU_BE_FRAG) {
      do_frag(&r);
    } else {
      LGPU_ERR("lgpu_be: HARD ERROR: unknown req type %u\n", r.type);
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 0xDEAD);
      return 1;
    }
  }
  return 0;
}
