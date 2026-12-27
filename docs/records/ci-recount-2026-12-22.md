---
kind: audit
date: 2026-12-22
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-22 (runs 51234381564 + 51251324009)

Fifth full CTS Phase-1 recount, run after the texel-view fix and the
four census bundles (B-OUTARRAY, B-F64IN, B-FSGLOBAL, B-LODQ) that
followed the Dec-21 recount. Procedure: the Dec-21 recount
(runs/ci-recount-2026-12-21.md) on the new tips. Validation only: no
code changed for this run; new divergences are named, not fixed.
None appeared.

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch, gate=all,
  shards=(all 20).
- Main run: 51234381564
  https://github.com/rain91508-cmd/lgpu/actions/runs/51234381564
  (dispatched 2026-12-23T03:06:10Z, completed 04:53:35Z, conclusion
  failure = the gate=all drift gate, expected). 43 artifacts: shard
  15's SIM artifact is missing — its sim arm was killed with exit
  code 143 (runner termination) at 04:16:47Z after the reference arm
  completed and uploaded. The main aggregate therefore showed
  NOT-RUN-MISSING 40,263 and did not close.
- Recovery run: 51251324009
  https://github.com/rain91508-cmd/lgpu/actions/runs/51251324009
  (dispatched 2026-12-23T04:55:25Z, same inputs, shards=15,
  completed 05:54:43Z). Its results-shard-15 artifact was merged
  with the main run's shard artifacts locally; the verdict of record
  is that merged aggregation (/Local/chenpeng/ci-recount5/out/).
- lgpu master 1a19123691e917ffa376484c1abfd10372cae25d (run head)
- mesa lgpu-sim 544f09d214cbec57cbff953d99d464aaa495fae8 (mesa_ref input)
- spike lgpu-dev 8752bcc35ff2f8767103be6999cb8dc780a6ac69 (record only)
- Pushes (2026-12-22, from whss5): mesa 81cac7d..544f09d (5 commits),
  lgpu 2fa4aef..1a19123 (6), spike a2d4582..8752bcc (1); remote tips
  verified equal to local tips via ls-remote.

## Cross-check

The merged local aggregation (aggregate.py over the staged shard
artifacts, /Local/chenpeng/ci-recount5/) is the only complete
aggregation; the main run's CI aggregate is its shard-15-less
prefix. Consistency: the proposed diverged / declines / ref-fails
files are byte-identical between the CI aggregate and the merged
aggregation (shard 15 contributes no divergence and no decline),
and the merged sim total is the CI total plus shard 15's 89,420.

## Verdict

Merged 1,788,404 ref + 1,788,404 sim results; ref arm: 0 unexpected,
0 flaky, ZERO verdict movement vs the Dec-21 run. NOT-RUN-MISSING 0
over mustpass 3,247,552 — the recount is CLOSED. Translations
2,167,882, declined events 0. Unrecorded divergences 0; decline
drift vs the frozen Dec-17 baseline 473,896 (every recorded decline
gone, nothing new).

| class | Dec-21 (actuals) | this run |
|---|---|---|
| PASS-ON-LGPU | 789,718 | **816,770** |
| PASS-VIA-FALLBACK | 26,784 | **0** |
| DIVERGED | 484 | **216** |
| REFERENCE-FAILS | 2 | 2 |
| NOT-IN-SCOPE-YET | 1,459,123 | 1,459,123 |
| UNSUPPORTED-FEATURE | 971,416 | 971,416 |
| SKIPPED-BY-CURATION | 25 | 25 |
| NOT-RUN-MISSING | 0 | 0 |

## Movement reconciliation (case-by-case, analyze5.py)

The whole ledger movement is exactly two transitions, both into
PASS-ON-LGPU: PASS-VIA-FALLBACK -> PASS-ON-LGPU 26,784 and
DIVERGED -> PASS-ON-LGPU 268. Sim verdict movement is exactly
Fail -> Pass 224 and Crash -> Pass 44. No other case changed
verdict, decline class, or ledger class in either arm.

- **xlate declines -> zero, as expected.** Dec-21: 26,828 cases /
  63,797 events, all kind xlate. This run: 0 cases / 0 events,
  decline entrants 0, unmasking 0. The four census bundles covered
  the census's exact partition (26,370 + 224 + 44 + 190 = 26,828)
  and the recount confirms it at full scale. Variant declines
  remain 0. PASS-VIA-FALLBACK is therefore 0: every passing case in
  scope now executes on the LGPU path.
- **The 224 texel_view_compatible divergences retired.** All 224
  (112 basic + 112 extended) now Pass executed with 0 declines —
  the texel-view size-query fix (mesa f2beab1, record
  runs/texelview-fix-2026-12-21.md) is CI-proven. They were never
  ledgered; nothing to remove.
- **The 44 defect-13 crash-riders retired.** All 44 now Pass
  executed with 0 declines — B-FSGLOBAL (mesa 5935b07, record
  runs/xlate-fsglobal-2026-12-22.md) is CI-proven. The leavers are
  exactly the 36 glsl.atomic_operations *_fragment_reference cases,
  glsl.helper_invocations.load_from_address, and the 7
  pipeline.*.misc.color_write_mask_none cases.
- **Defect-13 remainder: 216**, set-exact vs the previous baseline
  minus the 44 (entrants 0, pair changes 0), all still (Pass,Crash),
  all glsl.atomic_operations *_reference in non-fragment stages,
  and — new this run — none of them declines any more: their
  shaders translate and the crash is in executed code, not in a
  declining fallback. No retirement evidence beyond the 44; the
  216 stay ledgered.
- **B-LODQ's deferred universe judgment lands clean.** Its local
  differential was stopped at 3,150/146,027 under the user's
  2026-12-22 amendment; this recount is the full-set judgment and
  shows no universe-scale regression attributable to it: zero new
  divergences and zero new declines anywhere.

## Baselines

No new unrecorded divergences, so the baselines are re-derived from
this run and applied (committed locally with this record; the push
is a separate word):

- baselines/lgpu-declines.txt: 473,896 entries -> **0** (header
  only). The Dec-17 derivation, frozen through the Dec-18 and
  Dec-21 STOP recounts, is retired.
- baselines/lgpu-sim-diverged.txt: 260 entries -> **216** (the
  defect-13 remainder above).
- baselines/lgpu-ref-fails.txt: unchanged (0 unexpected ref
  results; the recorded overrides still hold).
- strict-groups.txt: untouched. Declines are now zero in every
  group, so the strict-per-group question is ripe, but flipping
  groups to strict is a policy step of its own and is not taken
  silently inside a recount.

With these baselines, a gate=all run at these tips is expected to
be green end to end: 0 unrecorded divergences, 0 decline drift.
