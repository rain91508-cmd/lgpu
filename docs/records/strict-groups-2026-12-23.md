---
kind: landing
date: 2026-12-23
topic: strict-groups
queue-id: none
blocks: []
supersedes: []
---

# Strict-per-group gating record (policy step)

Date: 2026-12-23 EST, after the VS frame-codegen landing
(runs/frame-codegen-2026-12-23.md). Local commit only; no
push, no CI dispatched.

## Mechanism as found

`tests/cts/baselines/strict-groups.txt`: one group prefix per
line, `#` comments. Consumer is `tests/cts/diff_arms.py`
(declines check): a sim case with declined > 0 whose name
starts with any listed prefix is a strict violation, and
gate=all fails the run on any strict violation (aggregate.py
propagates the same check over the merged recount). A group
enters the list when its decline count reaches zero (user
ruling 2026-12-04; baselines/README.md). The file was empty
(header only, Phase-1 seeding text) — no group had ever been
marked strict, through the Dec-22 zero-decline recount and
the Dec-23b recount, where it was explicitly left as a named
policy step. The tranche groups are the 9 prefixes of
`tests/cts/groups.txt`: api, image, texture, pipeline,
fragment_operations, glsl, compute, draw, query_pool.

## As applied

All 9 groups marked strict, prefixes byte-identical to
groups.txt (diff-verified). No group excluded:

- Eight groups were at zero declines in the CI recount of
  2026-12-23b (declines 6, all glsl.).
- glsl. reached zero with the frame-codegen landing: the
  last 6 directed-verified Pass EXECUTED, declined 0, with
  neighbors/supplement/sample/regress locally clean. That
  is local proof for the only declining cases; the full-set
  zero-decline proof for glsl. (and re-proof for the other
  eight) is the next recount's judgment, per the user's
  local-vs-CI amendment. Marking glsl. strict now means
  that recount fails gate=all on any decline anywhere,
  which is the intended policy, stated here so the recount
  verdict is read that way.
- The 180 diverged cases do not block glsl. strict: all are
  glsl.atomic_operations *_reference (geometry/tess/mesh/
  task), recorded Pass,Crash in lgpu-sim-diverged.txt, and
  decline nothing (the atomic stage is never attempted).
  Strict checks declines only; divergences stay governed by
  the diverged baseline. Verified below with a recorded
  diverged case at declined 0: no strict violation, no drift.

Declines baseline: `lgpu-declines.txt` still lists the 6
frame cases at expected 1. Not rewritten here — baseline
retirement is recount-time by precedent (baselines are
re-derived from the recount run and applied with its
record), and strict-groups is not derived from the declines
file, so nothing in the mechanism requires retiring it
first. Consequence, stated exactly: a gate=all run on the
landed tips before the recount reports strict violations 0
but decline drift 6 (expected 1, actual 0, the frame6) and
fails on drift alone; the recount re-derivation retires the
6 entries and gate=all is then expected green end to end.
The strict file does not mask that drift, and the drift does
not mask a strict violation — they are separate lists in
the diff report.

## Verification (local gate evidence; full judgment recount's)

diff_arms.py --gate all against the landed baselines dir
(work dir /Local/chenpeng/frame-codegen/strict-test/):

- Synthetic clean, one Pass/declined-0 case per group (9):
  rc=0, strict violations 0, drift 0.
- Synthetic hypothetical decline in every group (9 cases,
  declined 1 each): rc=1, strict violations 9, covering all
  9 prefixes — any decline in any group now fails.
- Recorded diverged glsl. case (Pass,Crash, declined 0):
  rc=0, strict 0, drift 0, unrecorded divergences 0.
- Real directed frame6 post-change sim results: strict
  violations 0, decline drift exactly 6 (expected 1 ->
  actual 0), rc=1 on drift alone (see above).
- Real pre-change frame6 sim results: strict violations 6,
  drift 0 — the gate would have caught the old state.

## Expected recount consequence

Declines 0, strict violations 0 in every group, fallback 0,
PASS-ON-LGPU 816,806, diverged 180 unchanged; declines
baseline re-derived 6 -> 0 entries at the recount, after
which gate=all is green with every group strict.
