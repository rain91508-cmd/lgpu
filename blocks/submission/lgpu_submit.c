// lgpu_submit.c — SUBMISSION (host SW) skeleton, M0 heartbeat scope.
//
// Builds a null submission in HOST space, has MEM's placement done
// by the Copy Engine (a CT_POST DMA job moves the payload into GPU
// staging and posts the H2G message — the host has NO mapping of
// GPU space, G1), rings the firmware doorbell, waits for the G2H
// completion signal (OS event on the shared register-page flag,
// G4), then reads the completion record back through a DMA job
// and verifies it.
//
// This process maps host space and the register page ONLY. It
// self-audits: /proc/self/maps must not contain the GPU space.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/mman.h>

#include "../common/lgpu_block.h"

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

// Post a DMA job and wait for its completion status.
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
  fprintf(stderr, "lgpu_submit: DMA job %u timed out\n", job->seq);
  exit(1);
}

// G4 host wait: an OS event (eventfd) raised by a watcher thread
// when the shared register-page flag changes. The flag is the
// semantics; the event is only the wake.
static int g2h_eventfd;
static uint32_t g2h_before;
static void *g2h_watcher(void *unused) {
  (void)unused;
  for (;;) {
    uint32_t now = regs[LGPU_REG_G2H_DOORBELL / 4];
    if (now != g2h_before) {
      uint64_t one = 1;
      (void)!write(g2h_eventfd, &one, sizeof(one));
      return NULL;
    }
    usleep(200);
  }
}

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: lgpu_submit <host_space> <regfile> <token>\n");
    return 2;
  }
  const char *host_path = argv[1];
  uint64_t token = strtoull(argv[3], NULL, 0);
  host_sp = map_file(host_path, LGPU_HOST_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);

  // Self-audit: this process must not have GPU space mapped.
  {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int bad = 0;
    while (fgets(line, sizeof(line), f))
      if (strstr(line, "gpu_space")) bad = 1;
    fclose(f);
    if (bad) { fprintf(stderr, "AUDIT FAIL: submit maps GPU space\n"); return 1; }
    printf("audit: submit process has no GPU-space mapping\n");
  }

  dma_ring = (struct lgpu_dma_header *)(host_sp + LGPU_HOST_OFF_DMA_RING);
  dma_jobs = (struct lgpu_dma_job *)(host_sp + LGPU_HOST_OFF_DMA_RING +
                                     sizeof(struct lgpu_dma_header));

  // Wait for the firmware to be running (BOOT_ACK via register path).
  for (int i = 0; i < 60000 && regs[LGPU_REG_BOOT_ACK / 4] != 1; i++)
    usleep(500);
  if (regs[LGPU_REG_BOOT_ACK / 4] != 1) {
    fprintf(stderr, "lgpu_submit: firmware did not boot\n");
    return 1;
  }
  printf("boot: firmware BOOT_ACK observed\n");

  // Build the null submission in host space.
  struct lgpu_submission *sub =
      (struct lgpu_submission *)(host_sp + LGPU_HOST_OFF_BUILD);
  memset(sub, 0, sizeof(*sub));
  sub->magic = LGPU_SUBMIT_MAGIC;
  sub->version = LGPU_FORMAT_VERSION;
  sub->opcode = LGPU_SUBMIT_NULL;
  sub->n_draws = 0;
  sub->token = token;

  // MEM placement + CT post, as one Copy Engine job.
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
  job.ct_msg.seq = 1;
  job.ct_msg.payload_off = LGPU_GPU_OFF_STAGING;
  job.ct_msg.payload_len = sizeof(*sub);
  job.ct_msg.fence_off = LGPU_GPU_OFF_COMPLET;
  job.ct_msg.token = token;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_submit: CT_POST job failed\n");
    return 1;
  }
  printf("dma: submission payload crossed host->GPU inside DMA job 1 (CT_POST)\n");

  // Snapshot the G2H doorbell BEFORE ringing H2G: the firmware may
  // complete before the watcher thread starts, so the watcher must
  // compare against the pre-submit value, not its first read.
  g2h_before = regs[LGPU_REG_G2H_DOORBELL / 4];

  // Ring the firmware doorbell (register path, G1/G2).
  regs[LGPU_REG_IRQ_PENDING / 4] |= LGPU_IRQ_H2G;
  regs[LGPU_REG_H2G_DOORBELL / 4] = 1;

  // Wait for completion: OS event on the shared G2H flag.
  g2h_eventfd = eventfd(0, 0);
  pthread_t th;
  pthread_create(&th, NULL, g2h_watcher, NULL);
  struct pollfd pfd = { .fd = g2h_eventfd, .events = POLLIN };
  if (poll(&pfd, 1, 60000) <= 0) {
    fprintf(stderr, "lgpu_submit: no G2H completion within timeout\n");
    return 1;
  }
  pthread_join(th, NULL);
  printf("g2h: completion doorbell observed (G2H_DOORBELL=%u, IRQ_PENDING=0x%x)\n",
         regs[LGPU_REG_G2H_DOORBELL / 4], regs[LGPU_REG_IRQ_PENDING / 4]);
  regs[LGPU_REG_G2H_STATUS / 4] = 1;

  // Read the completion record back — through the Copy Engine.
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_COPY;
  job.src_space = LGPU_SPACE_GPU;
  job.dst_space = LGPU_SPACE_HOST;
  job.src_off = LGPU_GPU_OFF_COMPLET;
  job.dst_off = LGPU_HOST_OFF_READBACK;
  job.len = sizeof(struct lgpu_completion);
  job.requester = LGPU_REQ_SUBMISSION;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_submit: completion readback job failed\n");
    return 1;
  }

  // Acknowledge the G2H ring (tail advance is a GPU-space write,
  // so it too goes through the Copy Engine).
  memset(&job, 0, sizeof(job));
  job.op = LGPU_DMA_CT_ACK;
  job.requester = LGPU_REQ_SUBMISSION;
  if (dma_submit(&job) != LGPU_JOB_DONE) {
    fprintf(stderr, "lgpu_submit: CT_ACK job failed\n");
    return 1;
  }

  struct lgpu_completion *comp =
      (struct lgpu_completion *)(host_sp + LGPU_HOST_OFF_READBACK);
  if (comp->magic != LGPU_COMPLETE_MAGIC || comp->status != LGPU_DONE_OK ||
      comp->token != token || comp->n_draws_executed != 0) {
    fprintf(stderr,
            "VERIFY FAIL: magic=0x%x status=%u token=0x%llx draws=%u\n",
            comp->magic, comp->status,
            (unsigned long long)comp->token, comp->n_draws_executed);
    return 1;
  }
  printf("verify: completion record OK (status=%u token=0x%llx draws=%u seq=%llu)\n",
         comp->status, (unsigned long long)comp->token,
         comp->n_draws_executed, (unsigned long long)comp->seq);
  printf("HEARTBEAT PASS\n");
  return 0;
}
