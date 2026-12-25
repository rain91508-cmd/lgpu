# Admit mechanism tranche — shader_object, robustness, subgroups, reconvergence (2026-12-25)

User ruling 2026-12-24/25: admit the mechanism tranches
(scope census 2026-12-24, tranches 6, 5, 8) and census the
debt before fixing family by family. Admission landed as
lgpu fb1a485 (groups.txt +4 prefixes, pushed per the
2026-12-24 push-on-commit rule; no CI dispatched). This
record is the admission + census phase; per-family fix
sections are placeholders at the end. Mesa lgpu-sim
922ab36, installed build mesa-lgpu-build/prefix
(libvulkan_lvp.so 2026-12-25 10:52 +0800), no mesa change
in this phase. Work dir /Local/chenpeng/admit-mechanism/
(RESUME.md, make_sample.py, sample-design.json, analyze.py,
census*.py, exact lists, runs/).

Headline: 394,099 cases admitted. Census verdict vs the
scope census expectation (mechanism debt in all three
tranches): shader_object carries NO debt in sample
(0 declines, 0 diverged in 4,438 incl. the whole
non-rendering population) — its mass is lavapipe format
NotSupported. Robustness, subgroups and reconvergence
carry exact-censused debt: diverged 3,603 + 580 + 922,
fallback 2,624 + 2,029 + 1. Estimated admitted split:
PASS-ON-LGPU ~141,516, PASS-VIA-FALLBACK 4,654,
DIVERGED ~5,105, UNSUPPORTED-FEATURE ~242,824 (exact
where stated below; shader_object rendering and the
robustness remainder are stratified estimates).

## Admission

Prefixes admitted: shader_object (242,382), robustness
(96,843), subgroups (48,621), reconvergence (6,253);
total 394,099. New groups are NOT strict:
baselines/strict-groups.txt keeps its 9 entries; a group
joins strict only when a recount proves it at zero
declines.

Accounting arithmetic, verified with gen_caselists.py
against the recount-8 mustpass list: tranche before skips
2,297,136 -> 2,691,235; skipped-by-curation 35 -> 35
(0 of the 394,099 match mesa-lvp-skips.txt or
lgpu-skips.txt; 0 match mesa-lvp-fails.txt either);
executed tranche 2,691,200; NOT-IN-SCOPE-YET
950,416 -> 556,317.

## Sample design (anti-aliasing)

Stratified both-arm sample of 11,192 cases (ref
LGPU_REF_SFU=1 sim OFF; sim mesa 922ab36; jobs 8, chunk
50, chunk/case timeouts 600/300 vs CI 3600/900; run list
hash-shuffled so crash/slow families do not concentrate
in sorted chunks). Ref 11,192/11,192 in 89 s; sim
11,192/11,192 in 279 s; none missing, no timeouts.

Design, against the descriptor_buffer stride-aliasing
lesson (systematic stride within one component aliased
kind x subfamily x stage periodicity): NO systematic
stride anywhere. Cells are the full cross of each
family periodic name components; selection within a cell
is by SHA-256(name) order, which is independent of every
name periodicity. Coverage supplements then guarantee
every value of every component position appears (verified
mechanically: zero missing component values in
shader_object, robustness, reconvergence; subgroups leaf
names are near-unique — 34,340 distinct leaves — so
coverage there is by cell + leaf op token (>=4 each) +
leaf-with-population>=6 (>=1) + type-class token).

- shader_object n=4,438: non-rendering whole (1,696,
  exact), rendering.output_array whole (14, exact),
  rendering cells = attachment count x extra-attachment x
  extra-output x state(none/dynamic/static) x
  same/random formats x before/after x gl_frag_write
  (552 cells x 4 = 2,208), format coverage >=2 per
  comp10 format value (763 formats, +520).
- robustness n=4,736: small subfamilies whole (2,208,
  exact: buffer_access, descriptor_heap_buffer_access,
  pipeline_robustness_buffer_access, vertex_access,
  bind_index_buffer2, index_access,
  robustness1_vertex_access, non_robust_buffer_access),
  main cells = subfamily x descriptor kind x stage x
  null/img/len shape (129 cells, min 12, ~2% of large
  cells = 2,518), component-value coverage (+10).
- subgroups n=1,733: cells = family x execution
  (compute/graphics/framebuffer/mesh/ray_tracing/...) x
  leaf stage suffix x required-subgroup-size class
  (215 cells, min 8), op/leaf/type-class coverage.
