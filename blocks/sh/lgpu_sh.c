// lgpu_sh.c — the SH block (Xe Vector Engines), M1 form.
//
// The execution engine is the sim phase's C warp interpreter,
// extracted VERBATIM from the Mesa fork (lp_lgpu_interp.c/.h, fork
// lgpu-sim tip bea0d31) — see the extraction inventory in the M1
// report. This file is the block shell around it: it consumes
// lgpu_sh_req work from the Q_SH ring in GPU space and re-homes
// every llvmpipe coupling the sim shims provided:
//
//   seam (sim form)                -> M1 block form
//   param block from lp_jit structs -> built here from the bundle +
//                                      the fragment record (S9 layout,
//                                      pos coefficients at qword 68)
//   tex via in-process callback     -> NO callback installed: a tex
//                                      send faults the warp and the
//                                      block raises a HARD ERROR
//                                      (TEX does not exist at M1)
//   SLM = thread_data->shared       -> slmsize = 0, no SLM at M1
//   interp coefficients from the    -> carried in the fragment record
//     rasterizer's JIT arrays          (RAST/INTERP output, plan S5)
//   memory = identity host pointers -> GPU-space backing store: the
//                                      interpreter's addresses are the
//                                      block's mmap of GPU space, and
//                                      launch pointers are translated
//                                      from GPU offsets at dispatch
//   CSR file from shim structs      -> block-local provider below
//
// Outputs leave only as pinned formats: VS writes the S9 output-slot
// array in GPU space; FS results become lgpu_be_req FRAG records on
// the Q_BE ring.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m1.h"
#include "lp_lgpu_interp.h"
#include "lgpu_enc.h"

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

// Per-lane interpreter stacks (host-local launch state, as in the
// sim shims: 256 KiB per lane covers the S5-demoted SSA frames).
#define STACK_PER_LANE (256 * 1024)
static uint8_t *stack_base;

// ------------------------------------------------------------ CSR file
struct sh_csr {
  uint32_t pix_x[32], pix_y[32];
  uint32_t vertex_id[32];
  uint32_t facing;
  uint32_t stage;
};
static struct sh_csr csr;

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
    case LGPU_CSR_WARPWIDTH: *v = 32; return true;
    case LGPU_CSR_STAGE:     *v = s->stage; return true;
    case LGPU_CSR_SLMSIZE:   *v = 0; return true;
    default:
      if (c >= 0x8C0 && c <= 0x8CF) { *v = 0; return true; }
      return false;
  }
}

// Tex: NOT INSTALLED. The interpreter faults any tex send when
// tex_op is NULL, and run_warp turns that into a hard block error.
// This is deliberate (task/plan): a tex send at M1 is a hard error,
// not a stub.

// ------------------------------------------------------------ BE output
static struct lgpu_ring_hdr *be_ring;
static struct lgpu_be_req *be_slots;

static void be_post_frag(const struct lgpu_sh_req *q,
                         const struct lp_lgpu_warp_state *w) {
  uint32_t head = be_ring->head;
  struct lgpu_be_req *r = &be_slots[head % be_ring->n_entries];
  memset(r, 0, sizeof(*r));
  r->type = LGPU_BE_FRAG;
  r->tile_id = q->tile_id;
  r->stamp_x = q->stamp_x;
  r->stamp_y = q->stamp_y;
  r->mask = q->mask;
  for (unsigned l = 0; l < 16; l++)
    for (unsigned c = 0; c < 4; c++) {
      float f = w->rt_color[0][l][c];
      memcpy(&r->colors[l][c], &f, 4);
    }
  __sync_synchronize();
  be_ring->head = head + 1;
  regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_BE) / 4] = head + 1;
}

// ------------------------------------------------------------ warp runs
static int run_vs(const struct lgpu_sh_req *q,
                  const struct lgpu_bundle_hdr *b) {
  const uint32_t *prog = (const uint32_t *)(GPU(q->bundle_off) + b->vs_off);
  static const float zero_params[16] = {0};
  struct lp_lgpu_warp_state w;
  memset(&w, 0, sizeof(w));
  memset(&csr, 0, sizeof(csr));
  csr.stage = 0;
  for (uint32_t i = 0; i < q->count; i++) {
    csr.vertex_id[i] = i;
    w.x[i][10] = (uint64_t)(uintptr_t)zero_params;          // a0
    w.x[i][11] = (uint64_t)(uintptr_t)(GPU(q->in_off) + (size_t)i * 32);   // a1
    w.x[i][12] = (uint64_t)(uintptr_t)(GPU(q->out_off) + (size_t)i * 32);  // a2
    w.x[i][13] = 16;                                        // a3
    w.x[i][2] = (uint64_t)(uintptr_t)(stack_base + (size_t)(i + 1) * STACK_PER_LANE);
  }
  w.initial_mask = q->count == 32 ? 0xFFFFFFFFu : ((1u << q->count) - 1);
  w.csr_read = sh_csr_read;
  w.csr_opaque = &csr;
  int rc = lp_lgpu_warp_run(&w, prog, b->vs_words);
  if (rc != 0)
    fprintf(stderr, "lgpu_sh: VS fault pc=%u word=0x%08x\n",
            w.fault_pc, w.fault_word);
  STAT(LGPU_STAT_WARPS)++;
  return rc;
}

