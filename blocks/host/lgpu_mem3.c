// lgpu_mem3.c — MEM (memory / placement service), M3 form.
//
// MEM's M3 scope (G2 placement policy), for the fractal workload:
//   - place, via Copy Engine DMA jobs ONLY: the shader bundle
//     (into the 1 MiB GPU BUNDLE3 region — the fractal FS's ~19.6k
//     words do not fit the v2 64 KiB bundle region; see the sizing
//     treatment in lgpu_m3.h), the final command stream, and the
//     FS push constants (16 bytes, into LGPU_GPU_OFF_CONST3);
//   - BUILD the per-draw state record (lgpu_draw_state) plus its
//     M3 extension (lgpu_draw_state3_ext): the bundle3 offset RAST
//     forwards into SH records rides reserved[0..1] as at M2,
//     reserved[2] carries LGPU_M3_DS_CONST, and the extension
//     names the constants buffer SH publishes at FS param
//     qword 36. Draw-state stride in GPU space is therefore
//     sizeof(lgpu_draw_state) + sizeof(lgpu_draw_state3_ext);
//   - initialize the arena2 header GEOM appends prims to.
// No texture tables: the fractal draw binds no images (the bundle
// carries no tex-slot records). MEM never maps GPU space (audited
// below); everything crosses spaces inside DMA jobs.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m3.h"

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
  fprintf(stderr, "lgpu_mem3: DMA job %u timed out\n", job->seq);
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
    fprintf(stderr, "lgpu_mem3: placement of %s failed\n", what);
    exit(1);
  }
  printf("mem3: placed %s: host 0x%llx -> gpu 0x%llx (%llu bytes) via DMA\n",
         what, (unsigned long long)host_off, (unsigned long long)gpu_off,
         (unsigned long long)len);
}

