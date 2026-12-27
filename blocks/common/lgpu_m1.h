// lgpu_m1.h — M1 pinned formats for the LGPU block-validation phase.
//
// Governing doc: docs/plans/LGPU_Block_Validation_Plan.md §5 (formats owned
// by M1: dispatch tokens, fragment records) and §6 M1. Builds on the
// M0 formats in lgpu_block.h (spaces, register file, CT mailbox, DMA
// jobs) — this header adds the M1 GPU-space layout, the shader bundle
// format, the command-packet stream, the per-block work rings, the
// setup record / bin arena, and the traffic-stats region.
//
// All structures are fixed-width, little-endian, naturally aligned,
// and shared verbatim between host-native code, GPU block processes,
// and the RISC-V firmware (which sees GPU offset o at DRAM_BASE + o).
#ifndef LGPU_M1_H
#define LGPU_M1_H

#include "lgpu_block.h"

// ------------------------------------------------------- GPU layout (M1)
#define LGPU_GPU_OFF_BUNDLE   0x1200000ull  // shader bundle (COMP output)
#define LGPU_GPU_OFF_VBUF     0x1210000ull  // raw vertex buffer (scene data)
#define LGPU_GPU_OFF_CMDBUF   0x1220000ull  // command-packet stream
#define LGPU_GPU_OFF_ARENA    0x1300000ull  // bin arena: setup rec + tiles
#define LGPU_ARENA_SIZE       0x400000ull   // 4 MiB
#define LGPU_GPU_OFF_VSIN     0x1700000ull  // VS attribute records (S9 ABI)
#define LGPU_GPU_OFF_VSOUT    0x1710000ull  // VS output slots (S9 ABI)
#define LGPU_GPU_OFF_TILEC    0x1800000ull  // resident tile color buffer
#define LGPU_GPU_OFF_TILED    0x1810000ull  // resident tile depth buffer
#define LGPU_GPU_OFF_FB       0x1A00000ull  // framebuffer image (FB_W*FB_H*4)
#define LGPU_GPU_OFF_Q_GEOM   0x1C00000ull  // work rings (see below)
#define LGPU_GPU_OFF_Q_RAST   0x1C10000ull
#define LGPU_GPU_OFF_Q_SH     0x1C20000ull  // 8192 x 256 B entries
#define LGPU_GPU_OFF_Q_BE     0x1E40000ull  // 8192 x 384 B entries
#define LGPU_GPU_OFF_STATS    0x2200000ull  // per-block traffic counters
#define LGPU_GPU_OFF_TILEINFO 0x2208000ull  // per-tile state table
#define LGPU_GPU_OFF_SHDBG    0x2210000ull  // SH directed-stamp rt dump

#define LGPU_FB_W 800u
#define LGPU_FB_H 600u
#define LGPU_TILE 64u
#define LGPU_TILES_X ((LGPU_FB_W + LGPU_TILE - 1) / LGPU_TILE)  // 13
#define LGPU_TILES_Y ((LGPU_FB_H + LGPU_TILE - 1) / LGPU_TILE)  // 10
#define LGPU_MAX_TILES (LGPU_TILES_X * LGPU_TILES_Y)             // 130

// ------------------------------------------------------ host layout (M1)
#define LGPU_HOST_OFF_SCENE  0x200000ull  // FE scene record + vertices
#define LGPU_HOST_OFF_BUNDLE 0x210000ull  // COMP bundle output
#define LGPU_HOST_OFF_PKTS   0x230000ull  // REC packets + fixup table
#define LGPU_HOST_OFF_ALLOC  0x240000ull  // MEM allocation table
#define LGPU_HOST_OFF_STAGE2 0x250000ull  // MEM staging: final cmd buffer
#define LGPU_HOST_OFF_FB     0x400000ull  // WSI framebuffer readback

