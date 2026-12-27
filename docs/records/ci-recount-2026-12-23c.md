---
kind: audit
date: 2026-12-23
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-23c (runs 51492827317 + 51510018881) — CLOSED

Eighth full CTS Phase-1 recount, run after the VS frame-codegen
fix (mesa 01302de, record runs/frame-codegen-2026-12-23.md) and
strict-per-group gating (lgpu 13ee4de, record
runs/strict-groups-2026-12-23.md). Procedure: the Dec-23b
recount (runs/ci-recount-2026-12-23b.md) on the new tips.
Validation only: no code changed for this run; anything new
would be named, not fixed. **CLOSED: NOT-RUN-MISSING 0, zero
unrecorded divergences, zero declines, strict violations 0 in
every group. Baselines re-derived and applied (declines 6 -> 0,
diverged 180 unchanged); this record + baselines are committed
locally only.**

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch,
  gate=all, shards=(all 20).
- Main run: 51492827317
  https://github.com/rain91508-cmd/lgpu/actions/runs/51492827317
  (dispatched 2026-12-24T02:35:37Z, completed 04:31:40Z,
  conclusion failure = the gate=all drift gate). 41 artifacts:
  results-shard-16, results-shard-18 and results-shard-18-ref
  are missing — shard 18's reference arm was killed with exit
  code 143 (runner shutdown signal) at 02:51:04Z, ~11 min in,
  and shard 16's sim arm was killed with exit code 143 at
  03:51:17Z, ~41 min into the sim arm, after its reference arm
  completed and uploaded. The main aggregate therefore showed
  NOT-RUN-MISSING 130,984 and did not close.
- Recovery run: 51510018881 (dispatched 04:33:12Z, same inputs,
  shards=16,18, completed 05:40:15Z; shard 18 success
  05:26:07Z, shard 16 success 05:39:30Z; its aggregate failure
  is the partial-run ledger). Its results-shard-16 and
  results-shard-18 artifacts were merged with the main run's
  shard artifacts locally; the verdict of record is that merged
  aggregation (/Local/chenpeng/ci-recount8/out/).
- lgpu master 13ee4dedce4746fefd8ae0f0fd9fdf513b0fc937 (run head)
- mesa lgpu-sim 01302dee705ec590d5ddd723197dff07b0da36c9
  (mesa_ref input)
- spike lgpu-dev da8de106c678cdd31353b35ce4e8b305c8968caf
  (unchanged, record only)
- Pushes (2026-12-23, from whss5): mesa a22f01b..01302de (1
  commit), lgpu b7713bf..13ee4de (3); remote tips verified
  equal to local tips via ls-remote (spike da8de10 likewise).

## Cross-check

The merged local aggregation (aggregate.py over the staged shard
artifacts, /Local/chenpeng/ci-recount8/) is the only complete
aggregation; the main run's CI aggregate is its shard-16/18-less
prefix (PASS-ON-LGPU 734,022, PASS-VIA-FALLBACK 0, DIVERGED 144,
NOT-RUN-MISSING 130,984, 0 unrecorded, 6 decline drifts,
0 strict violations, 0 declined) and the recovery aggregate is
the complementary two-shard slice (PASS-ON-LGPU 82,784,
DIVERGED 36, REFERENCE-FAILS 1). The proposed declines and
ref-fails files are byte-identical across the main aggregate,
the recovery aggregate and the merged aggregation (md5
7be3140b… / 95d5c001…); the proposed diverged entries are the
disjoint union of the main (144) and recovery (36) sets,
set-equal to the merged file (md5 c3c80b7f…, the Dec-23b
proposed file's md5).

## Verdict

Merged 1,788,404 ref + 1,788,404 sim results; ref arm: 0
unexpected, 0 flaky, ZERO verdict movement vs Dec-23b; sim arm
likewise zero verdict movement. NOT-RUN-MISSING 0 over mustpass
3,247,552 — the recount is CLOSED. Translations 2,895,399
(Dec-23b: 2,895,394), declined events 0. Unrecorded
divergences 0; decline drift 6 vs the in-tree baseline —
exactly the expected retirement of the frame-size remainder
(expected 1 -> actual 0 per case). Strict violations 0.

| class | Dec-23b | this run |
|---|---|---|
| PASS-ON-LGPU | 816,800 | **816,806** |
| PASS-VIA-FALLBACK | 6 | **0** |
| DIVERGED | 180 | **180** |
| REFERENCE-FAILS | 2 | 2 |
| NOT-IN-SCOPE-YET | 1,459,123 | 1,459,123 |
| UNSUPPORTED-FEATURE | 971,416 | 971,416 |
| SKIPPED-BY-CURATION | 25 | 25 |
| NOT-RUN-MISSING | 0 | 0 |

## Movement reconciliation (case-by-case, analyze8.py)

Vs Dec-23b the whole ledger movement is exactly one transition:
PASS-VIA-FALLBACK -> PASS-ON-LGPU 6. No case in either arm
changed verdict; case sets are identical. Diverged leavers 0,
entrants 0, pair changes 0; decline leavers 6, entrants 0;
decline-class movement is exactly xlate -> free 6. No other case
changed decline class or ledger class.

- **The last 6 declines are retired at source.** All 6 now Pass
  executed with 0 declines, translated count 1 -> 2 each:
  glsl.indexing.uniform_array
  {float,vec2,vec3,vec4}_dynamic_loop_read_vertex and
  glsl.struct.uniform
  dynamic_loop_{nested_,}struct_array_vertex — the frame-size
  codegen remainder, carried by the per-launch VS frame arena
  (mesa 01302de). PASS-VIA-FALLBACK is now 0: every in-scope
  passing case executes on LGPU.
- **Strict-per-group full-set proof supplied.** All 9 tranche
  groups are strict (strict-groups.txt) and strict violations
  are 0 in every group: dEQP-VK.api. 0, dEQP-VK.image. 0,
  dEQP-VK.texture. 0, dEQP-VK.pipeline. 0,
  dEQP-VK.fragment_operations. 0, dEQP-VK.glsl. 0 (6 declining
  cases in Dec-23b, now 0), dEQP-VK.compute. 0, dEQP-VK.draw. 0,
  dEQP-VK.query_pool. 0. Declining cases in the sim arm: 0 in
  total, so no group can violate.
- **DIVERGED 180 is defect-13's stage remainder, set-exact:**
  geometry / tess_ctrl / tess_eval / mesh / task 36 each, all
  (Pass,Crash), none declining, identical set and pairs to the
  Dec-23b baseline. Retiring them needs stage support — a
  scope decision, not a bundle.
- Translations net +5, not +6: the 6 frame cases each gain one
  translated shader, and one unrelated case
  (api.copy_and_blit … r12x4_unorm_pack16 ->
  a8b8g8r8_unorm_pack32 optimal_optimal_linear) counts 2 -> 1
  translated with verdict Pass and decline class free in both
  runs — an accounting variation, no verdict or decline
  movement.

## Baselines

Clean close, so baselines are re-derived from this run and
applied: lgpu-declines.txt 6 -> 0 entries,
lgpu-sim-diverged.txt 180 entries unchanged (header refreshed
to this recount), strict-groups.txt entries unchanged (proof
comment refreshed), lgpu-ref-fails.txt untouched.
Pre-recount baselines snapshotted in ci-recount8/snap/; derived
files in ci-recount8/out/. This record + baselines are
committed locally only; their push is a separate word. With
these baselines a gate=all run at these tips is expected green
end to end (0 unrecorded, 0 drift, 0 strict violations).
