---
kind: landing
date: 2026-12-01
topic: block-m1-report
queue-id: none
blocks: []
supersedes: []
---

# Block-validation phase — M1 report: host SW + firmware bring-up

Status: **COMPLETE — gate PASS, checker PASS, M0 regression PASS**
(2026-11-29). Governing document: `docs/LGPU_Block_Validation_Plan.md`
§5/M1; substrate: `docs/reports/Block_M0_report.md`. No ruled
decision (G1–G8) was re-opened; no native fallback exists anywhere
in the pipeline (a translator decline or a missing block path
aborts the run — COMP checks for the decline marker explicitly).

## Gate evidence

Command: `blocks/harness/run_m1.sh` (build + harness + checker),
run dir kept outside the repo (`/Local/chenpeng/m1-runs/`).

- Host SW chain ran as separate processes: FE/REC → COMP → MEM →
  SUBMISSION → (firmware + blocks) → WSI. MEM and SUBMISSION
  self-audit: no GPU-space mapping in `/proc/self/maps`.
- COMP: bundle emitted from the fork translator's output for the
  triangle shaders — VS 16 words, FS 22 words, 3 interp channels,
  VS in 2 / out 2 slots, 0 tex slots; a "translation declined"
  marker in the translator output aborts the run.
- Firmware completion: magic ok, status 0 (OK), draws 1, token
  match.
- **Readback PNG md5 = `c04b34ff919861e468cd9fe3f76f9df9` — the
  contract golden. `tools/pngcmp.py` vs
  `tests/goldens/triangle.png`: 0 / 480,000 mismatched, max delta
  0, IDENTICAL.**
- Per-block traffic (gate assertions, all green):

  | block | traffic |
  |---|---|
  | GEOM | 1 request, 1 draw, 96 tiles binned |
  | RAST | 96 dispatches (one per tile), 9,798 stamps |
  | SH | 9,799 requests = 9,799 warps (1 VS + 9,798 FS) |
  | BE | 1 clear + 9,798 frags, **153,000 lanes committed** (= the S1 known coverage), 52 stamped tiles flushed |

- DMA audit: 7 jobs, 6 cross-space, requesters {SUBMISSION, MEM}
  only; every job `done`. All other block traffic stayed inside
  the pinned GPU-space formats (rings, arena, tileinfo, stats).
- Checker (below): PASS. M0 regression (`run_m0.sh`): PASS 3/3.

## What was built

Formats (`blocks/common/lgpu_m1.h`, M0 header untouched): shader
bundle header; command packets (SET_BUNDLE/SET_VBUF/SET_VIEWPORT/
CLEAR/DRAW/END) with a REC fixup table MEM resolves into the GPU
command stream; submission v2 (M0 `lgpu_submission`, opcode DRAW,
command-stream pointer in the reserved words); per-class dispatch
rings in GPU space (GEOM/RAST/SH/BE) with doorbell-register
dispatch; arena setup record (half-edge planes, 8 channels of
interp coefficients, bbox, bin tile entries with stamp-count
cost); per-tile info records (OPEN/DONE, stamp counts); per-block
stats region; SH debug dump region for the checker.

Host SW (native processes, `blocks/host/`, `blocks/submission/`):
- **FE/REC** (`lgpu_fe`): the triangle workload's scene (vertex
  buffer image) and the Vulkan-ordered packet stream (clear, draw)
  as DRAM formats with fixups for the not-yet-placed objects.
- **COMP** (`lgpu_comp`): runs the fork build's demo with
  `LGPU_SIM=1` and captures the sim translator's Xlgpu word dumps
  for the workload's own SPIR-V; emits the bundle as a DRAM
  format. Decline = hard failure (see Findings, F5).
- **MEM** (`lgpu_mem`): resolves fixups, places bundle / vertex
  buffer / command stream into GPU space **by DMA COPY jobs
  only**, writes the allocation table.
- **SUBMISSION** (`lgpu_submit_draw`): M0 submitter extended to a
  real draw submission (CT_POST via DMA, G2H eventfd wait,
  completion readback + CT_ACK, verifies status/draws/token).
- **WSI** (`lgpu_wsi`): framebuffer readback by DMA COPY into host
  space, PNG encode.

