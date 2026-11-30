// lgpu_mem5.c — MEM (allocator / placement), M5 form.
//
// MEM5 owns the rtquery milestone's placement and the SW half of
// the AS build (the RT partition finding: AS BUILD IS SOFTWARE —
// LBVH kernels as SH-C compute, host encode/flatten here):
//
//   stage    Build the 12 CS desc records (3 builds x leaf /
//            morton / lbvh_main / lbvh_generate_ir) with push-ext
//            argument blocks (40..72 B, GPU-resident in SCRATCH5),
//            the per-build vk_ir_header + zeroed scratch images,
//            and place EVERYTHING through Copy Engine jobs:
//            build inputs (verts / instances), scratch, descs,
//            bundle3 (VS/FS), bundle5 (kernels), the FS constant
//            regions (push constants + the cbuf1 descriptor-set
//            buffer + the verts SSBO), the draw state (+M3 const
//            ext +M5 RT ext), the arena2 header, and the BUILD
//            command stream (12 DISPATCH + END). Writes
//            lgpu_alloc5 for SUBMISSION5. The draw stream follows
//            in `encode`, once the builds have run — the encode
//            is host work between the two submissions.
//   encode   Read the three builds' IR scratch back through the
//            Copy Engine, run the re-homed lvp_encode_as per
//            build (host encode/flatten, Lavapipe's own code
//            transcribed; instance bvh_ptr is already the block
//            form — a GPU offset — from FE5's instance array),
//            place the finished AS images into the AS5 slots,
//            build the DRAW stream (graphics packets + END) and
//            rewrite lgpu_alloc5 for the second submission.
//
// MEM maps host space + the register page only (self-audited,
// G1); every byte crosses spaces inside a logged DMA job,
// requested as LGPU_REQ_MEM.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m5.h"
#include "invert_mat4x4.inc"

static uint8_t *host_sp;
static volatile uint32_t *regs;
static struct lgpu_dma_header *dma_ring;
static struct lgpu_dma_job *dma_jobs;
static uint32_t dma_seq = 0;

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

static uint32_t dma_submit(struct lgpu_dma_job *job) {
  job->seq = ++dma_seq;
  job->status = LGPU_JOB_PENDING;
  uint32_t head = dma_ring->head;
  dma_jobs[head % LGPU_DMA_N] = *job;
  __sync_synchronize();
  dma_ring->head = head + 1;
  regs[LGPU_REG_DMA_DOORBELL / 4] = job->seq;
  struct lgpu_dma_job *slot = &dma_jobs[head % LGPU_DMA_N];
  for (int i = 0; i < 60000; i++) {
    if (slot->status != LGPU_JOB_PENDING) return slot->status;
    usleep(500);
  }
  fprintf(stderr, "lgpu_mem5: DMA job %u timed out\n", job->seq);
  exit(1);
}

static void place(uint64_t host_off, uint64_t gpu_off, uint64_t len,
                  const char *what) {
  struct lgpu_dma_job job;
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_COPY;
  job.src_space = LGPU_SPACE_HOST;
  job.dst_space = LGPU_SPACE_GPU;
  job.src_off = host_off;
  job.dst_off = gpu_off;
  job.len = len;
  job.requester = LGPU_REQ_MEM;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_mem5: placement of %s failed\n", what);
    exit(1);
  }
  printf("mem5: placed %s: host 0x%llx -> gpu 0x%llx (%llu bytes) via DMA\n",
         what, (unsigned long long)host_off,
         (unsigned long long)gpu_off, (unsigned long long)len);
}

static void fetch(uint64_t gpu_off, uint64_t host_off, uint64_t len,
                  const char *what) {
  struct lgpu_dma_job job;
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_COPY;
  job.src_space = LGPU_SPACE_GPU;
  job.dst_space = LGPU_SPACE_HOST;
  job.src_off = gpu_off;
  job.dst_off = host_off;
  job.len = len;
  job.requester = LGPU_REQ_MEM;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_mem5: readback of %s failed\n", what);
    exit(1);
  }
  printf("mem5: read back %s: gpu 0x%llx -> host 0x%llx (%llu bytes)\n",
         what, (unsigned long long)gpu_off,
         (unsigned long long)host_off, (unsigned long long)len);
}

