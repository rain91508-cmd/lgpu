# Todo queue

Category A needs a decision (grill, one live at a time). Category B
is judgment work, landed in a batch. Seeded 2026-12-27 from standing
deferred items.

Closed items are removed from this queue; their history lives in
docs/records/ (hw-dev rule: queue is not history). Ids are stable
and never renumbered. Q1-Q7 and Q14-Q17 landed earlier; Q10, Q11,
and Q13 closed in the queue-leftovers batch
(queue-leftovers-2026-12-28.md).

| Id | Class | State | Item | Closing record |
|---|---|---|---|---|
| Q8 | A | open | tessellator hardware form — Q8.1 ruled (a) dedicated TG per slice (ADR-0016), Q8.2 ruled (a) L2 index arena append (ADR-0017), Q8.4 ruled (b) wider TG width parameterizable 1/2/4 default 2 coupled to SETUP bandwidth (ADR-0018), all landed; Q8.3 answered by the Q8.1 landing (mesa shim replaced); Q8.5 live (exactness contract) | tessellator-q84-2026-12-28.md |
| Q9 | A | gated | SPR compiler-scratchpad proposal — only after clearing all lavapipe tests (user gate 2026-12-14) | |
| Q12 | B | open | STE100 spec rewrite priced ~49.5 h (1,390 errors / 13 files at eb08abb; dictionary seeded 83 + 14 prohibited, done) | audit-q11-q12-2026-12-28.md |
