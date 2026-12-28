// lgpu_sh.c — the SH block (Xe Vector Engines), M1 form, with the
// M3 warp scheduler for the v2 path.
//
// The execution engine is the sim phase's C warp interpreter,
// extracted VERBATIM from the Mesa fork (lp_lgpu_interp.c/.h, fork
// lgpu-sim tip bea0d31) — see the extraction inventory in the M1
// report; at M3 the block copy of the interpreter gains the tex
// scoreboard (see lp_lgpu_interp.c). This file is the block shell
// around it: it consumes lgpu_sh_req work from the VS_DISPATCH1
// / FS_STAMP1 stream tunnels (fabric stage 1) and re-homes every
// llvmpipe coupling the sim shims provided:
//
//   seam (sim form)                -> M1 block form
//   param block from lp_jit structs -> built here from the bundle +
//                                      the fragment record (S9 layout,
//                                      pos coefficients at qword 68)
//   tex via in-process callback     -> NO callback installed on the
//                                      v1 path: a tex send faults the
//                                      warp and the block raises a
//                                      HARD ERROR (TEX does not
//                                      exist at M1); the v2 path's
//                                      async TEX client is below
//   SLM = thread_data->shared       -> slmsize = 0, no SLM at M1
//   interp coefficients from the    -> carried in the fragment record
//     rasterizer's JIT arrays          (RAST/INTERP output, plan S5)
//   memory = identity host pointers -> bus transactions: guest
//                                      addresses are GPU-space
//                                      offsets and move through
//                                      lgpu_bus_read/write (the
//                                      seam below); the only
//                                      pointer is the interpreter's
//                                      fetch program pointer, a bus
//                                      window grant (exception (ii))
//   CSR file from shim structs      -> block-local provider below
//
// Outputs leave only as pinned formats: VS writes the S9 output-slot
// array in GPU space; FS results become lgpu_be_req FRAG records on
// the FRAG1 tunnel.
//
// M4 (CS path): a third service, sh4_service, consumes Q4_SH
// workgroup requests (firmware -> SH dispatch tokens, lgpu_m4.h).
// One request is one workgroup: SH builds the S9 CS param block
// (SSBO bases at qwords [0,32), const bases at [32,48), and the
// handle area appended by the 2026-12-07 section 9 amendment at
// [48,84) -- descriptor tables [48,52), handles [52,84) -- which
// SH leaves zeroed: the block CS kernels issue no tex; qword 32
// points at the desc record's push bytes in place, qword 33 at
// the descriptor heap SH builds in GPU space from the desc's
// bindings), wires the workgroup's SLM region (GPU space,
// LGPU_GPU_OFF_CS_SLM) into the interpreter's aperture, and runs
// the workgroup's warps under the cooperative generation
// scheduler — the sim CS shim's protocol (S4): a warp runs only
// when its bar.wg arrival count equals the current generation;
// when every live warp has arrived or finished, the generation
// releases. Per-(warp, lane) stacks, as the S4 defect taught.
// Completion is counted in lgpu_cs_stat (wg_done is the
// firmware's drain counter).
//
// M3 (v2 path): the one-warp-at-a-time runner becomes a resident-
// warp scheduler. Up to LGPU_SH3_SLOTS dispatches (one warp each on
// the v2 path) are resident at once; the scheduler runs slices of
// runnable warps round-robin, installs TEX responses into parked
// warps' register files as they arrive (matched by request_id),
// and commits finished warps — BE frag post, REQ counter, status
// word — strictly in dispatch arrival order, so the block's
// externally visible behavior matches M2's serial order while
// warps execute concurrently. Tex is asynchronous (G7): the tex
// client posts the pinned request and returns at once; the
// interpreter's scoreboard parks the warp when it must wait. See
// lgpu_m3.h for the discipline and the statistics assignments.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <math.h>

#include "../common/lgpu_m1.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"
#include "../common/lgpu_m2.h"
#include "../common/lgpu_m3.h"
#include "../common/lgpu_m4.h"
#include "../common/lgpu_m5.h"
#include "lp_lgpu_interp.h"
#include "lgpu_enc.h"

/* Bus v2: the stats counters live in GPU space and are reached
 * by typed read-modify-write transactions at their offsets. The
 * same holds for the CS stat record (lgpu_cs_stat) and the M5
 * stat record (lgpu_m5_stat), whose SH-owned fields are updated
 * through the field-offset helpers below. */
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

static uint64_t cs_stat_off;

static void cs_stat_add(uint64_t field_off, uint64_t d) {
  const uint64_t at = cs_stat_off + field_off;
  lgpu_bus_wr64(LGPU_BUS_GPU, at, lgpu_bus_rd64(LGPU_BUS_GPU, at) + d);
}
static void cs_stat_inc(uint64_t field_off) { cs_stat_add(field_off, 1); }

static uint64_t m5_stat_off;

static void m5_stat_inc(uint64_t field_off) {
  const uint64_t at = m5_stat_off + field_off;
  lgpu_bus_wr64(LGPU_BUS_GPU, at, lgpu_bus_rd64(LGPU_BUS_GPU, at) + 1);
}
static void m5_stat_max(uint64_t field_off, uint64_t v) {
  const uint64_t at = m5_stat_off + field_off;
  if (v > lgpu_bus_rd64(LGPU_BUS_GPU, at))
    lgpu_bus_wr64(LGPU_BUS_GPU, at, v);
}

// ------------------------------------------------------------ bus seam
// The interpreter's device-memory binding (lp_lgpu_interp.h): a
// guest address that is not SLM or a declared local window is a
// GPU-space offset and moves through the bus. Out-of-range offsets
// hard-fault inside the bus accessors.
//
// Landing 1: guest addresses are 32-bit. The two local windows get
// fixed guest bases in the 32-bit GPU address space, clear of the
// bus space (offsets < 64 MiB) and of the SLM aperture: the param
// window just below the aperture, the stack window at 0xF0000000
// (the largest arena, the CS one, is 64 MiB). The shell binds the
// host backing of each window alongside its guest base.
#define LGPU_SH_PARAM_GUEST_BASE 0xFFFC0000u
#define LGPU_SH_STACK_GUEST_BASE 0xF0000000u

uint64_t lp_lgpu_bus_load(uint32_t addr, unsigned size) {
  uint64_t v = 0;
  lgpu_bus_read(LGPU_BUS_GPU, addr, &v, size);
  return v;
}

bool lp_lgpu_bus_range_ok(uint32_t addr, unsigned size) {
  return lgpu_bus_range_ok(LGPU_BUS_GPU, addr, size);
}

void lp_lgpu_bus_store(uint32_t addr, uint64_t value, unsigned size) {
  lgpu_bus_write(LGPU_BUS_GPU, addr, &value, size);
}

/* The interpreter's atomic binding (bus-atomic landing): a
 * global AMO is forwarded to the bus's atomic primitive — the
 * bus performs the read-modify-write at L2 and returns the old
 * value (ISA §5.5). AMOCAS (amo_op 5, Zacas) goes to the bus's
 * compare-exchange transaction, which takes the comparand. */
uint64_t lp_lgpu_bus_atomic(uint32_t addr, unsigned amo_op,
                            unsigned size, uint64_t operand,
                            uint64_t comparand) {
  if (amo_op == 0x05)
    return lgpu_bus_atomic_cas(LGPU_BUS_GPU, addr, size, comparand,
                               operand);
  return lgpu_bus_atomic(LGPU_BUS_GPU, addr, (int)amo_op, size,
                         operand);
}

static uint64_t sh_amo_apply(uint64_t o, unsigned amo_op,
                             uint64_t r, unsigned size,
                             uint64_t comparand) {
  if (amo_op == 0x05)  /* AMOCAS: new value iff o == comparand */
    return o == comparand ? r : o;
  if (size == 4) {
    const uint32_t o32 = (uint32_t)o, r32 = (uint32_t)r;
    uint32_t n32 = o32;
    switch (amo_op) {
    case 0x00: n32 = o32 + r32; break;          /* add  */
    case 0x01: n32 = r32; break;                /* swap */
    case 0x04: n32 = o32 ^ r32; break;          /* xor  */
    case 0x08: n32 = o32 | r32; break;          /* or   */
    case 0x0C: n32 = o32 & r32; break;          /* and  */
    case 0x10: n32 = (int32_t)o32 < (int32_t)r32 ? o32 : r32; break;
    case 0x14: n32 = (int32_t)o32 > (int32_t)r32 ? o32 : r32; break;
    case 0x18: n32 = o32 < r32 ? o32 : r32; break;
    case 0x1C: n32 = o32 > r32 ? o32 : r32; break;
    default: break;  /* unreachable: the interpreter validated */
    }
    return n32;
  }
  uint64_t nv = o;
  switch (amo_op) {
  case 0x00: nv = o + r; break;
  case 0x01: nv = r; break;
  case 0x04: nv = o ^ r; break;
  case 0x08: nv = o | r; break;
  case 0x0C: nv = o & r; break;
  case 0x10: nv = (int64_t)o < (int64_t)r ? o : r; break;
  case 0x14: nv = (int64_t)o > (int64_t)r ? o : r; break;
  case 0x18: nv = o < r ? o : r; break;
  case 0x1C: nv = o > r ? o : r; break;
  default: break;  /* unreachable: the interpreter validated */
  }
  return nv;
}

/* The core-local atomic perform: ptr resolves into shell-owned
 * memory — the workgroup's SLM buffer (the SLM unit executing)
 * or a declared local window. One indivisible host-atomic
 * read-modify-write on the word (a compare-exchange loop, as
 * in the bus), returning the old value. */
