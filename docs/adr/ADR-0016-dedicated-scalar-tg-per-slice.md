# ADR-0016: Dedicated scalar tessellation generator (TG) per slice

- Status: Accepted
- Date: 2026-12-28 (user, queue Q8.1 option (a))
- Source identifier: Q8.1 (tessellator-pricing-2026-12-28.md)

## Context

TCS, TES, and the VS feeding them execute on the sim; the
tessellator between TCS and TES was host fixed-function code
(lavapipe draw module calling the Microsoft CHWTessellator
reference), so tessellation had no hardware form and the
whole-pipeline execution claim was capped. The pricing record
censused the generator -- integer FXP 15.16 core, 24 B of
factors per patch in, up to 4,225 points + 24,576 indices per
patch out at level 64 -- and priced four forms against the
partition, bandwidth-coherence, rare-case, and no-native-FP
rules: (a) dedicated scalar TG per slice, (b) shader-array
subdivision kernel, (c) host-retained with tessellation out of
scope; firmware-computed was priced and rejected (chip-wide
serial bottleneck).

## Decision

Option (a), as drawn in the HW architecture (section 3.1): a
dedicated scalar TG in each slice's Geometry Front-End,
between TCS output and TES dispatch. The generator is the
scalar FXP 15.16 subdivision core -- factor front-end
(clamp/cleanse/ceil/parity), point placement against the
65-entry reciprocal LUT, ring/trapezoid stitch sequencer --
streaming domain points toward TES warp formation and
indices toward PA, at scalar rate (1 point/cycle class,
at/above the SETUP primitive-rate ceiling; the trivial-TES
at level-64 corner is accepted under the rare-case rule, no
widening). State is sub-KB per slice (factor contexts +
sequencer counters); worst-case point/index buffers do not
materialize in TG. The datapath is integer: factor edge work
is integer bit operations on f32 patterns, so TG has no FP
datapath and needs no SoftFloat seam. Patches partition by
primitive range across slices like VS work; no cross-slice
traffic, no tile-SRAM interaction (geometry phase).

Landed form (tessellator-2026-12-28.md): one TG core
(lgpu_tg_core.h, identical copies in lgpu blocks/geom/ and
the mesa fork draw module) transcribed operation-for-
operation from the host reference generator, bit-exact
against it; the TG block process on the Q_TG ring +
doorbell/status-poll form; the mesa CTS path's per-patch
host call replaced by the same core. Index carriage in the
integrated pipeline was Q8.2, since ruled (a) L2 index arena
append (ADR-0017); rate width was Q8.4, since ruled (b)
wider against this ADR's scalar-rate text (ADR-0018,
parameterizable 1/2/4 points/cycle default 2, coupled to
SETUP bandwidth); the exactness contract Q8.5 was since
ruled (a) bit-exact transcription as contract
(ADR-0019).

## Consequences

The tessellator leaves the host: every programmable stage
plus the fixed generator between them now has a hardware
form, and the CTS path executes subdivision on the TG model
for both sim and declined TES carriage (bit-exact, so
verdict-neutral). Verification surface is the stitch
sequencer (3 domains x 3 spacings x winding x point mode),
carried by the bit-exact differential against the host
generator. The shader array pays no subdivision occupancy
tax (option (b)'s permanent cost), and no host round-trip
breaks the geometry phase (option (c)/(d)).

## Homes

HW architecture section 3.1 (Geometry Front-End), Base Model
Spec TG section, Block Function Lists (Geometry Front-End,
TG), record docs/records/LAVA-GPU_Block_Deep_Dive.md TG section. Code: lgpu
blocks/geom/lgpu_tg.c + lgpu_tg_core.h, blocks/common/
lgpu_tg.h (job/result formats), mesa draw_tess.c TG carriage.

## Dependents

Records: tessellator-pricing-2026-12-28.md (the priced
options and Q8.1-Q8.5), tessellator-2026-12-28.md (the
landing), queue-leftovers-2026-12-28.md (Q8 priced state).
ISA spec section 9 TES/TCS carriage text names TG as the
generator. ADR-0017 (Q8.2 L2 index arena append) extends
this decision; ADR-0018 (Q8.4 TG width parameter) supersedes
its scalar-rate text in part. ADR-0019 (Q8.5 bit-exact
contract) completes the chain; queue Q8 closed
(Q8.2 ADR-0017, Q8.3 answered by Q8.1 landing, Q8.4
ADR-0018, Q8.5 ADR-0019).

## Supersession

Partial, by ADR-0018: the scalar-rate/no-widening text above
is superseded by the Q8.4 width parameter; the TG form
stands. First ADR past the extracted D-ISA set (ADR-0001 to
ADR-0015, queue Q11).

## Gaps

(Q8.5 exactness contract closed by ADR-0019.)
(Q8.4 rate provisioning closed by
ADR-0018.) (Q8.2 index carriage closed by ADR-0017; Q8.3
CTS/sim carriage sequencing answered by the Q8.1 landing --
the mesa shim change landed under Q8.1's commission, not
separately ruled.) Block-pipeline draw integration
(TCS->TG->TES in the block model) waits on TCS/TES SH
dispatch forms; the TG block and firmware dispatch form
landed ahead of it.
