/* lgpu_watch.h — fabric watch unit: shared definitions
 * (fabric stage 2; docs/spec/top/LGPU_Fabric_Communication_Spec.md §2).
 *
 * The watch unit is a block resident in the bus fabric. It
 * snoops every write transaction issued on the GPU-side bus —
 * targeting GPU space, the register page, or host space — plus
 * every firmware write reported by the Spike platform hook, and
 * compares each write's address range against a table of
 * watched ranges. A write overlapping an enabled entry trips
 * it: the unit sets the owner block's pending bit for the entry
 * and bumps the owner's wake counter. Blocks learn of trips
 * only as the return value of lgpu_bus_watch_wait() (the API
 * itself is in lgpu_bus.h, next to the bus primitives it joins).
 *
 * This header carries only definitions — the entry format, the
 * table placement and size, the backstop parameter, and the
 * boot assignment's slot numbering — so the RISC-V firmware
 * (which allocates and programs the table) and the block
 * processes share them. The Spike hook mirrors the entry
 * format and the constants it needs in riscv/devices.h, with
 * the source pinned there; this header is the original.
 */
#ifndef LGPU_WATCH_H
#define LGPU_WATCH_H

#include "lgpu_block.h"

/* The table is a fabric-owned region in GPU space — in GPU
 * space so the firmware can program it through its DRAM window
 * and Spike can read it for the snoop hook (spec §2.2). */
#define LGPU_GPU_OFF_WATCHTAB 0x3FF2000ull  // LGPU_WATCH_TABLE_SIZE entries

/* Capacity: one global pool (spec §2.3). Build-time parameter. */
#ifndef LGPU_WATCH_TABLE_SIZE
#define LGPU_WATCH_TABLE_SIZE 32u
#endif

/* The backstop (spec §2.6): lgpu_bus_watch_wait() returns 0
 * after this long with no interested trip; the block re-checks
 * its state through the bus and waits again. Correctness never
 * depends on the watch — this interval bounds the latency of
 * the one untrippable wait class (host-SW producers). */
#ifndef LGPU_WATCH_BACKSTOP_US
#define LGPU_WATCH_BACKSTOP_US 1000u
#endif

/* SH's granted watch-entry maximum, carried in the
 * LGPU_CFG_SH_WATCH_MAX register (spec §2.3): SH's full §2.7
 * wait inventory is five waits, so five is the largest
 * assignment SH can hold in this design; the boot assignment
 * grants it one (the compute-input head). */
#define LGPU_WATCH_SH_MAX 5u

/* Entry format (spec §2.2), 32 bytes. `space` carries a bus
 * space id (LGPU_BUS_HOST / LGPU_BUS_GPU / LGPU_BUS_REG); the
 * numeric values are the lgpu_space enum's plus the register
 * page's bus id, restated here so the firmware — which does
 * not include lgpu_bus.h — can program entries. */
#define LGPU_WATCH_SPACE_HOST LGPU_SPACE_HOST  // 0
#define LGPU_WATCH_SPACE_GPU  LGPU_SPACE_GPU   // 1
#define LGPU_WATCH_SPACE_REG  2                // == LGPU_BUS_REG
struct lgpu_watch_entry {
  uint32_t owner;    // enum lgpu_block_id
  uint32_t slot;     // owner's local slot number for this entry, from 0
  uint32_t space;    // bus space id (above)
  uint32_t enable;   // 0 = inert (never trips, not counted against the pool)
  uint64_t base;     // first watched byte (offset in `space`)
  uint64_t size;     // watched length in bytes (a 4-byte head word, or a whole ring)
};  // 32 bytes
_Static_assert(sizeof(struct lgpu_watch_entry) == 32,
               "watch entry size");

/* ------------------------------------------------ slot numbering
 * The boot assignment's per-owner local slots (spec §2.7's
 * watched waits). The firmware programs the entries; the owner
 * blocks pass (1u << slot) as the interest mask of
 * lgpu_bus_watch_wait(). v1/v2 block generations share block
 * ids, so the two generations' entries sit in distinct slots
 * of the same owner — only one generation runs at a time.
 *
 *   GEOM: 0 = Q_GEOM head, 1 = Q2_GEOM head,
 *         2 = SH doorbell-acknowledge word (register page)
 *   RAST: 0 = Q_RAST head, 1 = Q2_RAST head
 *   BE:   0 = Q_BE residue head, 1 = Q2_BE residue head
 *   SH:   0 = Q4_SH compute-input head
 *   TG:   0 = Q_TG head
 *
 * DMA holds no entry: its job ring's producer is host SW,
 * outside the snoop domain (spec §2.1); its wait is the
 * backstop form (interest mask 0). TEX/RT hold none: their
 * waits are tunnel pops (spec §2.7). */
#define LGPU_WATCH_GEOM_QGEOM   0u
#define LGPU_WATCH_GEOM_Q2GEOM  1u
#define LGPU_WATCH_GEOM_DB_ACK  2u
#define LGPU_WATCH_RAST_QRAST   0u
#define LGPU_WATCH_RAST_Q2RAST  1u
#define LGPU_WATCH_BE_QBE       0u
#define LGPU_WATCH_BE_Q2BE      1u
#define LGPU_WATCH_SH_Q4SH      0u
#define LGPU_WATCH_TG_QTG       0u

#define LGPU_WATCH_MASK(slot) (1u << (slot))

#endif  // LGPU_WATCH_H
