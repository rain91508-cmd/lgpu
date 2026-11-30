// lgpu_submit5.c — SUBMISSION (host SW), M5 form.
//
// The M3 submitter's discipline, unchanged: build the submission
// payload in host space, post it through a Copy Engine CT_POST
// job, wait for the G2H completion signal (OS event on the
// shared register-page flag, G4), read the completion record
// back through a DMA job, verify it, ack the G2H ring (CT_ACK).
// Maps host space + register page ONLY (self-audited, G1).
//
// M5 differences: the opcode is LGPU_SUBMIT_OP_DISPATCH and
// reserved[3] carries MEM5's DMA watermark (lgpu_m5.h): EXEC
// will not execute the stream's first DISPATCH until the Copy
// Engine's completed-job count reaches the watermark — the
// mechanism that orders execution after MEM5's post-submission
// migrations. The expected executed-item count (draws +
// dispatches) comes from lgpu_alloc5.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/mman.h>

#include "../common/lgpu_m5.h"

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
  fprintf(stderr, "lgpu_submit5: DMA job %u timed out\n", job->seq);
  exit(1);
}

static int g2h_eventfd;
static uint32_t g2h_before;
static void *g2h_watcher(void *unused) {
  (void)unused;
  for (;;) {
    if (regs[LGPU_REG_G2H_DOORBELL / 4] != g2h_before) {
      uint64_t one = 1;
      (void)!write(g2h_eventfd, &one, sizeof(one));
      return NULL;
    }
    usleep(200);
  }
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: lgpu_submit5 <host_space> <regfile> <token>\n");
    return 2;
  }
  const char *host_path = argv[1];
  uint64_t token = strtoull(argv[3], NULL, 0);
  host_sp = map_file(host_path, LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);

  {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int bad = 0;
    while (fgets(line, sizeof(line), f))
      if (strstr(line, "gpu_space")) bad = 1;
    fclose(f);
    if (bad) { fprintf(stderr, "AUDIT FAIL: submit5 maps GPU space\n"); return 1; }
    printf("audit: submit5 process has no GPU-space mapping\n");
  }

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  for (int i = 0; i < 60000 && regs[LGPU_REG_BOOT_ACK / 4] != 1; i++)
    usleep(500);
  if (regs[LGPU_REG_BOOT_ACK / 4] != 1) {
    fprintf(stderr, "lgpu_submit5: firmware did not boot\n");
    return 1;
  }
  printf("boot: firmware BOOT_ACK observed\n");

  const struct lgpu_alloc5 *al =
      (const struct lgpu_alloc5 *)(host_sp + LGPU_HOST_OFF_ALLOC5);
  if (al->n_items == 0) {
    fprintf(stderr, "lgpu_submit5: no alloc5 (run mem5 stage first)\n");
    return 1;
  }

  struct lgpu_submission *sub =
      (struct lgpu_submission *)(host_sp + LGPU_HOST_OFF_BUILD);
  memset(sub, 0, sizeof(*sub));
  sub->magic = LGPU_SUBMIT_MAGIC;
  sub->version = LGPU_FORMAT_VERSION;
  sub->opcode = LGPU_SUBMIT_OP_DISPATCH;
  sub->n_draws = al->n_items;
  sub->token = token;
  sub->reserved[0] = (uint32_t)(al->cmd_off & 0xFFFFFFFFu);
  sub->reserved[1] = (uint32_t)(al->cmd_off >> 32);
  sub->reserved[2] = al->cmd_len;
  sub->reserved[3] = al->watermark;  // DMA watermark (M4)
  __sync_synchronize();

  g2h_before = regs[LGPU_REG_G2H_DOORBELL / 4];
  g2h_eventfd = eventfd(0, 0);
  pthread_t th;
  pthread_create(&th, NULL, g2h_watcher, NULL);

  struct lgpu_dma_job job;
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_CT_POST;
  job.src_space = LGPU_SPACE_HOST;
  job.dst_space = LGPU_SPACE_GPU;
  job.src_off = LGPU_HOST_OFF_BUILD;
  job.dst_off = LGPU_GPU_OFF_STAGING;
  job.len = sizeof(*sub);
  job.requester = LGPU_REQ_SUBMISSION;
  job.ct_msg.type = LGPU_CT_SUBMIT;
  // M5 runs TWO submissions per boot (build, then draw). The
  // firmware's HAL wakes on a doorbell CHANGE and echoes the CT
  // seq into the G2H doorbell the watcher keys on, so both must
  // advance per submission: carry the submission token (unique
  // per submission in the M5 harness) in each.
  job.ct_msg.seq = (uint32_t)token;
  job.ct_msg.payload_off = LGPU_GPU_OFF_STAGING;
  job.ct_msg.payload_len = sizeof(*sub);
  job.ct_msg.fence_off = LGPU_GPU_OFF_COMPLET;
  job.ct_msg.token = token;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_submit5: CT_POST failed\n");
    return 1;
  }
  regs[LGPU_REG_H2G_DOORBELL / 4] = (uint32_t)token;
  regs[LGPU_REG_IRQ_PENDING / 4] |= LGPU_IRQ_H2G;
  printf("submit5: dispatch submission posted (token 0x%llx, %u items, "
         "watermark %u)\n", (unsigned long long)token, al->n_items,
         al->watermark);

  uint64_t ev = 0;
  if (read(g2h_eventfd, &ev, sizeof(ev)) != sizeof(ev)) {
    fprintf(stderr, "lgpu_submit5: completion wait failed\n");
    return 1;
  }
  pthread_join(th, NULL);
  printf("submit5: G2H completion signal observed\n");

  // Read the completion record back through the Copy Engine.
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_COPY;
  job.src_space = LGPU_SPACE_GPU;
  job.dst_space = LGPU_SPACE_HOST;
  job.src_off = LGPU_GPU_OFF_COMPLET;
  job.dst_off = LGPU_HOST_OFF_READBACK;
  job.len = sizeof(struct lgpu_completion);
  job.requester = LGPU_REQ_SUBMISSION;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_submit5: completion readback failed\n");
    return 1;
  }
  const struct lgpu_completion *comp =
      (const struct lgpu_completion *)(host_sp + LGPU_HOST_OFF_READBACK);

  // Ack the G2H ring tail (CT_ACK job, as at M0).
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_CT_ACK;
  job.requester = LGPU_REQ_SUBMISSION;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_submit5: CT_ACK failed\n");
    return 1;
  }

  printf("submit5: completion: magic=0x%08x status=%u items_executed=%u "
         "token=0x%llx (expected status=%u items=%u)\n",
         comp->magic, comp->status, comp->n_draws_executed,
         (unsigned long long)comp->token, LGPU_DONE_OK, al->n_items);
  if (comp->magic != LGPU_COMPLETE_MAGIC || comp->status != LGPU_DONE_OK ||
      comp->n_draws_executed != al->n_items || comp->token != token) {
    fprintf(stderr, "submit5: COMPLETION MISMATCH\n");
    return 1;
  }
  printf("submit5: OK\n");
  return 0;
}