- reconvergence n=285: cells = family x nesting
  (min 16; oddballs whole by cap).

Sample results (pairs ref/sim; decl = sim cases with
>=1 decline, all kind xlate, zero publish declines):

| group | pop | n | PASS-ON | FALLBACK | DIVERGED | UNSUP | decl cases/ev |
|---|---:|---:|---:|---:|---:|---:|---:|
| shader_object | 242,382 | 4,438 | 2,554 | 0 | 0 | 1,884 | 0/0 |
| robustness | 96,843 | 4,736 | 3,710 | 49 | 80 Fail | 897 | 49/49 |
| subgroups | 48,621 | 1,733 | 330 | 140 | 28 Fail + 1 Crash | 1,234 | 140/615 |
| reconvergence | 6,253 | 285 | 43 | 1 | 31 NS + 14 Fail + 4 Crash | 192 | 1/1 |

No reference Fails in sample. Diagnosis: 40
representative diverged/fallback cases re-run
LGPU_DEBUG=1, chunk 1 (runs/diag/): robustness r64
fallback = "image store format outside subset"
(lp_lgpu_nir.c:6236); subgroups scan/vote fallback =
"intrinsic outside S2 subset" (lp_lgpu_nir.c:8268, no
inclusive/exclusive-scan or vote case in the translator);
one reconvergence maximal case shows a CS interpreter
fault and a CTS NotSupported ("Storage buffer size
larger than device limits", vktReconvergenceTests.cpp:
5229) where the ref arm Passes.

## Exact census runs

Debt shapes from the sample were then run WHOLE, both
arms (union 73,979 cases, hash-shuffled, jobs 10, chunk
50, timeouts 600/300; ref 473 s, sim 2,484 s, none
missing; plus a 1,414-case vert-floatvec remainder run):
subgroups whole (48,621), reconvergence whole (6,253),
robustness shapes r64 image/texel (9,408), null-image
samples_4 (5,280), sampled-image null samples_1 (3,696),
vert rg32f/rgba32f buffer+vertex-fetch (1,143+419) and
vert floatvec rest (1,414). Sample debt coverage by
these shapes: subgroups 29/29 diverged + 140/140
fallback, reconvergence 49/49 + 1/1, robustness 49/49
fallback and 78/80 diverged (the 2 outside were the
vert floatvec texel shape, added as the remainder run).
All 170 exact-run Crashes note "no verdict in isolated
re-run (process died)" — deterministic process death,
not bounded timeouts.

## Census per family

### shader_object (242,382) — no debt found

Non-rendering exact (1,696): PASS-ON 1,632, UNSUP 64
(misc 682/62, binary 437, binding 273, link 161,
tessellation 36, create 22, pipeline_interaction 18,
api 3/2). rendering.output_array exact 14/14 PASS-ON.
Rendering (240,672): sampled 2,728 across all 552 cells
and all 763 formats, PASS-ON 908, UNSUP 1,820, declines
0, diverged 0 — every ref-Pass case executed on LGPU,
including attachment counts 4/8, extra attachments and
extra outputs (the DATA1+ decline feared from
lp_lgpu_fs.c:614 does not trigger: these shaders do not
store DATA1+). Cell-stratified estimate: PASS-ON
~74,076 (se ~1,985), UNSUP ~166,596. The UNSUP mass is
format support: scaled formats are uniformly
NotSupported, color_attachment_count_8 with any extra
attachment is uniformly NotSupported in sample (478/478),
count_8 alone passes only 39/548 sampled. Family total
estimate: PASS-ON ~75,722, UNSUP ~166,660, FALLBACK 0,
DIVERGED 0 (sample-bounded: 0 debt in 4,438 cases
covering every cell and format; a debt shape rarer than
~1/1,000 of ref-Pass rendering cases could hide).
Census expectation was class B (unlinked linking +
attachment surface mechanism); measured: linking and
attachment surface already carried, yield is
format-bound. Strict candidate on recount proof.

Stage debt inside PASS-ON: tessellation 36 exact
(translated events 36 — sibling stages translate,
tessellation stages native), mesh/task name segments
5/3 in the whole population. Small.

### robustness (96,843) — diverged 3,603 exact, fallback 2,624 exact

