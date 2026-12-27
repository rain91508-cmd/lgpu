---
kind: landing
date: 2026-12-06
topic: mandelbulb-gate-instability
queue-id: none
blocks: []
supersedes: []
---

# Mandelbulb sim-gate instability — diagnosis (2026-12-06)

Diagnosis of the gate caveat recorded in
`fix-batch-2026-12-06.md`: from fix-batch item 4's verification
onward, the Mandelbulb SIM-mode gate render became nondeterministic
on whss5 — ~1,800 of 480,000 pixels taking the shader's constant
miss color in stamp-sized clusters, plus an intermittent segfault
inside `lp_lgpu_warp_run_slice_impl`. Diagnosis only; no fork or
lgpu code changed. All experiments ran in a scratch copy/build
under `/Local/chenpeng/mandel-diag/`; per-run records in
`mandel-diag/runs/summary.txt` there.

## Verdict

**(a) — a real defect in the sim's FS interpreter path, introduced
by fix-batch item 3 itself (fork `5ffe40d`).** The batch record's
framing — "a latent FS-path fragility triggered by machine state,
not a batch change" — is **refuted**: the defect is item 3's
killed-mask seeding, its expression is program- and
scheduling-dependent, and every pre-item-3 commit is golden under
every condition tested, including load ~18. Not (b): no llvmpipe
contract is violated by the rasterizer; the sim's own interpreter
mis-executes its own program. Not (c): load modulates the
expression but does not cause it — the tip faults at load 2.4 and
renders golden at load 17.9 on pre-batch code. Not (d): the gate
app is a fixed renderer; the same binary renders the golden with
the reference arm and with pre-batch sim builds.

## Mechanism

Fork `5ffe40d` (batch item 3, the vertex_input fix) changed one
line in the C warp interpreter's fresh-launch path
(`lp_lgpu_warp_run_slice_impl`, `lp_lgpu_interp.c`):

```c
killed = w->initial_dead;   /* was: killed = 0 */
```

The intent was narrow — suppress born-dead helper lanes'
side-effecting stores (their SSBO stores were landing and
corrupting vertex_input results). But the interpreter's `killed`
mask gates **every** store class uniformly: integer stores
(opcode 0x23), FP stores (0x27), and AMOs. The translator demotes
every cross-block SSA value and every phi to a stack slot in the
entry block (`lp_lgpu_nir.c`), so a lane's *private data flow* —
phi edge copies, spills, the raymarcher's state — travels through
the same store instructions as its global side effects. From
`5ffe40d` on, a born-dead helper lane's stack-slot stores silently
do not land, while its loads are **not** gated. The lane reads
whatever the slot previously held and computes on garbage for the
rest of the warp.

The per-thread FS stack arena (256 KiB × 32 lanes, allocated once
per rasterizer thread, never re-zeroed) decides what "garbage"
means for a given stamp, which is the whole nondeterminism:

- **Accidentally correct** — the slot's previous warp (same
  thread, earlier stamp) wrote the same value (much of the
  demoted state is uniform across warps: param/cbuf-derived
  pointers). The render is golden despite the defect. This is
  how item 3's own morning gate run stayed byte-exact.
- **Runaway** — a poisoned value feeds the raymarch loop nest;
  the warp never converges, burns the interpreter's
  32M-step cap (`MAX_WARP_STEPS`), and faults. A faulted warp
  never commits, so its stamp keeps the clear/miss color. This
  is the wrong-pixel mode at the batch tip (program from item 4,
  `607e451`).
- **Segfault** — a poisoned slot holds 0 (first use of the arena
  region, or a predecessor that left 0); the lane forms a NULL
  base pointer and dereferences it. The interpreter's
  `translate()` is identity addressing with no bounds validation
  outside the SLM aperture, so the wild guest address hits host
  memory directly. This is the dominant expression with the
  pre-item-4 program.