Firmware EXEC (`blocks/firmware/firmware.c`): real command
parsing + the D1 flow for one pass — CLEAR dispatch to BE, DRAW →
GEOM dispatch (doorbell seq 42), then the tile phase: the arena
tile list sorted into the **D2 pull queue** (cost descending,
tile-id tiebreak, deterministic), RAST dispatched per tile
(doorbell seq 1000+k), each stamped tile drained by waiting for
BE's flushed-tile counter before the next pull; the submission
completion is posted only after the last tile's flush, i.e. when
the framebuffer is fully written back in GPU space. M0 NULL
submissions still take the skeleton path (M0 gate unregressed).

Blocks (each its own process, pinned formats only):
- **Geometry FE** (`blocks/geom/`, VF·TG·PA·SETUP): VF builds the
  §9 VS input records from the vertex buffer; TG dispatches the
  VS warp to SH and waits; PA does the clipmask test (trivial
  reject = 0 tiles; partial clip = hard error at M1, general
  clipping is later scope) and the viewport transform in the
  shim's exact fmaf form; SETUP computes the fixed-point half-edge
  planes and the 8-channel interp coefficients in
  `lp_setup_tri.c` / `lp_state_setup.c`'s exact float sequence
  (all native code in the pipeline builds `-ffp-contract=off`);
  BIN emits the touched-tile list with bbox stamp-count cost.
