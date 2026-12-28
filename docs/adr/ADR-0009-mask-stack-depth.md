# ADR-0009: Mask-stack depth equals the warp-width parameter

- Status: Accepted, amended 2026-12-25
- Date: 2026-11-28, ruled option (a), as parameterized; amended 2026-12-25 (escape points)
- Source identifier: D-ISA-9 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

The hardware mask/PC stack needed a depth bound. Along any chain of nested divergent regions each level's active mask is a proper subset of its parent's, mask sizes strictly decrease, and a 1-lane mask cannot split (ISA spec section 3).

## Decision

Mask-stack depth RULED (a) 2026-11-28, as parameterized: depth = the warp-width parameter (never a hardcoded constant), overflow faults the warp. At depth = warp width, overflow is provably unreachable for structured divergence (ISA spec section 3), so no spill mechanism and no compiler depth accounting exist in the design. Amended 2026-12-25 (escape points): parked escape sets sit on the same stack and accumulate across loop iterations, so the implementation bound covers divergence frames plus parked sets (FL sim: 128); overflow still faults.

## Consequences

At warp width 32 the divergence bound is 31 live entries at depth 32 (ADR-0010). Implementations size the stack from the parameter and fault on overflow. The compiler owes no depth accounting.

## Homes

ISA spec section 1.3, section 3 (mask/PC stack), section 5.1 (escape companions).

## Dependents

Code: isa/lgpu_isa.py, blocks/sh/lp_lgpu_interp.h, blocks/sh/lp_lgpu_interp.c. Record: docs/records/admit-mechanism-2026-12-25.md (append-only, not edited).

## Supersession

Supersedes: none. Bound restated at width 32 by ADR-0010.

## Gaps

The rejected option text is not recorded in the spec bullet.
