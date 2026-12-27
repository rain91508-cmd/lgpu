---
kind: landing
date: 2026-12-06
topic: statistics-instability
queue-id: none
blocks: []
supersedes: []
---

# statistics cmdcopy instability — verdict: the standing fragment-count defect, masked nondeterministically by the no-WAIT copy

Follow-up to `ci-run-13-2026-12-06.md`, which recorded two new
run-14 divergences it could not explain
(`query_pool.statistics_query.multiple_queries
…partial_cmdcopy` and `…partial_cmdcopy_dstoffset`) and one
statistics entry already flagged unstable
(`…cmdcopy_dstoffset`). The user directed an investigation
of the statistics cases before the baseline commit
(`030f1b9`) is pushed. This note is that investigation.
Analysis only: no code was changed. Repetition evidence is
staged at `/Local/chenpeng/stats-instab/` on whss5 (77
harness runs over the family: raw jsonl verdicts, per-run
workdirs with the dEQP `.qpa` logs, the probe scripts, and
one full run of the exact CI shard-3 chunk containing
`…partial_cmdcopy`).

Cases (all
`dEQP-VK.query_pool.statistics_query.multiple_queries.*`):

- Flipping: `input_assembly_vertex_fragment_cmdcopy_dstoffset`,
  `…_cmdcopy_dstoffset_stride_zero`,
  `…_partial_cmdcopy`, `…_partial_cmdcopy_dstoffset`.
- Stable-diverged controls from the same family:
  `input_assembly_vertex_fragment` (host-read variant) and
  `…_wait_cmdcopy`.
- Never-diverged controls: `…_cmdcopy` and the vertex-only
  sibling `input_assembly_vertex_cmdcopy_dstoffset`.

## Verdict

**(a) — a real defect in the sim path, and it is the
standing statistics-cluster defect itself.** On the sim
path the fragment-shader invocation counter is never
incremented: it reads exactly 0 for every draw, in every
run, on every machine. The gallivm JIT emits the increment
into the compiled fragment shader; the sim replaces that
shader with the interpreter and emits nothing equivalent.
Every family member that actually reads the completed
result fails deterministically with fragment = 0.

The four flipping cases are not a second defect and not
nondeterministic *values*. They read their results with
`vkCmdCopyQueryPoolResults` **without** `WAIT_BIT`, and
llvmpipe's copy implementation samples the draw scene's
completion fence without waiting: if rasterization has not
finished, it writes availability 0, and the checker —
correctly, per the API contract — skips every value check.
The case then passes with the defect invisible. Whether a
given run exposes the defect is decided by that one fence
sample: locally the sample is 0 in 77 of 77 sim-arm
observations (the scene is issued to the rasterizer only
by the copy's own flush, and an interpreter-shaded scene
cannot complete in the flush→sample window), while on the
CI runners it lands 1 often enough to fail these cases in
some runs and not others. The counter is 0 in all of them;
only its observability varies.

## The test's contract

Source: `external/vulkancts/modules/vulkan/query_pool/
vktQueryPoolStatisticsTests.cpp` in the pinned VK-GL-CTS
tree. The `multiple_queries` family is generated at lines
8943–9018: each case queries three statistics —
`INPUT_ASSEMBLY_VERTICES`, `INPUT_ASSEMBLY_PRIMITIVES`,
and, for the `input_assembly_vertex_fragment` variants,
`FRAGMENT_SHADER_INVOCATIONS` (the `input_assembly_vertex`
variants substitute `VERTEX_SHADER_INVOCATIONS` and run a
vertex-only pipeline). All variants request 64-bit results
with availability.

`VertexShaderMultipleQueryTestInstance::executeTest`
(lines 4402–4486) records one command buffer:
`cmdResetQueryPool`, begin render pass, `cmdBeginQuery(0)`,
one `cmdDraw(16, 1, 0, 0)` (line 4628), `cmdEndQuery(0)`,
end render pass, then — for the `cmdcopy` variants —
`cmdCopyQueryPoolResults` into a host-visible buffer the
test prefilled with `0xff` (constructor, line 4124),
followed by a transfer→host barrier. `partial` variants
copy two queries; query 1 is reset but never begun. The
submission is waited to completion before `checkResult`
(line 4545) reads anything.

