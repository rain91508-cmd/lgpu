// lgpu_rt.c — the RT block (ray traversal unit), M5.
//
// RT is its own process (G8), consuming lgpu_rt_req work from the
// RT_REQ stream tunnel and posting lgpu_rt_resp to the RT_RESP
// tunnel (fabric stage 1). Its
// function list is traversal ONLY (the RT partition finding):
// BVH node fetch, box (dual-AABB) test, watertight triangle test,
// instance transform, traversal stack management, and
// committed-closest-hit / TerminateOnFirstHit query semantics —
// all in lgpu_trav.c, a scalar-C transcription of Mesa's own
// ray-query traversal builder. No build, no shading.
//
// Service is asynchronous, the M3/G7 discipline mirrored from the
// TEX block: requests are ingested from the tunnel into an in-flight
// table (LGPU_RT_INFLIGHT entries) and served from the table, so
// requests from multiple warps are in flight concurrently and
// responses may complete out of order across warps (newest-first
// at the start of a burst, then round-robin). Correctness never
// depends on response order: every response carries its
// request_id and SH matches on it.
//
// A query that reaches a non-committed candidate (a non-opaque
// triangle hit or an AABB leaf) is outside the pinned opaque
// subset (E-M5-1): the response carries LGPU_RT_STATUS_CANDIDATE
// and SH turns it into a warp fault.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m5.h"
#define LGPU_BUS_GLOBALS
#include "../common/lgpu_bus.h"
#include "../common/lgpu_sfp.h"
#include "lgpu_trav.h"

/* The traversal core's hit record is the pinned response record. */
_Static_assert(sizeof(struct lgpu_trav_hit) == sizeof(struct lgpu_rt_hit),
               "trav hit layout");

/* Bus v2: the stats counters live in GPU space and are reached
 * by typed read-modify-write transactions at their offsets. */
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

static void rt_exec(const struct lgpu_rt_req *rq, struct lgpu_rt_resp *rp) {
  rp->magic = LGPU_RT_RESP_MAGIC;
  rp->request_id = rq->request_id;
  rp->status = LGPU_RT_STATUS_OK;
  if (rq->magic != LGPU_RT_REQ_MAGIC ||
      rq->tlas_off < LGPU_GPU_OFF_AS5 ||
      rq->tlas_off >= LGPU_GPU_OFF_AS5 +
                          LGPU_AS5_N_SLOTS * LGPU_AS5_SLOT_SIZE) {
    rp->status = LGPU_RT_STATUS_BAD_TLAS;
    stat_inc(LGPU_STAT_ERR);
    return;
  }
  for (unsigned l = 0; l < LGPU_WARP_LANES; l++) {
    struct lgpu_rt_hit *hit = &rp->lanes[l];
    memset(hit, 0, sizeof(*hit));
    hit->t = rq->lanes[l].tmax;
    if (!(rq->active_mask & (1u << l)))
      continue;
    stat_inc(LGPU_STAT_ITEMS);
    struct lgpu_trav_stats ts = {0, 0, 0};
    struct lgpu_trav_hit th;
    int rc = lgpu_trav_query(rq->tlas_off, rq->lanes[l].origin,
                             rq->lanes[l].dir, rq->lanes[l].tmin,
                             rq->lanes[l].tmax, rq->flags, rq->cull_mask,
                             &th, &ts);
    stat_add(7, ts.box_tests);
    stat_add(8, ts.tri_tests);
    stat_add(9, ts.instance_nodes);
    memcpy(hit, &th, sizeof(*hit));
    if (rc == LGPU_TRAV_CANDIDATE) {
      rp->status = LGPU_RT_STATUS_CANDIDATE;
      stat_inc(LGPU_STAT_ERR);
    } else if (rc != LGPU_TRAV_OK) {
      rp->status = LGPU_RT_STATUS_BAD_TLAS;
      stat_inc(LGPU_STAT_ERR);
    } else if (th.hit_word & 3u) {
      stat_inc(2);  // lane hit
    } else {
      stat_inc(3);  // lane miss
    }
  }
}

