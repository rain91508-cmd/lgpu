# Todo queue

Category A needs a decision (grill, one live at a time). Category B
is judgment work, landed in a batch. Seeded 2026-12-27 from standing
deferred items.

Closed items are removed from this queue; their history lives in
docs/records/ (hw-dev rule: queue is not history). Ids are stable
and never renumbered. Q1-Q7 and Q14-Q17 landed earlier; Q10, Q11,
and Q13 closed in the queue-leftovers batch
(queue-leftovers-2026-12-28.md). Q8 (tessellator,
Q8.1-Q8.5, ADR-0016 to ADR-0019) closed 2026-12-28
(tessellator-q85-2026-12-28.md). Q12 (STE100 spec rewrite)
closed 2026-12-28 (ste100-q12-2026-12-28.md). CI recount
2026-12-28 (ci-recount-2026-12-28.md) closed fallback/
decline/NIS debt to 0; Q9 gate not met (11 divergences
remain), Q9 stays gated.

| Id | Class | State | Item | Closing record |
|---|---|---|---|---|
| Q9 | A | gated | SPR compiler-scratchpad proposal — only after clearing all lavapipe tests (user gate 2026-12-14); recount 2026-12-28: fallback/declines/NIS 0, diverged 11 remain (pipeline lod_bias 7, robustness oob_uniform_read 4), gate not met | |
