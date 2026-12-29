---
kind: landing
date: 2026-12-28
topic: tessellator-q85
queue-id: Q8
blocks: []
supersedes: []
---

# TG exactness contract: bit-exact transcription (Q8.5) — 2026-12-28

Q8.5 ruled (a) by the user 2026-12-28: bit-exact
transcription as contract. Last Q8 sub-question; ruling
closes Q8.

## Landing

- ADR-0019 (new): TG contract is bit-exact equivalence
  with the Microsoft FXP 15.16 reference generator —
  identical point/index streams, content and order, every
  domain/spacing/winding/point mode/factor set, every TG
  width. Clean-room subdivision rejected: new
  crack/invariance proof burden, geometry diverges from
  reference arm (CTS A/B stops being exact for
  tessellation), size saving unpriced against sub-KB core.
- ADR-0016/0017/0018 gaps/dependents updated: Q8.5 closed
  by ADR-0019, queue Q8 closed.
- Homes: HW architecture section 3.1 TG, Base Model TG,
  Block Function Lists TG, Block Deep Dive TG — contract
  sentence with ADR-0019 reference at each.
- Queue: Q8 row removed (queue is not history; Q8.1-Q8.5
  history in tessellator records + ADR-0016 to ADR-0019).
  Remaining rows: Q9 gated (SPR, user gate), Q12 open
  (STE100 rewrite ~49.5 h).

## Verification

Doc gates green (tools/run_gates.sh), INDEX regenerated
129 indexed / 120 topics / 0 unindexed. TG gate spot:
checker/tg_diff.py TG GATE PASSED (672 jobs, bit-exact
vs oracle, stats 2701). No code change in this landing
— docs/ADR/queue only, mesa untouched at 0087ebb;
tessellation differential unchanged by construction
(Q8.4 landing: 1103, Pass->Fail 0).
