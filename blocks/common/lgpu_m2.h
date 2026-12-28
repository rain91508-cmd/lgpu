// lgpu_m2.h — M2 pinned formats for the LGPU block-validation phase.
//
// Governing doc: docs/plans/LGPU_Block_Validation_Plan.md §5 (formats owned
// by M2: fragment records completed, tex request/response behind its
// final format) and §6 M2. Builds on lgpu_block.h (M0) and
// lgpu_m1.h (M1) — those headers are untouched; everything here is
// new: the v2 GPU-space layout (second-generation rings, arena,
// texture regions), the descriptor tables (ADR-0013), the per-draw
// state record, the generalized scene/packet stream, the prim setup
// record, and the TEX request/response pair.
//
// Conventions carried from M1: fixed-width little-endian structs,
// naturally aligned, shared verbatim between host-native code, GPU
// block processes, and the RISC-V firmware. GPU-space "addresses" in
// descriptors are GPU-space OFFSETS (each process translates to its
// own mapping) — the one place the sim phase's host-pointer form had
// to change at the block cut.
#ifndef LGPU_M2_H
#define LGPU_M2_H

#include "lgpu_m1.h"

// ------------------------------------------------------- GPU layout (M2)
#define LGPU_GPU_OFF_Q2_GEOM   0x2300000ull  // 16 x 128 B
#define LGPU_GPU_OFF_Q2_RAST   0x2310000ull  // 256 x 128 B
#define LGPU_GPU_OFF_Q2_SH     0x2320000ull  // 8192 x 320 B
#define LGPU_GPU_OFF_Q2_BE     0x25C0000ull  // 8192 x 512 B
// Ring-region sizing rule: a ring's region must hold the 64-byte
// header PLUS n_entries * entry_size. Q2_TEXREQ originally sat
// immediately after Q2_BE (8192 x 512 B), whose slot area then
// overwrote the TEXREQ header on the 8192nd BE entry (M2 bring-up
// finding F-RING); the TEX rings now start one page later.
#define LGPU_GPU_OFF_Q2_TEXREQ 0x29C1000ull  // 64 x 1408 B
#define LGPU_GPU_OFF_Q2_TEXRESP 0x29D9000ull // 64 x 1024 B
#define LGPU_GPU_OFF_ARENA2    0x2A00000ull  // prim arena, 4 MiB
#define LGPU_GPU_OFF_TEXIMG    0x2E00000ull  // texture texel data, 1 MiB
#define LGPU_GPU_OFF_IMGTAB    0x2F00000ull  // image descriptor table
#define LGPU_GPU_OFF_SAMPTAB   0x2F10000ull  // sampler descriptor table
#define LGPU_GPU_OFF_DSTATE    0x2F20000ull  // draw-state records, 16 x 128 B
#define LGPU_GPU_OFF_DEPTHIMG  0x3000000ull  // depth image f32 (FB_W*FB_H)
#define LGPU_GPU_OFF_IBUF      0x3200000ull  // index buffer

#define LGPU_ARENA2_HDR_SIZE   4096u
#define LGPU_ARENA2_PRIM_SIZE  16384u
#define LGPU_ARENA2_MAX_PRIMS  240u
#define LGPU_ARENA2_TILES_OFF  4096u    // tile entries, per prim slot
#define LGPU_ARENA2_STAMPS_OFF 8192u    // per-tile stamp scratch (RAST)

// ------------------------------------------------------ host layout (M2)
#define LGPU_HOST_OFF_SCENE2  0x280000ull  // scene2 + verts + indices + tex
#define LGPU_HOST_OFF_BUNDLE2 0x300000ull
#define LGPU_HOST_OFF_PKTS2   0x310000ull
#define LGPU_HOST_OFF_ALLOC2  0x320000ull
#define LGPU_HOST_OFF_STAGE2B 0x330000ull

