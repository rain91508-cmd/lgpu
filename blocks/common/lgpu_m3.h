// lgpu_m3.h — M3 formats and parameters: TEX asynchronous +
// implicit synchronization (G7 as ruled), SH warp scheduling, and
// the Mandelbulb (fractal) workload through the block pipeline.
//
// M3 changes BEHAVIOR, not formats: the pinned M2 records
// (lgpu_tex_req / lgpu_tex_resp with request_id, lgpu_sh2_req,
// lgpu_draw_state, the bundle header) are unchanged. What M3 adds
// here is (a) the sizing treatment for the fractal shader bundle,
// (b) the per-draw constants publication the fractal FS needs,
// (c) the marshaling convention for the previously unimplemented
// tex.load / tex.store funct3s within the pinned request payload,
// and (d) the scheduler / scoreboard parameters and the M3
// statistics assignments that carry the gate's evidence.
//
// G7 as implemented (the ruled text; spec language lands at M6):
//   - tex ops are SENDS: the issuing warp posts the pinned request
//     and continues executing. There is no tex.sync instruction.
//   - Scoreboard: a tex result register is pending from issue
//     until its response is installed. An instruction reading a
//     pending register parks the warp; independent instructions
//     and further tex issues proceed.
//   - Implicit drain: bar.wg, the scoped fences, syncwarp, and
//     endpgm do not take effect while the warp has tex STORES
//     outstanding.
//   - The per-warp outstanding queue is bounded by
//     LGPU_TEXQ_DEPTH (8 >= the ruled minimum of 4); issuing into
//     a full queue parks the warp until a response frees a slot.
//   - Killed lanes: a tex load response landing for a lane that
//     was killed or exited after issue is dropped for that lane;
//     tex stores already issued complete (their participating-lane
//     set was snapshotted into the request at issue).
//   - Memory model: a warp's own tex store is invisible to its own
//     later tex loads until a sync point (bar.wg / fence / endpgm)
//     drains it — the drain orders the store's completion ahead of
//     any load issued after the sync point.
#ifndef LGPU_M3_H
#define LGPU_M3_H

#include "lgpu_m2.h"

// ------------------------------------------------------------ sizing
// The fractal FS translates to ~19.6k words (19,537 measured at M3
// bring-up; the sim phase recorded 19,475–19,666 across runs — the
// variant's word count moves, its output does not). The v2 bundle
// regions (64 KiB host at LGPU_HOST_OFF_BUNDLE2, 64 KiB GPU at
// LGPU_GPU_OFF_BUNDLE) hold at most ~7.9k words of shader payload
// after the header and tex-slot records, so the fractal bundle
// (~79 KiB) cannot ride them. The M3 regions are sized at 1 MiB:
// the full bundle (header + VS words + FS words + tex-slot
// records) at the measured size is ~80 KiB, so 1 MiB carries it
// with >12x headroom — the same order of headroom the v2 regions
// have over the texquad bundle (~7 KiB in 64 KiB). COMP3's capture
// arrays are sized to the same budget (LGPU_COMP3_MAX_WORDS words
// per stage = 256 KiB of words, inside the 1 MiB region alongside
// the second stage and records).
#define LGPU_HOST_OFF_BUNDLE3 0x600000ull  // COMP3 bundle output, 1 MiB
#define LGPU_HOST_OFF_SCENE3  0x700000ull  // FE3 scene3 record
#define LGPU_HOST_OFF_PKTS3   0x710000ull  // REC3 packets + fixups
#define LGPU_HOST_OFF_ALLOC3  0x720000ull  // MEM3 allocation table
#define LGPU_HOST_OFF_STAGE3B 0x730000ull  // MEM3 staging: final cmd buf
#define LGPU_BUNDLE3_SIZE     0x100000ull  // 1 MiB, host and GPU alike
#define LGPU_GPU_OFF_BUNDLE3  0x3400000ull // bundle3 in GPU space, 1 MiB
#define LGPU_GPU_OFF_CONST3   0x3500000ull // per-draw constants, 64 KiB
#define LGPU_CONST3_SIZE      0x10000ull
#define LGPU_COMP3_MAX_WORDS  65536u       // per-stage capture cap