uint64_t lp_lgpu_local_atomic(uint8_t *ptr, unsigned amo_op,
                              unsigned size, uint64_t operand,
                              uint64_t comparand) {
  if (size == 4) {
    uint32_t *q = (uint32_t *)(void *)ptr;
    uint32_t o = __atomic_load_n(q, __ATOMIC_SEQ_CST);
    for (;;) {
      uint32_t n =
          (uint32_t)sh_amo_apply(o, amo_op, operand, 4, comparand);
      if (__atomic_compare_exchange_n(q, &o, n, false,
                                      __ATOMIC_SEQ_CST,
                                      __ATOMIC_SEQ_CST))
        return o;
    }
  }
  uint64_t *q = (uint64_t *)(void *)ptr;
  uint64_t o = __atomic_load_n(q, __ATOMIC_SEQ_CST);
  for (;;) {
    uint64_t n = sh_amo_apply(o, amo_op, operand, 8, comparand);
    if (__atomic_compare_exchange_n(q, &o, n, false,
                                    __ATOMIC_SEQ_CST,
                                    __ATOMIC_SEQ_CST))
      return o;
  }
}

// Per-lane interpreter stacks (host-local launch state, as in the
// sim shims: 256 KiB per lane covers the S5-demoted SSA frames).
#define STACK_PER_LANE (256 * 1024)
static uint8_t *stack_base;  // v1 path arena (32 lanes)

// ------------------------------------------------------------ CSR file
struct sh_csr {
  uint32_t pix_x[32], pix_y[32];
  uint32_t vertex_id[32];
  uint32_t facing;
  uint32_t stage;
};
static struct sh_csr csr;  // v1 path provider state (v2 slots carry their own)

static bool sh_csr_read(void *opaque, unsigned lane, uint32_t c, uint64_t *v) {
  struct sh_csr *s = opaque;
  switch (c) {
    case LGPU_CSR_LANEID:    *v = lane; return true;
    case LGPU_CSR_PIX_X:     *v = s->pix_x[lane]; return true;
    case LGPU_CSR_PIX_Y:     *v = s->pix_y[lane]; return true;
    case LGPU_CSR_PRIMID:    *v = 0; return true;
    case LGPU_CSR_SAMPLEID:  *v = 0; return true;
    case LGPU_CSR_FACING:    *v = s->facing; return true;
    case LGPU_CSR_HELPER:    *v = 0; return true;
    case LGPU_CSR_VERTEXID:  *v = s->vertex_id[lane]; return true;
    case LGPU_CSR_INSTANCEID: *v = 0; return true;
    case LGPU_CSR_BASEINSTANCE: *v = 0; return true;
    case LGPU_CSR_VIEWINDEX: *v = 0; return true;
    case LGPU_CSR_DRAWID:    *v = 0; return true;  // single-draw launch
    case LGPU_CSR_FIRSTVERTEX: *v = 0; return true;  // launch starts at vertex 0
    case LGPU_CSR_WARPWIDTH: *v = 32; return true;
    case LGPU_CSR_STAGE:     *v = s->stage; return true;
    case LGPU_CSR_SLMSIZE:   *v = 0; return true;
    default:
      if (c >= 0x8C0 && c <= 0x8CF) { *v = 0; return true; }
      return false;
  }
}

// Tex on the v1 path: NOT INSTALLED. The interpreter faults any
// tex send when tex_op is NULL, and run_warp turns that into a hard
// block error. This is deliberate: a tex send at M1 is a hard error,
// not a stub. The v2 path installs the async TEX client below.

// ------------------------------------------------------------ BE output
// Fragments leave on the FRAG tunnels (fabric stage 1). The
// blocking push is the flow control; the BE doorbell keeps its
// pre-tunnel sequence (a per-post counter, the value the ring's
// head + 1 carried).
static uint32_t be_frag_posts;

static void be_post_frag(const struct lgpu_sh_req *q,
                         const struct lp_lgpu_warp_state *w) {
  struct lgpu_be_req r;
  memset(&r, 0, sizeof(r));
  r.type = LGPU_BE_FRAG;
  r.tile_id = q->tile_id;
  r.stamp_x = q->stamp_x;
  r.stamp_y = q->stamp_y;
  r.mask = q->mask;
  for (unsigned l = 0; l < 16; l++)
    for (unsigned c = 0; c < 4; c++) {
      float f = w->rt_color[0][l][c];
      memcpy(&r.colors[l][c], &f, 4);
    }
  lgpu_bus_stream_push(LGPU_TUN_FRAG1, &r);
  lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_BE),
                  ++be_frag_posts);
}

// ------------------------------------------------------------ warp runs (v1)
static int run_vs(const struct lgpu_sh_req *q,
                  const struct lgpu_bundle_hdr *b) {
  // Bus window exception (ii): the interpreter fetches through
  // this program pointer per instruction; it cannot transact.
  const uint32_t *prog = (const uint32_t *)lgpu_bus_window(
      LGPU_BUS_GPU, q->bundle_off + b->vs_off,
      (uint64_t)b->vs_words * 4);
  // Section 9 VS param block (2026-12-20 amendment, xlate
  // B-VSMEM + B-VSTEX): the full VS block window, zeroed -- block
  // launch state carries no VS bindings yet, so the bases read
  // 0 = unbound, as the block CS handle area is zeroed.
  static const uint32_t zero_params[LGPU_PARAM_VS_WORDS] = {0};
  struct lp_lgpu_warp_state w;
  memset(&w, 0, sizeof(w));
  memset(&csr, 0, sizeof(csr));
  csr.stage = 0;
  for (uint32_t i = 0; i < q->count; i++) {
    csr.vertex_id[i] = i;
    w.x[i][10] = LGPU_SH_PARAM_GUEST_BASE;                  // a0
    w.x[i][11] = q->in_off + (uint32_t)i * 32;              // a1
    w.x[i][12] = q->out_off + (uint32_t)i * 32;             // a2
    w.x[i][13] = 16;                                        // a3
    w.x[i][2] = LGPU_SH_STACK_GUEST_BASE +
                (uint32_t)(i + 1) * STACK_PER_LANE;         // sp
  }
  w.initial_mask = q->count == 32 ? 0xFFFFFFFFu : ((1u << q->count) - 1);
  w.csr_read = sh_csr_read;
  w.csr_opaque = &csr;
  // Core-local launch state (param block + stack arena) is reached
  // through the interpreter's declared local windows, not the bus:
  // guest base + host backing, bound together.
  w.local_param_addr = LGPU_SH_PARAM_GUEST_BASE;
  w.local_param_host = (const uint8_t *)zero_params;
  w.local_param_size = sizeof(zero_params);
  w.local_stack_addr = LGPU_SH_STACK_GUEST_BASE;
  w.local_stack_host = stack_base;
  w.local_stack_size = 32 * STACK_PER_LANE;
  w.stack_gpu_base = LGPU_SH_STACK_GUEST_BASE;
  w.stack_stride = STACK_PER_LANE;
  w.stack_lanes = 32;
  int rc = lp_lgpu_warp_run(&w, prog, b->vs_words);
  if (rc != 0)
    LGPU_LOG(SH, "lgpu_sh: VS fault pc=%u word=0x%08x\n",
            w.fault_pc, w.fault_word);
  stat_inc(LGPU_STAT_WARPS);
  return rc;
}

static int run_fs(const struct lgpu_sh_req *q,
                  const struct lgpu_bundle_hdr *b) {
  // Bus window exception (ii), as in run_vs.
  const uint32_t *prog = (const uint32_t *)lgpu_bus_window(
      LGPU_BUS_GPU, q->bundle_off + b->fs_off,
      (uint64_t)b->fs_words * 4);
  // S9 param block (32-bit words, Landing 1 re-pack): zeroed const
  // bases (the triangle FS reads none), position z/w plane
  // coefficients at word 68.
  static uint32_t params[LGPU_PARAM_FS_WORDS];
  memset(params, 0, sizeof(params));
  float *pos = (float *)&params[LGPU_PARAM_FS_POS_W];
  for (int i = 0; i < 6; i++) pos[i] = q->pos_a0[i];

  struct lp_lgpu_warp_state w;
  memset(&w, 0, sizeof(w));
  memset(&csr, 0, sizeof(csr));
  csr.stage = 1;
  csr.facing = q->facing;
  for (unsigned i = 0; i < 32; i++) {
    const unsigned dx = (i & 1) + ((i & 4) >> 1);
    const unsigned dy = ((i & 2) >> 1) + ((i & 8) >> 2);
    csr.pix_x[i] = q->stamp_x + dx;
    csr.pix_y[i] = q->stamp_y + dy;
    w.interp_pix_x[i] = csr.pix_x[i];
    w.interp_pix_y[i] = csr.pix_y[i];
    w.x[i][10] = LGPU_SH_PARAM_GUEST_BASE;
    w.x[i][2] = LGPU_SH_STACK_GUEST_BASE +
                (uint32_t)(i + 1) * STACK_PER_LANE;
  }
  w.initial_mask = 0xFFFF;
  w.initial_dead = (~q->mask) & 0xFFFF;
  w.csr_read = sh_csr_read;
  w.csr_opaque = &csr;
  w.local_param_addr = LGPU_SH_PARAM_GUEST_BASE;
  w.local_param_host = (const uint8_t *)params;
  w.local_param_size = sizeof(params);
  w.local_stack_addr = LGPU_SH_STACK_GUEST_BASE;
  w.local_stack_host = stack_base;
  w.local_stack_size = 32 * STACK_PER_LANE;
  w.stack_gpu_base = LGPU_SH_STACK_GUEST_BASE;
  w.stack_stride = STACK_PER_LANE;
  w.stack_lanes = 32;
  w.interp_a0 = q->coef_a0;
  w.interp_dadx = q->coef_dadx;
  w.interp_dady = q->coef_dady;
  w.interp_channels = 3;
  w.interp_w_a0 = q->w_a0;
  w.interp_w_dadx = q->w_dadx;
  w.interp_w_dady = q->w_dady;
  // tex_op deliberately NULL: a tex send faults -> hard error.
  int rc = lp_lgpu_warp_run(&w, prog, b->fs_words);
  if (rc != 0) {
    LGPU_LOG(SH, "lgpu_sh: FS fault pc=%u word=0x%08x (stamp %u,%u)\n",
            w.fault_pc, w.fault_word, q->stamp_x, q->stamp_y);
    return rc;
  }
  stat_inc(LGPU_STAT_WARPS);
  if (q->stamp_x == LGPU_SHDBG_X && q->stamp_y == LGPU_SHDBG_Y) {
    struct lgpu_shdbg d;
    memset(&d, 0, sizeof(d));
    d.stamp_x = q->stamp_x;
    d.stamp_y = q->stamp_y;
    d.mask = q->mask;
    for (unsigned l = 0; l < 16; l++)
      for (unsigned c = 0; c < 4; c++) {
        float f = w.rt_color[0][l][c];
        memcpy(&d.rt_bits[l][c], &f, 4);
      }
    lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_SHDBG, &d, sizeof(d));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  LGPU_GPU_OFF_SHDBG + offsetof(struct lgpu_shdbg, magic),
                  LGPU_SHDBG_MAGIC);
  }
  be_post_frag(q, &w);
  return 0;
}

