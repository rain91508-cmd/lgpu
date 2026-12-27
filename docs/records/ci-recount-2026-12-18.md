---
kind: audit
date: 2026-12-18
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-18 (CTS Phase 1 run 50389254657)

Recount of the pushed variant-envelope stack — B-RT + B-ZS,
B-EPI + B-OCC and the pack-substrate fix (lgpu `f5973c7`,
mesa_ref `6871dc5d7c7b84dd9255505fa4d0004d3cfccc3d`,
gate=all, 20 shards):
https://github.com/rain91508-cmd/lgpu/actions/runs/50389254657
(spike lgpu-dev `6812514` is not a CI input; recorded for the
stack's completeness.)

All 20 shards uploaded both artifacts (44 artifacts in
total); no shard was lost and no recovery dispatch was
needed. The run's conclusion is "failure" — the gate=all
baseline-drift gate firing on the drift itemized below.

## Aggregate verdict

Local re-aggregation (run-15 procedure: `aggregate.py` over
the staged shard artifacts) reproduces the CI aggregate
job's own outputs byte-for-byte (md5-identical
aggregate-summary.json `abc86e4725b9aa19d9a4198bf597c326`,
full-diff.json `3b624c5f3518c51569aafa3fe5649e2e`, and all
three proposed-baseline files). No merge was necessary —
the verdict below is the main run's own 20 shards.

- Merged 1,788,404 ref results and 1,788,404 sim results.
  Reference arm: 0 unexpected, 0 flaky, and zero verdict
  movement against the Dec-17 recount. **NOT-RUN-MISSING:
  0** — run + not-run-with-reason reconciles to the full
  mustpass (3,247,552 cases).
- Coverage ledger, Dec-17 recount → this run: PASS-ON-LGPU
  343,014 → 642,937; PASS-VIA-FALLBACK 473,708 → 173,724;
  DIVERGED 264 → 325 (see the diverged ledger — the +61 is
  a STOP, not a ledger entry); REFERENCE-FAILS 2 → 2 (the
  proposed ref-fails file is header-only — no new
  reference failures); NOT-IN-SCOPE-YET 1,459,123,
  UNSUPPORTED-FEATURE 971,416, SKIPPED-BY-CURATION 25 —
  unchanged. The two pass classes plus DIVERGED sum to
  816,986 in both runs.
- Sim translations: 452,931 translated / 4,830,477 declined
  (Dec-17) → **1,492,291 translated / 675,606 declined**.
- The sim arm's entire verdict movement in this run is
  Pass → Fail on exactly 61 cases. There is no other
  movement in either arm.

## Diverged ledger — 325 cases: the standing 264, plus 61 NEW divergences (STOP)

The standing set is intact, set-verified both directions:
the 264 baseline cases (defect-13's 260 + the 4
fragcoord_msaa) all continue with identical verdict pairs;
none left. (Their decline profiles moved with the envelope:
116 of the defect-13 set now record `xlate` declines before
the crash and 72 now record none, against 188 recording
variant declines in Dec-17 — accounting reach only;
verdicts unchanged.)

The other **61 cases are new executed divergences, outside
the standing ledger, and are recorded here as a STOP —
they are not explained, not ledgered, and not absorbed
into the baseline (see Baseline disposition):**

- **60 cases** —
  `pipeline.{fast_linked_library, monolithic,
  pipeline_library, shader_object_unlinked_spirv}.extended_dynamic_state.*.color_blend_dual_index_0`
  (16 / 16 / 16 / 12 per pipeline form), all (Pass,Fail).
  In Dec-17 every one declined only on
  `variant_blend_enable` (×1–2), translated 0, and Passed
  on the native fallback. In this run they translate
  (t=1–2) with zero declines and Fail. The split inside
  the family is exact: the 60 `color_blend_dual_index_1`
  siblings also execute (none declines) and Pass — the
  failure is specific to dual-source blending with the
  second source at index 0, admitted when B-EPI retired
  the blend_enable refusal. The wider dual-source
  population remains mostly unadmitted (of 32,312
  `dual_source`-named cases, 24,428 still decline); this
  family is the exception that was admitted, and its
  results are wrong.
- **1 case** —
  `pipeline.monolithic.pipeline_cache.robustness2.uniform`
  (Pass,Fail). In Dec-17 it declined on
  `variant_cbuf_format` ×2, translated 0, Passed via
  fallback; in this run it translates (t=4) with zero
  declines and Fails — admitted by B-RT's format-class
  opening.

Neither group belongs to the standing ledger (the
defect-13 set is exact and disjoint; the fragcoord four
continue separately) nor to the documented MS-instability
families: these are not multisample shapes, they were
stable fallback Passes in Dec-17, and the failure follows
the gate openings that admitted them, across a whole
family at once. Root-causing them is a follow-up item for
the envelope landings, not a recount judgment; what the
recount establishes is the set, exactly.

Executed DIVERGED outside the standing ledger is
therefore **61, not 0** — the first recount in which that
line does not close.

