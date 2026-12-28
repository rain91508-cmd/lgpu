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
#include "../common/lgpu_m2.h"
#include "../common/lgpu_m4.h"
#include "../common/lgpu_m5.h"
#include "../common/lgpu_stream.h"
#include "../common/lgpu_watch.h"
#include "../common/lgpu_tg.h"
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

// ------------------------------------------------- stream tunnels
/* Fabric stage 1 (docs/spec/top/LGPU_Fabric_Communication_Spec.md §3.3):
 * EXEC owns tunnel configuration. At boot, before BOOT_ACK
 * releases the block processes, program the boot binding set —
 * this model has one instance of each block type, so every
 * channel type binds producer instance 0 -> consumer instance 0,
 * at table index = channel-type id — and commit it. The set is
 * frozen while runs execute; a rebind would write a fresh set
 * with enable = 0 first and ring TUN_COMMIT with a new
 * generation. */
static void program_boot_tunnels(void) {
  struct lgpu_tunnel_binding *tab =
      (struct lgpu_tunnel_binding *)GPU(LGPU_GPU_OFF_TUNTAB);
  for (uint32_t t = 0; t < LGPU_TUN_MAX; t++) {
    memset(&tab[t], 0, sizeof(tab[t]));
    tab[t].enable = 0;
  }
  hal_fence();
  for (uint32_t t = 0; t < LGPU_TUN_NTYPES; t++) {
    const struct lgpu_stream_type *ty = &lgpu_stream_types[t];
    tab[t].type = t;
    tab[t].producer = LGPU_TUN_INSTANCE(ty->producer_type, 0, 0);
    tab[t].consumer = LGPU_TUN_INSTANCE(ty->consumer_type, 0, 0);
    tab[t].depth = ty->depth;
    tab[t].enable = 1;
  }
  hal_fence();
  hal_reg_write(LGPU_REG_TUN_COMMIT, 1);
}

// ---------------------------------------------------- watch unit
/* Fabric stage 2 (docs/spec/top/LGPU_Fabric_Communication_Spec.md §2.3):
 * EXEC owns watch allocation, as it owns tunnel configuration.
 * The boot assignment below covers the design's standing
 * watched waits (§2.7): the firmware-posted ring heads (tripped
 * through the Spike snoop hook), BE/BE2's residue heads, and
 * GEOM's doorbell-acknowledge word. DMA holds no entry — its
 * job ring's producer is host SW, outside the snoop domain —
 * and TEX/RT hold none (their waits are tunnel pops).
 *
 * Programming follows §2.3: entries are written disabled, the
 * complete set is enabled, then WATCH_COMMIT is rung with a
 * fresh generation. SH's entry (index 7) is the one the
 * firmware reallocates at run boundaries (realloc_sh_watches).
 * SH's granted maximum rides in LGPU_CFG_SH_WATCH_MAX. */
static uint32_t watch_gen;  // last committed WATCH_COMMIT value

static void watch_set_entry(uint32_t idx, uint32_t owner, uint32_t slot,
                            uint32_t space, uint64_t base, uint64_t size) {
  struct lgpu_watch_entry *tab =
      (struct lgpu_watch_entry *)GPU(LGPU_GPU_OFF_WATCHTAB);
  memset(&tab[idx], 0, sizeof(tab[idx]));
  tab[idx].owner = owner;
  tab[idx].slot = slot;
  tab[idx].space = space;
  tab[idx].base = base;
  tab[idx].size = size;
  tab[idx].enable = 0;
}

#define WATCH_N_BOOT 9u
static void program_boot_watches(void) {
  struct lgpu_watch_entry *tab =
      (struct lgpu_watch_entry *)GPU(LGPU_GPU_OFF_WATCHTAB);
  for (uint32_t i = 0; i < LGPU_WATCH_TABLE_SIZE; i++)
    memset(&tab[i], 0, sizeof(tab[i]));
  hal_fence();
  const uint64_t head = offsetof(struct lgpu_ring_hdr, head);
  watch_set_entry(0, LGPU_BLK_GEOM, LGPU_WATCH_GEOM_QGEOM,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q_GEOM + head, 4);
  watch_set_entry(1, LGPU_BLK_GEOM, LGPU_WATCH_GEOM_Q2GEOM,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q2_GEOM + head, 4);
  watch_set_entry(2, LGPU_BLK_GEOM, LGPU_WATCH_GEOM_DB_ACK,
                  LGPU_WATCH_SPACE_REG,
                  LGPU_REG_BLOCK_DB + 8 * LGPU_BLK_SH + 4, 4);
  watch_set_entry(3, LGPU_BLK_RAST, LGPU_WATCH_RAST_QRAST,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q_RAST + head, 4);
  watch_set_entry(4, LGPU_BLK_RAST, LGPU_WATCH_RAST_Q2RAST,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q2_RAST + head, 4);
  watch_set_entry(5, LGPU_BLK_BE, LGPU_WATCH_BE_QBE,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q_BE + head, 4);
  watch_set_entry(6, LGPU_BLK_BE, LGPU_WATCH_BE_Q2BE,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q2_BE + head, 4);
  watch_set_entry(7, LGPU_BLK_SH, LGPU_WATCH_SH_Q4SH,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q4_SH + head, 4);
  watch_set_entry(8, LGPU_BLK_TG, LGPU_WATCH_TG_QTG,
                  LGPU_WATCH_SPACE_GPU, LGPU_GPU_OFF_Q_TG + head, 4);
  hal_fence();
  for (uint32_t i = 0; i < WATCH_N_BOOT; i++) tab[i].enable = 1;
  hal_reg_write(LGPU_CFG_SH_WATCH_MAX, LGPU_WATCH_SH_MAX);
  hal_fence();
  watch_gen = 1;
  hal_reg_write(LGPU_REG_WATCH_COMMIT, watch_gen);
}

