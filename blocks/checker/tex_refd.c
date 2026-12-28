// tex_refd.c — M2 checker reference driver.
//
// Executes lgpu_tex_req records (read from a cases file) with the
// sim phase's sampling service invoked in-process — the same code
// the TEX block wraps (lp_lgpu_tex.c, gallivm lp_build_sample_soa_
// code) — and writes lgpu_tex_resp records. The descriptor ->
// gallivm state translation here is an INDEPENDENT re-derivation
// from the pinned descriptor formats (written from the D-ISA-13
// spec, not shared with blocks/tex/lgpu_tex.c), so the checker
// verifies the block's synthesis, marshaling, grouping and ring
// protocol bit-exactly against the proven service.
//
// The S3 Python oracle (tex_oracle.py) is NOT the reference here:
// it encodes the S3 extlib's float semantics (byte/255 division,
// float fma lerp), while gallivm's sampler is a fixed-point s8
// design (s8.8 coordinates, byte-domain lerp, reciprocal unorm
// conversion) — see docs/records/Block_M2_report.md, finding F-TEX.
// The float-oracle agreement count is reported by the checker
// separately; the block-vs-service comparison is the gate.
//
// Usage: tex_refd <gpu_space> <cases.bin> <out.bin>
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
#define GPU(off) (gpu_sp + (off))

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

static enum pipe_format pipe_fmt(uint8_t f) {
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

// Gates item 7: the per-entry samples side table published
// beside the descriptor table (position convention in
// lgpu_m2.h). The checker's expectations for anything
// sample-count-shaped come from the same published values the
// block reads, never a hardcoded count.
static uint32_t entry_samples(const struct lgpu_tex_req *rq,
                              uint64_t entry) {
  const uint64_t n_entries = rq->img_table_bytes / 32;
  const uint32_t *tab =
      (const uint32_t *)(GPU(rq->img_table_off + rq->img_table_bytes +
                             n_entries * 4 +
                             n_entries *
                                 sizeof(struct lgpu_sparse_side)));
  return tab[entry];
}

static int exec_req(const struct lgpu_tex_req *rq,
                    struct lgpu_tex_resp *rp) {
  const unsigned f3 = rq->funct3;
  if (f3 == LGPU_TEX_F3_LOAD || f3 == LGPU_TEX_F3_STORE)
    return LGPU_TEX_FAULT;
  const uint32_t part = rq->active;
  if (!part) return LGPU_TEX_OK;

  const int is_lodq = rq->group == LGPU_DQUERY_FUNCT5 &&
                      f3 == LGPU_DQUERY_F3_LODQ;
  if (rq->group == LGPU_DQUERY_FUNCT5 && !is_lodq) {
    // Descriptor query (Landing 2): funct3 selects size /
    // levels / samples, mirroring blocks/tex/lgpu_tex.c; the
    // samples form reads the per-entry side table (gates
    // item 7). lodq (B-LODQ) rides the gallivm path below
    // with the OP_LODQ key.
    for (unsigned l = 0; l < 32; l++) {
      if (!(part & (1u << l))) continue;
      const uint64_t h = rq->img_handle[l];
      if (h % 32 || h + 32 > rq->img_table_bytes) return LGPU_TEX_FAULT;
      const struct lgpu_img_desc *d0 =
          (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + h);
      if (f3 == LGPU_DQUERY_F3_LEVELS) {
        rp->size_result[l] = d0->levels;
      } else if (f3 == LGPU_DQUERY_F3_SAMPLES) {
        rp->size_result[l] = entry_samples(rq, h / 32);
      } else if (f3 == LGPU_DQUERY_F3_SIZE ||
                 f3 == LGPU_DQUERY_F3_SIZE32) {
        uint64_t r = 0;
        if (rq->level[l] < d0->levels) {
          if (h + (uint64_t)rq->level[l] * 32 + 32 > rq->img_table_bytes)
            return LGPU_TEX_FAULT;
          const struct lgpu_img_desc *e =
              (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + h +
                                             rq->level[l] * 32);
          if (f3 == LGPU_DQUERY_F3_SIZE32)
            r = rq->aux == 0 ? e->width
                : rq->aux == 1 ? e->height
                : rq->aux == 2 ? e->depth
                               : d0->levels;
          else
            r = (uint64_t)(e->width & 0xFFFF) |
                ((uint64_t)(e->height & 0xFFFF) << 16) |
                ((uint64_t)(e->depth & 0xFFFF) << 32) |
                ((uint64_t)d0->levels << 48);
        }
        rp->size_result[l] = r;
      } else return LGPU_TEX_FAULT;
    }
    return LGPU_TEX_OK;
  }