// ------------------------------------------------------------ v2 output
static uint32_t be2_frag_posts;

static void be2_post_frag(const struct lgpu_sh2_req *q,
                          const struct lp_lgpu_warp_state *w,
                          const float pos[6], uint32_t depth_mode) {
  struct lgpu_be2_req r;
  memset(&r, 0, sizeof(r));
  r.type = LGPU_BE2_FRAG;
  r.tile_id = q->tile_id;
  r.stamp_x = q->stamp_x;
  r.stamp_y = q->stamp_y;
  r.mask = q->mask;
  r.depth_mode = depth_mode;
  for (unsigned l = 0; l < 16; l++)
    for (unsigned c = 0; c < 4; c++) {
      float f = w->rt_color[0][l][c];
      memcpy(&r.colors[l][c], &f, 4);
    }
  if (q->flags & LGPU_SH2_DEPTH) {
    for (unsigned l = 0; l < 16; l++) {
      float z;
      if (w->depth_written & (1u << l)) {
        z = w->depth_value[l];
      } else {
        // fragcoord.z in the interpreter's interp sequence: the
        // z plane over pixel coords, perspective-divided by w.
        const float px = (float)(q->stamp_x + (l & 1) + ((l & 4) >> 1));
        const float py = (float)(q->stamp_y + ((l & 2) >> 1) +
                                 ((l & 8) >> 2));
        float zv = fmaf(pos[1], px, pos[0]);
        zv = fmaf(pos[2], py, zv);
        float wv = fmaf(pos[4], px, pos[3]);
        wv = fmaf(pos[5], py, wv);
        z = zv * (1.0f / wv);
      }
      r.depth[l] = z;
    }
  }
  lgpu_bus_stream_push(LGPU_TUN_FRAG2, &r);
  lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_BE),
                  ++be2_frag_posts);
}

// ------------------------------------------------------------ M3 scheduler
static uint64_t tex_next_id = 1;

enum sh3_slot_state { SH3_FREE = 0, SH3_ACTIVE, SH3_DONE };

struct sh3_texent {
  uint64_t id;
  uint32_t group;    // funct7 low-5 tag of the op (tex / iatom /
                     // stex / dquery)
  uint32_t funct3;
  uint32_t base;   // destination SPR bank (tex/stex/iatom) or
                   // result register rd (dquery)
  uint32_t part;   // participating lanes at issue
  uint32_t iatom64;  // iatom only: lanes whose descriptor format
                     // is a 64-bit form (gates item 8); their old
                     // value installs as the pair at bank slots 0..1
};

struct sh3_slot {
  enum sh3_slot_state state;
  uint64_t order;              // arrival order (commit ordering)
  struct lgpu_sh2_req q;       // the dispatch (own copy)
  const struct lgpu_bundle_hdr *b;
  const struct lgpu_draw_state *ds;  // FS only
  struct lp_lgpu_warp_state w;
  struct sh_csr csr;
  uint32_t params[LGPU_PARAM_FS_WORDS];
  uint8_t *stack;              // this slot's 32-lane stack arena
  int parked;                  // last slice returned TEXWAIT
  int wake;                    // a response landed since the park
  struct sh3_texent tq[LGPU_TEXQ_DEPTH];
  unsigned tq_count;
  /* M5: trace (RT) outstanding queue + the v5 draw-state ext. */
  struct sh5_trent {
    uint64_t id;
    uint32_t base;   // x-group base of the query group
    uint32_t part;   // participating lanes at issue
  } trq[LGPU_RTQ_DEPTH];
  unsigned trq_count;
  const struct lgpu_draw_state5_ext *ds5;
  /* Bus v2: b / ds / ds5 point at these slot-owned snapshots,
   * read from GPU space at launch (the records are immutable
   * for the life of a dispatch). */
  struct lgpu_bundle_hdr b_store;
  struct lgpu_draw_state ds_store;
  struct lgpu_draw_state5_ext ds5_store;
};

static struct sh3_slot slots[LGPU_SH3_SLOTS];
static uint64_t sched_next_order;
static uint64_t sched_commit_order;

static void sh3_hard_error(const char *what, const struct sh3_slot *s) {
  (void)what; (void)s;  // used by LGPU_ERR; cast for LGPU_NO_LOG
  LGPU_ERR("lgpu_sh: HARD ERROR: %s (stage %u seq %u)\n", what,
          s ? s->q.stage : 99u, s ? s->q.seq : 0u);
  stat_inc(LGPU_STAT_ERR);
  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, 0xDEAD);
  exit(1);
}

// Map one lane's SPR source-bank slots to the request record's
// JIT coord rows + lod field (Landing 2): the slot-table layout
// is packed by presence (spatial coords, array layer, lod/level
// scalar, comparator, min-lod, offsets), while the fabric record
// carries the gallivm rows the TEX block's calculating sampler
// consumes -- the same mapping the sim callback performs, driven
// by the lane's descriptor target (pipe enum values). The
// comparator, the min-lod operand and the texel offsets are not
// carried by the record: they were outside the block TEX intake
// before this landing too (its sampler takes coords + lod only).
// The positions this mapping reads -- the coords and the lod
// scalar -- precede the min-lod slot in the canonical order, so
// a staged min-lod (the sampled forms' aux MINLOD flag, ruling
// 2026-12-14) leaves this derivation undisturbed.
static void sh3_spr_jit_rows(struct lp_lgpu_warp_state *w, unsigned l,
                             unsigned bank, unsigned target,
                             int has_lod, uint32_t rows[4],
                             uint32_t *lod) {
  unsigned nspatial, layer_row;
  int is_array;
  switch (target) {
    case 1: nspatial = 1; is_array = 0; layer_row = 2; break;  // 1D
    case 6: nspatial = 1; is_array = 1; layer_row = 2; break;  // 1D_ARRAY
    case 2: case 5: nspatial = 2; is_array = 0; layer_row = 2; break;  // 2D, RECT
    case 7: nspatial = 2; is_array = 1; layer_row = 2; break;  // 2D_ARRAY
    case 3: case 4: nspatial = 3; is_array = 0; layer_row = 3; break;  // 3D, CUBE
    case 8: nspatial = 3; is_array = 1; layer_row = 3; break;  // CUBE_ARRAY
    case 0: nspatial = 1; is_array = 0; layer_row = 2; break;  // BUFFER
    default: nspatial = 2; is_array = 0; layer_row = 2; break;
  }
  for (unsigned r = 0; r < 4; r++) {
    uint32_t v = 0;
    if (r < nspatial)
      v = w->spr[l][bank * 8 + r];
    else if (is_array && r == layer_row)
      v = w->spr[l][bank * 8 + nspatial];
    rows[r] = v;
  }
  const unsigned ncoord = nspatial + (is_array ? 1 : 0);
  *lod = has_lod ? w->spr[l][bank * 8 + ncoord] : 0;
}

