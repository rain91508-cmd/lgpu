// lgpu_tg.c -- TG block: dedicated tessellation generator
// (Q8.1 ruled (a), ADR-0016; index carriage Q8.2 ruled (a),
// ADR-0017; rate width Q8.4 ruled (b), ADR-0018). One
// instance per slice in the
// architecture; the block model launches one (slice id argv[3],
// default 0).
//
// Interfacing per the block rules: the firmware posts per-patch
// jobs (struct lgpu_tg_req) on the Q_TG ring in GPU memory and
// rings the TG doorbell; TG consumes the ring, streams domain
// points (8 B: u, v f32) into the job's GPU-memory buffer in
// generation order, and appends indices (2 B u16, patch-local)
// through the 64-index staging FIFO into the per-draw L2 index
// arena at the job's append offset (sequential writes only,
// no-allocate/evict-first policy from the arena descriptor),
// writes the
// result record, and posts the job seq in its doorbell-status
// word for the firmware to poll. No direct calls either way.
//
// The generator is the FXP 15.16 core of lgpu_tg_core.h --
// integer datapath, reciprocal LUT, ring stitch sequencer;
// factor clamp/ceil/parity are integer bit work, so TG has no
// FP and links no SoftFloat. Rate width is parameterizable
// 1/2/4 points/cycle (request width, 0 = default 2; Q8.4
// ruled (b) against the scalar recommendation): points arrive
// at the sink in beats of up to width, indices in beats of up
// to 6*width, consecutive slices of the scalar stream, so
// output is bit-identical at every width; the result reports
// beat counts and generation cycles. This model is functional;
// silicon replicates the point-placement lanes and unrolls
// stitch issue to 2*width triangles/cycle (core header). State
// is the core's factor contexts + sequencer counters (sub-KB):
// points and indices stream out, nothing materializes
// worst-case buffers.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#include "../common/lgpu_tg.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"
#include "lgpu_tg_core.h"

/* The format header and the core pin the same maxima. */
_Static_assert(LGPU_TG_MAX_POINTS == 4225, "tg max points");
_Static_assert(LGPU_TG_MAX_INDICES == 24576, "tg max indices");

static uint64_t stats_off;
static uint64_t stat_get(unsigned i) {
  return lgpu_bus_rd64(LGPU_BUS_GPU,
                       stats_off + offsetof(struct lgpu_stats, c) + 8u * i);
}
static void stat_set(unsigned i, uint64_t v) {
  lgpu_bus_wr64(LGPU_BUS_GPU,
                stats_off + offsetof(struct lgpu_stats, c) + 8u * i, v);
}
static void stat_inc(unsigned i) { stat_set(i, stat_get(i) + 1); }
static void stat_add(unsigned i, uint64_t d) {
  stat_set(i, stat_get(i) + d);
}

/* Emit sink: points stream into the job's GPU-memory buffer;
 * indices collect in the staging FIFO and flush sequentially
 * to the L2 index arena (full FIFO, plus the tail at job
 * end). Capacity is checked per emit; overflow drops the
 * write and flags the job (the counts in the result still
 * report generation, arena_next advances only by what was
 * written). */
struct tg_sink {
  uint64_t points_off;
  uint32_t points_cap;
  uint64_t arena_base;   /* GPU offset of the arena */
  uint64_t append_off;   /* append offset within arena, indices */
  uint32_t indices_cap;  /* append window, indices */
  uint32_t n_points;
  uint32_t n_indices;    /* generated */
  uint32_t written;      /* appended to the arena */
  uint32_t fifo_flushes;
  uint16_t fifo[LGPU_TG_FIFO_DEPTH];
  uint32_t fifo_n;
  int overflow;
};

static void tg_fifo_flush(struct tg_sink *s) {
  if (s->fifo_n == 0)
    return;
  lgpu_bus_write(LGPU_BUS_GPU,
                 s->arena_base +
                     (s->append_off + s->written) * LGPU_TG_INDEX_BYTES,
                 s->fifo, (size_t)s->fifo_n * LGPU_TG_INDEX_BYTES);
  s->written += s->fifo_n;
  s->fifo_n = 0;
  s->fifo_flushes++;
}

/* Beat sinks (Q8.4): a beat is up to width points / 6*width
 * indices, a consecutive slice of the scalar stream. Capacity
 * is checked per element, exactly as the scalar form: a beat
 * straddling the capacity writes its in-capacity prefix and
 * flags overflow. */