/* Run-boundary reallocation of SH's assignment (§2.3): called
 * at the head of every compute dispatch — the point EXEC
 * already treats as a run boundary for SH — before the
 * dispatch's first Q4_SH post. In this design the granted set
 * is the boot set (the compute-input head alone: SH's other
 * waits are tunnel pops), so the rewrite carries identical
 * content; the mechanism — rewrite the entries, re-state the
 * config maximum, recommit with a fresh generation — is what
 * a run with different needs would use. Blocks re-resolve
 * their table view on the generation change; notify state is
 * not reset, so a wait in progress is undisturbed. */
static void realloc_sh_watches(void) {
  struct lgpu_watch_entry *tab =
      (struct lgpu_watch_entry *)GPU(LGPU_GPU_OFF_WATCHTAB);
  watch_set_entry(7, LGPU_BLK_SH, LGPU_WATCH_SH_Q4SH,
                  LGPU_WATCH_SPACE_GPU,
                  LGPU_GPU_OFF_Q4_SH +
                      offsetof(struct lgpu_ring_hdr, head), 4);
  tab[7].enable = 1;
  hal_reg_write(LGPU_CFG_SH_WATCH_MAX, LGPU_WATCH_SH_MAX);
  hal_fence();
  hal_reg_write(LGPU_REG_WATCH_COMMIT, ++watch_gen);
}

static int wait_block_status(uint32_t blk, uint32_t seq) {
  // M5 calibration: this budget was 2e8 spins, 20x below the
  // drain waits elsewhere in EXEC (4e9). An RT-latency-bound
  // fragment draw (480K lanes, every warp parking on traversal
  // round-trips) drains the SH ring slowly enough that RAST's
  // per-tile completion legitimately exceeds 2e8 spins; the
  // hard-failure path is unchanged (a dead block reports
  // 0xDEAD immediately). Raised to match the drain waits.
  for (uint64_t i = 0; i < 4000000000ull; i++) {
    uint32_t st = REG(DBST(blk));
    if (st == seq) return 0;
    if (st == 0xDEAD) return -1;
  }
  return -1;
}

// ------------------------------------------------------------ TG dispatch
/* TG (ADR-0016; index carriage ADR-0017): one job per patch on
 * Q_TG, doorbell, then poll the TG status word for the job seq
 * -- the same producer form as GEOM. Indices append through
 * TG's staging FIFO into the per-draw L2 index arena: the
 * firmware reserves the arena from the factor-derived index
 * count sums before the draw, so each patch's append offset
 * (base + sum of prior counts) is known ahead and appends are
 * monotonic within the draw. The block subset has no
 * tessellating draw packet yet (SH dispatch forms are VS/FS;
 * TCS/TES block dispatch is the named boundary in
 * docs/records/tessellator-2026-12-28.md), so no packet path
 * calls this yet; the TG gate checker drives the identical
 * ring/doorbell/arena form. */
static int __attribute__((unused)) tg_dispatch(const struct lgpu_tg_req *q) {
  ring_push(LGPU_GPU_OFF_Q_TG, q, sizeof(*q));
  hal_reg_write(DB(LGPU_BLK_TG), q->seq);
  return wait_block_status(LGPU_BLK_TG, q->seq);
}

/* Per-draw arena state: base + capacity reserved from the
 * factor sums, next = monotonic append offset (indices). */
struct tg_arena {
  uint64_t base;
  uint32_t cap_indices;
  uint32_t next;
};

static void __attribute__((unused))
tg_arena_begin(struct tg_arena *a, uint64_t base, uint32_t cap_indices) {
  a->base = base;
  a->cap_indices = cap_indices;
  a->next = 0;
}

