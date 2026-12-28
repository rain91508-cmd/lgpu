/* lgpu_tg.h -- TG (tessellation generator) block formats, Q8.1 /
 * ADR-0016: dedicated TG per slice; Q8.2 / ADR-0017: L2 index
 * arena append; Q8.4 / ADR-0018: rate width parameter.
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
 * in generation order toward TES warp formation. Indices are
 * the stream PA consumes after TES, and Q8.2 ruled (a) where
 * they wait (ADR-0017): TG emits them through a small staging
 * FIFO (LGPU_TG_FIFO_DEPTH indices, burst absorption only)
 * into a per-draw L2 index arena, append-only and monotonic
 * within the draw. The arena is sized/reserved from the
 * factor-derived index-count sums before the draw, so each
 * patch's append offset is computable ahead (base + sum of
 * prior patches' counts) and PA can prefetch sequentially.
 * Index traffic is write-once/read-once sequential with no
 * reuse: arena writes are no-allocate/evict-first, never
 * through the texture or slice caches, and PA reads each
 * index once and drops it; binning stays global at PA as in
 * the existing tile flow. The request therefore carries an
 * arena descriptor (arena_base + arena_cap_indices + policy
 * flags) and indices_off is the append offset within the
 * arena, in indices -- not a GPU offset. indices_cap is the
 * patch's append window (the factor-derived count in the
 * integrated pipeline); a window outside the arena is
 * BAD_REQ, generation past the window is OVERFLOW. The
 * result reports indices_written, arena_next (the next
 * append offset, indices_off + indices_written), and the
 * staging-FIFO flush count.
 *
 * Rate width (Q8.4 ruled (b), ADR-0018): TG generation width is
 * parameterizable, 1/2/4 points/cycle, default
 * LGPU_TG_WIDTH_DEFAULT (2). The request carries the width
 * (0 = default; other values BAD_REQ); points emit in beats of
 * up to width points, indices in beats of up to 6*width (the
 * stitch sequencer issues 2*width triangles/cycle, trailing
 * point placement so the streams overlap). Beats slice the
 * scalar stream consecutively: stream content/order identical
 * at every width. The result reports the width used, the point
 * and index beat counts, and generation cycles
 * (max(point beats, index beats)). Coupled knob: SETUP
 * bandwidth LGPU_SETUP_PRIMS_PER_CYCLE (primitives/cycle,
 * default 1) -- TG produces ~2 primitives per generated point
 * at high levels, so the coupling rule width >=
 * ceil(SETUP_PRIMS_PER_CYCLE / 2) keeps TG from bottlenecking
 * geometry if SETUP widens past 1 primitive/cycle (width 2
 * covers SETUP 4, width 4 covers SETUP 8). SETUP widening
 * itself is not landed here; the parameter and the coupling
 * rule are.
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
/* Staging FIFO between TG emit and the arena append port:
 * 64 indices = 128 B, a few cache lines of burst absorption.
 * It is not index storage: full FIFOs flush sequentially to
 * the arena, the tail flushes at job end (ADR-0017). */
#define LGPU_TG_FIFO_DEPTH 64u
/* Rate parameters (Q8.4/ADR-0018), the coupled geometry
 * front-end knobs. TG width: points/cycle, 1/2/4 (core pins
 * the same default/max in lgpu_tg_core.h). SETUP bandwidth:
 * primitives/cycle. Coupling: width >= ceil(SETUP/2). */
#ifndef LGPU_TG_WIDTH_DEFAULT
#define LGPU_TG_WIDTH_DEFAULT 2
#endif
#define LGPU_TG_WIDTH_MAX 4
#define LGPU_SETUP_PRIMS_PER_CYCLE 1u
/* Arena cache-policy flags (request arena_flags). The index
 * stream has no reuse, so it must not allocate in or pollute
 * the texture/slice caches: writes are no-allocate and
 * evict-first in L2, PA consumption is read-once/drop. A
 * request without the write policy, or with unknown bits,
 * is BAD_REQ. */
#define LGPU_TG_ARENA_F_NO_ALLOCATE 0x1u
#define LGPU_TG_ARENA_F_EVICT_FIRST 0x2u
#define LGPU_TG_ARENA_F_READ_ONCE_DROP 0x4u
#define LGPU_TG_ARENA_F_REQUIRED \
  (LGPU_TG_ARENA_F_NO_ALLOCATE | LGPU_TG_ARENA_F_EVICT_FIRST)
#define LGPU_TG_ARENA_F_KNOWN \
  (LGPU_TG_ARENA_F_REQUIRED | LGPU_TG_ARENA_F_READ_ONCE_DROP)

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
  uint32_t width;       /* points/cycle 1/2/4; 0 = default */
  uint32_t factors[6];  /* f32 bits: outer[4], inner[2] */
  uint64_t points_off;  /* GPU offset, LGPU_TG_POINT_BYTES/point */
  uint32_t points_cap;  /* capacity in points */
  uint32_t reserved1;
  uint64_t indices_off; /* append offset within arena, indices */
  uint32_t indices_cap; /* append window, indices */
  uint32_t reserved2;
  uint64_t result_off;  /* GPU offset of struct lgpu_tg_result */
  uint64_t arena_base;  /* GPU offset of the L2 index arena */
  uint32_t arena_cap_indices; /* arena capacity, indices */
  uint32_t arena_flags; /* LGPU_TG_ARENA_F_* cache policy */
  uint32_t reserved[6];
}; /* 128 bytes */
_Static_assert(sizeof(struct lgpu_tg_req) == 128, "tg req stride");

#define LGPU_TG_RESULT_MAGIC 0x54475231u /* 'TGR1' */
struct lgpu_tg_result {
  uint32_t magic;
  uint32_t seq;
  uint32_t status; /* enum lgpu_tg_status */
  uint32_t n_points;
  uint32_t n_indices;      /* generated (full count on OVERFLOW) */
  uint32_t arena_next;     /* next append offset, indices */
  uint32_t indices_written; /* appended to the arena */
  uint32_t fifo_flushes;   /* staging-FIFO flushes (full + tail) */
  uint32_t width;          /* generation width used (Q8.4) */
  uint32_t point_beats;    /* point beats emitted */
  uint32_t index_beats;    /* index beats emitted */
  uint32_t cycles;         /* generation cycles: max(beats) */
  uint32_t reserved[4];
}; /* 64 bytes */
_Static_assert(sizeof(struct lgpu_tg_result) == 64, "tg result size");

#endif /* LGPU_TG_H */
