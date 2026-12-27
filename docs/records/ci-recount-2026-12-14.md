---
kind: audit
date: 2026-12-14
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-14 (CTS Phase 1 run 49235720221)

Recount of the pushed Landing 1 + cooperative-matrix stack
(lgpu `f2e5cc5`, mesa_ref `4d24b0c892270c94724c506b40b5651f4a654370`,
gate=all, 20 shards):
https://github.com/rain91508-cmd/lgpu/actions/runs/49235720221

All 20 shard jobs and the aggregate job show "failure" — that is
the gate=all baseline-drift gate firing against the run-15
baselines on the drift itemized below. Every shard ran to
completion and uploaded (44 artifacts); no shard was lost.

## Aggregate verdict

Local re-aggregation (run-15 procedure: `aggregate.py` over the
staged shard artifacts) reproduces the CI aggregate job's own
outputs byte-for-byte (md5-identical aggregate-summary.json,
full-diff.json, and all three proposed-baseline files).

- Merged 1,788,404 ref results and 1,788,404 sim results.
  Reference arm: 0 unexpected, 0 flaky. **NOT-RUN-MISSING: 0** —
  run + not-run-with-reason reconciles to the full mustpass
  (3,247,552 cases).
- Coverage ledger, run 15 → this run: PASS-ON-LGPU
  670,959 → 797,929; PASS-VIA-FALLBACK 146,027 → 18,796;
  DIVERGED 0 → 261 (ledgered below); REFERENCE-FAILS 2 → 2
  (both already recorded in `lgpu-ref-fails.txt`; no new
  reference failures); NOT-IN-SCOPE-YET 1,459,123,
  UNSUPPORTED-FEATURE 971,416, SKIPPED-BY-CURATION 25 —
  unchanged.
- Sim translations: 149,675 translated / 306,860 declined
  (run 15) → **435,539 translated / 22,824 declined**.

## Diverged ledger — 261 cases, all explained

260 are exactly the defect-13 remainder set
(`landing1/regress271.txt` minus the 11 cooperative-matrix cases
the coop landing retired; set-verified both directions):
252 `glsl.atomic_operations` `*_reference` cases, 7
`pipeline.*.misc` cases, 1
`glsl.helper_invocations.load_from_address` — all Pass,Crash.
These are the user-ruled defect-8/defect-13 exclusion: their
shaders decline and the native fallback dereferences app-written
buffer device addresses under the GPU-address handout. The local
verdicts of record exclude them as declined/not-run; CI applies
no exclusion, so they record here. They carry zero decline
events in CI (the crash precedes decline accounting).

The 261st case is
`dEQP-VK.image.non_uniform_offset_sample.texture_proj_offset.single_mip_frag`
(Pass,Fail; translated, 0 declines in CI) — a defect-11-class
instability flip: it passes translated on the same fork build in
all three local verdict runs (base, post-Landing-1, post-coop),
and Landing 2's differential independently found this family's
offset-sample flips to be load-associated instability (all Pass
on isolated re-probe).

No other divergence exists: executed DIVERGED is 0 outside the
ledgered exclusion and the instability accounting, as expected.

## Declines ledger — 146,027 cases / 306,860 events → 18,796 / 22,824

- **127,232 cases left the set (279,609 events)**, attributed
  against the local verdicts of record case-by-case:
  - 118,328 already decline-free at the post-Landing-1 local
    verdict — **Landing 1** (RV32 pivot and its defect fixes);
  - 6,769 un-declined at the post-coop local verdict —
    **cooperative-matrix landing** (matches that landing's own
    count exactly);
  - 2,088 — set-identical to the defect-8 exclusion list
    (`landing1/excluded-bda.txt`): excluded from the local runs,
    retired by the coop landing, decline-free in CI;
  - 47 multisample `pipeline.*` cases carrying a single `xlate`
    decline in the post-coop local run and none in CI — the
    documented xlate flip class (single-event flips in both
    directions inside the multisample family).
- **1,464 cases' counts fell, net −4,428 events**: 1,056
  `image.atomic_operations` cases by exactly 2 events each
  (Landing 1's defect-10 float/i64 atomic fixes); 407
  `pipeline.*` cases with larger drops (Landing 1 translation
  fixes, incl. defect 12); 1 `api.copy_and_blit` case.
- **One case entered** (1 event):
  `fragment_operations.early_fragment.sample_count_early_fragment_tests_depth_alpha_to_coverage_samples_8_maintenance5`
  declined identically (`xlate`, 1) in the baseline-era local
  runs — it simply did not decline in run 15's CI run, so it was
  absent from the run-15 baseline file: a baseline-era xlate
  flip, not a landing regression. It passes via fallback in
  every instrument.
- **One case rose by a single event** (1 → 2):
  `api.copy_and_blit.copy_commands2.blit_image…generate_mipmaps…`
  — a single `xlate` flip; the case passes via fallback.
- 17,331 cases unchanged.

Local cross-check: the post-coop local verdicts measured
16,057 declining cases / 18,887 events over the local sets,
against CI's 18,796 / 22,824. 15,620 still-declining cases
match the local per-case count exactly; 3,175 differ by +1/+2
events in CI, concentrated in shared-shader families
(`api.copy_and_blit` 1,621; `pipeline.*` ~1,100) — a
counting-scope difference between the shard runner's
interleaved tranche execution and the local per-set runs, with
identical verdicts (Pass) everywhere. The baseline file is
recorded by the CI instrument in both runs, so the CI-to-CI
ledger above is the verdict of record.

## Baseline disposition

Every movement is explained above, so per the standing
close-out guardrail the new baselines are recorded in the repo
and pushed with this note: `lgpu-sim-diverged.txt` (261
entries, header carries the defect-13/instability ledger) and
`lgpu-declines.txt` (18,796 entries). `lgpu-ref-fails.txt` is
unchanged (no new reference failures).

State of record: `/Local/chenpeng/recount/RESUME.md`;
aggregation outputs in `/Local/chenpeng/recount/out/`.
