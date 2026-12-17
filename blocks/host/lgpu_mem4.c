// lgpu_mem4.c — MEM (allocator / page tables), M4 form.
//
// MEM4 owns placement for the compute path (G2 policy): bulk
// data starts in host space and migrates to GPU space inside
// Copy Engine jobs; control structures are placed in GPU space
// and fetched in place by their consumers. Maps host space +
// register page ONLY (self-audited, G1) — every byte it places
// crosses in a logged DMA job, requested as LGPU_REQ_MEM.
//
// Modes:
//   stage pure    Build the CS desc records (struct lgpu_cs_desc)
//                 from FE4's scene4; place them, the bundle4
//                 kernel images, and the final pure compute
//                 stream (FE4's DISPATCH templates resolved +
//                 END) into GPU space. Write lgpu_alloc4 with the
//                 DMA watermark: the LGPU_REG_DMA_STATUS value
//                 EXEC must observe before the first DISPATCH —
//                 (status at end of staging) + 1 (the submission's
//                 own CT_POST) + (migration jobs to come). The
//                 migrations are posted AFTER the submission by
//                 migrate1/migrate2; the firmware is the ordering
//                 authority (firmware.c, M4 section).
//   stage mixed   MEM2's graphics placements verbatim (bundle2,
//                 verts, indices, descriptor tables, draw
//                 states, arena2 header), plus the compute
//                 placements, and ONE mixed stream: the resolved
//                 v2 packet stream with DISPATCH (saxpy) inserted
//                 after the first CLEAR and DISPATCH (reduce)
//                 before END — the D3 interleave exercise, a
//                 single submission at packet granularity.
//   migrate1      Wait until SUBMISSION4 has posted (it sets the
//                 H2G doorbell only after its CT_POST job
//                 completes, so the DMA ring stays
//                 single-producer-at-a-time), then post the input
//                 migration: staging (pattern stream 1) -> GPU
//                 CS_IN, and wait for the job to complete before
//                 returning. FE4 refills the staging area with
//                 stream 2 only after this process exits, so the
//                 completion wait is what orders the refill after
//                 the copy — posting asynchronously here let the
//                 refill tear the in-flight copy (stream 1 up to a
//                 tear point, stream 2 after it, in CS_IN).
//   migrate2      Post the second migration: staging (stream 2)
//                 -> GPU CS_Y, asynchronously. SAXPY only.
//                 Ordering is safe: EXEC cannot finish (and
//                 SUBMISSION4 cannot post again) until the
//                 watermark — which counts this job — is reached.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m4.h"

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
  fprintf(stderr, "lgpu_mem4: DMA job %u timed out\n", job->seq);
  exit(1);
}

// Post without waiting (the migrate2 form only): the job is
// queued in ring order; completion is observed by the firmware
// through LGPU_REG_DMA_STATUS (the watermark), not by MEM4.
// Safe there because the staging area is never refilled after
// migrate2 posts; migrate1's buffer IS refilled, so migrate1
// waits for completion instead (dma_submit).
static void dma_post(struct lgpu_dma_job *job) {
  job->seq = ++dma_seq;
  job->status = LGPU_JOB_PENDING;
  uint32_t head = dma_ring->head;
  dma_jobs[head % LGPU_DMA_N] = *job;
  __sync_synchronize();
  dma_ring->head = head + 1;
  regs[LGPU_REG_DMA_DOORBELL / 4] = job->seq;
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
    fprintf(stderr, "lgpu_mem4: placement of %s failed\n", what);
    exit(1);
  }
  printf("mem4: placed %s: host 0x%llx -> gpu 0x%llx (%llu bytes) via DMA\n",
         what, (unsigned long long)host_off,
         (unsigned long long)gpu_off, (unsigned long long)len);
}

static uint64_t gpu_off_of_buffer(uint32_t buffer_id) {
  switch (buffer_id) {
    case LGPU_CSBUF_IN:  return LGPU_GPU_OFF_CS_IN;
    case LGPU_CSBUF_Y:   return LGPU_GPU_OFF_CS_Y;
    case LGPU_CSBUF_OUT: return LGPU_GPU_OFF_CS_OUT;
    default:
      fprintf(stderr, "mem4: bad cs buffer id %u\n", buffer_id);
      exit(1);
  }
}

