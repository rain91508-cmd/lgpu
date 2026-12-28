// lgpu_block.h — M0 pinned formats for the LGPU block-validation phase.
//
// Governing doc: docs/plans/LGPU_Block_Validation_Plan.md §3 (shared
// infrastructure), §5 (interface formats). This header is the single
// source for the M0 formats: the two memory spaces, the register
// file, the CT mailbox, and the DMA job descriptor. Host-native code
// (x86-64) and the RISC-V firmware both include it; all fields are
// fixed-width, little-endian, naturally aligned.
#ifndef LGPU_BLOCK_H
#define LGPU_BLOCK_H

#include <stdint.h>

#define LGPU_HOST_SPACE_SIZE (16ull << 20)
#define LGPU_GPU_SPACE_SIZE  (64ull << 20)

// ---------------------------------------------------------------- spaces
// GPU-space layout (offsets into the GPU backing store; the firmware
// sees GPU offset o at VA LGPU_DRAM_BASE + o).
#define LGPU_DRAM_BASE        0x80000000ull
#define LGPU_GPU_OFF_FW       0x0000000ull  // firmware image, 16 MiB
#define LGPU_GPU_OFF_CT_H2G   0x1000000ull  // CT H2G ring
#define LGPU_GPU_OFF_CT_G2H   0x1010000ull  // CT G2H ring
#define LGPU_GPU_OFF_STAGING  0x1100000ull  // submission payload staging
#define LGPU_GPU_OFF_COMPLET  0x1110000ull  // completion records
// Host-space layout.
#define LGPU_HOST_OFF_DMA_RING 0x000000ull  // DMA job ring
#define LGPU_HOST_OFF_BUILD    0x100000ull  // SUBMISSION build area
#define LGPU_HOST_OFF_READBACK 0x110000ull  // completion readback area

enum lgpu_space { LGPU_SPACE_HOST = 0, LGPU_SPACE_GPU = 1 };

// ---------------------------------------------------------- register file
// One 4 KiB page, internal to the controller, MMIO to the host (G1),
// pending/mask/status semantics (G4). The firmware reaches it at
// LGPU_REGFILE_BASE; native processes mmap the same page.
#define LGPU_REGFILE_BASE 0x10100000ull
#define LGPU_REGFILE_SIZE 4096u

enum lgpu_reg {
  LGPU_REG_MAGIC       = 0x000,  // 'LGPU', written by the harness at init
  LGPU_REG_VERSION     = 0x004,  // format version, 0x00010000
  LGPU_REG_BOOT_GO     = 0x008,  // host -> fw: 1 releases the boot hold
  LGPU_REG_BOOT_ACK    = 0x00C,  // fw -> host: 1 once firmware main runs
  LGPU_REG_H2G_DOORBELL = 0x010, // host -> fw: last posted H2G seq
  LGPU_REG_H2G_STATUS  = 0x014,  // fw: last consumed H2G seq
  LGPU_REG_G2H_DOORBELL = 0x018, // fw -> host: last posted G2H seq
  LGPU_REG_G2H_STATUS  = 0x01C,  // host: last consumed G2H seq
  LGPU_REG_IRQ_PENDING = 0x020,  // aggregation bits, set by producers
  LGPU_REG_IRQ_MASK    = 0x024,  // aggregation mask (firmware-owned)
  LGPU_REG_IRQ_STATUS  = 0x028,  // PENDING & MASK, firmware-maintained
  LGPU_REG_DMA_DOORBELL = 0x02C, // host -> DMA block: last posted job seq
  LGPU_REG_DMA_STATUS  = 0x030,  // DMA block: jobs completed (count)
  LGPU_REG_DMA_SEQ_ACK = 0x034,  // DMA block: last completed job seq
  LGPU_REG_BLOCK_DB    = 0x040,  // per-block {doorbell,status} u32 pairs
  LGPU_REG_HEARTBEAT   = 0x100,  // fw: poll-loop epoch counter
  LGPU_REG_FW_STATE    = 0x104,  // fw: 0 boot, 1 running, 2 error
  LGPU_REG_FW_CONSUMED = 0x108,  // fw: H2G messages consumed (count)
  LGPU_REG_FW_COMPLETED = 0x10C, // fw: completions written (count)
  LGPU_REG_WATCH_COMMIT = 0x110, // fw -> fabric: watch-table
                                 // generation; the fabric activates
                                 // the WATCHTAB set when this changes
                                 // (fabric spec §2.3, stage 2)
  LGPU_REG_TUN_COMMIT   = 0x114, // fw -> fabric: tunnel binding-set
                                 // generation; the fabric activates
                                 // the TUNTAB set when this changes
                                 // (fabric spec §3.3)
  LGPU_REG_WATCH_STAT   = 0x120, // per-block watch notify state:
                                 // LGPU_BLK_COUNT {pending, wake}
                                 // u32 pairs (fabric spec §2.2);
                                 // block b's pending bitmask at
                                 // +8*b, its wake counter at +8*b+4.
                                 // Written only by the fabric (the
                                 // bus snoop / the Spike hook) and
                                 // cleared bit-wise by the owner in
                                 // lgpu_bus_watch_wait().
  LGPU_CFG_SH_WATCH_MAX = 0x1A0, // fw -> SH: SH's granted watch-
                                 // entry maximum (fabric spec §2.3's
                                 // LGPU_CFG_SH_WATCH_MAX), written
                                 // by the firmware at boot and at
                                 // run-boundary reallocations
};

