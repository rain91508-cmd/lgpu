---
kind: landing
date: 2026-12-01
topic: block-m2-report
queue-id: none
blocks: []
supersedes: []
---

# Block Validation — M2 Report: Graphics Completed (TEX, ZS, Clipping)

**Date:** 2026-11-30
**Milestone:** M2 of `docs/LGPU_Block_Validation_Plan.md` — TEX as its own
block behind the final pinned interface, graphics pipeline completed
(texturing, depth, general clipping), F3 depth workload, F6 mechanized
encoding header; F5 partially advanced (capture seam), full seam deferred.
**Verdict: GATE PASS** — texquad pixel-exact through the block pipeline,
depth workload pixel-exact with a discriminating depth test, TEX checker
40/40 against the block, M1 and M0 regressions green, all in one suite run.

Prior substrate: M0 (transport, DMA, firmware skeleton) and M1 (graphics
pipeline without textures/depth) — see `Block_M0_report.md`,
`Block_M1_report.md`. The M0/M1 headers are untouched; M2 adds
`blocks/common/lgpu_m2.h` in the same style.

## The TEX interface, as pinned (`blocks/common/lgpu_m2.h`)

The interface is the **final** one (G7/M3 changes behavior, not formats):

- **Descriptor tables in GPU space** (D-ISA-13): image descriptors 32 B,
  one entry per mip level (`lgpu_img_desc`: GPU-space base offset, row/img
  strides, dims, raw pipe format/target bytes); sampler descriptors 16 B
  (`lgpu_samp_desc`: raw pipe wrap/filter bytes, lod bias, lod clamps).
  Table bases and byte sizes are **launch state**, carried per draw in
  `lgpu_draw_state` and forwarded to SH, which publishes them in the FS
  param block (qwords 0–3) and the per-slot handles at qword 4+slot.
