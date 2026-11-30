/* LGPU block-validation phase, milestone M5 formats: ray tracing.
 *
 * Everything in this header is NEW at M5; the pinned M0-M4 formats
 * (lgpu_block.h, lgpu_m1.h .. lgpu_m4.h) are not modified. M5 adds:
 *
 *   - the RT block (LGPU_BLK_RT, already reserved in the M0 register
 *     map) as its own process: traversal only, reached from SH by
 *     tex-class asynchronous sends (the G7 discipline, mirrored);
 *   - the ray-query request/response rings (per-warp, 32 lanes);
 *   - the Lavapipe BVH layout constants (the AS format the RT block
 *     reads; built by SW: LBVH kernels as SH-C compute + host
 *     encode/flatten, per the RT partition finding);
 *   - the v5 draw-state extension (TLAS + FS SSBO publication);
 *   - the CS descriptor push-extension convention (the LBVH kernel
 *     argument blocks are 40..72 bytes; lgpu_cs_desc.push is 16);
 *   - M5 statistics + GPU/host layout in the free tail.
 */
#ifndef LGPU_M5_H
#define LGPU_M5_H

#include "lgpu_m4.h"

// ------------------------------------------------------- GPU layout (M5)
// Free tail of GPU space: the M4 regions end at 0x3F42000 (CS_DESC:
// 16 x 512 B from 0x3F40000). The space is 64 MiB.
#define LGPU_GPU_OFF_RTREQ    0x3F50000ull  // ring hdr + 64 x lgpu_rt_req
#define LGPU_GPU_OFF_RTRESP   0x3F70000ull  // ring hdr + 64 x lgpu_rt_resp
#define LGPU_GPU_OFF_SCRATCH5 0x3F90000ull  // AS build scratch, 128 KiB
#define LGPU_SCRATCH5_SIZE    0x20000ull
#define LGPU_GPU_OFF_AS5      0x3FC0000ull  // final AS buffers (slots)
#define LGPU_AS5_SLOT_SIZE    0x10000ull    // 64 KiB per AS slot
#define LGPU_AS5_N_SLOTS      3u            // BLAS 0, BLAS 1, TLAS
#define LGPU_AS5_SLOT_BLAS0   0u
#define LGPU_AS5_SLOT_BLAS1   1u
#define LGPU_AS5_SLOT_TLAS    2u
#define LGPU_GPU_OFF_M5STAT   0x3FF0000ull  // struct lgpu_m5_stat, 4 KiB
#define LGPU_GPU_OFF_DS5EXT   0x3FF1000ull  // lgpu_draw_state5_ext staging
                                            // is inside the draw-state
                                            // area; this offset is the
                                            // MEM5/FE5 scratch copy.

// ------------------------------------------------------ host layout (M5)
// Host space is 16 MiB; the M4 areas end at 0xD00000 (CSDATA4 is
// 0x900000 + 4 MiB).
#define LGPU_HOST_OFF_SCENE5  0xD00000ull  // lgpu_scene5 (FE5)
#define LGPU_HOST_OFF_ALLOC5  0xD10000ull  // lgpu_alloc5 (MEM5)
#define LGPU_HOST_OFF_STAGE5  0xD20000ull  // MEM5 staging: AS inputs
#define LGPU_HOST_OFF_ASOUT5  0xD40000ull  // MEM5: encoded AS images
                                           // (3 slots x 64 KiB) before
                                           // migration; scratch readback
                                           // reuses STAGE5.

// ------------------------------------------------------------- RT rings
// Per-warp ray-query rings, modeled on the M2 TEX rings (same
// producer/consumer discipline: single producer SH, single consumer
// RT, head/tail in the shared ring header, doorbell via the M0
// register file, LGPU_BLK_RT). One request carries one warp's 32
// lanes of one trace.query each; lanes whose query is inactive
// (exec mask bit clear) carry tmax < tmin and are answered as misses
// without traversal (the request's active_mask says which lanes are
// live; the response's per-lane records are only meaningful there).
#define LGPU_RT_RING_N 64u
#define LGPU_WARP_LANES 32u  // architectural warp width (D-ISA-10)

struct lgpu_rt_lane_ray {
  float origin[3];
  float dir[3];
  float tmin;
  float tmax;
};  // 32 bytes

