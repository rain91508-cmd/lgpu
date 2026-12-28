/* lgpu_tg.h -- TG (tessellation generator) block formats, Q8.1 /
 * ADR-0016: dedicated scalar TG per slice.
 *
 * TG sits in the slice Geometry Front-End between TCS and TES
 * (HW architecture section 3.1). The firmware posts one job per
 * patch on the Q_TG ring in GPU memory and rings the TG doorbell
 * (LGPU_BLK_TG); TG streams the generated domain points and
 * indices into the job's GPU-memory output buffers and posts
 * completion in its doorbell-status word, which the firmware
 * polls (the standing block discipline: MMIO doorbell + GPU
 * memory, no direct calls). The result record carries counts
 * and status.
 *
 * Output sizing (Q8 pricing): levels clamp to [1, 64]; the
 * worst patch (quad L=64) generates 4225 points (8 B each:
 * u, v f32) + 24576 indices (2 B each, u16 -- indices are
 * patch-local and bounded by the point count). Points stream
 * in generation order toward TES warp formation; indices are
 * the stream PA consumes after TES. Where the index stream
 * waits in the integrated pipeline (L2 arena vs on-chip FIFO
 * vs PA regeneration) is Q8.2, still open: this format names
 * job-addressed GPU-memory buffers and does not prejudge it.
 *
 * Mode encodings are the TG core's (blocks/geom/lgpu_tg_core.h):
 * spacing is the partitioning enum (0 integer/equal, 1 pow2,
 * 2 fractional-odd, 3 fractional-even), output_prim 0 point,
 * 1 line, 2 triangle-cw, 3 triangle-ccw. Factors are f32 bit
 * patterns: outer[4] + inner[2] (quad uses all six, tri
 * outer[0..2] + inner[0], isoline outer[0] = line density,
 * outer[1] = line detail -- the host generator's argument
 * order). A culled patch (any outer factor <= 0 or NaN)
 * completes with zero points and zero indices.
 */
#ifndef LGPU_TG_H
#define LGPU_TG_H

#include "lgpu_m1.h"

/* GPU layout: the free tail past TUNSTAT (0x3FF4000 + 24*32 B).
 * Ring header + 16 x 128 B requests. Output buffers are
 * job-addressed; the checker places them in the arena2 region. */
#define LGPU_GPU_OFF_Q_TG 0x3FF5000ull
#define LGPU_TG_RING_N 16u

#define LGPU_TG_MAX_POINTS 4225u   /* quad L=64: 65 x 65 */
#define LGPU_TG_MAX_INDICES 24576u /* quad L=64: 64*64*2 tri */
#define LGPU_TG_POINT_BYTES 8u     /* u, v f32 */
#define LGPU_TG_INDEX_BYTES 2u     /* u16, patch-local */

enum lgpu_tg_domain {
  LGPU_TG_DOMAIN_QUAD = 0,
  LGPU_TG_DOMAIN_TRI = 1,
  LGPU_TG_DOMAIN_ISOLINE = 2
};

enum lgpu_tg_status {
  LGPU_TG_STATUS_OK = 0,
  LGPU_TG_STATUS_BAD_REQ = 1,  /* malformed job; nothing written */
  LGPU_TG_STATUS_OVERFLOW = 2, /* output capacity below generation */
  LGPU_TG_STATUS_CORE_ERROR = 3
};

/* TG request (firmware -> TG), ring Q_TG. */
struct lgpu_tg_req {
  uint32_t type;        /* 1 = tessellate one patch */
  uint32_t seq;
  uint32_t domain;      /* enum lgpu_tg_domain */
  uint32_t spacing;     /* core partitioning enum */
  uint32_t output_prim; /* core output-prim enum */
  uint32_t reserved0;
  uint32_t factors[6];  /* f32 bits: outer[4], inner[2] */
  uint64_t points_off;  /* GPU offset, LGPU_TG_POINT_BYTES/point */
  uint32_t points_cap;  /* capacity in points */
  uint32_t reserved1;
  uint64_t indices_off; /* GPU offset, LGPU_TG_INDEX_BYTES/index */
  uint32_t indices_cap; /* capacity in indices */
  uint32_t reserved2;
  uint64_t result_off;  /* GPU offset of struct lgpu_tg_result */
  uint32_t reserved[10];
}; /* 128 bytes */
_Static_assert(sizeof(struct lgpu_tg_req) == 128, "tg req stride");

#define LGPU_TG_RESULT_MAGIC 0x54475231u /* 'TGR1' */
struct lgpu_tg_result {
  uint32_t magic;
  uint32_t seq;
  uint32_t status; /* enum lgpu_tg_status */
  uint32_t n_points;
  uint32_t n_indices;
  uint32_t reserved[11];
}; /* 64 bytes */
_Static_assert(sizeof(struct lgpu_tg_result) == 64, "tg result size");

#endif /* LGPU_TG_H */
