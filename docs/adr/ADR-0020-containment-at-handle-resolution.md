# ADR-0020: Containment at handle resolution only, no per-access bounds check

- Status: Accepted
- Date: 2026-12-28 (user, grill option (a))
- Source identifier: HW section 6.2 vs Formats section 10 tension
  (ste100-q12-2026-12-28.md flag)

## Context

HW Architecture section 6.2 stated hardware does no
per-access bounds checking, with checking only in the
shader binary. Interface Formats section 10 stated a
handle lies fully inside its table byte size and
violations fault the warp. Read without scope, the two
statements conflict: one denies a hardware check, the
other requires one. ISA section 5.3, Block Function
Lists TEX item 2, Base Model descriptor text, and the
project dictionary handle entry all state the handle
check. The implemented mechanism checks the handle
against the table at resolution and does no range check
on buffer or image data access through the descriptor.

Options posed: (a) containment at handle resolution
only, no per-access check, reconciled by scope;
(b) per-access bounds checking in hardware, comparator
and range state on every memory operation; (c) no
containment, region fault only, handle check withdrawn.

## Decision

Option (a). Hardware checks a handle one time, at
handle resolution: alignment to descriptor size and
full containment inside the table byte size. A
violation faults the warp. That check covers the
handle only. Hardware does no per-access bounds
checking on descriptor data; buffer and image data
access has no range check, and data-access checking
is a shader-binary and API-contract matter.

Option (b) is rejected: comparator datapath and range
state on the common memory path buy protection the
API contract already assigns to the shader and driver.
Option (c) is rejected: the handle check is the one
cheap boundary between shader-shaped data and
driver-built descriptor tables; removing it lets a
loaded handle value address outside its table.

## Consequences

Spec text states scope at every site: HW section 6.2
(data access, no per-access check, handle check by
reference to Formats section 10), Formats section 10
(handle check at resolution, data access by reference
to HW section 6.2), ISA section 5.3, Block Function
Lists TEX item 2, and Base Model descriptor text.
No mechanism changes; this ruling records the
implemented contract. Reopening requires a new ruling
with priced datapath for option (b) or a named
containment loss for option (c).

## Homes

HW Architecture section 6.2, Interface Formats
section 10, ISA section 5.3, Block Function Lists
TEX item 2, Base Model descriptor-set text, project
dictionary handle entry.

## Dependents

ADR-0013 (descriptor handles into resident tables;
its handle check is scoped here). Records:
ste100-q12-2026-12-28.md (tension flag),
containment-ruling-2026-12-28.md (this ruling).

## Supersession

None. Scopes ADR-0013; supersedes no decision.

## Gaps

None.