// The interpreter's tex callback, M3 async form: marshal the warp's
// tex op into the pinned lgpu_tex_req, push it to the TEX_REQ
// tunnel, and return at once (LP_LGPU_TEXCB_ASYNC) — the
// interpreter marks the destination bank pending and the scheduler
// installs the response when it arrives. Returns
// LP_LGPU_TEXCB_FULL (nothing posted) when the warp's outstanding
// queue is full or the tunnel has no room — the push is the try
// form because this callback runs inside a warp slice: blocking
// here could deadlock against TEX's response push, which needs
// this block's scheduler to keep collecting. On FULL the
// interpreter parks the warp at the tex instruction and the op
// is re-issued on resume. Marshaling mirrors the sim
// callback's semantics (participating lanes = active & ~exited;
// helper lanes ride along as participating-with-dead-flag, as in
// S3), plus the M3 LOAD/STORE forms (lgpu_m3.h). Landing 2: the
// operands are read from the op's SPR source bank at the
// slot-table positions (docs/spec/top/LGPU_SPR_Slot_Table.md) and the
// record's coord rows are derived from them per descriptor
// target; dquery requests carry only the handle and the lod
// operand (level field).
static int sh3_tex_op(void *opaque, struct lp_lgpu_warp_state *w,
                      const struct lp_lgpu_tex_op *op) {
  struct sh3_slot *s = (struct sh3_slot *)opaque;
  const struct lgpu_draw_state *ds = s->ds;
  if (!ds) return LP_LGPU_TEXCB_FAULT;
  const unsigned f3 = op->funct3;
  const int is_tex = op->group == LGPU_TEX_FUNCT5;
  const int is_iatom = op->group == LGPU_IATOM_FUNCT5;
  const int is_stex = op->group == LGPU_STEX_FUNCT5;
  const int is_query = op->group == LGPU_DQUERY_FUNCT5;
  const int is_lodq = is_query && f3 == LGPU_DQUERY_F3_LODQ;
  const int is_fetch = (is_tex || is_stex) && f3 == LGPU_TEX_F3_FETCH;
  const int is_load = (is_tex || is_stex) && f3 == LGPU_TEX_F3_LOAD;
  const int is_store = is_tex && f3 == LGPU_TEX_F3_STORE;
  const unsigned sb = op->src_bank;
  if (!is_tex && !is_iatom && !is_stex && !is_query)
    return LP_LGPU_TEXCB_FAULT;
  if (is_query && op->aux != 0 && f3 != LGPU_DQUERY_F3_SIZE32)
    return LP_LGPU_TEXCB_FAULT;
  if (s->tq_count >= LGPU_TEXQ_DEPTH) return LP_LGPU_TEXCB_FULL;
  const uint32_t part = op->active & ~op->exited;
  struct lgpu_tex_req rq;
  memset(&rq, 0, sizeof(rq));
  rq.type = LGPU_TEX_REQ_TYPE;
  rq.request_id = tex_next_id++;
  rq.funct3 = f3;
  rq.group = op->group;
  rq.aux = op->aux;
  rq.img_table_off = ds->img_table_off;
  rq.img_table_bytes = ds->img_table_bytes;
  rq.samp_table_off = ds->samp_table_off;
  rq.samp_table_bytes = ds->samp_table_bytes;
  rq.active = part;
  rq.dead = op->dead;
  const int has_lod = f3 == LGPU_TEX_F3_SAMPLE_LOD ||
                      f3 == LGPU_TEX_F3_SAMPLE_BIAS || is_fetch ||
                      is_load;
  uint32_t iatom64_mask = 0;
  for (unsigned l = 0; l < 32; l++) {
    rq.img_handle[l] = w->x[l][op->rs1];
    if (is_query && !is_lodq) {
      rq.level[l] = (uint32_t)w->x[l][op->rs2];
      continue;
    }
    if (is_lodq) {
      // dquery.lodq (B-LODQ): sampler handle in x7, coordinates
      // from the source SPR bank (rs2 field) marshaled to JIT
      // rows by descriptor target, as for tex.sample.
      rq.samp_handle[l] = w->x[l][7];
      struct lgpu_img_desc drec;
      const uint64_t img_h = rq.img_handle[l];
      unsigned target = 2;
      if (img_h % 32 == 0 && img_h + 32 <= ds->img_table_bytes) {
        lgpu_bus_read(LGPU_BUS_GPU, ds->img_table_off + img_h,
                      &drec, sizeof(drec));
        target = drec.target;
      }
      uint32_t rows[4], lodv;
      sh3_spr_jit_rows(w, l, sb, target, 0, rows, &lodv);
      for (unsigned c = 0; c < 4; c++)
        memcpy(&rq.coords[l][c], &rows[c], 4);
      continue;
    }
    if (!is_fetch && !is_load && !is_store && !is_iatom)
      rq.samp_handle[l] = w->x[l][7];  // fixed staging register t2
    if (is_store) {
      // M3 STORE packing (lgpu_m3.h): coords = x, y; data rides
      // coords[2], coords[3], lod, level -- from SPR slots
      // 0, 1 (axis coords) and 4..7 (anchored data).
      uint32_t v;
      v = w->spr[l][sb * 8 + 0]; memcpy(&rq.coords[l][0], &v, 4);
      v = w->spr[l][sb * 8 + 1]; memcpy(&rq.coords[l][1], &v, 4);
      v = w->spr[l][sb * 8 + 4]; memcpy(&rq.coords[l][2], &v, 4);
      v = w->spr[l][sb * 8 + 5]; memcpy(&rq.coords[l][3], &v, 4);
      v = w->spr[l][sb * 8 + 6]; memcpy(&rq.lod[l], &v, 4);
      rq.level[l] = w->spr[l][sb * 8 + 7];
    } else if (is_iatom) {
      // Axis coords at slots 0..2, value at slot 4 (rides the
      // record's lod field, as before), compare at slot 5. For a
      // 64-bit-format image (gates item 8) slots 4/5 are the
      // value pair itself (lod = low, level = high; lgpu_m3.h);
      // note the lane's format for the install width.
      for (unsigned c = 0; c < 4; c++) {
        uint32_t v = w->spr[l][sb * 8 + c];
        memcpy(&rq.coords[l][c], &v, 4);
      }
      uint32_t v = w->spr[l][sb * 8 + 4];
      memcpy(&rq.lod[l], &v, 4);
      rq.level[l] = w->spr[l][sb * 8 + 5];
      const uint64_t img_h = rq.img_handle[l];
      if (img_h % 32 == 0 && img_h + 32 <= ds->img_table_bytes) {
        struct lgpu_img_desc drec;
        lgpu_bus_read(LGPU_BUS_GPU, ds->img_table_off + img_h,
                      &drec, sizeof(drec));
        if (drec.format == 15 || drec.format == 16)
          iatom64_mask |= 1u << l;
      }
    } else {
      // Sample-class / fetch / load: JIT rows from the SPR
      // slots, per the lane's descriptor target.
      struct lgpu_img_desc drec;
      const uint64_t img_h = rq.img_handle[l];
      unsigned target = 2;
      if (img_h % 32 == 0 && img_h + 32 <= ds->img_table_bytes) {
        lgpu_bus_read(LGPU_BUS_GPU, ds->img_table_off + img_h,
                      &drec, sizeof(drec));
        target = drec.target;
      }
      uint32_t rows[4], lodv;
      sh3_spr_jit_rows(w, l, sb, target, has_lod, rows, &lodv);
      for (unsigned c = 0; c < 4; c++)
        memcpy(&rq.coords[l][c], &rows[c], 4);
      memcpy(&rq.lod[l], &lodv, 4);
    }
  }
  if (!lgpu_bus_stream_try_push(LGPU_TUN_TEX_REQ, &rq))
    return LP_LGPU_TEXCB_FULL;  // tunnel full: park and retry
  lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TEX), (uint32_t)rq.request_id);
  stat_inc(8);  // tex sends (audit counter; LGPU_STAT order in report)
  // Outstanding high-water (the interpreter's counters increment
  // on its side of the ASYNC return, so this issue is +1).
  {
    uint64_t cur = (uint64_t)w->tex_out_loads + w->tex_out_stores + 1;
    if (cur > stat_get(10)) stat_set(10, (uint32_t)cur);
  }
  struct sh3_texent *e = &s->tq[s->tq_count++];
  e->id = rq.request_id;
  e->group = op->group;
  e->funct3 = f3;
  e->base = is_query ? op->rd : op->dst_bank;
  e->part = part;
  e->iatom64 = iatom64_mask;
  return LP_LGPU_TEXCB_ASYNC;
}

// Landing 3: after an install writes a destination bank in
// canonical spr, refresh the window cache of the lanes the
// install wrote, where their current mapping covers the
// bank. The completion write owns the bank until it lands
// (grill item 2 point 3): this sync is what makes it
// overwrite a racing window write in the cache as well as
// in spr. Lanes the install did not write keep their cache.
static void sh3_sync_window_bank(struct lp_lgpu_warp_state *w,
                                 unsigned bank, uint32_t lanes) {
  for (unsigned l = 0; l < 32; l++) {
    if (!(lanes & (1u << l))) continue;
    const unsigned b = w->spr_base[l];
    if (bank < b || bank > b + 2) continue;
    for (unsigned sl = 0; sl < 8; sl++)
      w->x[l][8 + (bank - b) * 8 + sl] = w->spr[l][bank * 8 + sl];
  }
}

// Install one TEX response into its owning warp. Responses are
// consumed only between slices, so the warp's saved exec masks are
// current: lanes killed or exited since issue are dropped for
// loads (G7 (iv)); stores just retire their count.
static void sh3_install_response(const struct lgpu_tex_resp *rp) {
  struct sh3_slot *owner = NULL;
  unsigned ei = 0;
  for (unsigned i = 0; i < LGPU_SH3_SLOTS && !owner; i++) {
    if (slots[i].state == SH3_FREE) continue;
    for (unsigned k = 0; k < slots[i].tq_count; k++)
      if (slots[i].tq[k].id == rp->request_id) {
        owner = &slots[i];
        ei = k;
        break;
      }
  }
  if (!owner) sh3_hard_error("tex response with no owner", NULL);
  struct sh3_texent e = owner->tq[ei];
  owner->tq[ei] = owner->tq[--owner->tq_count];
  struct lp_lgpu_warp_state *w = &owner->w;
  if (rp->status != LGPU_TEX_OK)
    sh3_hard_error("tex fault response", owner);
  if (e.group == LGPU_IATOM_FUNCT5) {
    // iatom (Landing 2): the old value lands raw at destination
    // bank slot 0 (one word, not the 4-wide sample group); the
    // op retires store-class (it counted in tex_out_stores for
    // the implicit drains). For a 64-bit-format lane (gates
    // item 8) the old value is the pair rgba[l][0..1] and also
    // lands at bank slot 1. Installing clears the bank's busy
    // bit.
    const uint32_t gone = e.part & (w->exec_killed | w->exec_exited);
    stat_add(15, __builtin_popcount(gone));
    for (unsigned l = 0; l < 32; l++)
      if ((e.part & (1u << l)) && !(gone & (1u << l))) {
        w->spr[l][e.base * 8 + 0] = rp->rgba[l][0];
        if (e.iatom64 & (1u << l))
          w->spr[l][e.base * 8 + 1] = rp->rgba[l][1];
      }
    sh3_sync_window_bank(w, e.base, e.part & ~gone);
    w->spr_busy &= ~(1u << e.base);
    w->tex_out_stores--;
  } else if (e.group == LGPU_TEX_FUNCT5 &&
             e.funct3 == LGPU_TEX_F3_STORE) {
    w->tex_out_stores--;
  } else if (e.group == LGPU_DQUERY_FUNCT5) {
    // dquery (Landing 2): the packed result's low word at x[rd],
    // the high word at x[rd+1] (the pair is size's form and
    // lodq's (clamped, computed) lod pair, B-LODQ; levels
    // and samples write the single count at rd, and the
    // interpreter pended rd+1 only for the pair forms).
    const uint32_t gone = e.part & (w->exec_killed | w->exec_exited);
    stat_add(15, __builtin_popcount(gone));
    for (unsigned l = 0; l < 32; l++)
      if ((e.part & (1u << l)) && !(gone & (1u << l))) {
        w->x[l][e.base] = (uint32_t)rp->size_result[l];
        if (e.funct3 == LGPU_DQUERY_F3_SIZE ||
            e.funct3 == LGPU_DQUERY_F3_LODQ)
          w->x[l][e.base + 1] = (uint32_t)(rp->size_result[l] >> 32);
      }
    w->pend_x &= ~(1u << e.base);
    if (e.funct3 == LGPU_DQUERY_F3_SIZE ||
        e.funct3 == LGPU_DQUERY_F3_LODQ)
      w->pend_x &= ~(1u << (e.base + 1));
    w->tex_out_loads--;
  } else if (e.group == LGPU_STEX_FUNCT5) {
    // stex (2026-12-07; Landing 2 banks): the texel results
    // install at destination bank slots 0..3 and the residency
    // code at slot 4. The block TEX has no sparse path (see
    // lgpu_m2.h): the response field reads 0 there, so
    // block-side stex installs residency 0.
    const uint32_t gone = e.part & (w->exec_killed | w->exec_exited);
    stat_add(15, __builtin_popcount(gone));
    for (unsigned l = 0; l < 32; l++)
      if ((e.part & (1u << l)) && !(gone & (1u << l))) {
        for (unsigned c = 0; c < 4; c++)
          w->spr[l][e.base * 8 + c] = rp->rgba[l][c];
        w->spr[l][e.base * 8 + 4] = rp->residency[l];
      }
    sh3_sync_window_bank(w, e.base, e.part & ~gone);
    w->spr_busy &= ~(1u << e.base);
    w->tex_out_loads--;
  } else {
    const uint32_t gone = e.part & (w->exec_killed | w->exec_exited);
    stat_add(15, __builtin_popcount(gone));
    for (unsigned l = 0; l < 32; l++)
      if ((e.part & (1u << l)) && !(gone & (1u << l)))
        for (unsigned c = 0; c < 4; c++)
          w->spr[l][e.base * 8 + c] = rp->rgba[l][c];
    sh3_sync_window_bank(w, e.base, e.part & ~gone);
    w->spr_busy &= ~(1u << e.base);
    w->tex_out_loads--;
  }
  owner->wake = 1;
}

