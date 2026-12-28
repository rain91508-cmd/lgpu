# ADR-0007: Standalone setrecon before the branch

- Status: Accepted
- Date: 2026-11-28, ruled option (a)
- Source identifier: D-ISA-7 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

Divergent branches need a named reconvergence point. The encoding choice was a standalone marker instruction or a branch-carried form (ISA spec section 5.1).

## Decision

`setrecon` encoding RULED (a) 2026-11-28: standalone instruction before the branch (NVIDIA SSY/BSSY form); base branches stay standard. Only the funct assignment remains Stage 2 polish (as drafted; the assignment is now pinned in ISA spec section 8). The marker must dominate the branch it serves and name its immediate post-dominator. The compiler must emit `setrecon` before every potentially divergent branch (ABI obligation, section 9).

## Consequences

Base-ISA branch encodings are unchanged. Reach tiers and escape companions extend this form under ADR-0014 and later landings; they do not change the standalone-marker decision.

## Homes

ISA spec section 5.1 (`setrecon` rows and branch semantics), section 8 (encoding plan), section 9 (compiler obligation).

## Dependents

Code: isa/lgpu_isa.py (setrecon encoding comments).

## Supersession

Supersedes: none. Extended by ADR-0014 (reach tiers).

## Gaps

The rejected option text is not recorded in the spec bullet.
