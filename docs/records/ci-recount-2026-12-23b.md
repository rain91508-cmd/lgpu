---
kind: audit
date: 2026-12-23
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-23b (runs 51449911449 + 51467246864) — CLOSED

Seventh full CTS Phase-1 recount, run after the VS shim fixes
(mesa 17b8c12, record runs/vs-shimfixes-2026-12-23.md) and
draw_id + VS f64 stores (mesa a22f01b, record
runs/vs-drawid-f64-2026-12-23.md) that disposed of the Dec-23
STOP recount (runs/ci-recount-2026-12-23.md). Procedure: that
recount on the new tips. Validation only: no code changed for
this run; anything new would be named, not fixed. **CLOSED:
NOT-RUN-MISSING 0, zero unrecorded divergences, and the only
declines are the expected 6 frame-size codegen cases. Baselines
re-derived and applied (diverged 216 -> 180, declines 0 -> 6);
this record + baselines are committed locally only.**

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch,
  gate=all, shards=(all 20).
- Main run: 51449911449
  https://github.com/rain91508-cmd/lgpu/actions/runs/51449911449
  (dispatched 2026-12-23T22:09:35Z, completed 23:48:02Z,
  conclusion failure = the gate=all drift gate). 43 artifacts:
  shard 16's SIM artifact is missing — its sim arm was killed
  with exit code 143 (runner shutdown signal) at 22:54:51Z,
  ~14 min into the sim arm, after the reference arm completed
  and uploaded. The main aggregate therefore showed
  NOT-RUN-MISSING 41,564 and did not close.
- Recovery run: 51467246864 (dispatched 23:50:28Z, same inputs,
  shards=16, completed 2026-12-24T00:48:49Z, shard 16 success).
  Its results-shard-16 artifact was merged with the main run's
  shard artifacts locally; the verdict of record is that merged
  aggregation (/Local/chenpeng/ci-recount7/out/).
- lgpu master b7713bf511174c171583e2fbdba57c2d29bb30a2 (run head)
- mesa lgpu-sim a22f01b3523d8049727017a7150fefeb78580056
  (mesa_ref input)
- spike lgpu-dev da8de106c678cdd31353b35ce4e8b305c8968caf
  (record only)
- Pushes (2026-12-23, from whss5): mesa 19d9e2f..a22f01b (2
  commits), lgpu d2ac8c1..b7713bf (3), spike 8752bcc..da8de10
  (1); remote tips verified equal to local tips via ls-remote.

## Cross-check

The merged local aggregation (aggregate.py over the staged shard
artifacts, /Local/chenpeng/ci-recount7/) is the only complete
aggregation; the main run's CI aggregate is its shard-16-less
prefix (PASS-ON-LGPU 775,236, PASS-VIA-FALLBACK 6, DIVERGED 180,
NOT-RUN-MISSING 41,564). The proposed diverged / declines /
ref-fails files are byte-identical between the CI aggregate and
the merged aggregation (md5 c3c80b7f… / 2aea9ddb… / 95d5c001…):
shard 16 contributed no divergence and no decline.

## Verdict

Merged 1,788,404 ref + 1,788,404 sim results; ref arm: 0
unexpected, 0 flaky, ZERO verdict movement vs both the STOP and
Dec-22 runs. NOT-RUN-MISSING 0 over mustpass 3,247,552 — the
recount is CLOSED. Translations 2,895,394 (STOP recount:
2,893,546; Dec-22: 2,167,882), declined events 6. Unrecorded
divergences 0; decline drift 6 vs the in-tree zero-decline
baseline — exactly the expected frame-size remainder.

