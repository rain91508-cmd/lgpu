---
kind: audit
date: 2026-12-28
topic: tessellator-pricing
queue-id: Q8
blocks: []
supersedes: []
---

# Q8 tessellator hardware form — options priced (2026-12-28)

Pricing only; no implementation, no mesa change. Tips: lgpu master
eb08abb, mesa-lgpu `lgpu-sim` bde78d1. Queue Q8 (Category A, open):
"tessellator host fixed-function — hardware form undecided". TCS and
TES execute on the sim (stage-exec landings 1–2), the VS feeding them
executes on the sim (vs-widening), TES compact patch IO is admitted
(Q15) — the tessellator (patch subdivision between TCS and TES) is
the last programmable-pipeline-adjacent function still carried by
host fixed-function code in lavapipe's draw module. This record
censuses what that code computes, prices four hardware forms against
the standing rules (partition rule, rare-case HW rule,
bandwidth-coherence rule, fixed-function no-native-FP rule), and
poses the Category A questions. It does not edit `docs/queue.md`.

## Census: what the tessellator computes today

Host path (mesa fork, read at bde78d1): per patch,
`draw_tess_eval_shader_run` (`draw_tess.c`) fetches the six
tessellation factors from the TCS output record
(`llvm_fetch_tess_factors`: outer[4] + inner[2] f32, default levels
if the TCS wrote none), calls `p_tessellate`, then runs TES once per
generated domain point with the point's (u, v) coordinates and the
factors, and appends the generated indices (rebased to u16) to the
primitive stream that PA consumes after TES. The generator is
`CHWTessellator` (`src/gallium/auxiliary/tessellator/`, the
Microsoft reference tessellator, 2,654 lines C++ + 457 header)
behind the `p_tessellator` wrapper.

Inputs per patch are tiny: 24 B of factors plus pipeline state
(domain quads/triangles/isolines, spacing equal/fractional-odd/
fractional-even, winding cw/ccw, point mode — 6 mode bits). The TCS
patch record itself (≤32 vertices × output slots) never passes
through the tessellator; TES reads it directly. Any hardware form
therefore sits on a narrow input and a wide output.

The core algorithm is already integer fixed-point, not FP:
coordinates are FXP 15.16, point placement (`PlacePointIn1D`) is
two small multiplies against a 65-entry fixed reciprocal LUT
(260 B ROM) plus a fractional-spacing lerp (2 mul-adds) and a flip;
connectivity is ring/trapezoid stitching (`StitchRegular`,
`StitchTransition`) — integer index arithmetic under a sequential
ring-walk control flow. FP appears only at the edges: factor
clamp/cleanse/ceil during factor processing (compares, min/max,
`ceil` for equal spacing; NaN and ≤0 outer factors cull the patch),
and `fixedToFloat` on output (int-to-float plus divide by 2^16,
exact). There is no transcendental, no divide in the datapath, no
FP multiply in the generator core.

Output volume per patch (levels clamp to [1, 64];
`maxTessellationGenerationLevel = 64` advertised):

| domain / level | points | indices | primitives | TES warps (32-lane) |
|---|---|---|---|---|
| quad L=1 | 4 | 6 | 2 tri | 1 |
| quad L=4 | 25 | 96 | 32 tri | 1 |
| quad L=8 | 81 | 384 | 128 tri | 3 |
| quad L=16 | 289 | 1,536 | 512 tri | 10 |
| quad L=32 | 1,089 | 6,144 | 2,048 tri | 35 |
| quad L=64 | 4,225 | 24,576 | 8,192 tri | 133 |
| tri L=64 | ~2,145 | 12,288 | 4,096 tri | 68 |
| isoline 64×64 | 4,225 | 8,192 | 4,096 line | 133 |