// ------------------------------------------------- descriptors (ADR-0013)
// Image descriptor: one entry per mip level of an image, 32 bytes.
// base_va is the GPU-space offset of that level's texel data (tightly
// packed rows: row_stride = width * bytes-per-texel for the M2 set).
struct lgpu_img_desc {
  uint64_t base_va;
  uint32_t row_stride;
  uint32_t img_stride;
  uint32_t width;
  uint32_t height;
  uint32_t depth;
  uint8_t format;    // isa DESC_FMT_* (1 = R8G8B8A8_UNORM;
                     // texel sizes in lgpu_desc_fmt_texel_bytes)
  uint8_t target;    // pipe target (2 = PIPE_TEXTURE_2D)
  uint8_t tiling;    // 0 = linear
  uint8_t levels;    // total levels of the image (in every entry)
};
_Static_assert(sizeof(struct lgpu_img_desc) == 32, "img desc size");

// Texel size in bytes per DESC_FMT code (gates item 8, ruling
// 12A): the block-side mirror of isa/lgpu_isa.py
// DESC_FMT_TEXEL_BYTES, the single source -- the values here are
// that table transcribed, and the two must move together. Block
// TEX's load/store/iatom arms take their texel size from this
// table, never a hardcoded width. Index 0 (DESC_FMT_NONE) is 0.
static inline unsigned lgpu_desc_fmt_texel_bytes(uint8_t fmt) {
  static const uint8_t tab[21] = {
      0,                 // 0 NONE
      4, 4, 4, 4,        // 1-4 R8G8B8A8/B8G8R8A8 UNORM/SRGB
      1, 2,              // 5 R8_UNORM, 6 R8G8_UNORM
      8,                 // 7 R16G16B16A16_FLOAT
      4, 8, 16,          // 8 R32_FLOAT, 9 R32G32_FLOAT,
                         // 10 R32G32B32A32_FLOAT
      4, 4,              // 11 R8G8B8A8_SNORM, 12 D32_SFLOAT
      8, 8, 8, 8,        // 13 R32G32_UINT, 14 R32G32_SINT,
                         // 15 R64_UINT, 16 R64_SINT
      8, 8, 8, 8,        // 17-20 R16G16B16A16 UINT/SINT/UNORM/SNORM
  };
  return fmt < 21 ? tab[fmt] : 0;
}

// Per-entry sample-stride side table (gates item 2, ruled
// 2026-12-14): one uint32_t per image entry, located in GPU space
// immediately after the image descriptor table (byte offset
// img_table_off + img_table_bytes). It carries the multisample
// per-sample byte stride the 32-byte descriptor has no field
// for; 0 marks a single-sample entry. The table builders
// (lgpu_mem2.c / lgpu_mem4.c) publish it beside the descriptor
// table, mirroring the sim's img_entry_sample_stride[] side
// array. No block consumer reads it yet: no block form addresses
// a multisample image (tex load/store/iatom are outside the
// block subset, and this descriptor model carries no sample
// count) -- the carriage exists so the published table keeps the
// same shape as the sim's.

// Per-entry sparse side table (gates item 3, ruled 2026-12-14):
// one lgpu_sparse_side record per image entry, located in GPU
// space immediately after the sample-stride side table (byte
// offset img_table_off + img_table_bytes + n_entries * 4). It
// carries what a sparse entry's tile addressing needs and the
// 32-byte descriptor has no field for: the tile dimensions in
// texels, the page index of the entry's base within its
// resource allocation, and the GPU offset / word count of the
// entry's residency bitmap (one bit per page of the resource
// allocation; a texel is resident iff the bit for its full
// resource offset is set). An all-zero record marks a dense
// entry. The table builders (lgpu_mem2.c / lgpu_mem4.c)
// publish it beside the descriptor table, mirroring the sim's
// img_entry_sparse_* side arrays. No block consumer reads it:
// block TEX's storage arms gate on tiling == 0 and fault any
// non-linear entry, no block producer can create a sparse
// entry (no tiling code is assigned), and the descriptor
// bytes stay frozen -- the carriage exists so the published
// table keeps the same shape as the sim's.
struct lgpu_sparse_side {
  uint32_t tile_w;        // tile width in texels (0 = dense entry)
  uint32_t tile_h;        // tile height in texels
  uint32_t tile_d;        // tile depth in texels
  uint32_t base_page;     // page index of the entry base in its resource
  uint32_t bitmap_off;    // GPU offset of the residency bitmap (0 = none)
  uint32_t bitmap_words;  // residency bitmap length in uint32_t words
  uint32_t is_3d;         // resource is 3D: z tiles; else z is the layer
  uint32_t reserved;
};
_Static_assert(sizeof(struct lgpu_sparse_side) == 32, "sparse side size");

