---
kind: landing
date: 2026-12-24
topic: mutable-desc
queue-id: none
blocks: []
supersedes: []
---

# mutable_descriptor fix-first landing (2026-12-24)

User ruling 2026-12-24: fix the mutable_descriptor family
before the tranche-1 push + recount. Mesa local commit
b2006db (4 files, +270/-36) on lgpu-sim atop 01302de; lgpu
record commit follows 79fe48f. No pushes, no CI dispatch:
push + recount is a separate word. Work dir
`/Local/chenpeng/mutable-desc/`.

## Mechanism

VK_EXT_mutable_descriptor_type: a binding declared
VK_DESCRIPTOR_TYPE_MUTABLE_EXT carries a list of allowed
types; each update writes a descriptor of one of those types
into the slot, and the shader's declared type interprets the
bytes. Native lavapipe sizes the slot stride as the max
descriptor size over the mutable type list (layout creation,
lvp_descriptor_set.c) and writes the actual type's descriptor
struct on update; combined-image-sampler in a mutable list
reports layout support unsupported.

Sim defect: `lvp_lgpu_renote_set_base`
(lvp_descriptor_set.c) noted buffer/acceleration-structure
slots for the descriptor-set shadow only when the *layout*
type was buffer/AS. Mutable bindings (layout type
MUTABLE_EXT) were skipped entirely, so the shadow kept host
pointers / host AS VAs unrewritten and translated shaders
faulted at wild GPU addresses (diagnosis: CS load faults,
e.g. 0xf5ab9000). Image/sampler/texel/input-attachment
descriptors were already type-correct because tex
publication reads the host descriptor at launch.

Second defect exposed by the fix: with LGPU_SIM set,
lvp_pipeline.c skipped `lvp_nir_lower_ray_queries` for every
stage, but the translator carries ray queries only in the M5
subset (FS, constant Opaque flags + constant cull,
descriptor-load AS operand, committed rq_loads;
lp_lgpu_nir.c rq_initialize). Declined shaders reached
gallivm with rq_* intrinsics and aborted the process
(`@rq_initialize` unsupported-intrinsic). AS-accessing
mutable cases (flags 0, non-FS stages, RT stages) hit this.

## Fix (mesa b2006db)

- `struct lvp_descriptor_set` gains `mutable_types` +
  `mutable_type_count` (lvp_private.h:404): current type per
  element of each mutable binding, concatenated in binding
  order, VK_DESCRIPTOR_TYPE_MUTABLE_EXT as not-yet-written
  sentinel.
- Type recorded on the write path
  (lvp_descriptor_set.c:738), copy path (:961 snapshot of
  source effective types before memcpy, for overlapping
  same-set copies; :967 record), and template-update path
  (:1096); cloned after set-memory memcpy in dynamic-offset
  adjustment and both push-descriptor handlers
  (lvp_execute.c:1396, :3749, :3787).
- Renote reworked (:536-656): authoritative note reset first
  (`lp_lgpu_note_desc_set(base, set->bo->width0)`) so a type
  switch away from buffer/AS drops stale notes, then
  buffer/AS slots noted by each element's *effective* type
  (recorded type for mutable, layout type otherwise).
- Bounded refusal for ray queries the translator cannot
  carry: `lvp_lgpu_keep_ray_queries` (lvp_pipeline.c:486)
  mirrors the translator gate (FS only, <=8 initializes,
  constant Opaque flags + constant cull, AS operand a
  load_ubo descriptor load, committed rq_loads only, any
  other rq intrinsic refuses); lowering runs unless LGPU_SIM
  is set and the predicate holds (:667). Refused shapes
  lower to inlined traversal and run natively (fallback) or
  translate as ordinary code; they never abort in gallivm.
  The AS operand's block/offset sources are not yet constant
  at predicate time (later passes fold them; requiring
  constness here refused the M5 rtquery shape itself and
  broke the block chain's AS capture record — caught by
  run_m5, fixed, re-verified).

No test-specific hacks, no env-var gates for durable
behaviour (LGPU_SIM is the pre-existing sim switch).

## Verification (local; full-set judgment is the recount's)

Directed population: the 120 sampled mutable_descriptor
cases from the admission sample (full family 14,310 not run
locally; per the user's amendment the recount judges the
full set). Sim arm, chunk 20:

- Before: Pass/Pass 48, Pass/Fail 34, Pass/Crash 17,
  NotSupported/NotSupported 21; 3 fallback.
- After: Pass/Pass 85, Pass/Fail 11, Pass/Crash 3, NS/NS
  21; declined 4 cases / 22 events. Deterministic across
  repeat runs (one Fail<->Pass swap between chunk contexts).
- Remaining 14 diverged, named: 11 Fail are RT-stage /
  AS-switch shapes that pass in isolation (11/14 bad cases
  pass isolated; chunk-context variant effect, pre-existing
  — the same shapes failed before this fix; RT-tranche
  debt) and 3 Crash are vert AS-switch shapes faulting in
  the lowered-traversal helper near GPU-space base (VS+rq
  traversal, RT tranche). Remaining fallback 4:
  dynamic-index array cases declining on handle chains
  (descriptorset_random mechanism, not mutable publication)
  plus one AS index_push_constant case.
- Stratified extrapolation over the 14,310 family:
  diverged 6,082 -> 1,670, PASS-ON-LGPU 5,366 -> 9,659,
  fallback 358 -> 477, unsupported 2,504 unchanged.

Sampled differentials (sim arm, jobs 12, chunk 50, bounded
chunk/case timeouts 300/240 as in admission):

- Tranche-1 sample 6,980 vs admission accounting:
  Pass->nonPass 0; Fail->Pass 32, Crash->Pass 15,
  Crash->Fail 2; sample diverged 137 -> 90; declined
  315 -> 318 cases / 438 -> 443 events (rq-refusal
  fallback accounting).
- Established sample 5,823 vs frame-codegen accounting:
  Pass->Pass 5,782, Fail->Pass 41 (load-flip family
  returning), Pass->nonPass 0, declined 0.
- Regress 6,407: 6,407/6,407 Pass, declined 0, identical.
- Goldens x6 byte-exact, 2 rounds (tri c04b34ff, tex
  0904bd97, fractal e05bda4d, saxpy 9b86fc53, reduce
  62778836, rtquery dd9cc4b6).
- Block chain run_m5.sh SOLO from cold (m4/m5-runs moved
  aside, make -B all): MAKE-RC=0, M5-RC=0, ALL M2/M3/M4/M5
  GATE RUNS PASSED. (First attempt failed comp5 AS capture
  via the over-strict rq predicate above; fixed and
  re-verified, directed totals unchanged.)

Local-vs-deferred: directed sample + differentials +
regress + goldens + block are local. The full 14,310-case
family judgment, and the tranche-1 recount headlines, are
the CI recount's. Directed is NOT "Pass executed 0
declines": AS/rq shapes outside the M5 subset are bounded-
refusal fallback, dynamic-index arrays decline on handle
chains, 14 sampled cases remain diverged as named above.

## Revised expected recount headlines

Admission extrapolation was PASS-ON-LGPU ~1,089,493,
fallback ~17,492, diverged ~15,216. Applying the mutable
revision (diverged -4,412, PASS-ON-LGPU +4,293, fallback
+119): PASS-ON-LGPU ~1,093,786, fallback ~17,611,
diverged ~10,804 (incl. the pre-existing 180 defect-13
stage remainder). Remaining mutable debt ~1,670 diverged
is AS/RT-rq shapes, priced into the ray-tracing tranche.