#define MAX_PKTS 24
#define DS3_STRIDE (sizeof(struct lgpu_draw_state) + \
                    sizeof(struct lgpu_draw_state3_ext))

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_mem3 <host_space> <regfile>\n");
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
    if (bad) { fprintf(stderr, "AUDIT FAIL: mem3 maps GPU space\n"); return 1; }
    printf("audit: mem3 process has no GPU-space mapping\n");
  }

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  const struct lgpu_scene2 *sc =
      (const struct lgpu_scene2 *)(host_sp + LGPU_HOST_OFF_SCENE3);
  const struct lgpu_bundle_hdr *b =
      (const struct lgpu_bundle_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE3);
  if (sc->magic != LGPU_SCENE2_MAGIC || b->magic != LGPU_BUNDLE_MAGIC) {
    fprintf(stderr, "lgpu_mem3: scene3/bundle3 missing\n");
    return 1;
  }
  uint32_t bundle_len = b->fs_off + b->fs_words * 4;
  if (b->reserved[0] > 0) {
    uint32_t rec_end = b->reserved[1] + b->reserved[0] * 16;
    if (rec_end > bundle_len) bundle_len = rec_end;
  }
  if (bundle_len > LGPU_BUNDLE3_SIZE) {
    fprintf(stderr, "lgpu_mem3: bundle %u exceeds BUNDLE3 region %u\n",
            bundle_len, (unsigned)LGPU_BUNDLE3_SIZE);
    return 1;
  }

  uint8_t *stage = host_sp + LGPU_HOST_OFF_STAGE3B;
  uint32_t soff = 0;

  // ---- final command stream (fixups resolved).
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host_sp + LGPU_HOST_OFF_PKTS3);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host_sp + LGPU_HOST_OFF_PKTS3 + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + MAX_PKTS);
  struct lgpu_packet *out = (struct lgpu_packet *)(stage + soff);
  memcpy(out, pk, pa->n_packets * sizeof(*pk));
  for (uint32_t i = 0; i < pa->n_fixups; i++) {
    uint64_t *field = fx[i].field == 0
                          ? &out[fx[i].packet_idx].a
                          : fx[i].field == 1 ? &out[fx[i].packet_idx].b
                                             : &out[fx[i].packet_idx].c;
    switch (fx[i].object) {
      case LGPU_OBJ_BUNDLE: *field = LGPU_GPU_OFF_BUNDLE3; break;
      case LGPU_OBJ_VBUF: *field = LGPU_GPU_OFF_VBUF; break;
      case LGPU_OBJ_IBUF: *field = LGPU_GPU_OFF_IBUF; break;
      case LGPU_OBJ_DRAWSTATE:
        *field = LGPU_GPU_OFF_DSTATE + *field * DS3_STRIDE;
        break;
      default:
        fprintf(stderr, "lgpu_mem3: unknown fixup object %u\n", fx[i].object);
        return 1;
    }
  }
  const uint64_t cmd_host_off = LGPU_HOST_OFF_STAGE3B + soff;
  const uint32_t cmd_len = pa->n_packets * sizeof(struct lgpu_packet);
  soff += cmd_len;

  // ---- draw state + M3 extension + arena header (staged).
  uint8_t *dstate = stage + soff;
  const uint64_t dstate_host_off = LGPU_HOST_OFF_STAGE3B + soff;
  for (uint32_t d = 0; d < sc->n_draws; d++) {
    struct lgpu_draw_state *ds =
        (struct lgpu_draw_state *)(dstate + d * DS3_STRIDE);
    struct lgpu_draw_state3_ext *ext =
        (struct lgpu_draw_state3_ext *)(dstate + d * DS3_STRIDE +
                                        sizeof(struct lgpu_draw_state));
    memset(ds, 0, sizeof(*ds));
    memset(ext, 0, sizeof(*ext));
    ds->img_table_off = LGPU_GPU_OFF_IMGTAB;
    ds->samp_table_off = LGPU_GPU_OFF_SAMPTAB;
    ds->img_table_bytes = 0;
    ds->samp_table_bytes = 0;
    for (int i = 0; i < 4; i++) ds->scissor[i] = sc->draws[d].scissor[i];
    ds->depth_mode = 0;
    uint64_t boff = LGPU_GPU_OFF_BUNDLE3;
    memcpy(&ds->reserved[0], &boff, 8);
    ds->reserved[2] = LGPU_M3_DS_CONST;
    ext->const_off = LGPU_GPU_OFF_CONST3;
    ext->const_bytes = 16;
  }
  soff += sc->n_draws * DS3_STRIDE;

  struct lgpu_arena2_hdr *ahdr = (struct lgpu_arena2_hdr *)(stage + soff);
  const uint64_t ahdr_host_off = LGPU_HOST_OFF_STAGE3B + soff;
  memset(ahdr, 0, sizeof(*ahdr));
  ahdr->magic = LGPU_ARENA2_MAGIC;
  ahdr->n_prims = 0;
  soff += sizeof(*ahdr);
  __sync_synchronize();

  // ---- placement: everything crosses spaces inside DMA jobs only.
  place(LGPU_HOST_OFF_BUNDLE3, LGPU_GPU_OFF_BUNDLE3, bundle_len,
        "shader bundle (BUNDLE3)");
  place(cmd_host_off, LGPU_GPU_OFF_CMDBUF, cmd_len, "command buffer");
  // Push constants: FE3 wrote them at the scene data area.
  place(LGPU_HOST_OFF_SCENE3 + 1024, LGPU_GPU_OFF_CONST3, 16,
        "push constants");
  place(dstate_host_off, LGPU_GPU_OFF_DSTATE,
        sc->n_draws * DS3_STRIDE, "draw state records (+M3 ext)");
  place(ahdr_host_off, LGPU_GPU_OFF_ARENA2, sizeof(*ahdr), "arena2 header");

  struct lgpu_alloc2 *al = (struct lgpu_alloc2 *)(host_sp + LGPU_HOST_OFF_ALLOC3);
  memset(al, 0, sizeof(*al));
  al->bundle_off = LGPU_GPU_OFF_BUNDLE3;
  al->vbuf_off = LGPU_GPU_OFF_VBUF;
  al->ibuf_off = LGPU_GPU_OFF_IBUF;
  al->cmd_off = LGPU_GPU_OFF_CMDBUF;
  al->cmd_len = cmd_len;
  __sync_synchronize();
  printf("mem3: allocation table written (bundle %u bytes at gpu 0x%llx; "
         "cmd stream %u bytes; %u draw states)\n",
         bundle_len, (unsigned long long)LGPU_GPU_OFF_BUNDLE3, cmd_len,
         sc->n_draws);
  return 0;
}
