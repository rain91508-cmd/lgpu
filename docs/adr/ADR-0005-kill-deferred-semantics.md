# ADR-0005: Deferred kill semantics

- Status: Accepted (standing in spec; ruling date not recorded)
- Date: not recorded
- Source identifier: D-ISA-5 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

Fragment discard interacts with quad derivative computation. The AMD whole-quad lesson is that dead lanes still feed quad data flow (ISA spec section 5.1, `kill` row).

## Decision

`kill` has deferred semantics: dead lanes keep feeding quad data flow, lose all side effects (AMD whole-quad lesson) (ISA spec section 5.1). A dead lane produces no further memory effects, no `rtwrite` contribution, and no barrier participation. Its register values remain readable by `shfl` and derivative lowering, and its quad still completes derivative computations.

## Consequences

Side-effect removal and data-flow removal are separate. `groupmask`, `ballot`, and derivative lowering must state dead-lane treatment explicitly (ISA spec section 5.1).

## Homes

ISA spec section 5.1 (`kill`, `groupmask`, `ballot` rows), section 5.4 (`rtwrite`, `endpgm`).

## Dependents

No code or plan site names this decision identifier directly. Dependents are the section 5.1 rows above.

## Supersession

Supersedes: none.

## Gaps

No ruling date or option letter is recorded for this bullet.
