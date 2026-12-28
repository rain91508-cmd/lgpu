# ADR-0010: Architectural warp width is 32 threads

- Status: Accepted
- Date: 2026-11-28 (user)
- Source identifier: D-ISA-10 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

The architectural warp width sets mask width, stack bound, fragment stamp pairing, and per-warp register state. An earlier width-16 sub-decision stood in the draft (ISA spec section 11 bullet, as drafted).

## Decision

Warp width RULED 2026-11-28 (user): the architectural warp is 32 threads (superseding the earlier width-16 sub-decision), matching NVIDIA and AMD-graphics. The physical SIMD width is an implementation choice; a warp may execute over multiple cycles.

## Consequences

Consequences absorbed across the documents: masks are 32-bit, the ADR-0009 stack bound becomes 31 live entries at depth 32, a fragment warp pairs two 4x4 stamps of one primitive (ISA spec section 5.4), and per-warp register state is 32 threads' worth regardless of physical width. Residency in warps is where implementations pay for the wider warp. The v1 model configuration uses physical width 16, two passes per warp instruction.

## Homes

ISA spec section 1.2, section 3, section 4 (`lgpu.warpwidth`), section 5.4 (fragment-warp composition). Top set: Base_Model_Spec_LAVA-GPU.md `XVE_SIMD` parameter.

## Dependents

Code: isa/lgpu_isa.py, model/common/params.py, blocks/common/lgpu_m5.h (`LGPU_WARP_LANES`). Plans: docs/plans/LGPU_Implementation_Plan.md, docs/plans/Mesa_LGPU_Sim_Plan.md. Record: docs/records/NVIDIA_SIMT_PTX_Study.md (append-only).

## Supersession

Supersedes: the earlier width-16 sub-decision (no separate ADR; it never left the draft).

## Gaps

None.