/* Post one patch appending at the arena's next offset. The
 * caller fills domain/spacing/output/factors/points/result;
 * this stamps the arena descriptor, the append window
 * (expected_indices = the factor-derived count), and the rate
 * width (Q8.4/ADR-0018: LGPU_TG_WIDTH_DEFAULT points/cycle
 * unless the caller set 1/2/4; coupled to SETUP bandwidth by
 * width >= ceil(LGPU_SETUP_PRIMS_PER_CYCLE/2)), dispatches,
 * and advances next from the result's arena_next. Returns the
 * TG status, or -1 on dispatch timeout. */
static int __attribute__((unused))
tg_dispatch_arena(struct tg_arena *a, struct lgpu_tg_req *q,
                  uint32_t expected_indices) {
  q->indices_off = a->next;
  q->indices_cap = expected_indices;
  q->arena_base = a->base;
  q->arena_cap_indices = a->cap_indices;
  q->arena_flags = LGPU_TG_ARENA_F_NO_ALLOCATE |
                   LGPU_TG_ARENA_F_EVICT_FIRST |
                   LGPU_TG_ARENA_F_READ_ONCE_DROP;
  if (q->width == 0)
    q->width = LGPU_TG_WIDTH_DEFAULT;
  if (tg_dispatch(q) != 0) return -1;
  const struct lgpu_tg_result *res =
      (const struct lgpu_tg_result *)GPU(q->result_off);
  a->next = res->arena_next;
  return (int)res->status;
}

/* PA-side sequential reader form (ADR-0017): PA consumes the
 * arena strictly in append order, one staging-FIFO-sized
 * chunk at a time, read-once/drop; the next chunk's address
 * is computable ahead (prefetch_off) from the factor-derived
 * counts, so prefetch never waits on TG. Binning stays global
 * at PA as in the existing tile flow. This is the consumption
 * contract in firmware-helper form -- PA itself lives inside
 * the geometry front-end block; no separate PA block exists
 * to wire it into until TCS/TES dispatch forms land. */
struct tg_pa_cursor {
  uint64_t arena_base;
  uint32_t off;          /* next index to consume */
  uint32_t end;          /* append_off + n_indices */
  uint32_t prefetch_off; /* chunk after the current one */
};

static void __attribute__((unused))
tg_pa_cursor_init(struct tg_pa_cursor *c, uint64_t arena_base,
                  uint32_t append_off, uint32_t n_indices) {
  c->arena_base = arena_base;
  c->off = append_off;
  c->end = append_off + n_indices;
  c->prefetch_off = append_off + LGPU_TG_FIFO_DEPTH;
  if (c->prefetch_off > c->end) c->prefetch_off = c->end;
}

/* Next sequential chunk: GPU offset + index count (0 = done).
 * Advances the cursor and the prefetch lookahead. */