// ---------------------------------------------------------- layout
// SCRATCH5 sub-areas (GPU offsets), per build b:
//   scratch image  SCRATCH5 + b*0x1000          (<= 4 KiB)
//   input data     SCRATCH5 + 0x8000 + b*0x1000 (<= 4 KiB)
//   push blocks    SCRATCH5 + 0x10000 + (b*4+stage)*256
#define SCR5_SCRATCH(b) (LGPU_GPU_OFF_SCRATCH5 + (uint64_t)(b) * 0x1000ull)
#define SCR5_INPUT(b)   (LGPU_GPU_OFF_SCRATCH5 + 0x8000ull + (uint64_t)(b) * 0x1000ull)
#define SCR5_PUSH(b, s) (LGPU_GPU_OFF_SCRATCH5 + 0x10000ull + \
                         ((uint64_t)(b) * 4 + (s)) * 256ull)
#define CONST5_PUSH  (LGPU_GPU_OFF_CONST3 + 0)     // 64 B push block
#define CONST5_CBUF1 (LGPU_GPU_OFF_CONST3 + 256)   // descriptor set buf
#define CONST5_VERTS (LGPU_GPU_OFF_CONST3 + 512)   // 27 floats SSBO

// build_state_init sub-offsets for build b (see FE5's size math).
struct build_layout {
  uint32_t header, sort0, sort1, sort_internal, ir, internal_nodes;
  uint32_t internal_count, ir_leaf_size;
};
static struct build_layout layout_of(const struct lgpu_build5 *bd) {
  struct build_layout L;
  uint32_t leaf = bd->leaf_count;
  L.internal_count = leaf > 2 ? leaf - 1 : 1;
  L.ir_leaf_size = bd->geom_type == 0 ? 68 : 96;
  L.header = 0;
  L.sort0 = 108;
  L.sort1 = L.sort0 + leaf * 8;
  L.sort_internal = L.sort1 + leaf * 8;
  uint32_t si = L.internal_count * 16;
  if (si < 8) si = 8;
  L.ir = L.sort_internal + si;
  L.internal_nodes = L.ir + L.ir_leaf_size * leaf;
  return L;
}

static void audit_self(void) {
  FILE *f = fopen("/proc/self/maps", "r");
  char line[512];
  int bad = 0;
  while (fgets(line, sizeof(line), f))
    if (strstr(line, "gpu_space")) bad = 1;
  fclose(f);
  if (bad) { fprintf(stderr, "AUDIT FAIL: mem5 maps GPU space\n"); exit(1); }
  printf("audit: mem5 process has no GPU-space mapping\n");
}

static void write_alloc5(uint64_t cmd_off, uint32_t cmd_len,
                         uint32_t n_items) {
  uint32_t s0 = regs[LGPU_REG_DMA_STATUS / 4];
  struct lgpu_alloc5 *a5 = (struct lgpu_alloc5 *)(host_sp + LGPU_HOST_OFF_ALLOC5);
  memset(a5, 0, sizeof(*a5));
  a5->cmd_off = cmd_off;
  a5->cmd_len = cmd_len;
  a5->watermark = s0 + 1;  // + the submission's own CT_POST
  a5->n_items = n_items;
  a5->n_migrate = 0;
  __sync_synchronize();
  printf("mem5: alloc5: cmd gpu 0x%llx (%u bytes), watermark=%u "
         "(DMA status %u + CT_POST), items=%u\n",
         (unsigned long long)cmd_off, cmd_len, a5->watermark, s0, n_items);
}

