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
// The per-tile stamp list is first staged in the arena scratch so
// the tileinfo stamp count is final before any fragment flows.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m1.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"

static struct lgpu_stats *stats;


#define STAT(i) (stats->c[i])

struct stamp_rec { uint32_t x, y, mask; };

static int do_tile(const struct lgpu_rast_req *q) {
  const struct lgpu_setup_rec *s =
      (const struct lgpu_setup_rec *)lgpu_bus_ptr(LGPU_BUS_GPU, q->setup_off, sizeof(const struct lgpu_setup_rec));
  const uint64_t arena = q->setup_off;  // setup rec sits at arena base
  struct stamp_rec *scratch =
      (struct stamp_rec *)lgpu_bus_ptr(LGPU_BUS_GPU, arena + LGPU_ARENA_STAMPS_OFF, sizeof(struct stamp_rec));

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

  // Publish the tile (final stamp count) before fragments flow.
  struct lgpu_tileinfo *ti =
      (struct lgpu_tileinfo *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEINFO, sizeof(struct lgpu_tileinfo)) + q->tile_id;
  ti->tx = q->tx;
  ti->ty = q->ty;
  ti->n_stamps = n;
  ti->frags_seen = 0;
  __sync_synchronize();
  ti->state = LGPU_TILE_OPEN;
  __sync_synchronize();

  // Emit fragment records to SH.
  struct lgpu_ring_hdr *sh_ring = (struct lgpu_ring_hdr *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q_SH, sizeof(struct lgpu_ring_hdr));
  struct lgpu_sh_req *sh_slots =
      (struct lgpu_sh_req *)(lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q_SH, sizeof(struct lgpu_sh_req)) + sizeof(*sh_ring));
  for (uint32_t i = 0; i < n; i++) {
    uint32_t head = sh_ring->head;
    struct lgpu_sh_req *r = &sh_slots[head % sh_ring->n_entries];
    memset(r, 0, sizeof(*r));
    r->stage = LGPU_SH_FS;
    r->seq = 100 + q->tile_id;
    r->bundle_off = LGPU_GPU_OFF_BUNDLE;
    r->tile_id = q->tile_id;
    r->stamp_x = scratch[i].x;
    r->stamp_y = scratch[i].y;
    r->mask = scratch[i].mask;
    for (int ch = 0; ch < 3; ch++) {
      r->coef_a0[ch] = s->coef_a0[4 + ch];
      r->coef_dadx[ch] = s->coef_dadx[4 + ch];
      r->coef_dady[ch] = s->coef_dady[4 + ch];
    }
    r->w_a0 = s->coef_a0[3];
    r->w_dadx = s->coef_dadx[3];
    r->w_dady = s->coef_dady[3];
    r->pos_a0[0] = s->coef_a0[2];
    r->pos_a0[1] = s->coef_dadx[2];
    r->pos_a0[2] = s->coef_dady[2];
    r->pos_a0[3] = s->coef_a0[3];
    r->pos_a0[4] = s->coef_dadx[3];
    r->pos_a0[5] = s->coef_dady[3];
    r->facing = s->frontfacing;
    __sync_synchronize();
    sh_ring->head = head + 1;
  }
  if (n) lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH), 100 + q->tile_id);
  STAT(LGPU_STAT_REQ)++;
  STAT(LGPU_STAT_STAMPS) += n;
  STAT(LGPU_STAT_ITEMS) += n;
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_LOG(stderr, "usage: lgpu_rast <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  stats = (struct lgpu_stats *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_RAST, sizeof(struct lgpu_stats));

  struct lgpu_ring_hdr *ring = (struct lgpu_ring_hdr *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q_RAST, sizeof(struct lgpu_ring_hdr));
  struct lgpu_rast_req *slots =
      (struct lgpu_rast_req *)(lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q_RAST, sizeof(struct lgpu_rast_req)) + sizeof(*ring));

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RAST) + 4, 1);
  LGPU_LOG(stderr, "lgpu_rast: ready\n");
  for (;;) {
    uint32_t tail = ring->tail;
    if (tail == ring->head) { usleep(100); continue; }
    struct lgpu_rast_req q = slots[tail % ring->n_entries];
    __sync_synchronize();
    ring->tail = tail + 1;
    if (q.type != 1 || do_tile(&q) != 0) {
      LGPU_LOG(stderr, "lgpu_rast: HARD ERROR on tile seq %u\n", q.seq);
      STAT(LGPU_STAT_ERR)++;
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RAST) + 4, 0xDEAD);
      return 1;
    }
    lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RAST) + 4, q.seq);
  }
  return 0;
}
