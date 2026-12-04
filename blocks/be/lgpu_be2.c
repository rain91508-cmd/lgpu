// lgpu_be2.c — Back-End block (ZS.ROP.WB), M2 form.
//
// Consumes lgpu_be2_req from Q2_BE:
//   CLEAR2 — fill the framebuffer with the clear color and, when
//            the pass has a depth attachment (depth_mode enable),
//            the depth image with the clear depth.
//   FRAG2  — one 4x4 stamp of fragment results from SH. ZS runs
//            here, in the resident tile: when the fragment's
//            depth_mode enables depth, each covered lane's depth
//            is tested against the tile's depth buffer (pipe
//            compare funcs) and written back on pass when the
//            mode's write bit is set; passing lanes' colors are
//            packed R8G8B8A8_UNORM (M1's pack) into the color
//            tile. This is F3's exercised function list: depth
//            test + depth write in the tile, depth flush at WB.
//   FLUSH  — the firmware's D2 completion token for a tile (its
//            fragments are all ahead of this record in the ring):
//            flush the resident tile if it is this one, and count
//            the tile complete (the firmware drains on the count).
// A tile switch on FRAG2 also flushes the outgoing tile (color
// and, if loaded, depth). Tile geometry derives from tile_id
// (tx = id % LGPU_TILES_X, ty = id / LGPU_TILES_X), as at M1.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"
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

static uint8_t pack_unorm(float f) {
  const uint32_t fb = lgpu_sfp_bits(f);
  if (!lgpu_sf_lt(LGPU_SF_0, fb)) return 0;
  if (!lgpu_sf_lt(fb, LGPU_SF_1)) return 255;
  /* llvmpipe's float->unorm conversion (gallivm lp_bld_conv.c)
   * scales by 255 and rounds with lp_build_iround --
   * round-to-nearest-EVEN (SSE2). The M2-era (f*255 + 0.5f)
   * truncation rounds half-UP and differs on exact .5 ties
   * (f*255 landing on k+0.5 in f32): the M3 fractal gate met
   * seven such pixels. lgpu_sf_rint_i32 uses SoftFloat's
   * nearest-even round-to-int, mirroring gallivm. All arithmetic
   * here is soft-FP (lgpu_sfp.h): this block has no FPU. */
  return (uint8_t)lgpu_sf_rint_i32(lgpu_sf_mul(fb, LGPU_SF_255));
}

static int resident_tile = -1;
static int resident_depth = 0;  // depth tile holds this tile's depth

static void tile_load(uint32_t tile_id, int with_depth) {
  const uint32_t tx = tile_id % LGPU_TILES_X, ty = tile_id / LGPU_TILES_X;
  for (uint32_t y = 0; y < LGPU_TILE; y++) {
    uint32_t gy = ty * LGPU_TILE + y;
    if (gy >= LGPU_FB_H) break;
    lgpu_bus_copy(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC + (uint64_t)y * LGPU_TILE * 4,
                  LGPU_BUS_GPU,
                  LGPU_GPU_OFF_FB + ((uint64_t)gy * LGPU_FB_W + (uint64_t)tx * LGPU_TILE) * 4,
                  LGPU_TILE * 4);
  }
  if (with_depth) {
    const uint32_t w = (tx + 1) * LGPU_TILE <= LGPU_FB_W
                           ? LGPU_TILE : LGPU_FB_W - tx * LGPU_TILE;
    for (uint32_t y = 0; y < LGPU_TILE; y++) {
      uint32_t gy = ty * LGPU_TILE + y;
      if (gy >= LGPU_FB_H) break;
      lgpu_bus_copy(LGPU_BUS_GPU, LGPU_GPU_OFF_TILED + (uint64_t)y * LGPU_TILE * 4,
                    LGPU_BUS_GPU,
                    LGPU_GPU_OFF_DEPTHIMG + ((uint64_t)gy * LGPU_FB_W + (uint64_t)tx * LGPU_TILE) * 4,
                    (uint64_t)w * 4);
    }
  }
  resident_tile = (int)tile_id;
  resident_depth = with_depth;
}

