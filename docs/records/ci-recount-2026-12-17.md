---
kind: audit
date: 2026-12-17
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-17 (CTS Phase 1 runs 50102568627 + 50120266438)

Recount of the pushed gates stack — items 6–9, the load_output
family and the shader-cache fix (lgpu `55464d6`,
mesa_ref `adfaefa8cff4a21cc7bb9069d156ed749d5b8eca`,
gate=all, 20 shards):
https://github.com/rain91508-cmd/lgpu/actions/runs/50102568627
(spike lgpu-dev `6812514` is not a CI input; recorded for the
stack's completeness.)

Shard 18 of the main run was lost to a runner termination
(the log shows "The runner has received a shutdown signal",
exit 143, ~10 minutes into its reference arm; no artifacts
were uploaded). It was recovered through the workflow's own
documented route — a second dispatch with shards=18, run
50120266438, same mesa_ref, gate=all — and this recount merges
that run's shard-18 artifacts with the main run's 19 shards,
per the workflow header's rule that a partial run is merged
from the shard artifacts, not from its aggregate. All shard
jobs and both aggregate jobs show "failure" — that is the
gate=all baseline-drift gate firing on the drift itemized
below. No other shard was lost.

## Aggregate verdict

Local re-aggregation (run-15 procedure: `aggregate.py` over
the staged shard artifacts) over the main run's 19 shards
reproduces the CI aggregate job's own outputs byte-for-byte
(md5-identical aggregate-summary.json, full-diff.json, and
all three proposed-baseline files). The verdict below is the
20-shard merge (19 + the recovered shard 18).

- Merged 1,788,404 ref results and 1,788,404 sim results.
  Reference arm: 0 unexpected, 0 flaky. **NOT-RUN-MISSING: 0** —
  run + not-run-with-reason reconciles to the full mustpass
  (3,247,552 cases).
- Coverage ledger, Dec-14 recount → this run: PASS-ON-LGPU
  797,929 → 343,014; PASS-VIA-FALLBACK 18,796 → 473,708;
  DIVERGED 261 → 264 (ledgered below); REFERENCE-FAILS 2 → 2
  (the same recorded cases; the proposed ref-fails file is
  empty — no new reference failures); NOT-IN-SCOPE-YET
  1,459,123, UNSUPPORTED-FEATURE 971,416, SKIPPED-BY-CURATION
  25 — unchanged. The two pass classes plus DIVERGED sum to
  816,986 in both runs.
- Sim translations: 435,539 translated / 22,824 declined
  (Dec-14) → **452,931 translated / 4,830,477 declined**.
  The declined total's composition changed with item 6's
  accounting; see the declines ledger.

## The headline movement is an instrument change (item 6)

Gates item 6 (landed 2026-12-16, after the Dec-14 recount)
added variant-kind accounting to the FS variant gate, which
before "emitted NO accounting: the decline census's one blind
spot" (gates-fsms-2026-12-16.md). Verified against the raw
records: the Dec-14 CI sim data contains **zero** `variant_*`
events (its only kinds are `xlate` 21,000 and `publish`
1,824 over all 1,788,404 records), while this run records
variant declines for every variant the gate still refuses
outside item 6's accepted envelope — 463,726 cases /
4,818,897 events over 10 kinds:

| kind | events | cases |
|---|---:|---:|
| variant_cbuf_format | 1,081,141 | 292,213 |
| variant_zsbuf | 1,061,126 | 255,890 |
| variant_depth | 849,873 | 205,737 |
| variant_nr_cbufs | 564,447 | 137,020 |
| variant_cbuf_samples | 501,288 | 97,650 |
| variant_colormask | 467,511 | 93,518 |
| variant_blend_enable | 288,904 | 40,730 |
| variant_blend_logicop | 3,530 | 3,506 |
| variant_occlusion | 551 | 545 |
| variant_blend_alpha_to_coverage | 526 | 510 |

`variant_multisample`, `variant_coverage_samples` and
`variant_min_samples` record 0 — retired by item 6's gate
opening, matching that item's record. 462,809 cases decline
only on variant kinds; 461,830 of them were decline-free in
Dec-14's CI data — the population the item-6 record's
Universe B describes: cases counted in the pass set while
their fragment stages ran natively. They now classify
PASS-VIA-FALLBACK. The PASS-ON-LGPU → PASS-VIA-FALLBACK
migration is this accounting change, not an execution
change: the refusals, the fallback execution and the Pass
verdicts are the same as when the refusal was silent.

## Diverged ledger — 264 cases, all explained

260 are exactly the defect-13 remainder set
(`coopmat/regress271-after.txt`; set-verified both
directions): 252 `glsl.atomic_operations` `*_reference`
cases, 7 `pipeline.*.misc` cases, 1
`glsl.helper_invocations.load_from_address` — all Pass,Crash,
verdict pairs unchanged from the Dec-14 baseline. (188 of
the 260 now also record variant declines before the crash —
the item-6 accounting reaches the install site first; in
Dec-14 they carried zero decline events. Their verdicts are
unchanged.) These are the user-ruled defect-8/defect-13
exclusion; CI applies no exclusion, so they record here.

The other 4 are the fragcoord cases —
`glsl.builtin_var.fragcoord_msaa.{4,8}_bit` and
`glsl.builtin_var.fragcoord_msaa_input.{4,8}_bit`
(Pass,Fail; translated, 0 declines) — diverged-by-record
under gates item 6's judgment call (a): under MS,
gl_FragCoord keeps its center form while native evaluates
per-sample; closing it needs a new pinned CSR/param word
(an ISA-surface change, outside a gates item). They enter
the CI baseline with this run because item 6's gate opening
is what made them execute on the sim.

The Dec-14 ledger's 261st case,
`image.non_uniform_offset_sample.texture_proj_offset.single_mip_frag`
(the defect-11-class instability flip), passed in this run
and leaves the set — its documented flip behaviour; it also
passed in all three Dec-14-era local verdict runs.

No other divergence exists: executed DIVERGED is 0 outside
the ledgered exclusion, the fragcoord record and the
instability accounting.

## Declines ledger (non-variant) — 18,796 cases / 22,824 events → 11,087 / 11,580

The non-variant kinds are `xlate` (21,000 → 11,580 events)
and `publish` (1,824 → 0). Movement, reconciled case-by-case
against the Dec-14 CI records:

- **8,187 cases left the set (10,651 events)**:
  - 3,462 — the **load_output family**, exact: every member
    was in the Dec-14 set; none declines non-variant now
    (3,394 fully decline-free, 68 variant-only); translated
    0 → 3,536.
  - 243 — the **item-9** index-form family (255 of its 290
    were in the Dec-14 set; 13 family members carry
    non-variant declines now — 12 continuing, 1 the
    input-attachments entrant below) and 110 — the **sibling
    family**, all fully decline-free, translated 0 → 208.
    Item-9 family translated 537 → 1,379.
  - 4,372 outside the named families (3,545 fully
    decline-free now, 827 variant-only): the local verdicts
    of record show the identical split before this stack's
    last item — at loLand2 (post-load_output, pre-cache-fix)
    3,545 of the 4,371 present locally were already
    decline-free and 826 declined on variant kinds only,
    unchanged at scLand (the shader-cache fix moved none of
    them). Their Dec-14 CI declines (`xlate` ×1: 2,428
    cases, ×2: 1,148, ×8: 6; `publish`: 784) were recorded
    by that CI run only — no local run of that era or since
    reproduces them: the case-level form of the CI/local
    counting-scope divergence the Dec-14 record documented
    on shared-shader families (`api.copy_and_blit` carries
    1,606 of these cases, `image.atomic_operations` 780,
    `glsl.texture_functions` 398, `pipeline.*` ~1,160).
    This run's CI agrees with the local verdicts on every
    one of them. The `publish` kind (784 cases: 780
    `image.atomic_operations`, 4 `pipeline.monolithic`)
    records zero events in this run; its emission sites are
    the launch-publication fallbacks the stack's
    publication landings reworked (items 3, 4, 5, 9 and
    load_output all touch them).
- **478 cases entered (664 events)**, all Pass in both runs
  and all MS-envelope shapes: 116 `glsl.derivate` msaa4
  cases (`xlate` ×1) and 362 `pipeline.*`
  multisample-interpolation /
  multisampled-render-to-single-sampled input-attachments
  cases. They recorded no decline in Dec-14 (declined sum
  0; translated 638 → 644): item 6's opened gate now
  attempts their variant translations, and the translator's
  pre-existing `xlate` gaps on derivative / interpolation /
  input-attachment shapes become visible. No verdict moved.
- **267 continuing cases fell by 1,263 events** (the
  `pipeline.*` multisample family, 89 cases in each of the
  three pipeline forms — counts dropping as item 6 threads
  more of the envelope); **2 rose by 6 events** (the 8x
  ds_resolve input-attachments pair, `xlate` 1 → 4, the
  entrant mechanism); 10,340 unchanged.
- Net: 22,824 − 10,651 − 1,263 + 664 + 6 = 11,580 events;
  18,796 − 8,187 + 478 = 11,087 cases.

Local cross-check: the post-cache-fix local verdicts of
record read non-variant 11,092 events / 10,599 cases against
CI's 11,580 / 11,087 — the same direction and rough size of
CI/local scope difference as Dec-14 (then local 18,887 /
16,057 vs CI 22,824 / 18,796). The baseline file is recorded
by the CI instrument in both runs, so the CI-to-CI ledger
above is the verdict of record.

## Baseline disposition

Every movement is explained above, so per the standing
close-out guardrail the new baselines are recorded in the
repo: `lgpu-sim-diverged.txt` (264 entries, header carries
the defect-13/fragcoord ledger) and `lgpu-declines.txt`
(473,896 entries; the per-case counts now include
variant-kind events — 463,726 cases / 4,818,897 events
variant, 11,087 / 11,580 non-variant, 917 cases carrying
both). `lgpu-ref-fails.txt` is unchanged (no new reference
failures). Unlike the Dec-14 recount, whose baselines were
pushed with its record, this recount's commit is LOCAL
ONLY, on the user's instruction for this run; the push
awaits their word.

State of record: `/Local/chenpeng/ci-recount2/RESUME.md`;
aggregation outputs in `/Local/chenpeng/ci-recount2/out/`
(20-shard merge) and `out19/` (the byte-identical 19-shard
cross-check); analysis scripts `analyze2.py` / `analyze3.py`
/ `analyze4.py` / `analyze5.py` there.
