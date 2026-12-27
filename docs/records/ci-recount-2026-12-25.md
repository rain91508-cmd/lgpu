---
kind: audit
date: 2026-12-25
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-25 (runs 51776950717 + 51840120175) — CLOSED

Ninth full CTS Phase-1 recount, the first full-set judgment
after tranche-1 admission (2026-12-24, 508,707 cases, record
runs/admit-tranche1-2026-12-24.md), mechanism-tranche
admission (2026-12-24/25, 394,099 cases, record
runs/admit-mechanism-2026-12-25.md) and the fix-first
landings that followed them. Validation only: no model code
changed for this run; anything new is named, not fixed.
**CLOSED: NOT-RUN-MISSING 0, PASS-ON-LGPU 1,275,110,
PASS-VIA-FALLBACK 3,216, DIVERGED 488, strict violations 0
in the original 9 groups, 18 further groups proven at zero
declines and made strict (27 strict groups total).
Baselines re-derived and applied; this record + baselines
are committed and pushed.**

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch,
  gate=all, shards=(all 20).
- Main run: 51776950717
  https://github.com/rain91508-cmd/lgpu/actions/runs/51776950717
  (dispatched 2026-12-25T11:20:35Z, completed 15:24:07Z,
  conclusion failure = the gate=all drift gate). All 20
  shards present except results-shard-6 (sim): the shard-6
  sim arm was killed with exit code 143 (runner shutdown)
  ~12 min into the sim arm, after its reference arm
  completed and uploaded. The main aggregate therefore
  showed NOT-RUN-MISSING 63,191, PASS-ON-LGPU 1,212,083,
  PASS-VIA-FALLBACK 3,062, DIVERGED 478, strict violations
  0, unrecorded divergences 298, decline drift 3,146 cases
  and did not close.
- Shard-6 OOM disclosure: two same-input recoveries
  (51806812764, 51811837469, shards=6) died the same way,
  exit 143 ~10-12 min into the shard-6 sim arm.
  Diagnosis (ci-recount9/shard6-diag/NOTES.md on whss5):
  three cooperative_matrix spacetodepth cases in chunks
  95/100/103 each Pass in isolation (peak sim RSS
  3.5-5.8 GB) but balloon concurrently at jobs=4 to
  ~17.2 GB aggregate, over the 16 GB runner; the
  reference arm is ~4x lighter and never died. The fix
  was harness-only (lgpu c527c65): run_arm.py gained a
  --mem-budget-gb launch gate on aggregate child RSS and
  the workflow passes --mem-budget-gb 4 to the sim arm
  only (measured peak aggregate RSS 12.3 GiB at budget 4;
  scheduling only, verdicts unaffected). No model change,
  no verdict change.
- Recovery run: 51840120175 (dispatched
  2026-12-25T19:59:23Z, shards=6, same mesa_ref, gate=all,
  at lgpu c527c65) completed with results-shard-6 present.
  Its artifacts were merged with the main run's shard
  artifacts locally; the verdict of record is that merged
  aggregation (/Local/chenpeng/ci-recount9/out/, aggregate.py
  --gate all over the staged shards against the
  pre-recount baselines snapshotted in ci-recount9/snap/).
- lgpu master fd64716 (main run head; recovery head
  c527c65, the harness commit above, on fd64716)
- mesa lgpu-sim b7cd13e5cc21c18d1905efeaa4e3785ce9382173
  (mesa_ref input, both runs)
- spike lgpu-dev da8de106c678cdd31353b35ce4e8b305c8968caf
  (unchanged, record only)

## Cross-check

Merged 2,691,200 ref + 2,691,200 sim results;
NOT-RUN-MISSING 0 over mustpass 3,247,552 — the recount is
CLOSED. The merged headlines are exactly the main partial
aggregate plus the shard-6 recovery slice, with no delta
to explain: shard 6's ledger slice is PASS-ON-LGPU 63,027,
PASS-VIA-FALLBACK 154, DIVERGED 10, REFERENCE-FAILS 1,
UNSUPPORTED-FEATURE 71,368 (the last two were already
counted in the main partial, whose shard-6 reference arm
was present), and merged-minus-main is exactly
ON +63,027 / FB +154 / DIV +10 / NOT-RUN-MISSING -63,191,
every other class +0. Shard-6 reference verdicts are
identical between the main run and the recovery run
(134,560 cases, 0 verdict differences), so the
last-copy-wins dedup of the recovery reference arm
against the main one is immaterial. Unrecorded
divergences 308 (= 298 main + 10 shard 6), decline drift
3,302 cases (= 3,146 + 156), strict violations 0,
reference-arm unexpected 47, flaky 2. Translations
3,978,963; declined events 4,816.

