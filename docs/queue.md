# Todo queue

Category A needs a decision (grill, one live at a time). Category B
is judgment work, landed in a batch. Seeded 2026-12-27 from standing
deferred items; Q1-Q4 states updated at the doc-structure merge
from the deferred-batch record (2026-12-27).

| Id | Class | State | Item | Closing record |
|---|---|---|---|---|
| Q1 | B | landed/refusal-kept | mutable-in-descriptor-buffer publish (336): 243 recovered, 93 bounded refusal kept (63 image pairs priced M, 30 mask240 no bounded form) | deferred-batch-2026-12-27.md |
| Q2 | A | landed | setrecon-far reach (75) — D-ISA-14 setrecon.xfar landed 27e703e, directed 75/75 declined 0 | deferred-batch-2026-12-27.md |
| Q3 | B | landed | spirv_assembly matrix frame (12) + lod-query (6): 12/12 + 6/6 declined 0 (mesh/task lodq 12 also recovered) | deferred-batch-2026-12-27.md |
| Q4 | A | landed | descriptor_indexing RFI nested-loop step cost (38): admitted executed declined 0 after the intrinsic-loop cut, worst rep 29.9 s/case jobs=1 (bound 40 s/case; ~25x fallback, not parity) | rfi-cut-2026-12-27.md |
| Q5 | B | landed | element-format VS gate: any plain 1x1-block RGB <=32-bit channels (+unbound zero fetch), format-driven fetch conversion; compressed/ZS/sRGB/64-bit-channel named refusal | fallback311-2026-12-27.md |
| Q6 | B | landed | clip/cull-distance carriage: ccdistance data scatter + native-form clipmask (user distances + legacy planes), TES clip/cull + compact clip/cull IO admitted; census gate instances VS/TES clip-cull 192+128 -> 0 | fallback311-2026-12-27.md |
| Q7 | B | landed | narrow rasterizer arm retired, VS gate unified: <=64 output slots both arms, edgeflag header, COLOR/BCOLOR clamp; census 1610 declined 0 | fallback311-2026-12-27.md |
| Q8 | A | open | tessellator host fixed-function — hardware form undecided | |
| Q9 | A | gated | SPR compiler-scratchpad proposal — only after clearing all lavapipe tests (user gate 2026-12-14) | |
| Q10 | B | open | shader_clock CSRs 0x8DB-0x8DD flagged removable | |
| Q11 | B | open | D-ISA-1..14 extraction into docs/adr/ (content work) | |
| Q12 | B | open | dictionary seeding + spec content conformance (STE100, fact-once) | |
| Q13 | B | open | per-lane stacks transposed SoA interleave (HW shape TODO) | |
| Q14 | B | landed | diverged-79 from Dec-27 recount (dgc 74 + RTP build 3 registry poisoning, sparse r64ui 2 tile dims): directed 79/79 Pass executed declined 0 incl. CI chunk context, mesa ffe1ec4 | diverged79-2026-12-27.md |
| Q15 | B | landed | TES compact-io 9: compact patch IO admitted at TES gate (tess-level variable reads execute on sim, mesa bde78d1), census1610 gate instances 9 -> 0 verdicts identical, directed 9/9 Pass executed declined 0; per-vertex compact non-clip/cull input refusal kept by name | tes-compact-2026-12-28.md |
| Q16 | A | landed | RFI intrinsic-loop price (38): collapse + helper-free FS launch + set-bit lane iteration/active spr flush-sync + tex staging/memo + collapsed-class LICM/mem2reg, ~10x beyond collapse (261-312 s -> 14-30 s/case jobs=1); next priced step if bound must tighten: interpreter predecode/single-lane specialization or register-resident loop form, est. 1.5-2x | rfi-cut-2026-12-27.md |
| Q17 | B | landed | NIS admission: remaining 11 groups (249,658) admitted, NOT-IN-SCOPE-YET -> 0; tranche-18 sample 2,592 NS/NS, graphicsfuzz 757 executed after overshift-amount mask (mesa 7aa04af), expected UNSUPPORTED +248,901 / PASS-ON +753 / skipped +4 at recount; strict stays 35 | nis-admit-2026-12-28.md |
