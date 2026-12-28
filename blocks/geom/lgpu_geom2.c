// lgpu_geom2.c — Geometry Front-End block (VF.TG.PA.SETUP), M2 form.
//
// Consumes lgpu_geom2_req (one draw; the firmware parses the
// packet stream and dispatches per draw, as at M1) from Q2_GEOM.
// The draw's prims are appended to the v2 prim arena at the arena
// header's n_prims; the firmware's D2 queue is built over the
// arena afterwards. Per draw:
//   VF    — deinterleave the whole vertex buffer into S9 records
//           using the request's element list (missing components
//           filled (0,0,0,1) — the sim VS shim's marshaling).
//   VS    — every buffer vertex shaded once via the SH block
//           (stage VS over the VS_DISPATCH2 tunnel, 32-lane warps), outputs kept in
//           the arena scratch for assembly.
//   PA    — indexed / non-indexed assembly; general frustum
//           clipping implementing draw's clip stage
//           (draw_pipe_clip.c) operation for operation: the same
//           plane set (clip_halfz plane 4 = (0,0,1,0)), the same
//           signed-distance form and t selection, attributes
//           interpolated in clip space, window coordinates of
//           clipped vertices recomputed in draw's mul form (the
//           unclipped vertices keep the fmaf form of the VS
//           epilogue), and emit_poly's fan order (i-1, i, 0).
//   SETUP — fixed-point snap, half-edge planes, and interp
//           coefficients in the exact float sequence of the setup
//           JIT's calc_coef4 (as M1), generalized to the bundle's
//           FS interp channel count: setup channels 0..3 are the
//           position slot, channels 4.. are the FS interp channels
//           in attr order (attr = input_slot*4 + component,
//           E-S2-1), sourced from VS out slot 1+input_slot and
//           premultiplied by 1/w (all-perspective, as M1). The
//           setup record also carries the draw's scissor and depth
//           mode (from the draw-state record) for RAST/BE.
//   BIN   — bbox + touched-tile list with stamp-count cost, in
//           the prim slot (as M1).
// TG is its own block process (lgpu_tg.c, ADR-0016); no
// tessellating draw reaches this GEOM form yet.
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

// VS scratch lives in the arena2 tail past the prim slots:
// HDR_SIZE + MAX_PRIMS * PRIM_SIZE = 0x3C1000; two 64 KiB record
// areas (2048 verts x 32 B) end at 0x3E1000, inside the 4 MiB arena.
#define VSIN2_OFF  (LGPU_GPU_OFF_ARENA2 + 0x3C1000ull)
#define VSOUT2_OFF (LGPU_GPU_OFF_ARENA2 + 0x3D1000ull)
#define VS_MAX_VERTS 2048  // scratch capacity (64 KiB / 32 B records)

static uint32_t geom_seq = 100;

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

// ------------------------------------------------------------ clipping
// One vertex in the clip stage: clip-space position, window
// position (valid for unclipped vertices), and the varying slot
// (VS out slot 1) in clip space.
struct cvert {
  float clip[4];
  float scr[4];
  float vary[4];
};

static const float clip_planes[6][4] = {
  {-1, 0, 0, 1}, {1, 0, 0, 1}, {0, -1, 0, 1},
  {0, 1, 0, 1},  {0, 0, 1, 0}, {0, 0, -1, 1},  // plane 4: clip_halfz
};

static float dot4(const float *a, const float *b) {
  uint32_t s = lgpu_sf_add(lgpu_sf_mul(lgpu_sfp_bits(a[0]),
                                       lgpu_sfp_bits(b[0])),
                           lgpu_sf_mul(lgpu_sfp_bits(a[1]),
                                       lgpu_sfp_bits(b[1])));
  s = lgpu_sf_add(s, lgpu_sf_mul(lgpu_sfp_bits(a[2]),
                                 lgpu_sfp_bits(b[2])));
  s = lgpu_sf_add(s, lgpu_sf_mul(lgpu_sfp_bits(a[3]),
                                 lgpu_sfp_bits(b[3])));
  return lgpu_sfp_float(s);
}