static uint32_t __attribute__((unused))
tg_pa_next_chunk(struct tg_pa_cursor *c, uint64_t *chunk_off) {
  if (c->off >= c->end) return 0;
  uint32_t n = c->end - c->off;
  if (n > LGPU_TG_FIFO_DEPTH) n = LGPU_TG_FIFO_DEPTH;
  *chunk_off = c->arena_base + (uint64_t)c->off * LGPU_TG_INDEX_BYTES;
  c->off += n;
  c->prefetch_off = c->off + LGPU_TG_FIFO_DEPTH;
  if (c->prefetch_off > c->end) c->prefetch_off = c->end;
  return n;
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


// ------------------------------------------------------------ M2 draws
// DRAW2 submissions: the v2 packet set (multi-draw, indexed,
// per-draw state records, depth pass state, vertex element list).
// D1 runs per draw (one GEOM2 dispatch per DRAW packet; GEOM
// appends the draw's prims to arena2). D2 runs once per pass over
// ALL prims in the arena: a single cost-ordered pull queue of
// (prim, tile) entries (cost descending; ties by prim, then tile
// id), each entry dispatched to RAST2; when a tile's last entry
// has been dispatched and the tile produced stamps, a BE2 FLUSH
// for the tile rides the BE ring behind its fragments, and EXEC
// drains on the BE tile-completion counter.
// M2 bring-up diagnostic: last exec2 failure stage, in the EXEC
// stats block's c[15] (read post-mortem from the GPU space file).
static void fw_fail(uint32_t code) {
  volatile uint64_t *cell =
      (volatile uint64_t *)GPU(LGPU_GPU_OFF_STATS + 120);
  if (*cell == 0) *cell = code;
}

struct exec2_state {
  uint64_t bundle_off;
  uint64_t vbuf_off;
  uint64_t ibuf_off;
  uint64_t draw_state_off;
  uint32_t vbuf_bytes;
  uint32_t vstride;
  float vp_scale[3];
  float vp_translate[3];
  struct lgpu_elem elems[4];
  uint32_t n_elems;
  uint32_t pass_depth;
  float pass_depth_clear;
};


static int exec2_clear(struct exec2_state *st, uint64_t abits,
                       uint64_t bbits) {
  struct lgpu_be2_req r;
  memset(&r, 0, sizeof(r));
  r.type = LGPU_BE2_CLEAR;
  r.colors[0][0] = (uint32_t)abits;
  r.colors[0][1] = (uint32_t)(abits >> 32);
  r.colors[0][2] = (uint32_t)bbits;
  r.colors[0][3] = (uint32_t)(bbits >> 32);
  r.depth_mode = st->pass_depth ? LGPU_DEPTH_MODE(0, 0, 1) : 0;
  r.depth[0] = st->pass_depth_clear;
  ring_push(LGPU_GPU_OFF_Q2_BE, &r, sizeof(r));
  hal_reg_write(DB(LGPU_BLK_BE), 55);
  return wait_block_status(LGPU_BLK_BE, 55);
}

static uint32_t geom2_seq = 42;
static int exec2_geom(struct exec2_state *st, const struct lgpu_packet *p,
                      int indexed) {
  struct lgpu_geom2_req g;
  memset(&g, 0, sizeof(g));
  g.type = 2;
  g.seq = geom2_seq++;
  g.bundle_off = st->bundle_off;
  g.vbuf_off = st->vbuf_off;
  g.ibuf_off = st->ibuf_off;
  g.vstride = st->vstride;
  if (indexed) {
    g.vcount = st->vstride ? st->vbuf_bytes / st->vstride : 0;
    g.icount = (uint32_t)p->a;
    g.first_index = (uint32_t)p->b;
    g.first_vertex = (uint32_t)p->c;
  } else {
    // Shade the buffer prefix through this draw's last vertex;
    // assembly takes [first_vertex, vcount).
    g.vcount = (uint32_t)(p->b + p->a);
    g.icount = 0;
    g.first_index = 0;
    g.first_vertex = (uint32_t)p->b;
  }
  g.n_elems = st->n_elems;
  for (int i = 0; i < 4; i++) g.elems[i] = st->elems[i];
  for (int i = 0; i < 3; i++) {
    g.vp_scale[i] = st->vp_scale[i];
    g.vp_translate[i] = st->vp_translate[i];
  }
  g.arena_off = LGPU_GPU_OFF_ARENA2;
  g.draw_state_off = st->draw_state_off;
  ring_push(LGPU_GPU_OFF_Q2_GEOM, &g, sizeof(g));
  hal_reg_write(DB(LGPU_BLK_GEOM), g.seq);
  return wait_block_status(LGPU_BLK_GEOM, g.seq);
}

struct d2ent { uint32_t prim, tile_id, cost; };
static struct d2ent d2q[4096];

static int exec2_drain_d2(void) {
  struct lgpu_arena2_hdr *ah =
      (struct lgpu_arena2_hdr *)GPU(LGPU_GPU_OFF_ARENA2);
  const uint32_t n_prims = ah->n_prims;
  if (n_prims == 0) return 0;
  uint32_t n = 0;
  for (uint32_t prim = 0; prim < n_prims; prim++) {
    const struct lgpu_setup_rec2 *sr = (const struct lgpu_setup_rec2 *)GPU(
        LGPU_GPU_OFF_ARENA2 + LGPU_ARENA2_HDR_SIZE +
        (uint64_t)prim * LGPU_ARENA2_PRIM_SIZE);
    const struct lgpu_tile_entry *tiles =
        (const struct lgpu_tile_entry *)GPU(
            LGPU_GPU_OFF_ARENA2 + LGPU_ARENA2_HDR_SIZE +
            (uint64_t)prim * LGPU_ARENA2_PRIM_SIZE + LGPU_ARENA2_TILES_OFF);
    for (uint32_t t = 0; t < sr->n_tiles; t++) {
      if (n >= 4096) { fw_fail(11); return -1; }
      d2q[n].prim = prim;
      d2q[n].tile_id = (uint32_t)tiles[t].ty * LGPU_TILES_X + tiles[t].tx;
      d2q[n].cost = tiles[t].cost;
      n++;
    }
  }
  // Cost descending; ties by prim, then tile id (deterministic).
  for (uint32_t i = 1; i < n; i++) {
    struct d2ent key = d2q[i];
    int j = (int)i - 1;
    while (j >= 0 && (d2q[j].cost < key.cost ||
                      (d2q[j].cost == key.cost &&
                       (d2q[j].prim > key.prim ||
                        (d2q[j].prim == key.prim &&
                         d2q[j].tile_id > key.tile_id))))) {
      d2q[j + 1] = d2q[j];
      j--;
    }
    d2q[j + 1] = key;
  }
  struct lgpu_stats *be_stats =
      (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_BE);
  volatile uint64_t *be_tiles = &be_stats->c[LGPU_STAT_TILES];
  const uint64_t tiles_before = *be_tiles;
  uint8_t tile_has_stamps[LGPU_MAX_TILES];
  memset(tile_has_stamps, 0, sizeof(tile_has_stamps));
  uint32_t flushes = 0;
  for (uint32_t k = 0; k < n; k++) {
    const uint32_t prim = d2q[k].prim;
    const uint32_t tile_id = d2q[k].tile_id;
    const uint64_t setup_off = LGPU_GPU_OFF_ARENA2 + LGPU_ARENA2_HDR_SIZE +
                               (uint64_t)prim * LGPU_ARENA2_PRIM_SIZE;
    const struct lgpu_setup_rec2 *sr =
        (const struct lgpu_setup_rec2 *)GPU(setup_off);
    struct lgpu_rast2_req r;
    memset(&r, 0, sizeof(r));
    r.type = 2;
    r.seq = 2000 + k;
    r.tile_id = tile_id;
    r.tx = tile_id % LGPU_TILES_X;
    r.ty = tile_id / LGPU_TILES_X;
    r.setup_off = setup_off;
    r.draw_state_off = sr->draw_state_off;
    ring_push(LGPU_GPU_OFF_Q2_RAST, &r, sizeof(r));
    hal_reg_write(DB(LGPU_BLK_RAST), r.seq);
    if (wait_block_status(LGPU_BLK_RAST, r.seq) != 0) { fw_fail(12); return -1; }
    volatile uint32_t *stamp_count =
        (volatile uint32_t *)GPU(setup_off + LGPU_ARENA2_STAMPS_OFF);
    if (*stamp_count) tile_has_stamps[tile_id] = 1;
  }
  // FLUSH discipline (fabric stage 1): a tile's FLUSH travels
  // the Q2_BE residue ring while its fragments travel the FRAG2
  // stream tunnel, and nothing orders the two paths against each
  // other — so EXEC posts FLUSH only after observing the FRAG2
  // tunnel drained for this draw: (1) SH has completed every
  // VS/FS request pushed to it — its REQ counter reaches the
  // VS_DISPATCH2 + FS_STAMP2 tunnels' pushed totals, read from
  // the fabric status mirror (SH pushes a warp's FRAG2 record
  // before counting the request, so at that point every fragment
  // of the draw is inside the tunnel); and (2) the tunnel's
  // occupancy (pushed - popped in the same mirror) is zero, so
  // BE2 has taken every fragment. BE2 polls the residue ring and
  // the tunnel in one loop and completes each fragment before
  // looking again, so a FLUSH posted after (2) is only ever
  // observed after the last fragment completed; the STAT_TILES
  // wait below then covers the flushes themselves.
  {
    struct lgpu_tun_stat *ts =
        (struct lgpu_tun_stat *)GPU(LGPU_GPU_OFF_TUNSTAT);
    struct lgpu_stats *sh_stats =
        (struct lgpu_stats *)GPU(LGPU_GPU_OFF_STATS + 128 * LGPU_BLK_SH);
    volatile uint64_t *sh_req = &sh_stats->c[LGPU_STAT_REQ];
    const uint64_t sh_target =
        ts[LGPU_TUN_VS_DISPATCH2].pushed + ts[LGPU_TUN_FS_STAMP2].pushed;
    for (uint64_t i = 0; i < 4000000000ull; i++) {
      if (*sh_req >= sh_target) break;
      if (i == 3999999999ull) { fw_fail(14); return -1; }
    }
    volatile uint64_t *fr_pushed = &ts[LGPU_TUN_FRAG2].pushed;
    volatile uint64_t *fr_popped = &ts[LGPU_TUN_FRAG2].popped;
    for (uint64_t i = 0; i < 4000000000ull; i++) {
      if (*fr_pushed == *fr_popped) break;
      if (i == 3999999999ull) { fw_fail(16); return -1; }
    }
  }
  for (uint32_t tile_id = 0; tile_id < LGPU_MAX_TILES; tile_id++) {
    if (!tile_has_stamps[tile_id]) continue;
    struct lgpu_be2_req fr;
    memset(&fr, 0, sizeof(fr));
    fr.type = LGPU_BE2_FLUSH;
    fr.tile_id = tile_id;
    ring_push(LGPU_GPU_OFF_Q2_BE, &fr, sizeof(fr));
    flushes++;
  }
  // The drain waits on work queued behind the whole fragment
  // backlog (SH warp runs + TEX round trips feed BE), so the cap
  // is a watchdog, not a schedule: ~4e9 polls.
  for (uint64_t i = 0; i < 4000000000ull; i++) {
    if (*be_tiles >= tiles_before + flushes) break;
    if (i == 3999999999ull) { fw_fail(13); return -1; }
  }
  ah->n_prims = 0;
  hal_fence();
  return 0;
}

static uint32_t exec_submission2(const struct lgpu_submission *sub) {
  uint64_t cmd_off = (uint64_t)sub->reserved[0] |
                     ((uint64_t)sub->reserved[1] << 32);
  uint32_t cmd_len = sub->reserved[2];
  const struct lgpu_packet *pkts = (const struct lgpu_packet *)GPU(cmd_off);
  struct exec2_state st;
  memset(&st, 0, sizeof(st));
  uint32_t draws = 0;
  for (uint32_t i = 0; i * sizeof(struct lgpu_packet) < cmd_len; i++) {
    const struct lgpu_packet *p = &pkts[i];
    switch (p->opcode) {
      case LGPU_PKT_END:
        if (exec2_drain_d2() != 0) { fw_fail(21); return LGPU_DONE_BAD_MAGIC; }
        if (!draws) fw_fail(27);
        return draws ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
      case LGPU_PKT_SET_BUNDLE:
        st.bundle_off = p->a;
        break;
      case LGPU_PKT_SET_VBUF:
        st.vbuf_off = p->a;
        st.vbuf_bytes = (uint32_t)p->b;
        st.vstride = (uint32_t)p->c;
        break;
      case LGPU_PKT2_SET_IBUF:
        st.ibuf_off = p->a;
        break;
      case LGPU_PKT2_SET_DRAWSTATE:
        st.draw_state_off = p->a;
        break;
      case LGPU_PKT2_SET_PASS:
        st.pass_depth = (uint32_t)p->a & 1u;
        memcpy(&st.pass_depth_clear, &p->b, 4);
        break;
      case LGPU_PKT2_SET_ELEMS: {
        const uint32_t ea = (uint32_t)p->a, eb = (uint32_t)(p->a >> 32);
        const uint32_t ec = (uint32_t)p->b, ed = (uint32_t)(p->b >> 32);
        memcpy(&st.elems[0], &ea, 4);
        memcpy(&st.elems[1], &eb, 4);
        memcpy(&st.elems[2], &ec, 4);
        memcpy(&st.elems[3], &ed, 4);
        st.n_elems = (uint32_t)p->c;
        break;
      }
      case LGPU_PKT_SET_VIEWPORT: {
        const uint32_t *fa = (const uint32_t *)&p->a;
        const uint32_t *fb = (const uint32_t *)&p->b;
        const uint32_t *fc = (const uint32_t *)&p->c;
        float *sc = st.vp_scale, *tr = st.vp_translate;
        memcpy(&sc[0], &fa[0], 4); memcpy(&sc[1], &fa[1], 4);
        memcpy(&sc[2], &fb[0], 4); memcpy(&tr[0], &fb[1], 4);
        memcpy(&tr[1], &fc[0], 4); memcpy(&tr[2], &fc[1], 4);
        break;
      }
      case LGPU_PKT_CLEAR:
        if (exec2_drain_d2() != 0) { fw_fail(22); return LGPU_DONE_BAD_MAGIC; }
        if (exec2_clear(&st, p->a, p->b) != 0) { fw_fail(23); return LGPU_DONE_BAD_MAGIC; }
        break;
      case LGPU_PKT2_DRAW_INDEXED:
        if (exec2_geom(&st, p, 1) != 0) { fw_fail(24); return LGPU_DONE_BAD_MAGIC; }
        draws++;
        break;
      case LGPU_PKT2_DRAW:
        if (exec2_geom(&st, p, 0) != 0) { fw_fail(24); return LGPU_DONE_BAD_MAGIC; }
        draws++;
        break;
      default:
        fw_fail(25);
        return LGPU_DONE_BAD_MAGIC;
    }
  }
  if (exec2_drain_d2() != 0) { fw_fail(26); return LGPU_DONE_BAD_MAGIC; }
  return draws ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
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
        fw_fail(25);
        return LGPU_DONE_BAD_MAGIC;
    }
  }
  return draws ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
}


