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
#include <math.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m1.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"

static struct lgpu_stats *stats;


#define STAT(i) (stats->c[i])

// R8G8B8A8_UNORM pack, util_format_pack_rgba semantics for UNORM:
// clamp to [0,1], scale by 255, round to nearest.
static uint8_t pack_unorm(float f) {
  if (!(f > 0.0f)) return 0;          // NaN and <= 0 -> 0
  if (f >= 1.0f) return 255;
  /* llvmpipe's float->unorm conversion (gallivm lp_bld_conv.c)
   * scales by 255 and rounds with lp_build_iround --
   * round-to-nearest-EVEN (SSE2). The M2-era (f*255 + 0.5f)
   * truncation rounds half-UP and differs on exact .5 ties
   * (f*255 landing on k+0.5 in f32): the M3 fractal gate met
   * seven such pixels. rintf uses the default nearest-even
   * mode, mirroring gallivm. */
  return (uint8_t)rintf(f * 255.0f);
}

static int resident_tile = -1;  // tile_id currently in the tile buffer

static void tile_load(uint32_t tile_id, uint32_t tx, uint32_t ty) {
  uint8_t *fb = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_FB, 1);
  uint8_t *tc = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC, 1);
  for (uint32_t y = 0; y < LGPU_TILE; y++) {
    uint32_t gy = ty * LGPU_TILE + y;
    if (gy >= LGPU_FB_H) break;
    memcpy(tc + y * LGPU_TILE * 4,
           fb + ((size_t)gy * LGPU_FB_W + (size_t)tx * LGPU_TILE) * 4,
           LGPU_TILE * 4);
  }
  resident_tile = (int)tile_id;
}

static void tile_flush(uint32_t tx, uint32_t ty) {
  uint8_t *fb = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_FB, 1);
  uint8_t *tc = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC, 1);
  const uint32_t w = (tx + 1) * LGPU_TILE <= LGPU_FB_W
                         ? LGPU_TILE : LGPU_FB_W - tx * LGPU_TILE;
  for (uint32_t y = 0; y < LGPU_TILE; y++) {
    uint32_t gy = ty * LGPU_TILE + y;
    if (gy >= LGPU_FB_H) break;
    memcpy(fb + ((size_t)gy * LGPU_FB_W + (size_t)tx * LGPU_TILE) * 4,
           tc + y * LGPU_TILE * 4, w * 4);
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
  uint32_t *fb = (uint32_t *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_FB, sizeof(uint32_t));
  uint32_t word;
  memcpy(&word, px, 4);
  for (size_t i = 0; i < (size_t)LGPU_FB_W * LGPU_FB_H; i++) fb[i] = word;
  // Depth region: the pass has no depth attachment; the depth tile
  // buffer is initialized to 1.0f for form (never read at M1).
  float *td = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILED, sizeof(float));
  for (int i = 0; i < (int)(LGPU_TILE * LGPU_TILE); i++) td[i] = 1.0f;
  resident_tile = -1;
  STAT(LGPU_STAT_REQ)++;
}

static void do_frag(const struct lgpu_be_req *r) {
  struct lgpu_tileinfo *ti =
      (struct lgpu_tileinfo *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEINFO, sizeof(struct lgpu_tileinfo)) + r->tile_id;
  if (ti->state != LGPU_TILE_OPEN) {
    LGPU_LOG(stderr, "lgpu_be: FRAG for non-open tile %u\n", r->tile_id);
    STAT(LGPU_STAT_ERR)++;
    return;
  }
  if (resident_tile != (int)r->tile_id) tile_load(r->tile_id, ti->tx, ti->ty);
  uint8_t *tc = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC, 1);
  // ZS: depth test disabled in this pipeline — every covered lane
  // passes; counted so the gate can see the stage ran.
  uint32_t lanes = 0;
  for (unsigned l = 0; l < 16; l++) {
    if (!(r->mask & (1u << l))) continue;
    lanes++;
    const unsigned dx = (l & 1) + ((l & 4) >> 1);
    const unsigned dy = ((l & 2) >> 1) + ((l & 8) >> 2);
    uint8_t *dst = tc + ((size_t)(r->stamp_y - ti->ty * LGPU_TILE + dy) *
                             LGPU_TILE +
                         (r->stamp_x - ti->tx * LGPU_TILE + dx)) * 4;
    for (int c = 0; c < 4; c++) {
      float f;
      memcpy(&f, &r->colors[l][c], 4);
      dst[c] = pack_unorm(f);
    }
  }
  STAT(LGPU_STAT_STAMPS) += lanes;   // ZS-passed + ROP-committed lanes
  STAT(LGPU_STAT_ITEMS)++;
  uint32_t seen = ti->frags_seen + 1;
  ti->frags_seen = seen;
  __sync_synchronize();
  if (seen == ti->n_stamps) {
    tile_flush(ti->tx, ti->ty);
    __sync_synchronize();
    ti->state = LGPU_TILE_DONE;
    STAT(LGPU_STAT_TILES)++;
  }
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_LOG(stderr, "usage: lgpu_be <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  stats = (struct lgpu_stats *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_BE, sizeof(struct lgpu_stats));

  struct lgpu_ring_hdr *ring = (struct lgpu_ring_hdr *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q_BE, sizeof(struct lgpu_ring_hdr));
  struct lgpu_be_req *slots =
      (struct lgpu_be_req *)(lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q_BE, sizeof(struct lgpu_be_req)) + sizeof(*ring));

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 1);
  LGPU_LOG(stderr, "lgpu_be: ready\n");
  for (;;) {
    uint32_t tail = ring->tail;
    if (tail == ring->head) { usleep(100); continue; }
    struct lgpu_be_req r = slots[tail % ring->n_entries];
    __sync_synchronize();
    ring->tail = tail + 1;
    if (r.type == LGPU_BE_CLEAR) {
      do_clear(&r);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 55);  // CLEAR dispatch seq (firmware-side)
    } else if (r.type == LGPU_BE_FRAG) {
      do_frag(&r);
    } else {
      LGPU_LOG(stderr, "lgpu_be: HARD ERROR: unknown req type %u\n", r.type);
      STAT(LGPU_STAT_ERR)++;
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 0xDEAD);
      return 1;
    }
  }
  return 0;
}