Point bytes are 8 B/point (u, v f32); index bytes in draw form are
2 B/index (u16), so indices dominate output traffic: quad L=16
emits 2.3 KB of points + 3.0 KB of indices per patch, L=64 emits
33.8 KB + 49.2 KB. The host form materializes worst-case buffers
per tessellator instance (`MAX_POINT_COUNT` 4,225 points,
`MAX_INDEX_COUNT` 24,576 indices: ~34 KB points + ~98 KB u32
indices + ~34 KB split u/v arrays ≈ 166 KB); a streaming hardware
form needs none of that (below). Amplification against the
neighbours: TCS is one warp per patch (≤32 invocations); TES is
one invocation per point, so TES:TCS warp ratio runs 1:1 at low
levels to 133:1 at quad L=64. Downstream, PA/SETUP consume one
primitive per index triple; SETUP at one unit per slice is already
the named primitive-rate ceiling (HW architecture §3.1).

CTS workload shape (`dEQP-VK.tessellation.*`, 1,103 cases;
863 Pass / 240 NotSupported, declined 0, TCS translated 8,679
instances, TES 8,670 — stage-exec record): tess_io 568 (IO
carriage, small levels), invariance 192, misc_draw 107,
user_defined_io 54, winding 48, primitive_discard 44 (outer ≤ 0
culling), shader_input_output 28, tesscoord 18,
geometry_interaction 18, common_edge 12, limits 8,
fractional_spacing 4, matrix_multiplication 2. Name census:
all three domains (triangles 170, quads 169, isolines 92 name
hits), all three spacings (equal 96, fractional-even 96,
fractional-odd 104), cw and ccw (130 each), point mode (106).
The subdivision-correctness core is invariance + winding +
common_edge + fractional_spacing (~256 cases): the generator must
place edge points identically for adjacent patches sharing an edge
and spacing mode, or cracks appear — determinism and edge
consistency are correctness requirements, not performance ones.
Actual per-case levels are not in the case names and were not
censused; CTS patch counts per case are small (translated-instance
counts above), so CTS prices correctness coverage, not throughput.
Throughput pricing below uses the level table and the SETUP
ceiling instead.

Standing architecture position: the HW architecture document
already draws the tessellator as **TG, fixed subdivision generator
in the per-slice Geometry Front-End** (§3.1, class A), and the base
model spec (§TG) and block deep-dive agree ("identical split to
llvmpipe: programmable hull/domain on the array, fixed generator in
ASIC"; patch buffer P2, generated points stream P0 into TES
dispatch). The block function list records TG subdivision
generation as *derived, unexercised* — `blocks/geom/` dispatches
the VS warp at the TG position and no gate workload tessellates.
Q8 is therefore not "where would it go" but "is the drawn form the
ruled form, at what rate and carriage".

## Option A — dedicated TG block per slice (as drawn)

Scalar streaming generator inside each slice's Geometry Front-End,
between TCS output and TES dispatch, fed patch jobs by the
firmware/CS dispatch path like the rest of GEOM.

- **HW cost.** One 32-bit integer datapath: factor front-end
  (6× clamp/ceil/compare), FXP point placement (~8 small
  multiplies per point, u and v), stitch sequencer (the
  control-dense part: 3 domains × spacing parity ring walks,
  trapezoid transitions), 260 B reciprocal ROM. Streaming state
  is sub-KB: factor contexts ~150 B, two ring index buffers
  2×65×2 B ≈ 260 B, a warp-sized point FIFO 32×8 B = 256 B.
  No 166 KB materialization. Replicated ×`NUM_SLICES` (5), still
  negligible beside 640 KB tile SRAM per slice. Order of the
  SETUP unit or smaller.
- **Bandwidth.** In: 24 B factors + mode per patch, read from the
  TCS output record in L2/arena. Out: points stream on-chip into
  TES warp formation (8 B/point, never leaves the slice); indices
  are the one stream that must wait — PA consumes them only after
  TES outputs return, and a patch carries up to 49 KB of them, so
  they append to an L2/DRAM index arena (the bin-arena pattern,
  §6.3) and PA reads them once: write+read 6 KB/patch at quad
  L=16, 98 KB/patch at L=64, through L2. Rate: scalar 1
  point/cycle with up to 6 indices/cycle produces ≤2
  primitives/cycle at high levels, at or above the 1
  primitive/cycle SETUP ceiling — TG is never the geometry-phase
  bottleneck at scalar width. A TES warp fills in 32 cycles;
  TES warp execution is far longer for any non-trivial TES, so
  point delivery hides under TES at every level.
