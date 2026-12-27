---
kind: audit
date: 2026-12-27
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-27 (runs 52101911342 + 52139271512) — CLOSED

Tenth full CTS Phase-1 recount, the first full-set judgment
after capability-tranche admission (2026-12-26, 306,659
cases, record admit-capability-2026-12-26.md), the
entrants-fix landings, stage execution (defect-13
retired), the RT device_address and large-AS fixes, VS
widening for GS/TES-feeding pipelines, the ray_query
stress Fail fixes and the deferred batch (mutable noting,
setrecon.xfar D-ISA-14, spirv matrix/lodq, RFI refusal
renewed; record deferred-batch-2026-12-27.md). Validation
only: no model code changed for this run; anything new is
named, not fixed. **CLOSED: NOT-RUN-MISSING 0,
PASS-ON-LGPU 1,486,288, PASS-VIA-FALLBACK 311, DIVERGED
79, strict violations 0 in the 27 strict groups, 8
further groups proven at zero declines and made strict
(35 strict groups total). All 488 divergences recorded
at the Dec-25 recount left the set. Baselines re-derived
and applied; this record + baselines are committed and
pushed.**

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch,
  gate=all, shards=(all 20).
- Main run: 52101911342
  https://github.com/rain91508-cmd/lgpu/actions/runs/52101911342
  (dispatched 2026-12-27T11:30:28Z, completed 16:39:17Z,
  conclusion failure = the gate=all drift gate plus the
  missing shard below). All 20 shards present except
  shard 8: its runner was terminated during the reference
  arm (started 11:35:32Z, job ended 12:24:53Z, no
  results-shard-8 or results-shard-8-ref artifact, job log
  blob missing — the runner-termination signature). The
  main aggregate therefore showed NOT-RUN-MISSING
  149,891 (exactly the shard-8 caselist), PASS-ON-LGPU
  1,412,506, PASS-VIA-FALLBACK 288, DIVERGED 79, strict
  violations 0, unrecorded divergences 79, decline drift
  3,244 cases and did not close. The death was in the
  reference arm, which carries no memory budget; no
  harness change was made for the recovery.
- Recovery run: 52139271512 (dispatched
  2026-12-27T16:41:02Z, shards=8, same mesa_ref, gate=all,
  same lgpu head) completed 20:13:01Z with
  results-shard-8 present (149,891 ref + 149,891 sim
  results; shard diff: 0 unrecorded divergences, 0 strict
  violations, 0 reference unexpected). Its artifacts were
  merged with the main run's shard artifacts locally; the
  verdict of record is that merged aggregation
  (/Local/chenpeng/ci-recount10/out/, aggregate.py
  --gate all over the staged shards against the
  pre-recount baselines snapshotted in
  ci-recount10/snap/).
- lgpu master a4432410b33ab22677cef94c4070b7b47c0451c6
  (both runs)
- mesa lgpu-sim f1ae9d5e3242ecd012ed0b706d59f429d51d5229
  (mesa_ref input, both runs)

## Cross-check

Merged 2,997,819 ref + 2,997,819 sim results;
NOT-RUN-MISSING 0 over mustpass 3,247,552 — the recount
is CLOSED. The merged headlines are exactly the main
partial aggregate plus the shard-8 recovery slice, with
no delta to explain: merged-minus-main is PASS-ON-LGPU
+73,782, PASS-VIA-FALLBACK +23, DIVERGED +0,
REFERENCE-FAILS +1, UNSUPPORTED-FEATURE +76,085,
NOT-RUN-MISSING -149,891, every other class +0 (the
slice sums to the 149,891-case shard-8 caselist).
Unrecorded divergences 79 (all in the main run; the
recovery shard added none), decline drift 3,408 cases
(= 3,244 main + 164 shard 8), strict violations 0,
reference-arm unexpected 2, flaky 2. Translations
4,976,382; declined events 589.

Against the Dec-25 recount (ci-recount9) the 2,691,200
common cases move in one direction only: sim Fail->Pass
268 and Crash->Pass 220 (exactly the 488 recorded
divergences leaving), no other sim verdict movement, and
zero reference-arm verdict movement. Ledger transitions
on the common set: PASS-VIA-FALLBACK->PASS-ON-LGPU
3,086, PASS-ON-LGPU->PASS-VIA-FALLBACK 51 (new decline
shapes in stage-widened attempts, below),
DIVERGED->PASS-ON-LGPU 479, DIVERGED->PASS-VIA-FALLBACK
9. The admitted capability set leaves NOT-IN-SCOPE-YET
(306,659 cases): PASS-ON-LGPU +207,664,
PASS-VIA-FALLBACK +121, DIVERGED +79,
UNSUPPORTED-FEATURE +98,755, SKIPPED-BY-CURATION +40.