// ------------------------------------------------------------ M4 compute
// DISPATCH submissions (LGPU_SUBMIT_OP_DISPATCH): the v2 packet
// set plus LGPU_PKT4_DISPATCH. A DISPATCH names a lgpu_cs_desc
// control record in GPU DRAM (built by MEM4, fetched in place);
// EXEC issues the dispatch's workgroups to SH over Q4_SH in
// batches of LGPU_M4_BATCH — the D3 quantum. Draw packets and
// DISPATCH packets interleave at packet boundaries in one stream:
// the geometry/tile machinery above runs exactly as at M2 between
// dispatches, and each dispatch drains fully before the next
// packet is decoded.
//
// Ordering (G2 + the plan's M4 sentence): the bulk buffers the
// dispatch reads start in host space and migrate via Copy Engine
// jobs MEM4 posts AFTER this submission. The submission carries
// the DMA watermark (reserved[3]): the LGPU_REG_DMA_STATUS value
// that must be reached before the first DISPATCH executes. EXEC
// waits for it here — the firmware is the ordering authority —
// and records the observed counts in lgpu_cs_stat as evidence.
static uint32_t cs_seq = 7000;
static int cs_watermark_done;

static int exec4_dispatch(const struct lgpu_submission *sub,
                          uint64_t desc_off) {
  const struct lgpu_cs_desc *d =
      (const struct lgpu_cs_desc *)GPU(desc_off);
  if (d->magic != LGPU_CS_DESC_MAGIC) { fw_fail(33); return -1; }
  // Run boundary for SH's watch assignment (§2.3): re-grant
  // before this dispatch's first Q4_SH post.
  realloc_sh_watches();
  // M5 evidence: count every DISPATCH packet EXEC runs (the AS
  // build's twelve land here; M4 runs count too, harmlessly).
  ((struct lgpu_m5_stat *)GPU(LGPU_GPU_OFF_M5STAT))->build_dispatches++;
  if (!cs_watermark_done) {
    cs_watermark_done = 1;
    const uint32_t wm = sub->reserved[3];
    struct lgpu_cs_stat *cs =
        (struct lgpu_cs_stat *)GPU(LGPU_GPU_OFF_CS_STAT);
    cs->fw_watermark = wm;
    if (wm) {
      uint32_t polls = 0;
      for (uint64_t i = 0; i < 4000000000ull; i++) {
        if (hal_reg_read(LGPU_REG_DMA_STATUS) >= wm) break;
        polls++;
        if (i == 3999999999ull) { fw_fail(31); return -1; }
      }
      cs->fw_wait_polls = polls;
      cs->fw_status_dispatch = hal_reg_read(LGPU_REG_DMA_STATUS);
      hal_fence();
    }
  }
  const uint32_t gx = d->grid[0], gy = d->grid[1], gz = d->grid[2];
  const uint64_t total = (uint64_t)gx * gy * gz;
  if (total == 0 || total > (1ull << 22)) { fw_fail(34); return -1; }
  struct lgpu_cs_stat *cs =
      (struct lgpu_cs_stat *)GPU(LGPU_GPU_OFF_CS_STAT);
  volatile uint64_t *wg_done = &cs->wg_done;
  const uint64_t base = *wg_done;
  uint64_t pushed = 0;
  while (pushed < total) {
    uint64_t batch = total - pushed;
    if (batch > LGPU_M4_BATCH) batch = LGPU_M4_BATCH;
    for (uint64_t i = 0; i < batch; i++) {
      const uint64_t lin = pushed + i;
      struct lgpu_sh4_req r;
      memset(&r, 0, sizeof(r));
      r.type = LGPU_SH4_CS_WG;
      r.seq = ++cs_seq;
      r.desc_off = desc_off;
      r.wgid[0] = (uint32_t)(lin % gx);
      r.wgid[1] = (uint32_t)((lin / gx) % gy);
      r.wgid[2] = (uint32_t)(lin / ((uint64_t)gx * gy));
      r.wg_linear = (uint32_t)lin;
      ring_push(LGPU_GPU_OFF_Q4_SH, &r, sizeof(r));
      hal_reg_write(DB(LGPU_BLK_SH), r.seq);
    }
    pushed += batch;
    // Drain the batch before issuing the next (the batch is the
    // D3 quantum; the ring can never hold more than one batch).
    for (uint64_t i = 0; i < 4000000000ull; i++) {
      if (*wg_done >= base + pushed) break;
      if (REG(DBST(LGPU_BLK_SH)) == 0xDEAD) { fw_fail(32); return -1; }
      if (i == 3999999999ull) { fw_fail(32); return -1; }
    }
  }
  return 0;
}

