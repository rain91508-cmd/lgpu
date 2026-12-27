---
kind: landing
date: 2026-12-07
topic: handle-boundary-fix
queue-id: none
blocks: []
supersedes: []
---

# Companion-shader handle boundary — Fix A + Fix B landing (2026-12-07)

Landed under the user's approval of the diagnosis
(`handle-boundary-diagnosis-2026-12-07.md`). Fork commit
`2c2968b` on lgpu-sim (over a6dba3f), one file
(`lp_lgpu_nir.c`, +152/−35). No pushes, no CI. All runs below are
the sim arm at the landing build unless stated otherwise.

## What landed

**Fix A (general form).** In `collect_tex_handles`, a handle seed
with real uses no longer declines outright. When
`trace_handle_def(seed)` succeeds, the seed and every def on its
trace chain are cleared from the plumbing set
(`unforce_handle_chain`), so `emit_instr` materialises them as
ordinary values — the cbuf base address and the constant offsets
on it. Slot resolution is untouched: it re-traces each handle src
independently of the plumbing set, and handle consumers keep
reading param-area slots, never the materialised value. When the
trace fails, the variant still declines with the original reason.

Two construction details beyond the diagnosis's sketch:

- *Repair pass.* Un-forcing a chain makes its instructions real,
  which hands a non-plumbing use to defs that only ever fed the
  chain (the constant addends). A repair loop — recount uses,
  un-force any plumbing def that gained a non-plumbing use,
  repeat to a fixed point — restores the erasure invariant, and
  a final re-check asserts it over the final plumbing set (a
  violation would fail the variant with a distinct reason,
  "tex handle plumbing invariant violated"; it never fired in
  any run below). The diagnosis's "holds by construction" is
  therefore made explicit rather than assumed.
- The use counting is factored into `count_handle_uses`, shared
  by the fixed point, the repair, and the re-check. The un-force
  is gated on the old rejection condition
  (`handle[d] && uses_nonplumbing[d] > 0`), so any program that
  translated before keeps the identical plumbing set.

**Fix B.** `nir_intrinsic_bindless_image_sparse_load` joins
`is_bindless_image_intrinsic`; its handle src now counts as
plumbing, and the sparse intrinsic declines in the main walk
("intrinsic outside S2 subset") instead of masquerading as a
handle problem.

No encoding, param-layout, interpreter, shim, or block-model
change — as the diagnosis priced it, the translator exists only
in the fork (verified: no copy of the prepass exists in the lgpu
block model).

## Verification

### The reason is gone

A REASON-instrumented build of the fixed tree (the census
instrumentation re-applied to a scratch clone; never for landing)
ran the full measured incidence population — all **7,509 cases**
that carried "tex handle def used outside tex" at a6dba3f,
reconstructed from the diagnosis's six sets. Result:
**0 events** with the handle token. Every remaining decline in
those cases carries a named successor token (events):
`intrinsic_outside_S2_subset` 3,672 (the sparse wall, post-Fix-B),
`image_op_on_MS/subpass_image_outside_subset` 1,236,
`shadow/sparse_tex_outside_S3_subset` 1,151,
`tex_op_outside_S3_subset` 1,142,
`tex_table_build_failed` (publish) 780,
`tex_src_outside_S3_subset` 442,
`image_op_outside_subset` 169, `image_size_query_outside_subset`
116, and `tex_handle_chain_does_not_bottom_out` 12 (shaders that
previously died in the prepass now reach resolution and fail its
trace — a second chain shape in the same shaders, named and
counted). ACCT audit clean: no case in any set below changed
verdict, and no retirement was achieved by substitution — the
retirements below are cases whose decline count reached zero.

### Per-set results (stock landing build vs the diagnosis's
### a6dba3f baselines)

| set | cases | verdict changes | state changes | full retirements |
|---|---|---|---|---|
| census-incidence (bounded) | 15,063 | 0 | 194 | 194 |
| image.atomic_operations | 4,636 | 0 | 2,824 | 728 |
| view-index (baseview) | 415 | 0 | 0 | 0 |
| image load/store probe (imggap) | 834 | 0 | 742 | 742 |
| image_size probe (imggap2) | 181 | 0 | 0 | 0 |
| pipeline suspects | 858 | 0 | 22 | 4 |
| **total** | **21,987** | **0** | | **1,668** |