static void tile_flush(void) {
  if (resident_tile < 0) return;
  const uint32_t tx = (uint32_t)resident_tile % LGPU_TILES_X;
  const uint32_t ty = (uint32_t)resident_tile / LGPU_TILES_X;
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
  if (resident_depth) {
    for (uint32_t y = 0; y < LGPU_TILE; y++) {
      uint32_t gy = ty * LGPU_TILE + y;
      if (gy >= LGPU_FB_H) break;
      lgpu_bus_copy(LGPU_BUS_GPU,
                    LGPU_GPU_OFF_DEPTHIMG + ((uint64_t)gy * LGPU_FB_W + (uint64_t)tx * LGPU_TILE) * 4,
                    LGPU_BUS_GPU, LGPU_GPU_OFF_TILED + (uint64_t)y * LGPU_TILE * 4,
                    (uint64_t)w * 4);
    }
  }
  resident_tile = -1;
  resident_depth = 0;
}

static void do_clear(const struct lgpu_be2_req *r) {
  uint8_t px[4];
  for (int c = 0; c < 4; c++) {
    float f;
    memcpy(&f, &r->colors[0][c], 4);
    px[c] = pack_unorm(f);
  }
  uint32_t word;
  memcpy(&word, px, 4);
  // Fills run through bounded staging buffers.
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
  if (LGPU_DEPTH_ON(r->depth_mode)) {
    float stage[64];
    const float dc = r->depth[0];
    for (unsigned i = 0; i < 64; i++) stage[i] = dc;
    const uint64_t total = (uint64_t)LGPU_FB_W * LGPU_FB_H * 4;
    uint64_t done = 0;
    while (done < total) {
      uint64_t n = total - done;
      if (n > sizeof(stage)) n = sizeof(stage);
      lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_DEPTHIMG + done, stage, n);
      done += n;
    }
  }
  resident_tile = -1;
  resident_depth = 0;
  stat_inc(LGPU_STAT_REQ);
}

/* Depth compare on bit patterns (soft-FP; see pack_unorm). */
static int depth_pass(uint32_t func, uint32_t z, uint32_t stored) {
  switch (func) {
    case 0: return 0;                          // PIPE_FUNC_NEVER
    case 1: return lgpu_sf_lt(z, stored);      // LESS
    case 2: return lgpu_sf_eq(z, stored);      // EQUAL
    case 3: return lgpu_sf_le(z, stored);      // LEQUAL
    case 4: return lgpu_sf_lt(stored, z);      // GREATER
    case 5: return !lgpu_sf_eq(z, stored);     // NOTEQUAL
    case 6: return lgpu_sf_le(stored, z);      // GEQUAL
    case 7: return 1;                          // ALWAYS
    default: return 0;
  }
}