- **Requests** (`lgpu_tex_req`, 1408 B, ring Q2_TEXREQ): type, funct3
  (sample/lod/bias/gather/fetch/load/store/size), aux, **request_id**
  (the M3 async form's correlation key), table offsets+sizes, active/dead
  lane masks, per-lane image/sampler **handles**, per-lane coordinates
  for the full 2×2 quad (derivatives and rho are computed sampler-side,
  inside the block), per-lane lod/level operands.
- **Responses** (`lgpu_tex_resp`, 1024 B, ring Q2_TEXRESP): request_id,
  status (OK/FAULT), per-lane RGBA as raw f32 bit patterns, per-lane
  64-bit size results.
- **Handle bounds-checking** (D-ISA-13): a handle must be aligned to its
  descriptor size and lie fully inside the table's byte size; violations
  fault the warp (response status FAULT, SH raises the warp fault).
  tex.load/store return FAULT (pinned, not yet implemented — the sim
  phase exercised them only at the Spike gate).

Two format completions were needed during the build and are documented
in the header (same discipline as M1): **SET_ELEMS** (packet 11 — no
pinned packet could convey the vertex element list that
`lgpu_geom2_req` requires) and **LGPU_BE2_FLUSH** (a tile-completion
token riding Q2_BE — D2 interleaves primitives, so only the firmware
knows a tile's last fragment). The draw-state record's `reserved[0..1]`
is documented in-header as the bundle GPU offset (MEM publishes it,
RAST consumes it to fill SH records).

## What was built

- **TEX block** (`blocks/tex/`): a process on the harness rings.
  Sampling is gallivm's own `lp_build_sample_soa_code`, re-homed at
  algorithm granularity per G6: the sim phase's `lp_lgpu_tex.c` service
  is copied verbatim (provenance header) and driven through JIT wrappers,
  exactly as in the sim. Static texture/sampler state is synthesized
  from the LGPU descriptors by gallium's own constructors
  (`lp_sampler_static_texture_state` / `lp_sampler_static_sampler_state`)
  fed fabricated pipe structs — no reimplemented filtering anywhere.
  Lanes are grouped by (image entry, sampler entry) and executed in
  8-lane blocks (consecutive 4 lanes = one 2×2 quad), mirroring the sim
  callback's semantics; helper lanes are seeded as in S3. SIZE is
  answered from the descriptors directly. `lp_build_init()` is required
  before the first JIT compile (bring-up root cause #1).
- **SH v2** (`blocks/sh/lgpu_sh.c`, additive; the v1 path is untouched):
  the tex callback marshals a pinned request from the warp's lanes
  (handles from the handle registers, coords/lod from the operand
  groups, active = active & ~exited, dead as seeded), posts it, waits
  the response by request id (synchronous form; M3 makes it async),
  and installs the results NaN-boxed into the destination group.
  tex.send counts are published as a block statistic for the traffic
  audit. VS/FS dispatch records (`lgpu_sh2_req`) carry the draw-state
  offset so FS params (tables, handles, position coefficients at
  qword 68) come from the pinned draw state, not from side channels.
- **GEOM2** (`blocks/geom/lgpu_geom2.c`): per-draw requests; VF
  deinterleaves via the request's element list; VS shades the whole
  vertex prefix once (32-lane warps through Q2_SH); assembly is indexed
  or non-indexed (first_vertex is the base vertex). **General clipping
  implemented** (the PA carry-in): a faithful transcription of draw's
  `do_clip_tri` — planes in ffs order of the primitive clip mask,
  draw's exact t-selection branches, `interp` as `out + t*(in−out)`
  per component on clip position and perspective varyings, created
  vertices' window coordinates recomputed in draw's mul form; clipped
  polygons are fanned in draw's emit order `(poly[i−1], poly[i],
  poly[0])`. Unclipped primitives go to setup in original vertex order.
  Setup computes llvmpipe's coefficients anchored at the original v0
  (see F-CLIP-COEF); the fixed-point coverage planes use a locally
  swapped copy for negative area so RAST's coverage convention is
  unchanged.
- **RAST2** (`blocks/rast/lgpu_rast2.c`): per-(prim, tile) requests;
  the walk is bbox ∩ tile ∩ **scissor** (first consumer of the draw
  state's scissor); stamp counts are published before stamps are
  emitted (the firmware reads them after RAST's completion status).
- **BE2** (`blocks/be/lgpu_be2.c`): CLEAR2 / FRAG2 / FLUSH. **ZS lives
  here**: with a depth mode, the resident tile carries depth loaded
  from the depth image; each covered lane is depth-tested (pipe funcs
  NEVER..ALWAYS) against the tile depth, passing lanes write depth
  back when the mode's write bit is set; tile switches and FLUSH
  write color **and depth** back (WB depth flush — F3's exercised
  function list). Depth for lanes whose FS does not write gl_FragDepth
  is fragcoord.z, evaluated by SH through the interp sequence.
- **Firmware v2** (additive in `blocks/firmware/firmware.c`): v2 packet
  stream (SET_IBUF / SET_DRAWSTATE / SET_PASS / SET_ELEMS /
  DRAW_INDEXED / DRAW), per-draw GEOM2 dispatch with unique sequence
  numbers, D2 drain as in M1 plus two ordering rules learned this
  milestone: **SH must be fully drained before FLUSH tokens are
  posted** (a FLUSH may not overtake FRAGs still queued in Q2_SH),
  and tile stamp counts are read from the prim slots after RAST
  completion. A first-failure-wins diagnostic cell (EXEC stats c[15])
  records drain/watchdog failure codes.
- **Host SW v2**: FE2 builds the scene (texquad and depthtri);
  COMP2 captures VS/FS word streams from the fork under
  `LGPU_SIM=1 LGPU_DEBUG=1 LGPU_CAPTURE=1` (see F-CAPTURE) and emits
  the v2 bundle including the translator's tex-slot records; MEM2
  builds the pinned descriptor tables and places bundle, buffers,
  the texture image **with its full mip chain**, and the command
  stream via DMA jobs only (it never maps GPU space); SUBMIT2 posts
  DRAW2 submissions. WSI is reused unchanged.
- **Harness** (`harness_m2.py`, `run_m2.sh`): texquad gate, depth
  gate, TEX checker, M1 regression + checker, M0 regression.

## Gate evidence

Suite (fresh run directories, `/Local/chenpeng/m2-runs/`):

```
cd blocks && ./harness/run_m2.sh
=== M2 texquad gate ===          M2 TEXQUAD GATE PASS
=== M2 depth (F3) gate ===       M2 DEPTHTRI GATE PASS
=== M2 TEX checker differential ===  cases: 40/40 bit-exact vs sim service
=== M1 regression ===            M1 GATE PASS
=== M0 regression ===            M0 GATE PASS
ALL M2 GATE RUNS PASSED
```

**texquad** (the M2 gate): readback md5 `0904bd97202d8cf4efd65d78a6eb52ac`
== contract golden; **0 / 480,000 mismatched**. Traffic audit:

```
GEOM req=2 prims=4 clipped=0 | RAST req=396 stamps=18765
SH req=18767 warps=18767 tex-sends=18765
TEX req=18765 resp=18765 sample=18765 err=0
BE req=90 frags=18765 lanes=291600 tiles-done=89 depth-tested=0 depth-passed=0
```

SH tex sends == TEX requests == TEX sample responses == 18,765
(every FS warp's tex instruction served exactly once, by the block).

**Depth (F3)**: `tests/workloads/depthtri.c` — two overlapping
triangles (near red z=0.3 drawn first, far green z=0.7 second) on a
D32_SFLOAT attachment, LESS test + depth write on; the near triangle
extends past the left frustum edge, so the same workload exercises
clipping. Golden rendered on the lavapipe **reference build** and
confirmed byte-identical on the stock build (the shaders use no SFU
ops, so contract and stock goldens coincide): md5
`54487caa4c26eb1a28d2b3f70169a158`, installed at
`tests/goldens/depthtri.png` with provenance. Through the pipeline:
**0 / 480,000 mismatched**; traffic:

```
GEOM req=2 prims=3 clipped=1 | RAST req=134 stamps=13010
SH tex-sends=0 | TEX idle
BE depth-tested=201580 depth-passed=174473 lanes=174473
```

prims=3 (far tri + clipped near quad as 2), clipped=1, and the depth
test is **discriminating**: 27,107 tested lanes fail — exactly the far
draw's overlap lanes rejected by the near draw's written depth (draw
order is front-to-back by construction, so a pass-through ZS would
paint the overlap green and fail the pixel gate).

**Checker**: the S3-class differential re-run with sampling executed
by the TEX block through the pinned interface
(`blocks/checker/tex_block_diff.py`, reference driver `lgpu_tex_refd`
— an independent in-process driver of the sim's verbatim service with
its descriptor→state translation re-derived from the pinned formats):
**40/40 bit-exact** (38 sample cases + SIZE levels + SIZE@L2), and all
four negative cases fault correctly (image handle past table, image
handle misaligned, sampler handle past table, tex.load). See F-TEX
for the oracle revision.

## Findings

- **F-TEX (checker oracle revision).** The S3 differential compared
  Spike's extlib sampler against a pure-Python **float** oracle and
  agreed 38/38 — but gallivm's sampler is not a float design. Proven
  from the JIT IR and directed probes: coordinates are converted to
  s8.8 fixed point (`cvtps2dq(coord × size × 256) − 128`; texel =
  v>>8, fraction = v&255), UNORM texels are blended **in the byte
  domain** with an integer lerp, and the unorm→float conversion
  multiplies by the f32 reciprocal 1/255 (0x3b808081) rather than
  dividing (observable: 119/255 differs by 1 ulp between the two).
  Against the float oracle the TEX block scores 2/38 bit-exact;
  against the in-process gallivm service it is bit-exact 40/40.
  The block is correct by construction — it *is* gallivm's code, the
  same code that produced the pixel-exact texquad golden. The
  checker's reference is therefore the service (the S3 oracle pair
  was two float models agreeing with each other, not with gallivm).
- **F-CLIP-COEF (coefficient anchor discipline; two root causes, one
  finding).** llvmpipe anchors the interp coefficients at the
  primitive's original vertex 0 and derives the per-pixel values by
  an exact float walk; any re-anchoring changes rounding at ulp
  level — invisible on smooth color ramps (M1's triangle passed)
  but decisive at NEAREST texel boundaries (texquad failed on 1,575
  pixels, all at boundaries, before the fix). GEOM deviated twice:
  (1) setup swapped v0/v1 for negative-area primitives — that swap
  belongs to coverage/plane formation in llvmpipe (its setup does
  not reorder for winding), not to the coefficient anchor; this
  refines M1's F2 note. (2) assembly fanned *every* primitive
  through the clip fan's rotation; draw fans only clipped polygons.
  Both fixed in GEOM2 (v2 only). **M1's v1 GEOM retains the swap** —
  its gated workload is rounding-insensitive; recorded here as a
  known ulp-level deviation of the v1 path, not silently.
- **F-RING (v2 GPU map overlap).** Q2_BE's slot area (8192 × 512 B
  from 0x25C0000) ended exactly at Q2_TEXREQ's original base, so the
  8,192nd BE entry overwrote the TEX request ring's header and the
  pipeline wedged deterministically at 8,193 SH dispatches. The TEX
  rings moved (+0x1000) and the header now states the sizing rule:
  a ring region must hold the 64 B header plus n_entries ×
  entry_size. All other v2 regions were audited; this was the only
  no-gap adjacency. Related discipline, also learned this milestone:
  producers throttle on the deep rings (Q2_SH, Q2_BE) — RAST and SH
  wait while head − tail ≥ n_entries − 32.
- **F-DEPTH-FUNC (encoding ownership).** The depth-mode func field
  carries the pipe func **+ 1** (the scene side's Vulkan-style
  encoding, where 0 means "no func"); BE's decoder originally
  consumed it as a raw pipe func, so LESS (2) was tested as EQUAL
  and every lane failed. The decode now lives in the
  `LGPU_DEPTH_FUNC` macro, next to the pack macro, with the encoding
  stated in the header.
- **F-NONINDEXED (assembly stream length).** For non-indexed draws
  the GEOM request's vcount is the buffer-space end
  (first_vertex + count) so the VS shades the whole prefix; assembly
  must consume only `vcount − first_vertex` vertices. The first
  non-indexed v2 workload (depthtri) initially assembled a garbage
  triangle past the buffer end. Fixed in GEOM2; indexed draws were
  unaffected (texquad).
- **F-CAPTURE (F5 down payment).** The sim FS subset excludes
  depth-tested variants by design (`lp_lgpu_fs_variant_supported`
  requires no zsbuf and depth disabled), so COMP could not capture
  words for the depth pipeline's FS at all. The fork gained an
  env-gated capture mode, `LGPU_CAPTURE` (fork commit `1607e31`):
  under it the two depth clauses relax, the translator runs and
  dumps words, and the comment states capture renders are not
  reference images (the LGPU FS function ignores depth; depth is
  BE/ZS's function in the block pipeline). Default sim behavior is
  unchanged. This is a documented capture seam, not the full F5
  seam: **F5's direct translator invocation remains deferred** — the
  word-dump capture (plus this widening) was sufficient for every
  M2 workload, and a fork NIR harness is M3+ work if COMP needs it.
- **Simplifications on record.** GEOM2 setup sources interp channels
  from varying slot 0 only (channels mapping to input slot ≥ 1 are
  sourced as 0.0); neither gated workload exercises multi-slot
  varyings. The clipper interpolates all varyings on the perspective
  path; noperspective attributes would take draw's screen-space t —
  neither gated workload has any. Both are noted in the GEOM2 source.

## Dispositions of the M2 scope items

1. TEX block behind the final interface — **done** (above).
2. SH tex callback re-homed — **done**; forms beyond the workload +
   differential (load/store) hard-fault by design.
3. Host SW (COMP bindless capture, MEM descriptor tables + DMA-only
   placement of image + full mip chain) — **done**.
4. Gate — **PASS** (evidence above); M1/M0 regressions green.
5. Checker — **PASS** (40/40 vs the block; oracle revised per F-TEX).
6. F3 depth workload — **done**: workload + golden + provenance in
   tree, pipeline pixel-exact, ZS function list exercised (test,
   write, tile-resident depth, WB depth flush).
7. PA clipping — **done**: general frustum clipping in GEOM2,
   validated by the depth workload's clipped primitive (clipped=1,
   pixel-exact output) — no separate unit case needed.
8. F6 — **done**: `tools/gen_enc_h.py` now emits the two constants it
   was missing (LGPU_PARAM_FS_CONST_BASE_QW,
   LGPU_SETRECON_FAR_FUNCT7); the regenerated `tools/lgpu_enc.h`
   (81 → 83 defines) is **byte-identical to the fork's
   hand-maintained copy**, so the fork needs no commit for it — its
   header is now provably generated. F5 — **deferred** with reason
   (see F-CAPTURE).

## Commits

lgpu repo (this milestone; not pushed — canonical on whss5):

- (header + TEX + checker) `blocks/common/lgpu_m2.h`,
  `blocks/tex/`, `blocks/checker/` (tex_block_diff, refd)
- (graphics blocks) `blocks/sh/lgpu_sh.c`, `blocks/geom/lgpu_geom2.c`,
  `blocks/rast/lgpu_rast2.c`, `blocks/be/lgpu_be2.c`, `blocks/Makefile`
- (firmware + host) `blocks/firmware/firmware.c`,
  `blocks/host/lgpu_{fe2,comp2,mem2}.c`,
  `blocks/submission/lgpu_submit2.c`
- (harness) `blocks/harness/harness_m2.py`, `blocks/harness/run_m2.sh`
- (F3) `tests/workloads/depthtri.c`, `depth.vert`, `depth.frag`,
  `tests/goldens/depthtri.png`, `tests/goldens/PROVENANCE.md`
- (F6) `tools/gen_enc_h.py`, `tools/lgpu_enc.h`
- (report) this file

Mesa fork (`lgpu-sim`, whss5 checkout, not pushed):

- `cf90246` — VS variant subset widened to any float32 element pair
  (texquad's pos2+uv2 and the depth demo's pos3+color3)
- `1607e31` — LGPU_CAPTURE env widens the FS variant subset for word
  capture (F-CAPTURE)

Spike: unchanged at M2 (`lgpu-dev` remains `edc279b`).

## M3 carry-ins

- TEX **async** form: warp parks on tex, other warps run (G7) — the
  pinned format already carries request ids; only behavior changes.
  The G7 implicit-sync memory-model clause lands in the ISA spec
  at M6 as planned.
- Mandelbulb through the pipeline vs the contract golden (the
  LGPU_REF_SFU reference), reusing M2's TEX path for its texture
  traffic if any arises.
- The v1 GEOM coefficient-anchor deviation (F-CLIP-COEF) if the v1
  path is ever re-gated on a texture workload.
- tex.load/store implementation if a workload needs them; multi-slot
  varying sourcing and noperspective clip interpolation if a
  workload exercises them.