// Response collection is one pop-any over the TEX_RESP and
// RT_RESP tunnels (fabric stage 1): the fabric call arbitrates
// round-robin between them and returns the source tunnel id,
// which routes the record — response records carry no source
// field; the tunnel is the source identity. The try form is
// used because the scheduler interleaves collection with slice
// execution and cannot hard-block on either tunnel. Defined
// after sh5_install_response below.
static int sh3_collect_responses(void);

// ------------------------------------------------------------ M5: RT client
static uint64_t rt_next_id = 1;

// The interpreter's trace callback, M5 async form (mirrors
// sh3_tex_op): marshal the warp's query group into the pinned
// lgpu_rt_req, push it to the RT_REQ tunnel, and return at once
// — the interpreter pends f[B..B+7] in the shared scoreboard and
// the scheduler installs the response when it arrives, matched
// by request_id. FULL (nothing posted) when the warp's trace
// queue is full or the tunnel has no room (try-push, for the
// same reason as sh3_tex_op).
static int sh5_trace_op(void *opaque, struct lp_lgpu_warp_state *w,
                        const struct lp_lgpu_trace_op *op) {
  struct sh3_slot *s = (struct sh3_slot *)opaque;
  if (!s->ds5) return LP_LGPU_TEXCB_FAULT;
  const unsigned B = op->group_base;
  if (B + 7 > 31) return LP_LGPU_TEXCB_FAULT;
  if (s->trq_count >= LGPU_RTQ_DEPTH) {
    m5_stat_inc(offsetof(struct lgpu_m5_stat, trace_full_parks));
    return LP_LGPU_TEXCB_FULL;
  }
  const uint32_t part = op->active & ~op->exited;
  // The TLAS handle and the packed query word are warp-uniform
  // (param-block loads); take them from the first live lane.
  unsigned l0 = 0;
  while (l0 < 32 && !(part & (1u << l0))) l0++;
  if (l0 == 32) return LP_LGPU_TEXCB_FAULT;
  const uint32_t handle = w->x[l0][op->rs1];
  const uint32_t qw = w->x[l0][op->rs2];
  if (handle != s->ds5->tlas_off)
    return LP_LGPU_TEXCB_FAULT;
  struct lgpu_rt_req rq;
  memset(&rq, 0, sizeof(rq));
  rq.magic = LGPU_RT_REQ_MAGIC;
  rq.request_id = (uint32_t)rt_next_id++;
  rq.tlas_off = s->ds5->tlas_off;
  rq.flags = (uint32_t)(qw & 0xFFFFu);
  rq.cull_mask = (uint32_t)((qw >> 16) & 0xFFu);
  rq.active_mask = part;
  for (unsigned l = 0; l < 32; l++) {
    uint32_t bits[8];
    for (unsigned c = 0; c < 8; c++)
      bits[c] = w->x[l][B + c];
    memcpy(rq.lanes[l].origin, bits + 0, 12);
    memcpy(rq.lanes[l].dir, bits + 3, 12);
    memcpy(&rq.lanes[l].tmin, bits + 6, 4);
    memcpy(&rq.lanes[l].tmax, bits + 7, 4);
  }
  if (!lgpu_bus_stream_try_push(LGPU_TUN_RT_REQ, &rq)) {
    m5_stat_inc(offsetof(struct lgpu_m5_stat, trace_full_parks));
    return LP_LGPU_TEXCB_FULL;  // tunnel full: park and retry
  }
  lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_RT), rq.request_id);
  m5_stat_inc(offsetof(struct lgpu_m5_stat, trace_sends));
  {
    uint64_t cur = (uint64_t)w->trace_out + 1;
    m5_stat_max(offsetof(struct lgpu_m5_stat, trace_hwm), cur);
  }
  struct sh5_trent *e = &s->trq[s->trq_count++];
  e->id = rq.request_id;
  e->base = B;
  e->part = part;
  return LP_LGPU_TEXCB_ASYNC;
}

// Install one RT response into its owning warp (mirrors
// sh3_install_response): the 8 summary words land in x[B..B+7];
// lanes killed or exited since issue are dropped.
static void sh5_install_response(const struct lgpu_rt_resp *rp) {
  struct sh3_slot *owner = NULL;
  unsigned ei = 0;
  for (unsigned i = 0; i < LGPU_SH3_SLOTS && !owner; i++) {
    if (slots[i].state == SH3_FREE) continue;
    for (unsigned k = 0; k < slots[i].trq_count; k++)
      if (slots[i].trq[k].id == rp->request_id) {
        owner = &slots[i];
        ei = k;
        break;
      }
  }
  if (!owner) sh3_hard_error("rt response with no owner", NULL);
  struct sh5_trent e = owner->trq[ei];
  owner->trq[ei] = owner->trq[--owner->trq_count];
  struct lp_lgpu_warp_state *w = &owner->w;
  if (rp->status != LGPU_RT_STATUS_OK)
    sh3_hard_error("rt candidate/fault response (outside the "
                   "pinned opaque subset)", owner);
  const uint32_t gone = e.part & (w->exec_killed | w->exec_exited);
  for (unsigned l = 0; l < 32; l++) {
    if (!(e.part & (1u << l)) || (gone & (1u << l))) continue;
    const uint32_t *words = (const uint32_t *)&rp->lanes[l];
    for (unsigned c = 0; c < 8; c++)
      w->x[l][e.base + c] = words[c];
  }
  for (unsigned c = 0; c < 8; c++)
    w->pend_x &= ~(1u << (e.base + c));
  w->trace_out--;
  owner->wake = 1;
}

static int sh3_collect_responses(void) {
  static const uint32_t resp_tunnels[2] = {
    LGPU_TUN_TEX_RESP, LGPU_TUN_RT_RESP
  };
  int n = 0;
  for (;;) {
    union {
      struct lgpu_tex_resp tex;
      struct lgpu_rt_resp rt;
    } u;
    uint32_t which = 0;
    if (!lgpu_bus_stream_try_pop_any(resp_tunnels, 2, &u, &which))
      break;
    if (which == LGPU_TUN_TEX_RESP)
      sh3_install_response(&u.tex);
    else
      sh5_install_response(&u.rt);
    n++;
  }
  return n;
}

// Zero a GPU-space region through bounded staging writes (the
// VS output clear at launch; a bus-level fill is not part of the
// API — blocks compose it from write bursts).
static void sh_zero_gpu(uint64_t off, uint64_t len) {
  static const uint8_t zeros[LGPU_BUS_MAX_BURST] = {0};
  while (len) {
    const uint64_t n = len > sizeof(zeros) ? sizeof(zeros) : len;
    lgpu_bus_write(LGPU_BUS_GPU, off, zeros, n);
    off += n;
    len -= n;
  }
}

