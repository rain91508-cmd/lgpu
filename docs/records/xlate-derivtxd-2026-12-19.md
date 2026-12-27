---
kind: landing
date: 2026-12-19
topic: xlate-derivtxd
queue-id: none
blocks: []
supersedes: []
---

# Xlate B-DERIV + B-TXD — landing record (2026-12-19)

One item, two bundles, landed together on the RT-publication stack
(mesa lgpu-sim `6ee7584`, lgpu master `a95ae17`). All changes are in
the Mesa fork translator; no interpreter change, no lgpu_enc.h change
(md5 `cd163142dfb98a9d869f15bffcc10aae` in all three live copies).

## B-DERIV — mechanism

`xlate_deriv()` (lp_lgpu_nir.c:5653) lowers the six fragment
derivative intrinsics (ddx/ddy × plain/coarse/fine). Native gallivm
has one form for all three (`lp_bld_quad.c`: `lp_build_ddx` =
a_right − a_left, `lp_build_ddy` = a_bottom − a_top; coarse and fine
are the same code), so the lowering is one form: per component, two
`shfl.idx` broadcasts — source lane `lane & ~1` / `lane | 1` for x,
`lane & ~2` / `lane | 2` for y — and an FSub. f32 only; other widths
decline ("deriv width outside subset"). Lane id from the LANEID CSR,
the xlate_reduce idiom.

### Quad map — measured, not assumed

From the FS launch/interp code (lp_lgpu_fs.c mask permute + CSR
fill): a warp is 32 lanes; lanes 0..15 carry one 4×4 stamp, lanes
16..31 never execute (initial_mask = 0xFFFF). Lane i ↔
dx = (i&1) + ((i&4)>>1), dy = ((i&2)>>1) + ((i&8)>>2). Quads are
lanes {4k, 4k+1, 4k+2, 4k+3} = TL, TR, BL, BR, so lane^1 = +x and
lane^2 = +y within a quad — exactly the shuffle arrangement the
lowering assumes. The map holds for the MS tiers (Tier 1 recombined
mask, Tier 2 per-sample) and for tile-edge partial quads. Helper
lanes are born dead but execute data flow (interp deferred-kill:
dead lanes lose side effects, keep data flow) with true coordinates,
and shfl.idx snapshots all 32 lanes' source register regardless of
the active mask — so a derivative taken across a helper lane reads
the value the native arm's helper invocation computes, matching
native helper-lane semantics (ruling A population) by construction.

### Correctness evidence beyond verdicts

The directed derivate set is itself quad-map-distinguishing: the
texture/varying cases evaluate dFdx/dFdy of known ramps, where a
transposed quad map swaps the x/y derivatives and a shifted map
changes values outright. 1,054 cases pass executed (below), and a
temporary shfl trace (since removed) showed clean per-stamp ramps in
the register feeding the shuffle in the single-sample launch.

## B-TXD — mechanism

`nir_texop_txd` is admitted as the SAMPLE_LOD tex form
(lp_lgpu_nir.c:2375); the shader's ddx/ddy operands are staged as
for other sampled forms, and the lod slot is filled after handle
resolution by `emit_txd_lod()` (lp_lgpu_nir.c:2251), which computes
the footprint LOD in shader code and lets the service's existing
explicit-lod selector apply the clamp tail (bias add → min(max_lod)
→ max(min_lod) → max(view min_lod) → max(shader min_lod) →
lod_positive → ifloor/iround) — the identical tail native applies,
since the native general path and the explicit path share it
(lp_bld_sample.c lp_build_lod_selector). The fed lod reproduces the
native general path exactly:

- floatdim = view level-0 dims as f32 (dquery.size at lod 0; the
  service's per-level entries start at the view's base level).
- rho per `lp_build_rho` with no_rho_approx (gallivm_perf = 0 by
  default): dims==1 → floatdim · max(|ddx|,|ddy|); dims≥2 →
  max(Σ(fdᵢ·ddxᵢ)², Σ(fdᵢ·ddyᵢ)²) (this value is rho²); max() in
  the SSE select(ogt) form; then the inf/NaN fixup
  ((bits & 0x7F800000)==0x7F800000 → rho = 0).
- lod = 0.5 · fast_log2(rho2), fast_log2 bit-transcribed
  (expfield − 128 + bitcast((bits & 0x7FFFFF) | 0x3F800000)).
- Cube: direction derivatives transformed per face first
  (`txd_cube_derivs`, lp_lgpu_nir.c:2157 — major-axis select with
  z-over-y-over-x tie order, sign-bit mirroring of the minor axes,
  quotient-rule correction), then rho over (face_w, face_h).
  Always-transform is outcome-equivalent where native skips the
  transform (mip NONE + min==mag, or min_max_lod_equal: the
  selector overrides the lod either way).
- Per-lane feed, not TL broadcast: native SOA computes per-element
  rho/lod for explicit gradients. min_lod (the texturegradclamp
  forms; constant 5.0 across the census) is staged per-lane through
  the existing MINLOD aux path.