Against the Dec-23c recount (ci-recount8) there is zero
verdict movement in either arm on the 1,788,404 common
cases; the whole ledger movement is the admitted set
leaving NOT-IN-SCOPE-YET: PASS-ON-LGPU +458,304,
PASS-VIA-FALLBACK +3,216, DIVERGED +308,
REFERENCE-FAILS +33, UNSUPPORTED-FEATURE +440,935,
SKIPPED-BY-CURATION +10 (902,806 admitted cases).

## Headlines vs expectation

Local evidence expected PASS-ON-LGPU ~1,266,874, fallback
~2,373, diverged ~4,228, NOT-IN-SCOPE-YET 556,317. Actual:
PASS-ON-LGPU 1,275,110 (+8,236), PASS-VIA-FALLBACK 3,216
(+843), DIVERGED 488 (-3,740), NOT-IN-SCOPE-YET 556,317
(exact). The diverged total is far below expectation; that
is estimate error in the admission/fix-first projections
(stratified samples and exact-shape censuses), not a
measurement gap: the common set shows zero verdict
movement vs Dec-23c, and the 308 diverged entrants are
bounded in named families (below). No new divergence
family is large or unbounded beyond expectation, so this
is a clean close, not a STOP.

| class | Dec-23c | expected | this run |
|---|---:|---:|---:|
| PASS-ON-LGPU | 816,806 | ~1,266,874 | **1,275,110** |
| PASS-VIA-FALLBACK | 0 | ~2,373 | **3,216** |
| DIVERGED | 180 | ~4,228 | **488** |
| REFERENCE-FAILS | 2 | — | 35 |
| NOT-IN-SCOPE-YET | 1,459,123 | 556,317 | 556,317 |
| UNSUPPORTED-FEATURE | 971,416 | — | 1,412,351 |
| SKIPPED-BY-CURATION | 25 | — | 35 |
| NOT-RUN-MISSING | 0 | 0 | 0 |

## Per-group table

Declines are declining cases / events in the sim arm.
Strict = in baselines/strict-groups.txt after this
recount (see next section).

