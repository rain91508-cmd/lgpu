# ADR-0017: TG index carriage — L2 index arena append

- Status: Accepted
- Date: 2026-12-28 (user, queue Q8.2 option (a))
- Source identifier: Q8.2 (tessellator-pricing-2026-12-28.md)

## Context

ADR-0016 landed the dedicated scalar TG per slice (Q8.1):
points stream on-slice into TES warp formation, but indices
must wait until TES outputs return before PA consumes them —
up to 24,576 indices (49 KB) per patch at level 64, and SETUP
at 1 primitive/cycle caps consumption, so index production
outruns PA at high levels and the wait is real. The pricing
record priced three carriages: (a) L2 index arena append,
(b) on-chip index FIFO sized for TES latency, (c) regenerate
connectivity in PA from factors. Cache/tile/locality probing
before the ruling established the stream's character: the
index stream is write-once/read-once sequential with no
reuse — nothing downstream re-reads it, tile binning happens
globally at PA after assembly as in the existing tile flow,
and no locality exists for a cache or tile SRAM to capture.

## Decision

Option (a): L2 index arena append. TG index output streams
out through a small staging FIFO (64 indices = 128 B, a few
cache lines — burst absorption only, not storage) to a
per-draw L2 index arena, append-only and monotonic within
the draw. Arena writes are no-allocate/evict-first and never
enter the texture or slice caches: a no-reuse stream must
not pollute caches that serve reuse. The arena is
sized/reserved from the factor-derived index-count sums
before the draw, so each patch's append offset is computable
ahead (base + sum of prior patches' counts); PA reads
sequentially with prefetch on those computable addresses,
read-once and drop, and binning stays global at PA as in
the existing tile flow. Rejected: (b) on-chip FIFO sized for
TES latency is up to 49 KB/patch of SRAM for the level-64
corner — the rare-case rule argues against sizing SRAM for
it, and the wait it covers is exactly what the arena's
sequential L2 traffic already absorbs; (c) PA regeneration
doubles the sequencer verification surface to save traffic
that is sequential, prefetchable, and bandwidth-coherent
(2 B/index written once, read once).

Landed form (tessellator-q82-2026-12-28.md): the TG job
format carries an arena descriptor (base, capacity in
indices, cache-policy flags) in the request's reserved
fields, indices_off is the append offset within the arena,
and the result reports indices_written, arena_next, and the
staging-FIFO flush count — 128 B request / 64 B result
unchanged. An append window outside the arena or a missing
no-allocate/evict-first policy is BAD_REQ (nothing written);
generation past the window is OVERFLOW with arena_next
advancing only by what was written. Firmware reserves and
advances the arena (tg_dispatch_arena) and carries the PA
sequential-reader cursor form; the checker exercises the
same consumption contract. Named boundary: PA lives inside
the geometry front-end block and no tessellating draw packet
exists yet, so the PA reader is a firmware-helper/checker
form of the contract, not a PA block; TCS→TG→TES draw
integration still waits on TCS/TES SH dispatch forms. The
mesa CTS carriage is untouched (draw_tess TG sink form
unchanged, verdict-neutral).

## Consequences

Index storage cost moves from SRAM to sequential L2 traffic
proportional to generated indices — the bin-arena pattern
the pipeline already uses for setup records and bin entries.
TG state stays sub-KB plus the 128 B staging FIFO; no
worst-case index buffer materializes on slice. PA needs no
second generator and no random access: prefetch addresses
are arithmetic on factor sums. The arena reservation makes
draw setup do the factor-sum sizing once, up front; a
mis-sized reservation surfaces as BAD_REQ/OVERFLOW at the
job boundary, never as silent overwrite.

## Homes

HW architecture section 3.1 (Geometry Front-End, TG/PA),
Base Model Spec TG and PA sections, Block Function Lists
(Geometry Front-End, TG/PA), record docs/records/LAVA-GPU_Block_Deep_Dive.md TG/PA sections
and data-flow matrix. Code: lgpu blocks/common/lgpu_tg.h
(arena descriptor, FIFO depth, policy flags),
blocks/geom/lgpu_tg.c (staging FIFO + arena append),
blocks/firmware/firmware.c (tg_dispatch_arena, PA cursor),
blocks/checker/tg_diff.py (arena/FIFO/PA-readback gate).

## Dependents

ADR-0016 (the TG this carriage serves; its Q8.2 gap closes
here). Records: tessellator-pricing-2026-12-28.md (priced
options), tessellator-2026-12-28.md (Q8.1 landing, Q8.2
pose), tessellator-q82-2026-12-28.md (this landing).
ADR-0018 (Q8.4 TG width parameter) feeds this carriage with
index beats; the FIFO/arena form is unchanged. Queue Q8
closed with Q8.5 (ADR-0019 bit-exact contract); Q8.3 was answered by the
Q8.1 landing (mesa shim replaced) and is marked answered,
not separately ruled.

## Supersession

None. Extends ADR-0016; no ruled text replaced.

## Gaps

(Q8.5 exactness contract closed by ADR-0019;
Q8.4 rate provisioning closed by
ADR-0018). Block-pipeline draw integration (TCS→TG→TES,
arena→PA in the geometry front-end block) waits on TCS/TES
SH dispatch forms; the arena format, TG append path,
firmware dispatch/cursor forms, and gate landed ahead of it.
