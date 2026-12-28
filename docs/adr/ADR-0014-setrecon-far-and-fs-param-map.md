# ADR-0014: Setrecon reach tiers and the FS param-block map

- Status: Accepted, amended 2026-12-27 (xfar, wide)
- Date: 2026-11-29 (user); amendments 2026-12-27
- Source identifier: D-ISA-14 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

The S5 fork carried local pins that the spec had not adopted: a wide-reach `setrecon` form for large shaders and an FS param-block layout. Later, descriptor-buffer codegen and ray-query traversal shaders exceeded each reach tier in turn (records below).

## Decision

S5 fork-local pins adopted RULED 2026-11-29 (user): `setrecon.far` (custom-0 f7=0x04, 18-bit offset) is a spec'd second `setrecon` form alongside the 13-bit base form (ISA spec sections 5.1, 8; the section 8 `shfl` reservation narrows to f7=0x05-0x07 — `shfl` remains unencoded, so nothing implemented changes), and the FS param-block layout is one authoritative map (section 9): descriptor tables at qwords 0..3, one handle qword per tex slot at 4..35 (32-slot cap), constant-buffer bases at 36..51, reserved 52..67, position coefficients at 68 (as drafted; ADR-0015 re-packs the block to 32-bit words at the same indices). The adoption changes no implementation behavior; it conforms the contract to what the Mesa sim and Spike extlib already execute. Amendment 2026-12-27 (deferred batch): `setrecon.xfar` trio (f7=0x0D/0x0E/0x0F, sections 5.1/8) — third reach tier, `.far` layout with the field a signed word offset, +/-512 KiB. Encoding-clean and backward-compatible: narrowest-tier encoding leaves every previously encodable program bit-identical; old decoders fault on the new funct7 values. Retires the descriptor-buffer multiple/push codegen declines (fixup offsets to 227,628). Amendment 2026-12-27 (fallback311 RT family): `setrecon.wide` two-word tier (f7=0x13 hi + 0x14/0x15/0x16 consumers, sections 5.1/8) — fourth reach tier, signed 36-bit byte offset relative to the consumer PC, for reconvergence points past `.xfar` range (ray-query traversal in tessellation stages, 4096-shader RT dispatchers; text to ~1.5 MiB). Encoding-clean and backward-compatible: funct7 0x13-0x16 were unallocated in custom-0 (0x10-0x12 are fence), the pair is emitted only on the translator retry path after a single-word reach decline, so every previously encodable program is bit-identical, and old decoders fault on the new funct7 values rather than misdecoding.

## Consequences

Encoders emit the narrowest form that reaches: base, then `.far`, then `.xfar`, then the `.wide` pair. Every previously encodable program stays bit-identical at each amendment. Decoders accept all tiers and fault cleanly on unknown funct7 values. The `.wide` consumer clears the pending-hi state (0 at program start, preserved across warp slice suspend/resume).

## Homes

ISA spec section 5.1 (reach-tier rows), section 8 (encoding rows), section 9 (param-block map).

## Dependents

Code: isa/lgpu_isa.py, tools/gen_enc_h.py, tools/lgpu_enc.h, blocks/sh/lgpu_enc.h, blocks/sh/lp_lgpu_interp.c. Plans: docs/plans/LGPU_Block_Validation_Plan.md. Records: docs/records/deferred-batch-2026-12-27.md, docs/records/fallback311-2026-12-27.md, docs/records/entrants-fix-2026-12-25.md, docs/records/ci-recount-2026-12-27.md, docs/records/Mesa_LGPU_Sim_Phase_Summary.md (append-only, not edited).

## Supersession

Supersedes: none. Extends ADR-0007. Param-block packing amended by ADR-0015. ADR-0015 is the earlier base pivot; the xfar and wide tiers amend this ADR, not ADR-0015.

## Gaps

None.
