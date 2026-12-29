# LGPU Block Function Lists — the phase's exit deliverable

Status: written at M6 (phase closure) from the blocks as built and
gated at M0–M5. Governing document:
`docs/plans/LGPU_Block_Validation_Plan.md` §0 (deliverables), §4 (block
inventory), §6-M6. Evidence: `docs/records/Block_M0_report.md` …
`Block_M5_report.md`. Interface formats referenced here are
consolidated in `docs/spec/top/LGPU_Interface_Formats.md`.

## How to read these lists

Every function below is traced to the block that owns it in the
built system (`blocks/` in this repo). Marking:

- **unmarked** — implemented, and exercised by a gate workload or
  a milestone gate's traffic audit;
- *(directed)* — implemented, and exercised only by a directed /
  checker test, not by a gate workload;
- ***derived, unexercised*** — no implementation was exercised in
  this phase; the entry is derived from the HW/SW architecture
  docs and the plan §4 seam table, and is listed so the list is
  complete, **not** as validated. The plan's non-goal set
  (tessellation, queries) lands here by construction.

A function that moved blocks during the phase would be a
partition finding; none did (the one partition correction — AS
build is software, not RT hardware — predates the phase and came
from `docs/plans/RT_Demo_Selection.md`; it is reflected in the RT and
MEM lists below). Grouping findings are summarized in the M6
report; the headline is that no diagram boundary moved.

## Host software

### FE — Vulkan frontend (host native; `blocks/host/lgpu_fe*.c`)

1. Capture the workload's Vulkan scene and state as DRAM-format
   scene records: vertex/index data, viewport, clear values, the
   draw list, sampler state (M1 triangle; M2 scene2 with vertex
   elements, scissor, depth state, texture + mip chain; M3
   scene3; M5 scene5).
2. Capture compute dispatch state as data: grid, workgroup size,
   SLM size, SSBO bindings, push constants (M4 scene4).
3. Describe AS builds as data: geometry type, leaf counts, build
   inputs, scratch sizes (M5 scene5, `lgpu_build5`).
