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
| Q4 | A | refusal-renewed | descriptor_indexing RFI nested-loop step cost (38): collapse implemented+measured in clone, sound but only 1.8-2.6x, still 1.06-2.10B warp steps ~6 min/case vs ~1 s fallback; intrinsic loop dominates (see Q16) | fallback311-2026-12-27.md |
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
| Q15 | B | open | TES compact-io 9 (tess-level IO in tessellation.shader_input_output.tess_level_*_tes): named refusal retained after Q6 compact clip/cull admission; bounded follow-up if priced | |
| Q16 | A | open | RFI intrinsic-loop price (38): retirement needs intrinsic loop cost cut ~30-100x beyond the measured collapse (interpreter tex-staging/service fast path, all-dead FS stamp skip, or warp-level uniform-access fast path), each a separate mechanism with its own soundness bound | |