// Per-entry samples side table (gates item 7, ruled 2026-12-14):
// one uint32_t per image entry, located in GPU space immediately
// after the sparse side table (byte offset img_table_off +
// img_table_bytes + n_entries * 4 + n_entries *
// sizeof(struct lgpu_sparse_side)). It carries the entry's sample
// count -- the value dquery.samples returns -- which the 32-byte
// descriptor has no field for. The table builders (lgpu_mem2.c /
// lgpu_mem4.c) publish it beside the descriptor table, mirroring
// the sim's img_entry_samples[] side array, and block TEX's
// dquery arm reads it for the samples form. Unlike the
// sample-stride table the stored value is the count itself (1 =
// single-sample); block scenes are single-sample by construction,
// so their builders publish 1 for every entry.

// Sampler descriptor, 16 bytes. Filter/wrap bytes are pipe enum
// values (the E-S3-1 pin: wrap CLAMP=1, CLAMP_TO_EDGE=2; mipfilter
// NONE=2). compare_func: 0 = compare off, else pipe compare func + 1.
struct lgpu_samp_desc {
  uint8_t wrap_s, wrap_t, wrap_r;
  uint8_t min_filter, mag_filter, mip_filter;
  uint8_t compare_func;
  uint8_t max_aniso;
  float lod_bias;
  uint8_t min_lod_x16, max_lod_x16, border_color_idx, reserved;
};
_Static_assert(sizeof(struct lgpu_samp_desc) == 16, "samp desc size");

// --------------------------------------------------------- vertex format
struct lgpu_elem {
  uint16_t offset;   // byte offset within the vertex
  uint8_t ncomp;     // float32 components (1..4)
  uint8_t reserved;
};  // 4 bytes

// ------------------------------------------------------------- scene (v2)
// FE's workload capture in host space. Data arrays (vertices, indices,
// texture texels) live at the *_off host offsets below the header.
#define LGPU_SCENE2_MAGIC 0x53434E32u  // 'SCN2'
#define LGPU_MAX_DRAWS 8u
#define LGPU_MAX_SAMPLERS 4u

struct lgpu_draw2 {
  uint32_t index_count;    // 0 -> non-indexed draw (vertex_count used)
  uint32_t first_index;
  uint32_t vertex_count;   // non-indexed draws
  uint32_t first_vertex;
  int32_t scissor[4];      // x, y, w, h (pixels)
  uint32_t sampler_idx;    // sampler table entry for this draw
  uint32_t reserved[2];
};  // 48 bytes

struct lgpu_scene2 {
  uint32_t magic;
  uint32_t version;
  uint32_t vertex_count;   // vertices in the vertex buffer
  uint32_t vertex_stride;
  struct lgpu_elem elems[4];
  uint32_t n_elems;
  uint32_t index_count;    // indices in the index buffer (0 = none)
  float viewport_scale[3];
  float viewport_translate[3];
  float clear[4];
  uint32_t fb_w, fb_h;
  uint32_t has_depth;
  float depth_clear;
  uint32_t depth_func;     // pipe func (PIPE_FUNC_LESS = 1)
  uint32_t depth_write;
  uint32_t n_draws;
  uint32_t tex_levels;     // 0 = no texture in this scene
  uint32_t tex_dim;        // level-0 extent (square pattern texture)
  uint32_t n_samplers;
  uint32_t verts_off;      // host-space offsets of the data arrays
  uint32_t idx_off;
  uint32_t tex_off;
  struct lgpu_draw2 draws[LGPU_MAX_DRAWS];
  struct lgpu_samp_desc samplers[LGPU_MAX_SAMPLERS];
  uint32_t reserved[8];
};  // 640 bytes

