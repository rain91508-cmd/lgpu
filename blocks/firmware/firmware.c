// firmware.c — EXEC firmware skeleton, M0 heartbeat scope.
//
// The EXEC consumer loop at its smallest: poll the CT H2G mailbox
// in GPU DRAM, consume a submission, run the D1 sequencer over its
// draws (zero at M0), write the completion record in memory, post
// the CT G2H message, and ring the host doorbell. Full packet
// decode / D1-D3 orchestration land in M1+ on this same loop.
//
// GPU DRAM is this processor's memory: GPU offset o is at
// LGPU_DRAM_BASE + o. The register page is MMIO at
// LGPU_REGFILE_BASE, touched only through the HAL.
#include <stdint.h>
#include <stddef.h>
#include "../common/lgpu_block.h"
#include "hal.h"

// No libc in the bare-metal build; the two helpers we need.
void *memset(void *dst, int v, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0; i < n; i++) d[i] = (uint8_t)v;
  return dst;
}
void *memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
  return dst;
}

#define GPU(off) ((uint8_t *)(LGPU_DRAM_BASE + (off)))

static struct lgpu_ct_header *h2g_hdr(void) {
  return (struct lgpu_ct_header *)GPU(LGPU_GPU_OFF_CT_H2G);
}
static struct lgpu_ct_msg *h2g_slots(void) {
  return (struct lgpu_ct_msg *)GPU(LGPU_GPU_OFF_CT_H2G +
                                   sizeof(struct lgpu_ct_header));
}
static struct lgpu_ct_header *g2h_hdr(void) {
  return (struct lgpu_ct_header *)GPU(LGPU_GPU_OFF_CT_G2H);
}
static struct lgpu_ct_msg *g2h_slots(void) {
  return (struct lgpu_ct_msg *)GPU(LGPU_GPU_OFF_CT_G2H +
                                   sizeof(struct lgpu_ct_header));
}

static void post_g2h(const struct lgpu_ct_msg *m) {
  struct lgpu_ct_header *h = g2h_hdr();
  uint32_t head = h->head;
  g2h_slots()[head % LGPU_CT_N] = *m;
  hal_fence();
  h->head = head + 1;
}

static void consume(const struct lgpu_ct_msg *m) {
  struct lgpu_completion comp;
  memset(&comp, 0, sizeof(comp));
  comp.magic = LGPU_COMPLETE_MAGIC;
  comp.version = LGPU_FORMAT_VERSION;
  comp.token = m->token;
  comp.seq = m->seq;

  if (m->type == LGPU_CT_SUBMIT) {
    struct lgpu_submission *sub =
        (struct lgpu_submission *)GPU(m->payload_off);
    if (sub->magic != LGPU_SUBMIT_MAGIC) {
      comp.status = LGPU_DONE_BAD_MAGIC;
    } else {
      // D1 sequencer over the submission's draws. At M0 the null
      // submission carries zero draws; the loop is the M1 shape.
      uint32_t draws = 0;
      for (uint32_t i = 0; i < sub->n_draws; i++) draws++;
      comp.status = LGPU_DONE_OK;
      comp.n_draws_executed = draws;
    }
  } else {
    comp.status = LGPU_DONE_OK;  // BOOT_CONFIG / FENCE: ack only at M0
  }

  // Completion is signalled in memory (G2): the record at the
  // message's fence offset, then the CT G2H message.
  struct lgpu_completion *out =
      (struct lgpu_completion *)GPU(m->fence_off);
  *out = comp;
  hal_fence();

  struct lgpu_ct_msg g;
  memset(&g, 0, sizeof(g));
  g.type = LGPU_CT_COMPLETION;
  g.seq = m->seq;
  g.fence_off = m->fence_off;
  g.token = m->token;
  g.status = comp.status;
  post_g2h(&g);

  hal_reg_write(LGPU_REG_FW_COMPLETED,
                hal_reg_read(LGPU_REG_FW_COMPLETED) + 1);
  hal_ring_g2h(m->seq);
}

int main(void) {
  hal_reg_write(LGPU_REG_IRQ_MASK, 0xFFFFFFFFu);
  hal_reg_write(LGPU_REG_FW_STATE, 1);
  hal_reg_write(LGPU_REG_BOOT_ACK, 1);

  volatile uint32_t *heartbeat =
      (volatile uint32_t *)(LGPU_REGFILE_BASE + LGPU_REG_HEARTBEAT);
  uint32_t doorbell_seen = hal_reg_read(LGPU_REG_H2G_DOORBELL);

  for (;;) {
    struct lgpu_ct_header *h = h2g_hdr();
    if (h->tail != h->head) {
      struct lgpu_ct_msg m = h2g_slots()[h->tail % LGPU_CT_N];
      hal_fence();
      h->tail = h->tail + 1;
      consume(&m);
      hal_reg_write(LGPU_REG_FW_CONSUMED,
                    hal_reg_read(LGPU_REG_FW_CONSUMED) + 1);
      hal_reg_write(LGPU_REG_H2G_STATUS, m.seq);
      doorbell_seen = hal_reg_read(LGPU_REG_H2G_DOORBELL);
    } else {
      doorbell_seen = hal_wait_h2g(doorbell_seen, heartbeat);
    }
  }
  return 0;
}
