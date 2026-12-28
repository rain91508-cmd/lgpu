# ADR-0003: Scoreboard interlock, no wait counters

- Status: Accepted (standing in spec; ruling date not recorded)
- Date: not recorded
- Source identifier: D-ISA-3 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

Loads and send-class instructions complete asynchronously. The ISA needed a latency rule. AMD `s_waitcnt` is the documented alternative; it was rejected for v1 because the interlock keeps the FL model and the ISA contract simpler, and wait counts are microarchitecture-shaped state (ISA spec section 1.6).

## Decision

Latency handling by hardware scoreboard interlock; no wait-counter instructions (contra AMD `s_waitcnt`) (ISA spec section 1.6). The warp stalls if an instruction reads a register with an outstanding producer. There is no tex.sync instruction: reading a register with a pending tex result parks the warp (docs/plans/LGPU_Block_Validation_Plan.md G7).

## Consequences

Compiler output carries no wait counts. Send-class completion is observed only at first use, at barriers and fences, and at `endpgm` drain points named in the spec and plans.

## Homes

ISA spec section 1.6, section 3 (scoreboard state), section 5.3 (send class).

## Dependents

docs/plans/LGPU_Block_Validation_Plan.md G7 (tex asynchronous, implicit synchronization only). No code site names this decision identifier directly.

## Supersession

Supersedes: none.

## Gaps

No ruling date or option letter is recorded for this bullet.
