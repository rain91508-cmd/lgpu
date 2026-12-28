# ADR-0004: No VS export instruction

- Status: Accepted (standing in spec; ruling date not recorded)
- Date: not recorded
- Source identifier: D-ISA-4 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

Vertex-shader outputs needed a hand-off to clip and setup. AMD EXP streams outputs into a parameter cache without a memory round trip. In the LGPU data flow the vertex output buffer is already the designed hand-off, so a streaming export would optimize a path that is not on the critical list for v1 (ISA spec section 5.4).

## Decision

No VS export instruction; VS outputs are ordinary stores to the output slot (contra AMD EXP) (ISA spec section 5.4). The VS writes position and varyings with ordinary stores to its per-vertex output slot (section 9 ABI), which the clip/setup path reads from L2.

## Consequences

No export encoding exists in Xlgpu. Revisit only if Stage 2 profiles say otherwise (ISA spec section 5.4, as drafted).

## Homes

ISA spec section 5.4, section 9 (output slot ABI).

## Dependents

Code: isa/lgpu_isa.py section 5.4 comment (no VS export instruction in v1).

## Supersession

Supersedes: none.

## Gaps

No ruling date or option letter is recorded for this bullet.