`checkResult` walks the statistics in mask order. For each
statistic whose query reports availability 1, the value
must be at least `calculateExpectedMin` (line 4488): IA
vertices 15, IA primitives 5, fragment invocations 2016
(expected maximum 2304, line 4518, is checked only for
unavailable partial results). The fragment range is the
spec's own latitude for how an implementation counts quads
and helper invocations; the draw provably shades those
fragments — the same draws render correctly and their IA
counters, from the same query, are exact — so 0 is outside
any legal latitude. This excludes verdict (c). The
`dstoffset` variants additionally require the 32 bytes
before the destination offset to keep their `0xff`
prefill; no observed failure ever tripped that check.

## Where the counters come from

Both arms share lavapipe and llvmpipe; they differ only in
how the fragment shader executes.

- **IA vertices / IA primitives (and VS invocations)** are
  accumulated in `llvmpipe->pipeline_statistics` by the
  draw module on the submitting thread and differenced
  synchronously: `llvmpipe_begin_query` snapshots them
  (`lp_query.c:437`), `llvmpipe_end_query` subtracts
  (`lp_query.c:499`). They do not depend on how shaders
  execute, and they never fail in this family: in every
  observed failure the checker passes both IA statistics
  and stops at the fragment statistic.
- **Fragment invocations** are counted per rasterizer
  thread in `task->thread_data.ps_invocations`. The
  increment exists only as code the gallivm JIT emits into
  the compiled fragment shader (`lp_state_fs.c:1152`,
  `lp_build_occlusion_count` over the execution mask).
  `lp_rast_begin_query` / `lp_rast_end_query` snapshot the
  per-thread deltas into the query object as the scene's
  bins execute (`lp_rast.c:652`, `lp_rast.c:689`), and the
  read paths sum them (`lp_query.c:196`,
  `lp_query.c:304`).
- **On the sim path** the variant's rasterizer entry
  points are replaced by the interpreter shim:
  `lp_state_fs.c:4013–4014` installs `lp_lgpu_frag_func`
  as `jit_function[RAST_WHOLE]` / `[RAST_EDGE_TEST]` when
  the sim is enabled and the variant is supported. The
  JIT function — the only place the increment exists — is
  never called. `lp_lgpu_frag_func` (`lp_lgpu_fs.c:512`)
  receives `thread_data` and never touches
  `ps_invocations`; no `lp_lgpu*` file references the
  counter at all. The per-thread deltas are therefore 0
  and the summed result is 0, deterministically.

## The gate: how a no-WAIT copy hides a zero counter

Query completion in llvmpipe is the scene fence:
`lp_setup_end_query` stores the current scene's fence in
the query object (`lp_setup.c:1518`), and the fence
signals only when the rasterizer threads finish the
scene. The three read paths sample it differently:

- Host read (`…_fragment`, `…_partial`, the `wait`
  host-read variants): `lvp_GetQueryPoolResults` calls
  `DeviceWaitIdle` first (`lvp_query.c:122`). The result
  is always complete when read → fragment 0 is always
  observed → these cases fail deterministically.
- Copy with `WAIT_BIT` (`…_wait_cmdcopy` and siblings):
  lavapipe's copy handler (`lvp_execute.c:3342`) passes
  `PIPE_QUERY_WAIT` into
  `llvmpipe_get_query_result_resource`, which waits on
  the fence before sampling (`lp_query.c:231–240`). Same
  deterministic observation, same deterministic failure.
- Copy without `WAIT_BIT` (the flipping cases): the same
  function flushes the scene if its fence was never
  issued, then sets `ready = lp_fence_signalled(fence)`
  (`lp_query.c:240`) **without waiting**. The availability
  word written to the buffer is that sample. If
  `ready == 0`, the counter writes are skipped entirely
  (or, under `PARTIAL_BIT`, written with whatever partial
  sums exist — here also 0, which passes the partial
  upper-bound check), the checker sees availability 0 and
  skips the minimum checks, and the case passes. If
  `ready == 1`, the counters are written, fragment reads
  0 < 2016, and the case fails. Nothing between
  `cmdEndQuery` and the copy in the test's command buffer
  flushes or waits; the copy's own result-read is what
  issues the scene, so the sample races the rasterizer
  threads it just woke.

