/* lgpu_stream.h — fabric stream tunnels: shared definitions
 * (fabric stage 1; docs/spec/top/LGPU_Fabric_Communication_Spec.md §3).
 *
 * A channel type is fixed by the architecture — a typed,
 * fixed-format connection, basically a fixed-type function call:
 * one producer block type, one consumer block type, one pinned
 * record format, one scope. A tunnel is one bound instance of a
 * type: a finite fabric resource (a FIFO of the type's depth)
 * bound by the firmware to one producer instance and one
 * consumer instance, programmed at boot / run boundaries through
 * the binding table below + the LGPU_REG_TUN_COMMIT doorbell,
 * and frozen while a run executes.
 *
 * This header carries only definitions — the channel-type
 * registry, the binding and status formats, the GPU-space
 * placements, and the fabric backing layout — so the RISC-V
 * firmware and the Python supervisors can share them with the
 * block processes. The push/pop API itself (lgpu_bus_stream_*)
 * is in lgpu_bus.h, next to the bus primitives it joins.
 */
#ifndef LGPU_STREAM_H
#define LGPU_STREAM_H

#include "lgpu_m5.h"  // the whole pinned-format chain (m1..m5)

// ------------------------------------------------------------ scopes
// Scope is a property of the channel TYPE, never of a binding
// (spec §3.2): a slice-scope type binds only between instances
// of one slice; a GPU-scope type may bind any instances.
enum lgpu_stream_scope { LGPU_SCOPE_SLICE = 0, LGPU_SCOPE_GPU = 1 };

// ------------------------------------------------------ channel types
// Channel-type ids. At boot the firmware binds type t at table
// index t, so in this single-instance model a tunnel's ID is its
// channel-type id (the binding table is the configuration; the
// ID is the table index — spec §3.3).
enum lgpu_tun_type {
  LGPU_TUN_VS_DISPATCH1 = 0,  // GEOM  -> SH,  lgpu_sh_req
  LGPU_TUN_FS_STAMP1    = 1,  // RAST  -> SH,  lgpu_sh_req
  LGPU_TUN_FRAG1        = 2,  // SH    -> BE,  lgpu_be_req
  LGPU_TUN_VS_DISPATCH2 = 3,  // GEOM2 -> SH,  lgpu_sh2_req
  LGPU_TUN_FS_STAMP2    = 4,  // RAST2 -> SH,  lgpu_sh2_req
  LGPU_TUN_FRAG2        = 5,  // SH    -> BE2, lgpu_be2_req
  LGPU_TUN_TEX_REQ      = 6,  // SH    -> TEX, lgpu_tex_req
  LGPU_TUN_TEX_RESP     = 7,  // TEX   -> SH,  lgpu_tex_resp
  LGPU_TUN_RT_REQ       = 8,  // SH    -> RT,  lgpu_rt_req
  LGPU_TUN_RT_RESP      = 9,  // RT    -> SH,  lgpu_rt_resp
  LGPU_TUN_NTYPES       = 10
};

/* FIFO depth per type: fabric parameters with these defaults
 * (spec §3.2), overridable per type at build time. FRAG depth 64
 * preserves the pacing headroom of the 8192-deep rings it
 * replaces (producers kept >= 32 slots free); TEX_REQ depth 16
 * matches TEX's in-flight table depth. */
#ifndef LGPU_TUN_VS_DISPATCH1_DEPTH
#define LGPU_TUN_VS_DISPATCH1_DEPTH 16
#endif
#ifndef LGPU_TUN_FS_STAMP1_DEPTH
#define LGPU_TUN_FS_STAMP1_DEPTH 16
#endif
#ifndef LGPU_TUN_FRAG1_DEPTH
#define LGPU_TUN_FRAG1_DEPTH 64
#endif
#ifndef LGPU_TUN_VS_DISPATCH2_DEPTH
#define LGPU_TUN_VS_DISPATCH2_DEPTH 16
#endif
#ifndef LGPU_TUN_FS_STAMP2_DEPTH
#define LGPU_TUN_FS_STAMP2_DEPTH 16
#endif
#ifndef LGPU_TUN_FRAG2_DEPTH
#define LGPU_TUN_FRAG2_DEPTH 64
#endif
#ifndef LGPU_TUN_TEX_REQ_DEPTH
#define LGPU_TUN_TEX_REQ_DEPTH 16
#endif
#ifndef LGPU_TUN_TEX_RESP_DEPTH
#define LGPU_TUN_TEX_RESP_DEPTH 16
#endif
#ifndef LGPU_TUN_RT_REQ_DEPTH
#define LGPU_TUN_RT_REQ_DEPTH 16
#endif
#ifndef LGPU_TUN_RT_RESP_DEPTH
#define LGPU_TUN_RT_RESP_DEPTH 16
#endif

