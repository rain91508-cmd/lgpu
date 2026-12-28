# ADR-0001: RV64 base ISA

- Status: Superseded by ADR-0015
- Date: not recorded (draft status 2026-11-28)
- Source identifier: D-ISA-1 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

The shader ISA needed a RISC-V base selection (ISA spec section 2).

## Decision

Base = `rv64imaf_zicsr_zba_zbb_zbs_zca_xlgpu` (ISA spec section 2, as drafted).

## Consequences

The RV64 base did not survive. ADR-0015 replaced it with an RV32 base and one 32-bit register file. No current spec text may state the RV64 base as current behavior.

## Homes

ISA spec section 2 (current text states the ADR-0015 base).

## Dependents

Superseded by ADR-0015. Historical references only: docs/plans/LGPU_Implementation_Plan.md (decision count), docs/records/ (append-only, not edited).

## Supersession

Supersedes: none. Superseded by: ADR-0015 (base and address space).

## Gaps

No ruling date or option letter is recorded for this bullet. It stood under the section 11 header "Decisions (recommendations, for the user's ruling)".