4. Fill bulk staging buffers with application data (M4: the
   pattern streams the kernels consume; the app-side fill is
   FE's role in block form — MEM migrates the staging area).

### REC — recorder (host native; the packet-emission role of the FE process)

1. Record the command-packet stream in host space in the HW
   §6.1 role: v1 set (SET_BUNDLE / SET_VBUF / SET_VIEWPORT /
   CLEAR / DRAW) at M1; v2 set (SET_IBUF / SET_DRAWSTATE /
   SET_PASS / SET_ELEMS / DRAW_INDEXED / DRAW) at M2; DISPATCH
   added at M4.
2. Emit the fixup table alongside the stream: packet fields that
   take the GPU offset of an object MEM has not placed yet
   (bundle, vertex/index buffers, draw state, CS descriptors).
   The recorded bytes are the hardware format; MEM's resolution
   produces the GPU-resident stream unchanged in shape.

### COMP — shader compiler (host native; `blocks/host/lgpu_comp*.c`)

1. Translate SPIR-V → NIR → Xlgpu words with the Mesa fork's
   scalar translator, for VS/FS (M1) and CS (M4) stages,
   including the LBVH build kernels (M5).
2. Refuse declines: a translator decline or a missing block path
   aborts the run. There is no native fallback anywhere in the
   pipeline (plan §2).
3. Emit shader bundles — the only shader form in the pipeline:
   the graphics bundle (header + stage words + tex-slot trailer
   records) and the CS bundle4/bundle5 forms (M4/M5).
4. Emit bundle trailer slot records: tex image/sampler slots
   (kinds 1/2, M2) and acceleration-structure slots (kind 3, M5),
   which FE/MEM turn into draw-state publications.
5. Translate ray queries: one `trace.query` per ray-query object
   at its first `rq_proceed`; committed getters served from the
   summary group; instance-node getters lowered to ordinary
   loads (M5, errata E-M5-1/2/3).
6. Two-attempt code generation: Default selector first, FastISel
   retry, each attempt from a fresh module clone, an attempt
   accepted only when the setrecon fixup verifies it whole
   (M5, F-M5-CODEGEN).
7. Cold-cache discipline: run the translator ICD with a fresh
   shader-cache directory per run and refuse to run without one
   (M3; Mesa's disk cache is not keyed by the LGPU switches).

*Open seam (F5, carried out of the phase):* COMP captures the
translator's output through the fork build's `LGPU_DEBUG` word
dump of a demo run (with the env-gated `LGPU_CAPTURE` widening,
M2 F-CAPTURE) — a debug seam standing in for a translator
library call. The bundle is a pinned DRAM format either way and
a decline aborts the run, but a production COMP should link the
translator directly.

### MEM — memory manager (host native; `blocks/host/lgpu_mem*.c`)

1. Assign GPU-space offsets for every placed object and publish
   them in the allocation tables (alloc / alloc2 / alloc4 /
   alloc5 records).
2. Resolve the REC fixup table into the final GPU-resident
   command stream.
3. Place objects in GPU space **by Copy Engine jobs only**
   (bundle, buffers, command stream, textures). MEM never maps
   GPU space and self-audits that at runtime
   (`/proc/self/maps`) in every gate run.
4. Build the descriptor tables in GPU space (ISA section 5.3): image
   descriptors (32 B, one entry per mip level) and sampler
   descriptors (16 B) (M2).
5. Place texture images with their full mip chains (M2).
6. Run the migration protocol: bulk data starts in host space
   and migrates to GPU space inside Copy Engine jobs posted
   after the submission; publish the **DMA watermark** (the
   Copy Engine completion count EXEC must observe) in the
   submission's reserved[3] (M4, F-M4-2).
7. Own AS storage and scratch: re-implement the Vulkan
   runtime's `build_state_init` scratch arithmetic (matched the
   reference build's sizes exactly), place build inputs and
   scratch, and sequence the four-submission build/encode flow
   (M5, F-M5-INTERLEAVE).
8. Encode/flatten built acceleration structures host-side
   (`lvp_encode_as` re-homed without its lvp device state);
   both BLAS encodes byte-identical to the reference build's
   own (M5).
9. *Page-table construction* — ***derived, unexercised***. The
   plan (§2) has MEM build the HW §6.4 page-table formats as
   data; no milestone produced or consumed page tables (the MMU
   is unmodelled, G2), so this function is listed from the SW
   doc §2.4, not from a build.
10. *Dynamic allocation policy* (free-list management, arena
    splitting under pressure) — ***derived, unexercised***. The
    phase's placement is a pinned static layout plus the
    allocation tables above; the arena-per-pass policy of SW
    doc §2.4 was followed in shape, not stress-tested.

### SUBMISSION — EXEC, SW half (host native; `blocks/submission/`)

1. Build submission payloads (NULL / DRAW / DRAW2 / DISPATCH
   opcodes; command-stream pointer in reserved[0..2]; DMA
   watermark in reserved[3] from M4).
2. Post the submission to the CT H2G mailbox via a Copy Engine
   CT_POST job — under G1 the host has no GPU mapping, so the
   post itself is a DMA job and the Copy Engine is the ring
   head's single producer (M0 realization 1).
3. Ring the H2G doorbell carrying the per-submission token in
   both the CT message seq and the doorbell value (doorbell-
   **change** is what EXEC's HAL wakes on — M5, F-M5-DOORBELL).
4. Wait for completion on an OS event (eventfd raised by a
   watcher on the register-page flag, G4); read the completion
   record back via a COPY job; acknowledge the G2H ring via
   CT_ACK.
5. Verify the completion: magic, status, token echo, executed
   item count (draws + dispatches) against the submission.
6. Self-audit: prove at runtime the process has no GPU-space
   mapping (printed in every gate run).
7. *Reclamation of completed submissions' resources* —
   ***derived, unexercised*** beyond the ring ack in (4): no
   milestone recycled a placed object.

### WSI (host native, in the workload harness; `blocks/host/lgpu_wsi.c`)

1. Present = framebuffer readback by Copy Engine COPY job into
   host space + PNG writeout. This is the block's whole list in
   this phase (plan §8: a one-function harness component, stated
   plainly). The compute analog (result-buffer readback,
   `lgpu_readback4`, M4) follows the same pattern.

## Firmware

### EXEC — Command Streamer + Tile Scheduler (RISC-V firmware on Spike; `blocks/firmware/`)

1. Boot handshake: run only after the host's BOOT_GO releases
   the platform boot hold; program the fabric before BOOT_ACK
   (the tunnel boot bindings, fabric stage 1; the watch boot
   assignment, fabric stage 2 — SH's entries re-stated at each
   compute dispatch, the run-boundary reallocation); set
   BOOT_ACK (M0).
2. Consume the CT H2G mailbox; decode submissions (NULL, DRAW,
   DRAW2, DISPATCH) (M0–M4).
3. Parse the GPU-resident command-packet stream and shadow its
   state (bundle, buffers, viewport, pass flags, draw state,
   elements, DISPATCH descriptors) (M1/M2/M4).
4. D1 orchestration: CLEAR dispatch to BE; geometry phase
   (per-draw GEOM dispatch); then the tile phase — a pass's
   tiles are rendered only after the whole pass is binned
   (M1).
5. D2 pull queue: the arena tile list sorted cost-descending
   with a tile-id tiebreak — the deterministic order the
   byte-exact gates rely on (M1).
6. Tile drain discipline: RAST dispatched per tile; a tile's
   fragments are drained on BE's flushed-tile counter before
   the next pull completes the pass; SH is fully drained
   before FLUSH tokens are posted, so a FLUSH never overtakes
   queued FRAGs (M2 ordering rule).
7. D3 interleave: draws and DISPATCHes execute in one stream,
   interleaved at packet boundaries; CS workgroups are issued
   to SH in batches of 256 (the D3 quantum), each batch drained
   on `lgpu_cs_stat.wg_done` before the next (M4).
8. Migration ordering: at the first DISPATCH of a submission,
   wait until the Copy Engine's completed-job count reaches
   the submission's DMA watermark, and record the observed
   counts as evidence (M4).
9. Fetch CS descriptor records in place and issue their
   workgroups (M4); count build DISPATCHes for AS builds (M5).
10. Completion: write the completion record in GPU memory,
    post the CT G2H message, ring the host doorbell — only
    after the final tile flush / when the executed item count
    matches the submission's (M0–M4). Completion is signalled
    in memory; the doorbell only wakes (G2).
11. Interrupt aggregation maintenance: `IRQ_STATUS = PENDING &
    MASK` over the per-block doorbell/status bits (G4 — the
    aggregation lives in the firmware; there is no aggregator
    block).
12. Wait only through the HAL (poll implementation this phase);
    per-request block-status waits calibrated in the firmware
    source (M5, F-M5-WAIT — liveness calibration, not a
    semantics change).

Error recovery and preemption are out by G3/D4 and have no
entries here.

## Fabric

### WATCH — watch unit (fabric-resident; `blocks/common/lgpu_watch.h` + the watch layer of `lgpu_bus.h`; second evaluator in the Spike platform)

1. Snoop bus writes: every write transaction (both data
   spaces and the register page, per burst) is range-checked
   against the active watch table; any overlap with an
   enabled entry trips it — address-only, the writing
   block's own entries masked.
2. Notify: a trip sets the owner block's pending bit (its
   local slot numbering) in the register page and bumps its
   wake counter; trips outside a waiter's interest set
   still pend.
3. Serve waits: `lgpu_bus_watch_wait(interest)` returns
   pending∩interest with implicit clear, suspending on the
   wake counter so the check-then-sleep race cannot occur;
   the timed backstop (`LGPU_WATCH_BACKSTOP_US`) underwrites
   every wait, and mask 0 is the pure backstop form for
   producers no watch can see (host SW).
4. Activate on the firmware's table+commit protocol:
   entries written disabled, enabled as a set, committed by
   generation (`LGPU_REG_WATCH_COMMIT`); the table is
   frozen mid-run, and SH's share is reallocatable only at
   run boundaries, bounded by `LGPU_CFG_SH_WATCH_MAX`.
5. Evaluate firmware writes (the Spike hook): the same
   table is evaluated on the controller's device stores in
   the platform model, so firmware-posted heads trip
   exactly as block-posted ones do; host writes carry no
   snoop information and are never evaluated.

## Hardware blocks

### Copy Engine — DMA (GPU native process; `blocks/dma/lgpu_dma.c`)

1. Consume job descriptors from the host-space job ring
   (the wait is the watch unit's backstop form — the
   producer is host SW and holds no watch entry);
   execute the pinned job set: COPY (space↔space byte copy),
   CT_POST, CT_ACK (M0), COPY_PITCH (buffer↔image with
   pitch/layout conversion, M4, *(directed)*-exercised), FILL
   (pinned at M0; ***derived, unexercised*** by any gate).
2. Be the only cross-space data path: every byte that changes
   spaces moves inside a job here (G1/G2), including the CT
   mailbox post itself (CT_POST writes the payload to GPU
   staging and the message into the H2G ring; CT_ACK advances
   the G2H tail).
3. Append every job to the audit log (op, src/dst space +
   offset, length, requester, result) — the gates' migration
   evidence.
4. Signal completion in the job's status field and the
   `DMA_STATUS` / `DMA_SEQ_ACK` registers (the count EXEC's
   watermark waits on).

### Geometry Front-End — VF·TG·PA·SETUP (GPU native process, ×slices; `blocks/geom/`)

**VF**
1. Build the §9 VS input records from the raw vertex buffer
   (M1).
2. Deinterleave vertex attributes per the draw's element list
   (SET_ELEMS) (M2).

**TG**
1. Dispatch the VS warp(s) to SH and wait for the shaded
   vertices (the TG position in the built pipeline) (M1;
   the wait is a watch on SH's doorbell-ack word, fabric
   stage 2 — the rendezvous protocol is unchanged).
2. Tessellation subdivision generation (HW §3.1, ADR-0016):
   the TG block (`blocks/geom/lgpu_tg.c`, own process per
   slice form) consumes per-patch jobs on Q_TG (ring +
   doorbell, firmware polls status), runs the FXP 15.16
   core (`lgpu_tg_core.h`) at the job's rate width
   (1/2/4 points/cycle, default 2; ADR-0018 Q8.4 ruled (b),
   beat emit, result width/beat/cycle fields), streams
   points (8 B) into
   the job buffer, and appends indices (2 B u16) through
   the 64-index staging FIFO into the per-draw L2 index
   arena (ADR-0017, Q8.2 ruled (a): monotonic append,
   no-allocate/evict-first, arena descriptor + append
   offset in the job, arena_next/written/flushes in the
   result record). Exercised by the TG gate
   (`checker/tg_diff.py`, in the M5 chain; exactness
   contract ADR-0019, Q8.5 ruled (a)): bit-exact vs
   the host generator over 672 jobs at each width 1/2/4
   (plus width-0 default form, beat/cycle fields asserted)
   plus multi-patch arena append, FIFO boundaries, and PA
   sequential read-back.
   No tessellating draw packet in the block subset yet (SH
   dispatch is VS/FS); TCS→TG→TES draw integration waits on
   TCS/TES dispatch forms.

**PA**
3. Primitive assembly, indexed and non-indexed; non-indexed
   assembly consumes `vcount − first_vertex` vertices
   (F-NONINDEXED) (M2). Tessellated-draw indices arrive
   from the L2 index arena (ADR-0017): PA reads sequentially
   with prefetch on computable append addresses,
   read-once/drop, binning global; the reader contract is
   carried in firmware-helper/checker form until TCS/TES
   dispatch forms land (no separate PA block).
4. Clipmask test and trivial reject (M1); general frustum
   clipping — a faithful `do_clip_tri` transcription: planes
   in clip-mask order, draw's exact t-selection, `out + t·(in
   − out)` interpolation, clipped polygons fanned in draw's
   emit order (M2; exercised by depthtri's clipped primitive
   and the fractal fullscreen triangle).
5. Viewport transform in the shim's exact fmaf form (M1).

**SETUP**
6. Orientation normalization as part of the output contract:
   negative-area triangles swap v0/v1 *with attributes* and
   flip the front-facing flag before planes and coefficients
   (M1, F2 — PA/SETUP cannot be split from front-facing
   determination; the boundary did not move because the block
   is VF·TG·PA·SETUP as drawn).
7. Fixed-point half-edge planes in `lp_setup_tri.c`'s scalar
   form (M1).
8. Interpolant coefficients for 8 channels by llvmpipe's exact
   float walk, **anchored at the primitive's original v0**
   (M2, F-CLIP-COEF — re-anchoring is invisible on color ramps
   and decisive at NEAREST texel boundaries). The v1 GEOM path
   retains the M1 swap in its coefficient path — a known
   ulp-level deviation, on record in the M2 report.
9. BIN write side: emit the touched-tile list with bbox
   stamp-count cost into the bin arena (HW §3.1/§3.2 split:
   the arena is the medium) (M1; per-prim arena2 form M2).

### Binning + Rasterizer — BIN·RAST·INTERP (GPU native process, ×slices; `blocks/rast/`)

1. BIN read side: walk the arena's per-tile bin lists (M1;
   per-(prim, tile) requests over arena2 at M2; the request
   wait is a watch on the ring head, fabric stage 2).
2. Stamp coverage: per-tile stamp walk over tile ∩ bbox ∩
   scissor, coverage from the setup planes' int64 edge
   evaluation (inside iff every plane value > 0 — the scalar
   form of `lp_rast_tri_tmp.h`'s mask rule) (M1/M2).
3. Publish the tile's final stamp count in its tileinfo record
   **before** emitting stamps (the firmware's drain ordering
   reads it after RAST completion) (M1/M2).
4. Emit one fragment record per covered stamp to SH: lane-order
   coverage mask, interp coefficient triples, perspective w
   triple, position z/w triples (M1; 4-channel v2 form M2).
5. Throttle production: the FS_STAMP tunnel's blocking push
   paces stamps to SH's warp rate (fabric stage 1; at M2 this
   was the F-RING headroom discipline on the deep ring — wait
   while head − tail ≥ n_entries − 32).
6. INTERP: the block transports SETUP's coefficients to SH in
   the fragment record; per-lane interpolant *evaluation*
   (a0 + dadx·x + dady·y, perspective-corrected) is SH's
   `interp` instruction (§5.4 of the ISA spec) — the split the
   sim phase's seam already had, kept at the block cut.
7. *HiZ reject* — ***derived, unexercised***: named in the plan
   §4 source inventory; the built walk has no HiZ stage and no
   gate workload needed one.

### SH — Xe Vector Engines, SH-V·SH-F·SH-C (GPU native process, ×cores; `blocks/sh/`)

Execution engine: the sim phase's C warp interpreter
(`lp_lgpu_interp.c`, copied verbatim at M1 — F1), driven by a
block shell. One block serves all three stage roles.

1. Execute Xlgpu warp programs for VS, FS, and CS launches:
   base RV64IMAFD + the Xlgpu groups (divergence/mask,
   collectives, tex/trace sends, graphics I/O, sync, SFU per
   the SFU contract (ISA section 8) — SFU differential vs the block:
   29,771/29,771 bit-exact, M3).
2. Marshal launches from the pinned records: §9 param blocks
   per stage — VS input/output record arrays; FS stamp records
   (one 4×4 stamp per warp) with param qwords 0–3 (descriptor
   table bases/sizes), 4+slot (handles), 36 (FS constant-buffer
   base, M3), 52..67 (FS SSBO bases, M5), 68+ (position
   coefficients, E-S5-1); CS param blocks with SSBO bases,
   constant-buffer bases, and the handle area appended at
   qwords 48..83 by the 2026-12-07 §9 amendment (descriptor
   tables 48..51, handles 52..83; SH publishes the area
   zeroed — the block CS kernels issue no tex), qword 32 →
   the desc record's push bytes *in place*, qword
   33 → the per-workgroup descriptor heap SH builds in GPU
   space (M4).
3. Resident-warp scheduling: up to 8 resident warps, one slice
   per runnable warp per pass, **ordered commit** (fragments
   reach BE in dispatch order — the M2 depth-ordering
   guarantee) (M3).
4. Scoreboard interlock for send-class results: per-register
   pending bits for tex and trace results; an instruction
   reading (or WAW-writing) a pending register parks the warp;
   responses are installed by request_id between slices;
   results landing for lanes killed/exited after issue are
   dropped at install (counted) (M3/M5).
5. Tex sends: marshal the pinned request from the warp's lanes
   (per-lane handles, full-quad coordinates), post it, and
   suspend the warp — tex is a suspension cause beside bar.wg.
   Bounded per-warp outstanding queue, depth 8; issuing into a
   full queue parks at issue (M2 synchronous form; M3 async
   form, G7).
6. Trace sends: the same discipline for `trace.query` — TLAS
   handle + flags/cull from the instruction, per-lane rays,
   the 8-word hit summary pended in place (M5).
7. Implicit drains: `bar.wg`, scoped fences, `syncwarp`, and
   `endpgm` do not take effect while the warp has tex stores
   outstanding (M3, G7 (ii); the memory-model clause is in the
   ISA spec §7 as of M6).
8. CS workgroup service: one workgroup per request; the
   cooperative generation scheduler for `bar.wg` (a warp runs
   only at its generation; the generation releases when every
   live warp has arrived or finished — 36,864 releases,
   counted exactly, at M4); SLM as a per-workgroup GPU-space
   region behind the ISA aperture; CS CSR provider
   (tid/wgid/wgsize/gridsize/warpid/stage/slmsize) (M4).
9. Fragment commit: post rtwrite results to BE as FRAG
   records; suppress fragments from warps that wrote no RT
   (zero-rt suppression, M3).
10. Run every warp under the interpreter's **offset window**:
    block-visible memory values are GPU offsets, translated
    into SH's mapping; pointer-form launch state SH itself
    publishes passes through (M5, F-M5-WINDOW).
11. Provide the per-stage CSR file from the request record
    (pix coords, facing, stage, lane/vertex ids) (M1).
12. Hard-error on any warp fault or out-of-subset send (a tex
    send in a CS warp faults — no TEX in the CS path; the M4
    watch item did not trigger at M5: no LBVH kernel issues a
    tex-class send from a compute context).
13. Framebuffer-fetch sends (gates item 5, ruled 2026-12-14 —
    design record; the block pipeline has no subpass execution
    surface today, see BE (9)): on an `fbfetch` send (gfxio
    funct3=2), marshal the request — the attachment selector and
    sample index from the instruction's registers; the fragment
    position is NOT shader data and is taken from the warp's
    launch state — post it to BE, and pend the four-word texel
    group in the scoreboard like other send-class results (item
    4). The texture unit never sees the framebuffer: no tex send
    is ever formed for an input attachment. The block
    interpreter decodes the send (and the scoreboard accounts
    its register group); with no BE fetch service wired into a
    block FS launch it faults as an out-of-subset send, exactly
    as a tex send does in a CS warp (item 12).

### TEX — samplers (GPU native process, ×cores; `blocks/tex/`)

1. Serve tex requests asynchronously: ingest the TEX_REQ
   tunnel into a 16-entry in-flight table, serve from a
   rotating cursor, post responses to the TEX_RESP tunnel as
   tunnel room allows — bursts complete out of order by
   construction; correctness rides on request_id (M3;
   synchronous form at M2 behind the same format; tunnels
   since fabric stage 1).
2. Bounds-check every handle (ISA section 5.3): aligned to its
   descriptor size and fully inside the table's byte size;
   violations return FAULT and SH faults the warp (M2).
3. Sample: the calculating sampler (`lgpu_tex_sample.c`,
   LGPU-owned plain C) computes from the descriptor pair as
   data — a bit-exact transcription of gallivm's
   `lp_build_sample_soa_code` arithmetic for the covered set
   (fixed-point s8 AoS path, plus the float SoA path for
   min != mag with per-element LOD); derivatives/rho are
   computed sampler-side from the request's full-quad
   coordinates. Anything outside the covered set faults
   (post-M6; the JIT service it replaced remains in the Mesa
   fork for the sim phase and as the checker's reference).
   *Note (F-TEX): gallivm's sampler is a fixed-point s8
   design, not float filtering; the checker's reference is
   the fork's gallivm service, 40/40 bit-exact.*
4. Decode the LGPU descriptors into the sampler's per-level
   table + sampler-state data (post-M6; gallium-constructor
   state synthesis at M2).
5. Answer `tex.size` from the descriptors directly (M2).
6. `tex.load` / `tex.store`: direct level-0 descriptor access
   under the same handle rules; store data rides the pinned
   request's payload slots under the marshaling convention in
   `lgpu_m3.h`; out-of-range lanes drop silently (M3,
   *(directed)*-exercised).
7. Group lanes by (image entry, sampler entry) and execute in
   8-lane blocks (consecutive 4 = one 2×2 quad), helper lanes
   seeded as in the sim callback (M2).

### Render Backends — ZS·ROP·WB (GPU native process, ×slices; `blocks/be/`)

**ZS**
1. Depth test against the tile-resident depth buffer: pipe
   funcs NEVER..ALWAYS, decoded from the draw state's mode
   word by the `LGPU_DEPTH_FUNC` macro (the field carries the
   Vulkan-style func + 1; F-DEPTH-FUNC) (M2 — exercised
   discriminatively by depthtri: 201,580 tested, 174,473
   passed; a pass-through ZS fails that gate).
2. Depth write-back for passing lanes when the mode's write
   bit is set; lane depth is fragcoord.z (via SH's interp
   sequence) unless the FS writes gl_FragDepth (M2).
3. Pass-through when the pass has no depth attachment (M1
   form; the depth tile region is initialized for form).

**ROP**
4. Commit covered lanes into the resident tile color buffer
   (one resident tile, loaded on first touch — a harness
   configuration, F4, not a grouping statement) (M1).
5. Float→UNORM pack with round-to-nearest-even (the soft-FP seam's round-to-int, `lgpu_sfp.h`; originally `rintf`) —
   gallivm's conversion, not round-half-up (M3, F-BE-UNORM:
   latent from M1, exposed by the fractal's exact .5 ties).
6. CLEAR: fill the framebuffer region with the packed clear
   color (M1).
7. *Blending, logic ops, write masks, per-format conversion
   beyond R8G8B8A8_UNORM, MSAA resolve* — ***derived,
   unexercised***: no gate workload blends, writes a stencil,
   or renders MSAA; the built commit path is replace-store of
   the rtwrite color.

**WB**
8. Flush the resident tile to the framebuffer image at the
   tile's stamp count (M1) or on the firmware's FLUSH token
   (M2 — D2 interleaves prims, so only the firmware knows a
   tile's last fragment); color **and depth** writeback (M2);
   mark the tile DONE in tileinfo.

**FBFETCH**

9. Framebuffer fetch (gates item 5, ruled 2026-12-14 — design
   record, ***derived, unexercised*** in the block model): on an
   SH fetch request (attachment selector + sample index;
   SH (13)), read the resident tile's attachment texel at the
   requesting fragment's tile-relative position and return the
   texel converted per the attachment's format. The Tile SRAM
   offset is computed here, in BE, from the fragment position
   and the attachment's residency metadata (texel size,
   per-sample plane stride, layer offset) — the SRAM stays
   non-addressable (HW §3.5: only this slice's backends touch
   it), and residency needs no check: the fragment executes in
   this slice because its tile is resident here. Cross-subpass
   reads see the earlier subpass's writes because the tile
   holds them; a same-draw fetch sees writes committed by
   earlier fragments at that pixel through the tile's own
   per-pixel ordering. No block execution surface exists today:
   the block FS executes captured demo programs and no
   render-pass / subpass machinery is built block-side, so the
   function is listed from the ruling and the ISA pin, and the
   functional sim's fbfetch service (serviced from the draw's
   render-target state against the memory-resident surface) is
   the executed form.

### RT — ray traversal unit (GPU native process, ×cores; `blocks/rt/`)

Traversal only (G8; AS build is software — see MEM (7–8),
COMP (1), SH (8)). The function list exactly as built (M5):

1. BVH node fetch: header, box, triangle, AABB, and instance
   nodes in the pinned Lavapipe layout (HW §6.6; header 40 B,
   box 56 B, triangle 48 B, AABB 32 B, instance 120 B; node
   references are 32-bit offset|type-tag).
2. Box (dual-AABB) test: per box node, over both children.
3. Watertight triangle test (Mesa's shear/permutation form).
4. Instance transform: world→object by the node's wto matrix,
   with the TLAS↔BLAS level switch.
5. Traversal stack management.
6. Committed-closest-hit and TerminateOnFirstHit query
   semantics (the candidate/commit discipline transcribed
   from `lvp_nir_ray_tracing.c` into a scalar C core,
   `lgpu_trav.{c,h}`).

Service discipline around the list: serve the RT_REQ tunnel
with the M3 in-flight-table + rotating-cursor discipline
(in-flight cap 16), complete out of order by request_id, and
report status per request (OK / CANDIDATE / BAD_TLAS)
(tunnels since fabric stage 1).

Boundaries, stated plainly: AABB (procedural) candidates and
non-opaque any-hit flows are **not** in the built list — the
block reports them CANDIDATE and SH faults (the opaque-subset
boundary; the gate workloads contain neither). Multi-level
TLAS nesting and SBT record fetching are likewise
***derived, unexercised*** (rtquery's SBT offset is 0 and no
hit shader runs).

### QRY — queries

***Derived, unexercised*** — in full. No QRY process was built
and no gate workload issues a query (plan §0 non-goal). From
the HW/SW docs, the functions a query unit must implement are:
occlusion-query counting over committed fragments with
pass-boundary result writeback, timestamp capture at packet
boundaries, and query-result availability signalling through
the completion path. They are listed here so the phase's list
is complete over the diagram, and marked so no reader mistakes
them for validated.

### MMU / L2 / tile SRAM

Not processes (plan §4): transparent this phase. No walker, no
cache, no SRAM model exists; tile buffers are plain GPU-space
regions sized by the D5 budgets, and page-table formats are
MEM's unexercised entry (9) above.

## The AS-build flow, assembled (a flow, not a block)

For reference, the M5-validated distribution of the one flow
that spans blocks: REC/COMP issue the build (COMP (1) compiles
the four LBVH kernels — leaf, morton_sort, lbvh_main,
lbvh_generate_ir); MEM owns AS storage, scratch, and the
build/encode sequencing (MEM (7–8)); the kernels execute as
SH-C compute dispatches through EXEC's DISPATCH path (EXEC
(7–9), SH (8)); the RT block's world starts at the finished
BVH in GPU DRAM.
