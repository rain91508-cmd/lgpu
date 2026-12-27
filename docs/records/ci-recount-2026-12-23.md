---
kind: audit
date: 2026-12-23
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-23 (runs 51378301208 + 51398920448 + 51411620863) — STOP

Sixth full CTS Phase-1 recount, run after B-VSGLOBAL (the defect-13
vertex slice, mesa 19d9e2f, record runs/xlate-vsglobal-2026-12-23.md).
Procedure: the Dec-22 recount (runs/ci-recount-2026-12-22.md) on the
new tips. Validation only: no code changed for this run; new
divergences are named, not fixed. **STOP: 691 new executed
divergences and 1,262 new declining cases appeared — the full-set
judgment of the VS variant-gate widening, whose local verification
was the directed 36 plus a sampled differential under the user's
2026-12-22 amendment. Baselines are NOT rewritten (record-only,
STOP precedent); the derived files are preserved in
/Local/chenpeng/ci-recount6/out/.**

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch, gate=all,
  shards=(all 20).
- Main run: 51378301208
  https://github.com/rain91508-cmd/lgpu/actions/runs/51378301208
  (dispatched 2026-12-23T16:11:46Z, completed 17:48:40Z, conclusion
  failure = the gate=all drift gate). 43 artifacts: shard 8's SIM
  artifact is missing — its sim arm was killed with exit code 143
  (runner termination) at 17:23:41Z after the reference arm
  completed and uploaded. The main aggregate therefore showed
  NOT-RUN-MISSING 41,531 and did not close.
- Recovery run 1: 51398920448 (dispatched 17:49:26Z, same inputs,
  shards=8, completed 18:50:04Z). Shard 8's sim arm was killed with
  exit code 143 again (18:49:29Z, ~37 min into the sim arm; the
  main run died ~50 min in). No results-shard-8 artifact.
- Recovery run 2: 51411620863 (dispatched 18:51:36Z, same inputs,
  shards=8, completed 19:52:59Z). Its results-shard-8 artifact was
  merged with the main run's shard artifacts locally; the verdict
  of record is that merged aggregation
  (/Local/chenpeng/ci-recount6/out/).
- lgpu master d2ac8c1d642a653b480b1f0c75a552c21b2ef755 (run head;
  includes the Dec-22 recount record + baselines, 53fe6cf)
- mesa lgpu-sim 19d9e2f384201982b81dff3c87733834aa706585 (mesa_ref input)
- spike lgpu-dev 8752bcc35ff2f8767103be6999cb8dc780a6ac69 (record only)
- Pushes (2026-12-23, from whss5): mesa 544f09d..19d9e2f (1 commit),
  lgpu 1a19123..d2ac8c1 (2), spike unchanged; remote tips verified
  equal to local tips via ls-remote.

## Cross-check

The merged local aggregation (aggregate.py over the staged shard
artifacts, /Local/chenpeng/ci-recount6/) is the only complete
aggregation; the main run's CI aggregate is its shard-8-less prefix
(PASS-ON-LGPU 773,417, PASS-VIA-FALLBACK 1,192, DIVERGED 846,
NOT-RUN-MISSING 41,531). Shard 8 contributes the remaining
89,420 sim results, of which 25 diverged and 70 declined.

## Verdict

Merged 1,788,404 ref + 1,788,404 sim results; ref arm: 0 unexpected,
0 flaky, ZERO verdict movement vs the Dec-22 run. NOT-RUN-MISSING 0
over mustpass 3,247,552 — the recount is CLOSED as a measurement,
with a STOP finding. Translations 2,893,546 (Dec-22: 2,167,882;
the widening attempts translation on ~726k more shader instances),
declined events 1,862. Unrecorded divergences 691; decline drift
1,262 vs the in-tree zero-decline baseline.