- **Common/rare.** Common case (levels ≤16, non-trivial TES):
  fully hidden. Rare case (trivial TES at L=64): TG scalar rate
  bounds the patch at 4,225 cycles while TES could consume
  faster — accepted under the rare-case rule; widening the
  generator to cover it buys datapath for the corner the rule
  says to price cheap. Patch culling (outer ≤0/NaN) is a factor
  front-end compare, zero output, no TES dispatch.
- **Interfacing.** Firmware posts tessellation draw jobs on the
  existing Q_GEOM ring form (128 B request; new type + patch
  range + factor-record pointer + mode bits); GEOM/TG reads
  factors per patch, streams points to SH as TES warps (new SH
  dispatch form: 32 domain points + patch-record pointer, the
  TCS/TES param-tail carriage already exists), appends indices to
  the arena, PA reads indices + TES output records. No new
  doorbell, no tile-SRAM interaction (geometry phase, D1), no
  cross-slice traffic: a draw's patches partition by primitive
  range across slices like VS work today.
- **FP compliance.** Compliant by construction: the datapath is
  integer FXP; the only FP is factor clamp/ceil/compare and the
  exact output conversion. In the block model these route through
  the `lgpu_sfp.h` SoftFloat seam (f32_lt + seam min/max already
  exist; `ceil` needs one seam addition, round-to-+inf, or the
  bit-manipulation form the reference itself uses for pow2
  rounding). No native FP, no FP datapath in silicon.
- **Model work.** Block model: TG function in `blocks/geom/`
  (integer transcription of the FXP algorithm), Q_GEOM job type,
  SH TES dispatch form, index-arena format, firmware sequencing
  of TCS→TG→TES→PA per draw, plus a tessellating gate workload
  (none exists; TG is unexercised today) with a checker against
  the host generator's points/indices. CTS path: unchanged by
  this option alone — CTS runs lavapipe + sim, not the block
  model; moving CTS off host `p_tessellate` is a separate mesa
  shim carriage item (replace the per-patch host call with a
  device/sim job and return points/indices, or rework TES launch
  to consume a device point stream), priced under Q8.3 below.
- **Risks.** Stitch-sequencer verification surface (3 domains ×
  3 spacings × winding × point mode, fractional transitions) —
  mitigated by transcribing the reference algorithm rather than
  re-deriving subdivision, and by the invariance/common-edge CTS
  core as the acceptance shape. Index-arena traffic at sustained
  L=64 is real L2 bandwidth, but SETUP caps primitive rate
  before it caps TG.

## Option B — shader-array subdivision kernel

No new fixed-function block: a driver/firmware-launched kernel on
the Xe-cores (SH) between TCS and TES computes points + indices
into an arena; TES dispatches read points from memory. The form
exists in-tree as precedent: `src/poly/cl/tessellation.cl` +
`src/poly/tessellator.h` port the same Microsoft FXP algorithm to
a shader kernel (Asahi/libagx and KosmicKrisp carry it), so the
algorithm is proven shader-expressible.

- **HW cost.** Zero new datapath/SRAM. Cost moves to arena
  capacity and core occupancy.
- **Bandwidth.** Points join indices in memory traffic: write +
  read (points + indices) through L2 = ~10.6 KB/patch at quad
  L=16, ~166 KB/patch at L=64 — roughly double Option A's arena
  traffic, and the point stream crosses L2 instead of staying
  on-chip. Kernel work per patch is ~points scalar-equivalent
  operations executed on the same cores that must then run TES:
  subdivision and TES serialize on the array within the geometry
  phase. At common levels with non-trivial TES the kernel is a
  small fraction of TES work; with trivial TES it dominates —
  the same rare corner as A, but here it also evicts TES/VS
  occupancy.
