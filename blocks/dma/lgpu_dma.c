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
//
// Bus v2: jobs move as transactions (lgpu_bus_copy / lgpu_bus_write
// through the burst-limited primitives); the job ring and the CT
// headers are reached by typed field access and record reads into
// local copies — the bus hands out no pointers.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "../common/lgpu_block.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"
#include "../common/lgpu_m4.h"


#ifndef LGPU_NO_LOG
static FILE *audit;
#endif

/* Job descriptors are untrusted input: a bad space or range
 * faults the JOB (LGPU_JOB_ERROR), never the engine — so every
 * job-driven range is pre-validated with the bus's non-data query
 * (bounds only, touches no memory) before any transaction runs.
 * The space check stays explicit: a job may name the host or GPU
 * space only, never the register page. */
static int job_range_ok(uint32_t space, uint64_t off, uint64_t len) {
  if (space != LGPU_SPACE_HOST && space != LGPU_SPACE_GPU)
    return 0;
  return lgpu_bus_range_ok(space, off, len);
}

static void audit_line(const struct lgpu_dma_job *j, const char *result) {
#ifdef LGPU_NO_LOG
  (void)j;
  (void)result;
#else
  LGPU_AUDIT(audit,
          "job seq=%u op=%u requester=%u src_space=%u src_off=0x%llx "
          "dst_space=%u dst_off=0x%llx len=%llu result=%s\n",
          j->seq, j->op, j->requester, j->src_space,
          (unsigned long long)j->src_off, j->dst_space,
          (unsigned long long)j->dst_off, (unsigned long long)j->len,
          result);
  fflush(audit);
#endif
}

