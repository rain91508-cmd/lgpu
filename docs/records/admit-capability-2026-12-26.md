---
kind: landing
date: 2026-12-26
topic: admit-capability
queue-id: none
blocks: []
supersedes: []
---

# Capability tranche admission — 2026-12-26

Admission lgpu `95b9ca7`, landing 1 mesa `7139974` + lgpu `9e5d295`
(FIRSTVERTEX CSR), all pushed, no CI (user rule). Strict groups stay 27;
new groups become strict only after a recount proves zero declines.

## Admission numbers

306,659 admitted in 10 prefixes: transform_feedback 133,695, ycbcr
62,333, ray_query 38,509, ray_tracing_pipeline 18,681, mesh_shader
28,012, tessellation 1,103, geometry 199, sparse_resources 19,078,
dgc 4,473, fragment_shader_interlock 576. 40 match mesa-lvp-skips
(skipped-by-curation 35 -> 75); executed tranche 2,691,200 ->
2,997,819; NOT-IN-SCOPE-YET 556,317 -> 249,658. Remaining NIS is the
census tranche-18 lavapipe-unsupported-extension set 246,718 (not
admitted, ~0 yield) + graphicsfuzz 757 + image_processing 611 +
drm_format_modifiers 1,572.

## Sample census (local, sampled per 2026-12-22 amendment)

37,922 hash-within-cell cases covering every periodic name component;
whole populations for mesh non-query, DGC, tessellation, geometry,
interlock. Reference arm complete: Pass 25,361 / NotSupported 12,561 /
Fail 0. Sim baseline arm runs against a snapshot prefix
(`prefix-base-f3e7ee6`) so landing installs cannot contaminate it; at
record time 3,525/37,922 had landed under host load >100 (chunks are
heavy; the run continues in `/Local/chenpeng/admit-capability/`).
Partial split: PASS-ON 2,177 / FALLBACK 196 / DIV-Crash 16 /
UNSUPPORTED 1,111. Family partials: TF, ycbcr, sparse, tessellation,
geometry clean PASS-ON/NS only; debt concentrated in mesh (102/168
ref-pass fallback), DGC (40/356), interlock (45/45 pre-fix), RT
(recursion fallback, crash shapes below). Estimates below scale the
ref-sample pass rate and the partial-sim fallback/diverged rates to
the admitted populations; they are pre-landing-1 and exact only by
recount.

Estimated admitted split (pre-landing-1): PASS-ON ~185,266,
FALLBACK ~11,165, DIVERGED ~1,588, UNSUPPORTED ~108,600.
Revised expected headlines vs the entrants-fix expectation
(PASS-ON ~1,278,087 / fallback ~468 / diverged ~270):
PASS-ON ~1,463,000, fallback ~11,600, diverged ~1,900, before
landing-1 retirements (interlock 384 fallback -> PASS-ON exact;
DGC check_draw_params, mesh per-primitive, TF fuzz subsets move
fallback -> PASS-ON by directed rep, exact counts by recount).

PASS-ON does not prove stage execution: GS/TCS/TES/mesh/task run
native inside PASS-ON-LGPU with no decline accounting (below).

## Per family: mechanism / fix / refusal / deferred price

- transform_feedback (133,695): no TF-specific shader mechanism
  missing. Capture + both query types are host/fixed-function
  carriage downstream of vertex_header; VS scatter is capture-exact.
  Debt is hidden stage execution (~99k geom/tese cases ledger
  PASS-ON while native) — retired only by stage execution, not TF
  code. Landing 1 fixed the one sampled decline shape (VS 64-bit
  store_output, fuzz random_vertex). Hardware: stream-output unit +
  primgen counter as host memcpy/counters, no ISA change.
- ycbcr (62,333): no new mechanism. Conversion is NIR-lowered to
  per-plane tex ops before the translator; 72.8% host/copy-only;
  large NS share is correct format-feature behaviour (do not widen
  advertisement). Native stage population 1,746 (format/query
  geometry/tess/mesh/task). Zero code; directed sample clean.
