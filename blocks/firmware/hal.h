// hal.h — firmware HAL (plan G4). The ONLY firmware code that
// touches the register page's wait mechanics. This phase's
// implementation polls; a later phase may swap in true interrupts
// behind these same functions without touching firmware logic.
#ifndef LGPU_FW_HAL_H
#define LGPU_FW_HAL_H

#include <stdint.h>
#include "../common/lgpu_block.h"

static volatile uint32_t *const hal_regs =
    (volatile uint32_t *)LGPU_REGFILE_BASE;

static inline uint32_t hal_reg_read(uint32_t off) { return hal_regs[off / 4]; }
static inline void hal_reg_write(uint32_t off, uint32_t v) {
  hal_regs[off / 4] = v;
}
static inline void hal_fence(void) { __asm__ volatile("fence rw, rw"); }

// Poll until the H2G doorbell differs from `seen`; returns the new
// doorbell value. Heartbeat advances while waiting so the host can
// tell a live-but-idle firmware from a hung one.
static inline uint32_t hal_wait_h2g(uint32_t seen, volatile uint32_t *heartbeat) {
  uint32_t v;
  uint64_t spin = 0;
  while ((v = hal_reg_read(LGPU_REG_H2G_DOORBELL)) == seen) {
    if ((++spin & 0x3FFFF) == 0) (*heartbeat)++;
  }
  return v;
}

// Raise the G2H completion path: doorbell value + aggregation bit.
// Completion itself is signalled in memory (CT G2H message +
// completion record); this only wakes the consumer (G2).
static inline void hal_ring_g2h(uint32_t seq) {
  hal_reg_write(LGPU_REG_IRQ_PENDING,
                hal_reg_read(LGPU_REG_IRQ_PENDING) | LGPU_IRQ_EXEC);
  hal_reg_write(LGPU_REG_IRQ_STATUS,
                hal_reg_read(LGPU_REG_IRQ_PENDING) &
                    hal_reg_read(LGPU_REG_IRQ_MASK));
  hal_reg_write(LGPU_REG_G2H_DOORBELL, seq);
}

#endif  // LGPU_FW_HAL_H