## Headlines vs expectation

Local evidence expected PASS-ON-LGPU ~1,463,969,
fallback ~11,252, diverged ~1,279, NOT-IN-SCOPE-YET
249,658 (deferred-batch record). Actual: PASS-ON-LGPU
1,486,288 (+22,319), PASS-VIA-FALLBACK 311 (-10,941),
DIVERGED 79 (-1,200), NOT-IN-SCOPE-YET 249,658 (exact).
The fallback and diverged totals are far below
expectation; that is estimate error in the capability
admission projection, not a measurement gap: the
admission estimate scaled a partial sampled sim census
(3,525 of 37,922 sample cases landed at record time,
debt concentrated in mesh/DGC/interlock/RT shapes) to
the admitted populations (PASS-ON ~185,266 / fallback
~11,165 / diverged ~1,588 / unsupported ~108,600
pre-landing-1), and stage execution, landing 1 and the
fixes since retired the sampled debt shapes at full-set
scale (admitted actuals: PASS-ON 207,664, fallback 121,
diverged 79, unsupported 98,755). The common set shows
only the named one-direction movement above, and the 79
diverged entrants are bounded in named families (below).
No new divergence family is large or unbounded beyond
expectation, so this is a clean close, not a STOP.

| class | Dec-25 | expected | this run |
|---|---:|---:|---:|
| PASS-ON-LGPU | 1,275,110 | ~1,463,969 | **1,486,288** |
| PASS-VIA-FALLBACK | 3,216 | ~11,252 | **311** |
| DIVERGED | 488 | ~1,279 | **79** |
| REFERENCE-FAILS | 35 | — | 35 |
| NOT-IN-SCOPE-YET | 556,317 | 249,658 | 249,658 |
| UNSUPPORTED-FEATURE | 1,412,351 | — | 1,511,106 |
| SKIPPED-BY-CURATION | 75 | — | 75 |
| NOT-RUN-MISSING | 0 | 0 | 0 |

(SKIPPED-BY-CURATION Dec-25 column is the post-admission
figure: 35 at the Dec-25 recount, +40 capability
curation skips at admission.)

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
| glsl | 26,763 | 22,596 | 0 | 0 | 0 | 4,167 | 0 | 0/0 | yes |
| compute | 60,838 | 20,796 | 0 | 0 | 0 | 40,027 | 15 | 0/0 | yes |
| draw | 29,392 | 24,587 | 0 | 0 | 0 | 4,805 | 0 | 0/0 | yes |
| query_pool | 18,270 | 15,846 | 0 | 0 | 0 | 2,424 | 0 | 0/0 | yes |
| synchronization | 64,871 | 19,677 | 0 | 0 | 0 | 45,194 | 0 | 0/0 | yes |
| synchronization2 | 81,616 | 27,522 | 0 | 0 | 0 | 54,087 | 7 | 0/0 | yes |
| renderpasses | 79,748 | 44,914 | 0 | 0 | 32 | 34,802 | 0 | 0/0 | **new** |
| binding_model | 146,920 | 125,303 | 144 | 0 | 0 | 21,473 | 0 | 144/144 | no |
| spirv_assembly | 68,563 | 47,018 | 8 | 0 | 0 | 21,537 | 0 | 8/8 | no |
| ssbo | 12,225 | 12,162 | 0 | 0 | 0 | 63 | 0 | 0/0 | yes |
| ubo | 13,240 | 8,215 | 0 | 0 | 0 | 5,025 | 0 | 0/0 | yes |
| memory | 6,279 | 5,841 | 0 | 0 | 0 | 436 | 2 | 0/0 | yes |
| memory_model | 17,300 | 4,288 | 0 | 0 | 0 | 13,012 | 0 | 0/0 | **new** |
| descriptor_indexing | 110 | 72 | 38 | 0 | 0 | 0 | 0 | 38/38 | no |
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
| robustness | 96,843 | 63,066 | 0 | 0 | 0 | 33,777 | 0 | 0/0 | yes |
| subgroups | 48,621 | 11,525 | 0 | 0 | 0 | 37,096 | 0 | 0/0 | yes |
| reconvergence | 6,253 | 1,453 | 0 | 0 | 0 | 4,800 | 0 | 0/0 | yes |
| transform_feedback | 133,695 | 124,753 | 0 | 0 | 0 | 8,942 | 0 | 0/0 | **new** |
| ycbcr | 62,333 | 20,377 | 0 | 0 | 0 | 41,956 | 0 | 0/0 | **new** |
| ray_query | 38,509 | 22,494 | 8 | 0 | 0 | 15,982 | 25 | 8/8 | no |
| ray_tracing_pipeline | 18,681 | 9,189 | 76 | 3 | 0 | 9,409 | 4 | 79/82 | no |
| mesh_shader | 28,012 | 14,868 | 0 | 0 | 0 | 13,142 | 2 | 0/0 | **new** |
| tessellation | 1,103 | 857 | 0 | 0 | 0 | 240 | 6 | 0/0 | **new** |
| geometry | 199 | 191 | 0 | 0 | 0 | 8 | 0 | 0/0 | **new** |
| sparse_resources | 19,078 | 10,778 | 22 | 2 | 0 | 8,273 | 3 | 22/22 | no |
| dgc | 4,473 | 3,773 | 15 | 74 | 0 | 611 | 0 | 85/287 | no |
| fragment_shader_interlock | 576 | 384 | 0 | 0 | 0 | 192 | 0 | 0/0 | **new** |