int main(int argc, char **argv) {
  if (argc != 3) {
    LGPU_ERR("usage: lgpu_rt <gpu_space> <regfile>\n");
    return 2;
  }
  lgpu_bus_init(LGPU_BUS_MAP_GPU | LGPU_BUS_MAP_REG,
                  NULL, argv[1], argv[2]);
  lgpu_sfp_init();
  stats_off = LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_RT;

  lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RT) + 4, 1);
  LGPU_LOG(RT, "lgpu_rt: ready\n");

  // Async service (mirrors the TEX block, M3): an in-flight table
  // between the tunnels; one request served per pass from a
  // rotating cursor, newest-first at the start of a burst.
  struct rt_ent {
    int used;
    uint64_t seq;
    struct lgpu_rt_req rq;
    struct lgpu_rt_resp rp;
  };
  static struct rt_ent table[LGPU_RT_INFLIGHT];
  unsigned nr_inflight = 0;
  uint64_t next_seq = 0;
  unsigned serve_cursor = 0;
  int pending_post = -1;
  uint32_t resp_posts = 0;  // responses posted (the doorbell value
                            // is this count + 1, as the ring's
                            // head + 1 was before the tunnels)

  for (;;) {
    int progress = 0;
    if (pending_post >= 0) {
      struct rt_ent *e = &table[pending_post];
      if (lgpu_bus_stream_try_push(LGPU_TUN_RT_RESP, &e->rp)) {
        lgpu_bus_reg_wr((LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_RT),
                        ++resp_posts);
        stat_inc(LGPU_STAT_REQ);
        lgpu_bus_reg_wr(LGPU_REG_BLOCK_DB + 8 * (LGPU_BLK_RT) + 4, (uint32_t)e->rq.request_id);
        e->used = 0;
        nr_inflight--;
        pending_post = -1;
        progress = 1;
      }
    }
    {
      const int was_empty = nr_inflight == 0;
      int last_slot = -1;
      while (nr_inflight < LGPU_RT_INFLIGHT) {
        int slot = -1;
        for (unsigned i = 0; i < LGPU_RT_INFLIGHT; i++)
          if (!table[i].used) { slot = (int)i; break; }
        if (slot < 0) break;
        if (!lgpu_bus_stream_try_pop(LGPU_TUN_RT_REQ,
                                     &table[slot].rq))
          break;
        table[slot].used = 1;
        table[slot].seq = next_seq++;
        nr_inflight++;
        if ((uint64_t)nr_inflight > stat_get(5)) stat_set(5, nr_inflight);
        last_slot = slot;
        progress = 1;
      }
      if (was_empty && last_slot >= 0) serve_cursor = (unsigned)last_slot;
    }
    if (pending_post < 0 && nr_inflight > 0) {
      for (unsigned k = 0; k < LGPU_RT_INFLIGHT; k++) {
        unsigned idx = (serve_cursor + k) % LGPU_RT_INFLIGHT;
        if (!table[idx].used) continue;
        struct rt_ent *e = &table[idx];
        memset(&e->rp, 0, sizeof(e->rp));
        rt_exec(&e->rq, &e->rp);
        if (e->rp.status != LGPU_RT_STATUS_OK)
          LGPU_ERR("lgpu_rt: status %u on request %u\n",
                  e->rp.status, e->rq.request_id);
        for (unsigned j = 0; j < LGPU_RT_INFLIGHT; j++)
          if (table[j].used && j != idx && table[j].seq < e->seq) {
            stat_inc(6);
            break;
          }
        serve_cursor = idx + 1;
        pending_post = (int)idx;
        progress = 1;
        break;
      }
    }
    if (!progress) usleep(50);
  }
  return 0;
}
