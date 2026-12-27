// lgpu_m4.h — M4 pinned formats for the LGPU block-validation phase.
//
// Governing doc: docs/plans/LGPU_Block_Validation_Plan.md §5 (formats
// owned by M4: the DMA job descriptor's full form, the CS dispatch
// token) and §6 M4. Builds on lgpu_block.h (M0), lgpu_m1.h,
// lgpu_m2.h, lgpu_m3.h — those headers are untouched; everything
// here is new: the compute (CS) dispatch path through the same
// submission/CT/fence machinery, the workgroup launch state, the
// SLM region, and the Copy Engine's full job set.
//
// The compute path, end to end:
//   FE4 captures the workload's dispatch state (grid, workgroup
//     size, SLM size, SSBO bindings, push constants) as data;
//   COMP4 captures the translator's CS word stream per kernel into
//     a bundle4 (the only shader form, as everywhere in the phase);
//   MEM4 builds lgpu_cs_desc records (control structures) in GPU
//     space and places them in place; the BULK buffers (the SAXPY /
//     reduction arrays) start in host space and migrate to GPU
//     space inside Copy Engine jobs — jobs the FIRMWARE orders:
//     the submission carries a DMA watermark (the LGPU_REG_DMA_STATUS
//     value that must be reached) and EXEC does not execute a
//     DISPATCH until the Copy Engine's completed-job count reaches
//     it. MEM posts the bulk migrations AFTER the submission is
//     posted, so the wait is the ordering mechanism, not a formality
//     (the firmware records the counts it observed in lgpu_cs_stat);
//   EXEC (firmware) decodes LGPU_PKT4_DISPATCH packets and issues
//     workgroups to SH over the Q4_SH ring in batches of
//     LGPU_M4_BATCH — the D3 quantum: a graphics pass and compute
//     dispatches in one stream interleave at packet/batch
//     boundaries, the tile phase draining as at M2;
//   SH executes one workgroup per Q4_SH request: its warps run on
//     the extracted interpreter under the cooperative generation
//     scheduler (the sim CS shim's protocol, S4): a warp runs only
//     when its bar.wg arrival count equals the current generation;
//     when every live warp has arrived or finished, the generation
//     releases. SLM is a GPU-space region per workgroup
//     (LGPU_GPU_OFF_CS_SLM), reached through the ISA aperture
//     0xFFFE_0000_0000 + [0, shared_size).
//
// Workgroup -> core placement is harness configuration, as
// replication was at M0: this phase has ONE SH process (one core
// complex), so every workgroup lands on it; the D3 batch is the
// only scheduling quantum. The descriptor heap the kernel reads
// through param qword 33 is launch state SH builds per dispatch
// in LGPU_GPU_OFF_CS_HEAP from the desc record it fetched in
// place: {u64 base (SH-space pointer), u64 num_elements} per
// SSBO binding, the lp_jit_buffer shape of the sim (S4).
#ifndef LGPU_M4_H
#define LGPU_M4_H

#include "lgpu_m3.h"

