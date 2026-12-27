---
kind: landing
date: 2026-12-06
topic: sampler-reproduction
queue-id: none
blocks: []
supersedes: []
---

# Sampler-cluster reproduction program — 2026-12-06

Subject: census category 1 (`divergence-census-2026-12-06.md`) —
2,047 diverged entries, all Fail vs reference Pass
(`pipeline.monolithic.sampler` 1,103 +
`pipeline.shader_object_unlinked_spirv.sampler` 944;
`view_type.2d` 1,921 + `view_type.2d_unnormalized` 126), the
only cluster in the run-14 ledger with no local reproduction.
The census, written before the fix batch landed, records the
representative as passing on whss5 and lists the CI toolchain
(clang + libstdc++ vs local libc++) as the standing suspect.

**Verdict: REPRODUCED locally, and the mechanism is the batch
item-5 mechanism.** The sampler family shares the root cause of
census categories 3/7 (texture swizzle / image view): the sim
tex service's fixed 64-entry process-global sampler-function
cache returned NULL once full; the FS tex op then faulted the
warp, and the draw wrote nothing. The fix that retired it is
already landed — fork `e6157cf` (LRU eviction in
`lp_lgpu_tex.c`), proven by the bisect below. The cluster was
never CI-specific and never a toolchain effect: every prior
local characterization ran cases singly or in small sets, and
a fresh process per run never accumulates the 64 distinct
(texture, sampler) functions that fill the table. CI's
250-case chunks do. No code was changed by this program; no
push, no CI run. All runs used the harness's CI shape
(`run_arm.py`, chunk-size 250, jobs 4,
`MESA_SHADER_CACHE_DISABLE=true`) with the full
`--ld-library-path` (Mesa prefix + LLVM libc++ dir).
Evidence: `/Local/chenpeng/sampler-repro/` on whss5.

## Step 1 — current tip (fork `95fce84`): no reproduction

The installed prefix was rebuilt + reinstalled from the
pristine tip first (tree verified clean).

- (a) The census representative
  (`pipeline.monolithic.sampler.view_type.2d.format.d16_unorm.address_modes.all_mode_clamp_to_border_opaque_white`)
  singly: **Pass** — as in every prior characterization.
- (b) The full 2,047-case set, sim arm, CI chunking:
  **2,047 Pass / 0 Fail** (9 chunks). The cluster does not
  reproduce on current code even in-process.

## Step 2 — pre-batch control (fork `a6e2589`): REPRODUCED

`a6e2589` is the code the run-14 CI actually ran. Built in a
scratch clone + scratch build dir under
`/Local/chenpeng/sampler-repro/` with the main build's exact
option set (the build-tree libzstd path patch applied to the
scratch `build.ninja`, as in the main tree). Full 2,047-case
set, same harness shape:

- **855 Pass / 1,192 Fail.** By parent: monolithic 610,
  shader_object_unlinked_spirv 582. By view: 2d 1,176,
  2d_unnormalized 16. Every failure's qpa verdict is
  `Fail / Image mismatch`.

Chunk-composition discriminators, all at `a6e2589`:

- Five failing cases picked across the chunks each **Pass
  singly** (fresh process). Same code, same cases — the
  verdict is a property of the process neighbourhood, not of
  the case.
- deqp-vk executes a caselist in **test-tree order, not file
  order** (read from the chunk qpas). In chunk 0 the first
  failure sits at executed position 96; the tracked case
  (`…d24_unorm_s8_uint…all_mode_clamp_to_border_custom_0000`,
  file index 65) executed at position 232 and Failed. With
  only its 65 file-order predecessors in the process it
  executes last and Passes (K-sweep K=10…65: all Pass) — that
  predecessor set builds fewer than 64 distinct sample
  functions.
- Prefix sweep in true execution order (chunk-0 execution
  prefix + the tracked case): the tracked case **Fails at
  every prefix length 100 / 150 / 200 / 232**, while the Pass
  count plateaus at ~97 — the cases whose (texture, sampler)
  functions were among the first 64 built in the process keep
  passing; every later case needing a new function fails.
  Fails grow with prefix length (5 / 54 / 104 / 136 in the
  prefix runs; 153 in the full chunk).