// ------------------------------------------------------ packets (v2 set)
// The v1 opcodes (lgpu_m1.h) keep their meaning; M2 adds:
enum lgpu_pkt2_op {
  LGPU_PKT2_SET_IBUF = 6,       // a = ibuf GPU offset, b = bytes
  LGPU_PKT2_SET_DRAWSTATE = 7,  // a = draw index (fixup -> state addr)
  LGPU_PKT2_SET_PASS = 8,       // a = flags (bit0: depth attached)
  LGPU_PKT2_DRAW_INDEXED = 9,   // a = index count, b = first index,
                                // c = base vertex
  LGPU_PKT2_DRAW = 10,          // a = vertex count, b = first vertex
  LGPU_PKT2_SET_ELEMS = 11,     // a = elems[0..1] packed (4 B each:
                                // u16 offset, u8 ncomp, u8 reserved),
                                // b = elems[2..3] packed, c = n_elems.
                                // Completes the v2 set: lgpu_geom2_req
                                // carries the element list, and no
                                // pinned packet could convey it.
};
enum lgpu_fixup2_obj {
  LGPU_OBJ_IBUF = 3,
  LGPU_OBJ_DRAWSTATE = 4,  // field <- DSTATE base + packet.a * 128
};

// Submission payload v2: M0 struct, opcode DRAW2; cmd stream rides
// in reserved[0..2] exactly as at M1.
#define LGPU_SUBMIT_OP_DRAW2 2u

// MEM allocation table (v2): GPU offsets MEM assigned.
struct lgpu_alloc2 {
  uint64_t bundle_off;
  uint64_t vbuf_off;
  uint64_t ibuf_off;
  uint64_t cmd_off;
  uint32_t cmd_len;
  uint32_t reserved[3];
  uint64_t reserved2[4];
};  // 72 bytes

// ---------------------------------------------------------- draw state
// Per-draw state record in GPU space (written by MEM, read by the
// firmware, GEOM, RAST, SH): the texture binding for the draw (the
// descriptor tables are shared; the handles select this draw's
// sampler entry), the scissor, and the depth mode. This is the
// block form of what the sim's FS shim rebuilt per frag call.
// The mode's func field carries the pipe depth func + 1 (the
// Vulkan compare-op encoding used by the scene/draw-state side,
// where 0 would mean "no func"); LGPU_DEPTH_FUNC decodes it back
// to the pipe func (PIPE_FUNC_NEVER..ALWAYS = 0..7).
#define LGPU_DEPTH_MODE(func, write, enable) \
  ((uint32_t)(func) | ((uint32_t)(write) << 8) | ((uint32_t)(enable) << 9))
#define LGPU_DEPTH_FUNC(mode) (((mode) & 0xFFu) - 1u)
#define LGPU_DEPTH_WRITE(mode) (((mode) >> 8) & 1u)
#define LGPU_DEPTH_ON(mode) (((mode) >> 9) & 1u)

struct lgpu_draw_state {
  uint64_t img_table_off;
  uint32_t img_table_bytes;
  uint32_t samp_table_bytes;
  uint64_t samp_table_off;
  uint64_t handles[8];       // param-block qword 4+slot values
  int32_t scissor[4];
  uint32_t depth_mode;       // LGPU_DEPTH_MODE pack; 0 = no depth
  uint32_t reserved[5];      // reserved[0..1]: the bundle GPU offset
                             // (u64) — MEM publishes it here so RAST
                             // can fill SH2 fragment records (the
                             // rast2 request carries no bundle field)
};  // 128 bytes
_Static_assert(sizeof(struct lgpu_draw_state) == 128, "draw state size");

// Shader bundle v2 trailer: the M1 bundle header, with
// reserved[0] = number of tex slot records, reserved[1] = byte
// offset of the records from the bundle start (after the FS words).
struct lgpu_tex_slot_rec {
  uint32_t kind;       // 1 = image, 2 = sampler
  uint32_t cbuf;       // translator's source constant buffer
  uint32_t offset;     // translator's source offset in the cbuf
  uint32_t reserved;
};  // 16 bytes
#define LGPU_BUNDLE_NTEXSLOTS(h) ((h)->reserved[0])
#define LGPU_BUNDLE_TEXSLOTS_OFF(h) ((h)->reserved[1])

