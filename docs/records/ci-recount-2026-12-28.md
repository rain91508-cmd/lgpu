---
kind: audit
date: 2026-12-28
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-28 (runs 52438808849 + 52469787228) — CLOSED

Eleventh full CTS Phase-1 recount, the first full-set
judgment after the diverged-79 fixes, the fallback-311
recovery (binding_model 144 + ray tracing 92 + misc 37,
the RFI 38 admitted executed under the intrinsic-loop
cut, Q16/Q4), the TES compact-io gate (Q15) and the NIS
admission of the remaining 11 groups (249,658 cases,
Q17; record nis-admit-2026-12-28.md), so the tranche now
covers the whole mustpass list. Validation only: no
model code changed for this run; anything new is named,
not fixed. **CLOSED: NOT-RUN-MISSING 0, PASS-ON-LGPU
1,487,420, PASS-VIA-FALLBACK 0, DIVERGED 11,
NOT-IN-SCOPE-YET 0, declines 0 cases / 0 events, strict
violations 0 in the 35 strict groups, 18 further groups
proven at zero declines and made strict (53 strict
groups total, the whole tranche). All 311 fallback and
all 79 diverged cases recorded at the Dec-27 recount
left their sets; 11 new divergences in two bounded
families entered. Baselines re-derived and applied;
this record + baselines are committed and pushed.**

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml),
  workflow_dispatch, gate=all, shards=(all 20).
- First dispatch 52437256758 (2026-12-29T02:58:35Z,
  mesa_ref=7219cce) failed at build-mesa checkout: a
  short sha is not fetchable by actions/checkout (fetch
  of refs/heads/7219cce* failed three times), shards
  skipped, aggregate NOT-RUN-MISSING 3,247,473. No
  shard ran; nothing merged from it. Re-dispatched with
  the full mesa sha.
- Main run: 52438808849
  https://github.com/rain91508-cmd/lgpu/actions/runs/52438808849
  (dispatched 2026-12-29T03:10:09Z, completed
  07:05:19Z, conclusion failure = the gate=all drift
  gate plus the two missing shards below). Shard 8 died
  during the reference arm (started 03:14:13Z, job ended
  04:04:14Z, no results-shard-8 or results-shard-8-ref
  artifact) and shard 7 during the sim arm (started
  03:14:13Z, job ended 05:44:19Z, results-shard-7-ref
  present, no results-shard-7); both job log blobs are
  missing — the runner-termination signature. The main
  aggregate therefore showed NOT-RUN-MISSING 236,846,
  PASS-ON-LGPU 1,339,153, PASS-VIA-FALLBACK 0, DIVERGED
  10, REFERENCE-FAILS 33, UNSUPPORTED-FEATURE
  1,671,431, SKIPPED-BY-CURATION 79, NOT-IN-SCOPE-YET
  0, strict violations 0, unrecorded divergences 10,
  decline drift 353 and did not close.
- Recovery run: 52469787228 (dispatched
  2026-12-29T07:05:41Z, shards=7,8, same mesa_ref,
  gate=all, same lgpu head) completed 09:23:41Z with
  results-shard-7 and results-shard-8 present (162,374
  ref + 162,374 sim results each; shard diffs: 1
  unrecorded divergence in shard 7 — the seventh
  lod_bias variant below — 0 in shard 8, 0 strict
  violations, 0 reference unexpected, decline drift
  10 + 21). Its artifacts were merged with the main
  run's shard artifacts locally; the verdict of record
  is that merged aggregation
  (/Local/chenpeng/ci-recount11/out/, aggregate.py
  --gate all over the staged shards against the
  pre-recount baselines snapshotted in
  ci-recount11/snap/).
- lgpu master ba1c5dbf4f04fab277876620f0f0a32515028492
  (all runs)
- mesa lgpu-sim 7219ccec666574394b3b7c0454bd5e8e40c58dd3
  (mesa_ref input, main + recovery runs)

## Cross-check

