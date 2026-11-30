// lgpu_dma.c — the Copy Engine block process (M0 form).
//
// The Copy Engine is the one block that maps BOTH memory spaces
// (plan G1): every byte that crosses between host space and GPU
// space moves inside a job consumed from the DMA job ring in host
// space, and every job is written to the audit log. Job semantics
// (plan §5, M0 minimal): COPY, FILL, CT_POST (payload copy + H2G
// ring post), CT_ACK (G2H tail advance). M4 completes the job set
// (the descriptor's full form, plan §5): COPY_PITCH, the
// buffer<->image form with pitch/layout conversion — rows of
// row_bytes between regions of differing row pitch, parameters in
// the job's extended block (lgpu_m4.h).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "../common/lgpu_block.h"
#include "../common/lgpu_m4.h"

static uint8_t *map_file(const char *path, size_t size, int *fd_out) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  *fd_out = fd;
  return (uint8_t *)p;
}

static uint8_t *host_sp, *gpu_sp;
static volatile uint32_t *regs;
static FILE *audit;

static uint8_t *space_ptr(uint32_t space, uint64_t off, uint64_t len) {
  if (space == LGPU_SPACE_HOST && off + len <= LGPU_HOST_SPACE_SIZE)
    return host_sp + off;
  if (space == LGPU_SPACE_GPU && off + len <= LGPU_GPU_SPACE_SIZE)
    return gpu_sp + off;
  return NULL;
}

static void audit_line(const struct lgpu_dma_job *j, const char *result) {
  fprintf(audit,
          "job seq=%u op=%u requester=%u src_space=%u src_off=0x%llx "
          "dst_space=%u dst_off=0x%llx len=%llu result=%s\n",
          j->seq, j->op, j->requester, j->src_space,
          (unsigned long long)j->src_off, j->dst_space,
          (unsigned long long)j->dst_off, (unsigned long long)j->len,
          result);
  fflush(audit);
}

static uint32_t run_job(struct lgpu_dma_job *j) {
  switch (j->op) {
    case LGPU_DMA_COPY: {
      uint8_t *s = space_ptr(j->src_space, j->src_off, j->len);
      uint8_t *d = space_ptr(j->dst_space, j->dst_off, j->len);
      if (!s || !d) return LGPU_JOB_ERROR;
      memcpy(d, s, j->len);
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_FILL: {
      uint8_t *d = space_ptr(j->dst_space, j->dst_off, j->len);
      if (!d) return LGPU_JOB_ERROR;
      memset(d, j->fill_byte & 0xFF, j->len);
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_CT_POST: {
      // Payload: host -> GPU staging.
      uint8_t *s = space_ptr(LGPU_SPACE_HOST, j->src_off, j->len);
      uint8_t *d = space_ptr(LGPU_SPACE_GPU, j->dst_off, j->len);
      if (!s || !d) return LGPU_JOB_ERROR;
      memcpy(d, s, j->len);
      // Post the message into the H2G ring (single producer: this
      // block is the only writer of the H2G head).
      struct lgpu_ct_header *h =
          (struct lgpu_ct_header *)(gpu_sp + LGPU_GPU_OFF_CT_H2G);
      struct lgpu_ct_msg *slots =
          (struct lgpu_ct_msg *)(gpu_sp + LGPU_GPU_OFF_CT_H2G +
                                 sizeof(struct lgpu_ct_header));
      uint32_t head = h->head;
      if (head - h->tail >= LGPU_CT_N) return LGPU_JOB_ERROR;
      slots[head % LGPU_CT_N] = j->ct_msg;
      __sync_synchronize();
      h->head = head + 1;
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_COPY_PITCH: {
      const struct lgpu_dma_pitch *pp =
          (const struct lgpu_dma_pitch *)&j->ct_msg;
      if (pp->row_bytes == 0 || pp->rows == 0 ||
          pp->src_pitch < pp->row_bytes || pp->dst_pitch < pp->row_bytes)
        return LGPU_JOB_ERROR;
      const uint64_t s_ext = (uint64_t)(pp->rows - 1) * pp->src_pitch +
                             pp->row_bytes;
      const uint64_t d_ext = (uint64_t)(pp->rows - 1) * pp->dst_pitch +
                             pp->row_bytes;
      uint8_t *s = space_ptr(j->src_space, j->src_off, s_ext);
      uint8_t *d = space_ptr(j->dst_space, j->dst_off, d_ext);
      if (!s || !d) return LGPU_JOB_ERROR;
      for (uint32_t r = 0; r < pp->rows; r++)
        memcpy(d + (uint64_t)r * pp->dst_pitch,
               s + (uint64_t)r * pp->src_pitch, pp->row_bytes);
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_CT_ACK: {
      struct lgpu_ct_header *h =
          (struct lgpu_ct_header *)(gpu_sp + LGPU_GPU_OFF_CT_G2H);
      h->tail = h->head;
      return LGPU_JOB_DONE;
    }
    default:
      return LGPU_JOB_ERROR;
  }
}

int main(int argc, char **argv) {
  if (argc != 5) {
    fprintf(stderr, "usage: lgpu_dma <host_space> <gpu_space> <regfile> <audit_log>\n");
    return 2;
  }
  int fd;
  host_sp = map_file(argv[1], LGPU_HOST_SPACE_SIZE, &fd);
  gpu_sp = map_file(argv[2], LGPU_GPU_SPACE_SIZE, &fd);
  regs = (volatile uint32_t *)map_file(argv[3], LGPU_REGFILE_SIZE, &fd);
  audit = fopen(argv[4], "a");
  if (!audit) { perror("audit log"); return 1; }

  struct lgpu_dma_header *ring =
      (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  struct lgpu_dma_job *jobs =
      (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                              sizeof(struct lgpu_dma_header));

  // Signal readiness in our per-block status slot.
  regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_DMA + 4) / 4] = 1;
  fprintf(stderr, "lgpu_dma: ready\n");

  uint32_t completed = 0;
  for (;;) {
    uint32_t tail = ring->tail;
    if (tail == ring->head) { usleep(200); continue; }
    struct lgpu_dma_job *j = &jobs[tail % LGPU_DMA_N];
    uint32_t st = run_job(j);
    j->status = st;
    __sync_synchronize();
    ring->tail = tail + 1;
    completed++;
    regs[LGPU_REG_DMA_STATUS / 4] = completed;
    regs[LGPU_REG_DMA_SEQ_ACK / 4] = j->seq;
    regs[LGPU_REG_IRQ_PENDING / 4] |= LGPU_IRQ_DMA;
    audit_line(j, st == LGPU_JOB_DONE ? "done" : "error");
  }
  return 0;
}
