# ADR-0018: TG rate width parameterizable 1/2/4 points/cycle, coupled to SETUP bandwidth

- Status: Accepted
- Date: 2026-12-28 (user, queue Q8.4 option (b), against the
  scalar recommendation — ruling stands)
- Source identifier: Q8.4 (tessellator-pricing-2026-12-28.md)

## Context

ADR-0016 landed the dedicated TG per slice (Q8.1) at scalar
rate (1 point/cycle class) and ADR-0017 the L2 index arena
append (Q8.2). The pricing record recommended keeping scalar
rate: at 1 point + up to 6 indices per cycle TG produces up to
2 primitives/cycle, at/above the SETUP ceiling of
1 primitive/cycle, and only the trivial-TES-at-level-64 corner
(4,225 points/patch generated slower than TES could consume
them) is TG-bound — accepted under the rare-case rule. Q8.4
posed scalar vs wider point generation (2-4/cycle, datapath +
stitch parallelism for the rare corner). The user ruled (b)
wider, with SETUP bandwidth parameterizable: TG width must not
bottleneck geometry if SETUP widens past 1 primitive/cycle.
That coupling is the decision this ADR records; it reverses
ADR-0016's scalar-rate/no-widening text (the TG form itself is
unchanged).

## Decision

TG generation width is a parameter: 1/2/4 points/cycle,
default 2. Points emit in beats of up to width points, indices
in beats of up to 6*width indices (the scalar form's
1 point + 6 indices per cycle, scaled). Silicon form: width
replicated point-placement lanes — placement is a pure
function of factor context + point index, so lanes are
independent — and a stitch sequencer unrolled to issue
2*width triangles/cycle in ring order, trailing point
placement by a ring so the point and index streams overlap.
Generation cycles per patch are max(point beats, index
beats). Beats are consecutive slices of the scalar generation
stream, so point/index stream content and order are
bit-identical at every width; only beat boundaries and the
cycle account change. The functional core computes the scalar
stream and groups it into beats (rate = parameter + cycle
account; function is width-invariant), and the gate proves
stream identity plus beat/cycle fields at each width against
the scalar oracle.

SETUP bandwidth is the coupled parameter:
LGPU_SETUP_PRIMS_PER_CYCLE primitives/cycle, default 1 (the
current one-setup-unit-per-slice form). TG produces ~1.94
primitives per generated point at high levels (quad L=64:
8,192 primitives / 4,225 points), so the coupling rule is
width >= ceil(SETUP_PRIMS_PER_CYCLE / 2): width 1 covers
SETUP 1, width 2 covers SETUP 2 (approximately 4), width 4
covers SETUP 4 (approximately 8). Widening SETUP past
1 primitive/cycle is a parameter flip on both knobs, not a
TG redesign. SETUP widening itself is not landed here; the
parameter and the coupling rule are.

Default width 2, priced: quad L=64 generation cycles
4,225 (width 1) / 2,113 (width 2) / 1,057 (width 4); TES warp
fill 32/16/8 cycles; point stream 8/16/32 B/cycle, index
arena write 12/24/48 B/cycle. Datapath cost scales with
width: ~8 small multiplies per placement lane (u and v),
stitch issue unroll 2*width triangles/cycle, beat registers
20*width bytes; state stays sub-KB per slice at every width.
Width 2 covers the first SETUP widening step and halves the
trivial-TES corner at half the lane/issue cost of width 4;
width 4 remains a parameter value if SETUP goes wider. The
rare-case cost the pricing record argued against is accepted
by ruling.

Landed form (tessellator-q84-2026-12-28.md): width in the TG
core (lgpu_tg_init width argument, beat emit sink,
lgpu_tg_flush_beats cycle account; identical lgpu/mesa
copies), the job format (request width, 0 = default, other
values outside 1/2/4 BAD_REQ; result width/beat/cycle
fields, 128 B/64 B sizes kept), firmware stamps the default,
mesa carriage takes the width parameter (LGPU_TG_WIDTH model
knob, default 2). Index carriage (ADR-0017) is unchanged:
index beats feed the same 64-index staging FIFO and arena
append; FIFO flush counts are width-invariant.

## Consequences

TG rate is no longer a fixed scalar assumption anywhere in
the geometry front-end: any future SETUP widening prices
against the coupling rule instead of rediscovering TG as the
bottleneck. Verification surface grows by the width
dimension, carried by running the full TG differential at
each width (bit-exact vs the scalar oracle) plus beat/cycle
field assertions; the stitch sequencer's ring-order issue at
2*width triangles/cycle is the silicon-form obligation the
functional beat form stands for. The trivial-TES level-64
corner halves at the default width. Nothing downstream
changes form: TES warp formation, arena append, PA
sequential read, and binning see identical streams.

## Homes

HW architecture section 3.1 (Geometry Front-End, TG/SETUP),
Base Model Spec TG and SETUP sections, Block Function Lists
(Geometry Front-End, TG), record docs/records/LAVA-GPU_Block_Deep_Dive.md TG section. Code:
lgpu blocks/geom/lgpu_tg_core.h + lgpu_tg.c,
blocks/common/lgpu_tg.h (width/SETUP parameters, job/result
fields), blocks/firmware/firmware.c (width stamp),
blocks/checker/tg_diff.py (width differential), mesa
draw_tess.c TG carriage (width knob), tools/gen_tg_core.py.

## Dependents

ADR-0016 (the TG whose scalar-rate text this supersedes in
part; its Q8.4 gap closes here), ADR-0017 (index carriage
unchanged, beat-fed). Records:
tessellator-pricing-2026-12-28.md (priced options, scalar
recommendation), tessellator-2026-12-28.md (Q8.1 landing),
tessellator-q82-2026-12-28.md (Q8.2 landing, Q8.4 pose),
tessellator-q84-2026-12-28.md (this landing, Q8.5 pose).
Queue Q8 closed with Q8.5 (ADR-0019 bit-exact contract).

## Supersession

Partial: ADR-0016's scalar-rate decision ("at scalar rate
... the trivial-TES at level-64 corner is accepted under the
rare-case rule, no widening") is superseded by the width
parameter above. ADR-0016's TG form, ADR-0017's carriage:
unchanged.

## Gaps

(Q8.5 exactness contract closed by ADR-0019.)
SETUP widening past
1 primitive/cycle is parameterized and coupled, not landed:
no second setup unit exists yet. Block-pipeline draw
integration (TCS->TG->TES) still waits on TCS/TES SH dispatch
forms.
