// lgpu_rast2.c — Binning + Rasterizer block (BIN.RAST.INTERP), M2.
//
// Consumes per-(prim, tile) lgpu_rast2_req dispatches from the
// firmware's D2 pull queue. For each: reads the prim's setup
// record from the v2 arena (BIN's read side), walks the tile's 4x4
// stamps over bbox ∩ tile ∩ scissor (the scissor is the draw's,
// carried in the setup record — RAST is where the per-draw
// scissor first applies), evaluates the fixed-point half-edges
// per stamp pixel exactly as M1, stages the stamp list in the
// prim slot's stamp scratch, publishes the stamp count there
// (the firmware drains on it), and emits one lgpu_sh2_req (stage
// FS) per covered stamp to the SH block. Coefficient triples for
// the FS interp channels travel in the record; the draw state
// (texture binding, depth mode) is forwarded by offset.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"

static uint8_t *gpu_sp;
static volatile uint32_t *regs;
static struct lgpu_stats *stats;

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

#define GPU(off) (gpu_sp + (off))
#define STAT(i) (stats->c[i])
#define DB(b) (regs[(LGPU_REG_BLOCK_DB + 8 * (b)) / 4])
#define DBST(b) (regs[(LGPU_REG_BLOCK_DB + 8 * (b) + 4) / 4])

struct stamp_rec { uint32_t x, y, mask; };

static struct lgpu_ring_hdr *sh2_ring;
static struct lgpu_sh2_req *sh2_slots;