// draw_pipe_clip.c interp(): dst = out + t * (in - out) per
// component (LINTERP), applied to the clip position and to the
// perspective varying slot. (Noperspective attribs would take
// interp's t_nopersp path; neither gated workload has any.)
static void clip_interp(struct cvert *dst, float t,
                        const struct cvert *in,
                        const struct cvert *out) {
  const uint32_t tb = lgpu_sfp_bits(t);
  for (int c = 0; c < 4; c++)
    dst->clip[c] = lgpu_sfp_float(lgpu_sf_add(
        lgpu_sfp_bits(out->clip[c]),
        lgpu_sf_mul(tb, lgpu_sf_sub(lgpu_sfp_bits(in->clip[c]),
                                    lgpu_sfp_bits(out->clip[c])))));
  for (int c = 0; c < 4; c++)
    dst->vary[c] = lgpu_sfp_float(lgpu_sf_add(
        lgpu_sfp_bits(out->vary[c]),
        lgpu_sf_mul(tb, lgpu_sf_sub(lgpu_sfp_bits(in->vary[c]),
                                    lgpu_sfp_bits(out->vary[c])))));
}

// draw's viewport recompute for created vertices, in its mul form
// (pos * oow * scale + trans — NOT the fmaf form the VS epilogue
// used for the original vertices).
static void clip_viewport(struct cvert *v, const float vp_scale[3],
                          const float vp_translate[3]) {
  const uint32_t oow = lgpu_sf_div(LGPU_SF_1, lgpu_sfp_bits(v->clip[3]));
  for (int c = 0; c < 3; c++)
    v->scr[c] = lgpu_sfp_float(lgpu_sf_add(
        lgpu_sf_mul(lgpu_sf_mul(lgpu_sfp_bits(v->clip[c]), oow),
                    lgpu_sfp_bits(vp_scale[c])),
        lgpu_sfp_bits(vp_translate[c])));
  v->scr[3] = lgpu_sfp_float(oow);
}

// do_clip_tri transcribed: planes in ffs order of the primitive
// mask; per plane, the walk starts at vertex 0 and emits the
// previous vertex when it is inside, then the crossing vertex when
// the sign changes, with draw's exact t selection. Returns the
// output vertex count (0 = culled / discarded).
static int clip_tri(struct cvert *out, const struct cvert in[3],
                    uint32_t prim_mask, const float vp_scale[3],
                    const float vp_translate[3]) {
  static struct cvert lists[2][13];
  memcpy(lists[0], in, 3 * sizeof(struct cvert));
  int cur = 0, n = 3;
  uint32_t mask = prim_mask;
  while (mask && n >= 3) {
    const int plane_idx = __builtin_ffs((int)mask) - 1;
    mask &= ~(1u << plane_idx);
    const float *plane = clip_planes[plane_idx];
    struct cvert *inlist = lists[cur];
    struct cvert *outlist = lists[cur ^ 1];
    inlist[n] = inlist[0];  // prevent rotation of vertices
    float dp_prev = dot4(inlist[0].clip, plane);
    if (!lgpu_sf_isfinite(lgpu_sfp_bits(dp_prev))) return 0;  // draw discards on inf/nan
    const struct cvert *vert_prev = &inlist[0];
    int outcount = 0;
    for (int i = 1; i <= n; i++) {
      const struct cvert *vert = &inlist[i];
      const float dp = dot4(vert->clip, plane);
      if (!lgpu_sf_isfinite(lgpu_sfp_bits(dp))) return 0;
      int different_sign;
      if (!lgpu_sf_lt(lgpu_sfp_bits(dp_prev), LGPU_SF_0)) {
        outlist[outcount++] = *vert_prev;
        different_sign = lgpu_sf_lt(lgpu_sfp_bits(dp), LGPU_SF_0);
      } else {
        different_sign = !lgpu_sf_lt(lgpu_sfp_bits(dp), LGPU_SF_0);
      }
      if (different_sign) {
        struct cvert *nv = &outlist[outcount++];
        const uint32_t denom = lgpu_sf_sub(lgpu_sfp_bits(dp),
                                           lgpu_sfp_bits(dp_prev));
        if (lgpu_sf_lt(lgpu_sfp_bits(dp), LGPU_SF_0)) {  // going out of bounds
          if (lgpu_sf_lt(lgpu_sf_neg(lgpu_sfp_bits(dp)),
                         lgpu_sfp_bits(dp_prev))) {
            const float t = lgpu_sfp_float(lgpu_sf_div(
                lgpu_sfp_bits(dp), denom));
            clip_interp(nv, t, vert_prev, vert);
          } else {
            const float t = lgpu_sfp_float(lgpu_sf_div(
                lgpu_sf_neg(lgpu_sfp_bits(dp_prev)), denom));
            clip_interp(nv, t, vert, vert_prev);
          }
        } else {                   // coming back in
          if (lgpu_sf_lt(lgpu_sf_neg(lgpu_sfp_bits(dp_prev)),
                         lgpu_sfp_bits(dp))) {
            const float t = lgpu_sfp_float(lgpu_sf_div(
                lgpu_sf_neg(lgpu_sfp_bits(dp_prev)), denom));
            clip_interp(nv, t, vert, vert_prev);
          } else {
            const float t = lgpu_sfp_float(lgpu_sf_div(
                lgpu_sfp_bits(dp), denom));
            clip_interp(nv, t, vert_prev, vert);
          }
        }
        clip_viewport(nv, vp_scale, vp_translate);
      }
      vert_prev = vert;
      dp_prev = dp;
    }
    n = outcount;
    cur ^= 1;
  }
  if (n < 3) return 0;
  memcpy(out, lists[cur], (size_t)n * sizeof(struct cvert));
  return n;
}