Small subfamilies exact (2,208): PASS-ON 2,196, UNSUP
12 (vertex_access), zero debt — buffer_access and
descriptor_heap_buffer_access robust bounds already
carried. Main population (94,635) debt shapes, exact:

1. **Null-descriptor multisample image** (storage_image
   + sampled_image, null_descriptor, samples_4; pop
   5,280): DIVERGED Fail 2,880, UNSUP 2,400, PASS 0.
   Sampled-image null samples_1 (pop 3,696) adds
   DIVERGED Fail 216 (PASS-ON 1,800, UNSUP 1,680);
   storage-image null samples_1 passes in sample.
   Mechanism hypothesis: null-image publication
   (lp_lgpu_tex.c:2045 lp_lgpu_publish_null_img_entry,
   zero dims/levels) does not carry the multisample /
   sampled-image null semantics the translated shader
   reads. Largest single diverged shape in the tranche.
2. **r64i/r64ui storage image + storage texel buffer**
   (pop 9,408): FALLBACK 2,624, PASS-ON 2,624, UNSUP
   4,160; every fallback case declines exactly once,
   kind xlate, "image store format outside subset"
   (lp_lgpu_nir.c:6236). 64-bit image store admission.
3. **Vertex-stage rg32f/rgba32f** buffer / texel /
   vertex-attribute-fetch shapes (exact union remainder):
   DIVERGED 507 (vert floatvec buffer+fetch 477 incl.
   12 Crash, vert floatvec texel rest 30 Fail). Other
   formats and stages pass; float-vec vertex robust
   access only. Mechanism not yet isolated (bounds
   machinery lp_lgpu_nir.c:5350-5575 is the suspect
   area; diagnosis is fix-phase work).

Remainder of main (74,116 after exact shapes):
cell-stratified estimate PASS-ON ~47,435, UNSUP
~26,681, diverged 0 in 2,088 sampled remainder cases
(bounded, not exact). Note comp_compute/rgen_compute
stage shapes (31,224 pop) and 64b_indexing (360) are
uniformly UNSUP in sample (800/800, 14/14) — lavapipe
capability, inside the UNSUP estimate. Family total:
PASS-ON ~56,348, FALLBACK 2,624 exact, DIVERGED 3,603
exact (+ bounded remainder), UNSUP ~34,268.

Stage debt inside PASS-ON: rgen segment 15,558 pop;
sampled rgen PASS-ON 347 cases carry exactly 1
translated event each (sibling stage translated, raygen
native). Robustness semantics in the raygen stage itself
are unexecuted on LGPU; no crash shape observed (the
GPU-form descriptor data the native raygen reads did not
fault in sample or exact shapes).

### subgroups (48,621) — exact whole-population census

PASS-ON 8,916, FALLBACK 2,029, DIVERGED 580 (536 Fail +
44 Crash), UNSUP 37,096. Ref Pass 11,525. The UNSUP
mass is lavapipe subgroup support: partitioned 12,087
all UNSUP, framebuffer execution 15,576/15,585 UNSUP
(vertex/geometry/tess_eval stage subgroup ops),
ray_tracing 1,426 all UNSUP, required subgroup size
other than 8 uniformly UNSUP in sample. Census
expectation class B confirmed but the supported surface
is far smaller than the group: only 11,525 cases are in
the target set at all.

Debt shapes exact:
1. **Scan + vote fallback 2,029** (decline events
   9,959, all xlate "intrinsic outside S2 subset"):
   arithmetic inclusive/exclusive scan 1,752
   (compute 1,168 + graphics 584), vote 208
   (subgroupallequal 192 of the fallback leaf ops),
   clustered scan 48, size_control 12, builtin_var 8,
   multiple_dispatches 1. Translator has reduce
   (lp_lgpu_nir.c:6748, case at :8010), ballot, elect,
   shuffle family; inclusive/exclusive scan and
   all/any/allequal vote have no case.
2. **Reduce/broadcast diverged 580**: clustered compute
   240, arithmetic compute 240 (mul 80, min 72, and 64,
   max 24 across both; vec3/u64/i8/i16 type shapes in
   sample), ballot_broadcast 67 (graphics 52, compute
   12, ext 3; broadcastfirst 56), shuffle Crash 24,
   uniform_descriptor_indexing 9/9 Fail exact. Translated
   but wrong (Fail) or process death (Crash 44) —
   correctness, not admission.

