---
kind: landing
date: 2026-12-28
topic: containment-ruling
queue-id: []
blocks: []
supersedes: []
---

# Containment ruling (a) — 2026-12-28

User ruled (a): containment at handle resolution only,
no per-access bounds check. The HW section 6.2 vs
Formats section 10 tension flagged in
ste100-q12-2026-12-28.md is reconciled by scope.
No mechanism change; spec text now states the scope
of each check at every site.

## Sites changed

- `docs/spec/top/LAVA-GPU_HW_Architecture.md` section
  6.2: handle check one time at resolution, by
  reference to Formats section 10; no per-access
  bounds checking scoped to descriptor data.
- `docs/spec/top/LGPU_Interface_Formats.md` section
  10: containment check at handle resolution, handle
  only; data access by reference to HW section 6.2.
- `docs/spec/isa/LGPU_Shader_ISA_Spec.md` section 5.3:
  handle-only scope lines after the warp-fault rule.
  Section 11 ADR index extended ADR-0016 to ADR-0020
  (it stopped at ADR-0015).
- `docs/spec/block/LGPU_Block_Function_Lists.md` TEX
  item 2: handle-only scope lines.
- `docs/spec/top/Base_Model_Spec_LAVA-GPU.md`
  descriptor-set text: handle-at-resolution and
  no-per-access lines after the bounds statements.
- `docs/adr/ADR-0020-containment-at-handle-resolution.md`:
  new ADR. Gates pass: hard to reverse (memory-path
  datapath), surprising without context (two spec
  statements read as a conflict), real trade-off
  (common-path comparators vs API-contract checking).
  Options (b) and (c) rejected with reasons in the ADR.

## Restatement sweep

Grep for bounds/containment/handle-resolution over
`docs/spec/`: remaining sites are AS header bounds,
SFU error bounds, bus-model bounds checks (model
transport scope, not descriptor data), SW arena
append, and the dictionary handle entry (already
scoped to the handle check, ADR-0013). No site
restates the tension.

## Verification

STE100 checker and doc gates: see commit message.