// ------------------------------------------------------------ setup
// SETUP + BIN for one output triangle into its prim slot.
static void setup_tri(uint32_t prim_id, const struct cvert v_in[3],
                      const struct lgpu_geom2_req *q,
                      const struct lgpu_draw_state *ds,
                      int n_channels) {
  float scr[3][4], vary[3][4];
  for (int i = 0; i < 3; i++) {
    memcpy(scr[i], v_in[i].scr, sizeof(scr[i]));
    memcpy(vary[i], v_in[i].vary, sizeof(vary[i]));
  }
  uint64_t slot_off = q->arena_off + LGPU_ARENA2_HDR_SIZE +
                      (uint64_t)prim_id * LGPU_ARENA2_PRIM_SIZE;
  struct lgpu_setup_rec2 srec;
  struct lgpu_setup_rec2 *s = &srec;
  memset(s, 0, sizeof(*s));
  s->draw_state_off = q->draw_state_off;
  s->depth_mode = ds->depth_mode;
  memcpy(s->scissor, ds->scissor, sizeof(s->scissor));

  // The float interpolation coefficients are computed in the
  // ORIGINAL vertex order, anchored at v0, exactly as llvmpipe's
  // JIT setup (lp_state_setup.c calc_coef4) receives them:
  // lp_setup_tri.c does not reorder vertices for winding (its only
  // reorder is the DEBUG_ACCURATE_A0 rotation, off by default).
  // Reordering here (an earlier form of this code swapped v0/v1
  // for negative area) changes the a0 anchor and with it the
  // rounding walk of every interpolated value -- invisible on
  // smooth color ramps, but it flips NEAREST texel selection at
  // texel-boundary pixels against the golden path (M2 finding
  // F-CLIP-COEF). The fixed-point edge planes below still use a
  // locally swapped copy so the rasterizer's coverage convention
  // (all plane values > 0 inside) is unchanged.
  int frontfacing = 1;
  uint32_t area2;
  {
    const uint32_t adx01 = lgpu_sf_sub(lgpu_sfp_bits(scr[0][0]),
                                       lgpu_sfp_bits(scr[1][0]));
    const uint32_t ady01 = lgpu_sf_sub(lgpu_sfp_bits(scr[0][1]),
                                       lgpu_sfp_bits(scr[1][1]));
    const uint32_t adx20 = lgpu_sf_sub(lgpu_sfp_bits(scr[2][0]),
                                       lgpu_sfp_bits(scr[0][0]));
    const uint32_t ady20 = lgpu_sf_sub(lgpu_sfp_bits(scr[2][1]),
                                       lgpu_sfp_bits(scr[0][1]));
    area2 = lgpu_sf_sub(lgpu_sf_mul(adx01, ady20),
                        lgpu_sf_mul(ady01, adx20));
    if (lgpu_sf_eq(area2, LGPU_SF_0)) {
      s->n_tiles = 0;
      lgpu_bus_write(LGPU_BUS_GPU, slot_off, s, sizeof(*s));
      return;
    }
    if (lgpu_sf_lt(area2, LGPU_SF_0)) frontfacing = 0;
  }

  // Fixed-point edge planes + bbox from a locally swapped copy
  // (negative area -> swap v0/v1) so coverage is uniform.
  float fscr[3][2];
  for (int i = 0; i < 3; i++) {
    fscr[i][0] = scr[i][0];
    fscr[i][1] = scr[i][1];
  }
  if (lgpu_sf_lt(area2, LGPU_SF_0)) {
    float t0 = fscr[0][0], t1 = fscr[0][1];
    fscr[0][0] = fscr[1][0]; fscr[0][1] = fscr[1][1];
    fscr[1][0] = t0; fscr[1][1] = t1;
  }
  int32_t fx[3], fy[3];
  for (int i = 0; i < 3; i++) {
    fx[i] = lgpu_sf_rint_i32(lgpu_sf_mul(
        LGPU_SF_256, lgpu_sf_sub(lgpu_sfp_bits(fscr[i][0]), LGPU_SF_HALF)));
    fy[i] = lgpu_sf_rint_i32(lgpu_sf_mul(
        LGPU_SF_256, lgpu_sf_sub(lgpu_sfp_bits(fscr[i][1]), LGPU_SF_HALF)));
  }
  const int32_t dx01 = fx[0] - fx[1], dy01 = fy[0] - fy[1];
  const int32_t dx20 = fx[2] - fx[0], dy20 = fy[2] - fy[0];
  const int32_t p_dcdx[3] = {dy01, fy[1] - fy[2], dy20};
  const int32_t p_dcdy[3] = {dx01, fx[1] - fx[2], dx20};
  for (int i = 0; i < 3; i++) {
    int64_t c = (int64_t)p_dcdx[i] * fx[i] - (int64_t)p_dcdy[i] * fy[i];
    if (p_dcdx[i] < 0) c++;
    else if (p_dcdx[i] == 0 && p_dcdy[i] > 0) c++;
    int32_t eo = 0;
    if (p_dcdx[i] < 0) eo -= p_dcdx[i];
    if (p_dcdy[i] > 0) eo += p_dcdy[i];
    s->plane[i].c = c;
    s->plane[i].dcdx = p_dcdx[i];
    s->plane[i].dcdy = p_dcdy[i];
    s->plane[i].eo = eo;
  }

  // attr channels: 0..3 position slot; 4..4+N-1 the FS interp
  // channels (attr order), sourced from the varying slot.
  float attr[3][8];
  for (int i = 0; i < 3; i++) {
    for (int ch = 0; ch < 4; ch++) attr[i][ch] = scr[i][ch];
    for (int ch = 0; ch < n_channels; ch++) {
      const int slot = ch / 4, comp = ch % 4;
      attr[i][4 + ch] = (slot == 0) ? vary[i][comp] : 0.0f;
    }
  }
  for (int i = 0; i < 3; i++)
    for (int ch = 4; ch < 4 + n_channels; ch++)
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
  for (int ch = 0; ch < 4 + n_channels; ch++) {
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
      int x0 = (int)tx * LGPU_TILE, y0 = (int)ty * LGPU_TILE;
      int x1 = x0 + LGPU_TILE - 1, y1 = y0 + LGPU_TILE - 1;
      int ix0 = x0 > s->bbox[0] ? x0 : s->bbox[0];
      int iy0 = y0 > s->bbox[1] ? y0 : s->bbox[1];
      int ix1 = x1 < s->bbox[2] ? x1 : s->bbox[2];
      int iy1 = y1 < s->bbox[3] ? y1 : s->bbox[3];
      struct lgpu_tile_entry te;
      te.tx = (uint16_t)tx;
      te.ty = (uint16_t)ty;
      te.cost = (uint32_t)(((ix1 - ix0) / 4 + 1) *
                           ((iy1 - iy0) / 4 + 1));
      te.reserved = 0;
      lgpu_bus_write(LGPU_BUS_GPU,
                     slot_off + LGPU_ARENA2_TILES_OFF +
                         (uint64_t)n * sizeof(te),
                     &te, sizeof(te));
      n++;
    }
  s->n_tiles = n;
  lgpu_bus_write(LGPU_BUS_GPU, slot_off, s, sizeof(*s));
}