static void do_frag(const struct lgpu_be2_req *r) {
  const int depth_on = LGPU_DEPTH_ON(r->depth_mode) != 0;
  if (resident_tile != (int)r->tile_id) {
    tile_flush();
    tile_load(r->tile_id, depth_on);
  } else if (depth_on && !resident_depth) {
    // Same tile, first depth-carrying fragment: pull depth in.
    tile_flush();
    tile_load(r->tile_id, 1);
  }
  const uint32_t tx = r->tile_id % LGPU_TILES_X;
  const uint32_t ty = r->tile_id / LGPU_TILES_X;
  const uint32_t func = LGPU_DEPTH_FUNC(r->depth_mode);
  const int dwrite = LGPU_DEPTH_WRITE(r->depth_mode) != 0;
  uint32_t committed = 0;
  for (unsigned l = 0; l < 16; l++) {
    if (!(r->mask & (1u << l))) continue;
    const unsigned dx = (l & 1) + ((l & 4) >> 1);
    const unsigned dy = ((l & 2) >> 1) + ((l & 8) >> 2);
    const uint32_t lx = r->stamp_x - tx * LGPU_TILE + dx;
    const uint32_t ly = r->stamp_y - ty * LGPU_TILE + dy;
    if (depth_on) {
      stat_inc(8);  // ZS depth-tested lanes
      const uint64_t doff = LGPU_GPU_OFF_TILED +
          ((uint64_t)ly * LGPU_TILE + lx) * 4;
      float stored;
      lgpu_bus_read(LGPU_BUS_GPU, doff, &stored, sizeof(stored));
      if (!depth_pass(func, lgpu_sfp_bits(r->depth[l]),
                      lgpu_sfp_bits(stored))) continue;
      if (dwrite)
        lgpu_bus_write(LGPU_BUS_GPU, doff, &r->depth[l],
                       sizeof(r->depth[l]));
      stat_inc(9);  // ZS depth-passed lanes
    }
    uint8_t px[4];
    for (int c = 0; c < 4; c++) {
      float f;
      memcpy(&f, &r->colors[l][c], 4);
      px[c] = pack_unorm(f);
    }
    lgpu_bus_write(LGPU_BUS_GPU,
                   LGPU_GPU_OFF_TILEC + ((uint64_t)ly * LGPU_TILE + lx) * 4,
                   px, sizeof(px));
    committed++;
  }
  stat_add(LGPU_STAT_STAMPS, committed);
  stat_inc(LGPU_STAT_ITEMS);
}

static void do_flush(const struct lgpu_be2_req *r) {
  if (resident_tile == (int)r->tile_id) tile_flush();
  stat_inc(LGPU_STAT_TILES);
  stat_inc(LGPU_STAT_REQ);
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_be2 <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_sfp_init();
  lgpu_bus_watch_set_self(LGPU_BLK_BE);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_BE;
  const uint64_t ring_off = LGPU_GPU_OFF_Q2_BE;
  const uint64_t slots_base = ring_off + sizeof(struct lgpu_ring_hdr);

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 1);
  LGPU_LOG(BE, "lgpu_be2: ready\n");
  for (;;) {
    // Work arrives on two paths (fabric stage 1): firmware
    // requests (CLEAR2/FLUSH) on the Q2_BE residue ring below,
    // and SH fragments on the FRAG2 stream tunnel. The residue
    // ring is checked first each pass; whichever path produced a
    // record, it is fully processed before the next look. When
    // both are empty the loop sleeps in the fabric watch on the
    // residue head (stage 2): a firmware post trips it through
    // the Spike hook, and the backstop bounds how long a FRAG2
    // arrival can go unnoticed. FLUSH
    // ordering is safe under this discipline: EXEC posts FLUSH
    // only after the FRAG2 tunnel's occupancy reaches zero
    // (firmware.c, exec2_drain_d2), and a popped fragment is
    // completed here before the ring is read again.
    uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, tail));
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, head));
    if (tail == head) {
      struct lgpu_be2_req fr;
      if (!lgpu_bus_stream_try_pop(LGPU_TUN_FRAG2, &fr)) {
        lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_BE_Q2BE));
        continue;
      }
      if (fr.type != LGPU_BE2_FRAG) {
        LGPU_ERR("lgpu_be2: HARD ERROR: non-FRAG record %u on FRAG2 "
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
    struct lgpu_be2_req r;
    lgpu_bus_read(LGPU_BUS_GPU,
                  slots_base + (uint64_t)(tail % n_entries) * sizeof(r),
                  &r, sizeof(r));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ring_off + offsetof(struct lgpu_ring_hdr, tail), tail + 1);
    if (r.type == LGPU_BE2_CLEAR) {
      do_clear(&r);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 55);  // CLEAR dispatch seq (firmware-side)
    } else if (r.type == LGPU_BE2_FRAG) {
      do_frag(&r);
    } else if (r.type == LGPU_BE2_FLUSH) {
      do_flush(&r);
    } else {
      LGPU_ERR("lgpu_be2: HARD ERROR: unknown req type %u\n",
              r.type);
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 0xDEAD);
      return 1;
    }
  }
  return 0;
}