// Launch one v2 dispatch into a free slot (the M2 run_vs2/run_fs2
// setup, made per-slot: CSR file, param block, stack arena).
static void sh3_launch(struct sh3_slot *s, const struct lgpu_sh2_req *q) {
  memset(&s->w, 0, sizeof(s->w));
  memset(&s->csr, 0, sizeof(s->csr));
  s->q = *q;
  lgpu_bus_read(LGPU_BUS_GPU, q->bundle_off, &s->b_store,
                sizeof(s->b_store));
  s->b = &s->b_store;
  s->order = sched_next_order++;
  s->parked = 0;
  s->wake = 1;
  s->tq_count = 0;
  s->trq_count = 0;
  s->ds5 = NULL;
  s->state = SH3_ACTIVE;
  struct lp_lgpu_warp_state *w = &s->w;
  // Guest-visible values are GPU offsets, never SH pointers (G1:
  // a host process cannot mint SH addresses; F-M5-WINDOW): vertex
  // in/out bases, constant/SSBO bases, and the TLAS handle are all
  // published in offset form, and the interpreter reaches them
  // through the bus. The only pointer-form guest values left are
  // the core-local launch state — the param block (a0) and the
  // stack arena (sp) — which the interpreter reaches through its
  // declared local windows, the SLM class.
  w->local_stack_addr = LGPU_SH_STACK_GUEST_BASE;
  w->local_stack_host = s->stack;
  w->local_stack_size = 32 * STACK_PER_LANE;
  w->stack_gpu_base = LGPU_SH_STACK_GUEST_BASE;
  w->stack_stride = STACK_PER_LANE;
  w->stack_lanes = 32;
  if (q->stage == LGPU_SH_VS) {
    s->ds = NULL;
    // Section 9 VS param block (2026-12-20 amendment, xlate
    // B-VSMEM + B-VSTEX): the full VS block window, zeroed --
    // block launch state carries no VS bindings yet, so the
    // bases read 0 = unbound, as the block CS handle area is
    // zeroed.
    static const uint32_t zero_params[LGPU_PARAM_VS_WORDS] = {0};
    // Multiple draws share the VS output region at M2: unwritten
    // components must read as the format's zero, not the previous
    // draw's values.
    sh_zero_gpu(q->out_off, (uint64_t)q->count * 32);
    s->csr.stage = 0;
    for (uint32_t i = 0; i < q->count; i++) {
      s->csr.vertex_id[i] = i;
      w->x[i][10] = LGPU_SH_PARAM_GUEST_BASE;
      w->x[i][11] = q->in_off + (uint32_t)i * 32;
      w->x[i][12] = q->out_off + (uint32_t)i * 32;
      w->x[i][13] = 16;
      w->x[i][2] = LGPU_SH_STACK_GUEST_BASE +
                   (uint32_t)(i + 1) * STACK_PER_LANE;
    }
    w->local_param_addr = LGPU_SH_PARAM_GUEST_BASE;
    w->local_param_host = (const uint8_t *)zero_params;
    w->local_param_size = sizeof(zero_params);
    w->initial_mask = q->count == 32 ? 0xFFFFFFFFu : ((1u << q->count) - 1);
    w->csr_read = sh_csr_read;
    w->csr_opaque = &s->csr;
    // tex_op stays NULL: the block TEX service is not wired for
    // VS launches, so a VS tex send faults (as at M2) -- the sim
    // serves VS tex since the 2026-12-20 amendment; wiring the
    // block service for VS is separate work.
  } else {
    lgpu_bus_read(LGPU_BUS_GPU, q->draw_state_off, &s->ds_store,
                  sizeof(s->ds_store));
    const struct lgpu_draw_state *ds = &s->ds_store;
    s->ds = ds;
    memset(s->params, 0, sizeof(s->params));
    s->params[0] = (uint32_t)ds->img_table_off;
    s->params[1] = ds->img_table_bytes;
    s->params[2] = (uint32_t)ds->samp_table_off;
    s->params[3] = ds->samp_table_bytes;
    for (unsigned sl = 0; sl < 8; sl++)
      s->params[4 + sl] = (uint32_t)ds->handles[sl];
    if (ds->reserved[2] & LGPU_M3_DS_CONST) {
      // M3: publish the per-draw constants base (the fractal
      // FS's push constants, read as UBO 0 via param word 36) —
      // a GPU offset, like every other memory base.
      struct lgpu_draw_state3_ext ext;
      lgpu_bus_read(LGPU_BUS_GPU,
                    q->draw_state_off + sizeof(struct lgpu_draw_state),
                    &ext, sizeof(ext));
      s->params[LGPU_PARAM_FS_CONST_BASE_W] = (uint32_t)ext.const_off;
    }
    if (ds->reserved[2] & LGPU_M5_DS_RT) {
      // M5: the v5 ext stacks after the M3 const ext (milestone
      // order). Publish the FS SSBO bases (param words 52+) and
      // the TLAS handle (param word 4 + as_slot, a device
      // address like every other memory base).
      const uint64_t ext5_off = q->draw_state_off +
          sizeof(struct lgpu_draw_state) +
          ((ds->reserved[2] & LGPU_M3_DS_CONST)
               ? sizeof(struct lgpu_draw_state3_ext) : 0);
      lgpu_bus_read(LGPU_BUS_GPU, ext5_off, &s->ds5_store,
                    sizeof(s->ds5_store));
      const struct lgpu_draw_state5_ext *ext5 = &s->ds5_store;
      s->ds5 = ext5;
      for (unsigned b = 0; b < 8; b++)
        if (ext5->ssbo_off[b])
          s->params[LGPU_PARAM_FS_SSBO_BASE_W + b] =
              (uint32_t)ext5->ssbo_off[b];
      s->params[4 + ext5->as_slot] = (uint32_t)ext5->tlas_off;
      if (ext5->cbuf1_off)
        s->params[LGPU_PARAM_FS_CONST_BASE_W + 1] =
            (uint32_t)ext5->cbuf1_off;
    }
    float *pos = (float *)&s->params[LGPU_PARAM_FS_POS_W];
    for (int i = 0; i < 6; i++) pos[i] = q->pos_a0[i];
    s->csr.stage = 1;
    s->csr.facing = q->facing;
    for (unsigned i = 0; i < 32; i++) {
      const unsigned dx = (i & 1) + ((i & 4) >> 1);
      const unsigned dy = ((i & 2) >> 1) + ((i & 8) >> 2);
      s->csr.pix_x[i] = q->stamp_x + dx;
      s->csr.pix_y[i] = q->stamp_y + dy;
      w->interp_pix_x[i] = s->csr.pix_x[i];
      w->interp_pix_y[i] = s->csr.pix_y[i];
      w->x[i][10] = LGPU_SH_PARAM_GUEST_BASE;
      w->x[i][2] = LGPU_SH_STACK_GUEST_BASE +
                   (uint32_t)(i + 1) * STACK_PER_LANE;
    }
    w->initial_mask = 0xFFFF;
    w->initial_dead = (~q->mask) & 0xFFFF;
    w->csr_read = sh_csr_read;
    w->csr_opaque = &s->csr;
    w->local_param_addr = LGPU_SH_PARAM_GUEST_BASE;
    w->local_param_host = (const uint8_t *)s->params;
    w->local_param_size = sizeof(s->params);
    w->interp_a0 = s->q.coef_a0;
    w->interp_dadx = s->q.coef_dadx;
    w->interp_dady = s->q.coef_dady;
    w->interp_channels = s->b->interp_channels;
    w->interp_w_a0 = q->w_a0;
    w->interp_w_dadx = q->w_dadx;
    w->interp_w_dady = q->w_dady;
    w->tex_op = sh3_tex_op;
    w->tex_opaque = s;
    w->trace_op = sh5_trace_op;
    w->trace_opaque = s;
    // The warp state's tex_img_table / tex_samp_table fields are
    // sim-shim residue: the block interpreter never dereferences
    // them (descriptors are resolved by the TEX block from the
    // handles in the request), so they stay NULL under bus v2 —
    // there is no table pointer to hand out.
  }
}

// Commit one finished slot (in arrival order — the caller checks).
static void sh3_commit(struct sh3_slot *s) {
  // A warp that wrote no color has no fragment to post: at M2
  // every FS warp wrote RT 0, but M3's deferred kill can retire
  // a warp whose rtwrite was suppressed for every lane (and a
  // tex-only directed warp may not rtwrite at all). Posting the
  // zeroed rt_color would paint black over the stamp; BE2's
  // mask test cannot distinguish it from a real black fragment.
  if (s->q.stage == LGPU_SH_FS && s->w.rt_written[0])
    be2_post_frag(&s->q, &s->w, s->q.pos_a0, s->ds->depth_mode);
  stat_inc(LGPU_STAT_REQ);
  if (s->q.stage == LGPU_SH_FS) stat_inc(LGPU_STAT_ITEMS);
  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, s->q.seq);
  s->state = SH3_FREE;
  sched_commit_order++;
}

