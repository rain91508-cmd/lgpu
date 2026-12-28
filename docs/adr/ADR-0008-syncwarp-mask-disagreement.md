# ADR-0008: Syncwarp mask disagreement is defined

- Status: Accepted
- Date: 2026-11-28, ruled option (a)
- Source identifier: D-ISA-8 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

`syncwarp` takes an explicit member mask. Lanes could present different mask values. Legal masks originate from `ballot`, `activemask`, or `vote`, whose results agree across participants (ISA spec section 5.1).

## Decision

`syncwarp` mask disagreement RULED (a) 2026-11-28: uniformity is a compiler obligation; on disagreement the lowest-numbered participating lane's mask is authoritative (defined, not UB) (ISA spec section 5.1). Participants are the lanes named in the mask register intersected with live lanes. The rendezvous acts as an acquire and release fence among the participating lanes.

## Consequences

Executors must implement the lowest-lane rule deterministically. Disagreement is never undefined behavior in FL, CL, or RTL.

## Homes

ISA spec section 5.1 (`syncwarp` row), section 5.2 (member mask rule for collectives).

## Dependents

Code: isa/lgpu_isa.py groups the section 5.1 rulings in one comment (ADR-0007/0008/0009). No other site names this identifier.

## Supersession

Supersedes: none.

## Gaps

The rejected option text is not recorded in the spec bullet.