// ------------------------------------------------------------ draw
static int run_vs_warp(const struct lgpu_geom2_req *q, uint32_t voff,
                       uint32_t count, uint32_t seq) {
  // The request travels the VS_DISPATCH2 stream tunnel (fabric
  // stage 1); the doorbell rendezvous protocol below is
  // unchanged, but its wait is the fabric watch on the
  // acknowledge word (stage 2): the 60000-try bound is now a
  // bound of watch waits, each returning on SH's acknowledge
  // write or at the backstop.
  struct lgpu_sh2_req sr;
  memset(&sr, 0, sizeof(sr));
  sr.stage = LGPU_SH_VS;
  sr.seq = seq;
  sr.bundle_off = q->bundle_off;
  sr.in_off = VSIN2_OFF + (uint64_t)voff * 32;
  sr.out_off = VSOUT2_OFF + (uint64_t)voff * 32;
  sr.count = count;
  lgpu_bus_stream_push(LGPU_TUN_VS_DISPATCH2, &sr);
  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH), seq);
  for (int i = 0; i < 60000 && lgpu_bus_reg_rd(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH) + 4) != seq; i++) lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_GEOM_DB_ACK));
  if (lgpu_bus_reg_rd(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_SH) + 4) != seq) {
    LGPU_ERR("lgpu_geom2: SH VS dispatch timed out / faulted\n");
    return -1;
  }
  return 0;
}

