---
kind: landing
date: 2026-12-19
topic: xlate-outcall
queue-id: none
blocks: []
supersedes: []
---

# xlate B-OUT + B-CALL — landing record

Date: 2026-12-19 (whss5). Item: the first two bundles of the
xlate-remainder order (scoping: /Local/chenpeng/xlate-scope/
SCOPING.md §4/§7), ruled as ONE item by the user 2026-12-19.
Outcome: **B-OUT landed in full (its core yield); B-CALL did not
land** — its pre-pass is proven correct at translation level but
the population it admits cannot execute on the current sim (a
latent execution gap behind the gate, §3 below), so per the
standing stop rule the bundle is recorded as a named leftover
with the proof, and the tree carries B-OUT only. The B-OUT tail
(stencil export + sample-mask output) is likewise a named
leftover (§4). Trees at start: mesa lgpu-sim `262c0dd`, lgpu master
`8ab28ac`, spike lgpu-dev `6812514` (spike untouched). Work
area: `/Local/chenpeng/xlate-outcall/` (RESUME.md; run tags
bout1/bcall1/tail1/smoke2/solo3 there, outcallLand/outcallReg
in `/Local/chenpeng/succgates/runs/`). Local commits only;
nothing pushed.

## 1. B-OUT — the FS output surface (landed)

The translator's FS output collection was DATA0-only; the
carriage below it was already general. Changes, all in the mesa
fork:

- `lp_lgpu_nir.c`, `xlate_store_output`: the per-slot collection
  (fs_color / fs_color_def / fs_color_comp / fs_color_written,
  generalized from one slot to `LGPU_MAX_OUTPUTS` 8) now accepts
  FRAG_RESULT_DATA0..7, each store landing in its own slot; the
  dual-source split is unchanged in behaviour (DATA0 index 1
  still routes to fs_color1; a nonzero blend index on any other
  slot keeps the pre-existing decline). FRAG_RESULT_DEPTH
  collects into a new scalar collection (fs_depth*).
- `lp_lgpu_nir.c`, epilogue (`xlate_function`): one `emit_rtwrite`
  per written slot with the slot as the runtime RT index, the
  dual-source rtwrite as before, and a new `emit_zwrite` (GFXIO
  ZWRITE, funct3 already in lgpu_enc.h) when a depth store was
  collected. The "FS writes no color output" refusal is gone:
  slots the shader never wrote stay unwritten in the
  interpreter, the shim's commit is rt_written-driven, and a
  depth-only or memory-only FS commits exactly what it wrote,
  as natively.
- `lp_lgpu_fs.c`: the depth-clamp tail of `lp_lgpu_zs_eval` is
  factored into `lp_lgpu_zs_clamp` (restrict->[0,1], then the
  viewport clamp under depth_clamp — lp_build_depth_clamp's
  steps), and the late depth/stencil test now takes its z from
  the warp's recorded `depth_value[lane]` (clamped the same
  way) wherever `depth_written` is set, else the interpolated
  z. No other site changes: a depth-writing program always
  selects the late placement (`lp_lgpu_zs_mode_for` via
  prog->fs_late_z_forced, set from outputs_written since
  B-RT+B-ZS — the same selection native makes in
  lp_state_fs.c), so the early and deferred-write sites, which
  never co-occur with a depth write, keep consuming the
  interpolated z exactly as before. Polygon offset is part of
  the interpolated path only; native never adds it to a
  shader-written depth, and neither does the shim.

No ISA change, no interpreter change, no enc.h change: rtwrite
already carried a runtime RT index, the interpreter already
recorded rt_color[8] / depth_value / depth_written, and the
shim's commit already looped every RT.

Directed verification (build with both bundles, then the final
B-OUT-only build): the scoping pass's B-OUT-core list — 4,238
cases / 50,217 events — runs **4,238/4,238 Pass executed, 0
declines** (run bout1). The 91 no-color cases are inside that
list and pass; the pipeline-statistics concern recorded during
design (the shim counts ps_invocations for translated programs;
native skips the count for the <=1-instruction null shader)
did not fire anywhere in the list or the differential.

## 2. What B-OUT realized vs the scoping computation

Scoping (bundles.py, reproduced at phase 0): B-OUT core 4,238
cases / 50,217 events standalone. Realized: all 4,238 cases
convert (0 declines, all Pass executed), and the full
differential (§5) drops exactly 50,217 decline events over
exactly this list. Two census-attribution notes: the census
run itself recorded 0 events for two list members (the
two_draws_static.disable_raster pair — a sibling case's
earlier compile had already cached the program), against 1
event each in d61Land; and one case the census filed
elsewhere (extended_dynamic_state.two_draws_dynamic.
enable_raster) converted as well, for the same reason. A
further 54 glsl.opaque_type_indexing.sampler.*.vertex cases
each lose one of two decline events — the FS-side reason is
gone, the vertex-stage blocker remains, all still Pass via
fallback.

## 3. B-CALL — diagnosed, NOT landed (named leftover)

The pre-pass was built as specified (inline-all on the
translator's clone at the publish path: call-graph cycle/impl
guard, nir_lower_returns + nir_inline_functions + nir_opt_deref
+ nir_remove_non_entrypoints, then the locals spine re-run;
single-impl shaders untouched). It is **correct at translation
level**: all 3,464 census cases translate, and the inlined NIR
was inspected on the sample case — the raygen body spliced
verbatim into the dispatcher's branch, one impl, clean SSA.