// ------------------------------------------------------------ stage
static int do_stage(void) {
  const struct lgpu_scene5 *sc =
      (const struct lgpu_scene5 *)(host_sp + LGPU_HOST_OFF_SCENE5);
  const struct lgpu_bundle_hdr *b3 =
      (const struct lgpu_bundle_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE3);
  if (sc->magic != LGPU_SCENE5_MAGIC || b3->magic != LGPU_BUNDLE_MAGIC) {
    fprintf(stderr, "lgpu_mem5: scene5/bundle3 missing\n");
    return 1;
  }
  uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE5 + 0x8000;
  uint32_t soff = 0;

  // ---- per-build scratch images (vk_ir_header + zeros).
  uint64_t scratch_host[3];
  for (int b = 0; b < 3; b++) {
    const struct lgpu_build5 *bd = &sc->builds[b];
    uint8_t *img = stage + soff;
    scratch_host[b] = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
    memset(img, 0, bd->scratch_bytes);
    uint32_t *h = (uint32_t *)img;
    for (int i = 0; i < 3; i++) {
      h[i] = 0x7fffffffu;        // min_bounds (emulated float max)
      h[3 + i] = 0x80000000u;    // max_bounds (emulated float min)
    }
    h[9] = 1;                    // dispatch_size_y
    h[10] = 1;                   // dispatch_size_z
    // sync_data at word 11: task_counts = {INVALID, INVALID},
    // current_phase_end_counter = INVALID (word 11+5 = 16).
    h[11] = 0xFFFFFFFFu;
    h[12] = 0xFFFFFFFFu;
    h[16] = 0xFFFFFFFFu;
    soff += (bd->scratch_bytes + 255) & ~255u;
  }

  // ---- push-ext argument blocks + CS descs.
  struct lgpu_cs_desc *descs =
      (struct lgpu_cs_desc *)(stage + soff);
  const uint64_t descs_host = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
  soff += 12 * sizeof(struct lgpu_cs_desc);
  uint8_t *pushblk = stage + soff;
  const uint64_t pushblk_host = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
  soff += 12 * 256;
  memset(descs, 0, 12 * sizeof(*descs));
  for (int b = 0; b < 3; b++) {
    const struct lgpu_build5 *bd = &sc->builds[b];
    struct build_layout L = layout_of(bd);
    const uint64_t scr = SCR5_SCRATCH(b);
    const uint64_t inp = SCR5_INPUT(b);
    for (int st = 0; st < 4; st++) {
      struct lgpu_cs_desc *d = &descs[b * 4 + st];
      uint8_t *pb = pushblk + (b * 4 + st) * 256;
      memset(pb, 0, 256);
      d->magic = LGPU_CS_DESC_MAGIC;
      d->version = LGPU_FORMAT_VERSION;
      d->bundle_off = LGPU_GPU_OFF_BUNDLE5 + (uint64_t)st * LGPU_BUNDLE5_STRIDE;
      d->reserved0 = LGPU_M5_DESC_PUSH_EXT;
      uint64_t poff = SCR5_PUSH(b, st);
      memcpy(d->reserved, &poff, 8);
      d->reserved[2] = 72;
      d->n_ssbo = 0;
      if (st == LGPU_M5_KERNEL_LEAF) {
        // vk_cmd_dispatch_unaligned(leaf_count): full workgroups
        // of 8 plus ONE remainder workgroup of leaf_count % 8
        // invocations (lvp_execute.c handle_dispatch_unaligned).
        // This scene's counts are all < 8, so the dispatch is the
        // remainder workgroup alone; larger counts would need a
        // grid-base convention the pinned desc does not carry
        // (M6 carry-in) -- fail loudly rather than mis-build.
        if (bd->leaf_count >= 8) {
          fprintf(stderr, "lgpu_mem5: leaf_count %u >= 8 needs the "
                  "unaligned grid-base form (M6 carry-in)\n",
                  bd->leaf_count);
          return 1;
        }
        d->grid[0] = 1; d->grid[1] = 1; d->grid[2] = 1;
        d->wg[0] = bd->leaf_count; d->wg[1] = 1; d->wg[2] = 1;
        d->push_bytes = 72;
        uint64_t *a = (uint64_t *)pb;
        a[0] = scr + L.ir;        // bvh
        a[1] = scr + L.header;    // header
        a[2] = scr + L.sort0;     // ids
        // geom_data (48 B at +24): data, indices, transform,
        // geometry_id, geometry_type, first_id, stride,
        // vertex_format, index_format
        a[3] = inp;               // data
        a[4] = 0;                 // indices
        a[5] = 0;                 // transform
        uint32_t *g = (uint32_t *)(pb + 48);
        g[0] = bd->geom_type == 0 ? (1u << 31) : 0; // geometry_id,
                                                    // packed with
                                                    // the OPAQUE
                                                    // flag bit
        g[1] = bd->geom_type;                       // geometry_type
        g[2] = 0;                                   // first_id
        g[3] = bd->stride;                          // stride
        g[4] = bd->geom_type == 0 ? 106u : 0u;      // vertex_format
        g[5] = 1000165000u;                         // index_format = VK_INDEX_TYPE_NONE_KHR
      } else if (st == LGPU_M5_KERNEL_MORTON) {
        d->grid[0] = 1; d->grid[1] = 1; d->grid[2] = 1;
        d->wg[0] = 512; d->wg[1] = 1; d->wg[2] = 1;
        d->shared_size = sc->kernel_shared[st];
        d->push_bytes = 48;
        uint64_t *a = (uint64_t *)pb;
        a[0] = scr + L.ir;             // bvh
        a[1] = scr + L.header;         // header
        a[2] = scr + L.sort0;          // ids_even
        a[3] = scr + L.sort1;          // ids_odd
        a[4] = scr + L.sort_internal;  // counts
        uint32_t *lc = (uint32_t *)(pb + 40);
        *lc = bd->leaf_count;
      } else if (st == LGPU_M5_KERNEL_MAIN) {
        if (L.internal_count >= 8) {
          fprintf(stderr, "lgpu_mem5: internal_count %u >= 8 needs "
                  "the unaligned grid-base form (M6 carry-in)\n",
                  L.internal_count);
          return 1;
        }
        d->grid[0] = 1; d->grid[1] = 1; d->grid[2] = 1;
        d->wg[0] = L.internal_count; d->wg[1] = 1; d->wg[2] = 1;
        d->push_bytes = 40;
        uint64_t *a = (uint64_t *)pb;
        a[0] = scr + L.ir;             // bvh
        a[1] = scr + L.sort1;          // src_ids (passes=1 -> sort[1])
        a[2] = scr + L.sort_internal;  // node_info (aliased region)
        a[3] = scr + L.header;         // header
        uint32_t *ib = (uint32_t *)(pb + 32);
        *ib = L.internal_nodes - L.ir; // internal_node_base
      } else {
        if (L.internal_count >= 8) {
          fprintf(stderr, "lgpu_mem5: internal_count %u >= 8 needs "
                  "the unaligned grid-base form (M6 carry-in)\n",
                  L.internal_count);
          return 1;
        }
        d->grid[0] = 1; d->grid[1] = 1; d->grid[2] = 1;
        d->wg[0] = L.internal_count; d->wg[1] = 1; d->wg[2] = 1;
        d->push_bytes = 40;
        uint64_t *a = (uint64_t *)pb;
        a[0] = scr + L.ir;             // bvh
        a[1] = scr + L.sort_internal;  // node_info
        a[2] = scr + L.header;         // header
        uint32_t *ib = (uint32_t *)(pb + 24);  // generate_ir_args
        *ib = L.internal_nodes - L.ir;         // base is at +24
      }
    }
  }

  // ---- FS constant regions: push block + cbuf1 + verts SSBO.
  uint8_t *creg = stage + soff;
  const uint64_t creg_host = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
  soff += 1024;
  memset(creg, 0, 1024);
  memcpy(creg + 0, sc->push, 64);
  {
    uint64_t tlas = LGPU_GPU_OFF_AS5 + LGPU_AS5_SLOT_TLAS * LGPU_AS5_SLOT_SIZE;
    memcpy(creg + 256, &tlas, 8);
    uint64_t vb = CONST5_VERTS, n = sc->verts_ssbo_floats;
    memcpy(creg + 256 + 8, &vb, 8);
    memcpy(creg + 256 + 16, &n, 8);
    // The SSBO payload: tri verts [0..8] then quad verts [9..26],
    // from FE5's staged build inputs (same arrays).
    const struct lgpu_build5 *b0 = &sc->builds[0], *b1 = &sc->builds[1];
    memcpy(creg + 512, host_sp + b0->data_host_off, 36);
    memcpy(creg + 512 + 36, host_sp + b1->data_host_off, 72);
  }

  // ---- draw state (+ M3 ext + M5 ext) and arena header.
  uint8_t *drec = stage + soff;
  const uint64_t drec_host = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
  const uint32_t ds_stride = sizeof(struct lgpu_draw_state) +
                             sizeof(struct lgpu_draw_state3_ext) +
                             sizeof(struct lgpu_draw_state5_ext);
  soff += ds_stride;
  {
    struct lgpu_draw_state *ds = (struct lgpu_draw_state *)drec;
    struct lgpu_draw_state3_ext *e3 =
        (struct lgpu_draw_state3_ext *)(drec + sizeof(*ds));
    struct lgpu_draw_state5_ext *e5 =
        (struct lgpu_draw_state5_ext *)(drec + sizeof(*ds) + sizeof(*e3));
    memset(drec, 0, ds_stride);
    ds->img_table_off = LGPU_GPU_OFF_IMGTAB;
    ds->samp_table_off = LGPU_GPU_OFF_SAMPTAB;
    ds->scissor[0] = 0; ds->scissor[1] = 0;
    ds->scissor[2] = LGPU_FB_W; ds->scissor[3] = LGPU_FB_H;
    ds->depth_mode = 0;
    uint64_t boff = LGPU_GPU_OFF_BUNDLE3;
    memcpy(&ds->reserved[0], &boff, 8);
    ds->reserved[2] = LGPU_M3_DS_CONST | LGPU_M5_DS_RT;
    e3->const_off = CONST5_PUSH;
    e3->const_bytes = 64;
    // AS slot ordinal: the AS record's index in the bundle trailer.
    int as_slot = -1;
    if (b3->reserved[0] > 0) {
      const struct lgpu_tex_slot_rec *recs =
          (const struct lgpu_tex_slot_rec *)((const uint8_t *)b3 +
                                             b3->reserved[1]);
      for (uint32_t i = 0; i < b3->reserved[0]; i++)
        if (recs[i].kind == LGPU_SLOT_KIND_AS) as_slot = (int)i;
    }
    if (as_slot < 0) {
      fprintf(stderr, "lgpu_mem5: bundle has no AS slot record\n");
      return 1;
    }
    e5->tlas_off = LGPU_GPU_OFF_AS5 + LGPU_AS5_SLOT_TLAS * LGPU_AS5_SLOT_SIZE;
    e5->as_slot = (uint32_t)as_slot;
    e5->n_ssbo = 2;
    e5->ssbo_off[1] = CONST5_VERTS;
    e5->cbuf1_off = CONST5_CBUF1;
  }
  uint8_t *ahdr = stage + soff;
  const uint64_t ahdr_host = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
  soff += sizeof(struct lgpu_arena2_hdr);
  memset(ahdr, 0, sizeof(struct lgpu_arena2_hdr));
  ((struct lgpu_arena2_hdr *)ahdr)->magic = LGPU_ARENA2_MAGIC;

  // ---- build command stream for build 0: 4 DISPATCH + END.
  // The builds are submitted ONE AS AT A TIME with MEM5's encode
  // interleaved (lvp's own order): the TLAS leaf kernel reads
  // each referenced BLAS's bounds from its ENCODED header
  // (leaf.h build_instance reads reference + BVH_BOUNDS_OFFSET),
  // so a BLAS must be encoded and placed before the TLAS build
  // dispatches run. encode(b) chains the next build's stream.
  struct lgpu_packet *pkts = (struct lgpu_packet *)(stage + soff);
  const uint64_t pkts_host = LGPU_HOST_OFF_STAGE5 + 0x8000 + soff;
  int np = 0;
  for (int i = 0; i < 4; i++) {
    pkts[np].opcode = LGPU_PKT4_DISPATCH;
    pkts[np].a = LGPU_GPU_OFF_CS_DESC + (uint64_t)i * LGPU_CS_DESC_STRIDE;
    pkts[np].b = 0; pkts[np].c = 0;
    np++;
  }
  pkts[np].opcode = LGPU_PKT_END; pkts[np].a = pkts[np].b = pkts[np].c = 0;
  np++;
  const uint32_t cmd_len = (uint32_t)np * sizeof(struct lgpu_packet);
  soff += cmd_len;
  __sync_synchronize();

  // ---- placement (all through the Copy Engine).
  uint32_t bundle_len = b3->fs_off + b3->fs_words * 4;
  if (b3->reserved[0] > 0) {
    uint32_t rec_end = b3->reserved[1] + b3->reserved[0] * 16;
    if (rec_end > bundle_len) bundle_len = rec_end;
  }
  place(LGPU_HOST_OFF_BUNDLE3, LGPU_GPU_OFF_BUNDLE3, bundle_len,
        "shader bundle (BUNDLE3)");
  for (int k = 0; k < 4; k++) {
    const struct lgpu_bundle4_hdr *h =
        (const struct lgpu_bundle4_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE5 +
                                           (uint64_t)k * LGPU_BUNDLE5_STRIDE);
    if (h->magic != LGPU_BUNDLE4_MAGIC) {
      fprintf(stderr, "lgpu_mem5: bundle5 slot %d missing\n", k);
      return 1;
    }
    char what[64];
    snprintf(what, sizeof(what), "bundle5 kernel slot %d", k);
    place(LGPU_HOST_OFF_BUNDLE5 + (uint64_t)k * LGPU_BUNDLE5_STRIDE,
          LGPU_GPU_OFF_BUNDLE5 + (uint64_t)k * LGPU_BUNDLE5_STRIDE,
          h->cs_off + (uint64_t)h->cs_words * 4, what);
  }
  for (int b = 0; b < 3; b++) {
    char what[64];
    snprintf(what, sizeof(what), "build %d input data", b);
    place(sc->builds[b].data_host_off, SCR5_INPUT(b),
          sc->builds[b].data_bytes, what);
    snprintf(what, sizeof(what), "build %d scratch image", b);
    place(scratch_host[b], SCR5_SCRATCH(b), sc->builds[b].scratch_bytes,
          what);
    snprintf(what, sizeof(what), "build %d push blocks", b);
    place(pushblk_host + (uint64_t)b * 4 * 256, SCR5_PUSH(b, 0), 4 * 256,
          what);
  }
  place(descs_host, LGPU_GPU_OFF_CS_DESC, 12 * LGPU_CS_DESC_STRIDE,
        "CS desc records (12)");
  place(creg_host, LGPU_GPU_OFF_CONST3, 1024, "FS constant regions");
  place(drec_host, LGPU_GPU_OFF_DSTATE, ds_stride, "draw state (+exts)");
  place(ahdr_host, LGPU_GPU_OFF_ARENA2, sizeof(struct lgpu_arena2_hdr),
        "arena2 header");
  place(pkts_host, LGPU_GPU_OFF_CMDBUF, cmd_len, "build command stream");

  write_alloc5(LGPU_GPU_OFF_CMDBUF, cmd_len, 4);
  return 0;
}