Wrong-pixel signature, tip builds: 231–237 faulted warps per bad
render; wrong pixels are whole/partial 4×4 stamps, all exactly
the miss color `0d121fff`, inside the bulb region; two bad runs
share a stable core of 1,803 wrong pixels (stamps whose helper
lanes' slot dataflow is load-bearing under every scheduling),
plus a 16–38 px scheduling-dependent fringe. Faulting renders
take 80–100 s vs 12 s golden (the step-cap burn). Fault words
match the program dump exactly (237/237) — fetch and the program
buffer are intact; every fault is the step cap.

Segfault forensics at `5ffe40d` (LD_PRELOAD backtrace shim;
no gdb on whss5): SIGSEGV at address **0x8**,
`memcpy` ← `lp_lgpu_warp_run_slice_impl` ← `lp_lgpu_warp_run` ←
`lp_lgpu_frag_func` ← `lp_rast_shade_quads_mask_sample` — the
batch's reported crash site. Wild-access capture (scratch
instrumentation aborting on non-SLM accesses below 16 MiB): the
faulting instruction is `lwu t4, 8(a4)` at pc 4020; lanes
{1,4,5,6,7,13} hold a4 = 0 while the other active lanes hold the
correct uniform pointer — a4 was loaded at pc 4004 from a
lane-private stack slot whose producing store never landed. The
zero lanes map to the stamp's top-right pixels — the
hypotenuse-side born-dead helpers of a partial-coverage stamp.

## Decisive controls

Bisect (scratch builds of the batch commits, default threads,
cold shader cache per run):

| commit | result |
|---|---|
| a6e2589 (pre-batch origin) | golden, 0 faults, 12 s (also at load ~17.9) |
| c042bc3 (statistics fix) | golden |
| 3115eb2 (item 1) | golden |
| f604216 (item 2) | golden |
| **5ffe40d (item 3)** | **SIGSEGV ~3 s, reproduced 3/3 (incl. LP_NUM_THREADS=1)** |
| 607e451 (item 4) | 231 step-cap faults, wrong render |
| e6157cf (item 5) | 235 faults |
| db706b0 (tip) | 231–237 faults in 7/7 controlled runs (MT and LP=1/2), plus the batch closing gate |

A/B mechanism proof (scratch instrumentation: stores whose
target lies in the executing lane's own stack window are exempt
from killed gating; everything else identical):

- At `5ffe40d` with the exemption: **golden, 0 faults** (the
  build crashes without it).
- At the tip `db706b0` with the exemption: **golden, 0 faults,
  3/3 runs**; the identical binary with the exemption disabled:
  wrong render, 233–235 faults, 2/2 runs.

