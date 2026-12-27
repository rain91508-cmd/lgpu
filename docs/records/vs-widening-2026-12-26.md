---
kind: landing
date: 2026-12-26
topic: vs-widening
queue-id: none
blocks: []
supersedes: []
---

# VS widening for GS/TES-feeding pipelines (2026-12-26)

Follow-up to stage execution landings 1-5
(`stage-exec-2026-12-26.md`): TES/TCS/GS/mesh/task execute on
the sim, but the VS feeding GS/TES stayed native behind the
blanket `has_gs_or_tes` refusal in
`lp_lgpu_vs_variant_supported`, so tessellation/geometry
pipelines ran their stages on the sim behind a native VS and
whole-pipeline execution was not claimed. This landing retires
that blanket refusal. Tips at start: mesa-lgpu `lgpu-sim`
fdc08e5, lgpu `master` 756128b. Mesa landing 3882d8e. Push on
commit, no CI (user rule 2026-12-24); full-set judgment
deferred to recount on user word.

## What the gate actually protected (census, shape by shape)

Native `draw_llvm_generate` with GS/TES present differs from
the rasterizer-feeding VS in exactly four ways, and the shim
already mirrored two of them:

- Viewport transform bypassed: the position crosses to TCS/GS
  in clip space. Already mirrored (`bypass_viewport` included
  `has_gs_or_tes`); `data[pos]` and `clip_pos` both carry the
  clip-space position verbatim.
- Clip test disabled (`enable_cliptest` is false): header
  clipmask 0, return value reports no clipping. NOT mirrored:
  the scatter computed a frustum clipmask from
  `clip_xy`/`clip_z`, which would have clipped vertices before
  TCS/GS ever saw them. This was the one correctness item the
  blanket refusal was load-bearing for; the scatter now writes
  mask 0 in the GS/TES arm.
- Vertex-color clamp disabled: already carried by the variant
  key (`clamp_vertex_color` is 0 whenever GS/TES is present).
- Header edgeflag forced to 1 (`convert_to_aos` receives
  `enable_cliptest && need_edgeflags` = false): the shim
  already writes edgeflag 1, so an edgeflag output slot is
  ordinary generic data in this arm, and user clip planes are
  not a VS-stage fact (no clip test runs; clip/cull-distance
  writes are refused separately). Neither refuses anymore.

Everything else the blanket refusal hid was the narrow VS
subset itself, not GS/TES carriage: attribute record 2 slots
(translator declined input slot >= 2), output record 8 slots
(translator declined output slot >= 8; the two-element gate
branch had no output cap and `prepare()` poisoned past 8 into
a counted publish decline), 0/1/2 non-instanced float32
elements only, VS own-output readback declining, and refusal
with no census line at all (the blind spot diag-stages.md
section 7 named). TCS patch input and GS primitive input
consume the same `vertex_header` `data[]` slots the scatter
already writes, through the same `prepare()` translator-slot
to draw-slot bridge; no new carriage form was needed, only
wider records and the clipmask fix.

## What widened

Scoped to `has_gs_or_tes` variants; the narrow
rasterizer-feeding admission is unchanged (see remainder).

- Attribute record 2 -> 32 slots: float32 1-4 channel vertex
  elements, any count up to 32 (PIPE_MAX_ATTRIBS), instanced
  elements fetch at `start_instance + instance_id / divisor`
  mirroring native, robust-fetch bound applied to that index
  identically. Translator VS `load_input` cap mirrors at 32.
- Output record 8 -> 64 slots into TCS patch input and GS
  primitive input, channel-linear paired-channel 64-bit
  outputs as before. Translator VS `store_output` cap mirrors
  at 64 (the TES record cap).
- VS own-output readback (`load_output`) on the
  zero-initialized a2 record, the TES carriage form; it
  previously declined by name.
- Clipmask 0 / no-clip return in the GS/TES arm (above).
- The install gate now takes the NIR and shader info and, for
  the GS/TES arm, mirrors the translator subset and the
  `prepare()` output pairing (position slot, distinct generic
  driver_locations vs generic info indices, component-packed
  siblings counting once). Every refusal keeps the native JIT
  and is censused `LGPU-GATE stage=VS reason=<r>` (not a
  counted decline): `no-nir`, `clip-cull-distance`,
  `clamp-color`, `io-slot-cap` (>32 input / >64 output slots),
  `element-format` (non-float32 vertex element), `io-width`
  (16-bit/bool IO leaf), `input-64bit`, `io-pairing`,
  `shared-memory`, `no-entrypoint`, `dynamic-io-offset`,
  `io-deref-cast`, `derivative`, `stage-intrinsic`.
- Narrow arm accounting only: the two-element branch gains
  the 8-output cap the other narrow branches had. Past it,
  variants previously translated and then poisoned in
  `prepare()` into a counted publish decline with native
  fallback; refusing at the gate keeps native execution and
  removes the decline. No execution change.

Defect-8 invariant unchanged: publish refusal falls back to
the retained native JIT only when defect-8-safe, else
clip-all, accounted once per program. No publish refusal was
observed in any directed population below (declined 0).

## Directed results (local, sampled per user amendment 2026-12-22)

VS-executed proof is the translation census plus gate census,
not verdicts alone: a gate-refused VS would appear as an
`LGPU-GATE stage=VS` instance and a declined VS as a counted
decline; both are 0 in the two families.

- Tessellation family, whole `dEQP-VK.tessellation.*`
  (1,103): verdicts identical ref/sim (863 Pass / 240
  NotSupported), declined 0, VS translated 8,664 instances
  (TCS 8,679, TES 8,670, GS 7,867, FS 825), VS gate refusals
  0. The only gate census in the family is the pre-existing
  TES `compact-io` 9 instances. Every VS variant the family
  creates is admitted and translated: the VS is no longer the
  native stage in any tessellation-family pipeline.
