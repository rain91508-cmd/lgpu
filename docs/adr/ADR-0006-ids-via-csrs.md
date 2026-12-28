# ADR-0006: IDs via CSRs, minimal entry registers

- Status: Accepted (standing in spec; ruling date not recorded)
- Date: not recorded
- Source identifier: D-ISA-6 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

Launch identity (thread, workgroup, pixel, vertex, and related IDs) needed an architectural home. AMD packs launch state into SGPRs and VGPRs; this design does not (ISA spec sections 4, 9).

## Decision

IDs via CSRs, minimal entry registers (contra AMD's packed launch SGPRs/VGPRs) (ISA spec sections 4, 9). Identity and configuration values are read-only custom CSRs. No writable Xlgpu CSRs exist in v1; FP control is the standard `fcsr`.

## Consequences

Entry state stays in the param block and launch context. A CSR read returns the executing lane's value for per-lane CSRs and the same value in every lane for uniform CSRs.

## Homes

ISA spec section 4 (CSR map), section 9 (launch ABI).

## Dependents

No code or plan site names this decision identifier directly. Later CSR additions (stage, tessellation, draw identity) extend section 4 under their own landings, not under this ADR.

## Supersession

Supersedes: none.

## Gaps

No ruling date or option letter is recorded for this bullet.
