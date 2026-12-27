---
kind: landing
date: 2026-12-24
topic: admit-tranche1
queue-id: none
blocks: []
supersedes: []
---

# Admit tranche 1 — admission-only groups (2026-12-24)

User ruling 2026-12-24: admit the admission-only tranches first
(scope census 2026-12-24, tranches 1,2,3,4,7,13). This landing
adds 19 group prefixes to `tests/cts/groups.txt` (508,707
mustpass cases), verified by a stratified local sample of both
arms. No mesa change. No push, no CI dispatch: push + recount
is a separate word. Work dir `/Local/chenpeng/admit-tranche1/`
(RESUME.md, sample design, run results, analysis).

## Prefixes admitted

synchronization (64,871), synchronization2 (81,616),
renderpasses (79,748), binding_model (146,920),
spirv_assembly (68,563), ssbo (12,225), ubo (13,240),
memory (6,279), memory_model (17,300),
descriptor_indexing (110), rasterization (15,079),
clipping (308), depth (8), multiview (694),
dynamic_state (671), conditional_rendering (1,030),
imageless_framebuffer (6), info (21), device_group (18).
Total 508,707. (Census tranche sums were approximate:
tranche 7 exact 49,154, tranche 13 exact 17,835.)

New groups are NOT strict: `baselines/strict-groups.txt`
keeps its 9 entries (header comment corrected to say so);
a group joins strict only when a recount proves it at zero
declines.

Accounting arithmetic, verified with gen_caselists.py against
the recount-8 mustpass list: tranche before skips
1,788,429 -> 2,297,136; skipped-by-curation 25 -> 35
(10 admitted cases match mesa-lvp-skips: synchronization2 7,
memory 2, rasterization 1); executed tranche 2,297,101;
NOT-IN-SCOPE-YET 1,459,123 -> 950,416.

## Local sample (risk bound, not proof)

Per the user's amendment, full-set judgment is the CI
recount's. Local verification: stratified sample of 6,980
cases, both arms (ref LGPU_REF_SFU=1 sim OFF; sim mesa
01302de installed build). Per-group
n = min(N, max(60, round(3.2*sqrt(N)))) (small groups whole:
descriptor_indexing, depth, imageless_framebuffer, info,
device_group), stratified by third name component
proportionally, systematic stride within subfamily. One
sampled case matching mesa-lvp-skips was removed (the
recount will not execute it).

