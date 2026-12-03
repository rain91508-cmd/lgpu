// lgpu_rast.c — Binning + Rasterizer block (BIN.RAST.INTERP), M1.
//
// Consumes per-tile lgpu_rast_req dispatches from the firmware's D2
// pull queue. For each tile: reads the setup record from the bin
// arena (BIN's read side — the write side is GEOM's SETUP/BIN),
// walks the tile's 4x4 stamps, evaluates the three fixed-point
// half-edges per stamp pixel (the lp_rast_tri_tmp.h do_block_4
// rule: a pixel is covered iff every plane's edge value at the
// pixel is > 0), and emits one fragment record (lgpu_sh_req, stage
// FS) per covered stamp to the SH block. INTERP's coefficient
// triples travel inside the fragment record; evaluation itself is
// the SH block's interp instruction (plan S5 split).
//
// Coverage mask is emitted in LANE order (lane i <-> stamp pixel
// ((i&1)+((i&4)>>1), ((i&2)>>1)+((i&8)>>2))), the sim's FS ABI.
// The per-tile stamp list is first staged locally so the
// tileinfo stamp count is final before any fragment flows.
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

struct stamp_rec { uint32_t x, y, mask; };

static int do_tile(const struct lgpu_rast_req *q) {
  struct lgpu_setup_rec srec;
  lgpu_bus_read(LGPU_BUS_GPU, q->setup_off, &srec, sizeof(srec));
  const struct lgpu_setup_rec *s = &srec;
  // The stamp list is staged locally (this block is its only
  // reader/writer); at most (64/4)^2 stamps fit a tile.
  static struct stamp_rec scratch[256];

  const int tx0 = (int)q->tx * (int)LGPU_TILE, ty0 = (int)q->ty * (int)LGPU_TILE;
  const int bx0 = s->bbox[0] > tx0 ? s->bbox[0] : tx0;
  const int by0 = s->bbox[1] > ty0 ? s->bbox[1] : ty0;
  const int bx1 = s->bbox[2] < tx0 + (int)LGPU_TILE - 1
                      ? s->bbox[2] : tx0 + (int)LGPU_TILE - 1;
  const int by1 = s->bbox[3] < ty0 + (int)LGPU_TILE - 1
                      ? s->bbox[3] : ty0 + (int)LGPU_TILE - 1;

  uint32_t n = 0;
  for (int sy = by0 & ~3; sy <= by1; sy += 4) {
    for (int sx = bx0 & ~3; sx <= bx1; sx += 4) {
      uint32_t mask = 0;
      for (unsigned l = 0; l < 16; l++) {
        const int dx = (int)((l & 1) + ((l & 4) >> 1));
        const int dy = (int)(((l & 2) >> 1) + ((l & 8) >> 2));
        const int px = sx + dx, py = sy + dy;
        if (px < s->bbox[0] || px > s->bbox[2] ||
            py < s->bbox[1] || py > s->bbox[3])
          continue;
        int inside = 1;
        for (int j = 0; j < 3; j++) {
          // Edge value at the pixel (fixed point, FIXED_ORDER=8;
          // positions were snapped with pixel_offset 0.5, so the
          // pixel's sample point is its integer coordinate here).
          const int64_t e = s->plane[j].c -
              (int64_t)s->plane[j].dcdx * ((int64_t)px << 8) +
              (int64_t)s->plane[j].dcdy * ((int64_t)py << 8);
          if (e <= 0) { inside = 0; break; }
        }
        if (inside) mask |= 1u << l;
      }
      if (mask) {
        scratch[n].x = (uint32_t)sx;
        scratch[n].y = (uint32_t)sy;
        scratch[n].mask = mask;
        n++;
      }
    }
  }

  // Publish the tile (final stamp count) before fragments flow:
  // fields first, fence, then the OPEN state word, fence.
  const uint64_t ti_off = LGPU_GPU_OFF_TILEINFO +
      (uint64_t)q->tile_id * sizeof(struct lgpu_tileinfo);
  lgpu_bus_wr32(LGPU_BUS_GPU,
                ti_off + offsetof(struct lgpu_tileinfo, tx), q->tx);
  lgpu_bus_wr32(LGPU_BUS_GPU,
                ti_off + offsetof(struct lgpu_tileinfo, ty), q->ty);
  lgpu_bus_wr32(LGPU_BUS_GPU,
                ti_off + offsetof(struct lgpu_tileinfo, n_stamps), n);
  lgpu_bus_wr32(LGPU_BUS_GPU,
                ti_off + offsetof(struct lgpu_tileinfo, frags_seen), 0);
  lgpu_bus_fence();
  lgpu_bus_wr32(LGPU_BUS_GPU,
                ti_off + offsetof(struct lgpu_tileinfo, state),
                LGPU_TILE_OPEN);
  lgpu_bus_fence();

  // Emit fragment records to SH.
  const uint64_t sh_ring_off = LGPU_GPU_OFF_Q_SH;
  const uint64_t sh_slots_base = sh_ring_off + sizeof(struct lgpu_ring_hdr);
  const uint32_t sh_n = lgpu_bus_rd32(LGPU_BUS_GPU,
      sh_ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
  for (uint32_t i = 0; i < n; i++) {
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
        sh_ring_off + offsetof(struct lgpu_ring_hdr, head));
    struct lgpu_sh_req r;
    memset(&r, 0, sizeof(r));
    r.stage = LGPU_SH_FS;
    r.seq = 100 + q->tile_id;
    r.bundle_off = LGPU_GPU_OFF_BUNDLE;
    r.tile_id = q->tile_id;
    r.stamp_x = scratch[i].x;
    r.stamp_y = scratch[i].y;
    r.mask = scratch[i].mask;
    for (int ch = 0; ch < 3; ch++) {
      r.coef_a0[ch] = s->coef_a0[4 + ch];
      r.coef_dadx[ch] = s->coef_dadx[4 + ch];
      r.coef_dady[ch] = s->coef_dady[4 + ch];
    }
    r.w_a0 = s->coef_a0[3];
    r.w_dadx = s->coef_dadx[3];
    r.w_dady = s->coef_dady[3];
    r.pos_a0[0] = s->coef_a0[2];
    r.pos_a0[1] = s->coef_dadx[2];
    r.pos_a0[2] = s->coef_dady[2];
    r.pos_a0[3] = s->coef_a0[3];
    r.pos_a0[4] = s->coef_dadx[3];
    r.pos_a0[5] = s->coef_dady[3];
    r.facing = s->frontfacing;
    lgpu_bus_write(LGPU_BUS_GPU,
                   sh_slots_base + (uint64_t)(head % sh_n) * sizeof(r),
                   &r, sizeof(r));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  sh_ring_off + offsetof(struct lgpu_ring_hdr, head),
                  head + 1);
  }
  if (n) lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH), 100 + q->tile_id);
  stat_inc(LGPU_STAT_REQ);
  stat_add(LGPU_STAT_STAMPS, n);
  stat_add(LGPU_STAT_ITEMS, n);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_rast <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_RAST;

  const uint64_t ring_off = LGPU_GPU_OFF_Q_RAST;
  const uint64_t slots_base = ring_off + sizeof(struct lgpu_ring_hdr);

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RAST) + 4, 1);
  LGPU_LOG(RAST, "lgpu_rast: ready\n");
  for (;;) {
    uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, tail));
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, head));
    if (tail == head) { usleep(100); continue; }
    uint32_t n_entries = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
    struct lgpu_rast_req q;
    lgpu_bus_read(LGPU_BUS_GPU,
                  slots_base + (uint64_t)(tail % n_entries) * sizeof(q),
                  &q, sizeof(q));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ring_off + offsetof(struct lgpu_ring_hdr, tail), tail + 1);
    if (q.type != 1 || do_tile(&q) != 0) {
      LGPU_ERR("lgpu_rast: HARD ERROR on tile seq %u\n", q.seq);
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RAST) + 4, 0xDEAD);
      return 1;
    }
    lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RAST) + 4, q.seq);
  }
  return 0;
}
