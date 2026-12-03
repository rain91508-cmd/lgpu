// lgpu_tex.c — the TEX block (texture samplers), M2 form.
//
// TEX is its own process (G7), consuming lgpu_tex_req work from the
// Q2_TEXREQ ring in GPU space and posting lgpu_tex_resp to
// Q2_TEXRESP. M2 form is synchronous request/response (the issuing
// warp waits); the format is final — request ids are carried so the
// M3 async discipline changes behavior, not formats.
//
// Sampling is gallivm's own code, by construction: the JIT-wrapper
// service of the sim phase (lp_lgpu_tex.c, copied verbatim into this
// directory) compiles lp_build_sample_soa_code wrappers keyed by the
// static states, exactly as in S3. What the block adds is the state
// synthesis the sim got from llvmpipe's live draw state: the static
// texture/sampler states and the dynamic lp_jit_texture /
// lp_jit_sampler are built HERE from the pinned LGPU descriptor
// tables (D-ISA-13), using gallium's own constructors
// (lp_sampler_static_texture_state / lp_sampler_static_sampler_state
// / lp_jit_sampler_from_pipe) fed with fabricated pipe state that
// carries exactly the descriptor's values. Descriptor base_va
// fields are GPU-space offsets; the block reaches the descriptor
// tables and texel data through bus transactions, and the JIT
// sampler's base pointer is programmed through the bus's one
// window grant for this block (bus exception (i), lgpu_bus.h).
//
// Handle validation is D-ISA-13's: a handle must be entry-aligned
// and inside the table published in the request's launch state, or
// the request faults (the SH block turns a fault response into a
// warp fault).
//
// M3 form: the block serves requests ASYNCHRONOUSLY (G7). Requests
// are ingested from the ring into an in-flight table
// (LGPU_TEX3_INFLIGHT entries) and served from the table, so
// requests from multiple warps are in flight concurrently and
// responses may complete out of order across warps (the service
// policy is newest-first at the start of a burst, then round-
// robin; see main()). Correctness never depends on response
// order: every response carries its request_id and SH matches on
// it. tex.load / tex.store are implemented here as direct texel
// accesses (level 0, format 1) under the M3 marshaling convention
// in lgpu_m3.h.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"
#include "../common/lgpu_m3.h"
#include "../sh/lgpu_enc.h"
#include <math.h>

#include "pipe/p_state.h"
#include "pipe/p_defines.h"
#include "gallivm/lp_bld_sample.h"
#include "gallivm/lp_bld_jit_types.h"
#include "gallivm/lp_bld_init.h"
#include "lp_jit.h"
#include "lp_lgpu_tex.h"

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

// ------------------------------------------------------------ synthesis
static enum pipe_format desc_format_pipe(uint8_t f) {
  switch (f) {
    case 1: return PIPE_FORMAT_R8G8B8A8_UNORM;
    case 2: return PIPE_FORMAT_R8G8B8A8_SRGB;
    case 3: return PIPE_FORMAT_B8G8R8A8_UNORM;
    case 4: return PIPE_FORMAT_B8G8R8A8_SRGB;
    case 5: return PIPE_FORMAT_R8_UNORM;
    case 6: return PIPE_FORMAT_R8G8_UNORM;
    case 7: return PIPE_FORMAT_R16G16B16A16_FLOAT;
    case 8: return PIPE_FORMAT_R32_FLOAT;
    case 9: return PIPE_FORMAT_R32G32_FLOAT;
    case 10: return PIPE_FORMAT_R32G32B32A32_FLOAT;
    case 11: return PIPE_FORMAT_R8G8B8A8_SNORM;
    case 12: return PIPE_FORMAT_Z32_FLOAT;
    default: return PIPE_FORMAT_NONE;
  }
}