// ------------------------------------------------------------ work rings
// One generic ring shape for every firmware/block work queue (the CT
// shape of M0, reused): header + fixed-size entries, single producer
// per ring at M1, head written by the producer, tail by the consumer.
// Wake is by the consumer block's doorbell register (register file,
// LGPU_REG_BLOCK_DB pairs); completion is the block's status register
// (firmware/block dispatch) or the stats/tileinfo regions (pipelined
// fragment path).
#define LGPU_RING_MAGIC 0x52494E47u  // 'RING'

struct lgpu_ring_hdr {
  uint32_t magic;
  uint32_t version;
  uint32_t n_entries;
  uint32_t entry_size;
  volatile uint32_t head;  // producer: next slot to fill
  volatile uint32_t tail;  // consumer: next slot to drain
  uint32_t reserved[10];
};  // 64 bytes

// --------------------------------------------------------- shader bundle
// The only shader form in the pipeline (plan §4): COMP emits it in
// host space, MEM places it in GPU space, every consumer reads it
// from GPU DRAM. Words are the translator's verbatim .text output.
#define LGPU_BUNDLE_MAGIC 0x424E444Cu  // 'BNDL'

struct lgpu_bundle_hdr {
  uint32_t magic;
  uint32_t version;
  uint32_t vs_off;         // byte offset of VS words from bundle start
  uint32_t vs_words;
  uint32_t fs_off;         // byte offset of FS words from bundle start
  uint32_t fs_words;
  uint32_t interp_channels;  // FS: flat interp channels referenced
  uint32_t vs_in_slots;
  uint32_t vs_out_slots;
  uint32_t uses_textures;    // nonzero -> not admitted at M1 (no TEX)
  uint32_t reserved[6];
};  // 64 bytes

// ------------------------------------------------------------ FE scene
#define LGPU_SCENE_MAGIC 0x53434E45u  // 'SCNE'

struct lgpu_scene {
  uint32_t magic;
  uint32_t version;
  uint32_t vertex_count;
  uint32_t vertex_stride;   // bytes per raw vertex (20 for the demo)
  float viewport_scale[3];
  float viewport_translate[3];
  float clear[4];           // clear color (r,g,b,a) f32
  uint32_t fb_w, fb_h;
  uint32_t reserved[8];
};  // 128 bytes; raw vertices follow at +128 in the scene region

// --------------------------------------------------- command packets
// REC records this packet stream in host space (with a fixup table);
// MEM builds the final stream with GPU offsets in the `a` fields.
// The GPU-resident stream is what the firmware decodes (HW §6.1 role).
enum lgpu_pkt_op {
  LGPU_PKT_END = 0,
  LGPU_PKT_SET_BUNDLE = 1,  // a = bundle GPU offset
  LGPU_PKT_SET_VBUF = 2,    // a = vbuf GPU offset, b = bytes, c = stride
  LGPU_PKT_SET_VIEWPORT = 3,  // a = scale[0..1], b = scale[2]+translate[0],
                              // c = translate[1..2] (f32 pairs)
  LGPU_PKT_CLEAR = 4,       // a = clear r,g f32 bits; b = clear b,a bits
  LGPU_PKT_DRAW = 5,        // a = vertex count, b = first vertex
};

struct lgpu_packet {
  uint32_t opcode;
  uint32_t arg0;
  uint64_t a, b, c;
};  // 32 bytes

// Fixup table entry (host only): packet[field] takes the GPU offset
// of `object` once MEM has allocated it.
enum lgpu_fixup_obj { LGPU_OBJ_BUNDLE = 1, LGPU_OBJ_VBUF = 2 };
struct lgpu_fixup {
  uint32_t packet_idx;
  uint32_t field;   // 0 = a, 1 = b, 2 = c
  uint32_t object;  // enum lgpu_fixup_obj
  uint32_t reserved;
};  // 16 bytes