// ------------------------------------------------------- GPU layout (M4)
// The free tail of GPU space (CONST3 ends at 0x3510000; the space
// is 64 MiB). CS_IN is shared by both gate workloads: the
// reduction's input stream IS SAXPY's x stream (compute_pattern
// stream 1 — see tests/workloads/reduce.c), so one 4 MiB input
// buffer serves both dispatches.
#define LGPU_GPU_OFF_BUNDLE4  0x3600000ull  // CS bundles, 64 KiB
#define LGPU_BUNDLE4_SIZE     0x10000ull
#define LGPU_BUNDLE4_STRIDE   0x8000ull    // per-kernel slot in BUNDLE4
#define LGPU_GPU_OFF_Q4_SH    0x3610000ull  // 1024 x 256 B CS wg ring
#define LGPU_Q4_SH_N          1024u
#define LGPU_GPU_OFF_CS_IN    0x3700000ull  // stream-1 inputs, 4 MiB
#define LGPU_GPU_OFF_CS_Y     0x3B00000ull  // SAXPY y (in/out), 4 MiB
#define LGPU_GPU_OFF_CS_OUT   0x3F00000ull  // reduction partials, 64 KiB
#define LGPU_GPU_OFF_CS_HEAP  0x3F10000ull  // SSBO descriptor heap, 4 KiB
#define LGPU_GPU_OFF_CS_SLM   0x3F20000ull  // per-workgroup SLM, 64 KiB
#define LGPU_GPU_OFF_CS_STAT  0x3F30000ull  // struct lgpu_cs_stat, 4 KiB
#define LGPU_GPU_OFF_CS_DESC  0x3F40000ull  // lgpu_cs_desc records
#define LGPU_CS_DESC_N        16u
#define LGPU_CS_DESC_STRIDE   512u          // sizeof(lgpu_cs_desc)
#define LGPU_M4_MAX_KERNELS   (LGPU_BUNDLE4_SIZE / LGPU_BUNDLE4_STRIDE)
#define LGPU_CS_N_ELEMS       1048576u      // gate workloads' array size
#define LGPU_CS_BUF_BYTES     (LGPU_CS_N_ELEMS * 4u)  // 4 MiB

// ------------------------------------------------------ host layout (M4)
#define LGPU_HOST_OFF_SCENE4  0x800000ull  // lgpu_scene4 (FE4)
#define LGPU_HOST_OFF_BUNDLE4 0x810000ull  // bundle4 area (COMP4)
#define LGPU_HOST_OFF_PKTS4   0x820000ull  // REC4 packets + fixups
#define LGPU_HOST_OFF_ALLOC4  0x830000ull  // lgpu_alloc4 (MEM4)
#define LGPU_HOST_OFF_STAGE4  0x840000ull  // MEM4 staging (stream + descs)
#define LGPU_HOST_OFF_CSDATA4 0x900000ull  // bulk staging, 4 MiB: FE4
                                           // fills it with one pattern
                                           // stream; MEM4 migrates it;
                                           // readback reuses it.

// ------------------------------------------------------------ submission
// Submission payload: the M0 struct lgpu_submission with opcode
// LGPU_SUBMIT_OP_DISPATCH. cmd_off/cmd_len ride in reserved[0..2]
// as at M1/M2; reserved[3] carries the DMA watermark (below);
// n_draws carries the expected executed-item count (DRAW packets
// + DISPATCH packets), verified by the firmware.
#define LGPU_SUBMIT_OP_DISPATCH 3u
#define LGPU_SUB_DMA_WATERMARK(r) ((r)[3])

// The DMA watermark: the value LGPU_REG_DMA_STATUS (Copy Engine
// jobs completed, a global count maintained by the DMA block)
// must reach before EXEC executes the stream's first DISPATCH.
// MEM4 computes it as (DMA_STATUS after its synchronous staging
// placements) + 1 (the submission's own CT_POST job) + (the number
// of bulk migration jobs MEM4 posts after the submission). The
// firmware records the status it saw at consume time and at
// dispatch time in lgpu_cs_stat — the gate's evidence that the
// wait engaged (consume < watermark <= dispatch).

// ------------------------------------------------------------- packets
// The v1/v2 packet opcodes keep their meaning; M4 adds one packet
// to the stream language. DISPATCH may appear in any M4 stream,
// including interleaved with the v2 draw packets (D3).
enum lgpu_pkt4_op {
  LGPU_PKT4_DISPATCH = 12,  // a = GPU offset of the lgpu_cs_desc
                            // (fixup object LGPU_OBJ_CSDESC on the
                            // desc index FE4 records)
};
enum lgpu_fixup4_obj { LGPU_OBJ_CSDESC = 5 };  // field <- CS_DESC + idx*512