// Per-(image,sampler) synthesized gallivm state, cached across
// requests (the descriptor tables are rebuilt per draw at M2's
// scale; the cache key is the full descriptor set bytes).
#define TEX_CACHE_MAX 64
struct tex_entry {
  uint8_t img0[32];        // level-0 image descriptor bytes
  uint32_t levels;
  uint8_t samp[16];        // sampler descriptor bytes (zero for fetch)
  struct lp_static_texture_state tex_state;
  struct lp_static_sampler_state samp_state;
  struct lp_jit_texture jit_tex;
  struct lp_jit_sampler jit_samp;
  uint64_t base_off;       // GPU offset of level-0 texel data
  uint32_t mip_offsets[16];
  uint32_t row_strides[16];
  uint32_t img_strides[16];
};
static struct tex_entry tex_cache[TEX_CACHE_MAX];
static unsigned nr_tex_cache;

static const float border_colors[6][4] = {
  {0, 0, 0, 0}, {0, 0, 0, 0},              // transparent black (f/i)
  {0, 0, 0, 1}, {0, 0, 0, 1},              // opaque black (f/i)
  {1, 1, 1, 1}, {1, 1, 1, 1},              // opaque white (f/i)
};

// Build (or fetch) the synthesized state for one image entry.
// img_handle is the validated byte offset into the image table.
// Returns NULL on an unusable descriptor.
static struct tex_entry *tex_synthesize(const struct lgpu_tex_req *rq,
                                        uint64_t img_handle,
                                        uint64_t samp_handle,
                                        int is_fetch) {
  struct lgpu_img_desc img0rec;
  lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + img_handle, &img0rec,
                sizeof(img0rec));
  const struct lgpu_img_desc *img0 = &img0rec;
  if (img0->levels == 0 || img0->levels > 16) return NULL;
  const enum pipe_format pfmt = desc_format_pipe(img0->format);
  if (pfmt == PIPE_FORMAT_NONE) return NULL;
  // The handle names the level-0 entry; entries for the other
  // levels follow consecutively (the table construction contract).
  if (img_handle + (uint64_t)img0->levels * 32 > rq->img_table_bytes)
    return NULL;
  struct lgpu_samp_desc sdrec;
  const struct lgpu_samp_desc *sd = NULL;
  if (!is_fetch) {
    lgpu_bus_read(LGPU_BUS_GPU, rq->samp_table_off + samp_handle, &sdrec,
                  sizeof(sdrec));
    sd = &sdrec;
  }

  for (unsigned i = 0; i < nr_tex_cache; i++) {
    struct tex_entry *e = &tex_cache[i];
    if (e->levels == img0->levels &&
        memcmp(e->img0, img0, 32) == 0 &&
        e->base_off == img0->base_va &&
        (is_fetch || memcmp(e->samp, sd, 16) == 0))
      return e;
  }
  if (nr_tex_cache >= TEX_CACHE_MAX) return NULL;
  struct tex_entry *e = &tex_cache[nr_tex_cache];
  memset(e, 0, sizeof(*e));
  memcpy(e->img0, img0, 32);
  e->levels = img0->levels;
  e->base_off = img0->base_va;
  if (sd) memcpy(e->samp, sd, 16);
  for (uint32_t l = 0; l < img0->levels; l++) {
    struct lgpu_img_desc drec;
    lgpu_bus_read(LGPU_BUS_GPU,
                  rq->img_table_off + img_handle + (uint64_t)l * 32,
                  &drec, sizeof(drec));
    const struct lgpu_img_desc *d = &drec;
    if (d->format != img0->format || d->levels != img0->levels)
      return NULL;
    e->mip_offsets[l] = (uint32_t)(d->base_va - img0->base_va);
    e->row_strides[l] = d->row_stride;
    e->img_strides[l] = d->img_stride;
  }

  // Static texture state via gallium's own constructor, fed with a
  // fabricated view carrying exactly the descriptor's values (the
  // texquad-class view: identity component mapping, all levels).
  struct pipe_resource res;
  memset(&res, 0, sizeof(res));
  res.target = (enum pipe_texture_target)img0->target;
  res.format = pfmt;
  res.width0 = img0->width;
  res.height0 = img0->height;
  res.depth0 = img0->depth;
  res.array_size = 1;
  res.last_level = img0->levels - 1;
  struct pipe_sampler_view view;
  memset(&view, 0, sizeof(view));
  view.format = pfmt;
  view.target = (enum pipe_texture_target)img0->target;
  view.texture = &res;
  view.swizzle_r = PIPE_SWIZZLE_X;
  view.swizzle_g = PIPE_SWIZZLE_Y;
  view.swizzle_b = PIPE_SWIZZLE_Z;
  view.swizzle_a = PIPE_SWIZZLE_W;
  view.u.tex.first_level = 0;
  view.u.tex.last_level = img0->levels - 1;
  lp_sampler_static_texture_state(&e->tex_state, &view);

  // Dynamic texture state (lp_jit_texture_from_pipe's field recipe,
  // with our GPU-space layout in place of llvmpipe's allocation).
  memset(&e->jit_tex, 0, sizeof(e->jit_tex));
  // Bus window exception (i): the JIT sampler dereferences this
  // base per texel inside compiled code; it cannot transact.
  e->jit_tex.base = lgpu_bus_window(LGPU_BUS_GPU, img0->base_va, 1);
  e->jit_tex.width = img0->width;
  e->jit_tex.height = (uint16_t)img0->height;
  e->jit_tex.depth = (uint16_t)img0->depth;
  e->jit_tex.first_level = 0;
  e->jit_tex.last_level = (uint8_t)(img0->levels - 1);
  for (uint32_t l = 0; l < img0->levels; l++) {
    e->jit_tex.row_stride[l] = e->row_strides[l];
    e->jit_tex.img_stride[l] = e->img_strides[l];
    e->jit_tex.mip_offsets[l] = e->mip_offsets[l];
  }

  if (!is_fetch) {
    struct pipe_sampler_state ps;
    memset(&ps, 0, sizeof(ps));
    ps.wrap_s = sd->wrap_s;
    ps.wrap_t = sd->wrap_t;
    ps.wrap_r = sd->wrap_r;
    ps.min_img_filter = sd->min_filter;
    ps.mag_img_filter = sd->mag_filter;
    ps.min_mip_filter = sd->mip_filter;
    ps.compare_mode = sd->compare_func ? PIPE_TEX_COMPARE_R_TO_TEXTURE
                                        : PIPE_TEX_COMPARE_NONE;
    ps.compare_func = sd->compare_func ? sd->compare_func - 1 : 0;
    ps.max_anisotropy = sd->max_aniso;
    ps.lod_bias = sd->lod_bias;
    ps.min_lod = sd->min_lod_x16 / 16.0f;
    ps.max_lod = sd->max_lod_x16 / 16.0f;
    const float *bc = border_colors[sd->border_color_idx < 6
                                        ? sd->border_color_idx : 0];
    memcpy(ps.border_color.f, bc, sizeof(ps.border_color.f));
    lp_sampler_static_sampler_state(&e->samp_state, &ps);
    lp_jit_sampler_from_pipe(&e->jit_samp, &ps);
  }
  nr_tex_cache++;
  return e;
}