Stage debt inside PASS-ON is the largest in the tranche:
mesh execution PASS-ON 4,540 of 8,916 (mesh/task stages
native, zero declines; translated events 1,487 are
sibling stages). PASS-ON here does not prove subgroup
ops executed on LGPU for the mesh half.

### reconvergence (6,253) — exact whole-population census

PASS-ON 530, FALLBACK 1, DIVERGED 922 (633
NotSupported + 175 Fail + 114 Crash), UNSUP 4,800.
The four uniform-control-flow families (4,800) are
uniformly UNSUP — lavapipe does not expose the feature;
outside the target set. Maximal reconvergence (1,449,
all ref Pass) is the debt: PASS-ON 518 of 1,440 nesting
cases (nesting2 176/400, nesting3 159/400, nesting4
126/400, nesting5 40/160, nesting6 17/80), diverged
922. Demote/terminate oddballs pass (9/9 + 3/4).
Mechanism hypothesis: two stacked causes — sim-side
NotSupported 633 with the CTS storage-buffer-limit
message (device limit at lvp_device.c:998
maxStorageBufferRange; required size scales with
subgroup/workgroup parameters the sim path reports
differently) and genuine reconvergence semantics
(Fail 175 + Crash 114, interpreter fault seen in diag).
Diagnosis must split these before pricing; the NS leg
may be one limit/reporting fix worth 633.

## Defect-8 check

No sample or exact shape shows host-pointer publication:
publish declines 0 in 11,192 sampled + 73,979 exact +
1,414 remainder cases (all declines kind xlate), no
publish-fault signatures in diag logs (published GPU
addresses are GPU-form; host addresses appear only in
LGPU_DEBUG host-side log lines, not shader-visible).
Native-stage PASS-ON shapes (subgroups mesh 4,540,
robustness rgen, shader_object tessellation 36) are
stage debt, enumerated above; none crashed on a
GPU-form address in census runs. The 170 exact-run
Crashes are translated-path process deaths
(subgroups 44, reconvergence 114, robustness vert 12),
to be diagnosed in fix phase — flagged here because a
native stage dereferencing a GPU-form BDA is the
defect-8 crash shape and must be excluded per family.

## Expected recount consequence (estimate)

Admitted estimate PASS-ON ~141,516, FALLBACK 4,654,
DIVERGED ~5,105, UNSUP ~242,824, SKIPPED +0,
NIS -394,099 -> 556,317. Against the small-families
expected recount (PASS-ON ~1,115,599, fallback ~2,373,
diverged ~4,228): PASS-ON ~1,257,115, fallback ~7,027,
diverged ~9,333. Baseline consequence as tranche 1:
gate=all fails on the recount by design (unrecorded
divergences/declines in the new groups); strict groups
unaffected. shader_object is the strict candidate if
the recount confirms zero declines.

## Recommended fix order (cases per effort)

1. Robustness null-image samples_4 + sampled null
   (diverged 3,096): one publication mechanism, largest
   diverged count.
2. Robustness r64 image/texel store (fallback 2,624):
   one translator format admission.
3. Subgroups scan + vote (fallback 2,029): scan/vote
   intrinsics beside existing reduce/ballot.
4. Reconvergence maximal diagnosis, then fix
   (diverged 922; NS leg 633 may be a single
   limit/reporting fix).
5. Subgroups reduce/broadcast correctness
   (diverged 580).
6. Robustness vert floatvec (diverged 507): diagnosis
   first, mechanism unisolated.
shader_object: no fix; recount proof for strict.

## Local vs deferred

Local: admission arithmetic, 11,192-case stratified
sample both arms, 73,979 + 1,414 exact-shape cases both
arms (subgroups and reconvergence whole-population),
40-case LGPU_DEBUG diagnosis. Estimates, not exact:
shader_object rendering PASS/UNSUP split (se ~1,985)
and zero-debt bound, robustness remainder split and
zero-diverged bound. Deferred to the CI recount: every
full-set headline, baseline re-derivation,
shader_object strict eligibility, and the PASS-ON
stage-debt retirement (mesh/task/raygen/tessellation
stages), which admission enumerates but does not fix.

## Fix sections (placeholders, family by family)

### Fix: robustness null-image publication — TBD
### Fix: robustness r64 image/texel store — TBD
### Fix: subgroups scan + vote — TBD
### Fix: reconvergence maximal — TBD
### Fix: subgroups reduce/broadcast correctness — TBD
### Fix: robustness vert floatvec — TBD