static uint32_t exec_submission4(const struct lgpu_submission *sub) {
  uint64_t cmd_off = (uint64_t)sub->reserved[0] |
                     ((uint64_t)sub->reserved[1] << 32);
  uint32_t cmd_len = sub->reserved[2];
  const struct lgpu_packet *pkts = (const struct lgpu_packet *)GPU(cmd_off);
  struct exec2_state st;
  memset(&st, 0, sizeof(st));
  cs_watermark_done = 0;
  uint32_t draws = 0, dispatches = 0;
  for (uint32_t i = 0; i * sizeof(struct lgpu_packet) < cmd_len; i++) {
    const struct lgpu_packet *p = &pkts[i];
    switch (p->opcode) {
      case LGPU_PKT_END:
        if (exec2_drain_d2() != 0) { fw_fail(21); return LGPU_DONE_BAD_MAGIC; }
        if (draws + dispatches != sub->n_draws) { fw_fail(35); return LGPU_DONE_BAD_MAGIC; }
        return (draws + dispatches) ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
      case LGPU_PKT_SET_BUNDLE:
        st.bundle_off = p->a;
        break;
      case LGPU_PKT_SET_VBUF:
        st.vbuf_off = p->a;
        st.vbuf_bytes = (uint32_t)p->b;
        st.vstride = (uint32_t)p->c;
        break;
      case LGPU_PKT2_SET_IBUF:
        st.ibuf_off = p->a;
        break;
      case LGPU_PKT2_SET_DRAWSTATE:
        st.draw_state_off = p->a;
        break;
      case LGPU_PKT2_SET_PASS:
        st.pass_depth = (uint32_t)p->a & 1u;
        memcpy(&st.pass_depth_clear, &p->b, 4);
        break;
      case LGPU_PKT2_SET_ELEMS: {
        const uint32_t ea = (uint32_t)p->a, eb = (uint32_t)(p->a >> 32);
        const uint32_t ec = (uint32_t)p->b, ed = (uint32_t)(p->b >> 32);
        memcpy(&st.elems[0], &ea, 4);
        memcpy(&st.elems[1], &eb, 4);
        memcpy(&st.elems[2], &ec, 4);
        memcpy(&st.elems[3], &ed, 4);
        st.n_elems = (uint32_t)p->c;
        break;
      }
      case LGPU_PKT_SET_VIEWPORT: {
        const uint32_t *fa = (const uint32_t *)&p->a;
        const uint32_t *fb = (const uint32_t *)&p->b;
        const uint32_t *fc = (const uint32_t *)&p->c;
        float *sc = st.vp_scale, *tr = st.vp_translate;
        memcpy(&sc[0], &fa[0], 4); memcpy(&sc[1], &fa[1], 4);
        memcpy(&sc[2], &fb[0], 4); memcpy(&tr[0], &fb[1], 4);
        memcpy(&tr[1], &fc[0], 4); memcpy(&tr[2], &fc[1], 4);
        break;
      }
      case LGPU_PKT_CLEAR:
        if (exec2_drain_d2() != 0) { fw_fail(22); return LGPU_DONE_BAD_MAGIC; }
        if (exec2_clear(&st, p->a, p->b) != 0) { fw_fail(23); return LGPU_DONE_BAD_MAGIC; }
        break;
      case LGPU_PKT2_DRAW_INDEXED:
        if (exec2_geom(&st, p, 1) != 0) { fw_fail(24); return LGPU_DONE_BAD_MAGIC; }
        draws++;
        break;
      case LGPU_PKT2_DRAW:
        if (exec2_geom(&st, p, 0) != 0) { fw_fail(24); return LGPU_DONE_BAD_MAGIC; }
        draws++;
        break;
      case LGPU_PKT4_DISPATCH:
        if (exec4_dispatch(sub, p->a) != 0) return LGPU_DONE_BAD_MAGIC;
        dispatches++;
        break;
      default:
        fw_fail(25);
        return LGPU_DONE_BAD_MAGIC;
    }
  }
  if (exec2_drain_d2() != 0) { fw_fail(26); return LGPU_DONE_BAD_MAGIC; }
  if (draws + dispatches != sub->n_draws) { fw_fail(35); return LGPU_DONE_BAD_MAGIC; }
  return (draws + dispatches) ? LGPU_DONE_OK : LGPU_DONE_BAD_MAGIC;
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
    } else if (sub->opcode == LGPU_SUBMIT_OP_DRAW2) {
      comp.status = exec_submission2(sub);
      comp.n_draws_executed = (comp.status == LGPU_DONE_OK)
                                  ? sub->n_draws : 0;
    } else if (sub->opcode == LGPU_SUBMIT_OP_DISPATCH) {
      struct lgpu_cs_stat *cs =
          (struct lgpu_cs_stat *)GPU(LGPU_GPU_OFF_CS_STAT);
      cs->fw_status_consume = hal_reg_read(LGPU_REG_DMA_STATUS);
      hal_fence();
      comp.status = exec_submission4(sub);
      comp.n_draws_executed = (comp.status == LGPU_DONE_OK)
                                  ? sub->n_draws : 0;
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
  program_boot_tunnels();
  program_boot_watches();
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