// ------------------------------------------------------------- bundle4
// CS shader bundle: COMP4's capture of one kernel's translated
// word stream. Header + words; the launch shape (grid / wg / SLM /
// bindings / push) lives in the desc record, not here — the same
// split as graphics (bundle = words; draw state = launch state).
#define LGPU_BUNDLE4_MAGIC 0x424E4434u  // 'BND4'
struct lgpu_bundle4_hdr {
  uint32_t magic;
  uint32_t version;
  uint32_t cs_off;      // byte offset of CS words from bundle start
  uint32_t cs_words;
  uint32_t reserved[12];
};  // 64 bytes
_Static_assert(sizeof(struct lgpu_bundle4_hdr) == 64, "bundle4 hdr size");

// --------------------------------------------------------- CS descriptor
// The dispatch control structure. MEM4 builds one per dispatch in
// GPU space (LGPU_GPU_OFF_CS_DESC + idx * 512); the firmware reads
// it in place to run the dispatch, and SH reads it in place at
// workgroup launch (the G2 in-place fetch of control structures,
// exercised deliberately: no per-workgroup copy of the bindings
// exists anywhere — SH translates the record's GPU offsets to its
// own mapping when it builds the param block / descriptor heap).
#define LGPU_CS_DESC_MAGIC 0x43534434u  // 'CSD4'
#define LGPU_CS_MAX_SSBO 8u             // bindings per desc record
struct lgpu_cs_bind {
  uint64_t buf_off;        // GPU-space offset of the buffer
  uint64_t num_elements;   // f32 elements (the lp_jit_buffer shape)
};  // 16 bytes
struct lgpu_cs_desc {
  uint32_t magic;
  uint32_t version;
  uint64_t bundle_off;     // GPU offset of the lgpu_bundle4_hdr
  uint32_t grid[3];        // workgroups per dimension
  uint32_t wg[3];          // invocations per workgroup per dimension
  uint32_t shared_size;    // SLM bytes per workgroup
  uint32_t n_ssbo;         // <= LGPU_CS_MAX_SSBO
  uint32_t push_bytes;     // valid bytes in push[]
  uint32_t reserved0;
  struct lgpu_cs_bind ssbo[LGPU_CS_MAX_SSBO];
  uint8_t push[16];        // push constants; SH publishes param
                           // qword 32 = a pointer to these bytes
                           // in place (the record's own storage)
  uint32_t reserved[78];
};  // 512 bytes
_Static_assert(sizeof(struct lgpu_cs_desc) == 512, "cs desc size");

// ------------------------------------------------------- dispatch token
// SH workgroup request (firmware -> SH), ring Q4_SH: one request
// is ONE workgroup — the bar.wg scope and the D3 batch quantum's
// unit. Workgroup batches (D3) are runs of these on the ring.
struct lgpu_sh4_req {
  uint32_t type;      // 1 = CS workgroup
  uint32_t seq;       // per-stream dispatch sequence (firmware)
  uint64_t desc_off;  // the lgpu_cs_desc (fetched in place by SH)
  uint32_t wgid[3];   // this workgroup's ID in the grid
  uint32_t wg_linear; // linear workgroup ID (the kernel's a1)
  uint32_t reserved[56];
};  // 256 bytes
_Static_assert(sizeof(struct lgpu_sh4_req) == 256, "sh4 req stride");
#define LGPU_SH4_CS_WG 1u

// ------------------------------------------------------------- CS status
// CS execution counters + the firmware's watermark evidence, in
// GPU space at LGPU_GPU_OFF_CS_STAT. Written by SH (wg_done /
// warps / barriers / slices) and by the firmware (fw_*); read by
// the harness after the run. wg_done is the firmware's drain
// counter for a dispatch: it waits for wg_done to advance by the
// batch size before issuing the next batch.
struct lgpu_cs_stat {
  volatile uint64_t wg_done;   // workgroups completed by SH
  uint64_t warps;              // CS warps executed
  uint64_t barriers;           // bar.wg generations released
  uint64_t slices;             // warp slices run by the CS scheduler
  uint32_t fw_watermark;       // watermark from the last DISPATCH
                               // submission (0 = none)
  uint32_t fw_status_consume;  // DMA_STATUS when it was consumed
  uint32_t fw_status_dispatch; // DMA_STATUS when the first
                               // DISPATCH executed (>= watermark)
  uint32_t fw_wait_polls;      // watermark wait loop iterations
  uint32_t reserved[4];
};  // 64 bytes
_Static_assert(sizeof(struct lgpu_cs_stat) == 64, "cs stat size");