## Strict verdicts

Strict checks declines only. The 27 strict groups stay
strict-clean: strict violations 0, zero declining cases
in each — no strict-group decline at this recount. Of
the 15 non-strict groups, 8 are proven at zero declines
and join strict-groups.txt: renderpasses and
memory_model (tranche 1; their Dec-25 declines — 4 and
72 cases — retired by the entrants fixes, and the
renderpasses dynamic_rendering sample_2 divergences
left with them) and transform_feedback, ycbcr,
mesh_shader, tessellation, geometry and
fragment_shader_interlock (capability tranche) — 35
strict groups total. transform_feedback is the largest
proof: 124,753 PASS-ON-LGPU, 0 declines, 0 diverged.
The 7 groups that remain non-strict carry all 384
declining cases: binding_model 144, dgc 85,
ray_tracing_pipeline 79, descriptor_indexing 38,
sparse_resources 22, ray_query 8, spirv_assembly 8.

## Diverged census (79)

All 79 are reference Pass (76 sim Fail, 3 sim Crash) and
all are entrants in capability-tranche groups; all 488
Dec-25 recorded divergences are leavers (479 now
PASS-ON-LGPU, 9 PASS-VIA-FALLBACK — the 180 defect-13
cases retired by stage execution, the 308 entrants by
the entrants fixes). The 79 entrants (73 of them also
decline) by family:

- dgc 74: ext.graphics.tess_state 64 (fast_lib 62,
  monolithic 2; tessellation-state mismatch shapes
  across the isolines/quads/triangles and spacing
  combinations, each declining 4 shaders) and
  ext.graphics.misc 10 (ies_increase_vtx_bindings
  optimized_lib holes 2, mix_normal_dgc 2,
  reuse_dgc_for_normal_monolithic 2,
  sample_id_state_0_preprocess 2,
  tg_push_constants_tess 2).
- ray_tracing_pipeline 3: build.gpu level_geometries
  {aabbs,triangles}_1_65536_1 and level_instances
  triangles_65536_1_1, all sim Crash, all declining.
- sparse_resources 2: buffer.texel_buffers.
  sparse_residency storage_texel_buffer{,_sparse}_
  read_size_2_16_r64ui, neither declining.

No other group diverges. In particular the capability
groups transform_feedback, ycbcr, mesh_shader,
tessellation, geometry and fragment_shader_interlock
diverge nowhere, and no pre-capability group diverges.

## Declines and fallback census