// Build the desc records from scene4 into the staging area and
// place them in GPU space.
static void stage_descs(const struct lgpu_scene4 *sc) {
  uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE4;
  for (uint32_t i = 0; i < sc->n_dispatch; i++) {
    const struct lgpu_dispatch4 *dd = &sc->disp[i];
    struct lgpu_cs_desc *d =
        (struct lgpu_cs_desc *)(stage + i * LGPU_CS_DESC_STRIDE);
    memset(d, 0, sizeof(*d));
    d->magic = LGPU_CS_DESC_MAGIC;
    d->version = LGPU_FORMAT_VERSION;
    d->bundle_off = LGPU_GPU_OFF_BUNDLE4 +
                    (uint64_t)dd->kernel * LGPU_BUNDLE4_STRIDE;
    d->grid[0] = dd->grid[0]; d->grid[1] = dd->grid[1];
    d->grid[2] = dd->grid[2];
    d->wg[0] = dd->wg[0]; d->wg[1] = dd->wg[1]; d->wg[2] = dd->wg[2];
    d->shared_size = dd->shared_size;
    d->n_ssbo = dd->n_ssbo;
    d->push_bytes = dd->push_bytes;
    for (uint32_t k = 0; k < dd->n_ssbo; k++) {
      d->ssbo[k].buf_off = gpu_off_of_buffer(dd->ssbo[k].buffer_id);
      d->ssbo[k].num_elements = dd->ssbo[k].num_elements;
    }
    memcpy(d->push, dd->push, sizeof(d->push));
  }
  __sync_synchronize();
  place(LGPU_HOST_OFF_STAGE4, LGPU_GPU_OFF_CS_DESC,
        (uint64_t)sc->n_dispatch * LGPU_CS_DESC_STRIDE,
        "CS desc records");
}

static void stage_bundles4(void) {
  for (uint32_t slot = 0; slot < LGPU_M4_MAX_KERNELS; slot++) {
    const struct lgpu_bundle4_hdr *h =
        (const struct lgpu_bundle4_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE4 +
                                          slot * LGPU_BUNDLE4_STRIDE);
    if (h->magic != LGPU_BUNDLE4_MAGIC) continue;
    uint64_t len = h->cs_off + (uint64_t)h->cs_words * 4;
    char what[64];
    snprintf(what, sizeof(what), "bundle4 kernel slot %u", slot);
    place(LGPU_HOST_OFF_BUNDLE4 + slot * LGPU_BUNDLE4_STRIDE,
          LGPU_GPU_OFF_BUNDLE4 + slot * LGPU_BUNDLE4_STRIDE, len, what);
  }
}

static void place_stream(const struct lgpu_packet *pkts, uint32_t n,
                         const char *what) {
  uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE4 + 0x8000;
  memcpy(stage, pkts, (size_t)n * sizeof(*pkts));
  __sync_synchronize();
  place(LGPU_HOST_OFF_STAGE4 + 0x8000, LGPU_GPU_OFF_CMDBUF,
        (uint64_t)n * sizeof(*pkts), what);
}

static void write_alloc4(const struct lgpu_scene4 *sc, uint32_t n_items,
                         uint32_t stream_bytes) {
  int has_saxpy = 0;
  for (uint32_t i = 0; i < sc->n_dispatch; i++)
    if (sc->disp[i].kernel == 0) has_saxpy = 1;
  uint32_t n_migrate = 1 + (has_saxpy ? 1 : 0);
  uint32_t s0 = regs[LGPU_REG_DMA_STATUS / 4];
  struct lgpu_alloc4 *a4 =
      (struct lgpu_alloc4 *)(host_sp + LGPU_HOST_OFF_ALLOC4);
  memset(a4, 0, sizeof(*a4));
  a4->cmd_off = LGPU_GPU_OFF_CMDBUF;
  a4->cmd_len = stream_bytes;
  a4->watermark = s0 + 1 + n_migrate;
  a4->n_items = n_items;
  a4->n_migrate = n_migrate;
  __sync_synchronize();
  printf("mem4: alloc4: cmd gpu 0x%llx (%u bytes), watermark=%u "
         "(DMA status %u + CT_POST + %u migration(s)), items=%u\n",
         (unsigned long long)a4->cmd_off, stream_bytes, a4->watermark,
         s0, n_migrate, n_items);
}