static void tg_emit_points(void *ctx, const uint32_t *uv, int n) {
  struct tg_sink *s = ctx;
  for (int i = 0; i < n; i++) {
    if (s->n_points >= s->points_cap) {
      s->overflow = 1;
    } else {
      lgpu_bus_write(LGPU_BUS_GPU,
                     s->points_off +
                         (uint64_t)s->n_points * LGPU_TG_POINT_BYTES,
                     uv + 2 * i, LGPU_TG_POINT_BYTES);
    }
    s->n_points++;
  }
}

static void tg_emit_indices(void *ctx, const uint32_t *indices, int n) {
  struct tg_sink *s = ctx;
  for (int i = 0; i < n; i++) {
    if (s->n_indices >= s->indices_cap) {
      s->overflow = 1;
    } else {
      s->fifo[s->fifo_n++] = (uint16_t)indices[i];
      if (s->fifo_n == LGPU_TG_FIFO_DEPTH)
        tg_fifo_flush(s);
    }
    s->n_indices++;
  }
}

static int req_valid(const struct lgpu_tg_req *q) {
  if (q->type != 1 || q->domain > LGPU_TG_DOMAIN_ISOLINE ||
      q->spacing > LGPU_TG_PART_FRACTIONAL_EVEN ||
      q->output_prim > LGPU_TG_OUT_TRIANGLE_CCW)
    return 0;
  /* Rate width (Q8.4): 0 = default, else 1/2/4 points/cycle. */
  if (q->width != 0 && q->width != 1 && q->width != 2 && q->width != 4)
    return 0;
  if (q->points_cap > LGPU_TG_MAX_POINTS ||
      q->indices_cap > LGPU_TG_MAX_INDICES)
    return 0;
  /* Arena descriptor (ADR-0017): the append window
   * [indices_off, indices_off + indices_cap) must lie inside
   * the arena, the arena itself inside GPU memory, and the
   * cache policy must be the no-allocate/evict-first form. */
  if ((q->arena_flags & LGPU_TG_ARENA_F_KNOWN) != q->arena_flags ||
      (q->arena_flags & LGPU_TG_ARENA_F_REQUIRED) !=
          LGPU_TG_ARENA_F_REQUIRED)
    return 0;
  if (q->indices_off > q->arena_cap_indices ||
      q->indices_cap > q->arena_cap_indices - q->indices_off)
    return 0;
  if (!lgpu_bus_range_ok(LGPU_BUS_GPU, q->points_off,
                         (uint64_t)q->points_cap * LGPU_TG_POINT_BYTES) ||
      !lgpu_bus_range_ok(LGPU_BUS_GPU, q->arena_base,
                         (uint64_t)q->arena_cap_indices *
                             LGPU_TG_INDEX_BYTES) ||
      !lgpu_bus_range_ok(LGPU_BUS_GPU, q->result_off,
                         sizeof(struct lgpu_tg_result)))
    return 0;
  return 1;
}