Query 1 of the `partial` variants is benign by
construction: the reset handler destroys unbegun queries
(`lvp_execute.c:3306`), and the copy handler memsets a
NULL query's slot to 0 (availability 0, values 0), which
passes every check the checker applies to it.

The WAIT sibling is the controlled experiment for the
gate: `…_wait_cmdcopy` differs from the flipping cases
only in the wait bit and fails 48/48 locally, while the
no-WAIT cases pass 77/77 locally and fail intermittently
in CI. Same counter, same copy path, same checker — only
the fence handling differs.

## Repetition evidence (whss5, fork a6e2589, cold shader cache)

Each entry is an independent `run_arm.py` process per
repetition, the method of the atomic investigation. The
four flipping cases behave identically in every
configuration, so they are tabulated together; the full
per-case table is in the staged evidence.

| configuration | 4 flipping cases (each) | base (host read) | wait_cmdcopy | cmdcopy (never div.) |
|---|---|---|---|---|
| sim, default threads (16) | Pass 14/14 | Fail 14/14 | Fail 14/14 | Pass 14/14 |
| sim, `taskset -c 0-3` (CI core count) | Pass 14/14 | — | — | — |
| sim, `LP_NUM_THREADS=1` | Pass 14/14 | Fail 14/14 | Fail 14/14 | Pass 14/14 |
| sim, `MALLOC_PERTURB_=165` | Pass 10/10 | Fail 10/10 | Fail 10/10 | Pass 10/10 |
| sim, `MALLOC_PERTURB_=255` | Pass 10/10 | Fail 10/10 | Fail 10/10 | Pass 10/10 |
| sim, exact CI shard-3 chunk (250 cases) | Pass 1/1 | — | — | — |
| reference arm, default threads | Pass 14/14 | Pass 14/14 | Pass 14/14 | Pass 14/14 |

- The controls exclude the other verdicts. The reference
  arm never flakes — 14/14 here, zero unexpected results
  in every CI run — because both gate outcomes pass when
  the counter is real: availability 0 skips the checks,
  availability 1 exposes a correct count. That excludes
  (b): the test is not the problem, and its expected
  range already encodes the legal latitude. Heap fill
  changes nothing in any distribution, which excludes
  (d): this is not a heap-history mechanism.
- The single-thread control does **not** rescue the
  flipping cases' determinism the way it did for the
  atomics — it is not expected to: the gate is the
  rasterizer's asynchronous completion, which exists at
  any thread count, and with the scene issued only at
  copy time the sample is 0 at any thread count on this
  machine. Concurrency is not the defect here; it is
  only what makes the gate's outcome vary.
- Failure-message census over all 48 sim-arm repetitions
  of the two stable controls: 96 failures, every one
  `QueryPoolResults incorrect: wrong value (0) is lower
  than expected (2016)` — the fragment statistic at
  exactly 0, after both IA statistics passed. No failure
  in any run implicated an IA counter, a partial-value
  bound, or the dstoffset guard region. The one local
  chunk run's only other failures were six
  `reset_after_copy.fragment_shader_invocations.*`
  cases with the same signature in their own checker's
  wording (`expected at least N but got 0`).
- In CI the same cases fail with identical harness state
  (`translated=1, declined=0` in the run-13 and run-14
  result records): the sim path ran; only the fence
  sample differed.

## Boundary against the standing cluster

This is one mechanism with two observability classes,
and the family's 26 members split exactly along the
lines the mechanism predicts (presence in the recorded
diverged baselines, runs 10 / 11-merged / 13 / 14):

- `input_assembly_vertex` variants (13): never diverged
  in any recording. They check IA + VS counters only —
  the draw-module counters that work on both arms. (The
  `…_cmdcopy_dstoffset` member additionally declines its
  shader in 48/48 local sim repetitions and passes via
  the native fallback.)