struct lgpu_rt_req {
  uint32_t magic;        // 'RTQ5'
  uint32_t request_id;   // SH-issued, echoed in the response
  uint64_t tlas_off;     // GPU offset of the TLAS buffer
  uint32_t flags;        // SPIR-V RayFlags mask values (bits [15:0]
                         // used; carried in full)
  uint32_t cull_mask;    // 8-bit ray cull mask
  uint32_t active_mask;  // lanes with a live query in this request
  uint32_t reserved0;
  struct lgpu_rt_lane_ray lanes[LGPU_WARP_LANES];
  uint32_t reserved[8];
};  // 32 + 32*32 + 32 = 1088 bytes

/* The committed hit record, one per lane: exactly the trace.query
 * summary the ISA pins for f[B..B+7] on completion (E-M5-1), plus
 * the block-internal candidate flag word. */
struct lgpu_rt_hit {
  uint32_t hit_word;   // bits [1:0]: 0 none / 1 triangle / 2 AABB;
                       // bit 8: front-face (TRACE_HIT_*)
  float t;             // committed hit t; the query's tmax on a miss
  float bary_u;        // barycentrics (v, w channels of the
  float bary_v;        // watertight test result)
  uint32_t primitive_id;
  uint32_t geometry_id;          // geometry_id_and_flags & 0xFFFFFF
  uint32_t instance_custom_index;  // & 0xFFFFFF
  uint32_t instance_node_off;    // instance node byte offset within
                                 // the TLAS buffer (0 on a miss)
};  // 32 bytes

struct lgpu_rt_resp {
  uint32_t magic;        // 'RTR5'
  uint32_t request_id;
  uint32_t status;       // LGPU_RT_STATUS_*
  uint32_t reserved0;
  struct lgpu_rt_hit lanes[LGPU_WARP_LANES];
  uint32_t reserved[12];
};  // 64 + 32*32 = 1088 bytes

#define LGPU_RT_REQ_MAGIC  0x52545135u  // 'RTQ5'
#define LGPU_RT_RESP_MAGIC 0x52545235u  // 'RTR5'
#define LGPU_RT_STATUS_OK        0u
#define LGPU_RT_STATUS_CANDIDATE 1u  // a non-committed candidate was
                                     // reached (AABB or non-opaque):
                                     // outside the pinned opaque
                                     // subset -- SH treats as a fault
#define LGPU_RT_STATUS_BAD_TLAS  2u  // tlas_off out of the AS region

/* RT block statistics (lgpu_stats of LGPU_BLK_RT in the M1 stats
 * area; c[0]/c[1]/c[4] keep the generic M1 meanings): c[0]
 * requests served (responses posted), c[1] active lanes
 * traversed, c[2] lane hits, c[3] lane misses, c[4] fault
 * responses (candidate / bad TLAS), c[5] in-flight high-water
 * mark, c[6] out-of-order completions (a response posted while
 * an earlier-ingested request was still in flight), c[7] box
 * tests (cumulative), c[8] triangle tests (cumulative), c[9]
 * instance nodes visited (cumulative). */

// ------------------------------------------------------------ BVH layout
// The Lavapipe acceleration-structure format (fork:
// src/gallium/frontends/lavapipe/lvp_acceleration_structure.h,
// verified at M5). Node references are (byte offset | type tag)
// within their AS buffer; the root ref is header_size | internal.
// The instance node's bvh_ptr is the ONE absolute field: in the
// block form it carries a GPU-space offset (in lvp it is a device
// address); MEM5's encode writes the block form.
#define LGPU_BVH_HEADER_SIZE   40u
#define LGPU_BVH_NODE_TRIANGLE 0u
#define LGPU_BVH_NODE_INTERNAL 1u
#define LGPU_BVH_NODE_INSTANCE 2u
#define LGPU_BVH_NODE_AABB     3u
#define LGPU_BVH_INVALID_NODE  0xFFFFFFFFu
#define LGPU_BVH_ROOT_NODE     (LGPU_BVH_HEADER_SIZE | LGPU_BVH_NODE_INTERNAL)

struct lgpu_bvh_header {
  float bounds_min[3];
  float bounds_max[3];
  uint32_t compacted_size;
  uint32_t serialization_size;
  uint32_t instance_count;
  uint32_t leaf_nodes_offset;
};  // 40 bytes

struct lgpu_bvh_box_node {
  float bounds_min[2][3];
  float bounds_max[2][3];
  uint32_t children[2];
};  // 56 bytes

