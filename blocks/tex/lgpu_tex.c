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
// fields are GPU-space offsets; this block translates them to its
// own mapping of GPU space.
//
// Handle validation is D-ISA-13's: a handle must be entry-aligned
// and inside the table published in the request's launch state, or
// the request faults (the SH block turns a fault response into a
// warp fault). tex.load / tex.store are not implemented (the
// translator declines them; a request for one faults).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"
#include "../sh/lgpu_enc.h"

#include "pipe/p_state.h"
#include "pipe/p_defines.h"
#include "gallivm/lp_bld_sample.h"
#include "gallivm/lp_bld_jit_types.h"
#include "gallivm/lp_bld_init.h"
#include "lp_jit.h"
#include "lp_lgpu_tex.h"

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
#define DBST(b) (regs[(LGPU_REG_BLOCK_DB + 8 * (b) + 4) / 4])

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
  const struct lgpu_img_desc *img0 =
      (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + img_handle);
  if (img0->levels == 0 || img0->levels > 16) return NULL;
  const enum pipe_format pfmt = desc_format_pipe(img0->format);
  if (pfmt == PIPE_FORMAT_NONE) return NULL;
  // The handle names the level-0 entry; entries for the other
  // levels follow consecutively (the table construction contract).
  if (img_handle + (uint64_t)img0->levels * 32 > rq->img_table_bytes)
    return NULL;
  const struct lgpu_samp_desc *sd = is_fetch
      ? NULL
      : (const struct lgpu_samp_desc *)(GPU(rq->samp_table_off) +
                                        samp_handle);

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
    const struct lgpu_img_desc *d =
        (const struct lgpu_img_desc *)(GPU(rq->img_table_off) +
                                       img_handle + l * 32);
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
  e->jit_tex.base = GPU(img0->base_va);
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
static int tex_dbg_on;
#define TDBG(...) do { if (tex_dbg_on) fprintf(stderr, __VA_ARGS__); } while (0)
static int tex_exec(const struct lgpu_tex_req *rq,
                    struct lgpu_tex_resp *rp) {
  const unsigned f3 = rq->funct3;
  if (f3 == LGPU_TEX_F3_LOAD || f3 == LGPU_TEX_F3_STORE)
    return LGPU_TEX_FAULT;  // pinned but not lowered (sim parity)
  const uint32_t part = rq->active;
  if (!part) return LGPU_TEX_OK;

  if (f3 == LGPU_TEX_F3_SIZE) {
    for (unsigned l = 0; l < 32; l++) {
      if (!(part & (1u << l))) continue;
      const uint64_t img_h = rq->img_handle[l];
      if (img_h % 32 != 0 || img_h + 32 > rq->img_table_bytes)
        return LGPU_TEX_FAULT;
      const struct lgpu_img_desc *desc =
          (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + img_h);
      if (rq->aux == LGPU_TEX_AUX_LEVELS) {
        rp->size_result[l] = desc->levels;
      } else if (rq->aux == LGPU_TEX_AUX_SIZE) {
        const uint64_t level = rq->level[l];
        uint64_t result = 0;
        if (level < desc->levels) {
          const uint64_t off = img_h + level * 32;
          if (off + 32 > rq->img_table_bytes) return LGPU_TEX_FAULT;
          const struct lgpu_img_desc *e =
              (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + off);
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
    fprintf(stderr, "usage: lgpu_tex <gpu_space> <regfile>\n");
    return 2;
  }
  gpu_sp = map_file(argv[1], LGPU_GPU_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  stats = (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS +
                                   128 * LGPU_BLK_TEX);
  // gallivm one-time init (the sim got this from llvmpipe's screen
  // creation): sets lp_native_vector_width, which the sampling
  // service's vector length depends on.
  lp_build_init();
  tex_dbg_on = getenv("LGPU_TEX_DEBUG") != NULL;
  TDBG("tex: vector length %u\n", lp_lgpu_tex_vector_length());

  struct lgpu_ring_hdr *req_ring =
      (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_Q2_TEXREQ);
  struct lgpu_tex_req *req_slots =
      (struct lgpu_tex_req *)(GPU(LGPU_GPU_OFF_Q2_TEXREQ) + sizeof(*req_ring));
  struct lgpu_ring_hdr *resp_ring =
      (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_Q2_TEXRESP);
  struct lgpu_tex_resp *resp_slots =
      (struct lgpu_tex_resp *)(GPU(LGPU_GPU_OFF_Q2_TEXRESP) +
                               sizeof(*resp_ring));

  DBST(LGPU_BLK_TEX) = 1;
  fprintf(stderr, "lgpu_tex: ready\n");
  for (;;) {
    uint32_t tail = req_ring->tail;
    if (tail == req_ring->head) { usleep(100); continue; }
    struct lgpu_tex_req rq = req_slots[tail % req_ring->n_entries];
    __sync_synchronize();
    req_ring->tail = tail + 1;
    struct lgpu_tex_resp rp;
    memset(&rp, 0, sizeof(rp));
    rp.request_id = rq.request_id;
    rp.status = (uint32_t)tex_exec(&rq, &rp);
    if (rp.status != LGPU_TEX_OK) {
      fprintf(stderr, "lgpu_tex: FAULT on request %llu funct3 %u\n",
              (unsigned long long)rq.request_id, rq.funct3);
      STAT(LGPU_STAT_ERR)++;
    }
    uint32_t head = resp_ring->head;
    resp_slots[head % resp_ring->n_entries] = rp;
    __sync_synchronize();
    resp_ring->head = head + 1;
    regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TEX) / 4] = head + 1;
    STAT(LGPU_STAT_REQ)++;
    STAT(LGPU_STAT_ITEMS)++;
    if (rq.funct3 < 8) STAT(8 + rq.funct3)++;
    DBST(LGPU_BLK_TEX) = (uint32_t)rq.request_id;
  }
  return 0;
}
