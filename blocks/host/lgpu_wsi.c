// lgpu_wsi.c — WSI (present), M1 form.
//
// The offscreen workloads' present is a PNG writeout (plan S8):
// read the framebuffer region back from GPU space through a Copy
// Engine job into host space, then encode the PNG with
// stb_image_write (the same encoder the workloads use, copied from
// the reference demo). Maps host space + register page only.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "../common/lgpu_m1.h"

static uint8_t *host_sp;
static volatile uint32_t *regs;

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: lgpu_wsi <host_space> <regfile> <out.png>\n");
    return 2;
  }
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);

  struct lgpu_dma_header *ring =
      (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  struct lgpu_dma_job *jobs = (struct lgpu_dma_job *)(host_sp +
      LGPU_HOST_OFF_DMA_RING + sizeof(struct lgpu_dma_header));

  struct lgpu_dma_job job;
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_COPY;
  job.src_space = LGPU_SPACE_GPU;
  job.dst_space = LGPU_SPACE_HOST;
  job.src_off = LGPU_GPU_OFF_FB;
  job.dst_off = LGPU_HOST_OFF_FB;
  job.len = (uint64_t)LGPU_FB_W * LGPU_FB_H * 4;
  job.requester = LGPU_REQ_SUBMISSION;
  job.seq = 9001;
  job.status = LGPU_JOB_PENDING;
  uint32_t head = ring->head;
  jobs[head % LGPU_DMA_N] = job;
  __sync_synchronize();
  ring->head = head + 1;
  regs[LGPU_REG_DMA_DOORBELL / 4] = job.seq;
  struct lgpu_dma_job *slot = &jobs[head % LGPU_DMA_N];
  for (int i = 0; i < 60000 && slot->status == LGPU_JOB_PENDING; i++)
    usleep(500);
  if (slot->status != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_wsi: framebuffer readback DMA failed\n");
    return 1;
  }
  printf("wsi: framebuffer read back via DMA (%u bytes)\n",
         LGPU_FB_W * LGPU_FB_H * 4);
  if (!stbi_write_png(argv[3], LGPU_FB_W, LGPU_FB_H, 4,
                      host_sp + LGPU_HOST_OFF_FB, LGPU_FB_W * 4)) {
    fprintf(stderr, "lgpu_wsi: PNG write failed\n");
    return 1;
  }
  printf("wsi: wrote %s\n", argv[3]);
  return 0;
}
