// lgpu_tex.c — the TEX block (texture samplers), M2 form.
//
// TEX is its own process (G7), consuming lgpu_tex_req work from
// the TEX_REQ stream tunnel and posting lgpu_tex_resp to the
// TEX_RESP tunnel (fabric stage 1). M2 form is synchronous request/response (the issuing
// warp waits); the format is final — request ids are carried so the
// M3 async discipline changes behavior, not formats.
//
// Sampling is a calculation, not a compilation (hardware cannot
// JIT): the calculating sampler in lgpu_tex_sample.c computes from
// the (texture state, sampler state) pair as data, transcribing
// the arithmetic of gallivm's lp_build_sample_soa_code for the
// covered set and faulting anything outside it. What the block
// adds is the descriptor decode the sim got from llvmpipe's live
// draw state: the pinned LGPU descriptor tables (D-ISA-13) are
// read here and handed to the sampler as plain data. Descriptor
// base_va fields are GPU-space offsets; the block reaches the
// descriptor tables and texel data through bus transactions
// only -- no window grant.
//
// Handle validation is D-ISA-13's: a handle must be entry-aligned
// and inside the table published in the request's launch state, or
// the request faults (the SH block turns a fault response into a
// warp fault).
//
// M3 form: the block serves requests ASYNCHRONOUSLY (G7). Requests
// are ingested from the tunnel into an in-flight table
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
#include "../common/lgpu_sfp.h"
#include "../sh/lgpu_enc.h"

#include "lgpu_tex_sample.h"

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

// Descriptor format codes (lgpu_m2.h): 1..12 are defined.
static int format_known(uint8_t f) { return f >= 1 && f <= 12; }
// Per-(image,sampler) decoded descriptor state, cached across
// requests (the descriptor tables are rebuilt per draw at M2's
// scale; the cache key is the full descriptor set bytes).
#define TEX_CACHE_MAX 64
struct tex_entry {
  uint8_t img0[32];        // level-0 image descriptor bytes
  uint32_t levels;
  uint64_t last_use;
  uint8_t samp[16];        // sampler descriptor bytes (zero for fetch)
  uint64_t base_off;       // GPU offset of level-0 texel data
  uint32_t mip_offsets[16];
  uint32_t row_strides[16];
  uint32_t img_strides[16];
};
static struct tex_entry tex_cache[TEX_CACHE_MAX];
static unsigned nr_tex_cache;
static uint64_t tex_tick;

// Build (or fetch) the decoded state for one image entry.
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
  if (!format_known(img0->format)) return NULL;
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
        (is_fetch || memcmp(e->samp, sd, 16) == 0)) {
      e->last_use = ++tex_tick;
      return e;
    }
  }
  /* Full table: evict the least-recently-used entry rather than
   * failing the request (mirror of the fork sampler-cache fix:
   * a long stream of distinct descriptors must not lose sampling
   * past the 64th configuration). */
  struct tex_entry *e;
  if (nr_tex_cache >= TEX_CACHE_MAX) {
    e = &tex_cache[0];
    for (unsigned i = 1; i < nr_tex_cache; i++)
      if (tex_cache[i].last_use < e->last_use) e = &tex_cache[i];
  } else {
    e = &tex_cache[nr_tex_cache++];
  }
  memset(e, 0, sizeof(*e));
  e->last_use = ++tex_tick;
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

  nr_tex_cache++;
  return e;
}