- **Common/rare.** Lane efficiency is the structural tax:
  stitching is a sequential ring walk, and low-level patches
  (L=4 quad = 25 points) underfill a 32-lane warp; one workgroup
  per patch wastes lanes at exactly the common levels, while
  point-parallel formulation makes connectivity irregular
  (transition stitching). Launch granularity is per draw (grid
  over patches), so per-patch overhead is amortized, but a
  draw with few patches underfills the array.
- **Interfacing.** Firmware/driver sequencing gains a kernel
  dispatch between TCS and TES (compute-style launch, arena
  formats for points+indices, barrier before TES dispatch);
  TES input carriage changes from streamed points to arena
  reads. No GEOM change.
- **FP compliance.** SH is a processor and exempt from the
  fixed-function SoftFP rule; FXP integer ops and factor FP both
  execute natively. Compliant.
- **Model work.** Smallest HW work, largest SW work: kernel
  source + translator/ISA coverage for it, firmware launch
  sequencing, arena formats, TES carriage rework, occupancy/
  scheduling interaction with VS/TCS/TES in the geometry phase.
  CTS path: same separate shim item as A, plus the kernel would
  need to run on the sim for CTS to exercise it.
- **Risks.** Bandwidth-coherence: the subdivision tax lands on
  the shader array, the one resource TES also needs — return
  bandwidth (points) is produced by consuming request bandwidth
  (core cycles). Verification surface moves to kernel +
  scheduling, not smaller than A's sequencer. Partition rule
  points the other way: compute-dense + fixed → ASIC; B is
  justified only if verification/area budget outweighs the
  occupancy tax.

## Option C — firmware computes subdivision

The firmware processor (Spike) runs the FXP algorithm per patch
and writes points + indices to the arena; GEOM/TES consume as in
B. Zero HW cost; firmware is exempt from the SoftFP rule and the
algorithm is integer anyway; model work is small (firmware job
type + arena formats, no block change).

Priced and rejected on bandwidth coherence: firmware is one
control processor chip-wide, not per slice, so all slices'
tessellation serializes through it. At an estimated 50–200
instructions per generated point (placement + stitching +
arena stores), a quad L=16 patch costs ~15k–60k instructions
before TES can start; a modest 10k-patch tessellation draw is
150M–600M firmware instructions in the geometry phase, gating
every slice. That is a common-case bottleneck by construction,
and the partition rule classifies this function as dense, not
control. Viable only as a bring-up stepping stone to exercise
arena formats before A lands — not as the ruled form.

## Option D — host-retained (status quo)

Lavapipe's draw module keeps calling `p_tessellate` on the host;
no hardware form. Zero HW cost, zero model work, CTS green today
(863 Pass / 240 NotSupported, declined 0).

Priced as a scope decision, not a hardware form: Q8 stays open
permanently, the whole-pipeline execution claim stays capped at
"every programmable stage on the sim, tessellator on host", and
in a real system the geometry phase gains a per-draw host
round-trip (factors device→host, points/indices host→device)
that breaks the D1 phase model — geometry completion would wait
on the host. It is coherent only paired with an explicit ruling
that tessellation is out of hardware scope, which then prices
the advertisement question (`maxTessellationGenerationLevel = 64`
and the tessellation feature are currently advertised; dropping
them is an API-surface change with CTS mustpass consequences).
Absent that ruling, D is deferral, and the deferral cost is the
unbounded version of A/B later.

## Comparison

| | A: TG per slice | B: shader kernel | C: firmware | D: host |
|---|---|---|---|---|
| New HW | scalar int unit ×5, <1 KB state/slice | none | none | none |
| Arena traffic /patch (quad L=16 / L=64) | indices only, 6 / 98 KB | points+indices, ~11 / 166 KB | as B | PCIe round-trip |
| Bottleneck risk | none at scalar rate (≥ SETUP) | core occupancy vs TES | chip-wide serial, common-case | host latency, D1 break |
| FP rule | integer datapath; seam for clamp/ceil | SH exempt | firmware exempt | n/a |
| Model work | GEOM TG + ring/SH forms + gate workload | kernel + sequencing + TES carriage | firmware + formats | none |
| Partition rule | matches (dense+fixed→ASIC) | against | against | against |