All 21,987 cases Pass. Full retirements are counted on the
diagnosis's sole-blocker basis (6,983 sole-blockers across the
sets). Cross-check: the instrumented run counts 1,669
decline-free incidence cases against the stock build's 1,668
retirements — agreement within one case of attribution slop
between the two builds' runs.

Extra translated-program sample: the CS unit's image_store set
(5,138 cases, istore64 vstore5138 baseline) — 738 further full
retirements in that family (overlapping the imggap probe, not
additive), 0 verdict changes, 0 regressions.

### The delta against the diagnosis's 6,023 expectation

1,668 retired in full; **4,355 sole-blockers did not**, because a
successor gate stands behind the handle reason in the same
shader — the first-failure caveat the diagnosis flagged, larger
in the census set than its estimate assumed. Composition:

- Census set: 3,735 expected, 194 retired. The glsl texture
  block's shaders are pure-A at the prepass, but behind it they
  stand on the S3 tex gates — offset srcs (`tex_src`), txd/grad
  ops (`tex_op`), and the shadow/sparse gate. Those are separate
  census features (tex_offset, derivatives, tex_shadow_sparse);
  this landing removes the handle reason from all of their
  events, and their cases now decline on the tex gates alone.
- Atomic normal class: 1,344 expected, 728 retired; the other
  616 move to mixed successors (image_op / image_size / S3 /
  publish components in the same cases).
- View family: 90 expected, 0 retired — every one moves to the
  MS/subpass image gate at identical per-case counts.
- Probes: imggap retired in full as expected (742);
  image_size's 108 sole-blockers move to the image_size_query
  gate; suspects' 4 retired.
- The 1,220 sparse_read cases move to the sparse wall, as the
  diagnosis projected (the atomic sparse wall now stands at
  1,740 cases: 1,220 sparse_read on the sparse intrinsic +
  520 sparse_img on the publish refusal, whose 780 events are
  unchanged).

### Zero-regression evidence

- The 6,407-case regression sample (istore64 vregress baseline
  at a6dba3f): **state-identical** — 0 verdict changes, 0
  translation-state changes, all Pass.
- Across all sets above plus store5138 (33,390 case-runs in
  total): no case that was fully translated declined, no verdict
  worsened, DIVERGED stays 0.
- One anomaly, characterised: 18 multisample cases in the
  suspects set show ±1 decline-count wiggles against the
  a6dba3f baseline (both directions; all stay at 0 translated,
  all Pass, none ever carried the handle reason). A same-build
  re-run of the set is bit-identical (0 changes), so the fixed
  build is deterministic; the wiggles are the decline census's
  documented chunk-composition sensitivity, with the four
  push_descriptor retirements in shared chunks as the changed
  chunk-mates.
- Demo gates byte-exact in both modes at the standing goldens:
  triangle c04b34ff…, texquad 0904bd97…, fractal e05bda4d…,
  saxpy 9b86fc53…, reduce 62778836….
- Block chain not run: no block code was touched.

## Record correction carried in

The diagnosis's correction to the iatom landing record stands
and is restated here so the record set carries it: the atomic
family's incidence for this reason at a6dba3f is **2,824 cases**
(r32 1,768), not the 2,028 the iatom record implied; its event
total (5,648) and the r64 case count (1,056) reproduce exactly.
This landing's atom4636 diff is consistent with the corrected
figures (2,824 state changes = the full incidence set).

## Decline total

By the standing census-model arithmetic (not a fresh universe
run): ≈43,206 − 1,668 = **≈41,538 cases** still declining. The
reason's 12,753 events are eliminated; the successor landscape
is now headed by the sparse wall, the S3 tex gates
(offset/txd/shadow-sparse), the MS/subpass image gate, and the
sparse-image publish refusal.

## Tips

- fork lgpu-sim: **2c2968b** (over a6dba3f)
- lgpu master: this record on top of 41053d9
- Evidence: /Local/chenpeng/handlefix/ (runs, statediffs,
  caselists), /Local/chenpeng/handle-diag/runs/incfix +
  runs/probefix (instrumented-build runs).
