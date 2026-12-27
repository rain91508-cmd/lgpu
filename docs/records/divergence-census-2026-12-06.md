---
kind: audit
date: 2026-12-06
topic: divergence-census
queue-id: none
blocks: []
supersedes: []
---

# CTS divergence census — 2026-12-06

Basis: the run-14 recorded ledger,
`tests/cts/baselines/lgpu-sim-diverged.txt` (6,407 entries:
reference Pass, sim not-Pass; 6,141 Fail / 266 Crash), read
against `docs/LGPU_CTS_Run10_Triage.md` and the three diagnosis
notes (`runs/uninit74-analysis-2026-12-05.md`,
`runs/atomic-instability-2026-12-05.md`,
`runs/statistics-instability-2026-12-06.md`). Purpose: categorize
every recorded divergence exactly once, so a fix batch can be
built and sized before the next (expensive) CI recount.

## Two views

- **Recorded (run 14): 6,407.** The ledger as it stands.
- **Expected current: 6,074.** The statistics fix (fork `c042bc3`:
  `lp_lgpu_frag_func` counts fragment invocations per stamp,
  following the JIT increment's convention) is landed locally and
  was verified against all 333 `query_pool.statistics_query`
  entries in this ledger — every one passes on the fixed build
  (landing record: `runs/statistics-instability-2026-12-06.md`).
  Those 333 are therefore carried below as their own
  pending-retirement category **P**, and the categorization
  proper covers the remaining **6,074** (5,808 Fail / 266 Crash).
  The 333 retire from the ledger only when a recount records it.

## Counting method (machine-checkable)

Every non-comment line of `lgpu-sim-diverged.txt` was parsed as
`case,RefVerdict,SimVerdict` and assigned to exactly one category
by the first matching rule, in this order:

1. name contains `.statistics_query.` → **P**
2. name contains `.sampler.` → **1**
3. name contains `workgroup_memory_explicit_layout` → **2**
4. name contains `vertex_input` → **5**
5. SimVerdict = Crash and name contains `.descriptor_limits` → **6**
6. SimVerdict = Crash and name starts `dEQP-VK.texture.mipmap` → **10**
7. SimVerdict = Crash and name contains `cooperative_matrix` → **11**
8. name starts `dEQP-VK.texture.swizzle` → **3**
9. name starts `dEQP-VK.glsl.` → **4**
10. name contains `.image_view.` → **7**
11. name contains `cooperative_matrix` → **9**
12. name contains `zero_initialize_workgroup_memory` → **12**
13. name starts `dEQP-VK.query_pool.` → **13**
14. name starts `dEQP-VK.pipeline.` → **8**

Sum checks (asserted by the census script, run against the
ledger as recorded): categories P + 1–13 = **6,407** =
recorded total; categories 1–13 = **6,074**; Fail split
5,808 + 333 = 6,141; Crash split 266 + 0 = 266; no entry
unclassified; no Crash falls outside categories 6/10/11.
Cross-check: diverged ∩ declined = **0** (re-verified against
`lgpu-declines.txt`) — every diverged case was fully translated,
so all divergences are execution/translation correctness, never
fallback artifacts. Counts here supersede the run-10 triage
figures where they differ (the ledger moved under WS4, the f16
fix, and the bus-atomic fix between the two censuses).

## Category table

| # | Category | Count | Fail/Crash | Mechanism | Fix location | Fix shape |
|---|----------|------:|-----------|-----------|--------------|-----------|
| P | Statistics — fragment invocations never counted | 333 | 333/0 | DIAGNOSED | FS shim `lp_lgpu_fs.c` | KNOWN FIX — landed locally (fork `c042bc3`), pending recount |
| 1 | Sampler family | 2,047 | 2,047/0 | UNDIAGNOSED | TEX path / translator tex lowering | NEEDS REPRODUCTION FIRST — cannot fix blind |
| 2 | SLM explicit layout | 1,176 | 1,176/0 | PARTIALLY KNOWN | Translator `lp_lgpu_nir.c` (SLM addressing) | KNOWN FIX direction |
| 3 | Texture swizzle | 871 | 871/0 | PARTIALLY KNOWN | TEX path (component swizzle) | NEEDS DIAGNOSIS (local repro expected) |
| 4 | GLSL, matrix-led | 789 | 789/0 | PARTIALLY KNOWN | Translator `lp_lgpu_nir.c` (matrix codegen) | NEEDS DIAGNOSIS per subcluster (local) |
| 5 | Vertex input | 658 | 658/0 | PARTIALLY KNOWN | VS path (translator VS / vertex fetch) | KNOWN FIX direction |
| 6 | Descriptor-limits crashes | 252 | 0/252 | UNDIAGNOSED (narrow shape) | FS descriptor / tex-slot handling | NEEDS DIAGNOSIS (crash; local repro expected) |
| 7 | Image view (component swizzle) | 208 | 208/0 | PARTIALLY KNOWN | TEX / image path | NEEDS DIAGNOSIS (local) |
| 8 | Pipeline residue (alpha-to-one + 1) | 27 | 27/0 | UNDIAGNOSED | llvmpipe-side dynamic state / FS shim | NEEDS DIAGNOSIS |
| 9 | Cooperative matrix (Fail) | 24 | 24/0 | UNDIAGNOSED | Translator (coop-matrix lowering) | NEEDS DIAGNOSIS |
| 10 | Mipmap `image_view_min_lod` crashes | 8 | 0/8 | PARTIALLY KNOWN (WS4 residue) | TEX path (min_lod view) | NEEDS DIAGNOSIS (crash; local) |
| 11 | Cooperative matrix (Crash) | 6 | 0/6 | UNDIAGNOSED | Translator / interpreter | NEEDS DIAGNOSIS |
| 12 | Zero-init workgroup memory | 6 | 6/0 | UNDIAGNOSED (SLM-adjacent) | CS shim / translator | NEEDS DIAGNOSIS; may fall with #2 |
| 13 | Frag invocations (`query_pool.frag_invocations`) | 2 | 2/0 | PARTIALLY KNOWN (same counter as P, unverified) | FS shim | Probably already covered by P's fix; verify locally |
| | **Total (1–13)** | **6,074** | **5,808/266** | | | |
| | **Total incl. P** | **6,407** | **6,141/266** | | | |

The three largest categories (1, 2, 3) hold 4,094 entries —
67.4% of the expected-current set. Category 1 alone is 33.7%.

## Per-category detail

### P — Statistics: fragment invocations never counted (333, all Fail)

`query_pool.statistics_query.*`: `fragment_shader_invocations`
120, `host_query_reset` 120, `reset_after_copy` 81,
`multiple_queries` 12 — every one checks the fragment-invocation
statistic. DIAGNOSED in `runs/statistics-instability-2026-12-06.md`:
the gallivm JIT emits the `ps_invocations` increment into the
compiled FS; the sim's `lp_lgpu_frag_func` never incremented it,
so the counter read exactly 0 in every run. The four
`multiple_queries` cmdcopy members only *appeared* unstable —
the unwaited copy gate masked the defect nondeterministically.
Fix landed locally (fork `c042bc3`, +18 lines, one file):
per-stamp `ps_invocations += popcount(stamp_mask)` at shader
entry, the JIT's convention point-for-point; verified
numerically (fragment invocations exactly 2048 on both arms for
the control pair) and by a full local pass of all 333.
Representative:
`dEQP-VK.query_pool.statistics_query.multiple_queries.input_assembly_vertex_fragment_wait_cmdcopy`.
Status: **fixed locally, pending recount.**

### 1 — Sampler family (2,047, all Fail)

`pipeline.monolithic.sampler` 1,103 +
`pipeline.shader_object_unlinked_spirv.sampler` 944; under
`sampler`, `view_type.2d` 1,921 + `view_type.2d_unnormalized`
126. Representative (triage):
`dEQP-VK.pipeline.monolithic.sampler.view_type.2d.format.d16_unorm.address_modes.all_mode_clamp_to_border_opaque_white`.
UNDIAGNOSED: recorded Fail in every CI run, but the
representative passes on whss5 — before and after WS4, pre- and
post-f16 fix. The only cluster in the ledger with no local
reproduction. Suspects on record: CI build (clang + libstdc++)
vs local (libc++), or an environment difference in the CI
runners. **No fix can be responsibly attempted blind**: there is
no failing artifact to fix against, and any change would be
unverifiable until a full recount. The pre-fix work is
reproduction itself (see ordering).

### 2 — SLM explicit layout (1,176, all Fail)

`compute.{pipeline,shader_object_binary,shader_object_spirv}.workgroup_memory_explicit_layout`,
392 per parent; `zero.*` 864 (integer-array sources:
uint16_t/uint8_t/uint/uvec4 arrays, 216 each) + `alias.*` 312.
PARTIALLY KNOWN (triage #5, locally reproduced): explicit
std430/std140 offsets and aliasing views over workgroup memory
are not honored in the sim's SLM addressing — the
representative `…alias.u16_array_to_f64_std430` reads
0xFFFFFFFF where 0 is expected at index 0. The retired
uninit-74 were this family's f16 fringe and are gone; what
remains is the layout mechanism itself. Fix location: the
translator's SLM addressing (`lp_lgpu_nir.c`) — honor the
explicit layout (member offsets, aliased reinterpretation)
instead of a packed natural layout. KNOWN FIX direction;
the work is sized as one translator mechanism, locally
verifiable case-by-case.

### 3 — Texture swizzle (871, all Fail)

`texture.swizzle.component_mapping` 758 +
`texture.swizzle.texture_coordinate` 113. In run 10 this family
was 2,203 all-Crash (the WS4 `load_ubo` family); WS4 retired
the crashes and what remains executes but returns wrong
values. PARTIALLY KNOWN: the family is the image-view
component swizzle / texture-coordinate swizzle applied (or
not) on the sim's texture path; the Fail-mode mechanism is
uncharacterized beyond the family — no post-WS4 representative
has been traced. Representative:
`dEQP-VK.texture.swizzle.component_mapping.color.r16_sfloat_2d_npot_aaaa`.
Local reproduction expected (the family's crash
representatives reproduced locally in the triage); NEEDS
DIAGNOSIS, then a TEX-path fix (translator tex lowering /
the sim's sampler application of the view swizzle).

### 4 — GLSL, matrix-led (789, all Fail)

Subclusters: `matrix` 384 (`mul` 102, `add`/`sub` 32+32,
assign/increment/decrement forms ~130, `transpose` 14,
`determinant`/`inverse` 6+6, misc), `conversions` 267
(`matrix_to_matrix` 162, `matrix_combine` 69,
`scalar_to_matrix` 36 — matrix-flavored throughout),
`indexing` 64 (all `varying_array`), `builtin.precision` 28,
`functions.datatypes` 21, `linkage` 9, `loops` 8, `switch` 6,
`return` 2. Matrix-involved cases are 651 of 789 (82%).
PARTIALLY KNOWN (triage #8, locally reproduced): wrong
computed values, not crashes; the `matrix.mul` representative
(`dEQP-VK.glsl.matrix.mul.dynamic.highp_mat2_vec2_fragment`)
shows an image difference of 397.7 against a 0.2 threshold —
matrix codegen correctness in the translator. Uncharacterized
per subcluster beyond the representative; the non-matrix
residue (138) is uncharacterized entirely. NEEDS DIAGNOSIS
per subcluster (all local), fix in `lp_lgpu_nir.c`.

### 5 — Vertex input (658, all Fail)

`pipeline.{monolithic,fast_linked_library}.vertex_input`,
329 per parent. PARTIALLY KNOWN (triage #6, locally
reproduced): attribute fetch reads the wrong source/offset —
the representative
(`dEQP-VK.pipeline.fast_linked_library.vertex_input.legacy_vertex_attributes.single_binding.a2b10g10r10_unorm_pack32_shader_float_stride_1`)
shows repeated constant garbage across vertices instead of
per-vertex attribute data. Fix location: the VS path — how
the translator's VS consumes llvmpipe's vertex-element/fetch
description (per-element stride and binding offsets). KNOWN
FIX direction, locally verifiable.

### 6 — Descriptor-limits crashes (252, all Crash)

The entire remaining crash mass except 14 cases. Shape is
maximally narrow: **every one** of the 252 is
`pipeline.<parent>.descriptor_limits.fragment_shader.sampled_images_N`
— 36 per parent × 7 pipeline parents (monolithic,
fast_linked_library, pipeline_library, shader_object
linked/unlinked × binary/spirv), N from 3 to 65535. UNDIAGNOSED:
the run-10 triage presumed this family was part of the WS4
crash bug; it was not — it survived WS4, the f16 fix, and the
bus-atomic fix unchanged, and no representative has been
traced. What the name structure establishes: a fragment
shader declaring large sampled-image descriptor arrays
crashes the sim at execution (the cases are fully translated
— diverged ∩ declined = 0). Candidates by shape only: FS
descriptor/tex-slot handling at large descriptor counts.
NEEDS DIAGNOSIS; a crash is a deterministic artifact with a
trace, and local reproduction is expected — this is the
cheapest diagnosis in the ledger relative to its count, and
it clears 95% of the remaining Crash class.
Representative:
`dEQP-VK.pipeline.fast_linked_library.descriptor_limits.fragment_shader.sampled_images_10`
(and `_65535` at the other end of the range).

### 7 — Image view, component swizzle (208, all Fail)

`pipeline.{monolithic,shader_object_unlinked_spirv}.image_view`,
104 per parent, all `view_type.2d.format.*.component_swizzle.*`
(e.g. `…format.a4b4g4r4_unorm_pack16.component_swizzle.b_a_r_g`).
PARTIALLY KNOWN: the triage (#9) flagged this family as
sampler-adjacent — it sits in the same texture/image
execution path as categories 1 and 3 — but it has never been
separately reproduced or traced, and unlike category 1 it is
not known to be CI-only. NEEDS DIAGNOSIS (local first);
expect the work to batch with category 3's TEX-path findings.

### 8 — Pipeline residue (27, all Fail)

26 × `pipeline.<parent>.extended_dynamic_state.*.single_sample_alpha_to_one_enable`
(8 each in monolithic / fast_linked_library / pipeline_library,
2 in shader_object_unlinked_spirv) + 1 ×
`pipeline.shader_object_unlinked_spirv.image.suballocation.sampling_type.combined.view_type.2d.format.a4b4g4r4_unorm_pack16.count_1.size.13x23`.
UNDIAGNOSED. The 26 are one template: MSAA alpha-to-one under
extended dynamic state — a feature the sim's rasterizer does
not model (no MSAA in the sim path); whether the right
outcome is llvmpipe-side state handling or an FS-shim
behavior is open. The singleton is a packed-format sampling
case, TEX-adjacent. NEEDS DIAGNOSIS; small.

### 9 — Cooperative matrix, Fail (24, all Fail)

`compute.<3 parents>.cooperative_matrix.*.subgroupscope.tensorlayout5d.*.buffer.rowmajor.tensorlayout`
— 8 per parent (khr_a 3, khr_b 1, khr_r 4 type pairs).
UNDIAGNOSED: VK_KHR_cooperative_matrix tensor-layout loads
translate (not declined) but compute wrong results. Note the
asymmetry with the declines ledger, where cooperative_matrix
is a mass *decline* family (~7,039 cases): the diverged 30
(categories 9 + 11) are the slice that translated and then
mis-executed. NEEDS DIAGNOSIS in the translator's
coop-matrix lowering.

### 10 — Mipmap `image_view_min_lod` crashes (8, all Crash)

All 8 are `texture.mipmap.2d.image_view_min_lod.{base_level,min_lod}.*_integer_texel_coord`.
PARTIALLY KNOWN: the mipmap family was a WS4 crash family in
run 10 (96 cases); WS4 retired all of it except this
`image_view_min_lod` residue, which has survived every fix
since. The surviving shape — an image view carrying a
min-LOD clamp, integer texel coordinates — is distinct from
the retired family's mechanism. NEEDS DIAGNOSIS (crash;
local reproduction expected), TEX path.

### 11 — Cooperative matrix, Crash (6, all Crash)

The `khr_b` sint8/uint8 tensorlayout5d cases × 3 compute
parents. UNDIAGNOSED; same family as category 9, crash
verdict. Diagnose with 9.

### 12 — Zero-init workgroup memory (6, all Fail)

`compute.<3 parents>.zero_initialize_workgroup_memory.composites.{5,9}`.
UNDIAGNOSED. Name-adjacent to category 2 (workgroup memory
semantics in the CS path): a shader that relies on
zero-initialized workgroup memory for composite types gets
wrong results. May fall with the category-2 SLM work or be a
small CS-shim initialization item of its own; diagnose with 2.
(Note the user's standing hardware principle: uninitialized
memory is normal in hardware and initialization is the
program's obligation *where the API leaves it undefined* —
these cases test the API-guaranteed zero-initialization of
`Workgroup` memory under `VK_KHR_zero_initialize_workgroup_memory`
semantics as llvmpipe implements them, so the question is
what the reference arm guarantees, not a blanket zeroing.)

### 13 — Frag invocations (2, all Fail)

`dEQP-VK.query_pool.frag_invocations.frag_invs.{primary,primary_with_vertex_color}`.
PARTIALLY KNOWN by source inspection: these cases use
`VK_QUERY_TYPE_PIPELINE_STATISTICS` with
`FRAGMENT_SHADER_INVOCATIONS_BIT` (CTS
`vktQueryPoolFragInvocationTests.cpp`) — the same counter
category P's fix now increments. They were **not** part of
the verified 333 (a different case-name family), so their
retirement by fork `c042bc3` is highly likely but unverified.
A two-case local check settles it; do not assume it in the
recount expectations until run.

## The declines ledger (a separate debt axis)

The 146,666 PASS-VIA-FALLBACK cases (`lgpu-declines.txt`,
307,502 decline events) are not divergences: the translator
declined at least one shader and llvmpipe's native JIT ran the
case correctly. The two ledgers are disjoint (∩ = 0,
re-verified). This is the translator's *coverage* debt, where
the divergences are its *correctness* debt. By top-level
group: pipeline 91,576 cases (62%), image 29,255 (20%),
compute 9,775, glsl 8,062, texture 5,110, api 2,022, draw 795,
query_pool 57, fragment_operations 14. Texture is the
outlier in density: only 5,110 cases but 123,152 events —
40% of all decline events (`texture.filtering` alone: 2,822
cases / 27,528 events) — texture-rich shaders decline many
stages per case. The depth-4 hot spots are
`pipeline.monolithic.image` (18,300 cases),
`pipeline.{monolithic,shader_object_unlinked_spirv}.sampler`
(13,346 each), `pipeline.shader_object_unlinked_spirv.image`
(9,150), `pipeline.*.image_view` (5,514 × 2),
`image.host_image_copy` (7,200 at depth 3), and
`compute.*.cooperative_matrix` (~2,346 × 3 parents). By group
semantics — the baseline records counts only, not per-case
decline kinds, so this attribution is semantic, not measured —
the mass represents unimplemented translator breadth: image
load/store and texel operations, sampler/texture-function
richness beyond the translated subset, cooperative-matrix
lowering, host-image-copy dispatch shaders, and multisample
paths. Retiring declines grows the translated set (Grill-3's
terminal direction); it fixes no wrong answers.

Top-10 decline groups (depth-3 prefix; cases / events):

| # | Group | Cases | Events |
|---|-------|------:|-------:|
| 1 | `pipeline.monolithic` | 43,324 | 49,765 |
| 2 | `pipeline.shader_object_unlinked_spirv` | 30,838 | 33,100 |
| 3 | `image.host_image_copy` | 7,200 | 7,200 |
| 4 | `image.mutable` | 6,045 | 7,373 |
| 5 | `pipeline.fast_linked_library` | 5,952 | 12,385 |
| 6 | `image.atomic_operations` | 4,636 | 10,284 |
| 7 | `glsl.texture_functions` | 3,742 | 3,742 |
| 8 | `image.format_reinterpret` | 3,640 | 3,640 |
| 9 | `compute.pipeline` | 3,262 | 6,808 |
| 10 | `compute.shader_object_spirv` | 3,257 | 6,799 |

## Proposed fix-batch ordering (proposal, not a decision)

Metric: expected entries retired × confidence the fix is
landable and *locally verifiable* before the recount (a full
CI run is the expensive step; the batch should maximize what
is proven locally before one is spent). P is already landed.

1. **#2 SLM explicit layout (1,176).** Locally reproduced,
   mechanism partially known, fix direction known, one
   translator mechanism. The largest locally verifiable win.
2. **#6 Descriptor-limits crashes (252).** Needs diagnosis,
   but a crash is the cheapest diagnosis there is (a trace,
   one case template × 7 parents), and it clears 95% of the
   remaining Crash class.
3. **#5 Vertex input (658).** Locally reproduced with a
   concrete symptom (wrong fetch source/offset); fix in the
   VS fetch path.
4. **#4 GLSL matrix + conversions (651 of 789).** Locally
   reproduced; representative characterized; per-subcluster
   characterization is local work. The 138-case non-matrix
   residue rides along opportunistically.
5. **#3 Texture swizzle (871).** Larger than 3–4 but its
   Fail-mode mechanism is uncharacterized; first step is a
   local representative trace. Placed after the
   better-characterized items despite its size.
6. **#7 Image view (208).** Batch with #3 — same TEX/image
   path, likely shared findings.
7. **Residue batch (73: #9 + #11 coop-matrix 30, #8
   alpha-to-one + singleton 27, #10 mipmap crashes 8, #12
   zero-init 6).** Diagnose opportunistically alongside the
   items they adjoin (#12 with #2, #10/#11 with the crash and
   translator work). #13 (2 cases) is a verification, not a
   fix — run it any time; if it passes, 2 more retire free.
8. **#1 Sampler (2,047) — REPRODUCTION PROGRAM FIRST; DO NOT
   FIX BLIND.** There is no local failure to fix against.
   Step 1: build the fork with the CI toolchain (clang +
   libstdc++) on whss5 and rerun the representative plus a
   sample — a concrete, CI-free test of the standing
   toolchain hypothesis. Step 2, only if step 1 fails: a
   targeted single-shard CI run against the CI-built ICD
   (a fraction of a full run's cost) to capture a failing
   artifact. Mechanism work starts only after a reproduction
   exists. It is the largest single prize in the ledger
   (33.7%) and the only category where a blind fix would be
   irresponsible.

If items 1–7 land and verify locally, the batch retires up
to 4,027 of the 6,074 expected-current entries (66%) before
the recount is spent; the recount then also confirms P's 333
and, if the sampler reproduction succeeds in time, whatever
it unlocks.