384 declining cases / 589 events; kinds by event:
publish 423 (222 cases), xlate 134 (130 cases), codegen
32 (32 cases). Per-case decline counts: 1 x310, 2 x7,
3 x3, 4 x64 (the dgc tess_state family). By family
(cases): binding_model descriptor_buffer
mutable_descriptor 120 (40 per buffer kind —
sparse_binding / sparse_residency / traditional; masks
12/48/240 plus frag mask1028, the bounded refusal kept
by the deferred batch, now also attempted at the
geom/tesc/tese and RT stages), descriptor_buffer
multiple geom 9, push_descriptor/push_template geom 6,
descriptor_update acceleration_structure ray_tracing 8,
descriptorset_random task 1; dgc ext.graphics
tess_state 64, misc 10, mesh 3, ext.ray_tracing 8;
ray_tracing_pipeline recursion/callable/
complexcontrolflow bounded refusals 76 and build.gpu 3;
descriptor_indexing RFI nested-loop 38 (refusal renewed
2026-12-27); sparse_resources multisampled_image_
sparse_binding samples_4/8 22; ray_query tesc/tese
null_as/intersectiont/primitiveid 8; spirv_assembly
instruction.graphics.16bit_storage geom 8. The 51
PASS-ON-LGPU->PASS-VIA-FALLBACK transitions on the
common set are the new stage-widened attempts in this
list (geom/tesc/tese/task shapes that previously ran
native inside PASS-ON-LGPU and now decline into
fallback): verdicts unchanged, debt now ledgered.

PASS-VIA-FALLBACK 311 is the declining cases that still
Pass (binding_model 144, ray_tracing_pipeline 76,
descriptor_indexing 38, sparse_resources 22, dgc 15,
ray_query 8, spirv_assembly 8; kinds by event publish
151, xlate 134, codegen 32); the other 73 declining
cases are the recorded divergences above (dgc 70,
ray_tracing_pipeline 3).

## Reference arm

2 unexpected, 2 flaky. The unexpected, both Pass where
Fail is predicted and Pass in the sim arm as well
(PASS-ON-LGPU): sparse_resources.image_block_shapes.2d.
b8g8r8g8_422_unorm.samples_1 and tessellation.tesscoord.
triangles_fractional_even_spacing_execution_mode_in_
tesc. The flaky pair is unchanged from Dec-25:
rasterization.provoking_vertex.transform_feedback
{first.line_strip,per_pipeline.triangle_strip}_with_
adjacency, expected Fail, actual Pass in both arms
(PASS-ON-LGPU); flaky entries are not baselined.
REFERENCE-FAILS 35 is unchanged from Dec-25 (the 32
renderpasses dynamic_rendering m10_feedback_loop
sample_0/sample_1 legs, info.device_extension_
dependencies, and the 2 pre-existing recorded cases);
zero reference verdict movement on the common set.

## Stage debt inside PASS-ON-LGPU

Not exactly measurable from the results: a record
carries only a per-case translated count, no per-stage
execution field, and name tokens overcount (a case can
name a stage it does not execute on LGPU). Name-token
proxy inside PASS-ON-LGPU: mesh 27,281 cases (4,587
with zero translations; mesh_shader 14,868 of them,
subgroups 4,576), task 13,197 (2,722 zero-translation),
geometry 32,130 (22 zero-translation), tess_ctrl 11,664
(0 zero-translation), tess_eval 21,851 (0
zero-translation). Against Dec-25 (mesh zero-translation
6,031, task 3,786, geometry token 30,299) the
zero-translation mesh/task subset shrank with stage
execution but remains the visible native-stage
remainder; the exact stage-debt count inside
PASS-ON-LGPU is unmeasured by this recount and remains
as enumerated at admission and in the stage-execution
record (tessellator fixed-function and gate-refused
shapes still native).

## Baselines

Clean close, so baselines are re-derived from this run
and applied: lgpu-declines.txt 3,302 -> 384 entries,
lgpu-sim-diverged.txt 488 -> 79 entries (no overlap with
the Dec-25 set), strict-groups.txt 27 -> 35 groups,
lgpu-ref-fails.txt 53 -> 55 entries (the 2 unexpected
reference results appended with their families named —
the designed override mechanism for reference results
Mesa's curation does not predict on this build; without
recording them every future gate=ref/all run would fail
on the same 2 regardless of the sim arm). Mesa curation
copies untouched. Pre-recount baselines snapshotted in
ci-recount10/snap/; derived files in ci-recount10/out/.
With these baselines the merged arms re-diff clean under
gate=all (0 unexpected, 0 unrecorded, 0 decline drift,
0 strict violations; the 2 flaky reference cases remain
flaky, not unexpected). This record + baselines are
committed and pushed (LGPU workflow rule). Queue states
unchanged by this recount (docs/queue.md Q1-Q4 already
landed/refusal-kept; the named debt above — dgc
tess_state/misc, ray_tracing_pipeline build.gpu Crash
shapes, sparse texel-buffer pair, mutable/RFI bounded
refusals — is the remaining fallback/diverged ledger,
311 + 79 cases).
