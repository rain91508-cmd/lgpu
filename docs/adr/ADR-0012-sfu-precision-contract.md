# ADR-0012: SFU precision contract, PTX form

- Status: Accepted
- Date: 2026-11-28, ruled option (a)
- Source identifier: D-ISA-12 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

SFU operations (rcp, rsqrt, sqrt.approx, exp2, log2, sin, cos) need a precision contract that FL, CL, and RTL can all meet bit-for-bit. The hardware trig domain needed a bound (ISA spec section 8).

## Decision

SFU precision contract RULED (a) 2026-11-28: PTX-form — published per-op error bounds (PTX `.approx` ceilings), one FL-defined algorithm per op, CL/RTL bit-identical to FL; hardware trig domain [-pi, pi] with compiler range reduction outside it (ISA spec section 8). The algorithms stand in docs/spec/top/SFU_Algorithms.md; the executable reference is tools/sfu_ref.py.

## Consequences

A divergence from the contract algorithm is a bug, not a tolerance question. Reference renders and CTS comparisons must state whether shader math follows this contract or stock Lavapipe math.

## Homes

ISA spec section 8 (SFU precision contract). Top set: docs/spec/top/SFU_Algorithms.md (algorithms and measured errors).

## Dependents

Code: isa/lgpu_isa.py, tools/sfu_ref.py, tools/sfu_validate.py, model/fl/README.md, blocks/checker/m3_sfu_diff.py, blocks/sh/lp_lgpu_interp.c. Spec: docs/spec/block/LGPU_Block_Function_Lists.md. Plans: LGPU_Block_Validation_Plan.md, LGPU_CTS_Phase1.md, LGPU_Reference_Build.md, Mesa_LGPU_Sim_Plan.md, Shader_ISA_Bringup_Plan.md. Records naming it are append-only and not edited.

## Supersession

Supersedes: none.

## Gaps

The rejected option text is not recorded in the spec bullet.