static void do_job(const struct lgpu_tg_req *q) {
  struct lgpu_tg_result res;
  memset(&res, 0, sizeof(res));
  res.magic = LGPU_TG_RESULT_MAGIC;
  res.seq = q->seq;
  res.status = LGPU_TG_STATUS_OK;

  if (!req_valid(q)) {
    res.status = LGPU_TG_STATUS_BAD_REQ;
    /* Nothing appended: the append point is unchanged. */
    res.arena_next =
        q->indices_off <= 0xFFFFFFFFull ? (uint32_t)q->indices_off : 0;
    stat_inc(LGPU_STAT_ERR);
    /* The result record itself may be the bad field; only write
     * it when its own range is sound. */
    if (lgpu_bus_range_ok(LGPU_BUS_GPU, q->result_off, sizeof(res)))
      lgpu_bus_write(LGPU_BUS_GPU, q->result_off, &res, sizeof(res));
    lgpu_bus_fence();
    return;
  }

  struct tg_sink sink;
  memset(&sink, 0, sizeof(sink));
  sink.points_off = q->points_off;
  sink.points_cap = q->points_cap;
  sink.arena_base = q->arena_base;
  sink.append_off = q->indices_off;
  sink.indices_cap = q->indices_cap;
  struct lgpu_tg tg;
  lgpu_tg_init(&tg, (enum lgpu_tg_partitioning)q->spacing,
               (enum lgpu_tg_output_prim)q->output_prim, (int)q->width,
               &sink, tg_emit_points, tg_emit_indices);
  switch (q->domain) {
  case LGPU_TG_DOMAIN_QUAD:
    lgpu_tg_tessellate_quad(&tg, q->factors[0], q->factors[1],
                            q->factors[2], q->factors[3], q->factors[4],
                            q->factors[5]);
    break;
  case LGPU_TG_DOMAIN_TRI:
    lgpu_tg_tessellate_tri(&tg, q->factors[0], q->factors[1],
                           q->factors[2], q->factors[4]);
    break;
  default: /* isoline: outer[0] density, outer[1] detail */
    lgpu_tg_tessellate_isoline(&tg, q->factors[0], q->factors[1]);
    break;
  }

  res.width = (uint32_t)tg.m_Width;
  res.point_beats = (uint32_t)tg.m_PointBeats +
                    (tg.m_PointBeatN ? 1u : 0u);
  res.index_beats = (uint32_t)tg.m_IndexBeats +
                    (tg.m_IndexBeatN ? 1u : 0u);
  res.cycles = (uint32_t)lgpu_tg_flush_beats(&tg);
  tg_fifo_flush(&sink); /* tail */
  res.n_points = (uint32_t)tg.m_NumPoints;
  res.n_indices = (uint32_t)tg.m_NumIndices;
  res.indices_written = sink.written;
  res.arena_next = (uint32_t)(q->indices_off + sink.written);
  res.fifo_flushes = sink.fifo_flushes;
  if (tg.m_Error ||
      sink.n_points != res.n_points || sink.n_indices != res.n_indices)
    res.status = LGPU_TG_STATUS_CORE_ERROR;
  else if (sink.overflow)
    res.status = LGPU_TG_STATUS_OVERFLOW;
  if (res.status != LGPU_TG_STATUS_OK)
    stat_inc(LGPU_STAT_ERR);
  lgpu_bus_write(LGPU_BUS_GPU, q->result_off, &res, sizeof(res));
  lgpu_bus_fence();
  stat_inc(LGPU_STAT_REQ);
  stat_add(LGPU_STAT_ITEMS, res.n_points);
  stat_add(LGPU_STAT_TILES, res.n_indices); /* TG: indices generated */
}

int main(int argc, char **argv) {
  if (argc < 3 || argc > 4) {
    LGPU_ERR("usage: lgpu_tg <gpu_space> <regfile> [slice]\n");
    return 2;
  }
  const unsigned slice = argc == 4 ? (unsigned)atoi(argv[3]) : 0;
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG, NULL, argv[1], argv[2]);
  lgpu_bus_watch_set_self(LGPU_BLK_TG);
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_TG;
  const uint64_t ring_off = LGPU_GPU_OFF_Q_TG;
  const uint64_t slots_base = ring_off + sizeof(struct lgpu_ring_hdr);

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TG + 4, 1);
  LGPU_LOG(GEOM, "lgpu_tg: ready (slice %u)\n", slice);
  for (;;) {
    uint32_t tail = lgpu_bus_rd32(
        LGPU_BUS_GPU, ring_off + offsetof(struct lgpu_ring_hdr, tail));
    uint32_t head = lgpu_bus_rd32(
        LGPU_BUS_GPU, ring_off + offsetof(struct lgpu_ring_hdr, head));
    if (tail == head) {
      lgpu_bus_watch_wait(LGPU_WATCH_MASK(LGPU_WATCH_TG_QTG));
      continue;
    }
    uint32_t n_entries = lgpu_bus_rd32(
        LGPU_BUS_GPU, ring_off + offsetof(struct lgpu_ring_hdr, n_entries));
    if (n_entries == 0 || n_entries > LGPU_TG_RING_N) {
      LGPU_ERR("lgpu_tg: bad ring n_entries %u\n", n_entries);
      lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TG + 4, 0xDEAD);
      return 1;
    }
    struct lgpu_tg_req q;
    lgpu_bus_read(LGPU_BUS_GPU,
                  slots_base + (uint64_t)(tail % n_entries) * sizeof(q), &q,
                  sizeof(q));
    lgpu_bus_fence();
    lgpu_bus_wr32(LGPU_BUS_GPU,
                  ring_off + offsetof(struct lgpu_ring_hdr, tail), tail + 1);
    do_job(&q);
    /* Completion for the firmware's poll: the job seq, posted
     * after the result record is fenced into GPU memory. A bad
     * job completes the same way; its status is in the record. */
    lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_TG + 4, q.seq);
  }
  return 0;
}