// One scheduler pass: install responses, launch into free slots,
// run one slice per runnable warp, commit finished warps in
// arrival order. Returns 1 while any v2 state exists (the caller
// then skips the v1 path, as the M2 loop prioritized v2).
static int sh3_service(void) {
  int any = 0;
  int progress = 0;
  if (sh3_collect_responses()) progress = 1;
  for (unsigned i = 0; i < LGPU_SH3_SLOTS; i++)
    if (slots[i].state != SH3_FREE) any = 1;
  // Launch: v2 graphics input arrives on the VS_DISPATCH2 and
  // FS_STAMP2 tunnels; one pop-any over the pair (fabric
  // round-robin; the try form — the scheduler cannot block with
  // warps resident).
  for (;;) {
    struct sh3_slot *free_slot = NULL;
    for (unsigned i = 0; i < LGPU_SH3_SLOTS; i++)
      if (slots[i].state == SH3_FREE) { free_slot = &slots[i]; break; }
    if (!free_slot) break;
    static const uint32_t in_tunnels[2] = {
      LGPU_TUN_VS_DISPATCH2, LGPU_TUN_FS_STAMP2
    };
    struct lgpu_sh2_req q;
    uint32_t which = 0;
    if (!lgpu_bus_stream_try_pop_any(in_tunnels, 2, &q, &which))
      break;
    struct lgpu_bundle_hdr b;
    lgpu_bus_read(LGPU_BUS_GPU, q.bundle_off, &b, sizeof(b));
    if (b.magic != LGPU_BUNDLE_MAGIC || q.stage > LGPU_SH_FS)
      sh3_hard_error("bad v2 bundle or stage", NULL);
    sh3_launch(free_slot, &q);
    any = 1;
    progress = 1;
  }
  // Slices.
  for (unsigned i = 0; i < LGPU_SH3_SLOTS; i++) {
    struct sh3_slot *s = &slots[i];
    if (s->state != SH3_ACTIVE) continue;
    if (s->parked && !s->wake) continue;
    // Interleave evidence: this slice runs while another resident
    // warp is parked on tex.
    for (unsigned j = 0; j < LGPU_SH3_SLOTS; j++)
      if (j != i && slots[j].state == SH3_ACTIVE && slots[j].parked) {
        stat_inc(14);
        break;
      }
    for (unsigned j = 0; j < LGPU_SH3_SLOTS; j++)
      if (j != i && slots[j].state == SH3_ACTIVE && slots[j].parked &&
          slots[j].w.trace_out > 0) {
        m5_stat_inc(offsetof(struct lgpu_m5_stat, slices_while_parked));
        break;
      }
    const unsigned words = s->q.stage == LGPU_SH_VS ? s->b->vs_words
                                                    : s->b->fs_words;
    // Bus window exception (ii): interpreter fetch pointer.
    const uint32_t *prog = (const uint32_t *)lgpu_bus_window(
        LGPU_BUS_GPU,
        s->q.bundle_off + (s->q.stage == LGPU_SH_VS ? s->b->vs_off
                                                    : s->b->fs_off),
        (uint64_t)words * 4);
    int rc = lp_lgpu_warp_run_slice(&s->w, prog, words);
    stat_inc(13);
    progress = 1;
    s->wake = 0;
    if (rc == LP_LGPU_RUN_DONE) {
      s->parked = 0;
      s->state = SH3_DONE;
      stat_inc(LGPU_STAT_WARPS);
    } else if (rc == LP_LGPU_RUN_TEXWAIT) {
      s->parked = 1;
      switch (s->w.exec_park_cause) {
        case LP_LGPU_PARK_SCORE:
          stat_inc(9);
          // A scoreboard park on a warp with trace queries
          // outstanding counts as a trace park (the pend bits are
          // shared; the M5 workloads never mix tex and trace in
          // one warp, so the attribution is exact there).
          if (s->w.trace_out > 0)
            m5_stat_inc(offsetof(struct lgpu_m5_stat, trace_parks));
          break;
        case LP_LGPU_PARK_DRAIN: stat_inc(11); break;
        case LP_LGPU_PARK_FULL:  stat_inc(12); break;
        default: break;
      }
    } else if (rc == LP_LGPU_RUN_YIELD) {
      // Slice quantum expired: resume on the next scheduler pass.
      s->parked = 0;
      s->wake = 1;
    } else if (rc == LP_LGPU_RUN_BARRIER) {
      // bar.wg in a one-warp dispatch is released by construction
      // (the workgroup is this warp); the slice API returns it as
      // a suspension, so simply resume on the next pass — the
      // M2 lp_lgpu_warp_run behavior for VS/FS launches.
      s->parked = 0;
      s->wake = 1;
    } else {
      LGPU_LOG(SH, "lgpu_sh: %s fault pc=%u word=0x%08x (stamp %u,%u)\n",
              s->q.stage == LGPU_SH_VS ? "VS2" : "FS2",
              s->w.fault_pc, s->w.fault_word, s->q.stamp_x, s->q.stamp_y);
      sh3_hard_error("v2 warp fault", s);
    }
  }
  // Commit in arrival order.
  for (;;) {
    struct sh3_slot *s = NULL;
    for (unsigned i = 0; i < LGPU_SH3_SLOTS; i++)
      if (slots[i].state == SH3_DONE && slots[i].order == sched_commit_order)
        s = &slots[i];
    if (!s) break;
    sh3_commit(s);
    progress = 1;
  }
  if (any && !progress) usleep(50);
  return any;
}


// ------------------------------------------------------------ M4: CS path
static uint64_t sh4_ring_off;
static uint64_t sh4_slots_base;

// Per-warp CS CSR provider state (the sim CS shim's file, S4):
// tid per lane, uniform wgid/wgsize/gridsize, warpid, slmsize.
struct sh4_csr {
  uint32_t tid[32][3];
  uint32_t wgid[3];
  uint32_t wgsize[3];
  uint32_t gridsize[3];
  uint32_t warpid;
  uint32_t slmsize;
};

static bool sh4_csr_read(void *opaque, unsigned lane, uint32_t c,
                         uint64_t *v) {
  const struct sh4_csr *s = opaque;
  switch (c) {
    case LGPU_CSR_LANEID:     *v = lane; return true;
    case LGPU_CSR_TID_X:      *v = s->tid[lane][0]; return true;
    case LGPU_CSR_TID_Y:      *v = s->tid[lane][1]; return true;
    case LGPU_CSR_TID_Z:      *v = s->tid[lane][2]; return true;
    case LGPU_CSR_WGID_X:     *v = s->wgid[0]; return true;
    case LGPU_CSR_WGID_Y:     *v = s->wgid[1]; return true;
    case LGPU_CSR_WGID_Z:     *v = s->wgid[2]; return true;
    case LGPU_CSR_WGSIZE_X:   *v = s->wgsize[0]; return true;
    case LGPU_CSR_WGSIZE_Y:   *v = s->wgsize[1]; return true;
    case LGPU_CSR_WGSIZE_Z:   *v = s->wgsize[2]; return true;
    case LGPU_CSR_GRIDSIZE_X: *v = s->gridsize[0]; return true;
    case LGPU_CSR_GRIDSIZE_Y: *v = s->gridsize[1]; return true;
    case LGPU_CSR_GRIDSIZE_Z: *v = s->gridsize[2]; return true;
    case LGPU_CSR_WARPID:     *v = s->warpid; return true;
    case LGPU_CSR_COREID:     *v = 0; return true;
    case LGPU_CSR_SLICEID:    *v = 0; return true;
    case LGPU_CSR_WARPWIDTH:  *v = 32; return true;
    case LGPU_CSR_STAGE:      *v = 2; return true;  // CS
    case LGPU_CSR_SLMSIZE:    *v = s->slmsize; return true;
    default: return false;
  }
}

static struct lp_lgpu_warp_state cs_warps[LGPU_M4_MAX_WG_WARPS];
static struct sh4_csr cs_csrs[LGPU_M4_MAX_WG_WARPS];
static uint8_t *cs_stack_arena;  // MAX_WARPS x 32 lanes x stack
/* The workgroup SLM is core-local under bus v2: the interpreter
 * reaches it only through the SLM aperture (w->slm), and no other
 * block or process reads the GPU-space region it replaces
 * (LGPU_GPU_OFF_CS_SLM), so the aperture is backed by this local
 * buffer, zeroed at launch like the region was. */
static uint8_t cs_slm[LGPU_M4_SLM_MAX];

static void sh4_hard_error(const char *what, uint32_t seq) {
  (void)what; (void)seq;  // used by LGPU_ERR; cast for LGPU_NO_LOG
  LGPU_ERR("lgpu_sh: HARD ERROR: %s (CS seq %u)\n", what, seq);
  stat_inc(LGPU_STAT_ERR);
  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, 0xDEAD);
  exit(1);
}

