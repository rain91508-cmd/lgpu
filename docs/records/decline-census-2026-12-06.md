---
kind: audit
date: 2026-12-06
topic: decline-census
queue-id: none
blocks: []
supersedes: []
---

# Decline-reason census — 2026-12-06

Analysis only. No fork or harness behaviour changes; the measurement
was made with a reason-logging variant of the translator built in a
scratch tree (method in §5). Baseline: run 15's standing declines
baseline, `tests/cts/baselines/lgpu-declines.txt` — 146,027
PASS-VIA-FALLBACK cases, 306,860 decline events. This census
replaces the semantic (inferred) attribution of the declines ledger
in `divergence-census-2026-12-06.md` with measurement: every decline
event of a local re-run of the full declining set carries the
translator's first-failure reason, grouped into 36 implementer
features.

Group names below count `dEQP-VK` as the root: a depth-3 group is
`texture.filtering`, a depth-4 group is `pipeline.monolithic.image`.

## 1. Headline findings

- **One feature is half the debt.** Non-2D texture sampling
  (`tex_non2d`: 1D/3D/cube/rect/array dimensions) is the sole
  measured blocker of **74,524 cases — 51% of the declining set**.
  Nothing else is close.
- **Events and cases rank differently.** Shadow/sparse sampling
  (`tex_shadow_sparse`) is 31% of all decline *events* (94,398) but
  blocks only 2,454 *cases* (1.7%): the `texture.shadow` and
  `texture.filtering` grids re-attempt the same declining shaders
  across hundreds of cases. Ordering work by events would put it
  second; ordering by cases retired puts it eleventh.
- **The cooperative-matrix debt is mostly one trivial intrinsic.**
  `load_subgroup_id` is the sole blocker of 6,750 cases (17,334
  events), all of them cooperative-matrix. Of the family's 7,038
  declining cases, the tail beyond it is `def_capacity` (166
  cases) and `codegen_setrecon` (30 cases).
- **host_image_copy declines at the handle prepass, not in a
  dispatch shader.** Its 7,200 cases are inside
  `tex_handle_outside` (bindless handle defs consumed by non-tex
  instructions), the #2 feature by cases (15,063 incidence,
  13,833 sole-blocker).
- **The tail is short.** 36 features cover every measured event.
  The greedy order (§4) retires 94.3% of attributable cases with
  the first 11 features and 99% with the first 21; the last 15
  features together retire 1,204 cases.
- **Kinds:** of 302,708 measured events, 302,678 are `xlate`,
  30 are `codegen` (all setrecon fixup failures in
  cooperative-matrix CS programs), 0 are `internal`.

## 2. Feature table

Incidence = cases with ≥1 decline event of the feature. Sole-blocker
= cases whose every measured decline event is that feature (the
cases that retire when the feature lands alone, subject to the
first-blocker caveat in §5.4). Events are translation attempts
(pipeline variants), the baseline's own metric.