Merged 3,247,473 ref + 3,247,473 sim results;
NOT-RUN-MISSING 0 over mustpass 3,247,552 (executed
3,247,473 + SKIPPED-BY-CURATION 79) — the recount is
CLOSED, and the ledger reconciles exactly:
1,487,420 + 0 + 11 + 35 + 0 + 1,760,007 + 79 + 0 =
3,247,552. The merged headlines are exactly the main
partial aggregate plus the recovery slice, with no
delta to explain: merged-minus-main is PASS-ON-LGPU
+148,267, DIVERGED +1, REFERENCE-FAILS +2,
UNSUPPORTED-FEATURE +88,576, NOT-RUN-MISSING -236,846,
every other class +0 (the slice sums to the 236,846
missing cases). Unrecorded divergences 11 (10 in the
main run, 1 in the recovery), decline drift 384 cases
(= 353 main + 31 recovery, i.e. every baseline decline
retired), strict violations 0, reference-arm
unexpected 0, flaky 2. Translations 6,131,322 (Dec-27:
4,976,382); declined events 0.

Against the Dec-27 recount (ci-recount10) the
2,997,819 common cases move as named: sim Fail->Pass
76 and Crash->Pass 3 (exactly the 79 recorded
divergences leaving), Pass->Fail 11 (the entrants
below), no other sim verdict movement, and zero
reference-arm verdict movement. Ledger transitions:
PASS-VIA-FALLBACK->PASS-ON-LGPU 311,
DIVERGED->PASS-ON-LGPU 79, PASS-ON-LGPU->DIVERGED 11,
and the admitted NIS set leaves NOT-IN-SCOPE-YET
(249,658 cases): PASS-ON-LGPU +753 (executed
graphicsfuzz), UNSUPPORTED-FEATURE +248,901,
SKIPPED-BY-CURATION +4. No other transition occurs
anywhere in the 3,247,552-case ledger.

## Headlines vs expectation

Expected: PASS-ON-LGPU ~1,487,393, PASS-VIA-FALLBACK
0, DIVERGED 0, NOT-IN-SCOPE-YET 0,
UNSUPPORTED-FEATURE +248,901 vs Dec-27 (1,760,007),
SKIPPED-BY-CURATION 79, mustpass 3,247,552. Actual:
PASS-ON-LGPU 1,487,420, PASS-VIA-FALLBACK 0 (exact),
DIVERGED 11, NOT-IN-SCOPE-YET 0 (exact),
UNSUPPORTED-FEATURE 1,760,007 (exact),
SKIPPED-BY-CURATION 79 (exact). The PASS-ON-LGPU
expectation as dispatched sums Dec-27 + 753 NIS + 273
fallback recovered + 79 diverged recovered =
1,487,393, i.e. it does not count the RFI 38; with the
RFI family executed (descriptor_indexing 110/110
PASS-ON-LGPU, declines 0 — the intrinsic-loop bound
held at full-set scale, no chunk timeout) the exact
expectation is 1,487,431, and actual is that minus the
11 diverged entrants, to the case. Every other class
is exact. The 11 entrants are bounded in two named
families (below); no other movement exists. This is a
clean close, not a STOP.