- Two composition runs that placed the tracked case first /
  last in the *file* both Failed — tree-order execution puts
  it late in both, as the qpas confirm. File position is not
  the variable; accumulated distinct functions are.

### Bisect — the retiring fix is `e6157cf`

Chunk-0 sample (the first 250 ledger cases) at the two
commits bracketing the tex-cache change, same scratch tree:

| build | chunk-0 sample |
|---|---|
| `a6e2589` (subset of the step-2 full run) | 97 Pass / 153 Fail |
| `607e451` (parent of `e6157cf`) | 97 Pass / 153 Fail |
| `e6157cf` | **250 Pass / 0 Fail** |

`e6157cf` — "evict LRU instead of failing when the sampler
cache fills" — touches only `lp_lgpu_tex.c` (+18/−6). The
intermediate batch commits (`c042bc3`, `3115eb2`, `f604216`,
`5ffe40d`, `607e451`) are collectively cleared by the
`607e451` endpoint: the sample fails there exactly as at
`a6e2589`.

## Step 3 — CI-toolchain build: not run (not needed)

The program stops at the first decisive step. The toolchain
hypothesis is refuted as the cause by step 2 itself: the
failure reproduces on whss5 with the local toolchain
(clang 20.1.8 + libc++). CI's clang-20 + libstdc++ was never
the variable.

## Step 4 — characterization

Mechanism chain, at `a6e2589` source:

1. `lp_lgpu_tex.c`: `lp_lgpu_tex_get_fn` memoizes JIT-compiled
   sampler functions in a **process-global fixed table of 64**
   (`LP_LGPU_TEX_CACHE_SIZE`), keyed by (sample_key, tex_unit,
   samp_unit, texture state, sampler state). A miss with a
   full table **returns NULL** ("the cache is model data, so
   it never grows").
2. `lp_lgpu_fs.c` (`lp_lgpu_fs_tex_op`): a texture op whose
   (image, sampler) group needs a new function gets NULL and
   the callback **returns false**.
3. `lp_lgpu_interp.c`: a tex-op callback returning false is
   `FAULT()` — **the warp faults** and its fragments never
   write color.

Image-level differential (tracked case, 100-case execution
prefix composition, direct deqp-vk run with
`--deqp-log-images=enable`, sim arm at `a6e2589`):

- Result image, 64×64: **uniform (99, 148, 237, 255) at all
  4,096 texels** — exactly the test's clear color
  (`vktPipelineClearUtil.cpp`: `Vec4(0.39, 0.58, 0.93, 1.0)`).
  Error mask: all 4,096 texels marked different.
- The divergence is therefore **missing output, not wrong
  sampled values**: no texel contains sampled data at all.
  The faulted draw leaves the cleared image untouched.
- Control at `e6157cf`, identical composition: the case
  Passes ("Result image matches reference"); 101/101 Pass.

Component attribution: the sim's **tex service**
(sampler-function cache policy), with the FS tex-op's
fail-hard contract turning a cache miss into a warp fault.
Not the translator's tex lowering and not sampler-state
semantics — singly, every one of these cases samples
correctly — and not an ICD or toolchain difference.

Why the ledger and the local counts differ: failure needs a
chunk process that accumulates 64 distinct sample functions
before the case's own function is requested, so the failing
subset is neighbourhood-dependent. Run 14's own gate subset
(CI-produced, `agg14/subset-sim.jsonl`) shows the same code
at 117 Fail / 85 Pass over 202 sampler cases; locally at
`a6e2589`, in sampler-only chunks, 1,192 of the 2,047 ledger
cases fail and 855 pass. Neither count is a property of the
cases.

## Disposition

Census category 1 is the same defect as categories 3/7, and
its fix is already in the current tip: `e6157cf` removes the
failure mode rather than raising the threshold (on a full
table the LRU evicts and builds; NULL is no longer returned
for a new configuration), so no chunk neighbourhood can
re-trigger it. The 2,047 entries are expected to retire at
the next recount; the recount — a push decision, not part of
this program — remains the final arbiter, as for the other
batch retirements. Nothing in this program's scope remains
untested.
