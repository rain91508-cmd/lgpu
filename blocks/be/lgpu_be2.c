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
#include <math.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"

static struct lgpu_stats *stats;


#define STAT(i) (stats->c[i])

static uint8_t pack_unorm(float f) {
  if (!(f > 0.0f)) return 0;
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

static int resident_tile = -1;
static int resident_depth = 0;  // depth tile holds this tile's depth

static void tile_load(uint32_t tile_id, int with_depth) {
  const uint32_t tx = tile_id % LGPU_TILES_X, ty = tile_id / LGPU_TILES_X;
  uint8_t *fb = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_FB, 1);
  uint8_t *tc = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC, 1);
  for (uint32_t y = 0; y < LGPU_TILE; y++) {
    uint32_t gy = ty * LGPU_TILE + y;
    if (gy >= LGPU_FB_H) break;
    memcpy(tc + y * LGPU_TILE * 4,
           fb + ((size_t)gy * LGPU_FB_W + (size_t)tx * LGPU_TILE) * 4,
           LGPU_TILE * 4);
  }
  if (with_depth) {
    float *di = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_DEPTHIMG, sizeof(float));
    float *td = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILED, sizeof(float));
    const uint32_t w = (tx + 1) * LGPU_TILE <= LGPU_FB_W
                           ? LGPU_TILE : LGPU_FB_W - tx * LGPU_TILE;
    for (uint32_t y = 0; y < LGPU_TILE; y++) {
      uint32_t gy = ty * LGPU_TILE + y;
      if (gy >= LGPU_FB_H) break;
      memcpy(td + y * LGPU_TILE,
             di + (size_t)gy * LGPU_FB_W + (size_t)tx * LGPU_TILE,
             w * 4);
    }
  }
  resident_tile = (int)tile_id;
  resident_depth = with_depth;
}

static void tile_flush(void) {
  if (resident_tile < 0) return;
  const uint32_t tx = (uint32_t)resident_tile % LGPU_TILES_X;
  const uint32_t ty = (uint32_t)resident_tile / LGPU_TILES_X;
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
  if (resident_depth) {
    float *di = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_DEPTHIMG, sizeof(float));
    float *td = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILED, sizeof(float));
    for (uint32_t y = 0; y < LGPU_TILE; y++) {
      uint32_t gy = ty * LGPU_TILE + y;
      if (gy >= LGPU_FB_H) break;
      memcpy(di + (size_t)gy * LGPU_FB_W + (size_t)tx * LGPU_TILE,
             td + y * LGPU_TILE, w * 4);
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
  uint32_t *fb = (uint32_t *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_FB, sizeof(uint32_t));
  uint32_t word;
  memcpy(&word, px, 4);
  for (size_t i = 0; i < (size_t)LGPU_FB_W * LGPU_FB_H; i++) fb[i] = word;
  if (LGPU_DEPTH_ON(r->depth_mode)) {
    float *di = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_DEPTHIMG, sizeof(float));
    const float dc = r->depth[0];
    for (size_t i = 0; i < (size_t)LGPU_FB_W * LGPU_FB_H; i++) di[i] = dc;
  }
  resident_tile = -1;
  resident_depth = 0;
  STAT(LGPU_STAT_REQ)++;
}

static int depth_pass(uint32_t func, float z, float stored) {
  switch (func) {
    case 0: return 0;                    // PIPE_FUNC_NEVER
    case 1: return z < stored;           // LESS
    case 2: return z == stored;          // EQUAL
    case 3: return z <= stored;          // LEQUAL
    case 4: return z > stored;           // GREATER
    case 5: return z != stored;          // NOTEQUAL
    case 6: return z >= stored;          // GEQUAL
    case 7: return 1;                    // ALWAYS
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
  uint8_t *tc = lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILEC, 1);
  float *td = (float *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_TILED, sizeof(float));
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
      STAT(8)++;  // ZS depth-tested lanes
      float *dp = &td[ly * LGPU_TILE + lx];
      if (!depth_pass(func, r->depth[l], *dp)) continue;
      if (dwrite) *dp = r->depth[l];
      STAT(9)++;  // ZS depth-passed lanes
    }
    uint8_t *dst = tc + ((size_t)ly * LGPU_TILE + lx) * 4;
    for (int c = 0; c < 4; c++) {
      float f;
      memcpy(&f, &r->colors[l][c], 4);
      dst[c] = pack_unorm(f);
    }
    committed++;
  }
  STAT(LGPU_STAT_STAMPS) += committed;
  STAT(LGPU_STAT_ITEMS)++;
}

static void do_flush(const struct lgpu_be2_req *r) {
  if (resident_tile == (int)r->tile_id) tile_flush();
  STAT(LGPU_STAT_TILES)++;
  STAT(LGPU_STAT_REQ)++;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_LOG(stderr, "usage: lgpu_be2 <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  stats = (struct lgpu_stats *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_STATS +
                                   128 * LGPU_BLK_BE, sizeof(struct lgpu_stats));
  struct lgpu_ring_hdr *ring =
      (struct lgpu_ring_hdr *)lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q2_BE, sizeof(struct lgpu_ring_hdr));
  struct lgpu_be2_req *slots =
      (struct lgpu_be2_req *)(lgpu_bus_ptr(LGPU_BUS_GPU, LGPU_GPU_OFF_Q2_BE, sizeof(struct lgpu_be2_req)) + sizeof(*ring));

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 1);
  LGPU_LOG(stderr, "lgpu_be2: ready\n");
  for (;;) {
    uint32_t tail = ring->tail;
    if (tail == ring->head) { usleep(100); continue; }
    struct lgpu_be2_req r = slots[tail % ring->n_entries];
    __sync_synchronize();
    ring->tail = tail + 1;
    if (r.type == LGPU_BE2_CLEAR) {
      do_clear(&r);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 55);  // CLEAR dispatch seq (firmware-side)
    } else if (r.type == LGPU_BE2_FRAG) {
      do_frag(&r);
    } else if (r.type == LGPU_BE2_FLUSH) {
      do_flush(&r);
    } else {
      LGPU_LOG(stderr, "lgpu_be2: HARD ERROR: unknown req type %u\n",
              r.type);
      STAT(LGPU_STAT_ERR)++;
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_BE) + 4, 0xDEAD);
      return 1;
    }
  }
  return 0;
}