| class | Dec-22 (clean) | Dec-23 STOP | this run |
|---|---|---|---|
| PASS-ON-LGPU | 816,770 | 814,853 | **816,800** |
| PASS-VIA-FALLBACK | 0 | 1,262 | **6** |
| DIVERGED | 216 | 871 | **180** |
| REFERENCE-FAILS | 2 | 2 | 2 |
| NOT-IN-SCOPE-YET | 1,459,123 | 1,459,123 | 1,459,123 |
| UNSUPPORTED-FEATURE | 971,416 | 971,416 | 971,416 |
| SKIPPED-BY-CURATION | 25 | 25 | 25 |
| NOT-RUN-MISSING | 0 | 0 | 0 |

## Movement reconciliation (case-by-case, analyze7.py)

Vs the STOP recount the whole ledger movement is exactly two
transitions: DIVERGED -> PASS-ON-LGPU 691 and
PASS-VIA-FALLBACK -> PASS-ON-LGPU 1,256. Sim verdict movement
is exactly Fail -> Pass 691; ref arm zero movement. Diverged
leavers 691, entrants 0, pair changes 0; decline leavers 1,256,
entrants 0. No other case changed verdict, decline class, or
ledger class in either arm.

Vs the Dec-22 clean state the whole movement is exactly two
transitions: DIVERGED -> PASS-ON-LGPU 36 (the B-VSGLOBAL vertex
slice, Crash -> Pass) and PASS-ON-LGPU -> PASS-VIA-FALLBACK 6
(the frame-size codegen declines below).

- **The 691 STOP divergences are retired at source.** All 691
  now Pass with 0 declines: multiview multi_draw 494
  (dynamic_rendering.primary_cmd_buff 198,
  renderpass.multi_draw.mosaic 198, complete/partial secondary
  36 + 36, renderpass.multi_draw.overlapping 26),
  interface_matching in_block 196 (28 x seven pipeline forms),
  graphics_library.misc 1. The overlapping-26 shape — which
  passed locally pre-fix under clip-path masking, its CI failure
  attributed to stale viewports[1] — Passes executed here: its
  CI proof is supplied.
- **1,256 of the 1,262 STOP declines are retired.** draw_id
  1,200 and VS f64 stores 56 now execute; decline-class
  movement is exactly xlate -> free 1,256.
- **The remaining 6 declines are the expected honest
  remainder**, all kind=codegen, 1 event each, all Pass via
  fallback: glsl.indexing.uniform_array
  {float,vec2,vec3,vec4}_dynamic_loop_read_vertex and
  glsl.struct.uniform
  dynamic_loop_{nested_,}struct_array_vertex (translated frame
  2,064-5,808 B over the 2,048 B bound; frame-bound provisioning
  is a named leftover). They are the only decline entrants vs
  Dec-22 and the whole of PASS-VIA-FALLBACK.
- **DIVERGED 180 is defect-13's stage remainder, set-exact:**
  geometry / tess_ctrl / tess_eval / mesh / task 36 each, all
  (Pass,Crash), none declining, entrants 0 and pair changes 0
  vs the Dec-22 baseline of 216 (leavers exactly the 36 vertex
  cases). Retiring them needs stage support — a scope decision,
  not a bundle.
- PASS-ON-LGPU 816,800 is one above the 816,799 estimate in
  the landing records: the graphics_library case, counted there
  as predicate-refusal fallback, carries no decline accounting
  and ledgers as PASS-ON-LGPU.

## Baselines

No new unrecorded divergences and no declines beyond the
expected 6, so baselines are re-derived from this run and
applied: lgpu-sim-diverged.txt 216 -> 180 entries,
lgpu-declines.txt 0 -> 6 entries (the frame-size codegen
remainder, named in the file header). lgpu-ref-fails.txt
unchanged; strict-groups.txt untouched (strict-per-group
remains a named policy step, not taken inside a recount).
Pre-recount baselines snapshotted in ci-recount7/snap/; derived
files in ci-recount7/out/. This record + baselines are
committed locally only; their push is a separate word. With
these baselines a gate=all run at these tips is expected green
end to end (0 unrecorded, 0 drift).