// MEM2's graphics staging + placements, verbatim in structure:
// descriptor tables, draw states and the arena2 header are built
// in the STAGE2B area and placed; the command stream is NOT
// placed here (stage mixed builds the interleaved stream).
static void stage_graphics(const struct lgpu_scene2 *sc) {
  const struct lgpu_bundle_hdr *b =
      (const struct lgpu_bundle_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE2);
  if (sc->magic != LGPU_SCENE2_MAGIC || b->magic != LGPU_BUNDLE_MAGIC) {
    fprintf(stderr, "lgpu_mem4: scene2/bundle missing\n");
    exit(1);
  }
  uint32_t bundle_len = b->fs_off + b->fs_words * 4;
  if (b->reserved[0] > 0) {
    uint32_t rec_end = b->reserved[1] + b->reserved[0] * 16;
    if (rec_end > bundle_len) bundle_len = rec_end;
  }
  const uint32_t vbuf_len = sc->vertex_count * sc->vertex_stride;
  const uint32_t ibuf_len = sc->index_count * 4;

  uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE2B;
  uint32_t soff = 0;

  const uint32_t n_img = sc->tex_levels;
  struct lgpu_img_desc *imgtab = (struct lgpu_img_desc *)(stage + soff);
  const uint64_t imgtab_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  uint64_t tex_cum = 0;
  for (uint32_t l = 0; l < n_img; l++) {
    uint32_t dim = sc->tex_dim >> l;
    if (dim == 0) dim = 1;
    struct lgpu_img_desc *d = &imgtab[l];
    memset(d, 0, sizeof(*d));
    d->base_va = LGPU_GPU_OFF_TEXIMG + tex_cum;
    d->row_stride = dim * 4;
    d->img_stride = dim * dim * 4;
    d->width = dim;
    d->height = dim;
    d->depth = 1;
    d->format = 1;
    d->target = 2;
    d->tiling = 0;
    d->levels = (uint8_t)n_img;
    tex_cum += (uint64_t)dim * dim * 4;
  }
  soff += n_img * sizeof(struct lgpu_img_desc);

  // Per-entry sample-stride side table (gates item 2, ruled
  // 2026-12-14): one uint32_t per image entry, staged immediately
  // after the descriptor table and placed in GPU space
  // immediately after it (position convention in lgpu_m2.h).
  // This scene's texture is single-sample, so every entry carries
  // 0 -- the value that makes per-sample addressing a no-op.
  uint32_t *imgstride = (uint32_t *)(stage + soff);
  const uint64_t imgstride_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  for (uint32_t l = 0; l < n_img; l++) imgstride[l] = 0;
  soff += n_img * sizeof(uint32_t);

  // Per-entry sparse side table (gates item 3, ruled
  // 2026-12-14): one lgpu_sparse_side record per image entry,
  // staged immediately after the sample-stride side table and
  // placed in GPU space immediately after it (position
  // convention in lgpu_m2.h). Block scenes have no sparse
  // images, so every record is zero -- the dense-entry mark.
  struct lgpu_sparse_side *imgsparse =
      (struct lgpu_sparse_side *)(stage + soff);
  const uint64_t imgsparse_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  for (uint32_t l = 0; l < n_img; l++)
    memset(&imgsparse[l], 0, sizeof(imgsparse[l]));
  soff += n_img * sizeof(struct lgpu_sparse_side);

  // Per-entry samples side table (gates item 7, ruled
  // 2026-12-14): one uint32_t per image entry, staged immediately
  // after the sparse side table and placed in GPU space
  // immediately after it (position convention in lgpu_m2.h).
  // This scene's texture is single-sample, so every entry carries
  // its true count, 1 -- the same scene fact the sample-stride
  // table's 0 above rests on.
  uint32_t *imgsamples = (uint32_t *)(stage + soff);
  const uint64_t imgsamples_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  for (uint32_t l = 0; l < n_img; l++) imgsamples[l] = 1;
  soff += n_img * sizeof(uint32_t);

  struct lgpu_samp_desc *samptab = (struct lgpu_samp_desc *)(stage + soff);
  const uint64_t samptab_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  for (uint32_t i = 0; i < sc->n_samplers; i++) samptab[i] = sc->samplers[i];
  soff += sc->n_samplers * sizeof(struct lgpu_samp_desc);

  const struct lgpu_tex_slot_rec *recs =
      (const struct lgpu_tex_slot_rec *)(host_sp + LGPU_HOST_OFF_BUNDLE2 +
                                         b->reserved[1]);
  struct lgpu_draw_state *dstate = (struct lgpu_draw_state *)(stage + soff);
  const uint64_t dstate_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  for (uint32_t d = 0; d < sc->n_draws; d++) {
    struct lgpu_draw_state *ds = &dstate[d];
    memset(ds, 0, sizeof(*ds));
    ds->img_table_off = LGPU_GPU_OFF_IMGTAB;
    ds->samp_table_off = LGPU_GPU_OFF_SAMPTAB;
    ds->img_table_bytes = n_img * sizeof(struct lgpu_img_desc);
    ds->samp_table_bytes = sc->n_samplers * sizeof(struct lgpu_samp_desc);
    for (uint32_t s = 0; s < b->reserved[0] && s < 8; s++) {
      if (recs[s].kind == 1)
        ds->handles[s] = 0;
      else if (recs[s].kind == 2)
        ds->handles[s] = (uint64_t)sc->draws[d].sampler_idx *
                         sizeof(struct lgpu_samp_desc);
    }
    for (int i = 0; i < 4; i++) ds->scissor[i] = sc->draws[d].scissor[i];
    ds->depth_mode = sc->has_depth
                         ? LGPU_DEPTH_MODE(sc->depth_func, sc->depth_write, 1)
                         : 0;
    uint64_t boff = LGPU_GPU_OFF_BUNDLE;
    memcpy(&ds->reserved[0], &boff, 8);
  }
  soff += sc->n_draws * sizeof(struct lgpu_draw_state);

  struct lgpu_arena2_hdr *ahdr = (struct lgpu_arena2_hdr *)(stage + soff);
  const uint64_t ahdr_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  memset(ahdr, 0, sizeof(*ahdr));
  ahdr->magic = LGPU_ARENA2_MAGIC;
  ahdr->n_prims = 0;
  __sync_synchronize();

  place(LGPU_HOST_OFF_BUNDLE2, LGPU_GPU_OFF_BUNDLE, bundle_len,
        "shader bundle");
  place(sc->verts_off, LGPU_GPU_OFF_VBUF, vbuf_len, "vertex buffer");
  if (ibuf_len) place(sc->idx_off, LGPU_GPU_OFF_IBUF, ibuf_len,
                      "index buffer");
  if (n_img) {
    place(sc->tex_off, LGPU_GPU_OFF_TEXIMG, tex_cum, "texture + mip chain");
    place(imgtab_host_off, LGPU_GPU_OFF_IMGTAB,
          n_img * sizeof(struct lgpu_img_desc), "image descriptor table");
    place(imgstride_host_off,
          LGPU_GPU_OFF_IMGTAB + n_img * sizeof(struct lgpu_img_desc),
          n_img * sizeof(uint32_t), "image sample-stride side table");
    place(imgsparse_host_off,
          LGPU_GPU_OFF_IMGTAB + n_img * sizeof(struct lgpu_img_desc) +
              n_img * sizeof(uint32_t),
          n_img * sizeof(struct lgpu_sparse_side),
          "image sparse side table");
    place(imgsamples_host_off,
          LGPU_GPU_OFF_IMGTAB + n_img * sizeof(struct lgpu_img_desc) +
              n_img * sizeof(uint32_t) +
              n_img * sizeof(struct lgpu_sparse_side),
          n_img * sizeof(uint32_t), "image samples side table");
    place(samptab_host_off, LGPU_GPU_OFF_SAMPTAB,
          sc->n_samplers * sizeof(struct lgpu_samp_desc), "sampler table");
  }
  place(dstate_host_off, LGPU_GPU_OFF_DSTATE,
        sc->n_draws * sizeof(struct lgpu_draw_state),
        "draw state records");
  place(ahdr_host_off, LGPU_GPU_OFF_ARENA2, sizeof(*ahdr),
        "arena2 header");
}