/* The static channel-type registry (spec §3.1/§3.2). The v1/v2
 * block generations share block ids (enum lgpu_block_id): the
 * producer of VS_DISPATCH2 is the GEOM block type in its v2 form. */
struct lgpu_stream_type {
  const char *name;
  uint32_t producer_type;   // enum lgpu_block_id
  uint32_t consumer_type;   // enum lgpu_block_id
  uint32_t record_size;     // the pinned record struct's size
  uint32_t scope;           // enum lgpu_stream_scope
  uint32_t depth;           // FIFO depth (fabric parameter)
};

static const struct lgpu_stream_type lgpu_stream_types[LGPU_TUN_NTYPES] = {
  [LGPU_TUN_VS_DISPATCH1] = { "VS_DISPATCH1", LGPU_BLK_GEOM,
      LGPU_BLK_SH, sizeof(struct lgpu_sh_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_VS_DISPATCH1_DEPTH },
  [LGPU_TUN_FS_STAMP1] = { "FS_STAMP1", LGPU_BLK_RAST,
      LGPU_BLK_SH, sizeof(struct lgpu_sh_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_FS_STAMP1_DEPTH },
  [LGPU_TUN_FRAG1] = { "FRAG1", LGPU_BLK_SH,
      LGPU_BLK_BE, sizeof(struct lgpu_be_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_FRAG1_DEPTH },
  [LGPU_TUN_VS_DISPATCH2] = { "VS_DISPATCH2", LGPU_BLK_GEOM,
      LGPU_BLK_SH, sizeof(struct lgpu_sh2_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_VS_DISPATCH2_DEPTH },
  [LGPU_TUN_FS_STAMP2] = { "FS_STAMP2", LGPU_BLK_RAST,
      LGPU_BLK_SH, sizeof(struct lgpu_sh2_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_FS_STAMP2_DEPTH },
  [LGPU_TUN_FRAG2] = { "FRAG2", LGPU_BLK_SH,
      LGPU_BLK_BE, sizeof(struct lgpu_be2_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_FRAG2_DEPTH },
  [LGPU_TUN_TEX_REQ] = { "TEX_REQ", LGPU_BLK_SH,
      LGPU_BLK_TEX, sizeof(struct lgpu_tex_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_TEX_REQ_DEPTH },
  [LGPU_TUN_TEX_RESP] = { "TEX_RESP", LGPU_BLK_TEX,
      LGPU_BLK_SH, sizeof(struct lgpu_tex_resp), LGPU_SCOPE_SLICE,
      LGPU_TUN_TEX_RESP_DEPTH },
  [LGPU_TUN_RT_REQ] = { "RT_REQ", LGPU_BLK_SH,
      LGPU_BLK_RT, sizeof(struct lgpu_rt_req), LGPU_SCOPE_SLICE,
      LGPU_TUN_RT_REQ_DEPTH },
  [LGPU_TUN_RT_RESP] = { "RT_RESP", LGPU_BLK_RT,
      LGPU_BLK_SH, sizeof(struct lgpu_rt_resp), LGPU_SCOPE_SLICE,
      LGPU_TUN_RT_RESP_DEPTH },
};

// ------------------------------------------------------------ tunnels
/* Tunnel pools (spec §3.5): the binding table holds at most
 * LGPU_TUN_MAX tunnels — the per-slice pool plus the global
 * GPU-scope pool. A tunnel's ID is its binding-table index. */
#define LGPU_TUN_SLICE_POOL 16u
#define LGPU_TUN_GPU_POOL   8u
#define LGPU_TUN_MAX        (LGPU_TUN_SLICE_POOL + LGPU_TUN_GPU_POOL)

/* Instance identity (spec §3.3): block id in bits [7:0], slice
 * in bits [15:8], per-slice index in bits [23:16]. The current
 * model uses slice 0, index 0 throughout. */
#define LGPU_TUN_INSTANCE(blk, slice, idx) \
  ((uint32_t)(blk) | ((uint32_t)(slice) << 8) | ((uint32_t)(idx) << 16))
#define LGPU_TUN_INST_BLOCK(w) ((w) & 0xFFu)
#define LGPU_TUN_INST_SLICE(w) (((w) >> 8) & 0xFFu)
#define LGPU_TUN_INST_INDEX(w) (((w) >> 16) & 0xFFu)

/* Binding format (spec §3.3), one per tunnel, held in the
 * fabric-owned table region in GPU space. The firmware writes
 * bindings with enable = 0, completes the set, then rings
 * LGPU_REG_TUN_COMMIT; the fabric activates the set atomically
 * at the commit (in this process model: the bus stream layer
 * re-resolves its view whenever the commit value changes). */
struct lgpu_tunnel_binding {
  uint32_t type;       // channel-type id (enum lgpu_tun_type)
  uint32_t producer;   // instance word of the producing instance
  uint32_t consumer;   // instance word of the consuming instance
  uint32_t enable;     // 0 = unbound
  uint32_t depth;      // instantiated depth (the type's parameter)
  uint32_t reserved[3];
};  // 32 bytes
_Static_assert(sizeof(struct lgpu_tunnel_binding) == 32,
               "tunnel binding size");

/* GPU-space placements (spec §3.3 for the table; the status
 * region is stage 1's addition, in the free page after it). */
#define LGPU_GPU_OFF_TUNTAB  0x3FF3000ull  // LGPU_TUN_MAX bindings
#define LGPU_GPU_OFF_TUNSTAT 0x3FF4000ull  // LGPU_TUN_MAX stat entries

/* Per-tunnel fabric status, mirrored in GPU space by the stream
 * calls so the firmware can observe tunnel progress through its
 * DRAM window (the fabric backing itself is not firmware-
 * visible): pushed/popped are the FIFO's cumulative head/tail —
 * pushed is written only by the tunnel's producer process,
 * popped only by its consumer — and occupancy is pushed - popped
 * computed by the reader. EXEC's D2 drain discipline reads these
 * (firmware.c). type/depth are written at activation. */
struct lgpu_tun_stat {
  uint64_t pushed;
  uint64_t popped;
  uint32_t type;    // bound channel-type id; 0xFFFFFFFF = unbound
  uint32_t depth;   // instantiated depth
  uint32_t reserved[2];
};  // 32 bytes
_Static_assert(sizeof(struct lgpu_tun_stat) == 32, "tun stat size");

// --------------------------------------------------- fabric backing
/* The tunnels' FIFOs live in fabric-private shared memory: a
 * backing file next to the GPU backing ("<gpu_path>.fab"),
 * created and mapped by the bus stream layer (lgpu_bus.h) —
 * never part of the GPU address space, so tunnel data cannot be
 * reached by a block's bus transactions, only through the stream
 * calls. The layout is pinned here because the Python
 * supervisors (the directed checkers) drive tunnels through it
 * directly when they impersonate a producer or consumer, exactly
 * as they drive the memory rings.
 *
 * Layout: a header page, then one fixed-stride slot area per
 * tunnel. The stride covers the largest binding any tunnel can
 * take (max depth x max record), so a tunnel's area does not
 * move when it is rebound. Per-tunnel FIFO state (head/tail,
 * SPSC like the memory rings: head written by the producer only,
 * tail by the consumer only) sits in the header page. */
#define LGPU_FAB_MAGIC   0x46414252u  // 'FABR'
#define LGPU_FAB_VERSION 0x00010000u
#define LGPU_FAB_HDR_SIZE 4096u
#define LGPU_FAB_STATE_OFF 64u        // first lgpu_fab_tun entry
#define LGPU_FAB_MAX_DEPTH 64u        // >= every type's depth
#define LGPU_FAB_MAX_REC 1408u        // >= every record size
#define LGPU_FAB_TUN_STRIDE (LGPU_FAB_MAX_DEPTH * LGPU_FAB_MAX_REC)
#define LGPU_FAB_SLOTS_OFF LGPU_FAB_HDR_SIZE
#define LGPU_FAB_SIZE \
  (LGPU_FAB_SLOTS_OFF + LGPU_TUN_MAX * LGPU_FAB_TUN_STRIDE)

struct lgpu_fab_hdr {
  uint32_t magic;
  uint32_t version;
  uint32_t activated_gen;  // TUN_COMMIT value the FIFO state
                           // was last (re)initialized for
  uint32_t reserved;
  uint32_t reserved2[12];
};  // 64 bytes; per-tunnel state follows at LGPU_FAB_STATE_OFF
_Static_assert(sizeof(struct lgpu_fab_hdr) == 64, "fab hdr size");

struct lgpu_fab_tun {
  volatile uint32_t head;  // producer: next slot to fill
  volatile uint32_t tail;  // consumer: next slot to drain
  uint32_t depth;          // instantiated depth (activation)
  uint32_t rec_size;       // bound type's record size
};  // 16 bytes
_Static_assert(sizeof(struct lgpu_fab_tun) == 16, "fab tun size");

#endif  // LGPU_STREAM_H