// ------------------------------------------------------------ scheduler
// SH resident-warp slots: the v2 dispatch is one warp, so a slot
// is one in-flight sh2 request. 8 slots bound the resident set;
// the TEXREQ ring (64) and the per-warp queue (8) bound the tex
// backlog a full residency can generate to 64 — exactly the ring
// depth, and SH additionally flow-controls its posts against the
// ring's tail, so the ring can never be lapped.
#define LGPU_SH3_SLOTS    8u
// Per-warp tex outstanding bound (G7 (iii), >= 4 ruled).
#define LGPU_TEXQ_DEPTH   8u
// TEX in-flight table depth: requests ingested from the ring and
// not yet completed. 16 < ring depth 64; SH's aggregate backlog
// (8 warps x 8) can exceed it, which is fine — TEX ingests as
// table slots free, and SH parks warps whose queue is full.
#define LGPU_TEX3_INFLIGHT 16u

// ------------------------------------------------------------ draw state ext
// The fractal FS reads its push constants as UBO 0: the translator
// lowers the access to a load from param word
// LGPU_PARAM_FS_CONST_BASE_W (36), whose value must be a pointer
// the SH block publishes per draw (the sim's FS shim published the
// llvmpipe constants pointer there). In block form the constants
// live in GPU space, placed by MEM3; the per-draw pointer source
// is this extension record, written by MEM3 immediately after the
// draw's lgpu_draw_state (at draw_state_off + 128) and flagged by
// LGPU_M3_DS_CONST in the draw state's reserved[2] (reserved[0..1]
// carry the bundle offset, per M2). SH publishes
// params[36] = GPU(const_off) when the flag is set, and 0 (the M2
// behavior) otherwise. No pinned struct changes.
#define LGPU_M3_DS_CONST 0x1u  // lgpu_draw_state.reserved[2] bit
struct lgpu_draw_state3_ext {
  uint64_t const_off;      // GPU offset of the constants buffer
  uint32_t const_bytes;
  uint32_t reserved0;
  uint64_t reserved1[2];
};  // 32 bytes, at draw_state_off + sizeof(struct lgpu_draw_state)
_Static_assert(sizeof(struct lgpu_draw_state3_ext) == 32,
               "draw state3 ext size");

// ------------------------------------------------------------ tex.load/store
// Marshaling convention for LGPU_TEX_F3_LOAD / LGPU_TEX_F3_STORE
// within the pinned lgpu_tex_req payload (M3 defines it for these
// previously unimplemented funct3s; the struct does not change).
// Per the ISA spec the f-group holds integer texel coords in
// f[B..B+3] (bit patterns) and, for store, data in f[B+4..B+7].
// The request carries six per-lane payload slots (coords[4], lod,
// level); SH marshals:
//   LOAD:  coords[0..1] = x, y bit patterns (f[B], f[B+1]);
//          coords[2..3] = f[B+2], f[B+3] (z/layer, w — unused by
//          the 2D form); lod/level unused.
//   STORE: coords[0] = x bits (f[B]), coords[1] = y bits (f[B+1]),
//          coords[2] = data.r (f[B+4]), coords[3] = data.g
//          (f[B+5]), lod = data.b (f[B+6]), level = data.a bits
//          (f[B+7]).
// The 2D form is what M3 implements (descriptor target 2D, level
// 0); z/layer addressing for storage ops is M4+ scope. TEX
// executes LOAD/STORE directly against the level-0 descriptor for
// format 1 (R8G8B8A8_UNORM) images: LOAD returns byte/255.0f per
// channel (the fetch conversion), STORE writes
// round(clamp(v,0,1)*255) per channel. Gates item 8 adds the
// raw-move formats 9/13/14/15/16 (R32G32 FLOAT/UINT/SINT, R64
// UINT/SINT): the texel's 8 bytes move raw -- LOAD returns the
// two texel words at rgba[l][0..1] (rgba[l][2..3] zero), STORE
// takes data words 0/1 -- with the texel size taken from the ISA
// table (lgpu_desc_fmt_texel_bytes, lgpu_m2.h) for every accepted
// format. The R16G16B16A16 family (DESC_FMT 7, 17-20) is not
// accepted: its semantics is per-channel conversion, not a texel
// move. Out-of-range lanes are dropped (no fault, no write).
// Other formats fault, as do misaligned / out-of-table handles
// (D-ISA-13, as for all ops).