  const int is_fetch = !is_lodq && f3 == LGPU_TEX_F3_FETCH;
  unsigned key;
  if (is_lodq) {
    key = (LP_SAMPLER_OP_LODQ << LP_SAMPLER_OP_TYPE_SHIFT) |
          (LP_SAMPLER_LOD_IMPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
          (LP_SAMPLER_LOD_SCALAR << LP_SAMPLER_LOD_PROPERTY_SHIFT);
  } else switch (f3) {
    case LGPU_TEX_F3_SAMPLE:
      key = (LP_SAMPLER_OP_TEXTURE << LP_SAMPLER_OP_TYPE_SHIFT) |
            (LP_SAMPLER_LOD_IMPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
            (LP_SAMPLER_LOD_SCALAR << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    case LGPU_TEX_F3_SAMPLE_LOD:
      key = (LP_SAMPLER_OP_TEXTURE << LP_SAMPLER_OP_TYPE_SHIFT) |
            (LP_SAMPLER_LOD_EXPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
            (LP_SAMPLER_LOD_PER_QUAD << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    case LGPU_TEX_F3_SAMPLE_BIAS:
      key = (LP_SAMPLER_OP_TEXTURE << LP_SAMPLER_OP_TYPE_SHIFT) |
            (LP_SAMPLER_LOD_BIAS << LP_SAMPLER_LOD_CONTROL_SHIFT) |
            (LP_SAMPLER_LOD_PER_QUAD << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    case LGPU_TEX_F3_GATHER:
      key = (LP_SAMPLER_OP_GATHER << LP_SAMPLER_OP_TYPE_SHIFT) |
            (LP_SAMPLER_LOD_IMPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
            (LP_SAMPLER_LOD_SCALAR << LP_SAMPLER_LOD_PROPERTY_SHIFT) |
            ((rq->aux & 3) << LP_SAMPLER_GATHER_COMP_SHIFT);
      break;
    case LGPU_TEX_F3_FETCH:
      key = (LP_SAMPLER_OP_FETCH << LP_SAMPLER_OP_TYPE_SHIFT) |
            (LP_SAMPLER_LOD_EXPLICIT << LP_SAMPLER_LOD_CONTROL_SHIFT) |
            (LP_SAMPLER_LOD_PER_ELEMENT << LP_SAMPLER_LOD_PROPERTY_SHIFT);
      break;
    default:
      return LGPU_TEX_FAULT;
  }

  // Per-group execution, as the interpreter callback did it: lanes
  // grouped by (image entry, sampler entry); one resources struct
  // per group; 8-lane blocks.
  struct grp { uint32_t img, samp, lanes; lp_lgpu_sample_fn fn;
               void *ref; struct lp_jit_resources res; };
  static struct grp groups[32];
  unsigned ng = 0;
  for (unsigned l = 0; l < 32; l++) {
    if (!(part & (1u << l))) continue;
    const uint64_t ih = rq->img_handle[l];
    if (ih % 32 || ih + 32 > rq->img_table_bytes) goto fault;
    uint64_t sh = 0;
    if (!is_fetch) {
      sh = rq->samp_handle[l];
      if (sh % 16 || sh + 16 > rq->samp_table_bytes) goto fault;
    }
    unsigned g;
    for (g = 0; g < ng; g++)
      if (groups[g].img == ih / 32 && (is_fetch || groups[g].samp == sh / 16))
        break;
    if (g == ng) {
      const struct lgpu_img_desc *d0 =
          (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + ih);
      if (!d0->levels || d0->levels > 16) goto fault;
      if (ih + (uint64_t)d0->levels * 32 > rq->img_table_bytes)
        goto fault;
      const enum pipe_format pf = pipe_fmt(d0->format);
      if (pf == PIPE_FORMAT_NONE) goto fault;
      struct pipe_resource res;
      memset(&res, 0, sizeof(res));
      res.target = (enum pipe_texture_target)d0->target;
      res.format = pf;
      res.width0 = d0->width; res.height0 = d0->height;
      res.depth0 = d0->depth; res.array_size = 1;
      res.last_level = d0->levels - 1;
      res.nr_samples = entry_samples(rq, ih / 32);
      struct pipe_sampler_view view;
      memset(&view, 0, sizeof(view));
      view.format = pf;
      view.target = (enum pipe_texture_target)d0->target;
      view.texture = &res;
      view.swizzle_r = PIPE_SWIZZLE_X; view.swizzle_g = PIPE_SWIZZLE_Y;
      view.swizzle_b = PIPE_SWIZZLE_Z; view.swizzle_a = PIPE_SWIZZLE_W;
      view.u.tex.first_level = 0;
      view.u.tex.last_level = d0->levels - 1;
      struct lp_static_texture_state ts;
      lp_sampler_static_texture_state(&ts, &view);
      struct lp_jit_texture jt;
      memset(&jt, 0, sizeof(jt));
      jt.base = GPU(d0->base_va);
      jt.width = d0->width; jt.height = (uint16_t)d0->height;
      jt.depth = (uint16_t)d0->depth;
      jt.first_level = 0; jt.last_level = (uint8_t)(d0->levels - 1);
      for (uint32_t lv = 0; lv < d0->levels; lv++) {
        const struct lgpu_img_desc *e =
            (const struct lgpu_img_desc *)(GPU(rq->img_table_off) + ih +
                                           lv * 32);
        jt.row_stride[lv] = e->row_stride;
        jt.img_stride[lv] = e->img_stride;
        jt.mip_offsets[lv] = (uint32_t)(e->base_va - d0->base_va);
      }
      struct lp_static_sampler_state ss;
      struct lp_jit_sampler js;
      memset(&ss, 0, sizeof(ss));
      memset(&js, 0, sizeof(js));
      if (!is_fetch) {
        const struct lgpu_samp_desc *sd =
            (const struct lgpu_samp_desc *)(GPU(rq->samp_table_off) + sh);
        struct pipe_sampler_state ps;
        memset(&ps, 0, sizeof(ps));
        ps.wrap_s = sd->wrap_s; ps.wrap_t = sd->wrap_t;
        ps.wrap_r = sd->wrap_r;
        ps.min_img_filter = sd->min_filter;
        ps.mag_img_filter = sd->mag_filter;
        ps.min_mip_filter = sd->mip_filter;
        ps.compare_mode = sd->compare_func
            ? PIPE_TEX_COMPARE_R_TO_TEXTURE : PIPE_TEX_COMPARE_NONE;
        ps.compare_func = sd->compare_func ? sd->compare_func - 1 : 0;
        ps.max_anisotropy = sd->max_aniso;
        ps.lod_bias = sd->lod_bias;
        ps.min_lod = sd->min_lod_x16 / 16.0f;
        ps.max_lod = sd->max_lod_x16 / 16.0f;
        static const float bc[6][4] = {{0,0,0,0},{0,0,0,0},{0,0,0,1},
                                       {0,0,0,1},{1,1,1,1},{1,1,1,1}};
        memcpy(ps.border_color.f,
               bc[sd->border_color_idx < 6 ? sd->border_color_idx : 0],
               16);
        lp_sampler_static_sampler_state(&ss, &ps);
        lp_jit_sampler_from_pipe(&js, &ps);
      }
      groups[g].img = (uint32_t)(ih / 32);
      groups[g].samp = (uint32_t)(sh / 16);
      groups[g].lanes = 0;
      /* Refcounted fn cache (mesa RFI cut): hold the reference
       * until the group has executed, then put it below. */
      groups[g].fn = lp_lgpu_tex_get_fn_ref(&ts, &ss, key, 0, 0,
                                            &groups[g].ref);
      if (!groups[g].fn) goto fault;
      memset(&groups[g].res, 0, sizeof(groups[g].res));
      groups[g].res.textures[0] = jt;
      groups[g].res.samplers[0] = js;
      ng++;
    }
    groups[g].lanes |= 1u << l;
  }
  for (unsigned blk = 0; blk < 4; blk++) {
    for (unsigned g = 0; g < ng; g++) {
      const uint32_t bl = (groups[g].lanes >> (blk * 8)) & 0xFF;
      if (!bl) continue;
      const unsigned first = blk * 8 + (unsigned)__builtin_ctz(bl);
      _Alignas(32) float coords[4][8];
      _Alignas(32) float lod[8];
      _Alignas(32) float out[4][8];
      for (unsigned c = 0; c < 4; c++)
        for (unsigned i = 0; i < 8; i++) coords[c][i] = rq->coords[first][c];
      for (unsigned i = 0; i < 8; i++) lod[i] = rq->lod[first];
      for (unsigned i = 0; i < 8; i++) {
        if (!(bl & (1u << i))) continue;
        const unsigned l = blk * 8 + i;
        for (unsigned c = 0; c < 4; c++) coords[c][i] = rq->coords[l][c];
        lod[i] = rq->lod[l];
      }
      /* lp_lgpu_sample_fn takes offsets/ms_index since the fork's
       * tex_offset unit (successor gates 1) and min_lod since the
       * min-lod gate landing; all three are read only under their
       * sample keys, which this daemon never sets. */
      groups[g].fn(&groups[g].res, &coords[0][0], lod, NULL, NULL,
                   NULL, &out[0][0]);
      for (unsigned i = 0; i < 8; i++) {
        if (!(bl & (1u << i))) continue;
        const unsigned l = blk * 8 + i;
        if (is_lodq) {
          uint32_t lo, hi;
          memcpy(&lo, &out[0][i], 4);
          memcpy(&hi, &out[1][i], 4);
          rp->size_result[l] = (uint64_t)lo | ((uint64_t)hi << 32);
          continue;
        }
        for (unsigned c = 0; c < 4; c++)
          memcpy(&rp->rgba[l][c], &out[c][i], 4);
      }
    }
  }
  for (unsigned g = 0; g < ng; g++)
    lp_lgpu_tex_put_fn_ref(groups[g].ref);
  return LGPU_TEX_OK;
fault:
  for (unsigned g = 0; g < ng; g++)
    lp_lgpu_tex_put_fn_ref(groups[g].ref);
  return LGPU_TEX_FAULT;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: tex_refd <gpu_space> <cases.bin> <out.bin>\n");
    return 2;
  }
  gpu_sp = map_file(argv[1], LGPU_GPU_SPACE_SIZE);
  lp_build_init();
  FILE *cf = fopen(argv[2], "rb");
  FILE *of = fopen(argv[3], "wb");
  if (!cf || !of) { perror("cases/out"); return 1; }
  struct lgpu_tex_req rq;
  unsigned n = 0;
  while (fread(&rq, sizeof(rq), 1, cf) == 1) {
    struct lgpu_tex_resp rp;
    memset(&rp, 0, sizeof(rp));
    rp.request_id = rq.request_id;
    rp.status = (uint32_t)exec_req(&rq, &rp);
    fwrite(&rp, sizeof(rp), 1, of);
    n++;
  }
  fclose(cf); fclose(of);
  printf("tex_refd: %u cases\n", n);
  return 0;
}
