# ADR-0015: RV32 base pivot and 32-bit address space

- Status: Accepted
- Date: 2026-12-08 (user), landed as Landing 1 on 2026-12-12
- Source identifier: D-ISA-15 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

The SPR redesign needed one register file and one address space. The design record is docs/records/LGPU_SPR_RV32_Design.md. The base was RV64IMAFD + Zfh through 2026-12-08 (ISA spec section 2 history note, as drafted).

## Decision

Base pivot + address space RULED 2026-12-08 (user), landed as Landing 1 (2026-12-12): the base becomes RV32GC + Zfinx/Zdinx/Zhinx/Zhinxmin + Zacas (ISA spec section 2) — one 32-bit register file, FP as bit patterns in x-registers (FP64 in even-odd pairs), no f register file, superseding ADR-0001's RV64 base and restating ADR-0011's FP16/FP64 support in the inx forms (FLEN is gone; there is no FLEN). Shader addresses are 32-bit GPU addresses in one space (section 6); an unmapped access is a clean fault with the address and access kind recorded. Handles (ADR-0013) become opaque 32-bit table offsets. The param block (section 9) is re-packed to 32-bit words at the same indices. Memory atomics are standard `AMO*.W` + Zacas `AMOCAS.W/D`; 64-bit and floating-point RMWs without a standard encoding are compiler CAS retry loops, not custom encodings. Image atomics stay in the iatom group (section 5.3).

## Consequences

Host addresses never appear in shader-visible registers. A 64-bit integer is an even-odd register pair, never an address. The march string is spelled out because the G shorthand would drag in the separate-file F/D extensions.

## Homes

ISA spec section 2, section 3, section 6, section 9. Design record: docs/records/LGPU_SPR_RV32_Design.md. Top set: docs/spec/top/LGPU_SPR_Slot_Table.md.

## Dependents

Records: docs/records/fallback311-2026-12-27.md names this decision as the earlier base pivot (append-only, not edited). Code sites carry the current base in isa/lgpu_isa.py without naming this identifier.

## Supersession

Supersedes: ADR-0001. Restates: ADR-0011. Amends: ADR-0013 (handle width), ADR-0014 (param-block packing), ADR-0002 (atomic forms).

## Gaps

None.