| class | Dec-22 (actuals) | this run |
|---|---|---|
| PASS-ON-LGPU | 816,770 | **814,853** |
| PASS-VIA-FALLBACK | 0 | **1,262** |
| DIVERGED | 216 | **871** |
| REFERENCE-FAILS | 2 | 2 |
| NOT-IN-SCOPE-YET | 1,459,123 | 1,459,123 |
| UNSUPPORTED-FEATURE | 971,416 | 971,416 |
| SKIPPED-BY-CURATION | 25 | 25 |
| NOT-RUN-MISSING | 0 | 0 |

## Movement reconciliation (case-by-case, analyze6.py)

The whole ledger movement is exactly three transitions:
DIVERGED -> PASS-ON-LGPU 36, PASS-ON-LGPU -> DIVERGED 691, and
PASS-ON-LGPU -> PASS-VIA-FALLBACK 1,262. Sim verdict movement is
exactly Crash -> Pass 36 and Pass -> Fail 691. No other case
changed verdict, decline class, or ledger class in either arm.

- **The 216 -> 180 expectation is confirmed in substance.** The 36
  glsl.atomic_operations *_vertex_reference cases now Pass executed
  with 0 declines — B-VSGLOBAL is CI-proven for its directed
  population. The defect-13 remainder is exactly 180, set-exact
  (geometry 36 + tess_ctrl 36 + tess_eval 36 + mesh/task 72), all
  still (Pass,Crash), pair changes 0. It is not retired from the
  ledger file this run: baselines are not rewritten under a STOP
  (below), so lgpu-sim-diverged.txt still carries 216 entries.
- **STOP — 691 new executed divergences, all (Pass,Fail), all
  previously PASS-ON-LGPU.** Two families, both consistent with
  pipelines newly admitted by the one-element VS variant gate
  executing wrongly (named, not diagnosed here):
  - draw multi_draw vert_only multiview: 494
    (dynamic_rendering.primary_cmd_buff 198,
    renderpass.multi_draw.mosaic 198,
    dynamic_rendering.complete_secondary_cmd_buff 36,
    dynamic_rendering.partial_secondary_cmd_buff 36,
    renderpass.multi_draw.overlapping 26). Every one carries the
    vert_only and multiview tokens; 452 carry mosaic.
  - pipeline interface_matching shader_layout_component_matching
    vert_frag in_block: 196 (28 in each of the seven pipeline
    forms), plus 1 pipeline_library.graphics_library.misc case.
  None of the 691 declines; they execute and Fail. Full case list:
  the entrants in ci-recount6/analyze6.out and
  ci-recount6/out/lgpu-sim-diverged.proposed.txt.
- **1,262 new declining cases / 1,862 events, all Pass via
  fallback.** Kinds: xlate 1,256 cases / 1,856 events, codegen
  6 / 6. Families mirror the divergences: draw multi_draw
  vert_only 1,200 (dynamic_rendering.primary_cmd_buff 528,
  renderpass.multi_draw 528, secondary cmd buffs 72 + 72), pipeline
  interface_matching 56 (8 in each of the seven pipeline forms),
  glsl.indexing/struct uniform vertex 6
  (the codegen kind). These are pipelines the widening now
  attempts and the translator/codegen then refuses; previously
  they executed on LGPU (the FS translated, the VS stayed native
  without decline accounting). Full list:
  ci-recount6/out/lgpu-declines.proposed.txt.

## Baselines

New unrecorded divergences appeared, so per STOP precedent the
baselines are NOT rewritten: lgpu-declines.txt (0 entries),
lgpu-sim-diverged.txt (216) and lgpu-ref-fails.txt stand as pushed.
The derived files from this run (diverged 871, declines 1,262) are
preserved at /Local/chenpeng/ci-recount6/out/*.proposed.txt, with
pre-recount baselines snapshotted in ci-recount6/snap/. This record
is committed locally only; its push is a separate word.
strict-groups.txt untouched.

Disposition of the STOP families (diagnose + fix at source vs
narrowing the widening gate) is the next ruling; nothing was fixed
inside the recount.