- **Binning + Rasterizer** (`blocks/rast/`, BIN·RAST·INTERP):
  per-tile stamp walk over tile∩bbox with the setup planes'
  int64 edge evaluation (inside iff every plane value > 0, the
  scalar form of `lp_rast_tri_tmp.h`'s mask rule); emits one
  fragment record per covered stamp (lane-order mask, interp
  coefficient triples, w triple, position triples) to SH, after
  publishing the tile's final stamp count in its tileinfo record.
- **SH** (`blocks/sh/`): the extracted warp interpreter + a block
  shell (see seam inventory). VS launches marshal the §9 ABI from
  the VSIN region; FS launches marshal one stamp per warp from
  the fragment record; rtwrite results are posted to BE as FRAG
  records. A tex send is a **hard error** (the interpreter's tex
  callback is NULL, which faults the warp; the shell reports it
  and dies) — TEX does not exist yet and is not stubbed.
- **Render Backends** (`blocks/be/`, ZS·ROP·WB): CLEAR fills the
  framebuffer region with the packed clear color; FRAG records
  commit lanes into the resident tile color buffer (one resident
  tile, loaded on first touch); at the tile's stamp count, WB
  flushes the tile buffer to the framebuffer region and marks
  the tile DONE. UNORM pack is round-to-nearest
  (`clamp, ×255, +0.5, truncate` — the clear color packs to
  (13,18,31,255), matching the golden). ZS: this workload's
  pipeline has **no depth attachment and depth test disabled**,
  so ZS passes every covered lane and the depth tile region is
  initialized for form and never read — zero depth traffic,
  recorded here honestly; depth-tested draws are unexercised
  scope (see M2 needs).

## SH extraction-seam inventory (the plan's named M1 risk)

The interpreter (`lp_lgpu_interp.c`, 1,382 lines) was copied
**verbatim** from the Mesa fork (`lgpu-sim` tip `bea0d31`) into
`blocks/sh/`, with a provenance header; it compiles into the
block with no llvmpipe header in its include path. Every coupling
the fork version had was through `lp_lgpu_warp_state` fields;
each was re-homed:

| seam | fork form | M1 block form |
|---|---|---|
| param block sourcing | shim built the 80-qword block in-process from llvmpipe state | shell builds it per request from pinned formats: zeroed descriptor tables (no tex at M1), FS position z/w triples from the fragment record at qword 68 (E-S5-1) |
| tex callback | gallivm sampling service in-process | **NULL — a tex send faults the warp and the block hard-errors** (TEX lands at M2) |
| SLM sourcing | `thread_data->shared` pointer | per-warp zeroed scratch window; graphics stages address no SLM at M1 (CS SLM is M4) |
| JIT-ABI structs | `lp_jit.h` FS args, draw vertex headers | pinned DRAM formats only: bundle header, §9 VS input/output regions, fragment records, BE frag records |
| CSR provider | callback reading llvmpipe task state | shell function of the request record (pix coords, facing, stage, lane/vertex ids) |
| interp coefficients | gallivm coefficient arrays in-process | SETUP → arena setup record → RAST fragment record → shell |
| per-lane stacks | shim-owned allocations | shell-owned, 256 KiB/lane unified |

## Checker (plan §3.6)

The Xlgpu Spike extlib gained the **interp** instruction (it was
the one S-phase instruction the extlib never implemented): a
harness-only launch-state CSR (0x8F5) points at a guest struct
carrying pix coords, per-attr coefficient triples, the w triple
and the channel count; the handler reproduces the interpreter's
interp evaluation op-for-op. `blocks/checker/` gained
`gen_m1_checker.py` (extracts the gate run's own bundle words,
VS input/output, setup coefficients and SH debug dump from the
run's space images), `m1_harness.c` (directed VS thread for
vertex 0; directed FS thread for pixel (402,302) = stamp
(400,300) lane 12) and `run_m1_checker.sh`. **Result: VS output
slots and the FS rtwrite capture are bit-exact vs the SH block's
execution of the same bundles.** (Harness note: the VS output
buffer starts zeroed, matching the pipeline's fresh VSOUT
region — the translator's VS never stores the vec3 varying's w
component, so that word is initial-state, not shader output, on
both sides.)

## Findings

- **F1 (grouping, positive).** The interpreter extracted
  cleanly: no llvmpipe include, no fusion proved load-bearing.
  The S-phase seam design (all couplings through the warp-state
  struct) carried the block cut exactly as G5 intended.
- **F2 (SETUP contract).** llvmpipe's setup normalizes triangle
  orientation (`triangle_both`: negative-area triangles swap
  v0/v1, attributes included, and flip the front-facing flag)
  *before* planes and coefficients are computed. The swap is
  part of the SETUP output contract — GEOM replicates it
  bit-exactly; PA/SETUP cannot be split from the front-facing
  determination. (Found the hard way: without the swap every
  plane's interior test inverts and coverage is empty.)
- **F3 (ZS unexercised).** Neither M1's triangle nor M2's
  texquad has a depth attachment; the ZS function's M1 form is
  pass-through by workload construction. A depth-tested
  workload is needed before ZS's function list can be called
  validated — flagged for the M2/M3 workload set.
- **F4 (BE residency).** BE holds one resident tile and the
  firmware drains the D2 queue sequentially — an M1 harness
  configuration (replication counts are harness config; plan §8
  makes gates count-insensitive), not a grouping statement.
  Parallel slice drain changes no interface.
- **F5 (COMP capture seam).** COMP captures the translator's
  output through the fork build's `LGPU_DEBUG` word dump of a
  demo run — the sim phase's debug seam standing in for a
  translator library call. The bundle is a pinned DRAM format
  either way and a decline aborts the run, but a production
  COMP should link the translator directly; recorded as the
  seam to close when COMP grows past bring-up scope.
- **F6 (enc header drift).** `tools/lgpu_enc.h` in this repo is
  stale vs the fork's copy (81 vs 83 defines; `setrecon.far`
  missing). The extraction uses the fork's copy, the one the
  interpreter was built against. The hand-copy drift already
  flagged in the sim-phase summary bit here; regenerating the
  header from `isa/lgpu_isa.py` should be mechanized.

## Bring-up bugs the gate caught (audit value)

1. A stale firmware ELF (M0 skeleton) produced a plausible
   completion with **zero block traffic** — the traffic
   assertions, not the completion, exposed it.
2. Ring-entry stride mismatches (structs smaller than their
   ring entry sizes corrupt every entry after the first) —
   structs are now exactly entry-sized, with `_Static_assert`s
   in `lgpu_m1.h`.
3. The missing orientation swap (F2) — empty coverage.
4. A compiler-hoisted poll: the firmware's BE-drain wait read
   the stats counter through a plain pointer and `-O2` lifted
   the load out of the loop; the wait timed out although BE had
   completed the tile. Fixed with a volatile read; the register
   waits were already volatile through the HAL.

## Commits

lgpu repo (this report's commit last): format pins; SH block;
Geometry FE + Rasterizer; Render Backends; firmware EXEC; host
SW; harness + gate; checker. Spike fork (`lgpu-dev`, whss5
checkout, **not pushed** — push happens from the local VM): the
extlib interp commit. Mesa fork: unchanged at M1.

## What M2 will need

- The TEX block (synchronous-first behind its final format) and
  the texquad gate; the S3-class Spike tex differential runs
  against the TEX block, not the in-process service.
- A depth-tested workload so ZS's function list is exercised
  (F3).
- General triangle clipping in PA (M1 hard-errors on partial
  clips by design).
- COMP closing the F5 seam (translator as a library) when it
  grows past bring-up; `lgpu_enc.h` regeneration (F6).