Adjacent cost not in Q8, all options: TES output vertex records
(up to 64 slots × 16 B per generated vertex) buffer between TES
and PA — host form materializes them; the hardware post-VS
FIFO/vertex-cache question is amplified by tessellation
amplification but belongs to PA carriage pricing, not TG. The
index-arena choice in A/B/C is the Q8-owned half of that
boundary.

## Recommendation

**Option A: dedicated scalar TG per slice in the Geometry
Front-End, streaming points into TES dispatch, indices appended
to an L2 index arena** — the form the architecture document
already draws. It is the only option that satisfies all four
standing rules at once: partition (compute-dense + fixed → ASIC),
bandwidth coherence (scalar rate at/above the SETUP ceiling,
points never leave the slice, only indices touch L2), rare-case
(no widening for trivial-TES-at-L=64; backpressure absorbs it),
and no-native-FP (integer FXP datapath; SoftFloat seam covers
factor clamp/ceil in the model). B is the fallback if
verification budget for the stitch sequencer is judged worse
than the permanent core-occupancy and arena-traffic tax. C is
rejected as a ruled form. D requires an explicit
tessellation-out-of-scope ruling to be coherent.

## Category A ruling questions

One live grill at a time; Q8.1 is the live question, the rest
queue behind it in order.

**Q8.1 — Hardware form.** Key issue: TCS/TES/VS all execute on
the sim; the tessellator between them is host code, so
tessellation has no hardware form and the whole-pipeline claim
is capped. Background: the generator is integer fixed-point
(FXP 15.16, reciprocal LUT), input 24 B of factors per patch,
output up to 4,225 points + 24,576 indices per patch at level
64; the architecture document already draws TG per slice.
Options: (a) dedicated scalar TG per slice, points streamed to
TES, indices to L2 arena [recommended — matches partition rule,
rate ≥ SETUP ceiling, <1 KB state/slice, no FP datapath];
(b) shader-array subdivision kernel, points+indices via arena
[zero HW, permanent core-occupancy + ~2× arena traffic tax];
(c) host-retained with tessellation ruled out of HW scope
[zero cost now, advertisement/API consequence to price];
firmware-computed is priced and rejected (chip-wide serial
bottleneck). Recommendation: (a).

**Q8.2 — Index carriage** (if A): L2 index arena append
[recommended, bin-arena pattern] vs on-chip index FIFO sized
for TES latency (up to 49 KB/patch worst case — SRAM the
rare-case rule argues against) vs regenerate connectivity in
PA from factors (second generator instance, saves arena
traffic, doubles sequencer verification).

**Q8.3 — CTS/sim carriage sequencing:** does the Q8 ruling
also commission the mesa shim change that takes CTS off host
`p_tessellate` (device/sim job per patch or TES-launch rework),
or is Q8 block-model/architecture only, with CTS host carriage
retained until a device path exists? Pricing differs by a mesa
landing + differential campaign; the HW form decision does not
depend on it.

**Q8.4 — Rate provisioning** (if A): scalar 1 point/cycle
[recommended; ≥ SETUP ceiling, trivial-TES L=64 corner accepted
under rare-case rule] vs wider point generation (2–4/cycle,
datapath + stitch parallelism for the rare corner).

**Q8.5 — Exactness contract:** bit-exact transcription of the
Microsoft FXP reference algorithm (points/indices identical to
lavapipe host form; CTS differential stays verdict- and
geometry-identical) [recommended — transcription is also the
cheapest verification path] vs clean-room subdivision meeting
only Vulkan invariance/common-edge rules (smaller sequencer
possible, new crack/invariance proof burden, geometry diverges
from ref arm).
