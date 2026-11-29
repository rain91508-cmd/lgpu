// firmware.c — EXEC firmware: M0 heartbeat + M1 draw orchestration.
//
// The EXEC consumer loop: poll the CT H2G mailbox in GPU DRAM,
// consume a submission, execute it, write the completion record in
// memory, post the CT G2H message, ring the host doorbell (M0).
//
// M1 adds real command execution for LGPU_SUBMIT_OP_DRAW submissions:
// the submission points at a command-packet stream in GPU DRAM
// (placed there by MEM via the Copy Engine). EXEC shadows the
// stream's state packets and runs the D1 flow for the draw:
//   geometry phase — one GEOM dispatch (VF/VS/PA/SETUP/BIN) for the
//     whole pass; BIN's tile list lands in the arena;
//   tile phase — the D2 pull queue: tile entries sorted by cost
//     descending (ties by tile id, deterministically), each tile
//     dispatched to RAST and drained to completion in the Render
//     Backends (tileinfo DONE) before the next pull, at M1's
//     single-slice configuration.
// CLEAR packets dispatch to the Render Backends over Q_BE. The
// submission completion is posted only after the last tile is
// flushed to the framebuffer region (completion-in-memory, G2).
//
// GPU DRAM is this processor's memory: GPU offset o is at
// LGPU_DRAM_BASE + o. The register page is MMIO at
// LGPU_REGFILE_BASE, touched only through the HAL.
#include <stdint.h>
#include <stddef.h>
#include "../common/lgpu_m1.h"
#include "hal.h"

// No libc in the bare-metal build; the two helpers we need.
void *memset(void *dst, int v, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0; i < n; i++) d[i] = (uint8_t)v;
  return dst;
}
void *memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
  return d;
}

#define GPU(off) ((uint8_t *)(LGPU_DRAM_BASE + (off)))
#define REG(off) hal_reg_read(off)
#define DB(b) (LGPU_REG_BLOCK_DB + 8 * (b))
#define DBST(b) (LGPU_REG_BLOCK_DB + 8 * (b) + 4)

static struct lgpu_ct_header *h2g_hdr(void) {
  return (struct lgpu_ct_header *)GPU(LGPU_GPU_OFF_CT_H2G);
}
static struct lgpu_ct_msg *h2g_slots(void) {
  return (struct lgpu_ct_msg *)GPU(LGPU_GPU_OFF_CT_H2G +
                                   sizeof(struct lgpu_ct_header));
}
static struct lgpu_ct_header *g2h_hdr(void) {
  return (struct lgpu_ct_header *)GPU(LGPU_GPU_OFF_CT_G2H);
}
static struct lgpu_ct_msg *g2h_slots(void) {
  return (struct lgpu_ct_msg *)GPU(LGPU_GPU_OFF_CT_G2H +
                                   sizeof(struct lgpu_ct_header));
}

static void post_g2h(const struct lgpu_ct_msg *m) {
  struct lgpu_ct_header *h = g2h_hdr();
  uint32_t head = h->head;
  g2h_slots()[head % LGPU_CT_N] = *m;
  hal_fence();
  h->head = head + 1;
}

// ------------------------------------------------------------ block io
static void ring_push(uint64_t ring_off, const void *entry, uint32_t sz) {
  struct lgpu_ring_hdr *h = (struct lgpu_ring_hdr *)GPU(ring_off);
  uint8_t *slots = GPU(ring_off) + sizeof(*h);
  uint32_t head = h->head;
  memcpy(slots + (size_t)(head % h->n_entries) * h->entry_size, entry, sz);
  hal_fence();
  h->head = head + 1;
}

static int wait_block_status(uint32_t blk, uint32_t seq) {
  for (uint64_t i = 0; i < 200000000ull; i++) {
    uint32_t st = REG(DBST(blk));
    if (st == seq) return 0;
    if (st == 0xDEAD) return -1;
  }
  return -1;
}

// ------------------------------------------------------------ draw run
struct exec_state {
  uint64_t bundle_off;
  uint64_t vbuf_off;
  uint32_t vstride;
  float vp_scale[3];
  float vp_translate[3];
};

static int exec_clear(uint64_t abits, uint64_t bbits) {
  struct lgpu_be_req r;
  memset(&r, 0, sizeof(r));
  r.type = LGPU_BE_CLEAR;
  r.colors[0][0] = (uint32_t)abits;
  r.colors[0][1] = (uint32_t)(abits >> 32);
  r.colors[0][2] = (uint32_t)bbits;
  r.colors[0][3] = (uint32_t)(bbits >> 32);
  ring_push(LGPU_GPU_OFF_Q_BE, &r, sizeof(r));
  hal_reg_write(DB(LGPU_BLK_BE), 55);
  return wait_block_status(LGPU_BLK_BE, 55);
}

