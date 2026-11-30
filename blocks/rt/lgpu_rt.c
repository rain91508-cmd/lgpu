// lgpu_rt.c — the RT block (ray traversal unit), M5.
//
// RT is its own process (G8), consuming lgpu_rt_req work from the
// RTREQ ring in GPU space and posting lgpu_rt_resp to RTRESP. Its
// function list is traversal ONLY (the RT partition finding):
// BVH node fetch, box (dual-AABB) test, watertight triangle test,
// instance transform, traversal stack management, and
// committed-closest-hit / TerminateOnFirstHit query semantics —
// all in lgpu_trav.c, a scalar-C transcription of Mesa's own
// ray-query traversal builder. No build, no shading.
//
// Service is asynchronous, the M3/G7 discipline mirrored from the
// TEX block: requests are ingested from the ring into an in-flight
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
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../common/lgpu_m5.h"
#include "lgpu_trav.h"

/* The traversal core's hit record is the pinned response record. */
_Static_assert(sizeof(struct lgpu_trav_hit) == sizeof(struct lgpu_rt_hit),
               "trav hit layout");

static uint8_t *gpu_sp;
static volatile uint32_t *regs;
static struct lgpu_stats *stats;

static uint8_t *map_file(const char *path, size_t size) {
  int fd = open(path, O_RDWR);
  if (fd < 0) { perror(path); exit(1); }
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  close(fd);
  return (uint8_t *)p;
}

#define GPU(off) (gpu_sp + (off))
#define STAT(i) (stats->c[i])
#define DBST(b) (regs[(LGPU_REG_BLOCK_DB + 8 * (b) + 4) / 4])

static void rt_exec(const struct lgpu_rt_req *rq, struct lgpu_rt_resp *rp) {
  rp->magic = LGPU_RT_RESP_MAGIC;
  rp->request_id = rq->request_id;
  rp->status = LGPU_RT_STATUS_OK;
  if (rq->magic != LGPU_RT_REQ_MAGIC ||
      rq->tlas_off < LGPU_GPU_OFF_AS5 ||
      rq->tlas_off >= LGPU_GPU_OFF_AS5 +
                          LGPU_AS5_N_SLOTS * LGPU_AS5_SLOT_SIZE) {
    rp->status = LGPU_RT_STATUS_BAD_TLAS;
    STAT(LGPU_STAT_ERR)++;
    return;
  }
  for (unsigned l = 0; l < LGPU_WARP_LANES; l++) {
    struct lgpu_rt_hit *hit = &rp->lanes[l];
    memset(hit, 0, sizeof(*hit));
    hit->t = rq->lanes[l].tmax;
    if (!(rq->active_mask & (1u << l)))
      continue;
    STAT(LGPU_STAT_ITEMS)++;
    struct lgpu_trav_stats ts = {0, 0, 0};
    struct lgpu_trav_hit th;
    int rc = lgpu_trav_query(gpu_sp, rq->tlas_off, rq->lanes[l].origin,
                             rq->lanes[l].dir, rq->lanes[l].tmin,
                             rq->lanes[l].tmax, rq->flags, rq->cull_mask,
                             &th, &ts);
    STAT(7) += ts.box_tests;
    STAT(8) += ts.tri_tests;
    STAT(9) += ts.instance_nodes;
    memcpy(hit, &th, sizeof(*hit));
    if (rc == LGPU_TRAV_CANDIDATE) {
      rp->status = LGPU_RT_STATUS_CANDIDATE;
      STAT(LGPU_STAT_ERR)++;
    } else if (rc != LGPU_TRAV_OK) {
      rp->status = LGPU_RT_STATUS_BAD_TLAS;
      STAT(LGPU_STAT_ERR)++;
    } else if (th.hit_word & 3u) {
      STAT(2)++;  // lane hit
    } else {
      STAT(3)++;  // lane miss
    }
  }
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: lgpu_rt <gpu_space> <regfile>\n");
    return 2;
  }
  gpu_sp = map_file(argv[1], LGPU_GPU_SPACE_SIZE);
  regs = (volatile uint32_t *)map_file(argv[2], LGPU_REGFILE_SIZE);
  stats = (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_RT);

  struct lgpu_ring_hdr *req_ring =
      (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_RTREQ);
  struct lgpu_rt_req *req_slots =
      (struct lgpu_rt_req *)(GPU(LGPU_GPU_OFF_RTREQ) + sizeof(*req_ring));
  struct lgpu_ring_hdr *resp_ring =
      (struct lgpu_ring_hdr *)GPU(LGPU_GPU_OFF_RTRESP);
  struct lgpu_rt_resp *resp_slots =
      (struct lgpu_rt_resp *)(GPU(LGPU_GPU_OFF_RTRESP) + sizeof(*resp_ring));

  DBST(LGPU_BLK_RT) = 1;
  fprintf(stderr, "lgpu_rt: ready\n");

  // Async service (mirrors the TEX block, M3): an in-flight table
  // between the rings; one request served per pass from a rotating
  // cursor, newest-first at the start of a burst.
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

  for (;;) {
    int progress = 0;
    if (pending_post >= 0) {
      uint32_t head = resp_ring->head;
      if (head - resp_ring->tail < resp_ring->n_entries - 1) {
        struct rt_ent *e = &table[pending_post];
        resp_slots[head % resp_ring->n_entries] = e->rp;
        __sync_synchronize();
        resp_ring->head = head + 1;
        regs[(LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_RT) / 4] = head + 1;
        STAT(LGPU_STAT_REQ)++;
        DBST(LGPU_BLK_RT) = (uint32_t)e->rq.request_id;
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
        uint32_t tail = req_ring->tail;
        if (tail == req_ring->head) break;
        int slot = -1;
        for (unsigned i = 0; i < LGPU_RT_INFLIGHT; i++)
          if (!table[i].used) { slot = (int)i; break; }
        if (slot < 0) break;
        table[slot].rq = req_slots[tail % req_ring->n_entries];
        __sync_synchronize();
        req_ring->tail = tail + 1;
        table[slot].used = 1;
        table[slot].seq = next_seq++;
        nr_inflight++;
        if ((uint64_t)nr_inflight > STAT(5)) STAT(5) = nr_inflight;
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
          fprintf(stderr, "lgpu_rt: status %u on request %u\n",
                  e->rp.status, e->rq.request_id);
        for (unsigned j = 0; j < LGPU_RT_INFLIGHT; j++)
          if (table[j].used && j != idx && table[j].seq < e->seq) {
            STAT(6)++;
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