// ------------------------------------------------------------ parameters
// D3 batch quantum: workgroups EXEC issues to SH before draining
// the batch (a harness configuration value, like M0 replication).
#define LGPU_M4_BATCH        256u
// Workgroup shape caps for the SH CS executor (the gate kernels
// use 256 invocations = 8 warps, 1024 B SLM).
#define LGPU_M4_MAX_WG_INV   1024u
#define LGPU_M4_MAX_WG_WARPS (LGPU_M4_MAX_WG_INV / 32u)  // 32
#define LGPU_M4_SLM_MAX      0x10000u                    // 64 KiB
#define LGPU_M4_CS_STACK_PER_LANE (64 * 1024)

// ------------------------------------------------------------ FE4 scene
// FE4's workload capture in host space: one record per dispatch
// the run will make. Buffer ids name the pinned GPU regions.
enum lgpu_cs_buf { LGPU_CSBUF_IN = 0, LGPU_CSBUF_Y = 1, LGPU_CSBUF_OUT = 2 };
#define LGPU_SCENE4_MAGIC 0x53434E34u  // 'SCN4'
struct lgpu_dispatch4 {
  uint32_t kernel;       // bundle4 slot index (0 = first kernel)
  uint32_t grid[3];
  uint32_t wg[3];
  uint32_t shared_size;
  uint32_t n_ssbo;
  uint32_t push_bytes;
  struct { uint32_t buffer_id; uint32_t num_elements; } ssbo[LGPU_CS_MAX_SSBO];
  uint8_t push[16];
  uint32_t reserved[10];
};  // 160 bytes
struct lgpu_scene4 {
  uint32_t magic;
  uint32_t version;
  uint32_t n_dispatch;
  uint32_t reserved0;
  struct lgpu_dispatch4 disp[4];
  uint32_t reserved[20];
};  // 736 bytes
_Static_assert(sizeof(struct lgpu_dispatch4) == 160, "dispatch4 size");
_Static_assert(sizeof(struct lgpu_scene4) == 736, "scene4 size");

// MEM4 allocation table (host space): what SUBMIT4 needs.
struct lgpu_alloc4 {
  uint64_t cmd_off;        // GPU offset of the final packet stream
  uint32_t cmd_len;
  uint32_t watermark;      // DMA watermark for the submission
  uint32_t n_items;        // expected executed items (draws+dispatches)
  uint32_t n_migrate;      // bulk migration jobs posted post-submission
  uint64_t reserved[6];
};  // 72 bytes
_Static_assert(sizeof(struct lgpu_alloc4) == 72, "alloc4 size");

// ------------------------------------------------- DMA full form (M4)
// The DMA job descriptor's full job set (plan §3.4/§5: M0 minimal,
// M4 full): COPY (buffer<->buffer), FILL, CT_POST, CT_ACK, and —
// new at M4 — COPY_PITCH, the buffer<->image form with pitch /
// layout conversion: rows of row_bytes copied between regions
// whose row pitches differ (either space on either side). The
// pinned lgpu_dma_job does not grow: COPY_PITCH's parameters ride
// in the job's ct_msg payload area, reinterpreted for non-CT ops
// as the extended parameter block (the same discipline as M3's
// tex.store marshaling inside the pinned tex request).
#define LGPU_DMA_COPY_PITCH 5u
struct lgpu_dma_pitch {
  uint32_t row_bytes;   // bytes per row (the common extent)
  uint32_t rows;        // rows to copy
  uint32_t src_pitch;   // source row stride in bytes
  uint32_t dst_pitch;   // destination row stride in bytes
};  // 16 bytes, at the job's ct_msg offset; job.len = rows*row_bytes
// (the payload bytes moved — audit accounting stays exact).

#endif  // LGPU_M4_H
