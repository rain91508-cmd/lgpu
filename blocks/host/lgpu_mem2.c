// lgpu_mem2.c — MEM (memory / placement service), M2 form.
//
// MEM's M2 scope (G2 placement policy):
//   - assign GPU offsets (the fixed v2 map) and place, via Copy
//     Engine DMA jobs ONLY: shader bundle, vertex buffer, index
//     buffer, the final command stream, the texture image with its
//     full mip chain;
//   - BUILD the pinned D-ISA-13 descriptor tables in GPU space:
//     one image descriptor per mip level (lgpu_img_desc, our
//     tightly-packed layout: row_stride = dim*4, img_stride =
//     dim*dim*4, levels concatenated at TEXIMG) and the sampler
//     table from the scene's sampler records;
//   - BUILD the per-draw state records (lgpu_draw_state): table
//     bases/sizes, the FS handles for param qword 4+slot (image
//     slot -> the level-0 entry's handle 0; sampler slot -> the
//     draw's sampler entry), the scissor, the depth mode, and the
//     bundle offset RAST forwards into SH records;
//   - initialize the arena2 header GEOM appends prims to.
// MEM never maps GPU space (audited below); everything crosses
// spaces inside DMA jobs.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m2.h"

static uint8_t *host_sp;
static volatile uint32_t *regs;
static struct lgpu_dma_header *dma_ring;
static struct lgpu_dma_job *dma_jobs;
static uint32_t dma_seq;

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
  fprintf(stderr, "lgpu_mem2: DMA job %u timed out\n", job->seq);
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
    fprintf(stderr, "lgpu_mem2: placement of %s failed\n", what);
    exit(1);
  }
  printf("mem2: placed %s: host 0x%llx -> gpu 0x%llx (%llu bytes) via DMA\n",
         what, (unsigned long long)host_off, (unsigned long long)gpu_off,
         (unsigned long long)len);
}

#define MAX_PKTS 24

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_mem2 <host_space> <regfile>\n");
    return 2;
  }
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);

  {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int bad = 0;
    while (fgets(line, sizeof(line), f))
      if (strstr(line, "gpu_space")) bad = 1;
    fclose(f);
    if (bad) { fprintf(stderr, "AUDIT FAIL: mem2 maps GPU space\n"); return 1; }
    printf("audit: mem2 process has no GPU-space mapping\n");
  }

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  const struct lgpu_scene2 *sc =
      (const struct lgpu_scene2 *)(host_sp + LGPU_HOST_OFF_SCENE2);
  const struct lgpu_bundle_hdr *b =
      (const struct lgpu_bundle_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE2);
  if (sc->magic != LGPU_SCENE2_MAGIC || b->magic != LGPU_BUNDLE_MAGIC) {
    fprintf(stderr, "lgpu_mem2: scene2/bundle missing\n");
    return 1;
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

  // ---- final command stream (fixups resolved).
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host_sp + LGPU_HOST_OFF_PKTS2);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host_sp + LGPU_HOST_OFF_PKTS2 + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + MAX_PKTS);
  struct lgpu_packet *out = (struct lgpu_packet *)(stage + soff);
  memcpy(out, pk, pa->n_packets * sizeof(*pk));
  for (uint32_t i = 0; i < pa->n_fixups; i++) {
    uint64_t *field = fx[i].field == 0
                          ? &out[fx[i].packet_idx].a
                          : fx[i].field == 1 ? &out[fx[i].packet_idx].b
                                             : &out[fx[i].packet_idx].c;
    switch (fx[i].object) {
      case LGPU_OBJ_BUNDLE: *field = LGPU_GPU_OFF_BUNDLE; break;
      case LGPU_OBJ_VBUF: *field = LGPU_GPU_OFF_VBUF; break;
      case LGPU_OBJ_IBUF: *field = LGPU_GPU_OFF_IBUF; break;
      case LGPU_OBJ_DRAWSTATE:
        *field = LGPU_GPU_OFF_DSTATE + *field * sizeof(struct lgpu_draw_state);
        break;
      default:
        fprintf(stderr, "lgpu_mem2: unknown fixup object %u\n", fx[i].object);
        return 1;
    }
  }
  const uint64_t cmd_host_off = LGPU_HOST_OFF_STAGE2B + soff;
  const uint32_t cmd_len = pa->n_packets * sizeof(struct lgpu_packet);
  soff += cmd_len;

  // ---- descriptor tables + draw states + arena header (staged).
  const uint32_t n_img = sc->tex_levels;
  struct lgpu_img_desc *imgtab =
      (struct lgpu_img_desc *)(stage + soff);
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
        ds->handles[s] = 0;  // level-0 image entry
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
  soff += sizeof(*ahdr);
  __sync_synchronize();

  // ---- placement: everything crosses spaces inside DMA jobs only.
  place(LGPU_HOST_OFF_BUNDLE2, LGPU_GPU_OFF_BUNDLE, bundle_len, "shader bundle");
  place(sc->verts_off, LGPU_GPU_OFF_VBUF, vbuf_len, "vertex buffer");
  if (ibuf_len) place(sc->idx_off, LGPU_GPU_OFF_IBUF, ibuf_len, "index buffer");
  place(cmd_host_off, LGPU_GPU_OFF_CMDBUF, cmd_len, "command buffer");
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
        sc->n_draws * sizeof(struct lgpu_draw_state), "draw state records");
  place(ahdr_host_off, LGPU_GPU_OFF_ARENA2, sizeof(*ahdr), "arena2 header");

  struct lgpu_alloc2 *al = (struct lgpu_alloc2 *)(host_sp + LGPU_HOST_OFF_ALLOC2);
  memset(al, 0, sizeof(*al));
  al->bundle_off = LGPU_GPU_OFF_BUNDLE;
  al->vbuf_off = LGPU_GPU_OFF_VBUF;
  al->ibuf_off = LGPU_GPU_OFF_IBUF;
  al->cmd_off = LGPU_GPU_OFF_CMDBUF;
  al->cmd_len = cmd_len;
  __sync_synchronize();
  printf("mem2: allocation table written (cmd stream %u bytes at gpu 0x%llx; "
         "%u img descs, %u samplers, %u draw states)\n",
         cmd_len, (unsigned long long)LGPU_GPU_OFF_CMDBUF, n_img,
         sc->n_samplers, sc->n_draws);
  return 0;
}