// ------------------------------------------------------- dispatch tokens
// GEOM request v2 (firmware -> Geometry Front-End), ring Q2_GEOM.
struct lgpu_geom2_req {
  uint32_t type;   // 2 = indexed/general draw
  uint32_t seq;
  uint64_t bundle_off;
  uint64_t vbuf_off;
  uint64_t ibuf_off;
  uint32_t vcount;       // vertices in the buffer (VS shades all)
  uint32_t vstride;
  uint32_t icount;       // 0 = non-indexed
  uint32_t first_index;
  uint32_t first_vertex; // base vertex added to indices / first drawn
  uint32_t n_elems;
  struct lgpu_elem elems[4];
  float vp_scale[3];
  float vp_translate[3];
  uint64_t arena_off;        // arena2 base
  uint64_t draw_state_off;
  uint32_t reserved[4];
};  // 128 bytes
_Static_assert(sizeof(struct lgpu_geom2_req) == 128, "geom2 req stride");

// Arena2 header: GEOM writes the prim count after the geometry phase.
struct lgpu_arena2_hdr {
  uint32_t magic;    // 'ARN2'
  uint32_t n_prims;
  uint32_t reserved[14];
};  // 64 bytes
#define LGPU_ARENA2_MAGIC 0x41524E32u

// Prim setup record (SETUP output for one clipped triangle), at the
// prim slot base in arena2; tile entries follow at +LGPU_ARENA2_TILES_OFF.
struct lgpu_setup_rec2 {
  struct lgpu_plane plane[3];
  float coef_a0[8];
  float coef_dadx[8];
  float coef_dady[8];
  int32_t bbox[4];
  uint32_t frontfacing;
  uint32_t n_tiles;
  int32_t scissor[4];
  uint64_t draw_state_off;
  uint32_t depth_mode;
  uint32_t reserved[25];
};  // 320 bytes
_Static_assert(sizeof(struct lgpu_setup_rec2) == 320, "setup rec2 size");

// RAST request v2 (firmware -> Binning+Rasterizer), ring Q2_RAST.
struct lgpu_rast2_req {
  uint32_t type;   // 2
  uint32_t seq;
  uint32_t tile_id;
  uint32_t tx, ty;
  uint64_t setup_off;        // prim setup record (arena2)
  uint64_t draw_state_off;
  uint32_t reserved[22];
};  // 128 bytes
_Static_assert(sizeof(struct lgpu_rast2_req) == 128, "rast2 req stride");

// SH request v2 (GEOM -> SH for VS; RAST -> SH for FS stamps),
// ring Q2_SH. FS form carries up to 4 interp channels (the varying
// slot's components, in translator channel order) and the draw state.
enum lgpu_sh2_flags { LGPU_SH2_DEPTH = 1u << 0 };  // emit depth to BE
struct lgpu_sh2_req {
  uint32_t stage;    // enum lgpu_sh_stage
  uint32_t seq;
  uint64_t bundle_off;
  uint64_t in_off;
  uint64_t out_off;
  uint32_t count;
  uint32_t tile_id;
  uint32_t stamp_x, stamp_y;
  uint32_t mask;
  float coef_a0[4];
  float coef_dadx[4];
  float coef_dady[4];
  float w_a0, w_dadx, w_dady;
  float pos_a0[6];
  uint32_t facing;
  uint64_t draw_state_off;
  uint32_t flags;            // enum lgpu_sh2_flags
  uint32_t reserved[41];
};  // 320 bytes
_Static_assert(sizeof(struct lgpu_sh2_req) == 320, "sh2 req stride");

// BE request v2 (firmware -> BE for CLEAR2; SH -> BE for FRAG2),
// ring Q2_BE.
enum lgpu_be2_type {
  LGPU_BE2_CLEAR = 3, LGPU_BE2_FRAG = 4,
  LGPU_BE2_FLUSH = 5,  // tile_id: flush the resident tile if it is
                       // this one (D2 interleaves prims, so a tile's
                       // last fragment is known only to the
                       // firmware's queue; FLUSH rides the same ring,
                       // ordered after that tile's FRAGs)
};
struct lgpu_be2_req {
  uint32_t type;
  uint32_t tile_id;
  uint32_t stamp_x, stamp_y;
  uint32_t mask;
  uint32_t depth_mode;
  uint32_t colors[16][4];    // FRAG2: rtwrite f32 bits; CLEAR2: [0]
  float depth[16];           // FRAG2: per-lane depth; CLEAR2: [0] clear
  uint32_t reserved[42];
};  // 512 bytes
_Static_assert(sizeof(struct lgpu_be2_req) == 512, "be2 req stride");