// Run one CS workgroup (one Q4_SH request) to completion.
static void sh4_run_workgroup(const struct lgpu_sh4_req *q) {
  struct lgpu_cs_desc drec;
  lgpu_bus_read(LGPU_BUS_GPU, q->desc_off, &drec, sizeof(drec));
  const struct lgpu_cs_desc *d = &drec;
  if (d->magic != LGPU_CS_DESC_MAGIC)
    sh4_hard_error("bad cs desc magic", q->seq);
  struct lgpu_bundle4_hdr brec;
  lgpu_bus_read(LGPU_BUS_GPU, d->bundle_off, &brec, sizeof(brec));
  const struct lgpu_bundle4_hdr *b = &brec;
  if (b->magic != LGPU_BUNDLE4_MAGIC)
    sh4_hard_error("bad bundle4 magic", q->seq);
  // Bus window exception (ii): interpreter fetch pointer.
  const uint32_t *prog = (const uint32_t *)lgpu_bus_window(
      LGPU_BUS_GPU, d->bundle_off + b->cs_off,
      (uint64_t)b->cs_words * 4);
  const uint32_t n_inv = d->wg[0] * d->wg[1] * d->wg[2];
  if (n_inv == 0 || n_inv > LGPU_M4_MAX_WG_INV)
    sh4_hard_error("workgroup size out of range", q->seq);
  if (d->shared_size > LGPU_M4_SLM_MAX)
    sh4_hard_error("shared size out of range", q->seq);
  const uint32_t n_warps = (n_inv + 31) / 32;

  // Descriptor heap (launch state, in GPU space): the
  // lp_jit_buffer shape per SSBO binding, bases in GPU-offset
  // form — the kernel dereferences it through param qword 33
  // exactly as in the sim (S4).
  uint64_t heap[64];
  for (uint32_t i = 0; i < 32; i++) {
    if (i < d->n_ssbo) {
      heap[2 * i] = d->ssbo[i].buf_off;
      heap[2 * i + 1] = d->ssbo[i].num_elements;
    } else {
      heap[2 * i] = 0;
      heap[2 * i + 1] = 0;
    }
  }
  lgpu_bus_write(LGPU_BUS_GPU, LGPU_GPU_OFF_CS_HEAP, heap, sizeof(heap));
  // S9 CS param block (32-bit words, Landing 1 re-pack): SSBO
  // base VAs at [0,32), const bases at [32,48), handle area at
  // [48,84) per the 2026-12-07 section 9 amendment (zeroed here;
  // the block CS kernels issue no tex). Word 32 = the push
  // constants, read in place from the desc record; word 33 =
  // the descriptor heap.
  static uint32_t params[LGPU_PARAM_CS_WORDS];
  memset(params, 0, sizeof(params));
  for (uint32_t i = 0; i < d->n_ssbo && i < 32; i++)
    params[i] = (uint32_t)d->ssbo[i].buf_off;
  if (d->reserved0 & LGPU_M5_DESC_PUSH_EXT) {
    // M5: the push bytes live in GPU space (the BVH build kernels'
    // argument blocks exceed the 16-byte inline push); the desc's
    // reserved[0..1] carry their GPU offset (lgpu_m5.h).
    uint64_t poff;
    memcpy(&poff, d->reserved, sizeof(poff));
    params[32] = (uint32_t)poff;
  } else {
    params[32] = (uint32_t)(q->desc_off +
                            offsetof(struct lgpu_cs_desc, push));
  }
  params[33] = (uint32_t)LGPU_GPU_OFF_CS_HEAP;
  lgpu_bus_fence();

  // SLM: the workgroup's aperture backing, zeroed at launch.
  if (d->shared_size) memset(cs_slm, 0, d->shared_size);

  uint32_t arrivals[LGPU_M4_MAX_WG_WARPS];
  for (uint32_t wi = 0; wi < n_warps; wi++) {
    struct lp_lgpu_warp_state *w = &cs_warps[wi];
    struct sh4_csr *c = &cs_csrs[wi];
    memset(w, 0, sizeof(*w));
    memset(c, 0, sizeof(*c));
    arrivals[wi] = 0;
    const uint32_t first = wi * 32;
    const uint32_t lanes = n_inv - first < 32 ? n_inv - first : 32;
    c->wgid[0] = q->wgid[0]; c->wgid[1] = q->wgid[1]; c->wgid[2] = q->wgid[2];
    c->wgsize[0] = d->wg[0]; c->wgsize[1] = d->wg[1]; c->wgsize[2] = d->wg[2];
    c->gridsize[0] = d->grid[0]; c->gridsize[1] = d->grid[1];
    c->gridsize[2] = d->grid[2];
    c->warpid = wi;
    c->slmsize = d->shared_size;
    w->initial_mask = lanes == 32 ? 0xFFFFFFFFu : ((1u << lanes) - 1);
    w->initial_dead = 0;
    w->slm = cs_slm;
    w->slm_size = d->shared_size;
    // Kernel arguments are offset-form (M5); the interpreter
    // reaches them through the bus. Param block + stack arena are
    // core-local launch state (local windows).
    w->local_param_addr = LGPU_SH_PARAM_GUEST_BASE;
    w->local_param_host = (const uint8_t *)params;
    w->local_param_size = sizeof(params);
    w->local_stack_addr = LGPU_SH_STACK_GUEST_BASE;
    w->local_stack_host = cs_stack_arena;
    w->local_stack_size = (size_t)LGPU_M4_MAX_WG_WARPS * 32 *
                          LGPU_M4_CS_STACK_PER_LANE;
    w->stack_gpu_base = LGPU_SH_STACK_GUEST_BASE +
                        (uint32_t)wi * 32 * LGPU_M4_CS_STACK_PER_LANE;
    w->stack_stride = LGPU_M4_CS_STACK_PER_LANE;
    w->stack_lanes = 32;
    w->csr_read = sh4_csr_read;
    w->csr_opaque = c;
    // tex_op stays NULL: a tex send in a CS warp faults (the sim
    // gate kernels issue none; tex in compute is not in the
    // translator's exercised set at M4).
    for (uint32_t l = 0; l < lanes; l++) {
      const uint32_t idx = first + l;
      c->tid[l][0] = idx % d->wg[0];
      c->tid[l][1] = (idx / d->wg[0]) % d->wg[1];
      c->tid[l][2] = idx / (d->wg[0] * d->wg[1]);
      w->x[l][10] = LGPU_SH_PARAM_GUEST_BASE;      // a0
      w->x[l][11] = q->wg_linear;                  // a1
      w->x[l][2] = LGPU_SH_STACK_GUEST_BASE +
          (uint32_t)((wi * 32 + l) + 1) * LGPU_M4_CS_STACK_PER_LANE;  // sp
    }
  }

  // Cooperative generation scheduler (the S4 protocol, verbatim
  // in structure): a warp runs only when its arrival count equals
  // the current generation; the generation releases once every
  // live warp has arrived at it or finished. A pass with no slice
  // run and no release while warps remain is a barrier mismatch
  // (bar.wg under non-uniform control flow) — a hard error here,
  // where the sim abandoned the workgroup.
  uint32_t released = 0, n_done = 0;
  while (n_done < n_warps) {
    int progress = 0;
    for (uint32_t wi = 0; wi < n_warps; wi++) {
      struct lp_lgpu_warp_state *w = &cs_warps[wi];
      if (w->exec_done || arrivals[wi] != released) continue;
      int rc = lp_lgpu_warp_run_slice(w, prog, b->cs_words);
      cs_stat_inc(offsetof(struct lgpu_cs_stat, slices));
      progress = 1;
      if (rc == LP_LGPU_RUN_YIELD) {
        // Slice quantum expired (e.g. spinning on a device-scope
        // counter): no arrival; sibling warps get their slices in
        // this rotation and this warp resumes next pass.
      } else if (rc == LP_LGPU_RUN_BARRIER) {
        arrivals[wi]++;
      } else if (rc == LP_LGPU_RUN_DONE) {
        n_done++;
      } else if (rc == LP_LGPU_RUN_TEXWAIT) {
        LGPU_LOG(SH, "lgpu_sh: CS warp parked on tex (no TEX in CS)\n");
        sh4_hard_error("CS warp tex park", q->seq);
      } else {
        LGPU_LOG(SH, "lgpu_sh: CS fault pc=%u word=0x%08x (wg %u,%u,%u)\n",
                w->fault_pc, w->fault_word,
                q->wgid[0], q->wgid[1], q->wgid[2]);
        sh4_hard_error("CS warp fault", q->seq);
      }
    }
    if (n_done == n_warps) break;
    int can_release = 1;
    for (uint32_t wi = 0; wi < n_warps; wi++)
      if (!cs_warps[wi].exec_done && arrivals[wi] < released + 1)
        can_release = 0;
    if (can_release) {
      released++;
      cs_stat_inc(offsetof(struct lgpu_cs_stat, barriers));
      progress = 1;
    }
    if (!progress) {
      LGPU_LOG(SH, "lgpu_sh: CS barrier mismatch (wg %u,%u,%u): "
              "%u of %u warps unfinished at generation %u\n",
              q->wgid[0], q->wgid[1], q->wgid[2],
              n_warps - n_done, n_warps, released);
      sh4_hard_error("CS barrier mismatch", q->seq);
    }
  }
  cs_stat_add(offsetof(struct lgpu_cs_stat, warps), n_warps);
  stat_add(LGPU_STAT_WARPS, n_warps);
  lgpu_bus_fence();
  cs_stat_inc(offsetof(struct lgpu_cs_stat, wg_done));   // the firmware's drain counter: last
  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, q->seq);
}

// One CS service step: run one queued workgroup, if any. Returns
// 1 when a workgroup ran (the caller then skips the v1 path, as
// with the v2 scheduler).
static int sh4_service(void) {
  uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
      sh4_ring_off + offsetof(struct lgpu_ring_hdr, tail));
  uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
      sh4_ring_off + offsetof(struct lgpu_ring_hdr, head));
  if (tail == head) return 0;
  uint32_t n_entries = lgpu_bus_rd32(LGPU_BUS_GPU,
      sh4_ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
  struct lgpu_sh4_req q;
  lgpu_bus_read(LGPU_BUS_GPU,
                sh4_slots_base + (uint64_t)(tail % n_entries) * sizeof(q),
                &q, sizeof(q));
  lgpu_bus_fence();
  lgpu_bus_wr32(LGPU_BUS_GPU,
                sh4_ring_off + offsetof(struct lgpu_ring_hdr, tail),
                tail + 1);
  if (q.type != LGPU_SH4_CS_WG) sh4_hard_error("bad sh4 type", q.seq);
  sh4_run_workgroup(&q);
  return 1;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_sh <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_bus_watch_set_self(LGPU_BLK_SH);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_SH;
  stack_base = aligned_alloc(16, 32 * (size_t)STACK_PER_LANE);
  if (!stack_base) { LGPU_PERROR("stack"); return 1; }
  cs_stack_arena = aligned_alloc(16, (size_t)LGPU_M4_MAX_WG_WARPS * 32 *
                                 LGPU_M4_CS_STACK_PER_LANE);
  if (!cs_stack_arena) { LGPU_PERROR("cs stack"); return 1; }
  cs_stat_off = LGPU_GPU_OFF_CS_STAT;
  for (unsigned i = 0; i < LGPU_SH3_SLOTS; i++) {
    slots[i].stack = aligned_alloc(16, 32 * (size_t)STACK_PER_LANE);
    if (!slots[i].stack) { LGPU_PERROR("stack"); return 1; }
    slots[i].state = SH3_FREE;
  }

  sh4_ring_off = LGPU_GPU_OFF_Q4_SH;
  sh4_slots_base = sh4_ring_off + sizeof(struct lgpu_ring_hdr);
  m5_stat_off = LGPU_GPU_OFF_M5STAT;

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, 1);
  LGPU_LOG(SH, "lgpu_sh: ready\n");

  for (;;) {
    if (sh3_service()) continue;
    if (sh4_service()) continue;
    // v1 graphics input: the VS_DISPATCH1 / FS_STAMP1 tunnels,
    // one pop-any over the pair (try form — this loop multiplexes
    // the v2 scheduler and the CS service above).
    static const uint32_t in1_tunnels[2] = {
      LGPU_TUN_VS_DISPATCH1, LGPU_TUN_FS_STAMP1
    };
    struct lgpu_sh_req q;
    uint32_t which = 0;
    if (!lgpu_bus_stream_try_pop_any(in1_tunnels, 2, &q, &which)) {
      // Nothing anywhere this pass: the loop's sleep is the
      // fabric watch on the Q4_SH compute-input head (stage 2)
      // — a firmware compute post trips it through the Spike
      // hook; graphics tunnel arrivals are picked up at the
      // backstop at the latest, the same two-path discipline
      // as BE's loop.
      lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_SH_Q4SH));
      continue;
    }
    struct lgpu_bundle_hdr brec;
    lgpu_bus_read(LGPU_BUS_GPU, q.bundle_off, &brec, sizeof(brec));
    const struct lgpu_bundle_hdr *b = &brec;
    if (b->magic != LGPU_BUNDLE_MAGIC || b->uses_textures) {
      LGPU_ERR("lgpu_sh: HARD ERROR: bad bundle or textures at M1\n");
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, 0xDEAD);
      return 1;
    }
    int rc = (q.stage == LGPU_SH_VS) ? run_vs(&q, b) : run_fs(&q, b);
    if (rc != 0) {
      LGPU_ERR("lgpu_sh: HARD ERROR: warp fault (stage %u)\n", q.stage);
      stat_inc(LGPU_STAT_ERR);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, 0xDEAD);
      return 1;
    }
    stat_inc(LGPU_STAT_REQ);
    if (q.stage == LGPU_SH_FS) stat_inc(LGPU_STAT_ITEMS);
    lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, q.seq);
  }
  return 0;
}