Thread-count controls at the tip: `LP_NUM_THREADS=1` and `=2`
still fault (233 each) — not a cross-thread race. The shared
state is intra-warp (the killed mask vs the lane's own stack),
plus the per-thread arena's stale contents across warps.

One inconsistency in the batch record is flagged, not resolved:
its "pristine HEAD" re-check (`gates-head.log`) produced md5
`3f45287e`, byte-identical to the item-4 build's log — under this
diagnosis a genuine `5ffe40d` build expresses as crash/runaway
with the old program, so that re-check's build provenance is
doubtful. It does not affect the verdict: the scratch bisect
used two independent `5ffe40d` builds, both crashing.

## Interaction check — are the batch and earlier CTS verifications cleared?

- **Run-14 baselines and everything recorded in CI**: produced
  with fork `a6e2589`, which predates the defect. **Unaffected.**
- **Statistics-fix verification (`c042bc3`) and all pre-batch
  verifications**: pre-defect builds. **Unaffected.**
- **Batch items 1–2**: verified on pre-`5ffe40d` builds.
  **Unaffected.**
- **Batch item 3 (vertex_input, 658)**: its passes *are* the
  intended half of the gating change — suppression of helper
  lanes' global/SSBO stores. The fix shape below preserves that
  half exactly. **Stands.**
- **Batch items 4–6**: verified on builds containing the defect.
  The defect's failure direction is one-way — a starved slot
  load yields a fault (CTS Fail/Crash) or wrong values (Fail);
  it cannot manufacture agreement with the reference arm, so it
  cannot have produced a false Pass in any set verified green.
  Every fixed set was run in full locally and re-run green at
  close-out. **The verdicts stand.** Residual caveat, stated
  plainly: expression depends on stamp coverage and stale slot
  contents, so a borderline FS-heavy case could in principle
  pass locally yet fault under different scheduling; the CI
  recount already owed for the batch is the final arbiter, as
  planned. Until the fix lands, local verifications on builds
  ≥ `5ffe40d` should be treated as suspect for FS-heavy cases.
- The other four gates (triangle, texquad, SAXPY, reduce)
  stayed byte-exact throughout: their shaders are small,
  full-coverage, and do not route helper-lane dataflow through
  stack slots — consistent with the mechanism, not evidence
  against it.

## Fix shape (described, NOT landed)

Gate side effects, not data flow. In the interpreter, the
killed-mask gate must apply only to memory operations that leave
the lane: global/SSBO/image stores and AMOs. Stores into the
executing lane's own stack frame must always land for active
lanes, exactly as loads already execute ungated.

Concretely: the shims know their stack arenas (FS:
`lp_lgpu_fs_stack_base`, `LP_LGPU_FS_STACK_PER_LANE`; CS/VS
analogues). Record the arena base and per-lane stride on the
warp state — the `slm`/`slm_size` fields are the precedent —
and in the store cases (opcodes 0x23/0x27) exempt a store whose
effective address lies inside the executing lane's own region
`[base + l*stride, base + (l+1)*stride)`. AMO gating is
unchanged (AMOs never target the stack). The range must be read
from the warp state, not a hard-coded constant, so it composes
with the cooperative-matrix fix (frame-size-aware stack
allocation, diagnosed separately), which changes arena geometry.

The same change must be mirrored in the block model's SH copy
of the interpreter (`blocks/sh/`), which received item 3's
seeding by mirror (lgpu `73b3ba4`); G5 keeps the two copies
semantically identical, so the fix lands in both or neither.

Expected effect: the Mandelbulb gate returns to byte-exact
determinism (the exemption prototype above is golden 4/4 across
the two affected commits), item 3's vertex_input retirement is
preserved (global stores stay gated), and no CTS verdict
recorded before item 3 changes.

## Disposition

Diagnosis complete. The fix is a small, well-scoped interpreter
change plus its SH mirror; landing it, and re-running the owed
push + CI recount, are separate decisions for the user.

## Landing (2026-12-06)

The fix shape above is landed: fork `95fce84` (interpreter +
FS/CS/VS shims), lgpu `83e998b` (SH mirror, G5). Local commits
only; no pushes.

Mechanism as implemented: `stack_base` / `stack_stride` on
`lp_lgpu_warp_state` (next to `slm` / `slm_size`), bound by
each shim to the arena it provisioned -- FS: the thread-local
arena (256 KiB/lane); CS: the per-warp slice of the workgroup
arena at the frame-size-provisioned stride of fork `3108963`;
VS: its fixed arena. In the interpreter, a new `in_own_stack()`
test in the store cases (0x23 integer, 0x27 FP) exempts a store
whose target lies wholly inside the executing lane's own window
`[base + l*stride, base + (l+1)*stride)` from the killed gate;
all other stores and AMOs gate exactly as before, so item 3's
vertex_input semantics (born-dead lanes' side-effecting stores
suppressed) are preserved by construction. The SH copy carries
the identical fields, helper and store changes; the shell binds
them at its four launch sites (v1 VS, v1 FS, per-slot VS/FS,
CS with its per-warp slice of the CS arena). Nothing is
hard-coded: both copies read the geometry from the warp state,
so the exemption tracks whatever arena geometry the shim
provisioned, frame-size-aware CS stacks included.

Verification (fixed build, cold shader cache throughout):

- Mandelbulb sim gate: 10/10 consecutive renders byte-exact
golden (md5 e05bda4d...), default thread count, 10.7-11.2 s
each (the faulting shape took 80-100 s), zero interpreter
faults; plus one LP_NUM_THREADS=1 render, golden, zero
faults. The other four gates byte-exact in both modes
(triangle c04b34ff, texquad 0904bd97, SAXPY 9b86fc53,
reduce 62778836).
- vertex_input (item 3's set): 658/658 Pass, 0 declines --
the intended half of the seeding is intact.
- FS-heavy sets verified on defect-containing builds during
the batch, re-run in full on the fixed build: GLSL 789/789,
texture swizzle 871/871, image view swizzle 208/208, pipeline
residue 27/27, statistics 333/333 -- all Pass.
- CS cross-checks: SLM explicit layout 1,176/1,176, coop
matrix 30/30 -- all Pass. LGPU_ACCT across every re-run set:
4,098 translations, 0 declines (unchanged).
- Block chain (run_m5.sh, cold roots): full PASS, 342
check-ok. The comp5 rtquery capture step -- which segfaulted
3/3 on fork db706b0 (the same defect in the SH copy) -- now
completes, render md5 dd9cc4b6 == golden. (One stale-state
note: the chain's M4 Spike-differential checker copies into a
fixed workdir under the default m4-runs root and cannot
tolerate a pre-existing tree; the first chain attempt stopped
there on a leftover from an earlier run. The stale run-output
roots were cleared and the chain re-run cold; no code was
changed for this.)