- `input_assembly_vertex_fragment` variants (13):
  - 8 stable-diverged — every member whose read is
    waited or host-side (`…_fragment`, `…_partial`,
    all five `wait` variants) plus `…_cmdcopy_stride_zero`.
  - 4 flipping — the no-WAIT copies
    (`…_cmdcopy_dstoffset`,
    `…_cmdcopy_dstoffset_stride_zero`,
    `…_partial_cmdcopy`, `…_partial_cmdcopy_dstoffset`).
  - 1 never-diverged — `…_cmdcopy`, also a no-WAIT copy.
    The mechanism predicts the gate, not per-variant
    frequencies: the recordings are one sample per run,
    and the two stride variants sit at opposite recorded
    extremes (4/4 diverged vs 0/4) of the same gate.
- The wider standing cluster (~312 statistics cases at
  the run-10 recording, 333 at run 14) is the same
  defect wherever the checked statistic is fragment
  invocations and the read completes; groups checking
  only draw-module counters (IA, VS) do not diverge.
  The flipping is confined to cases whose read path is
  an unwaited `cmdCopyQueryPoolResults` — the only read
  in the stack that samples completion without waiting.

## Fix shape (described, not landed)

Count the invocations in the sim's fragment shim,
mirroring the JIT: in `lp_lgpu_frag_func`
(`lp_lgpu_fs.c:512`), per stamp invocation, add the
number of active lanes to `thread_data->ps_invocations`,
following the counting convention of the emitted
increment it replaces (`lp_build_occlusion_count` over
the execution mask, `lp_state_fs.c:1152`) — including
its treatment of helper and discarded lanes, which is
where exact parity with the reference arm's counts is
won or lost. That one change addresses the fragment
component of the whole standing statistics cluster, not
just this family; the IA/VS components already work.
Verification on landing: the stable family members pass
deterministically, the flipping members pass at default
thread count under repetition, and the five regression
gates stay byte-exact.

## Disposition for `030f1b9`

**Push, with amended header wording** — the same shape
as run 13's close-out (`60a87ac` + `eb9cce2`). The two
run-14 additions and the flagged `…cmdcopy_dstoffset`
entry are no longer unexplained movements: they are
members of the standing, now-diagnosed statistics
defect whose verdicts vary because the unwaited copy
gate masks the defect nondeterministically. A small
follow-up commit should restate the header's statistics
paragraph to name the defect (fragment invocations never
counted on the sim path; fix owed in `lp_lgpu_frag_func`)
and point at this note, replacing the "not explained /
held" framing; the entries themselves are unchanged and
correct as recorded. Do not hold the push for the fix
itself — it is separate fork work with its own landing
decision, and the ledger's purpose is to record
diagnosed debt, as it did for the atomic entries.

## Landing record (2026-12-06)

The fix described above is landed in the fork as
**`c042bc3`** ("llvmpipe/lgpu: count fragment invocations
in lp_lgpu_frag_func", on top of `a6e2589`; local commit,
not pushed). One file, +18 lines:
`src/gallium/drivers/llvmpipe/lp_lgpu_fs.c`.

**Convention as implemented.** In `lp_lgpu_frag_func`, per
stamp, immediately after the rasterizer's mask is permuted
into lane order and before the interpreter runs:
`thread_data->ps_invocations += popcount(stamp_mask)`.
This mirrors the JIT's increment point for point:

- *What is counted* — the popcount of the execution mask,
  the same quantity `lp_build_occlusion_count` adds in
  `generate_fs_loop` (there per loop iteration over the
  stamp's mask chunks; here once per stamp over the same
  16 bits — the sums are identical).
- *When* — at shader entry, before the body, exactly where
  the JIT emits it (before `lp_build_nir_soa`). Discards in
  the shader therefore cannot subtract, in either arm.
- *Helper lanes* — counted exactly as the JIT counts them:
  the mask is the coverage mask the rasterizer handed in,
  unmodified. Sim-supported variants have no depth/stencil
  test, so no early-test mask modification intervenes in
  either path.
