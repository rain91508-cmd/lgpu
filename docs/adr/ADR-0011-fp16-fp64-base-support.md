# ADR-0011: FP16 and FP64 in the base ISA, no packed forms

- Status: Accepted, restated by ADR-0015
- Date: 2026-11-28 (user)
- Source identifier: D-ISA-11 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

FP16 and FP64 support could be base ISA, a profile, or absent. Throughput and architectural support needed separation, as with physical warp width (ADR-0010).

## Decision

FP16/FP64 RULED 2026-11-28 (user): both are supported in the base ISA via the standard extensions (Zfh, D, as drafted) — not profiles, and no packed forms. Throughput per data type is an implementation parameter, decoupled from architectural support exactly as physical warp width is (ADR-0010): an implementation may run FP32 at reduced rate and FP64 at 1/16. FLEN is therefore 64 (as drafted). ADR-0015 restates this support in the Zhinx/Zhinxmin and Zdinx forms; there is no FLEN in the current base. Packed `f16x2` forms are excluded; packed math, if ever wanted, is a future decision on throughput data.

## Consequences

Support is architectural in every implementation. Rate is not. The example ratios were the user's illustration of the principle, confirmed 2026-11-28. Real-life anchors from the 2026-11-28 NVIDIA throughput study, per-SM per-clock with FP32 = 1: FP64 = 1/2 on datacenter parts, 1/64 on consumer parts; CUDA-core FP16 = 1x FP32 on consumer, 2x on Hopper; integer multiply = 1/2; SFU = 1/8 on every generation. Stage 2 picks LGPU's own ratios from these anchors (as drafted).

## Homes

ISA spec section 2 (Zdinx, Zhinx/Zhinxmin rows), section 3 (register file).

## Dependents

Code: isa/lgpu_isa.py (FP16/FP64 support comment).

## Supersession

Supersedes: none. Restated by ADR-0015 (inx forms, FLEN removed).

## Gaps

None.