static uint32_t run_job(const struct lgpu_dma_job *j) {
  switch (j->op) {
    case LGPU_DMA_COPY: {
      if (!job_range_ok(j->src_space, j->src_off, j->len) ||
          !job_range_ok(j->dst_space, j->dst_off, j->len))
        return LGPU_JOB_ERROR;
      lgpu_bus_copy(j->dst_space, j->dst_off,
                    j->src_space, j->src_off, j->len);
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_FILL: {
      if (!job_range_ok(j->dst_space, j->dst_off, j->len))
        return LGPU_JOB_ERROR;
      // Fill through a bounded staging buffer of the fill byte.
      uint8_t stage[LGPU_BUS_MAX_BURST];
      memset(stage, j->fill_byte & 0xFF, sizeof(stage));
      uint64_t done = 0;
      while (done < j->len) {
        uint64_t n = j->len - done;
        if (n > LGPU_BUS_MAX_BURST) n = LGPU_BUS_MAX_BURST;
        lgpu_bus_write(j->dst_space, j->dst_off + done, stage, n);
        done += n;
      }
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_CT_POST: {
      // Payload: host -> GPU staging.
      if (!job_range_ok(LGPU_SPACE_HOST, j->src_off, j->len) ||
          !job_range_ok(LGPU_SPACE_GPU, j->dst_off, j->len))
        return LGPU_JOB_ERROR;
      lgpu_bus_copy(LGPU_BUS_GPU, j->dst_off,
                    LGPU_BUS_HOST, j->src_off, j->len);
      // Post the message into the H2G ring (single producer: this
      // block is the only writer of the H2G head).
      const uint64_t hdr = LGPU_GPU_OFF_CT_H2G;
      uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
                                    hdr + offsetof(struct lgpu_ct_header, head));
      uint32_t tail = lgpu_bus_rd32(LGPU_BUS_GPU,
                                    hdr + offsetof(struct lgpu_ct_header, tail));
      if (head - tail >= LGPU_CT_N) return LGPU_JOB_ERROR;
      lgpu_bus_write(LGPU_BUS_GPU,
                     hdr + sizeof(struct lgpu_ct_header) +
                         (uint64_t)(head % LGPU_CT_N) * sizeof(struct lgpu_ct_msg),
                     &j->ct_msg, sizeof(j->ct_msg));
      lgpu_bus_fence();
      lgpu_bus_wr32(LGPU_BUS_GPU,
                    hdr + offsetof(struct lgpu_ct_header, head), head + 1);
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
      if (!job_range_ok(j->src_space, j->src_off, s_ext) ||
          !job_range_ok(j->dst_space, j->dst_off, d_ext))
        return LGPU_JOB_ERROR;
      for (uint32_t r = 0; r < pp->rows; r++)
        lgpu_bus_copy(j->dst_space, j->dst_off + (uint64_t)r * pp->dst_pitch,
                      j->src_space, j->src_off + (uint64_t)r * pp->src_pitch,
                      pp->row_bytes);
      return LGPU_JOB_DONE;
    }
    case LGPU_DMA_CT_ACK: {
      const uint64_t hdr = LGPU_GPU_OFF_CT_G2H;
      uint32_t head = lgpu_bus_rd32(LGPU_BUS_GPU,
                                    hdr + offsetof(struct lgpu_ct_header, head));
      lgpu_bus_wr32(LGPU_BUS_GPU,
                    hdr + offsetof(struct lgpu_ct_header, tail), head);
      return LGPU_JOB_DONE;
    }
    default:
      return LGPU_JOB_ERROR;
  }
}

int main(int argc, char **argv) {
  if (argc != 5) {
    LGPU_ERR("usage: lgpu_dma <host_space> <gpu_space> <regfile> <audit_log>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_HOST | LGPU_BUS_MAP_GPU |
                    LGPU_BUS_MAP_REG,
                  argv[1], argv[2], argv[3]);
  lgpu_bus_watch_set_self(LGPU_BLK_DMA);
#ifndef LGPU_NO_LOG
  audit = fopen(argv[4], "a");
  if (!audit) { LGPU_PERROR("audit log"); return 1; }
#endif

  const uint64_t ring_off = LGPU_HOST_OFF_DMA_RING;
  const uint64_t jobs_base = ring_off + sizeof(struct lgpu_dma_header);

  // Signal readiness in our per-block status slot.
  lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_DMA + 4), 1);
  LGPU_LOG(DMA, "lgpu_dma: ready\n");

  uint32_t completed = 0;
  for (;;) {
    uint32_t tail = lgpu_bus_rd32(LGPU_BUS_HOST,
                                  ring_off + offsetof(struct lgpu_dma_header, tail));
    uint32_t head = lgpu_bus_rd32(LGPU_BUS_HOST,
                                  ring_off + offsetof(struct lgpu_dma_header, head));
    // Backstop form of the watch wait (fabric stage 2): the
    // job ring's producers are host SW, outside the snoop
    // domain (spec §2.1), so DMA holds no watch entry and no
    // write can trip this wait — interest mask 0 returns 0 at
    // each backstop expiry and the ring is re-checked (§2.7).
    if (tail == head) { lgpu_bus_watch_wait(0); continue; }
    const uint64_t job_off =
        jobs_base + (uint64_t)(tail % LGPU_DMA_N) * sizeof(struct lgpu_dma_job);
    struct lgpu_dma_job job;
    lgpu_bus_read(LGPU_BUS_HOST, job_off, &job, sizeof(job));
    uint32_t st = run_job(&job);
    lgpu_bus_wr32(LGPU_BUS_HOST,
                  job_off + offsetof(struct lgpu_dma_job, status), st);
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_HOST,
                  ring_off + offsetof(struct lgpu_dma_header, tail), tail + 1);
    completed++;
    lgpu_bus_reg_wr(LGPU_REG_DMA_STATUS, completed);
    lgpu_bus_reg_wr(LGPU_REG_DMA_SEQ_ACK, job.seq);
    lgpu_bus_reg_wr(LGPU_REG_IRQ_PENDING, lgpu_bus_reg_rd(LGPU_REG_IRQ_PENDING) | (LGPU_IRQ_DMA));
    audit_line(&job, st == LGPU_JOB_DONE ? "done" : "error");
  }
  return 0;
}