- ray tracing (57,190): NS mass (opacity_micromap, cpu_built, host
  threading, SER...) not implemented. Landing 1: kept-FS predicate
  mirrors the translator exactly (all impls, tex/image refusal —
  AS/tex handle collision — AS operand cap, rq_load whitelist) so
  uncarried shapes lower natively instead of declining into
  gallivm; null AS trace is a miss, not a warp fault; AS/shadow
  address consistency via containing registry entry. Bounded
  refusals kept: RTP recursion (multiple-impls decline, fallback),
  candidate/AABB one-shot subset. DEFERRED crash shapes, exact
  directed census: ray_query device_address 210/210 Crash
  (110/110 in the directed run + 6/6 reps; RTP device_address 72
  same shape), plus sampled serialization (476 population),
  stress (26), watertightness (126), builtin instanceid crashes —
  root in the AS-build device-address path after BLAS build CS,
  before TLAS/FS; not yet isolated. General lowered-clone native
  fallback (price M) is the structural fix if the crash cluster
  is not root-caused; candidate-flow trace.query extension M-L
  only if population proves need.
- stages (29,314 + defect-13 180): NO stage execution landed.
  GS/TCS/TES/mesh/task all execute native inside PASS-ON-LGPU;
  defect-13 180 (36/stage) stands, retired only by stage
  execution. Landing 1 retired two FS/VS-side shapes only
  (per-primitive FS input, 64-bit IO). Priced design
  (diag-stages.md): shared infrastructure ~600-900 LOC Mesa +
  ~100 ISA/spec (stage enum TES=3/TCS=4/GS=5/MESH=6/TASK=7,
  explicit stage classes, 484-word param reuse, slot repack,
  fallback safety, gate-refusal census line), then TES S-M,
  TCS M, GS M-L, mesh L, task M; total 2.5-3.5k LOC Mesa, no new
  ISA op (emit/launch as shim memory carriage), 4 new CSRs.
  Sequence TES -> TCS -> GS -> mesh -> task, defect-13 retiring
  36 at a time. VS gate widening for GS/TES-feeding VS is a
  separate priced item; stage execution alone does not prove
  whole-pipeline execution while VS remains native.
- sparse_resources (19,078): already carried by sparse tex ops +
  storage carriage; device-group 4,704 native NS. Refusals kept:
  sparse MS storage publish refusal; residencyNonResidentStrict
  not flipped. Sample clean, zero code.
- dgc (4,473): no GPU-side DGC; lavapipe preprocesses to host
  command entries executing ordinary handlers. Debt inherited
  (tess/mesh stages, bind/push tokens). Landing 1 fixed
  check_draw_params (load_first_vertex, FIRSTVERTEX CSR 0x8DF).
  Mesh-token declines remain stage debt.
- fragment_shader_interlock (576): landing 1 FS begin/end
  invocation interlock no-op under the serialization invariant
  (bins/stamps sequential, one 16-lane stamp synchronously;
  revisit if FS parallelizes). 384 executable, 192 shading-rate
  NS both arms. Directed partial 100/100 clean at commit
  (56 Pass decl0 / 44 NS), reps Pass decl0; whole-family run
  continues locally.

## Verification (landing 1)

Directed reps Pass decl0: interlock x2, null_as frag
triangles/aabbs, TF fuzz nested_structs.19, mesh in_out i64,
DGC check_draw_params; RT recursion bounded fallback Pass.
Regress 6,407 Pass decl0. Goldens x6 byte-exact (triangle
c04b34ff, texquad 0904bd97, Mandelbulb e05bda4d, SAXPY 9b86fc53,
reduce 62778836, rtquery dd9cc4b6). Block chain solo cold:
ALL M4/M5 GATE RUNS PASSED. Strict groups: no new declines in
regress; sample differentials deferred to recount. Local
verification sampled (user amendment 2026-12-22); full-set
judgment deferred to CI recount on user word.

## Deferred / next

1. RT crash shapes (device_address 282 exact + serialization/
   stress/watertightness/builtin subsets): root-cause or general
   lowered-clone fallback (M).
2. Stage execution sequence above (defect-13 retirement).
3. Mesh/DGC fallback remainder after landing 1 (stage debt +
   bind/token shapes) by recount census.
4. Capability sample sim completion + interlock576 completion
   (running locally), then recount vs remaining NIS decision.