Execution notes, stated exactly: ref arm 6,980/6,980 in
~100 s. Sim arm: sorted chunks concentrated crash/slow
families; chunk processes died on binding_model RT shapes
and memory_model shapes and were retried per case by
run_arm.py as designed; descriptor_indexing in-loop cases
run minutes each on the interpreter (one case,
storage_buffer_after_bind_in_loop, exceeded 5 min CPU;
chunk-0014 was stopped after 71/100 cases and the 1,080
un-emitted cases re-run shuffled with chunk-timeout 300 /
case-timeout 240, vs CI's 3600/900). One sampled case
(descriptor_indexing.storage_buffer_in_loop_lifetime)
ledgers Crash in the sample on that bounded timeout; it is
not a proven divergence. Final sample: 6,980 ref + 6,980
sim records, none missing.

## Sample results per group

Pairs are (ref, sim). Decl = sim cases with >=1 decline.

| group | pop | n | Pass/Pass | NS/NS | Pass/Crash | Pass/Fail | decl cases | fallback |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| binding_model | 146,920 | 1,227 | 921 | 186 | 85 | 35 | 112 | 71 |
| synchronization2 | 81,616 | 914 | 307 | 606 | 0 | 1 | 49 | 49 |
| renderpasses | 79,748 | 904 | 503 | 400 | 0 | 0 | 0 | 0 |
| spirv_assembly | 68,563 | 838 | 570 | 266 | 0 | 2 | 9 | 9 |
| synchronization | 64,871 | 815 | 242 | 571 | 0 | 2 | 48 | 48 |
| memory_model | 17,300 | 421 | 109 | 304 | 8 | 0 | 0 | 0 |
| rasterization | 15,079 | 393 | 183 | 210 | 0 | 0 | 2 | 2 |
| ubo | 13,240 | 368 | 273 | 92 | 0 | 3 | 0 | 0 |
| ssbo | 12,225 | 354 | 352 | 2 | 0 | 0 | 0 | 0 |
| memory | 6,279 | 253 | 231 | 22 | 0 | 0 | 0 | 0 |
| descriptor_indexing | 110 | 110 | 109 | 0 | 1 | 0 | 95 | 95 |
| conditional_rendering | 1,030 | 103 | 54 | 49 | 0 | 0 | 0 | 0 |
| multiview | 694 | 84 | 84 | 0 | 0 | 0 | 0 | 0 |
| dynamic_state | 671 | 83 | 71 | 12 | 0 | 0 | 0 | 0 |
| clipping | 308 | 60 | 60 | 0 | 0 | 0 | 0 | 0 |
| info | 21 | 21 | 19 | 1 | 0 | 0 | 0 | 0 |
| device_group | 18 | 18 | 6 | 12 | 0 | 0 | 0 | 0 |
| depth | 8 | 8 | 0 | 8 | 0 | 0 | 0 | 0 |
| imageless_framebuffer | 6 | 6 | 6 | 0 | 0 | 0 | 0 | 0 |

Plus 2 reference Fails in sample (info.
device_extension_dependencies;
renderpasses.dynamic_rendering feedback-loop shape), sim
agreeing Fail on both.

Clean in sample (zero divergences, zero declines):
renderpasses, ssbo, memory, conditional_rendering,
multiview, dynamic_state, clipping, info, device_group,
depth, imageless_framebuffer.

## Extrapolated recount consequence (estimate)

Stratified-weight extrapolation over the 508,707 (the 10
skip-matching cases sit inside these weights; ~10 of the
estimate ledgers SKIPPED-BY-CURATION instead):

| class | admitted estimate | headline after recount |
|---|---:|---:|
| PASS-ON-LGPU | +272,687 | ~1,089,493 |
| PASS-VIA-FALLBACK | +17,492 | ~17,492 |
| DIVERGED | +15,036 | ~15,216 |
| UNSUPPORTED-FEATURE | +203,402 | ~1,174,818 |
| REFERENCE-FAILS | +89 | ~91 |
| SKIPPED-BY-CURATION | +10 | 35 |
| NOT-IN-SCOPE-YET | -508,707 | 950,416 |

The reference arm's Pass share of the admitted set
(ceiling increment) estimates at ~305,215, putting
lavapipe's measured Pass total at ~1,122,201. Decline
events estimate ~33,392. These are sample estimates with
sampling error concentrated in binding_model subfamilies;
the recount measures the exact numbers.

Baseline consequence, stated plainly: gate=all at the
current baselines will fail on the recount (unrecorded
divergences and decline drift in the new groups). That is
the admission working as designed — the recount re-derives
baselines (diverged 180 -> ~15.2k, declines 0 -> ~17.5k
cases) if the run closes clean as a measurement, and the
new debt is then enumerated in the ledger. Strict groups
are unaffected: declines in non-strict groups are drift,
not strict violations.

## Mechanism surprises — named, priced leftovers

The census claim (host-state/API surface, no new shader
mechanism) holds for 11 of 19 groups in sample. It does
not hold for binding_model, synchronization{,2},
memory_model, descriptor_indexing, and small families in
spirv_assembly / ubo / rasterization. Diagnosis: 60
representative cases re-run with LGPU_DEBUG=1 for decline
reasons and crash signatures (work dir runs/diag/). No
family was small enough to fix inside this landing; each
is a priced leftover below. Extrapolated counts are
stratified estimates.

1. **binding_model.mutable_descriptor** (pop 14,310;
   sample 51 diverged of 120 sampled in subfamily;
   extrapolated diverged ~6,081, fallback ~358). Fail and
   Crash shapes; CS memory faults at wild GPU addresses
   (e.g. load 0xf5ab9000) and handle-chain declines.
   Mechanism: mutable descriptor type switching is not
   carried by descriptor publication / handle typing.
   Price: medium — publication + translator handle typing
   for type-mutable descriptors.
2. **binding_model.descriptor_buffer** (pop 5,432;
   extrapolated diverged ~3,621 Crash). Sparse
   binding/residency buffer shapes, many with RT stages
   (chit/sect/call/miss/tesc). Mechanism: descriptor-
   buffer addressing carriage, overlapping the sparse
   capability decision. Price: medium-large.
3. **binding_model.descriptorset_random** (pop 35,148;
   extrapolated diverged ~3,467, fallback ~7,771 — the
   largest fallback family). Two mechanisms: (a) dynamic
   descriptor indexing declines, reason "image/tex handle
   chain does not bottom out at a constant-buffer base";
   (b) RT-stage shapes (chit/ahit/miss/sect/call) Crash
   in mixed execution — native RT shader aborts with
   "Unsupported intrinsic: @rq_initialize" while sibling
   stages translate. Price: (a) translator handle-chain
   mechanism for dynamically indexed descriptor arrays,
   shared with descriptor_indexing; (b) RT mixed-
   execution, belongs to the ray-tracing tranche.
4. **binding_model.buffer_device_address** (pop 4,716;
   extrapolated diverged ~726 Crash, all .vert in sample).
   VS translated, process dies: BDA pointer conversion
   shapes in the vertex stage. Price: small-medium,
   VS BDA carriage diagnosis first.
5. **binding_model.descriptor_heap** (pop 431;
   extrapolated diverged ~216, fallback ~216). Heap
   indexing declines/crashes. Price: small-medium,
   shares handle-chain mechanism with 3(a).
6. **memory_model** (extrapolated diverged ~329 Crash):
   message_passing/write_after_read physbuffer-guard
   .vert shapes; CS memory fault load at GPU 0x0 seen in
   chunk logs. Price: small-medium diagnosis.
7. **synchronization{,2} VS image ops** (extrapolated
   fallback ~8,256, decline events ~13.5k): decline
   reason "VS: image op outside FS/CS subset" —
   read/write_image_vertex shapes decline the VS and run
   native. Mechanism: image load/store admission in VS
   (tex service at VS). Price: medium. Two
   synchronization.implicit and one synchronization2.
   cross_instance sample Fails passed on diagnostic
   re-run — flake-class, recount reprobes.
8. **descriptor_indexing** (110 whole-group sample: 95
   fallback, 14 PASS-ON-LGPU, 1 bounded-timeout Crash):
   handle-chain declines as 3(a), plus interpreter
   performance: in-loop cases run minutes each. At CI
   shard scale (round-robin, ~5-6 cases/shard) this is
   shard-time cost, named for the recount. Price: shares
   3(a); performance separate.
9. **spirv_assembly** (extrapolated diverged ~164,
   fallback ~737): i64/u64 fragment ops (div,
   sgreaterthanequal) and 16-bit storage decline; f16->u64
   convert declines ("alu op outside S2 subset"); compute
   shader derivatives Fail. One sample Fail
   (type.vec3.i8.sign_comp) passed on re-run — flake-class.
   Price: small per-op translator admissions.
10. **ubo i8vec** (pop 396 i8vec cases; extrapolated
    diverged ~109): FS memory fault load at GPU 0x0/0x1,
    deterministic. 8-bit UBO addressing. Smallest family;
    candidate first fix. Price: small.
11. **rasterization stipple** (extrapolated fallback ~54):
    variant_cbuf_samples gate declines on
    primitives_multisample dynamic_stipple. Price: small
    gate/variant question.

## Stage debt inside the admitted groups

PASS-ON-LGPU does not prove every stage ran on LGPU
(census finding), and admission enlarges that debt:
39,910 admitted cases carry a stage name segment
(binding_model geometry/tess_ctrl/tess_eval 11,576 each,
mesh 2,590, task 2,589; spirv_assembly mesh/task 147
each). In sample, all 709 binding_model.shader_access
cases ledger PASS-ON-LGPU, 281 of them with a
tess_eval/geometry/tess_ctrl segment — native stage
shaders, zero declines. The stage tranches retire this;
admission enumerates it here so the PASS-ON-LGPU headline
is not read as stage coverage.

## Local vs deferred

Local: sample design and both-arm execution above,
gen_caselists arithmetic, mechanism diagnosis on 60
representative cases. Deferred to the CI recount: every
full-set number (class totals, diverged/decline
enumeration, baseline re-derivation), the flake-class
reprobes, descriptor_indexing timing at shard scale, and
strict-group eligibility of the new groups (none is
close: binding_model, synchronization{,2},
descriptor_indexing, spirv_assembly, rasterization all
decline in sample; the clean-in-sample groups become
strict candidates only on recount proof).