#define LGPU_REGFILE_MAGIC   0x4C475055u  // 'LGPU'
#define LGPU_FORMAT_VERSION  0x00010000u

// IRQ aggregation bits (G4: aggregation lives in the firmware; the
// bits are set by whichever producer owns the event, the firmware
// maintains IRQ_STATUS = PENDING & MASK).
#define LGPU_IRQ_EXEC  (1u << 0)  // firmware / EXEC events (incl. G2H)
#define LGPU_IRQ_DMA   (1u << 1)  // Copy Engine job completion
#define LGPU_IRQ_H2G   (1u << 2)  // H2G doorbell posted

// Block ids for the per-block doorbell/status array at LGPU_REG_BLOCK_DB.
enum lgpu_block_id {
  LGPU_BLK_EXEC = 0, LGPU_BLK_DMA = 1, LGPU_BLK_GEOM = 2, LGPU_BLK_RAST = 3,
  LGPU_BLK_SH = 4, LGPU_BLK_TEX = 5, LGPU_BLK_BE = 6, LGPU_BLK_RT = 7,
  LGPU_BLK_TG = 8,  // tessellation generator (ADR-0016), per slice
  LGPU_BLK_COUNT = 16
};

// ------------------------------------------------------------ CT mailbox
// CT-style circular-buffer pair in GPU DRAM (G2, GuC CT shape):
// descriptor header (head/tail) + fixed-size message entries.
#define LGPU_CT_MAGIC   0x43544C47u  // 'CTLG'
#define LGPU_CT_N       64u
#define LGPU_CT_ENT_SZ  128u

struct lgpu_ct_header {
  uint32_t magic;
  uint32_t version;
  uint32_t n_entries;
  uint32_t entry_size;
  volatile uint32_t head;  // producer: next slot to fill
  volatile uint32_t tail;  // consumer: next slot to drain
  uint32_t reserved[10];
};  // 64 bytes

enum lgpu_ct_type {
  LGPU_CT_SUBMIT     = 1,
  LGPU_CT_BOOT_CONFIG = 2,
  LGPU_CT_COMPLETION = 3,  // G2H only
  LGPU_CT_FENCE      = 4,
};

struct lgpu_ct_msg {
  uint32_t type;
  uint32_t seq;
  uint64_t payload_off;   // GPU-space offset of the payload
  uint32_t payload_len;
  uint32_t flags;
  uint64_t fence_off;     // GPU-space offset of the completion record
  uint64_t token;         // opaque submitter token, echoed in completion
  uint32_t status;
  uint32_t reserved0;
  uint64_t reserved1[3];
  uint64_t reserved2[7];
};  // 128 bytes

// ------------------------------------------------------- submission payload
#define LGPU_SUBMIT_MAGIC 0x5355424Du  // 'SUBM'
enum lgpu_submit_opcode { LGPU_SUBMIT_NULL = 0 };

struct lgpu_submission {
  uint32_t magic;
  uint32_t version;
  uint32_t opcode;
  uint32_t n_draws;
  uint64_t token;
  uint32_t reserved[10];
};  // 64 bytes

#define LGPU_COMPLETE_MAGIC 0x444F4E45u  // 'DONE'
enum lgpu_complete_status { LGPU_DONE_OK = 0, LGPU_DONE_BAD_MAGIC = 1 };

struct lgpu_completion {
  uint32_t magic;
  uint32_t version;
  uint32_t status;
  uint32_t n_draws_executed;
  uint64_t token;
  uint64_t seq;
  uint32_t reserved[8];
};  // 64 bytes

// ------------------------------------------------------------- DMA service
// Job ring in host space. The Copy Engine is the only process that
// maps both spaces; every cross-space byte moves inside a job here
// and is written to the audit log.
#define LGPU_DMA_MAGIC 0x444D4152u  // 'DMAR'
#define LGPU_DMA_N     64u

enum lgpu_dma_op {
  LGPU_DMA_COPY = 1,     // space->space byte copy
  LGPU_DMA_FILL = 2,     // fill one space region with fill_byte
  LGPU_DMA_CT_POST = 3,  // copy payload host->GPU staging AND post the
                         // given CT message into the H2G ring (the G1
                         // realization of a CT enqueue: the host has no
                         // GPU mapping, so the post itself is a DMA job)
  LGPU_DMA_CT_ACK = 4,   // advance the G2H ring tail to its head
};

enum lgpu_dma_status { LGPU_JOB_PENDING = 0, LGPU_JOB_DONE = 1, LGPU_JOB_ERROR = 2 };
enum lgpu_requester { LGPU_REQ_SUBMISSION = 1, LGPU_REQ_MEM = 2, LGPU_REQ_HARNESS = 3 };

struct lgpu_dma_job {
  uint32_t op;
  uint32_t seq;
  uint32_t src_space;
  uint32_t dst_space;
  uint64_t src_off;
  uint64_t dst_off;
  uint64_t len;
  uint32_t requester;
  volatile uint32_t status;
  uint32_t fill_byte;
  // CT_POST payload: the message to post (copied into the H2G ring).
  struct lgpu_ct_msg ct_msg;
  uint32_t reserved[2];
};

struct lgpu_dma_header {
  uint32_t magic;
  uint32_t version;
  uint32_t n_entries;
  uint32_t entry_size;
  volatile uint32_t head;
  volatile uint32_t tail;
  uint32_t reserved[10];
};  // 64 bytes

#endif  // LGPU_BLOCK_H