static int exec_draw(struct exec_state *st, uint32_t vcount) {
  // ---- geometry phase (D1): one GEOM dispatch for the pass.
  struct lgpu_geom_req g;
  memset(&g, 0, sizeof(g));
  g.type = LGPU_GEOM_DRAW;
  g.seq = 42;
  g.bundle_off = st->bundle_off;
  g.vbuf_off = st->vbuf_off;
  g.vcount = vcount;
  g.vstride = st->vstride;
  for (int i = 0; i < 3; i++) {
    g.vp_scale[i] = st->vp_scale[i];
    g.vp_translate[i] = st->vp_translate[i];
  }
  g.arena_off = LGPU_GPU_OFF_ARENA;
  ring_push(LGPU_GPU_OFF_Q_GEOM, &g, sizeof(g));
  hal_reg_write(DB(LGPU_BLK_GEOM), 42);
  if (wait_block_status(LGPU_BLK_GEOM, 42) != 0) return -1;

  struct lgpu_setup_rec *setup = (struct lgpu_setup_rec *)GPU(LGPU_GPU_OFF_ARENA);
  uint32_t n_tiles = setup->n_tiles;
  if (n_tiles > LGPU_MAX_TILES) return -1;

  // ---- tile phase (D2): pull queue, cost descending, tile-id
  // tiebreak (deterministic per plan S8).
  struct lgpu_tile_entry *tiles =
      (struct lgpu_tile_entry *)GPU(LGPU_GPU_OFF_ARENA + LGPU_ARENA_TILES_OFF);
  uint32_t order[LGPU_MAX_TILES];
  for (uint32_t i = 0; i < n_tiles; i++) order[i] = i;
  for (uint32_t i = 1; i < n_tiles; i++) {
    uint32_t key = order[i];
    int j = (int)i - 1;
    while (j >= 0 && (tiles[order[j]].cost < tiles[key].cost ||
                      (tiles[order[j]].cost == tiles[key].cost &&
                       order[j] > key))) {
      order[j + 1] = order[j];
      j--;
    }
    order[j + 1] = key;
  }

  struct lgpu_stats *be_stats =
      (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_BE);
  for (uint32_t k = 0; k < n_tiles; k++) {
    const struct lgpu_tile_entry *t = &tiles[order[k]];
    uint32_t tile_id = (uint32_t)t->ty * LGPU_TILES_X + t->tx;
    uint64_t done_before = be_stats->c[LGPU_STAT_TILES];
    struct lgpu_rast_req r;
    memset(&r, 0, sizeof(r));
    r.type = 1;
    r.seq = 1000 + k;
    r.tile_id = tile_id;
    r.tx = t->tx;
    r.ty = t->ty;
    r.setup_off = LGPU_GPU_OFF_ARENA;
    ring_push(LGPU_GPU_OFF_Q_RAST, &r, sizeof(r));
    hal_reg_write(DB(LGPU_BLK_RAST), r.seq);
    if (wait_block_status(LGPU_BLK_RAST, r.seq) != 0) return -1;
    // A tile with zero covered stamps needs no backend work: the
    // framebuffer already holds the clear color there.
    struct lgpu_tileinfo *ti =
        (struct lgpu_tileinfo *)GPU(LGPU_GPU_OFF_TILEINFO) + tile_id;
    if (ti->n_stamps == 0) continue;
    // Drain: the tile is complete when BE flushes it (stats count).
    // The counter MUST be read through a volatile pointer: with a
    // plain load, -O2 hoists it out of the poll loop and the wait
    // never observes the backend's progress (M1 bring-up bug —
    // the first stamped tile's drain timed out despite BE having
    // completed it).
    volatile uint64_t *be_tiles = &be_stats->c[LGPU_STAT_TILES];
    for (uint64_t i = 0; i < 200000000ull; i++) {
      if (*be_tiles > done_before) break;
      if (i == 199999999ull) return -1;
    }
  }
  return 0;
}

