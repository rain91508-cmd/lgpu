// lgpu_mem.c — MEM (memory manager), M1 form.
//
// MEM owns GPU-space allocation and placement policy (G2). At M1
// the allocator assigns the pinned layout regions (bundle, vertex
// buffer, command buffer at their lgpu_m1.h offsets — the layout
// is the allocation while the phase has one in-flight pass), builds
// the final command stream in host staging with the REC fixups
// applied, and places every object into GPU space exclusively
// through Copy Engine jobs (this process maps host space and the
// register page only; it never maps GPU space).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m1.h"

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
  fprintf(stderr, "lgpu_mem: DMA job %u timed out\n", job->seq);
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
    fprintf(stderr, "lgpu_mem: placement of %s failed\n", what);
    exit(1);
  }
  printf("mem: placed %s: host 0x%llx -> gpu 0x%llx (%llu bytes) via DMA\n",
         what, (unsigned long long)host_off, (unsigned long long)gpu_off,
         (unsigned long long)len);
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_mem <host_space> <regfile>\n");
    return 2;
  }
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);

  // Self-audit (G1): MEM must not map GPU space.
  {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int bad = 0;
    while (fgets(line, sizeof(line), f))
      if (strstr(line, "gpu_space")) bad = 1;
    fclose(f);
    if (bad) { fprintf(stderr, "AUDIT FAIL: mem maps GPU space\n"); return 1; }
    printf("audit: mem process has no GPU-space mapping\n");
  }

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  const struct lgpu_scene *sc =
      (const struct lgpu_scene *)(host_sp + LGPU_HOST_OFF_SCENE);
  const struct lgpu_bundle_hdr *b =
      (const struct lgpu_bundle_hdr *)(host_sp + LGPU_HOST_OFF_BUNDLE);
  if (sc->magic != LGPU_SCENE_MAGIC || b->magic != LGPU_BUNDLE_MAGIC) {
    fprintf(stderr, "lgpu_mem: scene/bundle missing\n");
    return 1;
  }
  const uint32_t bundle_len = b->fs_off + b->fs_words * 4;
  const uint32_t vbuf_len = sc->vertex_count * sc->vertex_stride;

  // Build the final command stream in host staging: REC's packets
  // with fixups resolved to the assigned GPU offsets.
  struct lgpu_pkt_area *pa =
      (struct lgpu_pkt_area *)(host_sp + LGPU_HOST_OFF_PKTS);
  struct lgpu_packet *pk =
      (struct lgpu_packet *)(host_sp + LGPU_HOST_OFF_PKTS + sizeof(*pa));
  struct lgpu_fixup *fx = (struct lgpu_fixup *)(pk + 8);
  struct lgpu_packet *out =
      (struct lgpu_packet *)(host_sp + LGPU_HOST_OFF_STAGE2);
  memcpy(out, pk, pa->n_packets * sizeof(*pk));
  for (uint32_t i = 0; i < pa->n_fixups; i++) {
    uint64_t *field = fx[i].field == 0
                          ? &out[fx[i].packet_idx].a
                          : fx[i].field == 1 ? &out[fx[i].packet_idx].b
                                             : &out[fx[i].packet_idx].c;
    *field = fx[i].object == LGPU_OBJ_BUNDLE ? LGPU_GPU_OFF_BUNDLE
                                             : LGPU_GPU_OFF_VBUF;
  }
  const uint32_t cmd_len = pa->n_packets * sizeof(struct lgpu_packet);
  __sync_synchronize();

  // Placement: everything crosses spaces inside DMA jobs only.
  place(LGPU_HOST_OFF_BUNDLE, LGPU_GPU_OFF_BUNDLE, bundle_len, "shader bundle");
  place(LGPU_HOST_OFF_SCENE + 128, LGPU_GPU_OFF_VBUF, vbuf_len, "vertex buffer");
  place(LGPU_HOST_OFF_STAGE2, LGPU_GPU_OFF_CMDBUF, cmd_len, "command buffer");

  struct lgpu_alloc *al = (struct lgpu_alloc *)(host_sp + LGPU_HOST_OFF_ALLOC);
  memset(al, 0, sizeof(*al));
  al->bundle_off = LGPU_GPU_OFF_BUNDLE;
  al->vbuf_off = LGPU_GPU_OFF_VBUF;
  al->cmd_off = LGPU_GPU_OFF_CMDBUF;
  al->cmd_len = cmd_len;
  __sync_synchronize();
  printf("mem: allocation table written (cmd stream %u bytes at gpu 0x%llx)\n",
         cmd_len, (unsigned long long)LGPU_GPU_OFF_CMDBUF);
  return 0;
}