struct lgpu_bvh_triangle_node {
  float coords[3][3];
  uint32_t padding;
  uint32_t primitive_id;
  uint32_t geometry_id_and_flags;  // geometry id low 28 bits,
                                   // flags in the upper 4;
                                   // LGPU_BVH_GEOM_OPAQUE = bit 31
};  // 48 bytes

struct lgpu_bvh_aabb_node {
  float bounds_min[3];
  float bounds_max[3];
  uint32_t primitive_id;
  uint32_t geometry_id_and_flags;
};  // 32 bytes

struct lgpu_bvh_instance_node {
  uint64_t bvh_ptr;              // block form: GPU offset of the BLAS
  uint32_t custom_instance_and_mask;  // custom index low 24 bits,
                                      // visibility mask high 8 bits
  uint32_t sbt_offset_and_flags;      // sbt offset low 24 bits,
                                      // instance flags in bits 28..31
  float wto_matrix[3][4];             // world-to-object, row-major
  uint32_t padding;
  uint32_t instance_id;
  float otw_matrix[3][4];             // object-to-world, row-major
};  // 120 bytes

#define LGPU_BVH_GEOM_OPAQUE        (1u << 31)
#define LGPU_INST_FORCE_OPAQUE      (1u << 31)
#define LGPU_INST_NO_FORCE_NOT_OPAQUE (1u << 30)
#define LGPU_INST_CULL_DISABLE      (1u << 29)
#define LGPU_INST_FLIP_FACING       (1u << 28)

// ------------------------------------------------- v5 draw-state extension
// lgpu_draw_state.reserved[2] bit: an lgpu_draw_state5_ext record is
// present in the draw-state area. Extension records stack in
// milestone order after the 128-byte draw state: the M3 const ext
// (32 B, LGPU_M3_DS_CONST) first, then this record.
#define LGPU_M5_DS_RT 0x2u  // lgpu_draw_state.reserved[2] bit

struct lgpu_draw_state5_ext {
  uint64_t tlas_off;          // GPU offset of the TLAS buffer
  uint32_t as_slot;           // param handle slot ordinal of the AS
                              // (SH publishes GPU(tlas_off) at param
                              // qword 4 + as_slot), from COMP5's
                              // bundle trailer records
  uint32_t n_ssbo;            // FS SSBO bindings published below
  uint64_t ssbo_off[8];       // GPU offsets by binding (< n slots;
                              // index = Vulkan binding)
  uint64_t cbuf1_off;         // GPU offset of the descriptor-set
                              // buffer the FS reads as cbuf 1 (the
                              // AS entry at +0, SSBO descriptor
                              // records after); SH publishes it at
                              // FS param qword 37 (const base 1)
  uint32_t reserved[4];
};  // 104 bytes

/* Bundle trailer slot records (COMP5): the M2 lgpu_tex_slot_rec
 * kind field gains kind 3 = acceleration structure. The record's
 * cbuf/offset fields carry the descriptor set / binding of the AS
 * for the record; SH does not consume trailer records (FE5/MEM5
 * turn them into the draw-state extension above). */
#define LGPU_SLOT_KIND_AS 3u

// ------------------------------------------------- CS push extension (M5)
// lgpu_cs_desc.push is 16 bytes; the Vulkan runtime's BVH build
// kernels take 40..72-byte argument blocks (buffer addresses as
// u64s). Convention (no pinned struct changed): when
// lgpu_cs_desc.reserved0 has LGPU_M5_DESC_PUSH_EXT set, the push
// bytes live in GPU space at the offset in desc.reserved[0..1]
// (a u64), with the byte length in desc.reserved[2] (<= 256); SH
// publishes a pointer to those bytes at CS param qword 32 exactly
// as for the inline form. MEM5 places the argument blocks in the
// M5 scratch/AS area and points the descs at them.
#define LGPU_M5_DESC_PUSH_EXT 0x1u  // lgpu_cs_desc.reserved0 bit

// ------------------------------------------------------------ M5 stats
/* SH trace + build statistics, at LGPU_GPU_OFF_M5STAT (the
 * lgpu_cs_stat pattern: a dedicated record, not the per-block
 * lgpu_stats area). */