static int run_fs(const struct lgpu_sh_req *q,
                  const struct lgpu_bundle_hdr *b) {
  const uint32_t *prog = (const uint32_t *)(GPU(q->bundle_off) + b->fs_off);
  // S9 param block (80 qwords): zeroed const bases (the triangle FS
  // reads none), position z/w plane coefficients at qword 68.
  static uint64_t params[80];
  memset(params, 0, sizeof(params));
  float *pos = (float *)&params[LGPU_PARAM_FS_POS_QW];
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
    w.x[i][10] = (uint64_t)(uintptr_t)params;
    w.x[i][2] = (uint64_t)(uintptr_t)(stack_base + (size_t)(i + 1) * STACK_PER_LANE);
  }
  w.initial_mask = 0xFFFF;
  w.initial_dead = (~q->mask) & 0xFFFF;
  w.csr_read = sh_csr_read;
  w.csr_opaque = &csr;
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
    fprintf(stderr, "lgpu_sh: FS fault pc=%u word=0x%08x (stamp %u,%u)\n",
            w.fault_pc, w.fault_word, q->stamp_x, q->stamp_y);
    return rc;
  }
  STAT(LGPU_STAT_WARPS)++;
  if (q->stamp_x == LGPU_SHDBG_X && q->stamp_y == LGPU_SHDBG_Y) {
    struct lgpu_shdbg *d = (struct lgpu_shdbg *)GPU(LGPU_GPU_OFF_SHDBG);
    d->stamp_x = q->stamp_x;
    d->stamp_y = q->stamp_y;
    d->mask = q->mask;
    for (unsigned l = 0; l < 16; l++)
      for (unsigned c = 0; c < 4; c++) {
        float f = w.rt_color[0][l][c];
        memcpy(&d->rt_bits[l][c], &f, 4);
      }
    __sync_synchronize();
    d->magic = LGPU_SHDBG_MAGIC;
  }
  be_post_frag(q, &w);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_sh <gpu_space> <regfile>\n");
    return 2;
  }
  gpu_sp = map_file(argv[1], LGPU_GPU_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  stats = (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS +
                                   128 * LGPU_BLK_SH);
  stack_base = aligned_alloc(16, 32 * (size_t)STACK_PER_LANE);
  if (!stack_base) { perror("stack"); return 1; }

  struct lgpu_ring_hdr *ring = (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_Q_SH);
  struct lgpu_sh_req *slots =
      (struct lgpu_sh_req *)(GPU(LGPU_GPU_OFF_Q_SH) + sizeof(*ring));
  be_ring = (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_Q_BE);
  be_slots = (struct lgpu_be_req *)(GPU(LGPU_GPU_OFF_Q_BE) + sizeof(*be_ring));

  regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4) / 4] = 1;
  fprintf(stderr, "lgpu_sh: ready\n");

  for (;;) {
    uint32_t tail = ring->tail;
    if (tail == ring->head) { usleep(100); continue; }
    struct lgpu_sh_req q = slots[tail % ring->n_entries];
    __sync_synchronize();
    ring->tail = tail + 1;
    const struct lgpu_bundle_hdr *b =
        (const struct lgpu_bundle_hdr *)GPU(q.bundle_off);
    if (b->magic != LGPU_BUNDLE_MAGIC || b->uses_textures) {
      fprintf(stderr, "lgpu_sh: HARD ERROR: bad bundle or textures at M1\n");
      STAT(LGPU_STAT_ERR)++;
      regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4) / 4] = 0xDEAD;
      return 1;
    }
    int rc = (q.stage == LGPU_SH_VS) ? run_vs(&q, b) : run_fs(&q, b);
    if (rc != 0) {
      fprintf(stderr, "lgpu_sh: HARD ERROR: warp fault (stage %u)\n", q.stage);
      STAT(LGPU_STAT_ERR)++;
      regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4) / 4] = 0xDEAD;
      return 1;
    }
    STAT(LGPU_STAT_REQ)++;
    if (q.stage == LGPU_SH_FS) STAT(LGPU_STAT_ITEMS)++;
    regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4) / 4] = q.seq;
  }
  return 0;
}