| group | total | ON | FB | DIV | REF | UNSUP | SKIP | declines | strict |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| api | 327,795 | 100,684 | 0 | 0 | 2 | 227,106 | 3 | 0/0 | yes |
| image | 135,825 | 64,768 | 0 | 0 | 0 | 71,057 | 0 | 0/0 | yes |
| texture | 27,301 | 8,588 | 0 | 0 | 0 | 18,709 | 4 | 0/0 | yes |
| pipeline | 1,162,094 | 559,005 | 0 | 0 | 0 | 603,086 | 3 | 0/0 | yes |
| fragment_operations | 151 | 116 | 0 | 0 | 0 | 35 | 0 | 0/0 | yes |
| glsl | 26,763 | 22,416 | 0 | 180 | 0 | 4,167 | 0 | 0/0 | yes |
| compute | 60,838 | 20,796 | 0 | 0 | 0 | 40,027 | 15 | 0/0 | yes |
| draw | 29,392 | 24,587 | 0 | 0 | 0 | 4,805 | 0 | 0/0 | yes |
| query_pool | 18,270 | 15,846 | 0 | 0 | 0 | 2,424 | 0 | 0/0 | yes |
| synchronization | 64,871 | 19,677 | 0 | 0 | 0 | 45,194 | 0 | 0/0 | **new** |
| synchronization2 | 81,616 | 27,522 | 0 | 0 | 0 | 54,087 | 7 | 0/0 | **new** |
| renderpasses | 79,748 | 44,894 | 4 | 16 | 32 | 34,802 | 0 | 4/4 | no |
| binding_model | 146,920 | 122,143 | 3,118 | 186 | 0 | 21,473 | 0 | 3,164/4,664 | no |
| spirv_assembly | 68,563 | 46,962 | 24 | 40 | 0 | 21,537 | 0 | 24/24 | no |
| ssbo | 12,225 | 12,162 | 0 | 0 | 0 | 63 | 0 | 0/0 | **new** |
| ubo | 13,240 | 8,215 | 0 | 0 | 0 | 5,025 | 0 | 0/0 | **new** |
| memory | 6,279 | 5,839 | 0 | 2 | 0 | 436 | 2 | 0/0 | **new** |
| memory_model | 17,300 | 4,192 | 32 | 64 | 0 | 13,012 | 0 | 72/86 | no |
| descriptor_indexing | 110 | 72 | 38 | 0 | 0 | 0 | 0 | 38/38 | no |
| rasterization | 15,079 | 7,447 | 0 | 0 | 0 | 7,631 | 1 | 0/0 | **new** |
| clipping | 308 | 308 | 0 | 0 | 0 | 0 | 0 | 0/0 | **new** |
| depth | 8 | 0 | 0 | 0 | 0 | 8 | 0 | 0/0 | **new** |
| multiview | 694 | 694 | 0 | 0 | 0 | 0 | 0 | 0/0 | **new** |
| dynamic_state | 671 | 560 | 0 | 0 | 0 | 111 | 0 | 0/0 | **new** |
| conditional_rendering | 1,030 | 516 | 0 | 0 | 0 | 514 | 0 | 0/0 | **new** |
| imageless_framebuffer | 6 | 6 | 0 | 0 | 0 | 0 | 0 | 0/0 | **new** |
| info | 21 | 19 | 0 | 0 | 1 | 1 | 0 | 0/0 | **new** |
| device_group | 18 | 6 | 0 | 0 | 0 | 12 | 0 | 0/0 | **new** |
| shader_object | 242,382 | 81,026 | 0 | 0 | 0 | 161,356 | 0 | 0/0 | **new** |
| robustness | 96,843 | 63,066 | 0 | 0 | 0 | 33,777 | 0 | 0/0 | **new** |
| subgroups | 48,621 | 11,525 | 0 | 0 | 0 | 37,096 | 0 | 0/0 | **new** |
| reconvergence | 6,253 | 1,453 | 0 | 0 | 0 | 4,800 | 0 | 0/0 | **new** |

## Strict verdicts

Strict checks declines only. The original 9 groups stay
strict-clean: strict violations 0, zero declining cases in
each. Of the 23 admitted groups, 18 are proven at zero
declines in this recount and join strict-groups.txt:
synchronization, synchronization2, ssbo, ubo, memory,
rasterization, clipping, depth, multiview, dynamic_state,
conditional_rendering, imageless_framebuffer, info,
device_group (tranche 1) and shader_object, robustness,
subgroups, reconvergence (mechanism tranche) — 27 strict
groups total. shader_object, the named strict candidate,
is proven: 81,026 PASS-ON-LGPU, 0 declines, 0 diverged.
depth (8/8 UNSUPPORTED-FEATURE) and info (no translated
shaders) are vacuous zero-decline proofs; they are made
strict so a future decline there fails loudly. The 5
groups that remain non-strict carry all 3,302 declining
cases: binding_model 3,164, memory_model 72,
descriptor_indexing 38, spirv_assembly 24, renderpasses 4.

## Diverged census (488)

All 488 are reference Pass (268 sim Fail, 220 sim Crash).
The 180 defect-13 cases (glsl.atomic_operations
*_reference, geometry / tess_ctrl / tess_eval / mesh /
task 36 each, all Pass,Crash, none declining) are
set-exact vs the pre-recount baseline: leavers 0, pair
changes 0. The 308 entrants (268 Pass,Fail; 40 Pass,Crash;
86 of them also decline) by family:

- binding_model 186: descriptorset_random 85 (sets8 44,
  sets4 41), descriptor_heap 63 (binding_mapping 28,
  basic 20, graphics 4, combined_image_samplers 2,
  dynamic_indexing 2, seven singletons), descriptor_buffer
  38 (sparse_residency_buffer 16, sparse_binding_buffer
  11, traditional_buffer 11 — all mutable_descriptor
  shapes). mutable_descriptor itself: 0 diverged.
- memory_model 64: message_passing.ext 24, transitive
  coherent 20, transitive noncoherent 20.
- spirv_assembly 40: instruction.maint9_vectorization 12,
  instruction.compute 8, instruction.graphics 8, type 12
  (scalar 4, vec2 3, vec4 3, vec3 2).
