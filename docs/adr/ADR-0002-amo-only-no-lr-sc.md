# ADR-0002: AMOs only, no LR/SC

- Status: Accepted (standing in spec; ruling date not recorded)
- Date: not recorded
- Source identifier: D-ISA-2 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

Shader atomics needed a primitive form. A per-lane reservation under a shared warp PC has no clean meaning: lanes reserve independently but issue jointly, and a failed SC in a subset re-opens divergence inside the retry loop. Neither PTX nor AMD exposes a load-linked primitive to shaders; both expose atomic operations (ISA spec section 2, component A).

## Decision

LR/SC excluded; AMOs only, scope determined by address (ISA spec sections 2, 5.5). LR/SC encodings raise illegal-instruction in the shader environment. Memory atomics are standard `AMO*.W` plus Zacas `AMOCAS.W/D` under ADR-0015; 64-bit and floating-point RMWs without a standard encoding are compiler CAS retry loops, not custom encodings.

## Consequences

Atomic scope follows the address: SLM addresses execute in-core at workgroup scope, global addresses at L2 at gpu scope. No scoped-AMO encoding space exists.

## Homes

ISA spec section 2 (component A, Zacas), section 5.5 (base AMOs row), section 7.

## Dependents

Code: blocks/sh/lp_lgpu_interp.c (LR/SC outside the ISA, faults). Mesa-side comment references are named in the Q11/Q12 audit record and are not edited from this repo.

## Supersession

Supersedes: none. Amended in form by ADR-0015 (AMO widths and CAS loops).

## Gaps

No ruling date or option letter is recorded for this bullet.