Execution is what blocks it. Directed run of the full list
(run bcall1): **3,459 Fail / 5 Pass**.

- The 3,459 graphics_raytracing cases fault uniformly:
  `CS memory fault: load at GPU <SBT address>` from the
  dispatcher's `load_global` of the shader-binding-table record
  pointer (read raw from the launch-params SSBO). The address
  computation is correct; the interpreter resolves addresses
  only through the per-launch region registry
  (lp_lgpu_interp.c `translate()`), and the SBT — an
  lvp-internal allocation reached only by raw pointer, never
  published as a descriptor — is in no registered region. This
  is a latent execution gap behind the multi-impl gate: the
  scoping census, which reads first blockers only, could not
  see it (its §1c caveat names exactly this failure mode).
- The 5 pipeline_cache cases (ahit / callable / chit / isect /
  miss) inline and then decline on a second latent blocker,
  `store_scratch` (unhandled intrinsic), passing via fallback.

Disposition, per the stop rule (a shape that newly translates
and then executes and fails is a new divergence; it is not
landed broken, and it is not re-refused by a proxy gate): the
pre-pass was removed from the tree in full — the shipped diff
is B-OUT only, and every B-CALL case declines with its
original reason and passes via fallback, accounting identical
to the pre-item baseline. The unblocking work is a separate
item, **RT-dispatch memory publication**: register the SBT
(and any other raw-pointer-reachable lvp-internal buffers the
dispatch hands the shader) in the CS launch's region registry,
plus load_scratch/store_scratch intrinsic support for the
last 5 cases. With those landed, the pre-pass recorded here
can be re-applied as-is; its translation-level proof is this
section and runs bcall1/diag1 in the work dir.

## 4. B-OUT tail — named leftover

Stencil export (40 cases) and the dynamic-index sample-mask
output (38 cases) did not land with the core. Unlike the core,
they have **no carriage on any side today** (verified by
inspection: no stencil-value or mask-out state in either
interpreter copy, no emitter, no shim consumer): landing them
means two new GFXIO opcodes, ISA spec + enc.h regeneration in
three copies, interpreter state in both copies, spike decode,
a per-lane stencil-reference override in the shim's late test,
and a mask AND in the commit. That is a materially different
mechanism from the core's zero-carriage-gap profile, so per
the item's ruling the core landed without them. Their 78
cases keep declining with exactly the pre-item reasons
(location gate / offset gate) and pass via fallback (run
tail1: 78/78 Pass, all still declining).

## 5. Verification (final B-OUT-only build)

- Directed: §1 (bout1, on the combined build; re-smoked on the
  final build — smoke2: B-OUT cases Pass executed, the B-CALL
  sample declines and Passes via fallback, dual-source
  index_0/index_1 controls Pass).
- Full local differential vs d61Land (run outcallLand,
  146,027 cases, wall 10,511 s): declining cases 14,875 ->
  10,636; decline events 61,213 -> 10,941 (xlate 14,871 ->
  10,632 cases / 61,209 -> 10,937 events; variant_cbuf_format
  unchanged at 4 cases / 4 events). No case's decline count
  increased. Verdict transitions: Pass->Pass 145,952;
  Fail->Fail 48; Fail->Pass 16; Pass->Fail 7; Crash->Pass 2;
  Pass->Crash 2. All 27 changed verdicts are accounted: 22
  flips in the documented MS-instability families (sample_id,
  sample_position, sample_mask, min_sample_shading,
  sample_rate_a2c) in both directions — the
  native-nondeterminism signature; 4 cooperative_matrix
  spacetodepth Crash<->Pass flips (harness timeouts under box
  load; both crashed cases Pass executed on solo re-run, run
  solo3); and 1 multisample 3d Pass->Fail that also Passes
  executed on solo re-run (run solo3). Deterministic
  Pass->Fail: 0. Executed diverged: 0 outside the standing
  ledger + the instability families + the 4 fragcoord.
- Regress (run outcallReg vs d61Reg): 6,407/6,407 Pass, 0
  verdict diffs, 0 decline-count diffs.
- Demo goldens (landing1/gates, LGPU_SIM=1, cold cache, two
  rounds): all six byte-exact both rounds — triangle
  c04b34ff..., texquad 0904bd97..., Mandelbulb 800x600
  e05bda4d..., SAXPY 9b86fc53..., reduce 62778836...,
  rtquery dd9cc4b6....
- Block chain: blocks/harness/run_m5.sh SOLO from cold
  (stale /Local/chenpeng/m4-runs and m5-runs moved aside):
  rc=0 — ALL M2 / M3 / M4 / M5 GATE RUNS PASSED.

## 6. Judgment calls

- The no-color epilogue relaxation is part of B-OUT's core,
  not its tail: bundles.py's core predicate includes the 91
  no-color cases (their location union is empty), and the
  mechanism is the same collection model plus the epilogue
  contract. Removing the refusal entirely (rather than only
  when depth is written) is the native contract: llvmpipe
  imposes no color-store requirement on an FS program.
- B-CALL's removal is total, including the acyclicity guard:
  keeping a translation-only pre-pass in the tree while its
  population still declines at the gate would be dead code
  carrying a false promise; the record preserves the design
  and the proof so the follow-up item starts from evidence.
- The tail was scoped out by the carriage test, not by yield:
  +78 cases is small, but the deciding fact is that every
  layer below the translator needs new machinery, including
  an ISA amendment — the same test the scoping pass applied
  when it priced the tail separately.