// ------------------------------------------------------------ execution
#define TDBG(...) LGPU_LOG(TEX, __VA_ARGS__)
static int tex_exec(const struct lgpu_tex_req *rq,
                    struct lgpu_tex_resp *rp) {
  const unsigned f3 = rq->funct3;
  if (f3 == LGPU_TEX_F3_LOAD || f3 == LGPU_TEX_F3_STORE) {
    // M3 direct texel path (lgpu_m3.h): storage-image load/store
    // against the level-0 descriptor, format 1 (R8G8B8A8_UNORM),
    // 2D linear. Coords are integer bit patterns in coords[0..1];
    // out-of-range lanes drop silently. STORE data unpacks per
    // the M3 marshaling convention; lanes dead at issue do not
    // write (their side effects stopped when they died), while
    // lanes killed after issue are not in rq->dead and complete
    // normally (G7 (iv)).
    const uint32_t part = rq->active;
    const uint32_t lanes =
        f3 == LGPU_TEX_F3_STORE ? (part & ~rq->dead) : part;
    for (unsigned l = 0; l < 32; l++) {
      if (!(lanes & (1u << l))) continue;
      const uint64_t img_h = rq->img_handle[l];
      if (img_h % 32 != 0 || img_h + 32 > rq->img_table_bytes)
        return LGPU_TEX_FAULT;
      struct lgpu_img_desc drec;
      lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + img_h, &drec,
                    sizeof(drec));
      const struct lgpu_img_desc *d = &drec;
      if (d->format != 1 || d->target != 2 || d->tiling != 0)
        return LGPU_TEX_FAULT;
      int32_t x, y;
      memcpy(&x, &rq->coords[l][0], 4);
      memcpy(&y, &rq->coords[l][1], 4);
      if (x < 0 || y < 0 || (uint32_t)x >= d->width ||
          (uint32_t)y >= d->height)
        continue;
      const uint64_t px_off = d->base_va + (uint64_t)y * d->row_stride +
                              (uint64_t)x * 4;
      if (f3 == LGPU_TEX_F3_LOAD) {
        uint8_t px[4];
        lgpu_bus_read(LGPU_BUS_GPU, px_off, px, sizeof(px));
        for (unsigned c = 0; c < 4; c++) {
          float v = px[c] / 255.0f;
          memcpy(&rp->rgba[l][c], &v, 4);
        }
      } else {
        float data[4];
        data[0] = rq->coords[l][2];
        data[1] = rq->coords[l][3];
        data[2] = rq->lod[l];
        memcpy(&data[3], &rq->level[l], 4);
        uint8_t px[4];
        for (unsigned c = 0; c < 4; c++) {
          float v = data[c];
          if (isnan(v)) v = 0.0f;
          v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
          px[c] = (uint8_t)floorf(v * 255.0f + 0.5f);
        }
        lgpu_bus_write(LGPU_BUS_GPU, px_off, px, sizeof(px));
      }
    }
    return LGPU_TEX_OK;
  }
  const uint32_t part = rq->active;
  if (!part) return LGPU_TEX_OK;

  if (f3 == LGPU_TEX_F3_SIZE) {
    for (unsigned l = 0; l < 32; l++) {
      if (!(part & (1u << l))) continue;
      const uint64_t img_h = rq->img_handle[l];
      if (img_h % 32 != 0 || img_h + 32 > rq->img_table_bytes)
        return LGPU_TEX_FAULT;
      struct lgpu_img_desc descrec;
      lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + img_h, &descrec,
                    sizeof(descrec));
      const struct lgpu_img_desc *desc = &descrec;
      if (rq->aux == LGPU_TEX_AUX_LEVELS) {
        rp->size_result[l] = desc->levels;
      } else if (rq->aux == LGPU_TEX_AUX_SIZE) {
        const uint64_t level = rq->level[l];
        uint64_t result = 0;
        if (level < desc->levels) {
          const uint64_t off = img_h + level * 32;
          if (off + 32 > rq->img_table_bytes) return LGPU_TEX_FAULT;
          struct lgpu_img_desc erec;
          lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + off, &erec,
                        sizeof(erec));
          const struct lgpu_img_desc *e = &erec;
          result = (uint64_t)(e->width & 0xFFFF) |
                   ((uint64_t)(e->height & 0xFFFF) << 16) |
                   ((uint64_t)(e->depth & 0xFFFF) << 32) |
                   ((uint64_t)desc->levels << 48);
        }
        rp->size_result[l] = result;
      } else {
        return LGPU_TEX_FAULT;
      }
    }
    return LGPU_TEX_OK;
  }

  const int is_fetch = f3 == LGPU_TEX_F3_FETCH;
  const int has_lod = f3 == LGPU_TEX_F3_SAMPLE_LOD ||
                      f3 == LGPU_TEX_F3_SAMPLE_BIAS || is_fetch;
  unsigned sample_key;
  switch (f3) {
    case LGPU_TEX_F3_SAMPLE:
      sample_key = (LP_SAMPLER_OP_TEXTURE << LP_SAMPLER_OP_TYPE_SHIFT) |
                   (LP_SAMPLER_LOD_IMPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
                   (LP_SAMPLER_LOD_SCALAR << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    case LGPU_TEX_F3_SAMPLE_LOD:
      sample_key = (LP_SAMPLER_OP_TEXTURE << LP_SAMPLER_OP_TYPE_SHIFT) |
                   (LP_SAMPLER_LOD_EXPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
                   (LP_SAMPLER_LOD_PER_QUAD << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    case LGPU_TEX_F3_SAMPLE_BIAS:
      sample_key = (LP_SAMPLER_OP_TEXTURE << LP_SAMPLER_OP_TYPE_SHIFT) |
                   (LP_SAMPLER_LOD_BIAS << LP_SAMPLER_LOD_CONTROL_SHIFT) |
                   (LP_SAMPLER_LOD_PER_QUAD << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    case LGPU_TEX_F3_GATHER:
      sample_key = (LP_SAMPLER_OP_GATHER << LP_SAMPLER_OP_TYPE_SHIFT) |
                   (LP_SAMPLER_LOD_IMPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
                   (LP_SAMPLER_LOD_SCALAR << LP_SAMPLER_LOD_PROPERTY_SHIFT) |
                   ((rq->aux & 3) << LP_SAMPLER_GATHER_COMP_SHIFT);
      break;
    case LGPU_TEX_F3_FETCH:
      sample_key = (LP_SAMPLER_OP_FETCH << LP_SAMPLER_OP_TYPE_SHIFT) |
                   (LP_SAMPLER_LOD_EXPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
                   (LP_SAMPLER_LOD_PER_ELEMENT << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    default:
      return LGPU_TEX_FAULT;
  }
  (void)has_lod;
  if (lp_lgpu_tex_vector_length() != 8) {
    TDBG("tex: vector length %u != 8\n", lp_lgpu_tex_vector_length());
    return LGPU_TEX_FAULT;
  }

  // Group participating lanes by (image entry, sampler entry), as
  // the sim callback did: the JIT function is compiled per state
  // pair and invoked with a local resources struct for the group.
  struct {
    uint32_t img_entry, samp_entry, lanes;
    lp_lgpu_sample_fn fn;
    struct lp_jit_resources local_res;
  } groups[32];
  unsigned nr_groups = 0;
  static const struct lp_static_sampler_state zero_samp_state;
  for (unsigned l = 0; l < 32; l++) {
    if (!(part & (1u << l))) continue;
    const uint64_t img_h = rq->img_handle[l];
    if (img_h % 32 != 0 || img_h + 32 > rq->img_table_bytes)
      return LGPU_TEX_FAULT;
    const uint32_t img_entry = (uint32_t)(img_h / 32);
    uint32_t samp_entry = 0;
    uint64_t samp_h = 0;
    if (!is_fetch) {
      samp_h = rq->samp_handle[l];
      if (samp_h % 16 != 0 || samp_h + 16 > rq->samp_table_bytes)
        return LGPU_TEX_FAULT;
      samp_entry = (uint32_t)(samp_h / 16);
    }
    unsigned g;
    for (g = 0; g < nr_groups; g++)
      if (groups[g].img_entry == img_entry &&
          (is_fetch || groups[g].samp_entry == samp_entry))
        break;
    if (g == nr_groups) {
      struct tex_entry *e = tex_synthesize(rq, img_h, samp_h, is_fetch);
      if (!e) { TDBG("tex: synthesize failed\n"); return LGPU_TEX_FAULT; }
      groups[g].img_entry = img_entry;
      groups[g].samp_entry = samp_entry;
      groups[g].lanes = 0;
      groups[g].fn = lp_lgpu_tex_get_fn(
          &e->tex_state, is_fetch ? &zero_samp_state : &e->samp_state,
          sample_key, 0, 0);
      if (!groups[g].fn) {
        TDBG("tex: get_fn failed key=%x\n", sample_key);
        return LGPU_TEX_FAULT;
      }
      memset(&groups[g].local_res, 0, sizeof(groups[g].local_res));
      groups[g].local_res.textures[0] = e->jit_tex;
      if (!is_fetch) groups[g].local_res.samplers[0] = e->jit_samp;
      nr_groups++;
    }
    groups[g].lanes |= 1u << l;
  }

  // Two blocks of 8 lanes in the sim callback's packing: consecutive
  // 4 lanes are one 2x2 quad in the interpreter's lane order.
  for (unsigned block = 0; block < 4; block++) {
    for (unsigned g = 0; g < nr_groups; g++) {
      const uint32_t block_lanes = (groups[g].lanes >> (block * 8)) & 0xFF;
      if (!block_lanes) continue;
      const unsigned first = block * 8 + (unsigned)__builtin_ctz(block_lanes);
      _Alignas(32) float coords[4][8];
      _Alignas(32) float lod[8];
      _Alignas(32) float out[4][8];
      for (unsigned c = 0; c < 4; c++)
        for (unsigned i = 0; i < 8; i++)
          coords[c][i] = rq->coords[first][c];
      for (unsigned i = 0; i < 8; i++) lod[i] = rq->lod[first];
      for (unsigned i = 0; i < 8; i++) {
        if (!(block_lanes & (1u << i))) continue;
        const unsigned l = block * 8 + i;
        for (unsigned c = 0; c < 4; c++) coords[c][i] = rq->coords[l][c];
        lod[i] = rq->lod[l];
      }
      groups[g].fn(&groups[g].local_res, &coords[0][0], lod, &out[0][0]);
      for (unsigned i = 0; i < 8; i++) {
        if (!(block_lanes & (1u << i))) continue;
        const unsigned l = block * 8 + i;
        for (unsigned c = 0; c < 4; c++)
          memcpy(&rp->rgba[l][c], &out[c][i], 4);
      }
    }
  }
  return LGPU_TEX_OK;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_tex <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_TEX;
  // gallivm one-time init (the sim got this from llvmpipe's screen
  // creation): sets lp_native_vector_width, which the sampling
  // service's vector length depends on.
  lp_build_init();
  TDBG("tex: vector length %u\n", lp_lgpu_tex_vector_length());

  const uint64_t req_ring_off = LGPU_GPU_OFF_Q2_TEXREQ;
  const uint64_t req_slots_base = req_ring_off + sizeof(struct lgpu_ring_hdr);
  const uint32_t req_n = lgpu_bus_rd32(LGPU_BUS_GPU,
      req_ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
  const uint64_t resp_ring_off = LGPU_GPU_OFF_Q2_TEXRESP;
  const uint64_t resp_slots_base = resp_ring_off + sizeof(struct lgpu_ring_hdr);
  const uint32_t resp_n = lgpu_bus_rd32(LGPU_BUS_GPU,
      resp_ring_off + offsetof(struct lgpu_ring_hdr, n_entries));

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_TEX) + 4, 1);
  LGPU_LOG(TEX, "lgpu_tex: ready\n");

  // M3 async service (G7): an in-flight table between the rings.
  // Requests are ingested as table slots free; one request is
  // served per pass from a rotating cursor (newest-first at the
  // start of a burst — a burst is an ingest batch that found the
  // table empty — then round-robin, so no request starves), and
  // its response is posted as soon as the response ring has room.
  // A response that completes while an earlier-ingested request
  // is still in flight is an out-of-order completion (c[6]).
  struct tex3_ent {
    int used;
    uint64_t seq;
    struct lgpu_tex_req rq;
    struct lgpu_tex_resp rp;
  };
  static struct tex3_ent table[LGPU_TEX3_INFLIGHT];
  unsigned nr_inflight = 0;
  uint64_t next_seq = 0;
  unsigned serve_cursor = 0;
  int pending_post = -1;  // table index served, awaiting ring room

  for (;;) {
    int progress = 0;
    // Post the pending response when the ring has room (SH is the
    // only consumer and polls every scheduler pass).
    if (pending_post >= 0) {
      uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
          resp_ring_off + offsetof(struct lgpu_ring_hdr, head));
      uint32_t rtail = lgpu_bus_rd32(LGPU_BUS_GPU,
          resp_ring_off + offsetof(struct lgpu_ring_hdr, tail));
      if (head - rtail < resp_n - 1) {
        struct tex3_ent *e = &table[pending_post];
        lgpu_bus_write(LGPU_BUS_GPU,
                       resp_slots_base + (uint64_t)(head % resp_n) * sizeof(e->rp),
                       &e->rp, sizeof(e->rp));
        lgpu_bus_fence();
        lgpu_bus_wr32(LGPU_BUS_GPU,
                      resp_ring_off + offsetof(struct lgpu_ring_hdr, head),
                      head + 1);
        lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TEX), head + 1);
        stat_inc(LGPU_STAT_REQ);
        stat_inc(LGPU_STAT_ITEMS);
        stat_inc(7);
        if (e->rq.funct3 < 8) stat_inc(8 + e->rq.funct3);
        lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_TEX) + 4, (uint32_t)e->rq.request_id);
        e->used = 0;
        nr_inflight--;
        pending_post = -1;
        progress = 1;
      }
    }
    // Ingest.
    {
      const int was_empty = nr_inflight == 0;
      int last_slot = -1;
      while (nr_inflight < LGPU_TEX3_INFLIGHT) {
        uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
            req_ring_off + offsetof(struct lgpu_ring_hdr, tail));
        uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
            req_ring_off + offsetof(struct lgpu_ring_hdr, head));
        if (tail == head) break;
        int slot = -1;
        for (unsigned i = 0; i < LGPU_TEX3_INFLIGHT; i++)
          if (!table[i].used) { slot = (int)i; break; }
        if (slot < 0) break;
        lgpu_bus_read(LGPU_BUS_GPU,
                      req_slots_base + (uint64_t)(tail % req_n) * sizeof(table[slot].rq),
                      &table[slot].rq, sizeof(table[slot].rq));
        lgpu_bus_fence();
        lgpu_bus_wr32(LGPU_BUS_GPU,
                      req_ring_off + offsetof(struct lgpu_ring_hdr, tail),
                      tail + 1);
        table[slot].used = 1;
        table[slot].seq = next_seq++;
        nr_inflight++;
        if ((uint64_t)nr_inflight > stat_get(5)) stat_set(5, nr_inflight);
        last_slot = slot;
        progress = 1;
      }
      if (was_empty && last_slot >= 0) serve_cursor = (unsigned)last_slot;
    }
    // Serve one request (only with no response pending post, so
    // completions post in completion order).
    if (pending_post < 0 && nr_inflight > 0) {
      for (unsigned k = 0; k < LGPU_TEX3_INFLIGHT; k++) {
        unsigned idx = (serve_cursor + k) % LGPU_TEX3_INFLIGHT;
        if (!table[idx].used) continue;
        struct tex3_ent *e = &table[idx];
        memset(&e->rp, 0, sizeof(e->rp));
        e->rp.request_id = e->rq.request_id;
        e->rp.status = (uint32_t)tex_exec(&e->rq, &e->rp);
        if (e->rp.status != LGPU_TEX_OK) {
          LGPU_ERR("lgpu_tex: FAULT on request %llu funct3 %u\n",
                  (unsigned long long)e->rq.request_id, e->rq.funct3);
          stat_inc(LGPU_STAT_ERR);
        }
        // Out-of-order completion: an earlier-ingested request is
        // still in flight (used and not this one — every other
        // used entry is unserved, since posts are serialized).
        for (unsigned j = 0; j < LGPU_TEX3_INFLIGHT; j++)
          if (table[j].used && j != idx && table[j].seq < e->seq) {
            stat_inc(6);
            break;
          }
        serve_cursor = idx + 1;
        pending_post = (int)idx;
        progress = 1;
        break;
      }
    }
    if (!progress) usleep(50);
  }
  return 0;
}