- *The null-shader guard* — the JIT skips the count when
  `num_instructions <= 1`. That case cannot reach the sim:
  the translator declines any FS that writes no color
  output (`lp_lgpu_nir.c`, "FS writes no color output"),
  and the shim is only installed for translated programs,
  so every program the shim runs is a color-writing shader
  whose NIR necessarily has more than one instruction.
- The existing snapshot path (`lp_rast_begin/end_query`,
  `lp_query.c` sums) picks the count up unchanged; the
  IA/VS counters, the occlusion path, and the query
  begin/end/copy paths are untouched, as is the translator.

**Verification (whss5, fork `c042bc3`, cold shader cache).**

- *Controls, exact numbers.* The two deterministic
  controls — `multiple_queries.input_assembly_vertex_fragment`
  (host read) and `…_wait_cmdcopy` — pass on the sim arm.
  A verification-only Vulkan layer (scratch tooling, not
  in either repo) dumped the actual result values on both
  arms and both read paths: IA vertices 15, IA primitives
  5, **fragment invocations 2048**, availability 1 —
  bit-identical between the reference arm and the fixed
  sim arm. (Pre-fix the same controls failed 48/48 with
  fragment = 0.) 2048 sits inside the checker's
  [2016, 2304] latitude, and the sim now lands on the
  reference's exact value, not merely inside the range.
- *Family.* All 13 `multiple_queries.input_assembly_vertex_fragment`
  members pass on the sim arm (all translated, none
  declined). Honest caveat: the five unwaited-copy members
  (`…_cmdcopy`, `…_cmdcopy_dstoffset`,
  `…_cmdcopy_dstoffset_stride_zero`, `…_partial_cmdcopy`,
  `…_partial_cmdcopy_dstoffset`) may pass locally through
  the availability gate described above, so their local
  passes are not, by themselves, counted passes; their
  proof is the control pair — identical scene and queries,
  waited reads exposing exactly 2048 on both arms. Their
  retirement is for the next CI recount to confirm, where
  the gate samples "ready" often enough to expose the
  value.
- *Wider sweep.* All **333** `query_pool.statistics_query`
  entries in the standing diverged baseline were run on
  the sim arm: **333/333 Pass**, every one translated,
  none declined, no crashes. All 333 check fragment
  invocations — 120 `fragment_shader_invocations.*`, 120
  `host_query_reset.fragment_shader_invocations.*`, 81
  `reset_after_copy.fragment_shader_invocations.*`
  (including the cases this note saw failing with the
  got-0 signature), and 12 `multiple_queries.…_fragment`
  members — so the fragment/non-fragment split of the
  retirement is 333 / 0: the baseline's statistics set
  contains no fragment-free entries (the IA/VS-only
  siblings were never diverged, as this note's boundary
  section records). Of the 333, 329 read through waited
  or host paths (all non-multiple_queries copies in the
  CTS source carry `VK_QUERY_RESULT_WAIT_BIT`) and are
  counted passes outright; the remaining 4 are the
  unwaited family members covered by the caveat above.
- *Regression gates* (fork ICD, native + `LGPU_SIM`,
  byte-exact): triangle `c04b34ff…`, texquad `0904bd97…`
  (run from `gates/tex/` — the app resolves its shaders
  relative to the working directory), Mandelbulb vs the
  `LGPU_REF_SFU` contract golden `e05bda4d…`, SAXPY
  `9b86fc53…`, reduce `62778836…`.
- *Accounting.* `LGPU_ACCT` output unchanged (translator
  untouched); the control runs show the usual
  `LGPU-ACCT translated stage=FS` lines with
  `translated=1, declined=0`.

Evidence staged at `/Local/chenpeng/stats-fix/` on whss5
(control/family/sweep jsonl + logs, the layer source, the
gate outputs). The three baseline entries this note
diagnosed, and the wider 333, retire only when a CI
recount runs against the pushed fix; pushing `c042bc3`
and triggering that recount are, as before, separate
decisions.