// ----------------------------------------------------------- encode
// Re-homed from lvp_acceleration_structure.c (Mesa, MIT): the
// encode half of lvp_encode_as for the triangle/instance geometry
// types (the scene's only types), with the block-form address
// convention (instance bvh_ptr already a GPU offset in the IR).
static uint32_t align_npot56(uint32_t v) { return (v + 55) / 56 * 56; }

static uint32_t pack_sbt(uint32_t sbt_offset, uint32_t flags_byte) {
  uint32_t ret = sbt_offset;
  if (flags_byte & 0x1) ret |= LGPU_INST_FORCE_OPAQUE;
  if (!(flags_byte & 0x2)) ret |= LGPU_INST_NO_FORCE_NOT_OPAQUE;
  if (flags_byte & 0x4) ret |= LGPU_INST_CULL_DISABLE;
  if (flags_byte & 0x8) ret |= LGPU_INST_FLIP_FACING;
  return ret;
}

static void encode_as(const uint8_t *ir_scratch, uint32_t geom_type,
                      uint32_t leaf_count, uint8_t *output) {
  const uint32_t ir_leaf_size = geom_type == 0 ? 68 : 96;
  const uint32_t out_leaf_size = geom_type == 0 ? 48 : 120;
  const uint32_t *ir_header = (const uint32_t *)ir_scratch;
  const uint32_t ir_internal = ir_header[8];
  const uint32_t active = ir_header[6];
  // ir_offset within the scratch image: layout_of must agree.
  uint32_t sort_internal = 108 + leaf_count * 16;
  uint32_t si = ir_internal * 16; if (si < 8) si = 8;
  uint32_t ir_off = sort_internal + si;
  const uint8_t *ir_bvh = ir_scratch + ir_off;
  const uint32_t root_offset = leaf_count * ir_leaf_size;
  const uint8_t *ir_boxes = ir_bvh + root_offset;

  struct lgpu_bvh_header *oh = (struct lgpu_bvh_header *)output;
  memset(output, 0, 40);
  memcpy(oh->bounds_min, ir_boxes + (ir_internal - 1) * 40, 24);
  oh->instance_count = geom_type == 2 ? leaf_count : 0;
  oh->leaf_nodes_offset = 40 + ir_internal * 56;
  uint32_t nodes_size = align_npot56(ir_internal * 56 +
                                     leaf_count * out_leaf_size);
  oh->compacted_size = 40 + nodes_size;
  oh->serialization_size = 56 + 8 * oh->instance_count + oh->compacted_size;

  for (uint32_t i = 0; i < active; i++) {
    const uint8_t *ir_leaf = ir_bvh + i * ir_leaf_size;
    uint8_t *out_leaf = output + oh->leaf_nodes_offset + i * out_leaf_size;
    if (geom_type == 0) {
      // IR triangle: aabb(24) coords(36) id(60) flags(64)
      memcpy(out_leaf, ir_leaf + 24, 36);
      memcpy(out_leaf + 40, ir_leaf + 60, 4);
      memcpy(out_leaf + 44, ir_leaf + 64, 4);
    } else {
      // IR instance: aabb(24) base_ptr(24) custom(32) sbt(36)
      // otw(40..88) instance_id(88) root_flags(92)
      uint64_t base_ptr;
      memcpy(&base_ptr, ir_leaf + 24, 8);
      memcpy(out_leaf, &base_ptr, 8);
      memcpy(out_leaf + 8, ir_leaf + 32, 4);
      uint32_t ir_sbt;
      memcpy(&ir_sbt, ir_leaf + 36, 4);
      uint32_t packed = pack_sbt(ir_sbt & 0xFFFFFF, ir_sbt >> 24);
      memcpy(out_leaf + 12, &packed, 4);
      memcpy(out_leaf + 72, ir_leaf + 40, 48);  // otw
      memcpy(out_leaf + 68, ir_leaf + 88, 4);   // instance_id
      float transform[16], inv[16];
      memcpy(transform, ir_leaf + 40, 48);
      transform[12] = transform[13] = transform[14] = 0.0f;
      transform[15] = 1.0f;
      if (!util_invert_mat4x4(inv, transform)) {
        fprintf(stderr, "lgpu_mem5: instance transform not invertible\n");
        exit(1);
      }
      memcpy(out_leaf + 16, inv, 48);           // wto
    }
  }

  uint32_t *node_depth = calloc(ir_internal, sizeof(uint32_t));
  uint32_t max_depth = 0;
  for (uint32_t i = 0; i < ir_internal; i++) {
    const uint8_t *ir_box = ir_boxes + (ir_internal - i - 1) * 40;
    uint8_t *out_box = output + 40 + i * 56;
    const uint32_t *children = (const uint32_t *)(ir_box + 24);
    for (int c = 0; c < 2; c++) {
      uint32_t child = children[c];
      float *bmin = (float *)(out_box + c * 24);
      float *bmax = (float *)(out_box + c * 24 + 12);
      uint32_t *out_child = (uint32_t *)(out_box + 48 + c * 4);
      if (child == 0xFFFFFFFFu) {
        for (int k = 0; k < 3; k++) { bmin[k] = NAN; bmax[k] = NAN; }
        *out_child = 0xFFFFFFFFu;
        continue;
      }
      uint32_t child_off = child & ~3u;
      const float *caabb = (const float *)(ir_bvh + child_off);
      for (int k = 0; k < 3; k++) {
        float mn = caabb[k], mx = caabb[3 + k];
        bmin[k] = mn - fmaxf(fabsf(mn), 1.0f) * 1.1920929e-07f;
        bmax[k] = mx + fmaxf(fabsf(mx), 1.0f) * 1.1920929e-07f;
      }
      if (child_off < root_offset) {
        *out_child = oh->leaf_nodes_offset +
                     (child_off / ir_leaf_size) * out_leaf_size +
                     (geom_type == 0 ? LGPU_BVH_NODE_TRIANGLE
                                     : LGPU_BVH_NODE_INSTANCE);
      } else {
        uint32_t src_index = (child_off - root_offset) / 40;
        uint32_t dst_index = ir_internal - src_index - 1;
        *out_child = 40 + dst_index * 56 + LGPU_BVH_NODE_INTERNAL;
        node_depth[dst_index] = node_depth[i] + 1;
        if (node_depth[dst_index] > max_depth)
          max_depth = node_depth[dst_index];
      }
    }
  }
  uint32_t limit = geom_type == 2 ? 24 : 29;
  if (max_depth >= limit) {
    fprintf(stderr, "lgpu_mem5: BVH depth %u needs flatten (outside "
            "M5 scene scope)\n", max_depth);
    exit(1);
  }
  free(node_depth);
}