// ------------------------------------------------------------ execution
#define TDBG(...) LGPU_LOG(TEX, __VA_ARGS__)
// iatom group (pinned 2026-12-07): image atomic RMW, marshaled
// per lgpu_m3.h. The RMW itself is the bus's (lgpu_bus_atomic —
// the section 5.5 discipline: atomics live where the data is
// coherent), on the texel's first component. Coverage follows
// the block's texel-path scope: descriptor format 8 (R32_FLOAT —
// the only 32-bit scalar format the descriptor table carries)
// at RMW width 4, and — gates item 8 — formats 15/16 (R64_UINT /
// R64_SINT, the 64-bit scalar formats) at width 8, the width in
// both cases being the format's texel size from the ISA table
// (lgpu_desc_fmt_texel_bytes, lgpu_m2.h). For the 64-bit form
// the value pair rides the record's lod (low) and level (high)
// fields — the compare operand has no accepted form in block
// coverage, so the pair displaces nothing — and the old value
// returns as the pair rgba[l][0..1] (lgpu_m3.h). Target 2D,
// level 0 (the handle names the level entry). The
// integer AMO forms map onto the bus op set (isub rides ADD with
// the negated operand); the float forms, the wrap forms and
// compare-exchange have no bus primitive and fault, as do other
// formats/targets — out of coverage, like a LOAD/STORE on a
// non-format-1 image. Out-of-range lanes drop the RMW and read
// back 0; lanes dead at issue do not write.
static int tex_exec_iatom(const struct lgpu_tex_req *rq,
                          struct lgpu_tex_resp *rp) {
  int bus_op;
  int negate = 0;
  switch (rq->funct3) {
    case LGPU_IATOM_F3_ADD:
      if (rq->aux != LGPU_IATOM_AUX_ADD_IADD) return LGPU_TEX_FAULT;
      bus_op = LGPU_BUS_AMO_ADD;
      break;
    case LGPU_IATOM_F3_SUB:
      if (rq->aux != LGPU_IATOM_AUX_SUB_ISUB) return LGPU_TEX_FAULT;
      bus_op = LGPU_BUS_AMO_ADD;
      negate = 1;
      break;
    case LGPU_IATOM_F3_MIN:
      if (rq->aux == LGPU_IATOM_AUX_MIN_IMIN) bus_op = LGPU_BUS_AMO_MIN;
      else if (rq->aux == LGPU_IATOM_AUX_MIN_UMIN) bus_op = LGPU_BUS_AMO_MINU;
      else return LGPU_TEX_FAULT;
      break;
    case LGPU_IATOM_F3_MAX:
      if (rq->aux == LGPU_IATOM_AUX_MAX_IMAX) bus_op = LGPU_BUS_AMO_MAX;
      else if (rq->aux == LGPU_IATOM_AUX_MAX_UMAX) bus_op = LGPU_BUS_AMO_MAXU;
      else return LGPU_TEX_FAULT;
      break;
    case LGPU_IATOM_F3_AND:
      if (rq->aux != LGPU_IATOM_AUX_BITOP) return LGPU_TEX_FAULT;
      bus_op = LGPU_BUS_AMO_AND;
      break;
    case LGPU_IATOM_F3_OR:
      if (rq->aux != LGPU_IATOM_AUX_BITOP) return LGPU_TEX_FAULT;
      bus_op = LGPU_BUS_AMO_OR;
      break;
    case LGPU_IATOM_F3_XOR:
      if (rq->aux != LGPU_IATOM_AUX_BITOP) return LGPU_TEX_FAULT;
      bus_op = LGPU_BUS_AMO_XOR;
      break;
    case LGPU_IATOM_F3_XCHG:
      if (rq->aux != LGPU_IATOM_AUX_XCHG_XCHG) return LGPU_TEX_FAULT;
      bus_op = LGPU_BUS_AMO_SWAP;
      break;
    default:
      return LGPU_TEX_FAULT;
  }
  const uint32_t lanes = rq->active & ~rq->dead;
  for (unsigned l = 0; l < 32; l++) {
    if (!(lanes & (1u << l))) continue;
    const uint64_t img_h = rq->img_handle[l];
    if (img_h % 32 != 0 || img_h + 32 > rq->img_table_bytes)
      return LGPU_TEX_FAULT;
    struct lgpu_img_desc drec;
    lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + img_h, &drec,
                  sizeof(drec));
    const struct lgpu_img_desc *d = &drec;
    if (!((d->format == 8 || d->format == 15 || d->format == 16) &&
          d->target == 2 && d->tiling == 0))
      return LGPU_TEX_FAULT;
    const unsigned tw = lgpu_desc_fmt_texel_bytes(d->format);
    int32_t x, y;
    memcpy(&x, &rq->coords[l][0], 4);
    memcpy(&y, &rq->coords[l][1], 4);
    if (x < 0 || y < 0 || (uint32_t)x >= d->width ||
        (uint32_t)y >= d->height)
      continue;  // out of range: RMW dropped, old value reads 0
    const uint64_t px_off = d->base_va + (uint64_t)y * d->row_stride +
                            (uint64_t)x * tw;
    uint64_t operand = 0;
    memcpy(&operand, &rq->lod[l], 4);
    if (tw == 8) {
      uint32_t hi;
      memcpy(&hi, &rq->level[l], 4);
      operand |= (uint64_t)hi << 32;
    }
    if (negate) operand = 0 - operand;
    const uint64_t old = lgpu_bus_atomic(LGPU_BUS_GPU, px_off,
                                         bus_op, tw, operand);
    rp->rgba[l][0] = (uint32_t)old;
    if (tw == 8) rp->rgba[l][1] = (uint32_t)(old >> 32);
  }
  return LGPU_TEX_OK;
}