- Geometry family, whole `dEQP-VK.geometry.*` (199):
  verdicts identical (191 Pass / 8 NotSupported), declined 0,
  VS translated 190 = GS 190, gate refusals 0.
- Transform feedback: geometry stride sample 400 of 98,836,
  400/400 Pass both arms, VS 400, GS 400, declined 0, gate 0;
  tese/tesc stride sample 400 of 1,674, 400/400 Pass both
  arms, VS 400, TCS 400, TES 400, declined 0, gate 0.
- Strict-group shapes: tessellation stride sample 800 of
  16,737 identical (794 Pass / 6 NotSupported), VS 756,
  declined 0, gate 0; geometry stride sample 800 of 28,153
  identical (754 Pass / 46 NotSupported), VS 738, declined 0,
  VS gate `element-format` 3 instances (bounded refusal,
  native VS, censused). No new decline in a strict group;
  strict groups stay 27.
- Mesh sample 2,000 of 28,012: identical (1,072 Pass / 928
  NotSupported), declined 0, gate 0 (VS 2, the non-mesh cases
  in the sample; mesh pipelines have no VS).
- Regress 6,407 sim: 6,407 Pass, declined 0, gate 0.
- Sample differentials (stride-1,000 subsets, ref+sim):
  tranche-1 identical verdicts (623 Pass / 377
  NotSupported; 8 declined, the pre-existing shapes of prior
  landings; VS gate `clip-cull-distance` 8 instances);
  mechanism 2 deterministic Pass->Fail, both the known
  pre-existing `robustness.buffer_access.*.oob_uniform_read`
  pair, declined 0; capability 700/1,000 verdicts completed
  before the known deferred RT chunk shapes timed the arm
  out, completed verdicts identical to ref (0 diffs),
  declined 1 (CS xlate, ray-tracing pipeline case, as prior
  landings), VS gate `element-format` 6 instances. Full
  samples deferred to recount.
- Goldens x6 byte-exact, native and sim: triangle c04b34ff,
  texquad 0904bd97, Mandelbulb 800x600 e05bda4d, SAXPY
  9b86fc53, reduce 62778836, rtquery dd9cc4b6 (via the block
  chain render).
- Block chain `run_m5.sh` solo from cold (stale
  m4-runs/m5-runs moved aside, `make clean` first): ALL M5
  GATE RUNS PASSED. One earlier attempt failed only on the
  stale-directory FileExistsError before any gate ran.

## What remains native, named and priced

- VS `element-format` (observed: 3 instances strict-geometry
  sample, 6 capability sample): non-float32 vertex elements
  (integer/uint/normalized/packed formats) stay native. The
  fetch needs format conversion plus shader-input-type
  carriage (an integer attribute feeding an integer input is
  raw bits; feeding a float input is a conversion), which the
  f32-per-channel attribute record does not express today.
  Small-medium follow-up; the census now prices it exactly.
- VS `clip-cull-distance` (observed: 8 instances tranche-1
  sample): clip/cull-distance writes stay native in every
  arm. Carriage into TCS/GS input and the downstream clip
  stage is the same item the TES/GS gates refuse; medium.
- By construction, unobserved in every population above (0
  instances): `io-slot-cap` past 32 input / 64 output slots
  (slot-table widening, interacts with the TCS 48-input-slot
  gate), `input-64bit` (paired-channel attribute record),
  `io-width` 16-bit/bool IO (also needs the FS 16-bit
  `load_input` declined today), `dynamic-io-offset` /
  `io-deref-cast` (channel-linear dynamic addressing as the
  patch stages already carry), `derivative`,
  `stage-intrinsic`, `shared-memory`, `io-pairing`, `no-nir`.
  Each is a small follow-up if a population prices it; the
  census line is the pricing mechanism.
- The narrow rasterizer-feeding VS arm is unchanged: >8
  output slots, >2 elements, non-float32 or instanced
  elements feeding the rasterizer directly still keep the
  native JIT (silently, as before). Widening that arm is a
  separate item bounded downstream by FS interp carriage
  (128 channels), not by anything in this landing.
- TES compact IO (9 instances in the tessellation family)
  and the per-stage gate-refused shapes from landings 1-5
  remain as recorded there. The tessellator and other
  fixed-function units remain host, as before.

Whole-pipeline statement, exact: in the tessellation and
geometry families every VS variant now executes on the sim
(0 VS gate refusals, 0 declines, whole families), so a
tessellation/geometry pipeline whose TCS/TES/GS variants are
gate-admitted executes every programmable stage on the sim;
the refused remainder is the enumerated census above, not a
blanket native VS.

## Revised expected headlines

Arithmetic only, exact by recount; no CI run for this
landing. The rt-devaddr expectation was PASS-ON-LGPU
~1,463,566 / fallback ~11,600 / diverged ~1,334. This
landing changes which stage executes inside PASS-ON-LGPU, not
the verdicts: directed populations show 0 verdict diffs and
0 new counted declines, gate refusals are census lines inside
PASS-ON-LGPU (native VS, as before), and the one accounting
change (narrow two-element >8 outputs) removes counted
publish declines without changing execution, which can only
move fallback down by an amount no local population prices.
Expected headlines are therefore unchanged: PASS-ON-LGPU
~1,463,566, fallback ~11,600, diverged ~1,334; baselines not
rewritten. Full-set judgment deferred to CI recount on user
word.
