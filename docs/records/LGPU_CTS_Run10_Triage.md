---
kind: audit
date: 2026-12-01
topic: lgpu-cts-run10-triage
queue-id: none
blocks: []
supersedes: []
---

# CTS Phase 1 — Run 10 divergence triage

Run: CI run 10 (2026-12-05,
https://github.com/rain91508-cmd/lgpu/actions/runs/47447177381).
Ledger: 10,376 diverged cases (reference arm Pass, sim arm not-Pass:
5,788 Crash / 4,588 Fail), recorded as-run in
`tests/cts/baselines/lgpu-sim-diverged.txt` (see
`tests/cts/runs/ci-run-10-2026-12-05.md`).

Method: clusters by case-name structure over
`diverged-sim-verdicts.txt`, cross-checked against the decline
baseline — **diverged ∩ declined = 0**: every diverged case was fully
translated, so all divergences are execution/translation
correctness, never fallback artifacts. Spot-checks: one
representative per top cluster, sim arm, chunk-size 1, `LGPU_ACCT`
on. 12 of 13 representatives reproduced their CI verdict locally;
the exception is the sampler representative (see cluster 6).

## The crash family is one bug (fixed: WS4)

All 8 Crash representatives spot-checked — spanning texture.swizzle,
texture.filtering, texture.compressed, texture.mipmap, glsl
conversions/swizzles/loops, and pipeline.monolithic.dynamic_offset —
died the same way: immediately after the `LGPU-ACCT translated`
line, at first execution of the translated program. Root cause
(found by instruction trace + IR dump, fork commit `69d5e73`):

The translator's `cs_buffer_addr` treated every `load_ubo` source
as a 32-bit buffer index into the param block. llvmpipe's Vulkan
lowering also emits a 64-bit address form — src0 is the address of
an `lp_buffer_descriptor` in descriptor-set memory (the def of
`load_const_buf_base_addr_lvp` plus the binding offset). Treating
that pointer as an index emitted a second param-qword load through
the pointer value, `param_qword(base_qw + descriptor_VA)`, a wild
address that segfaulted the interpreter's load path. The fix
discriminates on source bit size, mirroring `cs_ssbo_base` in the
same file (32-bit = index form, incl. push constants at index 0;
64-bit = descriptor deref). Post-fix, all 8 crash representatives
pass, as do all 40 diverged `texture.filtering.2d.formats` cases.
The clusters below marked *(WS4)* are expected to be wholly or
mostly retired by this fix; the next CI run recounts them.

## Ranked clusters

| # | Cluster | Count | Sim mix | Mechanism (evidence) |
|---|---------|------:|---------|----------------------|
| 1 | `glsl.*` | 2,345 | 2,071 C / 274 F | Crash share = WS4 *(WS4)*: conversions (415 C), swizzles (206 C), loops (168 C) representatives all pass post-fix. Fail residue separate — see #8. Subclusters: matrix 612 (414 C/198 F), conversions 415, indexing 272 (240 C/32 F), swizzles 206, loops 168, functions 123, precise 111, constants 76, invariance 68. |
| 2 | `texture.swizzle` | 2,203 | all Crash | *(WS4)* — component_mapping 1,653 + texture_coordinate 550. Representative crashed post-translation pre-fix, passes post-fix. These shaders read their UBO through the address form like the filtering tests. |
| 3 | `pipeline.monolithic` (non-sampler/input) | ~314 | 216 C / 79 F / 19 other | `dynamic_offset` 114 C *(WS4)* — CS representative passes post-fix (same helper, CS call site). `descriptor_limits` 102 C — crash, not spot-checked, presumed WS4 family. |
| 4 | Sampler family (`pipeline.monolithic.sampler` 991 + `pipeline.shader_object_unlinked_spirv.sampler` 944) | 1,935 | all Fail | **Unresolved — not locally reproduced.** Representative (`monolithic.sampler.view_type.2d.format.d16_unorm.address_modes.all_mode_clamp_to_border_opaque_white`) was recorded Fail in CI but Passes on whss5, before and after the WS4 fix. CI build (clang + libstdc++) vs local (libc++) or flakiness; needs a CI-side reproduction before any mechanism work. |
| 5 | `compute.*.workgroup_memory_explicit_layout` | 1,200 | all Fail | SLM explicit-layout mapping/aliasing not honored: representative (`alias.u16_array_to_f64_std430`) reads 0xFFFFFFFF where 0 is expected at index 0. Independent of WS4 (still fails post-fix). Split: shader_object_spirv 411, pipeline 403, shader_object_binary 386. |
| 6 | `vertex_input` family (`monolithic` 316 + `fast_linked_library` 306) | 622 | all Fail | Attribute fetch reads the wrong source/offset: representative shows repeated constant garbage values across vertices instead of the per-vertex attribute data. Independent of WS4. |
| 7 | `texture.filtering` | 450 | all Crash | *(WS4)* — `.2d` 411. Verified post-fix: all 40 diverged `.2d.formats` cases pass. |
| 8 | `glsl` Fail residue (matrix first) | 274 | all Fail | Wrong computed values, not crashes: `glsl.matrix.mul.dynamic.highp_mat2_vec2_fragment` representative image mismatch (difference 397.7 vs threshold 0.2). Matrix codegen correctness; uncharacterized beyond the representative. |
| 9 | `pipeline.shader_object_unlinked_spirv` (non-sampler) | ~179 | 72 C / ~107 F | `image_view` 104 F (sampler-adjacent, cf. #4); crash tail presumed *(WS4)*. |
| 10 | `pipeline.fast_linked_library` (non-vertex_input) | ~80 | 19 C / ~61 F | Crash tail presumed *(WS4)*; rest uncharacterized. |
| 11 | `query_pool.statistics_query` | 312 | all Fail | Pipeline-statistics counters read 0 on the sim path: representative expects ≥128 fragment-shader invocations, gets 0. The sim rasterizer does not feed the statistics counters the native path maintains. Independent of WS4. |
| 12 | `texture.compressed` | 182 | all Crash | *(WS4)* — bc1 representative passes post-fix. |
| 13 | `texture.mipmap.2d` | 96 | all Crash | *(WS4)* — representative passes post-fix. |
| 14 | `texture.filtering_anisotropy` | 64 | all Crash | Presumed *(WS4)* (same group shape as #7; not spot-checked). |
| 15 | shader_object linked/binary tails | ~215 | all Crash | Presumed *(WS4)* (not spot-checked). |
| 16 | `pipeline.pipeline_library` | 79 | mixed | Uncharacterized; re-triage from the next run. |

Counts are from run 10 as recorded; cluster boundaries overlap by
construction (a case sits in exactly one row above — sampler and
vertex_input rows are carved out of their pipeline parents).

## Proposed fix order

1. **Done — WS4 load_ubo address form** (fork `69d5e73`, local,
   unpushed). Expected to retire the bulk of the 5,788 crashes.
   Baselines are NOT adjusted for it (they describe run 10 as run);
   the next CI run's diverged set is the recount.
2. **Sampler family (1,935 F)** — first close the CI-vs-local
   reproduction gap (rerun one CI shard's sampler cases against the
   CI-built ICD, or reproduce under the CI toolchain locally). No
   fix attempt before a local reproduction exists.
3. **workgroup_memory_explicit_layout (1,200 F)** — SLM layout:
   honor explicit std430/std140 offsets and aliasing views in the
   translator/interpreter SLM addressing.
4. **vertex_input (622 F)** — attribute fetch addressing in the VS
   path (wrong source/offset).
5. **statistics_query (312 F)** — wire pipeline-statistics counters
   (at minimum fragment invocations) into the sim rasterizer path.
6. **glsl Fail residue (274 F)** — start with matrix multiply
   codegen; characterize per subcluster before fixing.
7. **Uncharacterized tails** (#3 remainder, #9/#10 F shares, #16) —
   re-triage from the next CI run rather than spot-fixing from
   run-10 names alone.