| class | Dec-27 | expected | this run |
|---|---:|---:|---:|
| PASS-ON-LGPU | 1,486,288 | ~1,487,393 | **1,487,420** |
| PASS-VIA-FALLBACK | 311 | 0 | **0** |
| DIVERGED | 79 | 0 | **11** |
| REFERENCE-FAILS | 35 | — | 35 |
| NOT-IN-SCOPE-YET | 249,658 | 0 | 0 |
| UNSUPPORTED-FEATURE | 1,511,106 | 1,760,007 | **1,760,007** |
| SKIPPED-BY-CURATION | 75 | 79 | **79** |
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
| pipeline | 1,162,094 | 558,998 | 0 | 7 | 0 | 603,086 | 3 | 0/0 | yes |
| fragment_operations | 151 | 116 | 0 | 0 | 0 | 35 | 0 | 0/0 | yes |
| glsl | 26,763 | 22,596 | 0 | 0 | 0 | 4,167 | 0 | 0/0 | yes |
| compute | 60,838 | 20,796 | 0 | 0 | 0 | 40,027 | 15 | 0/0 | yes |
| draw | 29,392 | 24,587 | 0 | 0 | 0 | 4,805 | 0 | 0/0 | yes |
| query_pool | 18,270 | 15,846 | 0 | 0 | 0 | 2,424 | 0 | 0/0 | yes |
| synchronization | 64,871 | 19,677 | 0 | 0 | 0 | 45,194 | 0 | 0/0 | yes |
| synchronization2 | 81,616 | 27,522 | 0 | 0 | 0 | 54,087 | 7 | 0/0 | yes |
| renderpasses | 79,748 | 44,914 | 0 | 0 | 32 | 34,802 | 0 | 0/0 | yes |
| binding_model | 146,920 | 125,447 | 0 | 0 | 0 | 21,473 | 0 | 0/0 | **new** |
| spirv_assembly | 68,563 | 47,026 | 0 | 0 | 0 | 21,537 | 0 | 0/0 | **new** |
| ssbo | 12,225 | 12,162 | 0 | 0 | 0 | 63 | 0 | 0/0 | yes |
| ubo | 13,240 | 8,215 | 0 | 0 | 0 | 5,025 | 0 | 0/0 | yes |
| memory | 6,279 | 5,841 | 0 | 0 | 0 | 436 | 2 | 0/0 | yes |
| memory_model | 17,300 | 4,288 | 0 | 0 | 0 | 13,012 | 0 | 0/0 | yes |
| descriptor_indexing | 110 | 110 | 0 | 0 | 0 | 0 | 0 | 0/0 | **new** |
| rasterization | 15,079 | 7,447 | 0 | 0 | 0 | 7,631 | 1 | 0/0 | yes |
| clipping | 308 | 308 | 0 | 0 | 0 | 0 | 0 | 0/0 | yes |
| depth | 8 | 0 | 0 | 0 | 0 | 8 | 0 | 0/0 | yes |
| multiview | 694 | 694 | 0 | 0 | 0 | 0 | 0 | 0/0 | yes |
| dynamic_state | 671 | 560 | 0 | 0 | 0 | 111 | 0 | 0/0 | yes |
| conditional_rendering | 1,030 | 516 | 0 | 0 | 0 | 514 | 0 | 0/0 | yes |
| imageless_framebuffer | 6 | 6 | 0 | 0 | 0 | 0 | 0 | 0/0 | yes |
| info | 21 | 19 | 0 | 0 | 1 | 1 | 0 | 0/0 | yes |
| device_group | 18 | 6 | 0 | 0 | 0 | 12 | 0 | 0/0 | yes |
| shader_object | 242,382 | 81,026 | 0 | 0 | 0 | 161,356 | 0 | 0/0 | yes |
| robustness | 96,843 | 63,062 | 0 | 4 | 0 | 33,777 | 0 | 0/0 | yes |
| subgroups | 48,621 | 11,525 | 0 | 0 | 0 | 37,096 | 0 | 0/0 | yes |
| reconvergence | 6,253 | 1,453 | 0 | 0 | 0 | 4,800 | 0 | 0/0 | yes |
| transform_feedback | 133,695 | 124,753 | 0 | 0 | 0 | 8,942 | 0 | 0/0 | yes |
| ycbcr | 62,333 | 20,377 | 0 | 0 | 0 | 41,956 | 0 | 0/0 | yes |
| ray_query | 38,509 | 22,502 | 0 | 0 | 0 | 15,982 | 25 | 0/0 | **new** |
| ray_tracing_pipeline | 18,681 | 9,268 | 0 | 0 | 0 | 9,409 | 4 | 0/0 | **new** |
| mesh_shader | 28,012 | 14,868 | 0 | 0 | 0 | 13,142 | 2 | 0/0 | yes |
| tessellation | 1,103 | 857 | 0 | 0 | 0 | 240 | 6 | 0/0 | yes |
| geometry | 199 | 191 | 0 | 0 | 0 | 8 | 0 | 0/0 | yes |
| sparse_resources | 19,078 | 10,802 | 0 | 0 | 0 | 8,273 | 3 | 0/0 | **new** |
| dgc | 4,473 | 3,862 | 0 | 0 | 0 | 611 | 0 | 0/0 | **new** |
| fragment_shader_interlock | 576 | 384 | 0 | 0 | 0 | 192 | 0 | 0/0 | yes |
| fragment_shading_rate | 110,363 | 0 | 0 | 0 | 0 | 110,363 | 0 | 0/0 | **new** |
| cooperative_vector | 53,562 | 0 | 0 | 0 | 0 | 53,562 | 0 | 0/0 | **new** |
| wsi | 35,481 | 0 | 0 | 0 | 0 | 35,481 | 0 | 0/0 | **new** |
| fragment_shading_barycentric | 20,991 | 0 | 0 | 0 | 0 | 20,991 | 0 | 0/0 | **new** |
| data_graph | 10,176 | 0 | 0 | 0 | 0 | 10,176 | 0 | 0/0 | **new** |
| video | 9,301 | 0 | 0 | 0 | 0 | 9,301 | 0 | 0/0 | **new** |
| protected_memory | 6,000 | 0 | 0 | 0 | 0 | 6,000 | 0 | 0/0 | **new** |
| tensor | 844 | 0 | 0 | 0 | 0 | 844 | 0 | 0/0 | **new** |
| graphicsfuzz | 757 | 753 | 0 | 0 | 0 | 0 | 4 | 0/0 | **new** |
| image_processing | 611 | 0 | 0 | 0 | 0 | 611 | 0 | 0/0 | **new** |
| drm_format_modifiers | 1,572 | 0 | 0 | 0 | 0 | 1,572 | 0 | 0/0 | **new** |