## Declines ledger — 473,896 cases → 173,840; every movement reconciled

Decline-class transitions (Dec-17 → this run) close
exactly, with **zero declining-set entrants and zero
true-new declines** (every case declining now already
declined in Dec-17):

| Dec-17 class | → free | → variant | → xlate | total |
|---|---:|---:|---:|---:|
| variant-only | 300,056 | 1,220 | 161,533 | 462,809 |
| both | 0 | 0 | 917 | 917 |
| xlate-only | 0 | 0 | 10,170 | 10,170 |

- **Variant kinds collapse to one refused class.**
  463,726 cases / 4,818,897 events → **1,220 cases /
  5,133 events**, all of it `variant_cbuf_format`. Every
  other kind records 0 — zsbuf, depth, nr_cbufs,
  cbuf_samples, colormask, blend_enable, blend_logicop,
  occlusion, alpha_to_coverage all retired by the
  envelope landings; `variant_min_samples` records 0 (its
  strictly-between remainder is unreachable from lvp, per
  item 6). The 1,220 remaining cases are **all**
  B10G11R11_UFLOAT_PACK32 — the single non-PLAIN layout
  class the B-RT landing refused (the local differential's
  4 holdouts were the local universe's slice of this
  class; CI's census of it is 1,220 cases: 297 in each of
  the four `pipeline.*.blend.dual_source.format` forms,
  22 `api.image_clearing`, 6 `draw.renderpass`, 4
  `image.device_scope_access`). In Dec-17, 1,184 of them
  carried {blend_enable, cbuf_format, colormask}; the
  dimensions around the format refusal have now cleared,
  and the format class is the sole remaining variant
  refusal. All 1,220 Pass on the fallback.
- **The xlate growth is unmasking, exactly.**
  `xlate` 11,087 cases / 11,580 events → **172,620 cases /
  670,473 events**. Of the 172,620 carriers, 161,533 were
  variant-only in Dec-17 and 917 carried both kinds; the
  remaining 11,087 are the Dec-17 non-variant set itself,
  carried whole. Cases decline-free in Dec-17 that decline
  now: **0**. The translation gaps were always underneath
  the variant refusals; the envelope opening exposes them.
  (The landings' local differentials show the same
  mechanism at local scope: the local xlate population
  grew 10,599 → 11,523 → 14,871 across B-RT+B-ZS,
  B-EPI+B-OCC and the pack landing.)
- **Leavers bridge.** The 300,056 cases that left the
  declining set are exactly the PASS-ON-LGPU gain:
  299,923 converted to decline-free Passes, plus the 72
  defect-13 accounting leavers and the 61 new diverged
  cases above (299,923 + 72 + 61 = 300,056; and
  PASS-VIA-FALLBACK's movement is −299,923 − 61 =
  −299,984, exact). Against the envelope items' computed
  convertible ceiling of 462,809 variant-only cases:
  300,056 left the declining set (299,923 converted, the
  61 diverged, and 72 defect-13-set members), 161,533
  moved to xlate (116 of them defect-13-set members —
  the ceiling population and the diverged set overlap on
  those 188 accounting cases), and 1,220 remain
  format-refused.

## Pack-substrate fix — no verdicts changed, as predicted

The fix removed a latent plain-store pack difference
(A2B10G10R10 / R5G6B5) that no local case exercised. The
CI data confirms the prediction: across the 55,049 cases
whose names carry those format tokens, sim verdict
movement is Pass → Pass 21,926 and NotSupported →
NotSupported 33,123, and nothing else; none is in the
diverged set. The one format-gate diverged entrant
(robustness2.uniform) carries no pack-format token and
was blocked by the format *gate* in Dec-17, not by a pack
difference. No verdict change in this run is attributable
to the pack fix.

## Baseline disposition

**The baselines are NOT rewritten from this run.** The
standing close-out guardrail rewrites the baselines when
every movement is explained; this run's diverged movement
is not — recording the proposed diverged file would enter
the 61 new divergences as expected state. The declines
baseline is held with it: the pair is recorded from a
recount whose movements are explained, and this recount's
are not, even though the declines movement itself
reconciles exactly (above). `lgpu-sim-diverged.txt` (264
entries) and `lgpu-declines.txt` (473,896 entries) remain
at the Dec-17 recount's state; `lgpu-ref-fails.txt` is
unchanged (no new reference failures). This recount's
commit is the record only, LOCAL ONLY, on the user's
instruction for this run; the push awaits their word.

State of record: `/Local/chenpeng/ci-recount3/RESUME.md`;
aggregation outputs in `/Local/chenpeng/ci-recount3/out/`;
analysis scripts `analyze.py` / `analyze2.py` /
`analyze3.py` there. (Staging note: the local VM's
ssh-tunnel unit was in a proxy-reset restart loop during
this recount; artifacts were staged over an equivalent
manual tunnel. CI itself was unaffected.)