static int tex_exec(const struct lgpu_tex_req *rq,
                    struct lgpu_tex_resp *rp) {
  if (rq->group == LGPU_IATOM_FUNCT5) return tex_exec_iatom(rq, rp);
  const unsigned f3 = rq->funct3;
  if (f3 == LGPU_TEX_F3_LOAD || f3 == LGPU_TEX_F3_STORE) {
    // M3 direct texel path (lgpu_m3.h): storage-image load/store
    // against the level-0 descriptor, 2D linear. Format 1
    // (R8G8B8A8_UNORM) converts per channel, as before; gates
    // item 8 adds the raw-move formats 9/13/14/15/16 (R32G32
    // FLOAT/UINT/SINT, R64 UINT/SINT), for which the sim's pack/
    // unpack is a verbatim word move, so the texel's words move
    // raw: load returns them at rgba[l][0..1] with rgba[l][2..3]
    // zero, store takes them from data words 0/1. The texel size
    // comes from the ISA table (lgpu_desc_fmt_texel_bytes) for
    // every accepted format. The R16G16B16A16 family (7, 17-20)
    // is in DESC_FMT but NOT accepted here: the sim's semantics
    // for it is per-channel conversion, not a texel move, so it
    // faults like any other unaccepted format. Coords are
    // integer bit patterns in coords[0..1];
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
      const int raw = d->format == 9 || d->format == 13 ||
                      d->format == 14 || d->format == 15 ||
                      d->format == 16;
      if (!((d->format == 1 || raw) && d->target == 2 &&
            d->tiling == 0))
        return LGPU_TEX_FAULT;
      const unsigned tw = lgpu_desc_fmt_texel_bytes(d->format);
      int32_t x, y;
      memcpy(&x, &rq->coords[l][0], 4);
      memcpy(&y, &rq->coords[l][1], 4);
      if (x < 0 || y < 0 || (uint32_t)x >= d->width ||
          (uint32_t)y >= d->height)
        continue;
      const uint64_t px_off = d->base_va + (uint64_t)y * d->row_stride +
                              (uint64_t)x * tw;
      if (f3 == LGPU_TEX_F3_LOAD) {
        if (raw) {
          uint8_t px[8];
          lgpu_bus_read(LGPU_BUS_GPU, px_off, px, tw);
          memcpy(&rp->rgba[l][0], px, 4);
          memcpy(&rp->rgba[l][1], px + 4, 4);
          rp->rgba[l][2] = 0;
          rp->rgba[l][3] = 0;
          continue;
        }
        uint8_t px[4];
        lgpu_bus_read(LGPU_BUS_GPU, px_off, px, sizeof(px));
        for (unsigned c = 0; c < 4; c++) {
          /* unorm8 -> float is a true division by 255.0f (not a
           * reciprocal multiply); soft-FP via lgpu_sfp.h. */
          const uint32_t vb = lgpu_sf_div(lgpu_sf_from_ui32(px[c]),
                                          LGPU_SF_255);
          memcpy(&rp->rgba[l][c], &vb, 4);
        }
      } else {
        if (raw) {
          uint8_t px[8];
          memcpy(px, &rq->coords[l][2], 4);
          memcpy(px + 4, &rq->coords[l][3], 4);
          lgpu_bus_write(LGPU_BUS_GPU, px_off, px, tw);
          continue;
        }
        float data[4];
        data[0] = rq->coords[l][2];
        data[1] = rq->coords[l][3];
        data[2] = rq->lod[l];
        memcpy(&data[3], &rq->level[l], 4);
        uint8_t px[4];
        for (unsigned c = 0; c < 4; c++) {
          uint32_t vb = lgpu_sfp_bits(data[c]);
          if (lgpu_sf_isnan(vb)) vb = LGPU_SF_0;
          if (lgpu_sf_lt(vb, LGPU_SF_0)) vb = LGPU_SF_0;
          else if (lgpu_sf_lt(LGPU_SF_1, vb)) vb = LGPU_SF_1;
          px[c] = (uint8_t)lgpu_sf_cvt_i32(lgpu_sf_floor(lgpu_sf_add(
              lgpu_sf_mul(vb, LGPU_SF_255), LGPU_SF_HALF)));
        }
        lgpu_bus_write(LGPU_BUS_GPU, px_off, px, sizeof(px));
      }
    }
    return LGPU_TEX_OK;
  }
  const uint32_t part = rq->active;
  if (!part) return LGPU_TEX_OK;

  const int is_lodq = rq->group == LGPU_DQUERY_FUNCT5 &&
                      f3 == LGPU_DQUERY_F3_LODQ;
  if (rq->group == LGPU_DQUERY_FUNCT5 && !is_lodq) {
    // Descriptor query (Landing 2): the query that left the tex
    // group under ruling 7(c); funct3 selects size / levels /
    // samples / size32 (entrants L3: aux selects one dimension,
    // returned at full 32-bit width; the packed size fields
    // truncate past 65535). The sample count rides the per-entry
    // samples side
    // table (gates item 7; position convention in lgpu_m2.h), so
    // all three forms execute here. lodq (B-LODQ) rides the
    // sample-class grouping below.
    for (unsigned l = 0; l < 32; l++) {
      if (!(part & (1u << l))) continue;
      const uint64_t img_h = rq->img_handle[l];
      if (img_h % 32 != 0 || img_h + 32 > rq->img_table_bytes)
        return LGPU_TEX_FAULT;
      struct lgpu_img_desc descrec;
      lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + img_h, &descrec,
                    sizeof(descrec));
      const struct lgpu_img_desc *desc = &descrec;
      if (f3 == LGPU_DQUERY_F3_LEVELS) {
        rp->size_result[l] = desc->levels;
      } else if (f3 == LGPU_DQUERY_F3_SAMPLES) {
        const uint64_t n_entries = rq->img_table_bytes / 32;
        uint32_t samples = 0;
        lgpu_bus_read(LGPU_BUS_GPU,
                      rq->img_table_off + rq->img_table_bytes +
                          n_entries * 4 +
                          n_entries * sizeof(struct lgpu_sparse_side) +
                          (img_h / 32) * 4,
                      &samples, sizeof(samples));
        rp->size_result[l] = samples;
      } else if (f3 == LGPU_DQUERY_F3_SIZE ||
                 f3 == LGPU_DQUERY_F3_SIZE32) {
        const uint64_t level = rq->level[l];
        uint64_t result = 0;
        if (level < desc->levels) {
          const uint64_t off = img_h + level * 32;
          if (off + 32 > rq->img_table_bytes) return LGPU_TEX_FAULT;
          struct lgpu_img_desc erec;
          lgpu_bus_read(LGPU_BUS_GPU, rq->img_table_off + off, &erec,
                        sizeof(erec));
          const struct lgpu_img_desc *e = &erec;
          if (f3 == LGPU_DQUERY_F3_SIZE32)
            result = rq->aux == 0 ? e->width
                     : rq->aux == 1 ? e->height
                     : rq->aux == 2 ? e->depth
                                    : desc->levels;
          else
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

  const int is_fetch = !is_lodq && f3 == LGPU_TEX_F3_FETCH;
  if (!is_lodq && f3 != LGPU_TEX_F3_SAMPLE &&
      f3 != LGPU_TEX_F3_SAMPLE_LOD &&
      f3 != LGPU_TEX_F3_SAMPLE_BIAS && !is_fetch &&
      f3 != LGPU_TEX_F3_GATHER)
    return LGPU_TEX_FAULT;

  // Group participating lanes by (image entry, sampler entry), as
  // the sim callback did: the calculating sampler is invoked per
  // state pair with the group's decoded descriptor data.
  struct {
    uint32_t img_entry, samp_entry, lanes;
    struct tex_entry *e;
    struct lgpu_tex_image img;
  } groups[32];
  unsigned nr_groups = 0;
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
      const struct lgpu_img_desc *img0 =
          (const struct lgpu_img_desc *)e->img0;
      groups[g].img_entry = img_entry;
      groups[g].samp_entry = samp_entry;
      groups[g].lanes = 0;
      groups[g].e = e;
      memset(&groups[g].img, 0, sizeof(groups[g].img));
      groups[g].img.format = img0->format;
      groups[g].img.target = img0->target;
      groups[g].img.tiling = img0->tiling;
      groups[g].img.width = img0->width;
      groups[g].img.height = img0->height;
      groups[g].img.depth = img0->depth;
      groups[g].img.levels = e->levels;
      for (uint32_t lv = 0; lv < e->levels; lv++) {
        groups[g].img.level[lv].base_off =
            e->base_off + e->mip_offsets[lv];
        groups[g].img.level[lv].row_stride = e->row_strides[lv];
        groups[g].img.level[lv].img_stride = e->img_strides[lv];
      }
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
      if (is_lodq) {
        if (lgpu_tex_lodq(&groups[g].img,
                          (const struct lgpu_samp_desc *)
                              groups[g].e->samp,
                          &coords[0][0], &out[0][0]) != 0) {
          TDBG("tex: lodq out of coverage\n");
          return LGPU_TEX_FAULT;
        }
      } else if (lgpu_tex_sample(&groups[g].img,
                          is_fetch ? NULL
                                   : (const struct lgpu_samp_desc *)
                                         groups[g].e->samp,
                          f3, rq->aux, &coords[0][0], lod,
                          &out[0][0]) != 0) {
        TDBG("tex: sample out of coverage funct3 %u\n", f3);
        return LGPU_TEX_FAULT;
      }
      for (unsigned i = 0; i < 8; i++) {
        if (!(block_lanes & (1u << i))) continue;
        const unsigned l = block * 8 + i;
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
  return LGPU_TEX_OK;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_tex <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_sfp_init();
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_TEX;

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_TEX) + 4, 1);
  LGPU_LOG(TEX, "lgpu_tex: ready\n");

  // M3 async service (G7): an in-flight table between the
  // tunnels. Requests are ingested as table slots free; one
  // request is served per pass from a rotating cursor
  // (newest-first at the start of a burst — a burst is an ingest
  // batch that found the table empty — then round-robin, so no
  // request starves), and its response is posted as soon as the
  // response tunnel has room.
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
  int pending_post = -1;  // table index served, awaiting tunnel room
  uint32_t resp_posts = 0;  // responses posted (the doorbell value
                            // is this count + 1, as the ring's
                            // head + 1 was before the tunnels)

  for (;;) {
    int progress = 0;
    // Post the pending response when the tunnel has room (SH is
    // the only consumer and polls every scheduler pass).
    if (pending_post >= 0) {
      struct tex3_ent *e = &table[pending_post];
      if (lgpu_bus_stream_try_push(LGPU_TUN_TEX_RESP, &e->rp)) {
        lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TEX),
                        ++resp_posts);
        stat_inc(LGPU_STAT_REQ);
        stat_inc(LGPU_STAT_ITEMS);
        stat_inc(7);
        if (e->rq.group != LGPU_IATOM_FUNCT5 && e->rq.funct3 < 8)
          stat_inc(8 + e->rq.funct3);  // per-funct3 counts are tex-space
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
        int slot = -1;
        for (unsigned i = 0; i < LGPU_TEX3_INFLIGHT; i++)
          if (!table[i].used) { slot = (int)i; break; }
        if (slot < 0) break;
        if (!lgpu_bus_stream_try_pop(LGPU_TUN_TEX_REQ,
                                     &table[slot].rq))
          break;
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