//   IATOM (the iatom group, pinned 2026-12-07): the request's
//   group field carries LGPU_IATOM_FUNCT5 (tex-group requests
//   carry LGPU_TEX_FUNCT5); funct3/aux carry the iatom op
//   family/form. Per lane: coords[0] = x bits (f[B]), coords[1]
//   = y bits (f[B+1]), coords[2] = z/layer bits (f[B+2]),
//   coords[3] = f[B+3] (unused), lod = value bits (f[B+4]),
//   level = compare bits (f[B+5]). The response's rgba[l][0]
//   carries the old texel value's bits; SH installs it NaN-boxed
//   at f[B]. TEX executes the integer AMO forms through
//   lgpu_bus_atomic (the section 5.5 discipline: the RMW is the
//   memory system's) for descriptor format 8 (R32_FLOAT — the
//   only 32-bit scalar format the descriptor table carries),
//   target 2D, level 0; the float forms, the wrap forms and
//   compare-exchange have no bus primitive and fault, as do
//   other formats/targets — out of coverage, like LOAD/STORE on
//   a non-format-1 image.
//   Gates item 8 (2026-12-16): the 64-bit scalar formats 15/16
//   (R64_UINT / R64_SINT) join the arm at RMW width 8 (the
//   format's texel size from the ISA table). For the 64-bit
//   form, lod and level carry the value pair itself (f[B+4] low,
//   f[B+5] high) — compare-exchange has no accepted form in
//   block coverage, so the pair displaces nothing — and the
//   response's rgba[l][0..1] carry the old texel's low/high
//   words; SH installs both at destination bank slots 0..1 for
//   lanes whose descriptor names a 64-bit format.
//
// ------------------------------------------------------------ M3 statistics
// SH block (stats block LGPU_BLK_SH), beyond the M1/M2 slots
// (c[0]=REQ c[1]=ITEMS c[2]=WARPS c[4]=ERR c[8]=tex sends):
//   c[9]  = scoreboard parks (instruction read/wrote a pending
//           tex register and the warp parked)
//   c[10] = per-warp tex outstanding high-water mark (max over
//           all warps of loads+stores in flight at once)
//   c[11] = implicit-drain parks (bar.wg / fence / syncwarp /
//           endpgm waited for outstanding tex stores)
//   c[12] = queue-full parks (issue into a full LGPU_TEXQ_DEPTH
//           queue)
//   c[13] = warp slices run by the scheduler
//   c[14] = slices run while at least one other resident warp was
//           parked on tex (interleave evidence)
//   c[15] = load-response lanes dropped at install (lane killed
//           or exited between issue and arrival)
// TEX block (stats block LGPU_BLK_TEX), beyond M2 slots
// (c[0]=REQ c[1]=ITEMS c[4]=ERR c[8+funct3]=per-op counts):
//   c[5]  = in-flight table high-water mark
//   c[6]  = out-of-order completions (a response posted while an
//           earlier-ingested request was still in flight)
//   c[7]  = requests completed (== responses posted)

#endif  // LGPU_M3_H