struct lgpu_m5_stat {
  uint64_t trace_sends;        // trace.query sends posted by SH
  uint64_t trace_parks;        // scoreboard parks on a pending trace
                               // result (consumption side)
  uint64_t trace_hwm;          // per-warp trace outstanding
                               // high-water mark
  uint64_t trace_full_parks;   // issue-side parks: per-warp trace
                               // queue full
  uint64_t slices_while_parked;  // warp slices executed by other
                               // warps while a warp was parked on a
                               // trace result (async evidence)
  uint64_t build_dispatches;   // DISPATCH packets the firmware ran
                               // for AS-build kernels (set by MEM5's
                               // submission accounting, informational)
  uint64_t reserved[10];
};  // 128 bytes

/* Per-warp trace outstanding queue depth (SH side), beside the M3
 * tex queue depth (LGPU_TEXQ_DEPTH = 8). */
#define LGPU_RTQ_DEPTH 8u
/* RT block in-flight table depth (requests). */
#define LGPU_RT_INFLIGHT 16u

// ------------------------------------------------------------ bundle5
// COMP5 emits the four BVH build kernels into bundle5 slots (the
// M4 bundle4 region holds only two 32 KiB slots; morton_sort at
// the translator's codegen level is ~68 KiB of words). The header
// is struct lgpu_bundle4_hdr (magic LGPU_BUNDLE4_MAGIC, cs_off /
// cs_words), one kernel per 128 KiB slot. GPU space between
// CONST3 (ends 0x3510000) and BUNDLE4 (0x3600000); host staging in
// the free host tail.
#define LGPU_GPU_OFF_BUNDLE5  0x3520000ull
#define LGPU_BUNDLE5_SIZE     0x80000ull   // 512 KiB, 4 slots
#define LGPU_BUNDLE5_STRIDE   0x20000ull   // 128 KiB per kernel
#define LGPU_HOST_OFF_BUNDLE5 0xD80000ull  // 512 KiB
#define LGPU_M5_KERNEL_LEAF   0u
#define LGPU_M5_KERNEL_MORTON 1u
#define LGPU_M5_KERNEL_MAIN   2u
#define LGPU_M5_KERNEL_GEN    3u
#define LGPU_M5_N_KERNELS     4u
#define LGPU_M5_N_BUILDS      3u
#define LGPU_M5_BUILD_BLAS0   0u
#define LGPU_M5_BUILD_BLAS1   1u
#define LGPU_M5_BUILD_TLAS    2u
// CS desc indices MEM5 assigns: build * 4 + stage (leaf, morton,
// main, gen), 12 of the 16 CS_DESC slots.
#define LGPU_M5_DESC(build, stage) ((build) * 4u + (stage))

// ------------------------------------------------------------- scene5
// FE5's record of the rtquery scene + AS build descriptions. The
// build inputs (vertex arrays / instance array) are written by FE5
// into the STAGE5 host area; their GPU homes are inside SCRATCH5
// (inputs sub-area) assigned by MEM5 from the same layout math.
#define LGPU_SCENE5_MAGIC 0x354E4353u  // 'SCN5' little-endian

struct lgpu_build5 {
  uint32_t geom_type;      // 0 = triangles, 2 = instances (Vk order)
  uint32_t leaf_count;     // primitives / instances
  uint64_t data_host_off;  // build input in host STAGE5
  uint32_t data_bytes;
  uint32_t stride;         // 12 (verts) or 64 (instances)
  uint32_t scratch_bytes;  // vk build scratch size (build_state_init)
  uint32_t reserved;
};  // 32 bytes

struct lgpu_scene5 {
  uint32_t magic;
  uint32_t version;
  struct lgpu_build5 builds[LGPU_M5_N_BUILDS];
  uint32_t kernel_shared[LGPU_M5_N_KERNELS];  // SLM bytes per kernel
  float push[16];          // FS push constants (64 B, rtquery Cam)
  float clear[4];
  uint32_t verts_ssbo_floats;  // 27 (tri 9 + quad 18)
  uint32_t reserved[8];
};  // 104 + 128 + 64 + 16 + 8 + 32 = 352 bytes (approx, see assert)

// ------------------------------------------------------------- alloc5
// MEM5's allocation + submission record (the lgpu_alloc4 shape):
// SUBMISSION5 reads it (twice: the build submission, then, after
// MEM5's encode step rewrites it, the draw submission).
struct lgpu_alloc5 {
  uint64_t cmd_off;
  uint32_t cmd_len;
  uint32_t watermark;
  uint32_t n_items;    // draws + dispatches EXEC must execute
  uint32_t n_migrate;  // post-submission migrations the watermark
                       // counts (0 at M5: placements precede the
                       // post; the encode split makes it so)
};  // 24 bytes

#endif  // LGPU_M5_H
