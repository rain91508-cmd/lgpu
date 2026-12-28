// lgpu_geom.c — Geometry Front-End block (VF.TG.PA.SETUP), M1 form.
//
// Consumes lgpu_geom_req from Q_GEOM. Pipeline for one draw:
//   VF    — deinterleave the raw vertex buffer (GPU space) into S9
//           attribute records (one vec4 slot per input location,
//           missing components filled (0,0,0,1) — the sim VS shim's
//           marshaling, lp_lgpu_vs.c).
//   VS    — dispatched to the SH block (stage VS) over the VS_DISPATCH1 tunnel; this
//           block waits for the SH status register.
//   PA    — frustum clipmask with the native unordered comparisons
//           (lp_lgpu_vs.c), viewport transform with the fmaf
//           sequence of draw's generate_viewport. Trivial reject
//           (all vertices outside one plane) culls the draw; a
//           partially clipped triangle is a HARD ERROR at M1
//           (general clipping is M2 scope, recorded in the report).
//   SETUP — fixed-point snap (FIXED_ORDER=8, pixel_offset 0.5 —
//           Vulkan half_pixel_center), half-edge planes in the
//           scalar form of lp_setup_tri.c, and interp coefficients
//           in the exact float sequence of the setup JIT's
//           calc_coef4 (lp_state_setup.c), including the
//           perspective premultiply by 1/w (v[0][3] = invw).
//   BIN   — bounding box + touched-tile list with stamp-count cost,
//           written to the bin arena for the firmware's D2 queue.
// TG is its own block process (lgpu_tg.c, ADR-0016); no
// tessellating draw reaches this GEOM form yet. (Its function
// list entry is derived — plan S4 table).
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

/* All float arithmetic in this block is soft-FP (lgpu_sfp.h):
 * the fixed-function HW has no FPU. Float values are data; every
 * operation routes through the SoftFloat seam on bit patterns. */
static uint32_t clipmask(const float pos[4]) {
  unsigned mask = 0;
  const uint32_t x = lgpu_sfp_bits(pos[0]), y = lgpu_sfp_bits(pos[1]);
  const uint32_t z = lgpu_sfp_bits(pos[2]), w = lgpu_sfp_bits(pos[3]);
  if (!lgpu_sf_le(x, w)) mask |= 1u << 0;
  if (!lgpu_sf_le(LGPU_SF_0, lgpu_sf_add(x, w))) mask |= 1u << 1;
  if (!lgpu_sf_le(y, w)) mask |= 1u << 2;
  if (!lgpu_sf_le(LGPU_SF_0, lgpu_sf_add(y, w))) mask |= 1u << 3;
  if (!lgpu_sf_le(LGPU_SF_0, z)) mask |= 1u << 4;  // clip_halfz (Vulkan)
  if (!lgpu_sf_le(z, w)) mask |= 1u << 5;
  return mask;
}