Named residuals, neither hit by the population: (1) mip NEAREST
with all lod adjustments zero takes a native shortcut
(ilog2_sqrt(rho), exact iround) where the fed lod can differ when
0.5·fast_log2(rho2) and log2(rho) straddle a .5 boundary
(fast_log2 undershoots log2 by ≤ 0.0867); the mip filter is runtime
sampler state, invisible at translate time, so the shape cannot be
gate-refused — the carrying fix would be a service-side
LOD_DERIVATIVES form. It did not fire on the directed set
(1,061/1,061 executed Pass). mip NONE is exact regardless (sign
argument). (2) Dynamic-handle txd declines ("txd size on a
dynamically-indexed handle outside subset" — dynamic entries carry
no per-level dims) and BUF-dim txd declines ("txd dim outside
subset"); zero population cases hit either.

## The multisample gate — a separable leftover, refused exactly

Pre-gate directed run: B-TXD 1,061/1,061 executed Pass; B-DERIV
1,054/1,072 executed Pass and 18 Fail, all one shape:
`glsl.derivate.{dfdx,dfdxfine,fwidthfine}.texture.msaa4.*`.
Per the stop rule the shape was diagnosed before landing:

- The translated FS program is byte-identical (92 words) between
  the passing `texture.basic` and the failing `texture.msaa4`
  cases; the failure is deterministic and thread-count independent
  (LP_NUM_THREADS=1 reproduces the identical 2,128 differing
  pixels).
- Temporary tex-service instrumentation (since removed) showed the
  sampler state identical in both launches (99×133 texture,
  NEAREST/NEAREST/NEAREST, max_lod 0.25) and the staged coordinates
  clean — but in the multisample launch the coordinates sit at
  s·W fractional parts ≈ 0.97–0.03 (texel boundaries) versus ≈ 0.50
  (pixel centres) in the single-sample launch: the MS launch
  evaluates varyings at the sample position, not the pixel centre
  (the same evaluation-point class as the standing fragcoord_msaa
  ledger). On this test's 1:1 texture mapping the NEAREST texel
  choice is then rounding-critical, and the sampler vector's two
  quads resolve it inconsistently — deviating stamp columns
  {0,2,5,6,11,13,14} deviate 72/72 service blocks, all others 0/72,
  deviations confined to the dx2/dx3 lanes at ±1 texel. The
  derivative faithfully differences the corrupted operand values
  (outputs 0/255 vs native 127/128). The defect is in the MS
  launch's texture sampling, upstream of the shuffle; it is not a
  lowering defect.

Disposition: the shape is refused exactly at the gate.
`xlate_deriv` declines when the stage is fragment, the variant is
multisample, and the derivative's operand is tex-derived:
"derivative of a texture sample under a multisample launch outside
subset". Tex-derivation is a taint fixpoint over the lowered clone
(`compute_tex_derived`, lp_lgpu_nir.c:8844: tex results taint,
propagated through ALU ops and phis). The multisample fact is the
variant key's, published by the lp_state_fs.c install sites (which
own the key) around translation via
`lp_lgpu_translate_set_fs_multisample()` (lp_lgpu_nir.c:58;
lp_state_fs.c:4007, 4105). The 10 fbo_msaa4 cases — operand is an
interpolated input, no sampled value — still translate and pass
executed. Fixing the MS evaluation point / boundary resolution
itself is an MS-model item, outside this bundle.

## Yields — realized vs the scoping computation

Scoping (xlate-scope/SCOPING.md): B-DERIV 1,072 cases / 1,072
events; B-TXD 1,061 cases / 1,156 events. Phase 0 reproduced both
populations exactly on the pre-item build.

- B-TXD: 1,061/1,061 cases, 1,156/1,156 events — full yield,
  directed run 1,061/1,061 Pass executed, 0 declines.
- B-DERIV: 1,054/1,072 cases executed Pass (1,054 events); the 18
  texture.msaa4 cases (18 events) declined at the gate above and
  Pass via native fallback, as they did before the item. Directed
  run: 1,072/1,072 Pass.

## Verification (final build)

- Full local differential vs the RT-publication accounting
  (succgates universe, 146,027 cases; runs/derivLand vs
  runs/rtpubLand): declines 5,788 → 3,673 cases / 6,091 → 3,881
  events — the delta is exactly the two populations (2,115 cases /
  2,210 events). Zero cases decline more than the baseline (the
  gate's new reason applies only to 18 already-declining cases).
  Deterministic Pass→Fail 0: the only Pass→Fail transitions are 4
  multisample sample-id/sample-mask cases from the standing
  MS-instability class (identical decline/translate counts; sibling
  cases flipped Fail→Pass in the same run; all 4 Pass on two
  directed reruns). Executed DIVERGED 0 outside the standing
  ledger + MS-instability + the 4 fragcoord (post-run Fail set =
  4 fragcoord_msaa + 3 MS cases already Fail in the baseline + the
  4 flaky MS cases above). Side movement: 6 cooperative-matrix
  tensorlayout cases Crash→Pass (baseline crash-family
  instability), 1 Crash→Crash unchanged.
- Regress suite (6,407): all Pass, 0 declining.
- Goldens byte-exact (two rounds): triangle c04b34ff…,
  texquad 0904bd97…, Mandelbulb e05bda4d…, SAXPY 9b86fc53…,
  reduce 62778836…, rtquery dd9cc4b6….
- Block chain run_m5.sh SOLO from cold: ALL M5 GATE RUNS PASSED
  (a first run hit the on-record intermittent rtbuild segfault;
  the cold solo re-run is the verdict of record).
- Interp untouched by this item (both copies at their standing
  state); all diagnostics used during the msaa4 diagnosis were
  removed (fork interp and tex service restored to HEAD).

## Judgment calls

- The multisample gate refuses on operand taint through any ALU
  composition, not only a bare mov: a derivative of a value
  computed from a sample carries the same corrupted operand.
- The gate keys on key.multisample exactly as the FS shim's own
  fact (lp_lgpu_fs_multisample), published by the install sites;
  the translator stays key-agnostic apart from this one published
  fact.