## Strict verdicts

Strict checks declines only. The 35 strict groups stay
strict-clean: strict violations 0, zero declining
cases in each — no strict-group decline at this
recount. Of the 18 non-strict groups, all 18 are
proven at zero declines and join strict-groups.txt:
the 7 groups that carried the Dec-27 declines
(binding_model, spirv_assembly, descriptor_indexing,
ray_query, ray_tracing_pipeline, sparse_resources,
dgc — their 384 declining cases all retired) and the
11 NIS-admitted groups (fragment_shading_rate,
cooperative_vector, wsi, fragment_shading_barycentric,
data_graph, video, protected_memory, tensor,
graphicsfuzz, image_processing, drm_format_modifiers)
— 53 strict groups total, the whole tranche. The NIS
unsupported-extension groups are vacuous proofs
(NotSupported in both arms, translated 0, declined 0;
feature advertisement not widened); graphicsfuzz is
the executed proof (753 PASS-ON-LGPU, 0 declines).
descriptor_indexing is the RFI proof: 110/110
PASS-ON-LGPU. ray_tracing_pipeline is 9,268
PASS-ON-LGPU, 0 declines, 0 diverged (the build.gpu
Crash shapes and the recursion/callable/
complexcontrolflow refusals all retired;
recursiveTraces 27 PASS-ON-LGPU, 4 skipped, 1
unsupported; no instances chunk timeout in any shard).
The recount's 11 divergences sit in strict groups
(pipeline 7, robustness 4) and decline nowhere —
strict does not gate divergences, the diverged
baseline does.

## Diverged census (11)

All 11 are reference Pass -> sim Fail, none declining,
all PASS-ON-LGPU at the Dec-27 recount, and all 79
Dec-27 recorded divergences are leavers (all to
PASS-ON-LGPU: dgc 74, ray_tracing_pipeline build.gpu
3 Crash shapes, sparse_resources texel-buffer pair).
The 11 entrants by family:

- pipeline 7: sampler.max_sampler_lod_bias.shader_bias
  in every library variant — fast_linked_library,
  monolithic, pipeline_library,
  shader_object_linked_binary,
  shader_object_linked_spirv,
  shader_object_unlinked_binary,
  shader_object_unlinked_spirv.
- robustness 4: buffer_access.vertex.vec4_copy.
  r32_sint.oob_uniform_read.range_1_byte and
  range_3_bytes, r32_uint likewise (the
  oob_uniform_read shape noted flaky in local
  differentials on unchanged mesa, directed reruns
  24/25 Pass; at this recount the vertex vec4_copy
  r32 pair fails in both ranges while the scalar_copy,
  vec4_member_copy, compute/fragment and r64 shapes
  pass).