static int do_draw(const struct lgpu_geom2_req *q) {
  struct lgpu_bundle_hdr brec;
  lgpu_bus_read(LGPU_BUS_GPU, q->bundle_off, &brec, sizeof(brec));
  const struct lgpu_bundle_hdr *b = &brec;
  if (b->magic != LGPU_BUNDLE_MAGIC) return -1;
  const int n_channels = (int)b->interp_channels;
  if (n_channels < 0 || n_channels > 4) return -1;
  if (b->vs_out_slots != 2) {
    LGPU_ERR("lgpu_geom2: vs_out_slots %u unsupported (2 expected)\n",
            b->vs_out_slots);
    return -1;
  }
  if (q->vcount > VS_MAX_VERTS) {
    LGPU_ERR("lgpu_geom2: vcount %u over scratch capacity\n",
            q->vcount);
    return -1;
  }
  struct lgpu_draw_state dsrec;
  lgpu_bus_read(LGPU_BUS_GPU, q->draw_state_off, &dsrec, sizeof(dsrec));
  const struct lgpu_draw_state *ds = &dsrec;
  if (lgpu_bus_rd32(LGPU_BUS_GPU,
                    q->arena_off + offsetof(struct lgpu_arena2_hdr, magic)) !=
      LGPU_ARENA2_MAGIC) return -1;
  uint32_t prim_id = lgpu_bus_rd32(LGPU_BUS_GPU,
      q->arena_off + offsetof(struct lgpu_arena2_hdr, n_prims));
  const uint32_t prim_base = prim_id;

  // ---- VF: the whole vertex buffer -> S9 records. Records are
  // read-modify-written so slots past the element list keep their
  // previous contents, exactly as the in-place form did.
  for (uint32_t i = 0; i < q->vcount; i++) {
    float r[8];
    lgpu_bus_read(LGPU_BUS_GPU, VSIN2_OFF + (uint64_t)i * 32, r,
                  sizeof(r));
    for (uint32_t e = 0; e < q->n_elems && e < 2; e++) {
      float src[4];
      const uint32_t nrd = q->elems[e].ncomp < 4 ? q->elems[e].ncomp : 4;
      lgpu_bus_read(LGPU_BUS_GPU,
                    q->vbuf_off + (uint64_t)i * q->vstride +
                        q->elems[e].offset,
                    src, nrd * 4);
      for (uint32_t c = 0; c < 4; c++)
        r[e * 4 + c] = c < q->elems[e].ncomp
            ? src[c] : (c == 3 ? 1.0f : 0.0f);
    }
    lgpu_bus_write(LGPU_BUS_GPU, VSIN2_OFF + (uint64_t)i * 32, r,
                   sizeof(r));
  }
  lgpu_bus_fence();

  // ---- VS: shade every buffer vertex once, 32-lane warps.
  for (uint32_t base = 0; base < q->vcount; base += 32) {
    const uint32_t chunk = q->vcount - base < 32 ? q->vcount - base : 32;
    if (run_vs_warp(q, base, chunk, geom_seq++) != 0) return -1;
  }
  static float outs_buf[VS_MAX_VERTS * 8];
  lgpu_bus_read(LGPU_BUS_GPU, VSOUT2_OFF, outs_buf,
                (uint64_t)q->vcount * 32);
  const float *outs = outs_buf;
  // Assembly stream length: indexed draws consume icount indices;
  // non-indexed draws consume (vcount - first_vertex) vertices --
  // vcount is the buffer-space end (first_vertex + count) so the
  // VS shades the whole prefix, but assembly must stop at the
  // draw's own count. (First exposed by the depth workload, the
  // first non-indexed v2 draw: the tail assembled a garbage
  // triangle past the buffer end.)
  const uint32_t stream = q->icount ? q->icount
                                    : q->vcount - q->first_vertex;

  // ---- PA + SETUP per primitive.
  for (uint32_t p = 0; p + 2 < stream; p += 3) {
    struct cvert cv[3];
    uint32_t prim_mask = 0;
    uint32_t vmasks[3];
    for (int i = 0; i < 3; i++) {
      uint32_t vidx;
      if (q->icount) {
        vidx = q->first_vertex +
               lgpu_bus_rd32(LGPU_BUS_GPU,
                             q->ibuf_off +
                                 (uint64_t)(q->first_index + p + i) * 4);
      } else {
        vidx = q->first_vertex + p + i;
      }
      const float *pos = outs + (size_t)vidx * 8;
      const float *var = outs + (size_t)vidx * 8 + 4;
      memcpy(cv[i].clip, pos, 16);
      memcpy(cv[i].vary, var, 16);
      vmasks[i] = clipmask(pos);
      prim_mask |= vmasks[i];
      const uint32_t invw = lgpu_sf_div(LGPU_SF_1, lgpu_sfp_bits(pos[3]));
      cv[i].scr[0] = lgpu_sfp_float(lgpu_sf_muladd(
          lgpu_sf_mul(lgpu_sfp_bits(pos[0]), invw),
          lgpu_sfp_bits(q->vp_scale[0]),
          lgpu_sfp_bits(q->vp_translate[0])));
      cv[i].scr[1] = lgpu_sfp_float(lgpu_sf_muladd(
          lgpu_sf_mul(lgpu_sfp_bits(pos[1]), invw),
          lgpu_sfp_bits(q->vp_scale[1]),
          lgpu_sfp_bits(q->vp_translate[1])));
      cv[i].scr[2] = lgpu_sfp_float(lgpu_sf_muladd(
          lgpu_sf_mul(lgpu_sfp_bits(pos[2]), invw),
          lgpu_sfp_bits(q->vp_scale[2]),
          lgpu_sfp_bits(q->vp_translate[2])));
      cv[i].scr[3] = lgpu_sfp_float(invw);
    }
    if (prim_id >= LGPU_ARENA2_MAX_PRIMS) return -1;
    if ((vmasks[0] & vmasks[1] & vmasks[2]) != 0) {
      // trivially outside one plane: zero-tile prim slot
      uint64_t slot_off = q->arena_off + LGPU_ARENA2_HDR_SIZE +
                          (uint64_t)prim_id * LGPU_ARENA2_PRIM_SIZE;
      struct lgpu_setup_rec2 srec;
      memset(&srec, 0, sizeof(srec));
      srec.draw_state_off = q->draw_state_off;
      srec.n_tiles = 0;
      lgpu_bus_write(LGPU_BUS_GPU, slot_off, &srec, sizeof(srec));
      prim_id++;
      continue;
    }
    if (prim_mask == 0) {
      // Unclipped: the prim reaches SETUP in the original vertex
      // order, as in the golden path (draw emits unclipped prims
      // unchanged; only the clipper's emit_poly fans/rotates).
      // Fanning here would rotate the coefficient anchor to v1
      // and change every interpolant's rounding walk (F-CLIP-COEF).
      if (prim_id >= LGPU_ARENA2_MAX_PRIMS) return -1;
      setup_tri(prim_id, cv, q, ds, n_channels);
      prim_id++;
      continue;
    }
    struct cvert poly[12];
    int n = clip_tri(poly, cv, prim_mask, q->vp_scale, q->vp_translate);
    stat_inc(9);  // clipped prims (audit counter)
    if (n < 3) continue;  // clipped away entirely: no prim slot
    for (int f = 2; f < n; f++) {
      // emit_poly order (provoking vertex last): (i-1, i, 0)
      struct cvert tri[3] = {poly[f - 1], poly[f], poly[0]};
      if (prim_id >= LGPU_ARENA2_MAX_PRIMS) return -1;
      setup_tri(prim_id, tri, q, ds, n_channels);
      prim_id++;
    }
  }
  lgpu_bus_wr32(LGPU_BUS_GPU,
                q->arena_off + offsetof(struct lgpu_arena2_hdr, n_prims),
                prim_id);
  lgpu_bus_fence();
  stat_add(LGPU_STAT_ITEMS, prim_id - prim_base);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_geom2 <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_sfp_init();
  lgpu_bus_watch_set_self(LGPU_BLK_GEOM);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_GEOM;
  const uint64_t ring_off = LGPU_GPU_OFF_Q2_GEOM;
  const uint64_t slots_base = ring_off + sizeof(struct lgpu_ring_hdr);

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_GEOM) + 4, 1);
  LGPU_LOG(GEOM, "lgpu_geom2: ready\n");
  for (;;) {
    uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, tail));
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, head));
    if (tail == head) { lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_GEOM_Q2GEOM)); continue; }
    uint32_t n_entries = lgpu_bus_rd32(LGPU_BUS_GPU,
        ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
    struct lgpu_geom2_req q;
    lgpu_bus_read(LGPU_BUS_GPU,
                  slots_base + (uint64_t)(tail % n_entries) * sizeof(q),
                  &q, sizeof(q));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ring_off + offsetof(struct lgpu_ring_hdr, tail), tail + 1);
    if (q.type != 2 || do_draw(&q) != 0) {
      LGPU_ERR("lgpu_geom2: HARD ERROR on draw seq %u\n", q.seq);
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_GEOM) + 4, 0xDEAD);
      return 1;
    }
    stat_inc(LGPU_STAT_REQ);
    lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_GEOM) + 4, q.seq);
  }
  return 0;
}