static int do_draw(const struct lgpu_geom_req *q) {
  struct lgpu_bundle_hdr brec;
  lgpu_bus_read(LGPU_BUS_GPU, q->bundle_off, &brec, sizeof(brec));
  const struct lgpu_bundle_hdr *b = &brec;
  if (b->magic != LGPU_BUNDLE_MAGIC) return -1;
  if (q->vcount > 32) return -1;  // one VS warp at M1

  // ---- VF: raw interleaved (pos2 + color3, stride 20) -> records.
  // The record layout follows the workload's two vertex elements
  // (R32G32_FLOAT at offset 0, R32G32B32_FLOAT at offset 8), the
  // S2-supported element pair.
  for (uint32_t i = 0; i < q->vcount; i++) {
    float v[5];
    lgpu_bus_read(LGPU_BUS_GPU, q->vbuf_off + (uint64_t)i * q->vstride,
                  v, sizeof(v));
    float r[8];
    r[0] = v[0]; r[1] = v[1]; r[2] = 0.0f; r[3] = 1.0f;  // slot 0: pos
    r[4] = v[2]; r[5] = v[3]; r[6] = v[4]; r[7] = 1.0f;  // slot 1: color
    lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_VSIN + (uint64_t)i * 32,
                   r, sizeof(r));
  }
  lgpu_bus_fence();

  // ---- VS via SH: the request travels the VS_DISPATCH1 stream
  // tunnel (fabric stage 1); the doorbell rendezvous protocol
  // below is unchanged — GEOM still waits for SH's status to
  // reach the dispatch seq before reading VSOUT — but the wait
  // itself is the fabric watch on the acknowledge word (stage
  // 2): the 60000-try bound is now a bound of watch waits, each
  // returning on SH's acknowledge write or at the backstop.
  struct lgpu_sh_req sr;
  memset(&sr, 0, sizeof(sr));
  sr.stage = LGPU_SH_VS;
  sr.seq = 7;  // dispatch seqs are >= 2 (1 is the ready value)
  sr.bundle_off = q->bundle_off;
  sr.in_off = LGPU_GPU_OFF_VSIN;
  sr.out_off = LGPU_GPU_OFF_VSOUT;
  sr.count = q->vcount;
  lgpu_bus_stream_push(LGPU_TUN_VS_DISPATCH1, &sr);
  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH), 7);
  for (int i = 0; i < 60000 && lgpu_bus_reg_rd(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH) + 4) != 7; i++) lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_GEOM_DB_ACK));
  if (lgpu_bus_reg_rd(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH) + 4) != 7) {
    LGPU_ERR("lgpu_geom: SH VS dispatch timed out / faulted\n");
    return -1;
  }

  // ---- PA: clipmask + viewport transform (draw order = lane order;
  // translator output slot 0 = position, slot 1 = varying).
  float outs_buf[3][8];
  lgpu_bus_read(LGPU_BUS_GPU, LGPU_GPU_OFF_VSOUT, outs_buf,
                sizeof(outs_buf));
  const float *outs = &outs_buf[0][0];
  float scr[3][4];   // viewport-transformed position (x,y,z,invw)
  float vary[3][4];  // varying slot
  uint32_t masks[3];
  for (int i = 0; i < 3; i++) {
    const float *pos = outs + i * 8;
    const float *col = outs + i * 8 + 4;
    masks[i] = clipmask(pos);
    const uint32_t invw = lgpu_sf_div(LGPU_SF_1, lgpu_sfp_bits(pos[3]));
    scr[i][0] = lgpu_sfp_float(lgpu_sf_muladd(
        lgpu_sf_mul(lgpu_sfp_bits(pos[0]), invw),
        lgpu_sfp_bits(q->vp_scale[0]), lgpu_sfp_bits(q->vp_translate[0])));
    scr[i][1] = lgpu_sfp_float(lgpu_sf_muladd(
        lgpu_sf_mul(lgpu_sfp_bits(pos[1]), invw),
        lgpu_sfp_bits(q->vp_scale[1]), lgpu_sfp_bits(q->vp_translate[1])));
    scr[i][2] = lgpu_sfp_float(lgpu_sf_muladd(
        lgpu_sf_mul(lgpu_sfp_bits(pos[2]), invw),
        lgpu_sfp_bits(q->vp_scale[2]), lgpu_sfp_bits(q->vp_translate[2])));
    scr[i][3] = lgpu_sfp_float(invw);
    memcpy(vary[i], col, sizeof(vary[i]));
  }
  if ((masks[0] & masks[1] & masks[2]) != 0) {
    // Trivially outside one plane: culled, zero tiles.
    struct lgpu_setup_rec srec;
    struct lgpu_setup_rec *s = &srec;
    memset(s, 0, sizeof(*s));
    s->n_tiles = 0;
    lgpu_bus_write(LGPU_BUS_GPU, q->arena_off, s, sizeof(*s));
    stat_inc(LGPU_STAT_ITEMS);
    return 0;
  }
  if (masks[0] | masks[1] | masks[2]) {
    LGPU_ERR("lgpu_geom: HARD ERROR: partially clipped triangle "
                    "at M1 (clipping lands at M2)\n");
    return -1;
  }

  // ---- Orientation normalization (lp_setup_tri.c triangle_both,
  // cullMode NONE): setup always runs on the positive-area vertex
  // order. A negative-area triangle swaps v0/v1 — screen positions,
  // varyings and (below) fixed positions with them — and is not
  // front-facing under a CCW frontFace state. Without the swap the
  // half-edge planes' interior test inverts and coverage is empty.
  // Area from the float positions in the same operand order as
  // calc_fixed_position's fixed-point form (identical sign here:
  // all coordinates are exact multiples of 1/256 after snapping).
  int frontfacing = 1;
  {
    const uint32_t adx01 = lgpu_sf_sub(lgpu_sfp_bits(scr[0][0]),
                                       lgpu_sfp_bits(scr[1][0]));
    const uint32_t ady01 = lgpu_sf_sub(lgpu_sfp_bits(scr[0][1]),
                                       lgpu_sfp_bits(scr[1][1]));
    const uint32_t adx20 = lgpu_sf_sub(lgpu_sfp_bits(scr[2][0]),
                                       lgpu_sfp_bits(scr[0][0]));
    const uint32_t ady20 = lgpu_sf_sub(lgpu_sfp_bits(scr[2][1]),
                                       lgpu_sfp_bits(scr[0][1]));
    const uint32_t area2 = lgpu_sf_sub(lgpu_sf_mul(adx01, ady20),
                                       lgpu_sf_mul(ady01, adx20));
    if (lgpu_sf_eq(area2, LGPU_SF_0)) {
      struct lgpu_setup_rec s0rec;
      struct lgpu_setup_rec *s0 = &s0rec;
      memset(s0, 0, sizeof(*s0));
      s0->n_tiles = 0;
      lgpu_bus_write(LGPU_BUS_GPU, q->arena_off, s0, sizeof(*s0));
      stat_inc(LGPU_STAT_ITEMS);
      return 0;  // degenerate: zero coverage, zero tiles
    }
    if (lgpu_sf_lt(area2, LGPU_SF_0)) {
      frontfacing = 0;
      for (int c = 0; c < 4; c++) {
        float tf = scr[0][c]; scr[0][c] = scr[1][c]; scr[1][c] = tf;
        tf = vary[0][c]; vary[0][c] = vary[1][c]; vary[1][c] = tf;
      }
    }
  }

  // ---- SETUP: fixed-point positions (pixel_offset 0.5, Vulkan
  // half_pixel_center; util_iround = round-half-away on this host,
  // matching the SSE cvtps path for these values).
  int32_t fx[3], fy[3];
  for (int i = 0; i < 3; i++) {
    fx[i] = lgpu_sf_rint_i32(lgpu_sf_mul(
        LGPU_SF_256, lgpu_sf_sub(lgpu_sfp_bits(scr[i][0]), LGPU_SF_HALF)));
    fy[i] = lgpu_sf_rint_i32(lgpu_sf_mul(
        LGPU_SF_256, lgpu_sf_sub(lgpu_sfp_bits(scr[i][1]), LGPU_SF_HALF)));
  }
  const int32_t dx01 = fx[0] - fx[1], dy01 = fy[0] - fy[1];
  const int32_t dx20 = fx[2] - fx[0], dy20 = fy[2] - fy[0];

  struct lgpu_setup_rec srec;
  struct lgpu_setup_rec *s = &srec;
  memset(s, 0, sizeof(*s));
  // Half-edge planes, lp_setup_tri.c scalar form. Plane i runs
  // through vertex i; dcdx = dy of its edge, dcdy = dx of its edge.
  const int32_t p_dcdx[3] = {dy01, fy[1] - fy[2], dy20};
  const int32_t p_dcdy[3] = {dx01, fx[1] - fx[2], dx20};
  for (int i = 0; i < 3; i++) {
    int64_t c = (int64_t)p_dcdx[i] * fx[i] - (int64_t)p_dcdy[i] * fy[i];
    if (p_dcdx[i] < 0) c++;
    else if (p_dcdx[i] == 0 && p_dcdy[i] > 0) c++;  // top-left rule
    int32_t eo = 0;
    if (p_dcdx[i] < 0) eo -= p_dcdx[i];
    if (p_dcdy[i] > 0) eo += p_dcdy[i];
    s->plane[i].c = c;
    s->plane[i].dcdx = p_dcdx[i];
    s->plane[i].dcdy = p_dcdy[i];
    s->plane[i].eo = eo;
  }

  // Coefficients, lp_state_setup.c init_args + calc_coef4 sequence.
  // attr_pos slot data: position (scr) and varying, per vertex.
  float attr[3][8];
  for (int i = 0; i < 3; i++) {
    for (int ch = 0; ch < 4; ch++) attr[i][ch] = scr[i][ch];
    for (int ch = 0; ch < 4; ch++) attr[i][4 + ch] = vary[i][ch];
  }
  // Perspective premultiply for the varying slot (channels 4..7):
  // attribv[i] *= v_i[0][3] (= invw), apply_perspective_corr.
  for (int i = 0; i < 3; i++)
    for (int ch = 4; ch < 8; ch++)
      attr[i][ch] = lgpu_sfp_float(lgpu_sf_mul(lgpu_sfp_bits(attr[i][ch]),
                                               lgpu_sfp_bits(scr[i][3])));

  const uint32_t dx01f = lgpu_sf_sub(lgpu_sfp_bits(scr[0][0]),
                                     lgpu_sfp_bits(scr[1][0]));
  const uint32_t dy01f = lgpu_sf_sub(lgpu_sfp_bits(scr[0][1]),
                                     lgpu_sfp_bits(scr[1][1]));
  const uint32_t dx20f = lgpu_sf_sub(lgpu_sfp_bits(scr[2][0]),
                                     lgpu_sfp_bits(scr[0][0]));
  const uint32_t dy20f = lgpu_sf_sub(lgpu_sfp_bits(scr[2][1]),
                                     lgpu_sfp_bits(scr[0][1]));
  const uint32_t ooa = lgpu_sf_div(
      LGPU_SF_1, lgpu_sf_sub(lgpu_sf_mul(dx01f, dy20f),
                             lgpu_sf_mul(dy01f, dx20f)));
  const uint32_t dx01_ooa = lgpu_sf_mul(dx01f, ooa);
  const uint32_t dy01_ooa = lgpu_sf_mul(dy01f, ooa);
  const uint32_t dx20_ooa = lgpu_sf_mul(dx20f, ooa);
  const uint32_t dy20_ooa = lgpu_sf_mul(dy20f, ooa);
  const uint32_t x0c = lgpu_sf_sub(lgpu_sfp_bits(scr[0][0]), LGPU_SF_HALF);
  const uint32_t y0c = lgpu_sf_sub(lgpu_sfp_bits(scr[0][1]), LGPU_SF_HALF);
  for (int ch = 0; ch < 8; ch++) {
    const uint32_t da01 = lgpu_sf_sub(lgpu_sfp_bits(attr[0][ch]),
                                      lgpu_sfp_bits(attr[1][ch]));
    const uint32_t da20 = lgpu_sf_sub(lgpu_sfp_bits(attr[2][ch]),
                                      lgpu_sfp_bits(attr[0][ch]));
    const uint32_t dadx = lgpu_sf_sub(lgpu_sf_mul(da01, dy20_ooa),
                                      lgpu_sf_mul(da20, dy01_ooa));
    const uint32_t dady = lgpu_sf_sub(lgpu_sf_mul(da20, dx01_ooa),
                                      lgpu_sf_mul(da01, dx20_ooa));
    s->coef_dadx[ch] = lgpu_sfp_float(dadx);
    s->coef_dady[ch] = lgpu_sfp_float(dady);
    s->coef_a0[ch] = lgpu_sfp_float(lgpu_sf_sub(
        lgpu_sfp_bits(attr[0][ch]),
        lgpu_sf_add(lgpu_sf_mul(dadx, x0c), lgpu_sf_mul(dady, y0c))));
  }

  // ---- BIN: bbox (lp_setup_tri.c form) + touched tiles + cost.
  int32_t minx = fx[0] < fx[1] ? (fx[0] < fx[2] ? fx[0] : fx[2])
                               : (fx[1] < fx[2] ? fx[1] : fx[2]);
  int32_t maxx = fx[0] > fx[1] ? (fx[0] > fx[2] ? fx[0] : fx[2])
                               : (fx[1] > fx[2] ? fx[1] : fx[2]);
  int32_t miny = fy[0] < fy[1] ? (fy[0] < fy[2] ? fy[0] : fy[2])
                               : (fy[1] < fy[2] ? fy[1] : fy[2]);
  int32_t maxy = fy[0] > fy[1] ? (fy[0] > fy[2] ? fy[0] : fy[2])
                               : (fy[1] > fy[2] ? fy[1] : fy[2]);
  s->bbox[0] = minx >> 8;
  s->bbox[1] = miny >> 8;
  s->bbox[2] = (maxx - 1) >> 8;
  s->bbox[3] = (maxy - 1) >> 8;
  s->frontfacing = (uint32_t)frontfacing;
  if (s->bbox[0] < 0) s->bbox[0] = 0;
  if (s->bbox[1] < 0) s->bbox[1] = 0;
  if (s->bbox[2] >= (int)LGPU_FB_W) s->bbox[2] = LGPU_FB_W - 1;
  if (s->bbox[3] >= (int)LGPU_FB_H) s->bbox[3] = LGPU_FB_H - 1;

  uint32_t n = 0;
  for (uint32_t ty = (uint32_t)s->bbox[1] / LGPU_TILE;
       ty <= (uint32_t)s->bbox[3] / LGPU_TILE; ty++)
    for (uint32_t tx = (uint32_t)s->bbox[0] / LGPU_TILE;
         tx <= (uint32_t)s->bbox[2] / LGPU_TILE; tx++) {
      // Cost: 4x4 stamps of the tile inside the bbox (BIN estimate).
      int x0 = tx * LGPU_TILE, y0 = ty * LGPU_TILE;
      int x1 = x0 + LGPU_TILE - 1, y1 = y0 + LGPU_TILE - 1;
      int ix0 = x0 > s->bbox[0] ? x0 : s->bbox[0];
      int iy0 = y0 > s->bbox[1] ? y0 : s->bbox[1];
      int ix1 = x1 < s->bbox[2] ? x1 : s->bbox[2];
      int iy1 = y1 < s->bbox[3] ? y1 : s->bbox[3];
      uint32_t cost = (uint32_t)(((ix1 - ix0) / 4 + 1) * ((iy1 - iy0) / 4 + 1));
      struct lgpu_tile_entry te;
      te.tx = (uint16_t)tx;
      te.ty = (uint16_t)ty;
      te.cost = cost;
      te.reserved = 0;
      lgpu_bus_write(LGPU_BUS_GPU,
                     q->arena_off + LGPU_ARENA_TILES_OFF +
                         (uint64_t)n * sizeof(te),
                     &te, sizeof(te));
      n++;
    }
  s->n_tiles = n;
  lgpu_bus_write(LGPU_BUS_GPU, q->arena_off, s, sizeof(*s));
  lgpu_bus_fence();
  stat_inc(LGPU_STAT_ITEMS);
  stat_set(LGPU_STAT_TILES, n);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_geom <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_sfp_init();
  lgpu_bus_watch_set_self(LGPU_BLK_GEOM);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_GEOM;

  const uint64_t ring_off = LGPU_GPU_OFF_Q_GEOM;
  const uint64_t slots_base = ring_off + sizeof(struct lgpu_ring_hdr);

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_GEOM) + 4, 1);
  LGPU_LOG(GEOM, "lgpu_geom: ready\n");
  for (;;) {
    uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, tail));
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, head));
    if (tail == head) { lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_GEOM_QGEOM)); continue; }
    uint32_t n_entries = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
    struct lgpu_geom_req q;
    lgpu_bus_read(LGPU_BUS_GPU,
                  slots_base + (uint64_t)(tail % n_entries) * sizeof(q),
                  &q, sizeof(q));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ring_off + offsetof(struct lgpu_ring_hdr, tail), tail + 1);
    if (q.type != LGPU_GEOM_DRAW || do_draw(&q) != 0) {
      LGPU_ERR("lgpu_geom: HARD ERROR on draw seq %u\n", q.seq);
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_GEOM) + 4, 0xDEAD);
      return 1;
    }
    stat_inc(LGPU_STAT_REQ);
    lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_GEOM) + 4, q.seq);
  }
  return 0;
}