static uint32_t exec_submission(const struct lgpu_submission *sub) {
  if (sub->opcode == LGPU_SUBMIT_NULL) return LGPU_DONE_OK;
  if (sub->opcode != LGPU_SUBMIT_OP_DRAW) return LGPU_DONE_BAD_MAGIC;
  uint64_t cmd_off = (uint64_t)sub->reserved[0] |
                     ((uint64_t)sub->reserved[1] << 32);
  uint32_t cmd_len = sub->reserved[2];
  const struct lgpu_packet *pkts = (const struct lgpu_packet *)GPU(cmd_off);
  struct exec_state st;
  memset(&st, 0, sizeof(st));
  uint32_t draws = 0;
  for (uint32_t i = 0; i * sizeof(struct lgpu_packet) < cmd_len; i++) {
    const struct lgpu_packet *p = &pkts[i];
    switch (p->opcode) {
      case LGPU_PKT_END:
        return draws ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
      case LGPU_PKT_SET_BUNDLE:
        st.bundle_off = p->a;
        break;
      case LGPU_PKT_SET_VBUF:
        st.vbuf_off = p->a;
        st.vstride = (uint32_t)p->c;
        break;
      case LGPU_PKT_SET_VIEWPORT: {
        const uint32_t *fa = (const uint32_t *)&p->a;
        const uint32_t *fb = (const uint32_t *)&p->b;
        const uint32_t *fc = (const uint32_t *)&p->c;
        float *s = st.vp_scale, *t = st.vp_translate;
        memcpy(&s[0], &fa[0], 4); memcpy(&s[1], &fa[1], 4);
        memcpy(&s[2], &fb[0], 4); memcpy(&t[0], &fb[1], 4);
        memcpy(&t[1], &fc[0], 4); memcpy(&t[2], &fc[1], 4);
        break;
      }
      case LGPU_PKT_CLEAR:
        if (exec_clear(p->a, p->b) != 0) return LGPU_DONE_BAD_MAGIC;
        break;
      case LGPU_PKT_DRAW:
        if (exec_draw(&st, (uint32_t)p->a) != 0) return LGPU_DONE_BAD_MAGIC;
        draws++;
        break;
      default:
        return LGPU_DONE_BAD_MAGIC;
    }
  }
  return draws ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
}

static void consume(const struct lgpu_ct_msg *m) {
  struct lgpu_completion comp;
  memset(&comp, 0, sizeof(comp));
  comp.magic = LGPU_COMPLETE_MAGIC;
  comp.version = LGPU_FORMAT_VERSION;
  comp.token = m->token;
  comp.seq = m->seq;

  if (m->type == LGPU_CT_SUBMIT) {
    struct lgpu_submission *sub =
        (struct lgpu_submission *)GPU(m->payload_off);
    if (sub->magic != LGPU_SUBMIT_MAGIC) {
      comp.status = LGPU_DONE_BAD_MAGIC;
    } else {
      comp.status = exec_submission(sub);
      comp.n_draws_executed = (sub->opcode == LGPU_SUBMIT_OP_DRAW &&
                               comp.status == LGPU_DONE_OK)
                                  ? sub->n_draws : 0;
    }
  } else {
    comp.status = LGPU_DONE_OK;  // BOOT_CONFIG / FENCE: ack only
  }

  struct lgpu_completion *out =
      (struct lgpu_completion *)GPU(m->fence_off);
  *out = comp;
  hal_fence();

  struct lgpu_ct_msg g;
  memset(&g, 0, sizeof(g));
  g.type = LGPU_CT_COMPLETION;
  g.seq = m->seq;
  g.fence_off = m->fence_off;
  g.token = m->token;
  g.status = comp.status;
  post_g2h(&g);

  hal_reg_write(LGPU_REG_FW_COMPLETED,
                hal_reg_read(LGPU_REG_FW_COMPLETED) + 1);
  hal_ring_g2h(m->seq);
}

int main(void) {
  hal_reg_write(LGPU_REG_IRQ_MASK, 0xFFFFFFFFu);
  hal_reg_write(LGPU_REG_FW_STATE, 1);
  hal_reg_write(LGPU_REG_BOOT_ACK, 1);

  volatile uint32_t *heartbeat =
      (volatile uint32_t *)(LGPU_REGFILE_BASE + LGPU_REG_HEARTBEAT);
  uint32_t doorbell_seen = hal_reg_read(LGPU_REG_H2G_DOORBELL);

  for (;;) {
    struct lgpu_ct_header *h = h2g_hdr();
    if (h->tail != h->head) {
      struct lgpu_ct_msg m = h2g_slots()[h->tail % LGPU_CT_N];
      hal_fence();
      h->tail = h->tail + 1;
      consume(&m);
      hal_reg_write(LGPU_REG_FW_CONSUMED,
                    hal_reg_read(LGPU_REG_FW_CONSUMED) + 1);
      hal_reg_write(LGPU_REG_H2G_STATUS, m.seq);
      doorbell_seen = hal_reg_read(LGPU_REG_H2G_DOORBELL);
    } else {
      doorbell_seen = hal_wait_h2g(doorbell_seen, heartbeat);
    }
  }
  return 0;
}