// ------------------------------------------------------------ TEX block
// Tex request/response (plan §5: owned by M2 in synchronous-first
// form; the format is final — request ids are carried from the
// start so M3's async discipline changes behavior, not formats).
// One request = one warp tex op (all 32 lanes). Coords are the full
// warp's per-lane values: consecutive groups of 4 lanes are the 2x2
// quads gallivm derives rho from, exactly as the interpreter hands
// them to the service. Handles are per-lane (divergent handles are
// grouped sampler-side, as in the sim callback).
#define LGPU_TEX_REQ_TYPE 1u

struct lgpu_tex_req {
  uint32_t type;       // 1
  uint32_t funct3;     // LGPU_TEX_F3_* / LGPU_IATOM_F3_* (per group);
                       // LGPU_DQUERY_F3_* for the query group
  uint32_t aux;        // gather component; LGPU_IATOM_AUX_* form
                       // for the iatom group; second-bank flags
                       // for the tex/stex groups (Landing 2)
  uint32_t group;      // funct7 low-5 group tag: LGPU_TEX_FUNCT5,
                       // LGPU_IATOM_FUNCT5 or LGPU_STEX_FUNCT5 (was
                       // reserved0; claimed by the iatom landing
                       // 2026-12-07, stex added by the sparse
                       // residency landing 2026-12-07 — the record
                       // size and layout do not change, and records
                       // fabricated with the field zeroed still read
                       // as the tex group everywhere);
                       // LGPU_DQUERY_FUNCT5 added by Landing 2
                       // (the descriptor-query group)
  uint64_t request_id;
  uint64_t img_table_off;    // descriptor tables (launch state)
  uint64_t samp_table_off;
  uint32_t img_table_bytes;
  uint32_t samp_table_bytes;
  uint32_t active;           // warp active mask at the tex op
  uint32_t dead;             // warp dead (helper) mask
  uint64_t img_handle[32];
  uint64_t samp_handle[32];
  float coords[32][4];       // JIT coord rows per lane, marshaled
                             // by SH from the op's SPR source bank
                             // at the slot-table positions
                             // (Landing 2)
  float lod[32];             // lod/bias/level scalar per lane, from
                             // the source bank's post-coordinate
                             // slot (Landing 2)
  uint32_t level[32];        // dquery: level operand (x[rs2]) per
                             // lane; iatom compare operand; store
                             // data word 3 (M3 packing)
  uint32_t reserved[18];
};  // 1408 bytes
_Static_assert(sizeof(struct lgpu_tex_req) == 1408, "tex req stride");

enum lgpu_tex_status { LGPU_TEX_OK = 0, LGPU_TEX_FAULT = 1 };
struct lgpu_tex_resp {
  uint64_t request_id;
  uint32_t status;           // enum lgpu_tex_status
  uint32_t reserved0;
  uint32_t rgba[32][4];      // sample-class result bits (SH NaN-boxes)
  uint64_t size_result[32];  // dquery results (packed size pair /
                             // levels / samples count; lodq:
                             // clamped lod bits | computed lod
                             // bits << 32, B-LODQ)
  uint32_t residency[32];    // stex group: per-lane residency code
                             // (nonzero = resident), claimed from
                             // reserved by the sparse residency
                             // landing 2026-12-07 — the record size
                             // and layout do not change. Written by
                             // TEX only for stex requests; the block
                             // TEX has no sparse path, so the field
                             // reads 0 (not resident) block-side.
  uint32_t reserved[28];
};  // 1024 bytes
_Static_assert(sizeof(struct lgpu_tex_resp) == 1024, "tex resp stride");

// TEX traffic counters beyond the shared LGPU_STAT_* slots:
// c[8 + funct3] counts ops by funct3.

#endif  // LGPU_M2_H