No other group diverges. Named, not fixed, at this
recount; recorded in lgpu-sim-diverged.txt so any
change surfaces under gate=all.

## Declines and fallback census

0 declining cases / 0 events; PASS-VIA-FALLBACK 0.
The Dec-27 declining ledger retired entire:
binding_model 144 (mutable_descriptor and the geom /
acceleration_structure shapes), dgc 85,
ray_tracing_pipeline 79, descriptor_indexing 38 (RFI,
now executed), sparse_resources 22, ray_query 8,
spirv_assembly 8 — decline drift 384, every drift
entry actual_declined 0. The NIS-admitted groups
decline nowhere. There is no remaining fallback or
decline debt in the ledger.

## Reference arm

0 unexpected, 2 flaky. The flaky pair is unchanged
from Dec-27: rasterization.provoking_vertex.
transform_feedback
{first.line_strip,per_pipeline.triangle_strip}_with_
adjacency, expected Fail, actual Pass in both arms
(PASS-ON-LGPU); flaky entries are not baselined. The
2 reference results recorded at Dec-27
(sparse_resources image_block_shapes samples_1,
tessellation tesscoord fractional_even_spacing) are
now predicted: reference unexpected 0.
REFERENCE-FAILS 35 is unchanged from Dec-27 (the 32
renderpasses dynamic_rendering m10_feedback_loop
sample_0/sample_1 legs, info.device_extension_
dependencies, and the 2 pre-existing recorded cases);
zero reference verdict movement on the common set.
Reference Pass total is 1,487,431; PASS-ON-LGPU is
that minus the 11 divergences.

## Stage debt inside PASS-ON-LGPU

Not exactly measurable from the results, as at Dec-27
(per-case translated count only, name tokens
overcount). Name-token proxy inside PASS-ON-LGPU:
mesh 27,284 cases (4,587 with zero translations;
mesh_shader 14,868 of them, subgroups 4,576), task
13,200 (2,722 zero-translation), geometry 32,130 (22
zero-translation), tess_ctrl 11,664 (0
zero-translation), tess_eval 21,851 (0
zero-translation). Against Dec-27 the zero-translation
mesh/task subsets are unchanged (4,587 / 2,722) and
the token totals move only by the NIS graphicsfuzz
entrants (+3 mesh, +3 task); the exact stage-debt
count inside PASS-ON-LGPU remains unmeasured by this
recount, as enumerated at admission and in the
stage-execution record.

## Baselines

Clean close, so baselines are re-derived from this
run and applied: lgpu-declines.txt 384 -> 0 entries,
lgpu-sim-diverged.txt 79 -> 11 entries (no overlap
with the Dec-27 set), strict-groups.txt 35 -> 53
groups (the whole tranche), lgpu-ref-fails.txt
unchanged at 55 entries (0 reference unexpected).
Mesa curation copies untouched. Pre-recount baselines
snapshotted in ci-recount11/snap/; derived files in
ci-recount11/out/. With these baselines the merged
arms re-diff clean under gate=all (diff_arms.py EXIT
0: 0 unexpected, 0 unrecorded, 0 decline drift, 0
strict violations, 6,131,322 translated, 0 declined;
the 2 flaky reference cases remain flaky, not
unexpected). This record + baselines are committed
and pushed (LGPU workflow rule).

Queue bearing (Q9): the SPR compiler-scratchpad gate
— only after clearing all lavapipe tests — is not
met. Fallback, decline and NIS debt are now zero and
every mustpass case is ledgered, but 11 divergences
remain (reference Pass 1,487,431 vs PASS-ON-LGPU
1,487,420), alongside REFERENCE-FAILS 35 and
UNSUPPORTED-FEATURE 1,760,007 (unadvertised-extension
mass, correct behaviour). Q9 stays gated; the named
debt above — pipeline lod_bias 7, robustness
oob_uniform_read 4 — is the remaining diverged
ledger.