struct lgpu_pkt_area {
  uint32_t n_packets;
  uint32_t n_fixups;
  uint32_t reserved[6];
  // struct lgpu_packet packets[]; then struct lgpu_fixup fixups[];
};

// MEM allocation table (host space): the GPU offsets MEM assigned.
struct lgpu_alloc {
  uint64_t bundle_off;
  uint64_t vbuf_off;
  uint64_t cmd_off;
  uint32_t cmd_len;
  uint32_t reserved[3];
  uint64_t reserved2[4];
};  // 64 bytes

// Submission payload v2: the M0 struct lgpu_submission with
// opcode LGPU_SUBMIT_OP_DRAW; cmd_off/cmd_len ride in reserved[0..2].
#define LGPU_SUBMIT_OP_DRAW 1u
#define LGPU_SUB_CMD_OFF_LO(r) ((r)[0])
#define LGPU_SUB_CMD_OFF_HI(r) ((r)[1])
#define LGPU_SUB_CMD_LEN(r) ((r)[2])

// ------------------------------------------------------- dispatch tokens
// GEOM request (firmware -> Geometry Front-End), ring Q_GEOM.
enum lgpu_geom_type { LGPU_GEOM_DRAW = 1 };
struct lgpu_geom_req {
  uint32_t type;
  uint32_t seq;
  uint64_t bundle_off;
  uint64_t vbuf_off;
  uint32_t vcount;
  uint32_t vstride;
  float vp_scale[3];
  float vp_translate[3];
  uint64_t arena_off;
  uint32_t reserved[16];
};  // 128 bytes

// RAST request (firmware -> Binning+Rasterizer), ring Q_RAST, one per
// tile of the D2 pull queue.
struct lgpu_rast_req {
  uint32_t type;   // 1 = rasterize tile
  uint32_t seq;
  uint32_t tile_id;
  uint32_t tx, ty;
  uint64_t setup_off;   // GPU offset of the setup record
  uint32_t reserved[24];
};  // 128 bytes

// SH request (GEOM -> SH for VS; RAST -> SH for FS stamps), ring Q_SH.
// stage: 0 = VS, 1 = FS. VS form: in_off/out_off/count describe the
// S9-ABI record arrays. FS form: one 4x4 stamp — coverage mask in
// lane order (lane i <-> stamp pixel swizzle of the sim), interp
// coefficients in FS attr space (attr = FS input channel), the
// perspective w plane triple, and the position z/w plane triples
// for the FS param block (qword 68, E-S5-1).
enum lgpu_sh_stage { LGPU_SH_VS = 0, LGPU_SH_FS = 1 };
struct lgpu_sh_req {
  uint32_t stage;
  uint32_t seq;
  uint64_t bundle_off;
  uint64_t in_off;
  uint64_t out_off;
  uint32_t count;
  uint32_t tile_id;
  uint32_t stamp_x, stamp_y;
  uint32_t mask;
  float coef_a0[3];
  float coef_dadx[3];
  float coef_dady[3];
  float w_a0, w_dadx, w_dady;
  float pos_a0[6];   // z plane (a0,dadx,dady), w plane (a0,dadx,dady)
  uint32_t facing;
  uint32_t reserved[31];
};  // 256 bytes

// BE request (firmware -> BE for CLEAR; SH -> BE for fragments),
// ring Q_BE.
enum lgpu_be_type { LGPU_BE_CLEAR = 1, LGPU_BE_FRAG = 2 };
struct lgpu_be_req {
  uint32_t type;
  uint32_t tile_id;
  uint32_t stamp_x, stamp_y;
  uint32_t mask;          // lane-order coverage (FRAG)
  uint32_t reserved0;
  uint32_t colors[16][4]; // FRAG: rtwrite f32 bits per lane;
                          // CLEAR: colors[0] = clear rgba f32 bits
  uint32_t reserved[26];
};  // 384 bytes