static int do_tile(const struct lgpu_rast2_req *q) {
  const struct lgpu_setup_rec2 *s =
      (const struct lgpu_setup_rec2 *)GPU(q->setup_off);
  const struct lgpu_draw_state *ds =
      (const struct lgpu_draw_state *)GPU(q->draw_state_off);
  // The bundle offset rides in the draw state's reserved[0..1]
  // (MEM publishes it there; see lgpu_m2.h).
  const uint64_t bundle_off = (uint64_t)ds->reserved[0] |
                              ((uint64_t)ds->reserved[1] << 32);
  const struct lgpu_bundle_hdr *b =
      (const struct lgpu_bundle_hdr *)GPU(bundle_off);
  const int n_channels = (int)b->interp_channels;
  // Stamp scratch layout (prim slot + LGPU_ARENA2_STAMPS_OFF):
  // word 0 = stamp count (the firmware drains on it), stamp
  // records from +16.
  volatile uint32_t *countp =
      (volatile uint32_t *)GPU(q->setup_off + LGPU_ARENA2_STAMPS_OFF);
  struct stamp_rec *recs =
      (struct stamp_rec *)GPU(q->setup_off + LGPU_ARENA2_STAMPS_OFF + 16);

  const int tx0 = (int)q->tx * (int)LGPU_TILE, ty0 = (int)q->ty * (int)LGPU_TILE;
  int bx0 = s->bbox[0] > tx0 ? s->bbox[0] : tx0;
  int by0 = s->bbox[1] > ty0 ? s->bbox[1] : ty0;
  int bx1 = s->bbox[2] < tx0 + (int)LGPU_TILE - 1
                ? s->bbox[2] : tx0 + (int)LGPU_TILE - 1;
  int by1 = s->bbox[3] < ty0 + (int)LGPU_TILE - 1
                ? s->bbox[3] : ty0 + (int)LGPU_TILE - 1;
  // Scissor (draw state via the setup record): [x, y, w, h].
  const int sx0 = s->scissor[0], sy0 = s->scissor[1];
  const int sx1 = s->scissor[0] + s->scissor[2] - 1;
  const int sy1 = s->scissor[1] + s->scissor[3] - 1;
  if (bx0 < sx0) bx0 = sx0;
  if (by0 < sy0) by0 = sy0;
  if (bx1 > sx1) bx1 = sx1;
  if (by1 > sy1) by1 = sy1;

  uint32_t n = 0;
  if (bx0 <= bx1 && by0 <= by1) {
    for (int sy = by0 & ~3; sy <= by1; sy += 4) {
      for (int sx = bx0 & ~3; sx <= bx1; sx += 4) {
        uint32_t mask = 0;
        for (unsigned l = 0; l < 16; l++) {
          const int dx = (int)((l & 1) + ((l & 4) >> 1));
          const int dy = (int)(((l & 2) >> 1) + ((l & 8) >> 2));
          const int px = sx + dx, py = sy + dy;
          if (px < bx0 || px > bx1 || py < by0 || py > by1) continue;
          int inside = 1;
          for (int j = 0; j < 3; j++) {
            const int64_t e = s->plane[j].c -
                (int64_t)s->plane[j].dcdx * ((int64_t)px << 8) +
                (int64_t)s->plane[j].dcdy * ((int64_t)py << 8);
            if (e <= 0) { inside = 0; break; }
          }
          if (inside) mask |= 1u << l;
        }
        if (mask) {
          recs[n].x = (uint32_t)sx;
          recs[n].y = (uint32_t)sy;
          recs[n].mask = mask;
          n++;
        }
      }
    }
  }

  // Publish the stamp count before any fragment flows: the
  // firmware reads it after our status.
  *countp = n;
  __sync_synchronize();

  for (uint32_t i = 0; i < n; i++) {
    uint32_t head = sh2_ring->head;
    // Flow control: never lap SH's tail — an overwritten slot is a
    // corrupted warp request. SH consumes independently, so this
    // only paces RAST to SH's warp rate.
    while (head - sh2_ring->tail >= sh2_ring->n_entries - 32)
      usleep(100);
    struct lgpu_sh2_req *r = &sh2_slots[head % sh2_ring->n_entries];
    memset(r, 0, sizeof(*r));
    r->stage = LGPU_SH_FS;
    r->seq = 100 + q->tile_id;
    r->bundle_off = bundle_off;
    r->tile_id = q->tile_id;
    r->stamp_x = recs[i].x;
    r->stamp_y = recs[i].y;
    r->mask = recs[i].mask;
    for (int ch = 0; ch < n_channels && ch < 4; ch++) {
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
    r->draw_state_off = q->draw_state_off;
    if (ds->depth_mode) r->flags |= LGPU_SH2_DEPTH;
    __sync_synchronize();
    sh2_ring->head = head + 1;
  }
  if (n) DB(LGPU_BLK_SH) = 100 + q->tile_id;
  STAT(LGPU_STAT_REQ)++;
  STAT(LGPU_STAT_STAMPS) += n;
  STAT(LGPU_STAT_ITEMS) += n;
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_rast2 <gpu_space> <regfile>\n");
    return 2;
  }
  gpu_sp = map_file(argv[1], LGPU_GPU_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  stats = (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS +
                                   128 * LGPU_BLK_RAST);
  struct lgpu_ring_hdr *ring =
      (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_Q2_RAST);
  struct lgpu_rast2_req *slots =
      (struct lgpu_rast2_req *)(GPU(LGPU_GPU_OFF_Q2_RAST) + sizeof(*ring));
  sh2_ring = (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_Q2_SH);
  sh2_slots = (struct lgpu_sh2_req *)(GPU(LGPU_GPU_OFF_Q2_SH) +
                                     sizeof(*sh2_ring));

  DBST(LGPU_BLK_RAST) = 1;
  fprintf(stderr, "lgpu_rast2: ready\n");
  for (;;) {
    uint32_t tail = ring->tail;
    if (tail == ring->head) { usleep(100); continue; }
    struct lgpu_rast2_req q = slots[tail % ring->n_entries];
    __sync_synchronize();
    ring->tail = tail + 1;
    if (q.type != 2 || do_tile(&q) != 0) {
      fprintf(stderr, "lgpu_rast2: HARD ERROR on tile seq %u\n", q.seq);
      STAT(LGPU_STAT_ERR)++;
      DBST(LGPU_BLK_RAST) = 0xDEAD;
      return 1;
    }
    DBST(LGPU_BLK_RAST) = q.seq;
  }
  return 0;
}