- renderpasses 16: dynamic_rendering m10_feedback_loop
  sample_2 leg (the sample_0/sample_1 legs fail on the
  reference arm instead — see ref-unexpected below).
- memory 2: pipeline_barrier
  {host_write,transfer_dst}_uniform_texel_buffer.1048576.

No other group diverges. In particular the mechanism
groups shader_object, robustness, subgroups and
reconvergence diverge nowhere in this recount.

## Declines and fallback census

3,302 declining cases / 4,816 events; kinds by event:
xlate 3,799 (2,825 cases), publish 1,009 (469 cases),
codegen 8 (8 cases). Per-case decline counts: 1 x2,988,
2 x14, 5 x18, 6 x264, 7 x18. By family (cases):
binding_model.descriptorset_random 1,438,
binding_model.descriptor_buffer 1,356,
binding_model.mutable_descriptor 330,
memory_model.transitive 72, binding_model.descriptor_heap
28, spirv_assembly.instruction 24,
binding_model.descriptor_update 12, renderpasses
renderpass1/renderpass2 suballocation
attachment_sparse_filling 2+2, descriptor_indexing 38
(one per *_in_loop / after_bind shape).

PASS-VIA-FALLBACK 3,216 is the declining cases that still
Pass (binding_model 3,118, descriptor_indexing 38,
memory_model 32, spirv_assembly 24, renderpasses 4; kinds
by event xlate 3,733, publish 975, codegen 8); the other
86 declining cases are recorded divergences
(memory_model.transitive 40, binding_model
descriptor_buffer 38, descriptorset_random 7,
descriptor_heap 1).

## Reference arm

47 unexpected, 2 flaky. The unexpected, all in admitted
groups: renderpasses.dynamic_rendering m10_feedback_loop
sample_0/sample_1 legs Fail where Pass is predicted (32;
sim agrees Fail, so they ledger REFERENCE-FAILS),
multiview multisample_resolve no_queries Pass where Crash
is predicted (13), info.device_extension_dependencies
Fail where Pass is predicted (1; already seen in the
tranche-1 admission sample), shader_object.misc.state
pipeline vert_tess_geom_frag depth clip_control Pass
where Fail is predicted (1). The flaky pair is
rasterization.provoking_vertex.transform_feedback
{first.line_strip,per_pipeline.triangle_strip}_with_adjacency,
expected Fail, actual Pass in both arms (PASS-ON-LGPU);
flaky entries are not baselined. REFERENCE-FAILS 35 =
the 33 reference Fails above plus the 2 pre-existing
recorded cases in the original groups; the 14
Pass-where-curation-predicts-worse cases ledger
PASS-ON-LGPU.

## Stage debt inside PASS-ON-LGPU

Not exactly measurable from the results: a record carries
only a per-case translated count, no per-stage execution
field, and name tokens overcount (a case can name a stage
it does not execute on LGPU). Name-token proxy inside
PASS-ON-LGPU: mesh 12,034 cases (6,031 with zero
translations; subgroups 4,576 of them), task 4,035
(3,786 zero-translation), geometry 30,299, tess_ctrl
11,628, tess_eval 21,454. The zero-translation mesh/task
subset is the visible native-stage remainder; the exact
stage-debt count inside PASS-ON-LGPU is unmeasured by this
recount and remains as enumerated at admission.

## Baselines

Clean close, so baselines are re-derived from this run
and applied: lgpu-declines.txt 0 -> 3,302 entries,
lgpu-sim-diverged.txt 180 -> 488 entries (the 180
unchanged), strict-groups.txt 9 -> 27 groups,
lgpu-ref-fails.txt 6 -> 53 entries (the 47 unexpected
reference results appended with their families named —
the designed override mechanism for reference results
Mesa's curation does not predict on this build; without
recording them every future gate=ref/all run would fail
on the same 47 regardless of the sim arm). Mesa curation
copies untouched. Pre-recount baselines snapshotted in
ci-recount9/snap/; derived files in ci-recount9/out/.
With these baselines the merged arms re-diff clean under
gate=all (0 unexpected, 0 unrecorded, 0 decline drift, 0
strict violations; the 2 flaky reference cases remain
flaky, not unexpected). This record + baselines are
committed and pushed (LGPU workflow rule).