// ------------------------------------------------------------- bin arena
// Setup record written by SETUP (in GEOM) to the arena; consumed by
// RAST. Planes are llvmpipe's fixed-point half-edges (FIXED_ORDER=8,
// lp_setup_tri.c scalar form); coefficients are the setup JIT's
// calc_coef4 output for all 8 channels (0..3 = position slot xyzw,
// 4..7 = varying slot rgba).
struct lgpu_plane {
  int64_t c;
  int32_t dcdx;
  int32_t dcdy;
  int32_t eo;
  int32_t reserved;
};  // 24 bytes

struct lgpu_setup_rec {
  struct lgpu_plane plane[3];
  float coef_a0[8];
  float coef_dadx[8];
  float coef_dady[8];
  int32_t bbox[4];   // x0,y0,x1,y1 pixels (inclusive/exclusive per lp)
  uint32_t frontfacing;
  uint32_t n_tiles;
  uint32_t reserved[13];
};  // 256 bytes

// Tile entry in the arena (at arena_off + 4096), one per touched
// tile; the firmware's D2 pull queue sorts these by cost descending.
struct lgpu_tile_entry {
  uint16_t tx, ty;
  uint32_t cost;   // covered-stamp estimate (BIN accounting)
  uint64_t reserved;
};  // 16 bytes

#define LGPU_ARENA_TILES_OFF 4096u
#define LGPU_ARENA_STAMPS_OFF 8192u  // per-tile stamp scratch (RAST)

// Per-tile state (tileinfo region), written by RAST (open + stamp
// count) and BE (fragments seen + flushed state).
enum lgpu_tile_state { LGPU_TILE_EMPTY = 0, LGPU_TILE_OPEN = 1,
                       LGPU_TILE_DONE = 2 };
struct lgpu_tileinfo {
  volatile uint32_t state;
  uint32_t tx, ty;
  uint32_t n_stamps;
  volatile uint32_t frags_seen;
  uint32_t reserved[11];
};  // 64 bytes

// ------------------------------------------------------------ statistics
// Traffic counters per block (stats region, indexed by
// enum lgpu_block_id). Counter meanings are per block and documented
// in each block's source; the gate requires every block on the path
// to show nonzero traffic in its primary counters.
struct lgpu_stats {
  uint64_t c[16];
};  // 128 bytes per block

#define LGPU_STAT_REQ    0   // requests consumed
#define LGPU_STAT_ITEMS  1   // primary work items (draws/stamps/frags)
#define LGPU_STAT_WARPS  2   // SH: warps executed
#define LGPU_STAT_TILES  3   // tiles produced (GEOM) / done (BE)
#define LGPU_STAT_ERR    4   // hard errors raised
#define LGPU_STAT_STAMPS 5   // RAST: stamps emitted; BE: frags committed

// SH directed-stamp debug dump: the rtwrite colors of the stamp at
// (LGPU_SHDBG_X, LGPU_SHDBG_Y), for the Spike checker differential.
#define LGPU_SHDBG_MAGIC 0x53444247u  // 'SDBG'
#define LGPU_SHDBG_X 400u
#define LGPU_SHDBG_Y 300u
struct lgpu_shdbg {
  uint32_t magic;
  uint32_t stamp_x, stamp_y;
  uint32_t mask;
  uint32_t rt_bits[16][4];
  uint32_t reserved[8];
};  // 320 bytes

// Ring consumers index entries by struct size; the structs must be
// exactly the ring entry sizes (a stride mismatch corrupts every
// entry after the first — found at M1 bring-up).
_Static_assert(sizeof(struct lgpu_geom_req) == 128, "geom req stride");
_Static_assert(sizeof(struct lgpu_rast_req) == 128, "rast req stride");
_Static_assert(sizeof(struct lgpu_sh_req) == 256, "sh req stride");
_Static_assert(sizeof(struct lgpu_be_req) == 384, "be req stride");

#endif  // LGPU_M1_H
