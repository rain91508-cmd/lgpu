// lgpu_readback4.c — read a CS result buffer out of GPU space
// through the Copy Engine (the readback is a migration too: G2
// placement policy applies in both directions; the job is
// requested by MEM and appears in the DMA audit log), then write
// it to a host file for the harness's golden comparison. Maps
// host space + register page only, like WSI.
//
// Usage: lgpu_readback4 <host_space> <regfile> <y|out> <outfile>
//   y    GPU CS_Y  (4 MiB)   -> outfile   (SAXPY result)
//   out  GPU CS_OUT (16 KiB) -> outfile   (reduction partials)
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
  fprintf(stderr, "lgpu_readback4: DMA job timed out\n");
  exit(1);
}

int main(int argc, char **argv) {
  if (argc != 5) {
    fprintf(stderr, "usage: lgpu_readback4 <host_space> <regfile> "
            "<y|out> <outfile>\n");
    return 2;
  }
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  const char *mode = argv[3];

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  uint64_t goff, hoff, len;
  if (strcmp(mode, "y") == 0) {
    goff = LGPU_GPU_OFF_CS_Y; hoff = LGPU_HOST_OFF_CSDATA4;
    len = LGPU_CS_BUF_BYTES;
  } else if (strcmp(mode, "out") == 0) {
    goff = LGPU_GPU_OFF_CS_OUT; hoff = LGPU_HOST_OFF_READBACK;
    len = 16384;
  } else {
    fprintf(stderr, "lgpu_readback4: unknown mode %s\n", mode);
    return 2;
  }
  struct lgpu_dma_job job;
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_COPY;
  job.src_space = LGPU_SPACE_GPU;
  job.dst_space = LGPU_SPACE_HOST;
  job.src_off = goff;
  job.dst_off = hoff;
  job.len = len;
  job.requester = LGPU_REQ_MEM;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "readback4: readback job failed\n");
    return 1;
  }
  FILE *f = fopen(argv[4], "wb");
  if (!f) { perror(argv[4]); return 1; }
  if (fwrite(host_sp + hoff, 1, (size_t)len, f) != (size_t)len) {
    perror("fwrite"); return 1;
  }
  fclose(f);
  printf("readback4: %s: GPU 0x%llx -> %s (%llu bytes, via Copy "
         "Engine, requester MEM)\n", mode,
         (unsigned long long)goff, argv[4], (unsigned long long)len);
  return 0;
}