#define MAX_PKTS 24

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "usage: lgpu_mem4 <host_space> <regfile> "
            "<stage pure|stage mixed|migrate1|migrate2>\n");
    return 2;
  }
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  const char *mode = argv[3];

  {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int bad = 0;
    while (fgets(line, sizeof(line), f))
      if (strstr(line, "gpu_space")) bad = 1;
    fclose(f);
    if (bad) { fprintf(stderr, "AUDIT FAIL: mem4 maps GPU space\n"); return 1; }
    printf("audit: mem4 process has no GPU-space mapping\n");
  }

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  if (strcmp(mode, "migrate1") == 0) {
    for (int i = 0; i < 60000; i++) {
      if (regs[LGPU_REG_H2G_DOORBELL / 4] != 0) break;
      if (i == 59999) {
        fprintf(stderr, "mem4 migrate1: H2G doorbell never set\n");
        return 1;
      }
      usleep(500);
    }
    struct lgpu_dma_job job;
    memset(&job, 0, sizeof(job));
    job.op = LGPU_DMA_COPY;
    job.src_space = LGPU_SPACE_HOST;
    job.dst_space = LGPU_SPACE_GPU;
    job.src_off = LGPU_HOST_OFF_CSDATA4;
    job.dst_off = LGPU_GPU_OFF_CS_IN;
    job.len = LGPU_CS_BUF_BYTES;
    job.requester = LGPU_REQ_MEM;
    if (dma_submit(&job) != LGPU_JOB_DONE) {
      fprintf(stderr, "mem4 migrate1: input migration failed\n");
      return 1;
    }
    printf("mem4 migrate1: input migration complete (host 0x%llx -> GPU "
           "CS_IN 0x%llx, %llu bytes)\n",
           (unsigned long long)LGPU_HOST_OFF_CSDATA4,
           (unsigned long long)LGPU_GPU_OFF_CS_IN,
           (unsigned long long)LGPU_CS_BUF_BYTES);
    return 0;
  }
  if (strcmp(mode, "migrate2") == 0) {
    struct lgpu_dma_job job;
    memset(&job, 0, sizeof(job));
    job.op = LGPU_DMA_COPY;
    job.src_space = LGPU_SPACE_HOST;
    job.dst_space = LGPU_SPACE_GPU;
    job.src_off = LGPU_HOST_OFF_CSDATA4;
    job.dst_off = LGPU_GPU_OFF_CS_Y;
    job.len = LGPU_CS_BUF_BYTES;
    job.requester = LGPU_REQ_MEM;
    dma_post(&job);
    printf("mem4 migrate2: Y migration posted (host 0x%llx -> GPU "
           "CS_Y 0x%llx, %llu bytes, async)\n",
           (unsigned long long)LGPU_HOST_OFF_CSDATA4,
           (unsigned long long)LGPU_GPU_OFF_CS_Y,
           (unsigned long long)LGPU_CS_BUF_BYTES);
    return 0;
  }
  if (strcmp(mode, "stage") != 0 || argc < 5) {
    fprintf(stderr, "lgpu_mem4: unknown mode\n");
    return 2;
  }
  const char *kind = argv[4];
  const struct lgpu_scene4 *sc =
      (const struct lgpu_scene4 *)(host_sp + LGPU_HOST_OFF_SCENE4);
  if (sc->magic != LGPU_SCENE4_MAGIC) {
    fprintf(stderr, "mem4: no scene4 (run fe4 first)\n");
    return 1;
  }

  if (strcmp(kind, "pure") == 0) {
    stage_descs(sc);
    stage_bundles4();
    const struct lgpu_pkt_area *pa =
        (const struct lgpu_pkt_area *)(host_sp + LGPU_HOST_OFF_PKTS4);
    const struct lgpu_packet *tpk = (const struct lgpu_packet *)(pa + 1);
    struct lgpu_packet out[64];
    uint32_t n = 0;
    for (uint32_t i = 0; i < pa->n_packets; i++) {
      out[n] = tpk[i];
      if (out[n].opcode == LGPU_PKT4_DISPATCH)
        out[n].a = LGPU_GPU_OFF_CS_DESC + out[n].a * LGPU_CS_DESC_STRIDE;
      n++;
    }
    memset(&out[n], 0, sizeof(out[n]));
    out[n].opcode = LGPU_PKT_END;
    n++;
    place_stream(out, n, "pure compute command stream");
    write_alloc4(sc, sc->n_dispatch, n * (uint32_t)sizeof(*out));
    return 0;
  }

  if (strcmp(kind, "mixed") == 0) {
    const struct lgpu_scene2 *s2 =
        (const struct lgpu_scene2 *)(host_sp + LGPU_HOST_OFF_SCENE2);
    if (s2->magic != LGPU_SCENE2_MAGIC) {
      fprintf(stderr, "mem4: no scene2 (run fe2 first)\n");
      return 1;
    }
    if (sc->n_dispatch != 2 || sc->disp[0].kernel != 0 ||
        sc->disp[1].kernel != 1) {
      fprintf(stderr, "mem4: mixed mode needs scene4 = [saxpy, "
              "reduce] (run fe4 both)\n");
      return 1;
    }
    stage_graphics(s2);
    stage_descs(sc);
    stage_bundles4();
    // Resolve the v2 stream (MEM2's fixup switch), then
    // interleave the DISPATCH packets.
    struct lgpu_pkt_area *pa =
        (struct lgpu_pkt_area *)(host_sp + LGPU_HOST_OFF_PKTS2);
    struct lgpu_packet *pk =
        (struct lgpu_packet *)(host_sp + LGPU_HOST_OFF_PKTS2 + sizeof(*pa));
    struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + MAX_PKTS);
    struct lgpu_packet gfx[64];
    memcpy(gfx, pk, pa->n_packets * sizeof(*gfx));
    for (uint32_t i = 0; i < pa->n_fixups; i++) {
      uint64_t *field = fx[i].field == 0
                            ? &gfx[fx[i].packet_idx].a
                            : fx[i].field == 1 ? &gfx[fx[i].packet_idx].b
                                               : &gfx[fx[i].packet_idx].c;
      switch (fx[i].object) {
        case LGPU_OBJ_BUNDLE: *field = LGPU_GPU_OFF_BUNDLE; break;
        case LGPU_OBJ_VBUF: *field = LGPU_GPU_OFF_VBUF; break;
        case LGPU_OBJ_IBUF: *field = LGPU_GPU_OFF_IBUF; break;
        case LGPU_OBJ_DRAWSTATE:
          *field = LGPU_GPU_OFF_DSTATE +
                   *field * sizeof(struct lgpu_draw_state);
          break;
        default:
          fprintf(stderr, "mem4: unknown fixup object %u\n", fx[i].object);
          return 1;
      }
    }
    struct lgpu_packet out[80];
    uint32_t n = 0;
    int saxpy_in = 0, reduce_in = 0;
    for (uint32_t i = 0; i < pa->n_packets; i++) {
      if (gfx[i].opcode == LGPU_PKT_END && !reduce_in) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].opcode = LGPU_PKT4_DISPATCH;
        out[n].a = LGPU_GPU_OFF_CS_DESC + 1 * LGPU_CS_DESC_STRIDE;
        n++;
        reduce_in = 1;
      }
      out[n++] = gfx[i];
      if (gfx[i].opcode == LGPU_PKT_CLEAR && !saxpy_in) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].opcode = LGPU_PKT4_DISPATCH;
        out[n].a = LGPU_GPU_OFF_CS_DESC + 0 * LGPU_CS_DESC_STRIDE;
        n++;
        saxpy_in = 1;
      }
    }
    if (!saxpy_in || !reduce_in) {
      fprintf(stderr, "mem4: mixed stream insertion failed\n");
      return 1;
    }
    place_stream(out, n, "mixed D3 command stream");
    struct lgpu_alloc2 *al =
        (struct lgpu_alloc2 *)(host_sp + LGPU_HOST_OFF_ALLOC2);
    memset(al, 0, sizeof(*al));
    al->bundle_off = LGPU_GPU_OFF_BUNDLE;
    al->vbuf_off = LGPU_GPU_OFF_VBUF;
    al->ibuf_off = LGPU_GPU_OFF_IBUF;
    al->cmd_off = LGPU_GPU_OFF_CMDBUF;
    al->cmd_len = n * (uint32_t)sizeof(*out);
    __sync_synchronize();
    write_alloc4(sc, s2->n_draws + sc->n_dispatch,
                 n * (uint32_t)sizeof(*out));
    return 0;
  }

  fprintf(stderr, "lgpu_mem4: unknown stage kind %s\n", kind);
  return 2;
}