| Feature | Title | Events | Incidence (cases) | Sole-blocker (cases) | Top depth-4 groups blocked (cases) | Implementation site | Work shape |
|---|---|---|---|---|---|---|---|
| tex_non2d | Texture sampling of non-2D / array dimensions | 103022 | 74524 | 74524 | pipeline.monolithic.image (18300)<br>pipeline.monolithic.sampler (13226)<br>pipeline.shader_object_unlinked_spirv.sampler (13226) | translator tex lowering (xlate_tex dim gate) + TEX service dimension support | new subsystem piece: the FS tex path and the gallivm sampler service are wired for 2D non-array only; 1D/3D/cube/rect and array forms need service-side dimension support, not just a gate lift |
| tex_handle_outside | Bindless handle defs consumed by non-tex instructions | 19803 | 15063 | 13833 | image.host_image_copy.dispatch_r10x6_unorm_pack16_r10x6_unorm_pack16 (2400)<br>image.host_image_copy.dispatch_r8g8b8a8_uint_r8g8b8a8_unorm (2400)<br>image.host_image_copy.dispatch_r8g8b8a8_unorm_r8g8b8a8_unorm (2400) | translator handle prepass (collect_tex_handles) + the consuming intrinsics' lowering | unknown-needs-design: the prepass rejects any handle def used outside a tex instruction; most consumers are the image intrinsics below, so this may fall with image_load/store/size — but as measured it is the first blocker and is counted on its own |
| image_load | Image load (bindless_image_load) | 13706 | 13466 | 9279 | image.mutable.2d (1328)<br>image.mutable.2d_array (1328)<br>image.load_store.with_format (1014) | translator intrinsic lowering + image/tex fetch path | medium: lower to the existing tex-fetch machinery via image slots |
| io_input_nonfloat | Non-float FS inputs (integer varyings) | 6871 | 6806 | 6806 | pipeline.fast_linked_library.vertex_input (920)<br>pipeline.monolithic.vertex_input (920)<br>pipeline.fast_linked_library.interface_matching (480) | translator FS IO (load_input gate) + FS shim interpolation channels | medium: interpolation machinery is float-typed; integer inputs are flat-only, which bounds the work |
| subgroup_id | load_subgroup_id intrinsic | 17334 | 6750 | 6750 | compute.pipeline.cooperative_matrix (2250)<br>compute.shader_object_binary.cooperative_matrix (2250)<br>compute.shader_object_spirv.cooperative_matrix (2250) | translator intrinsic lowering (CS) | small lowering: subgroup index is derivable from local invocation index / subgroup size, both already available to CS programs |
| image_store | Image store (bindless_image_store) | 7962 | 7962 | 3709 | image.store.with_format (1638)<br>image.mutable.2d (996)<br>image.mutable.2d_array (996) | translator intrinsic lowering + interpreter image-store path | medium: needs an image write path in the sim (stores currently only via SSBO/global) |
| image_atomic | Image atomics (bindless_image_atomic/_swap) | 4636 | 4636 | 1812 | image.atomic_operations.add (494)<br>image.atomic_operations.exchange (494)<br>image.atomic_operations.max (494) | translator intrinsic lowering + image atomic path | medium: image-addressed atomics; integer ops can ride the existing atomic machinery once addressing exists |
| tex_in_cs | Texture operations in compute shaders | 17927 | 4375 | 4261 | pipeline.fast_linked_library.multisample (1765)<br>pipeline.monolithic.multisample (1765)<br>pipeline.shader_object_unlinked_spirv.multisample (590) | translator stage gate + CS shim tex plumbing (resident-table machinery is FS-only) | new subsystem: extend the tex slot/service path to the CS shim |
| multi_function | Shaders with multiple function impls (non-inlined calls) | 3464 | 3464 | 3464 | pipeline.monolithic.bind_point (864)<br>pipeline.fast_linked_library.bind_point (432)<br>pipeline.pipeline_library.bind_point (432) | translator front end (single-function assumption) | unknown-needs-design: either clone-side NIR inlining before the walk, or real call support in the translator; the cheap hypothesis (a nir inlining pass on the clone) needs validation |
| load_output | load_output intrinsic in FS (output readback) | 3536 | 3462 | 3462 | pipeline.fast_linked_library.blend_operation_advanced (450)<br>pipeline.monolithic.blend_operation_advanced (450)<br>pipeline.pipeline_library.blend_operation_advanced (450) | translator intrinsic lowering + FS shim output values | small-to-medium: expose the fragment's own output values as readable defs |
| tex_shadow_sparse | Shadow (depth-compare) and sparse texture sampling | 94398 | 2454 | 2454 | texture.shadow.cube (480)<br>texture.shadow.cube_array (480)<br>glsl.texture_gather.graphics (320) | translator tex lowering (shadow/sparse gate) + TEX service compare sampling | new subsystem piece: comparator sampling in the TEX service plus sparse-residency handling |
| alu_8bit | 8-bit integer ALU defs | 1519 | 1519 | 1519 | compute.pipeline.workgroup_memory_explicit_layout (488)<br>compute.shader_object_binary.workgroup_memory_explicit_layout (488)<br>compute.shader_object_spirv.workgroup_memory_explicit_layout (488) | translator ALU width gate | medium: 8-bit wrap semantics across the ALU switch (defs are carried in i64 lanes; masking discipline per op) |
| f64_alu | 64-bit float ALU | 1123 | 1121 | 1121 | compute.pipeline.workgroup_memory_explicit_layout (320)<br>compute.shader_object_binary.workgroup_memory_explicit_layout (320)<br>compute.shader_object_spirv.workgroup_memory_explicit_layout (320) | translator ALU (f64 gate at bit_size 64 float) | medium: emit f64 ops instead of declining; the interpreter already executes the D extension |
| ubo_in_vs | UBO loads in VS via the CS addressing path | 1072 | 1048 | 1048 | pipeline.fast_linked_library.sampler (120)<br>pipeline.monolithic.sampler (120)<br>pipeline.pipeline_library.sampler (120) | translator intrinsic lowering (cs_stage gate) + VS shim param block | small-to-medium: VS needs its own const-base param plumbing instead of the CS gate declining |
| derivatives | Derivative intrinsics (ddx/ddy, coarse/fine) | 1044 | 1044 | 1044 | glsl.derivate.dfdx (116)<br>glsl.derivate.dfdxcoarse (116)<br>glsl.derivate.dfdxfine (116) | translator intrinsic lowering + FS shim quad values | medium: derivatives are differences across the 2x2 quad; the FS stamp layout knows quads but the interpreter executes per-lane, so this needs a cross-lane mechanism |
| alu_16bit | 16-bit ALU defs (int16 and float16 arithmetic) | 682 | 680 | 668 | glsl.builtin.precision_fp16_storage32b (274)<br>glsl.builtin.precision_fp16_storage16b (261)<br>compute.pipeline.workgroup_memory_explicit_layout (24) | translator ALU width gate | medium: same width-semantics problem as 8-bit, plus f16 arithmetic (Zfh exists in the interpreter; the translator's def model is 32/64-bit) |
| ssbo_size | get_ssbo_size intrinsic | 560 | 560 | 560 | draw.renderpass.indirect_draw (183)<br>draw.dynamic_rendering.partial_secondary_cmd_buff (175)<br>draw.dynamic_rendering.primary_cmd_buff (175) | translator intrinsic lowering | small lowering: buffer length from the descriptor |
| view_index | load_view_index intrinsic (multiview) | 1807 | 415 | 411 | pipeline.fast_linked_library.multisample (60)<br>pipeline.monolithic.multisample (60)<br>pipeline.pipeline_library.multisample (60) | translator intrinsic lowering + shim param plumbing | small lowering once a view-index source exists in the param block |
| atomics_breadth | Atomic intrinsic forms beyond the M5 global_atomic subset (ssbo_atomic, shared_atomic, FP atomics, swap via global_atomic) | 328 | 324 | 324 | compute.pipeline.indirect_dispatch (24)<br>compute.shader_object_binary.indirect_dispatch (24)<br>compute.shader_object_spirv.indirect_dispatch (24) | translator intrinsic lowering + interpreter atomic execution | medium: ssbo/shared atomic intrinsics are separate NIR forms from global_atomic; FP atomics need CAS-loop lowering in the interpreter (the integer AMO path exists) |
| tex_query_size | Texture size query (txs) | 310 | 310 | 154 | pipeline.monolithic.multisample (61)<br>pipeline.fast_linked_library.multisample (58)<br>pipeline.shader_object_unlinked_spirv.multisample (29) | translator tex lowering + TEX service size reporting | small lowering: report dimensions from the bound texture |
| image_size | Image size query (bindless_image_size) | 186 | 186 | 180 | pipeline.monolithic.sliced_view_of_3d_image (78)<br>image.image_size.3d (24)<br>image.image_size.1d (12) | translator intrinsic lowering | small lowering: dimensions from the image descriptor, like tex_query_size |
| tex_handle_tracing | Handle chains the prepass cannot trace to a cbuf base | 238 | 185 | 185 | api.copy_and_blit.core (107)<br>glsl.opaque_type_indexing.sampler (64)<br>api.copy_and_blit.copy_commands2 (7) | translator handle prepass (trace_handle_def) | small-to-medium lowering work per untraced form; a tail of distinct chain shapes |
| def_capacity | Translator def capacity (LGPU_MAX_DEFS = 16384) | 166 | 166 | 166 | compute.pipeline.cooperative_matrix (56)<br>compute.shader_object_binary.cooperative_matrix (55)<br>compute.shader_object_spirv.cooperative_matrix (55) | translator capacity constants / allocation | small: raise or dynamize the def table; the blockers are giant unrolled shaders (cooperative-matrix family shape) |
| alu_op_misc | Remaining 32/64-bit ALU ops (per-op lowerings) | 150 | 150 | 150 | glsl.builtin.function (40)<br>glsl.builtin.precision_double (32)<br>glsl.builtin.precision (24) | translator ALU switch | small lowering per op: f2i64, ffract, pack/unpack_64_2x32, bitfield_reverse, find_lsb, b2b1, imul_high, umul_high |
| tex_gradient | Explicit-gradient sampling (txd) | 208 | 113 | 113 | glsl.texture_functions.texturegradoffset (20)<br>glsl.texture_functions.texturegradoffset_pcoffset (20)<br>glsl.texture_functions.texturegradoffsetclamp (20) | translator tex lowering + TEX service gradient support | small-to-medium: pass ddx/ddy gradients to the sampler service |
| demote | Demote / demote_if (helper-lane demotion) | 112 | 112 | 112 | glsl.derivate.dfdx (8)<br>glsl.derivate.dfdxcoarse (8)<br>glsl.derivate.dfdxfine (8) | translator intrinsic lowering + interpreter lane-mask semantics | small-to-medium: demotion interacts with the killed/initial_dead mask machinery and must be designed against it |
| fs_state | FS state intrinsics (front_face, sample_id, helper_invocation) | 106 | 106 | 103 | glsl.builtin_var.frontfacing (25)<br>draw.dynamic_rendering.complete_secondary_cmd_buff (16)<br>draw.dynamic_rendering.partial_secondary_cmd_buff (16) | translator intrinsic lowering + FS shim per-fragment state | small lowerings: all three are values the rasterizer/shim already knows |
| tex_offset | Constant texel offset on texture ops | 278 | 53 | 53 | glsl.texture_gather.graphics (44)<br>image.non_uniform_offset_sample.texel_fetch_offset (2)<br>image.non_uniform_offset_sample.texture_lod_offset (2) | translator tex lowering (offset src) | small lowering: forward the constant offset to the sampler service |
| tex_in_vs | Texture operations in vertex shaders | 36 | 36 | 36 | glsl.opaque_type_indexing.sampler (36) | translator stage gate + VS shim tex plumbing | new subsystem piece: vertex texture fetch through the tex service from the VS shim |
| codegen_setrecon | Codegen setrecon fixup failures | 30 | 30 | 30 | compute.pipeline.cooperative_matrix (10)<br>compute.shader_object_binary.cooperative_matrix (10)<br>compute.shader_object_spirv.cooperative_matrix (10) | codegen (RISC-V object checks / setrecon patch) | unknown-needs-design: a codegen-correctness tail on very large CS programs; diagnose per program |
| interp_sample_offset | Interpolation at sample / at offset (interp_deref_at_*) | 26 | 26 | 26 | draw.dynamic_rendering.complete_secondary_cmd_buff (3)<br>draw.dynamic_rendering.partial_secondary_cmd_buff (3)<br>draw.dynamic_rendering.primary_cmd_buff (3) | translator intrinsic lowering + FS shim interpolation | small-to-medium: sample/offset interpolation evaluation in the FS path |
| instance_id | load_instance_id intrinsic (VS) | 14 | 14 | 14 | pipeline.fast_linked_library.vertex_input (2)<br>pipeline.monolithic.vertex_input (2)<br>pipeline.pipeline_library.vertex_input (2) | translator intrinsic lowering + VS shim params | small lowering: instance id from the draw parameters |
| subgroup_ops | Subgroup collective intrinsics beyond ballot/shuffle (reduce) | 36 | 12 | 0 | compute.pipeline.cooperative_matrix (4)<br>compute.shader_object_binary.cooperative_matrix (4)<br>compute.shader_object_spirv.cooperative_matrix (4) | translator intrinsic lowering + interpreter cross-lane ops | small-to-medium per op: warp-collective semantics in the interpreter |
| fs_no_color | FS variants that write no color output | 11 | 11 | 11 | pipeline.fast_linked_library.extended_dynamic_state (3)<br>pipeline.monolithic.extended_dynamic_state (3)<br>pipeline.pipeline_library.extended_dynamic_state (2) | translator FS gate + FS shim variant contract | small: the translator declines FS programs with no color store by construction; depth-only variants need the shim to accept them |
| shader_clock | shader_clock intrinsic | 4 | 4 | 4 | glsl.shader_clock.compute (4) | translator intrinsic lowering | small lowering once a clock source is chosen; may stay declined by design if no meaningful clock exists in the sim |
| store_output_nonconst | store_output with non-constant offset | 3 | 3 | 0 | pipeline.fast_linked_library.multisample_shader_builtin (1)<br>pipeline.monolithic.multisample_shader_builtin (1)<br>pipeline.pipeline_library.multisample_shader_builtin (1) | translator IO lowering | small lowering: dynamic output slot selection |

Family subtotals (events): the tex family (`tex_non2d`,
`tex_shadow_sparse`, `tex_handle_outside`, `tex_in_cs`,
`tex_query_size`, `tex_gradient`, `tex_offset`,
`tex_handle_tracing`, `tex_in_vs`) is 236,220 of 302,708 measured
events (78%). The image-intrinsic family (`image_load`,
`image_store`, `image_atomic`, `image_size`) is 26,490 (8.8%).
Everything else together is 13%.

## 3. Greedy retirement curve

Order computed on per-case blocker sets: at each step, add the
feature that retires the most still-declining cases (a case retires
when all its measured blockers are in the selected set), then
recompute. "Cases retired" is of the 143,376 cases with locally
attributed blockers; the 2,651 neighbourhood cases of §5.3 are not
attributable and never retire in this model. The curve is an upper
bound under first-blocker censoring (§5.4).

| # | Feature added | Cases retired by this step | Cumulative retired | % of attributable | Cases remaining |
|---|---|---|---|---|---|
| 1 | tex_non2d | 74,524 | 74,524 | 52.0% | 68,852 |
| 2 | tex_handle_outside | 13,833 | 88,357 | 61.6% | 55,019 |
| 3 | image_load | 9,839 | 98,196 | 68.5% | 45,180 |
| 4 | io_input_nonfloat | 6,806 | 105,002 | 73.2% | 38,374 |
| 5 | subgroup_id | 6,750 | 111,752 | 77.9% | 31,624 |
| 6 | image_store | 5,134 | 116,886 | 81.5% | 26,490 |
| 7 | image_atomic | 4,636 | 121,522 | 84.8% | 21,854 |
| 8 | tex_in_cs | 4,265 | 125,787 | 87.7% | 17,589 |
| 9 | multi_function | 3,464 | 129,251 | 90.1% | 14,125 |
| 10 | load_output | 3,462 | 132,713 | 92.6% | 10,663 |
| 11 | tex_shadow_sparse | 2,454 | 135,167 | 94.3% | 8,209 |
| 12 | alu_8bit | 1,519 | 136,686 | 95.3% | 6,690 |
| 13 | f64_alu | 1,121 | 137,807 | 96.1% | 5,569 |
| 14 | ubo_in_vs | 1,048 | 138,855 | 96.9% | 4,521 |
| 15 | derivatives | 1,044 | 139,899 | 97.6% | 3,477 |
| 16 | alu_16bit | 668 | 140,567 | 98.0% | 2,809 |
| 17 | ssbo_size | 560 | 141,127 | 98.4% | 2,249 |
| 18 | view_index | 411 | 141,538 | 98.7% | 1,838 |
| 19 | atomics_breadth | 324 | 141,862 | 98.9% | 1,514 |
| 20 | tex_query_size | 310 | 142,172 | 99.2% | 1,204 |
| 21 | image_size | 186 | 142,358 | 99.3% | 1,018 |
| 22 | tex_handle_tracing | 185 | 142,543 | 99.4% | 833 |
| 23 | def_capacity | 166 | 142,709 | 99.5% | 667 |
| 24 | alu_op_misc | 150 | 142,859 | 99.6% | 517 |
| 25 | tex_gradient | 113 | 142,972 | 99.7% | 404 |
| 26 | demote | 112 | 143,084 | 99.8% | 292 |
| 27 | fs_state | 103 | 143,187 | 99.9% | 189 |
| 28 | tex_offset | 53 | 143,240 | 99.9% | 136 |
| 29 | tex_in_vs | 36 | 143,276 | 99.9% | 100 |
| 30 | codegen_setrecon | 30 | 143,306 | 99.95% | 70 |
| 31 | interp_sample_offset | 26 | 143,332 | 99.97% | 44 |
| 32 | instance_id | 14 | 143,346 | 99.98% | 30 |
| 33 | subgroup_ops | 12 | 143,358 | 99.99% | 18 |
| 34 | fs_no_color | 11 | 143,369 | 99.995% | 7 |
| 35 | shader_clock | 4 | 143,373 | 99.998% | 3 |
| 36 | store_output_nonconst | 3 | 143,376 | 100% | 0 |

## 4. Strict-gate candidates per prefix

Under the decline policy (strict per-group once a group reaches
zero declines), a group becomes a strict candidate when every
declining case in it has retired. The table lists, per greedy
prefix, the depth-3 groups newly reaching zero and the cumulative
count of depth-4 groups at zero (of 730 depth-4 groups with
declines). A group containing a neighbourhood case (§5.3) can never
reach zero in this model — those 2,651 cases must be re-measured
in CI chunking before their groups can go strict; 58 depth-4
groups remain non-zero at prefix 36 for exactly that reason.

| Prefix | Feature added | Depth-3 groups newly at zero | Depth-4 groups at zero (cumulative) |
|---|---|---|---|
| 1 | tex_non2d | image.sample_cubemap, texture.compressed_3D, **texture.filtering** | 208 |
| 2 | tex_handle_outside | image.2d_array_compatible, **image.host_image_copy** | 225 |
| 3 | image_load | image.device_scope_access, image.extend_operands_spirv1p4, image.format_reinterpret, image.load_store, image.misaligned_cube, image.nontemporal_operand, image.texel_view_compatible | 298 |
| 4 | io_input_nonfloat | glsl.arrays, glsl.constant_expressions, glsl.constants, glsl.conversions, glsl.functions, glsl.linkage, glsl.scoping, glsl.swizzles | 363 |
| 5 | subgroup_id | — | 363 |
| 6 | image_store | image.load_store_multisample, image.mismatched_formats, image.mismatched_write_op, image.qualifiers, image.sample_texture, image.store, texture.conversion, texture.multisample | 386 |
| 7 | image_atomic | image.atomic_operations | 397 |
| 8 | tex_in_cs | api.buffer_view | 400 |
| 9 | multi_function | pipeline.no_queues | 408 |
| 10 | load_output | — | 415 |
| 11 | tex_shadow_sparse | texture.shadow | 437 |
| 12–13 | alu_8bit, f64_alu | — | 437 |
| 14–15 | ubo_in_vs, derivatives | — | 444 |
| 16 | alu_16bit | glsl.shader_expect_assume | 451 |
| 17 | ssbo_size | — | 452 |
| 18 | view_index | fragment_operations.transient_attachment_bit, image.depth_stencil_descriptor | 465 |
| 19 | atomics_breadth | api.command_buffers, api.external, glsl.atomic_operations, query_pool.frag_invocations | 569 |
| 20 | tex_query_size | query_pool.occlusion_query | 570 |
| 21 | image_size | image.image_size | 579 |
| 22–23 | tex_handle_tracing, def_capacity | — | 579 |
| 24 | alu_op_misc | glsl.builtin | 585 |
| 25 | tex_gradient | glsl.texture_functions, texture.mipmap | 595 |
| 26 | demote | glsl.discard | 641 |
| 27 | fs_state | glsl.demote | 650 |
| 28 | tex_offset | glsl.texture_gather, image.non_uniform_offset_sample, texture.texel_offset | 657 |
| 29 | tex_in_vs | glsl.opaque_type_indexing | 658 |
| 30–32 | codegen_setrecon, interp_sample_offset, instance_id | — | 665 |
| 33 | subgroup_ops | compute.pipeline, compute.shader_object_binary, compute.shader_object_spirv | 668 |
| 34 | fs_no_color | — | 668 |
| 35 | shader_clock | glsl.shader_clock | 669 |
| 36 | store_output_nonconst | — | 672 |

The notable early candidates: **`texture.filtering` goes strict
with the very first feature** (its 2,822 cases are all sole-blocked
by `tex_non2d`), and `image.host_image_copy` with the second.
The whole `compute.*` subtree stays non-strict until prefix 33:
`compute.pipeline`'s 3,262 declining cases span a dozen features
(cooperative-matrix at prefix 5, workgroup-memory ALU widths,
atomics, and a tail of singletons), and its last retiring cases
are cooperative-matrix programs whose only remaining blocker is
`subgroup_ops` (the `reduce` intrinsic).

## 5. Method and reconciliation

### 5.1 Taxonomy from the code

Static enumeration of the translator (`lp_lgpu_nir.c` at fork
`95fce84`): every decline path goes through `xlate_fail()`
(105 call sites, ~100 distinct literal reasons; first-write-wins,
so the recorded reason is the first failure of the attempt), one of
~10 `codegen()` failure exits, or one of 2 `internal` exits in
`lp_lgpu_translate_nir`. Catch-all sites (intrinsic default, ALU-op
default, tex-op/src defaults, instruction-type default, the
non-CS-stage helper, the global-atomic op check) were augmented in
the scratch build to name the construct (NIR intrinsic/op name), so
the observed token set is finer than the literal set: **112
distinct reason tokens observed, grouped into the 36 features of
§2** (mapping in the appendix). No observed event fell outside the
taxonomy: unattributed declines = 0.

### 5.2 Instrumentation and pilot validation

A scratch clone of the fork at `95fce84` (the fork tree itself
untouched) adds, per decline, a companion `LGPU-REASON
stage=<S> kind=<K> reason=<token>` line carrying the translator's
existing `fail_reason` (plus a new codegen-reason field for the
codegen exits). The standard `LGPU-ACCT` lines are byte-identical,
so stock harness accounting is unaffected — proven, not assumed:
a stratified pilot of **681 cases / 1,299 baseline events** (45
cases from each of the 14 largest depth-4 groups plus the small
texture groups) reproduced the baseline's per-case event counts
**exactly for all 681 cases**, all verdicts Pass, zero
unattributed lines. A 2,000-case uniform-random pricing sample
followed (1,973 exact; the 27 exceptions are the neighbourhood
class of §5.3, investigated there). The full run then covered all
146,027 baseline cases on the sim arm locally (585 chunks of 250,
12 workers, 56.6 min wall): every case Pass, **302,708 decline
events, each with a reason token, zero unattributed**.

### 5.3 Reconciliation against the baseline

| | Cases | Events |
|---|---|---|
| Baseline (run 15, CI) | 146,027 | 306,860 |
| This run (local) | 146,027 | 302,708 |
| Per-case counts exact | 142,822 (97.8%) | — |
| Neighbourhood class | 3,205 (2.2%) | −4,152 net |

The difference is a single, characterized phenomenon: **per-case
decline counts are a property of the deqp process's chunk
composition.** Within one process, cases share pipeline-creation
state, so which case is charged for a shared pipeline's translation
attempts depends on its chunk neighbours. Evidence: two identical
re-runs of a 27-case mismatching set agreed exactly (105 events,
same per-case counts); the same cases in a different composition
gave 100; the baseline (CI composition) gives 110. Run singly,
sampled "missing" cases reproduce their baseline declines exactly.
The class decomposes as:

- **2,651 cases made no local attempts at all** (2,627 of them
  attempted no translation of any kind): their CI declines were
  charged from shared-process state. Baseline events: 3,669.
  Concentrated in `api.copy_and_blit` (1,561 of the group's 1,736
  declining cases), the `pipeline.*` parents (841, mostly
  `multisample` and `extended_dynamic_state` groups),
  `api.image_clearing` (74), `query_pool.statistics_query`
  (47 of 48). A 4-case singly-run
  spot check declined for known features (`tex_non2d`,
  `tex_query_size`, `fs_no_color`) — no hidden feature is
  indicated, but these cases' reasons are **not measured** and
  they are excluded from the greedy model.
- **514 cases declined fewer times locally** (−523 events;
  `pipeline.*.multisample`, `api.copy_and_blit.core`).
- **40 cases declined once more locally** (+40 events;
  `pipeline.*.multisample`).

Net: 306,860 − 3,669 − 523 + 40 = 302,708. Everything measured is
exact; the unmeasured residue is the 3,669 events (1.2%) of the
zero-attempt cases, bounded to the groups above.

### 5.4 First-blocker censoring (read §3 as an upper bound)

Only the first failure per shader attempt is recorded — by design,
since the first failure is what blocks the attempt. Where gates
layer on one instruction, later blockers are hidden: in
`xlate_tex` the check order is op → shadow/sparse → dimension →
dest → srcs → coord → lod/bias, so a shadow 3D texture counts
under `tex_shadow_sparse` alone until that lands; the ALU
bit-size gate similarly hides the op gate (`alu_16bit` before
`alu_op_misc`); stage gates hide intrinsic blockers
(`tex_in_cs`). Sole-blocker counts and the greedy curve are
therefore **upper bounds on what one feature retires alone**,
exact only where a shader is stopped by a single gate. Expect
each landed feature to reveal the next layer in its family (the
same pattern the run-13→15 fix batches showed). The first-blocker
view (feature of each case's first measured event) was also
computed; it tracks the sole-blocker view closely (e.g.
`tex_non2d` 74,524 in both) and adds no separate ordering signal.

### 5.5 Scope

The census covers exactly the baseline's universe: declines that
emit `LGPU-ACCT` lines. The pre-translate variant gates
(`lp_lgpu_fs_variant_supported`, `lp_lgpu_vs_variant_supported`,
the `coverage_samples == 1` condition) emit no accounting line, so
a case whose only fallback is a variant-gate rejection is counted
PASS-ON-LGPU by the ledger and is **not** in the 146,027. That
blind spot is unchanged by this census and is flagged for the
logging recommendation below.

## 6. Recommendation: land reason logging permanently

**Yes.** The reason string already exists at every decline site —
`fail_reason` is written today and then discarded. Logging it is
one formatted field on a cold path, and it converts every future
CI run into a census refresh:

- Append `reason=<token>` to the existing `LGPU-ACCT declined`
  line (one line per attempt keeps the accounting invariant
  trivial), including a codegen-reason field for the ~10 codegen
  exits, as prototyped in the scratch build.
- Teach `run_arm.py` to carry the reason into the declines
  baseline, so baselines record *why* per case and a decline
  regression in a strict group names its feature in the diff.
- Separately and deliberately: give the pre-translate variant
  gates their own accounting kind (e.g. `kind=variant`) to close
  the §5.5 blind spot. That changes what baselines count, so it
  should land as its own change with baseline regeneration, not
  folded into the reason field.

## Appendix: token → feature mapping

Raw tokens are the sanitized first-failure strings; augmented
catch-alls carry the construct name after the final `:`. Grouping:

- `tex_non2d`: non-2D tex outside S3 subset
- `tex_shadow_sparse`: shadow/sparse tex outside S3 subset
- `tex_in_cs`: tex in CS outside S4 subset · `tex_in_vs`: tex
  outside FS subset
- `tex_handle_outside`: tex handle def used outside tex
- `tex_handle_tracing`: tex without a traced image handle slot;
  tex handle chain does not bottom out at a constant-buffer base
- `tex_query_size`: tex op `txs` · `tex_gradient`: tex op `txd`
  · `tex_offset`: tex src `offset`
- `image_load` / `image_store` / `image_size`:
  `bindless_image_load` / `bindless_image_store` /
  `bindless_image_size` intrinsics · `image_atomic`:
  `bindless_image_atomic`, `bindless_image_atomic_swap`
- `subgroup_id`: `load_subgroup_id` · `subgroup_ops`: `reduce`
- `io_input_nonfloat`: load_input of unknown/non-float FS input
- `load_output`: `load_output` · `view_index`: `load_view_index`
- `fs_state`: `load_front_face`, `load_sample_id`,
  `load_helper_invocation`
- `interp_sample_offset`: `interp_deref_at_sample`,
  `interp_deref_at_offset`
- `demote`: `demote`, `demote_if` · `fs_no_color`: FS writes no
  color output · `store_output_nonconst`: store_output with
  non-constant offset · `instance_id`: `load_instance_id`
- `ubo_in_vs`: compute intrinsic in non-CS stage: `load_ubo`
- `multi_function`: multiple function impls
- `derivatives`: `ddx`, `ddx_coarse`, `ddx_fine`, `ddy`,
  `ddy_coarse`, `ddy_fine`
- `shader_clock`: `shader_clock` · `ssbo_size`: `get_ssbo_size`
- `alu_8bit`: ALU bit-size tokens with 8-bit defs (`vec4`,
  `umax`, `bcsel`, `u2u8`)
- `alu_16bit`: ALU bit-size tokens with 16-bit defs (31 tokens:
  `vec2/3/4`, integer and f16 arithmetic and conversions)
- `f64_alu`: 64-bit float ALU tokens (19 tokens; `fabs` alone is
  968 of 1,123 events)
- `alu_op_misc`: ALU op tokens `f2i64`, `ffract`,
  `pack/unpack_64_2x32*`, `bitfield_reverse`, `find_lsb`, `b2b1`,
  `imul_high`, `umul_high`
- `atomics_breadth`: `ssbo_atomic`, `shared_atomic`,
  `global_atomic_swap` intrinsics; global-atomic ops `fadd`,
  `fmin`, `fmax`
- `def_capacity`: phi def index out of range; def index out of
  range · `codegen_setrecon`: codegen setrecon fixup failed