static int do_encode(const struct lgpu_scene5 *sc, int b) {
  // Read back build b's scratch image, encode it, place it.
  {
    char what[64];
    snprintf(what, sizeof(what), "build %d IR scratch", b);
    fetch(SCR5_SCRATCH(b), LGPU_HOST_OFF_ASOUT5 + 0x30000 + b * 0x1000,
          sc->builds[b].scratch_bytes, what);
  }
  {
    const struct lgpu_build5 *bd = &sc->builds[b];
    const uint8_t *ir = host_sp + LGPU_HOST_OFF_ASOUT5 + 0x30000 + b * 0x1000;
    uint8_t *out = host_sp + LGPU_HOST_OFF_ASOUT5 + b * LGPU_AS5_SLOT_SIZE;
    memset(out, 0, LGPU_AS5_SLOT_SIZE);
    encode_as(ir, bd->geom_type, bd->leaf_count, out);
    const struct lgpu_bvh_header *oh = (const struct lgpu_bvh_header *)out;
    printf("mem5: encoded AS slot %d: compacted %u bytes, %u leaves, "
           "%u instances\n", b, oh->compacted_size, bd->leaf_count,
           oh->instance_count);
    __sync_synchronize();
    char what[64];
    snprintf(what, sizeof(what), "AS slot %d (encoded BVH)", b);
    place(LGPU_HOST_OFF_ASOUT5 + (uint64_t)b * LGPU_AS5_SLOT_SIZE,
          LGPU_GPU_OFF_AS5 + (uint64_t)b * LGPU_AS5_SLOT_SIZE,
          oh->compacted_size, what);
  }
  if (b < 2) {
    // Chain the next build's stream (its 4 DISPATCH packets).
    uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE5 + 0x8000;
    struct lgpu_packet *pkts = (struct lgpu_packet *)stage;
    int np = 0;
    for (int i = 0; i < 4; i++) {
      pkts[np].opcode = LGPU_PKT4_DISPATCH;
      pkts[np].a = LGPU_GPU_OFF_CS_DESC +
                   (uint64_t)((b + 1) * 4 + i) * LGPU_CS_DESC_STRIDE;
      pkts[np].b = 0; pkts[np].c = 0;
      np++;
    }
    pkts[np].opcode = LGPU_PKT_END; pkts[np].a = pkts[np].b = pkts[np].c = 0;
    np++;
    const uint32_t cmd_len = (uint32_t)np * sizeof(struct lgpu_packet);
    __sync_synchronize();
    char what[64];
    snprintf(what, sizeof(what), "build %d command stream", b + 1);
    place(LGPU_HOST_OFF_STAGE5 + 0x8000, LGPU_GPU_OFF_CMDBUF, cmd_len,
          what);
    write_alloc5(LGPU_GPU_OFF_CMDBUF, cmd_len, 4);
    return 0;
  }

  // Draw stream: graphics packets + END.
  uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE5 + 0x8000;
  struct lgpu_packet *pkts = (struct lgpu_packet *)stage;
  int np = 0;
  struct lgpu_packet *p;
  p = &pkts[np++]; p->opcode = LGPU_PKT_SET_BUNDLE; p->a = LGPU_GPU_OFF_BUNDLE3; p->b = p->c = 0;
  p = &pkts[np++]; p->opcode = LGPU_PKT_SET_VBUF; p->a = p->b = p->c = 0;
  p = &pkts[np++]; p->opcode = LGPU_PKT2_SET_ELEMS; p->a = p->b = p->c = 0;
  p = &pkts[np++]; p->opcode = LGPU_PKT_SET_VIEWPORT;
  {
    float vals[6] = { 400.0f, 300.0f, 0.5f, 400.0f, 300.0f, 0.5f };
    uint32_t *fa = (uint32_t *)&p->a, *fb = (uint32_t *)&p->b,
             *fc = (uint32_t *)&p->c;
    memcpy(&fa[0], &vals[0], 4); memcpy(&fa[1], &vals[1], 4);
    memcpy(&fb[0], &vals[2], 4); memcpy(&fb[1], &vals[3], 4);
    memcpy(&fc[0], &vals[4], 4); memcpy(&fc[1], &vals[5], 4);
  }
  p = &pkts[np++]; p->opcode = LGPU_PKT2_SET_PASS; p->a = 0; p->b = p->c = 0;
  p = &pkts[np++]; p->opcode = LGPU_PKT_CLEAR;
  {
    uint32_t *fa = (uint32_t *)&p->a, *fb = (uint32_t *)&p->b;
    memcpy(&fa[0], &sc->clear[0], 4); memcpy(&fa[1], &sc->clear[1], 4);
    memcpy(&fb[0], &sc->clear[2], 4); memcpy(&fb[1], &sc->clear[3], 4);
    p->c = 0;
  }
  p = &pkts[np++]; p->opcode = LGPU_PKT2_SET_DRAWSTATE; p->a = LGPU_GPU_OFF_DSTATE; p->b = p->c = 0;
  p = &pkts[np++]; p->opcode = LGPU_PKT2_DRAW; p->a = 3; p->b = 0; p->c = 0;
  p = &pkts[np++]; p->opcode = LGPU_PKT_END; p->a = p->b = p->c = 0;
  const uint32_t cmd_len = (uint32_t)np * sizeof(struct lgpu_packet);
  __sync_synchronize();
  place(LGPU_HOST_OFF_STAGE5 + 0x8000, LGPU_GPU_OFF_CMDBUF, cmd_len,
        "draw command stream");
  write_alloc5(LGPU_GPU_OFF_CMDBUF, cmd_len, 1);
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "usage: lgpu_mem5 <host_space> <regfile> "
            "<stage|encode [build_idx]>\n");
    return 2;
  }
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  audit_self();
  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));
  const struct lgpu_scene5 *sc =
      (const struct lgpu_scene5 *)(host_sp + LGPU_HOST_OFF_SCENE5);
  if (sc->magic != LGPU_SCENE5_MAGIC) {
    fprintf(stderr, "lgpu_mem5: scene5 missing (run fe5 first)\n");
    return 1;
  }
  if (strcmp(argv[3], "stage") == 0) return do_stage();
  if (strcmp(argv[3], "encode") == 0) {
    if (argc != 5) {
      fprintf(stderr, "lgpu_mem5: encode needs a build index\n");
      return 2;
    }
    int b = atoi(argv[4]);
    if (b < 0 || b > 2) {
      fprintf(stderr, "lgpu_mem5: bad build index %d\n", b);
      return 2;
    }
    return do_encode(sc, b);
  }
  fprintf(stderr, "lgpu_mem5: unknown mode %s\n", argv[3]);
  return 2;
}
