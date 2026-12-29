# LGPU Block Function Lists

All statements in this file are requirements.
This file lists the functions of each block.
Each function belongs to the block that owns it.
Interface formats are in Top Formats.
Top Base section 3 gives the block inventory.
Top HW gives the hardware form of each block.

## How to read these lists

The marking of an entry states its implementation state.

- An **unmarked** entry is an implemented function.
- A *(directed)* entry is an implemented function.
  Only a directed or checker test exercises it.
- A ***derived, unexercised*** entry has no implementation.
  The entry comes from the architecture documents.
  The list includes it for completeness.
  The entry is not a validated function.
  Tessellation queries and other queries are examples.

AS build is software.
AS build is not RT hardware.
The RT and MEM lists state that partition.
No diagram boundary moves under these lists.

## Host software

### FE — Vulkan frontend

FE is a host-native block.
Its source files match `blocks/host/lgpu_fe*.c`.
FE is in Top Base section 3.1.

1. FE captures the Vulkan scene and state of a workload.
   The capture form is DRAM-format scene records.
   The records hold vertex and index data.
   The records hold viewport and clear values.
   The records hold the draw list and sampler state.
   Vertex elements and scissor state are record fields.
   Depth state and a texture with its mip chain are fields.
2. FE captures compute dispatch state as data.
   The data holds grid and workgroup size.
   The data holds SLM size and SSBO bindings.
   The data holds push constants.
3. FE describes acceleration structure builds as data.
   The data holds geometry type and leaf counts.
   The data holds build inputs and scratch sizes.
   The build record form is `lgpu_build5`.
4. FE fills bulk staging buffers with application data.
   The data includes pattern streams for kernels.
   The application-side fill is the FE role.
   MEM migrates the staging area.

### REC — recorder

REC is a host-native block.
REC is the packet-emission role of the FE process.
REC is in Top Base section 3.1.

1. REC records the command-packet stream in host space.
   The stream role is Top HW section 6.1.
   The v1 packet set has five packet types.
   They are `SET_BUNDLE`, `SET_VBUF`, and `SET_VIEWPORT`.
   They are also `CLEAR` and `DRAW`.
   The v2 packet set has six packet types.
   They are `SET_IBUF`, `SET_DRAWSTATE`, and `SET_PASS`.

   They are also `SET_ELEMS`, `DRAW_INDEXED`, and `DRAW`.
   `DISPATCH` is also a packet type.
2. REC emits the fixup table beside the stream.
   A fixup field takes the GPU offset of an object.
   MEM has not placed that object at record time.
   Fixup objects are bundles and vertex buffers.
   Fixup objects are index buffers and draw state.
   Fixup objects are also CS descriptors.
   The recorded bytes are the hardware format.

   MEM resolution produces the GPU-resident stream.
   Resolution does not change the shape of the stream.

### COMP — shader compiler

COMP is a host-native block.
Its source files match `blocks/host/lgpu_comp*.c`.
COMP is in Top Base section 3.1.

1. COMP translates SPIR-V to NIR.
   COMP then translates NIR to Xlgpu words.
   The translator is the scalar translator of the Mesa fork.
   COMP translates VS, FS, and CS stages.
   COMP also translates the LBVH build kernels.
2. COMP refuses a decline.
   A translator decline aborts the run.
   A missing block path aborts the run.
   No native fallback exists in the pipeline.
3. COMP emits shader bundles.
   A bundle is the only shader form in the pipeline.
   The graphics bundle holds a header and stage words.
   It also holds tex-slot trailer records.
   The CS bundle forms are bundle4 and bundle5.
4. COMP emits bundle trailer slot records.
   Tex image slots have kind 1.
   Tex sampler slots have kind 2.
   Acceleration structure slots have kind 3.
   FE and MEM turn slot records into draw-state publications.
5. COMP translates ray queries.
   Each ray-query object has one `trace.query`.
   The query stands at the first `rq_proceed` of the object.
   The summary group serves committed getters.
   Instance-node getters become ordinary loads.
6. COMP uses two code-generation attempts.
   The Default selector runs first.
   FastISel is the retry selector.
   Each attempt starts from a fresh module clone.
   An attempt is accepted only after setrecon fixup.
   The fixup must verify the attempt as a whole.
7. COMP runs the translator ICD with a fresh cache directory.
   The shader-cache directory is fresh for each run.
   COMP refuses to run without such a directory.
   The Mesa disk cache is not keyed by the LGPU switches.

COMP captures translator output through a debug seam.
The seam is the `LGPU_DEBUG` word dump of a demo run.
The env-gated `LGPU_CAPTURE` form widens the dump.
The seam stands in for a translator library call.
The bundle is a pinned DRAM format in either form.
A decline aborts the run in either form.

### MEM — memory manager

MEM is a host-native block.
Its source files match `blocks/host/lgpu_mem*.c`.
MEM is in Top Base section 3.1.
Top HW section 2.4 gives the MMU and TLB hardware part.

1. MEM assigns a GPU-space offset to each placed object.
   MEM publishes the offsets in the allocation tables.
   The record forms are alloc, alloc2, alloc4, and alloc5.
2. MEM resolves the REC fixup table.
   Resolution produces the final GPU-resident command stream.
3. MEM places objects in GPU space by Copy Engine jobs only.
   Placed objects are bundles and buffers.
   Placed objects are the command stream and textures.
   MEM never maps GPU space.
   MEM audits that fact at runtime through `/proc/self/maps`.
4. MEM builds the descriptor tables in GPU space.
   ISA section 5.3 defines the tables.
   An image descriptor is 32 B.
   Each mip level has one image descriptor entry.
   A sampler descriptor is 16 B.
5. MEM places texture images with their full mip chains.
6. MEM runs the migration protocol.
   Bulk data starts in host space.
   It migrates to GPU space in Copy Engine jobs.
   MEM posts those jobs after the submission.
   MEM publishes the **DMA watermark** in the submission.
   The watermark field is reserved[3] of the submission.
   The watermark is a Copy Engine completion count.

   EXEC must observe that count.
7. MEM owns acceleration structure storage and scratch.
   MEM computes build scratch sizes.
   The arithmetic matches `build_state_init` of the Vulkan
   runtime.
   The sizes match the reference build sizes exactly.
   MEM places build inputs and scratch.
   MEM sequences the four-submission build and encode flow.
8. MEM encodes a built acceleration structure on the host.
   MEM also flattens the structure on the host.
   The encode form is `lvp_encode_as` without lvp device
   state.
   Both BLAS encodes match the reference build encodes.
   The match is byte-identical.
9. MEM builds page tables as data.
   The format is Top HW section 6.4.
   Top SW section 2.4 states this MEM function.
   No producer or consumer of page tables exists.
   The MMU is unmodelled.
   This entry is ***derived, unexercised***.
10. MEM applies a dynamic allocation policy.
    The policy includes free-list management.
    The policy includes arena splitting under pressure.
    Placement is a pinned static layout.
    The allocation tables of item 1 carry that layout.
    Top SW section 2.4 states an arena-per-pass policy.
    Placement follows that policy in shape only.

    No stress test covers the policy.
    This entry is ***derived, unexercised***.

### SUBMISSION — EXEC, SW half

SUBMISSION is a host-native block.
Its source directory is `blocks/submission/`.
Top SW section 2.5 gives the submission runtime.

1. SUBMISSION builds submission payloads.
   The opcodes are NULL, DRAW, DRAW2, and DISPATCH.
   Reserved[0..2] holds the command-stream pointer.
   Reserved[3] holds the DMA watermark.
2. SUBMISSION posts the submission to the CT H2G mailbox.
   The post is a Copy Engine `CT_POST` job.
   The host has no GPU mapping.
   The post itself is therefore a DMA job.
   The Copy Engine is the single producer of the ring head.
3. SUBMISSION rings the H2G doorbell.
   The doorbell carries the per-submission token.
   The CT message seq carries the same token.
   The doorbell value carries the same token.
   A doorbell change wakes the HAL of EXEC.
4. SUBMISSION waits for completion on an OS event.
   The event is an eventfd.
   A watcher on the register-page flag raises the eventfd.
   SUBMISSION reads the completion record back by a COPY job.
   SUBMISSION acknowledges the G2H ring by CT_ACK.
5. SUBMISSION verifies the completion record.
   Verification covers magic and status.
   Verification covers the token echo.
   Verification covers the executed item count.
   The count is draws plus dispatches.
   The count must match the submission.
6. SUBMISSION audits its own address space at runtime.
   The audit proves that no GPU-space mapping exists.
7. SUBMISSION reclaims resources of completed submissions.
   Reclamation is beyond the ring acknowledge of item 4.
   No placed object is recycled.
   This entry is ***derived, unexercised***.

### WSI — presentation

WSI is a host-native block in the workload harness.
Its source file is `blocks/host/lgpu_wsi.c`.
WSI is in Top Base section 3.1.

1. WSI presents by framebuffer readback.
   A Copy Engine COPY job reads the framebuffer to host space.
   WSI then writes a PNG file.
   That function is the whole WSI list.
   The compute analog is result-buffer readback.
   Its form is `lgpu_readback4`.
   The analog follows the same pattern.

## Firmware

### EXEC — Command Streamer and Tile Scheduler

EXEC is RISC-V firmware on Spike.
Its source directory is `blocks/firmware/`.
EXEC is in Top Base section 3.2.
Top HW section 2.1 gives the Command Streamer form.
Top HW section 2.2 gives the Tile Scheduler form.

1. EXEC runs the boot handshake.
   EXEC runs only after BOOT_GO releases the platform boot
   hold.
   The host issues BOOT_GO.
   EXEC programs the fabric before BOOT_ACK.
   Boot programming covers the tunnel boot bindings.
   Boot programming covers the watch boot assignment.
   Top Fabric section 5 gives both boot forms.

   EXEC re-states the SH watch entries at each compute
   dispatch.
   That re-statement is the run-boundary reallocation.
   EXEC then sets BOOT_ACK.
2. EXEC consumes the CT H2G mailbox.
   EXEC decodes NULL, DRAW, DRAW2, and DISPATCH submissions.
3. EXEC parses the GPU-resident command-packet stream.
   EXEC shadows the state of the stream.
   Shadow state holds bundle and buffers.
   Shadow state holds viewport and pass flags.
   Shadow state holds draw state and elements.
   Shadow state holds DISPATCH descriptors.
4. EXEC runs D1 orchestration.
   EXEC dispatches CLEAR to BE.
   EXEC then runs the geometry phase.
   The geometry phase dispatches GEOM per draw.
   EXEC then runs the tile phase.
   A pass renders its tiles only after full binning.
   The whole pass is binned before tile rendering starts.
5. EXEC runs the D2 pull queue.
   The queue is the arena tile list in sorted order.
   Sort order descends by cost.
   A tile-id tiebreak orders equal costs.
   The order is deterministic.
6. EXEC applies the tile drain discipline.
   EXEC dispatches RAST per tile.
   A tile fragment drain uses the flushed-tile counter of BE.
   The drain completes before the next pull completes the
   pass.
   SH drains in full before EXEC posts FLUSH tokens.
   A FLUSH therefore never overtakes queued FRAG records.
   Top Fabric section 5 gives the FLUSH posting discipline.
7. EXEC runs D3 interleave.
   Draws and DISPATCH operations execute in one stream.
   They interleave at packet boundaries.
   EXEC issues CS workgroups to SH in batches of 256.
   The batch size is the D3 quantum.
   Each batch drains on `lgpu_cs_stat.wg_done`.
   The next batch starts after that drain.
8. EXEC applies migration ordering.
   The first DISPATCH of a submission starts the check.
   EXEC waits for the Copy Engine completed-job count.
   The count must reach the DMA watermark of the submission.
   EXEC records the observed counts.
9. EXEC fetches CS descriptor records in place.
   EXEC issues the workgroups of those records.
   EXEC counts build DISPATCH operations for acceleration
   structure builds.
10. EXEC writes the completion record in GPU memory.
    EXEC posts the CT G2H message.
    EXEC rings the host doorbell.
    Completion follows the final tile flush.
    The executed item count must match the submission count.
    Completion is signalled in memory.
    The doorbell only wakes the host.
11. EXEC maintains interrupt aggregation.
    The relation is `IRQ_STATUS = PENDING & MASK`.
    The bits are per-block doorbell and status bits.
    Aggregation lives in the firmware.
    No aggregator block exists.
12. EXEC waits only through the HAL.
    The HAL wait form is a poll.
    Per-request block-status waits have calibrated counts.
    The calibration is in the firmware source.
    Calibration changes liveness only, not semantics.

EXEC has no error recovery function.
EXEC has no preemption function.

## Fabric

### WATCH — watch unit

WATCH is fabric-resident.
Its header is `blocks/common/lgpu_watch.h`.
Its watch layer is in `lgpu_bus.h`.
A second evaluator is in the Spike platform.
Top Fabric section 2 defines the watch unit.

1. WATCH snoops bus writes.
   Each write transaction is range-checked per burst.
   The check covers both data spaces and the register page.
   The check uses the active watch table.
   Any overlap with an enabled entry trips the entry.
   The check is address-only.
   Entries of the writing block are masked.
2. WATCH notifies the owner block of a trip.
   A trip sets the pending bit of the owner.
   The bit uses the local slot numbering of the owner.
   The pending bit is in the register page.
   A trip increments the wake counter of the owner.
   A trip outside the interest set of a waiter still pends.
3. WATCH serves waits through `lgpu_bus_watch_wait(interest)`.
   The call returns pending bits in the interest set.
   The return clears those bits implicitly.
   The call suspends on the wake counter.
   Check-then-sleep therefore has no race.
   The timed backstop underwrites every wait.
   Its parameter is `LGPU_WATCH_BACKSTOP_US`.

   Mask 0 is the pure backstop form.
   That form serves producers that no watch can see.
   Host SW is such a producer.
4. WATCH activates on the table and commit protocol.
   The firmware writes entries in disabled form.
   The firmware enables the entries as a set.
   A generation commit activates the set.
   The commit register is `LGPU_REG_WATCH_COMMIT`.
   The table is frozen during a run.
   The SH share reallocates only at run boundaries.

   `LGPU_CFG_SH_WATCH_MAX` bounds the SH share.
5. WATCH evaluates firmware writes through the Spike hook.
   The platform model evaluates the same table.
   Evaluation uses the device stores of the controller.
   A firmware-posted head trips like a block-posted head.
   Host writes carry no snoop information.
   WATCH never evaluates a host write.

## Hardware blocks

### DMA — Copy Engine

DMA is a GPU native process.
Its source file is `blocks/dma/lgpu_dma.c`.
DMA is in Top Base section 3.2.
Top HW section 2.3 gives the Copy Engine form.

1. DMA consumes job descriptors from the host-space job ring.
   The wait is the backstop form of the watch unit.
   The producer is host SW.
   DMA holds no watch entry.
   DMA executes the pinned job set.
   COPY copies bytes between spaces.
   CT_POST and CT_ACK are mailbox jobs.

   COPY_PITCH converts between buffer and image forms.
   Conversion covers pitch and layout.
   COPY_PITCH is *(directed)*.
   FILL is a pinned job type.
   FILL is ***derived, unexercised***.
2. DMA is the only cross-space data path.
   Every byte that changes spaces moves in a DMA job.
   The CT mailbox post is such a job.
   CT_POST writes the payload to GPU staging.
   CT_POST writes the message into the H2G ring.
   CT_ACK advances the G2H tail.
3. DMA appends each job to the audit log.
   A log entry holds op and source space.
   A log entry holds source offset and destination space.
   A log entry holds destination offset and length.
   A log entry holds requester and result.
4. DMA signals completion in the status field of the job.
   DMA also signals completion in `DMA_STATUS`.
   DMA also signals completion in `DMA_SEQ_ACK`.
   EXEC waits on that count as the watermark.

### Geometry Front-End — VF, TG, PA, and SETUP

The geometry front-end is a GPU native process.
One instance exists per slice.
Its source directory is `blocks/geom/`.
Top Base section 3.3 gives the slice geometry blocks.
Top HW section 3.1 gives the geometry front-end form.

**VF**

1. VF builds the VS input records of ISA section 9.
   The source is the raw vertex buffer.
2. VF deinterleaves vertex attributes.
   The element list of the draw controls deinterleaving.
   The element list comes from SET_ELEMS.

**TG**

1. TG dispatches the VS warps to SH.
   TG waits for the shaded vertices.
   That position is the TG position in the pipeline.
   The wait is a watch on the SH doorbell-acknowledge word.
   Top Fabric section 4.2 gives the rendezvous.
   The rendezvous protocol does not change.
2. TG generates tessellation subdivision.
   Top HW section 3.1 gives the TG form.
   The TG block source is `blocks/geom/lgpu_tg.c`.
   TG runs as its own process in per-slice form.
   TG consumes per-patch jobs on Q_TG.
   Q_TG is a ring with a doorbell.
   The firmware polls TG status.

   TG runs the FXP 15.16 core in `lgpu_tg_core.h`.
   The core runs at the rate width of the job.
   Rate widths are 1, 2, and 4 points per cycle.
   The default rate width is 2.
   Emission is by beats.
   The result record holds width, beat, and cycle fields.

   TG streams points of 8 B into the job buffer.
   TG appends indices through a staging FIFO.
   An index is a 2 B u16 value.
   The staging FIFO holds 64 indices.
   Indices append into the per-draw L2 index arena.
   Append is monotonic.

   The arena policy is no-allocate and evict-first.
   The job holds an arena descriptor and an append offset.
   The result holds arena_next, written, and flush counts.
   Output is bit-exact against the host generator.
   Exactness covers 672 jobs at each rate width.
   Exactness also covers the width-0 default form.

   Beat and cycle fields are part of exactness.
   Multi-patch arena append is part of the contract.
   FIFO boundaries are part of the contract.
   PA sequential read-back is part of the contract.
   No tessellating draw packet exists in the block subset.
   SH dispatch covers VS and FS only.

   TCS to TG to TES draw integration has no dispatch form.

**PA**

3. PA assembles primitives in indexed form.
   PA also assembles primitives in non-indexed form.
   Non-indexed assembly consumes `vcount - first_vertex`
   vertices.
   Tessellated-draw indices come from the L2 index arena.
   PA reads those indices in sequential form.
   PA prefetches on computable append addresses.
   PA reads each index once and drops it after use.

   The binning of tessellated draws is global.
   The reader contract is in firmware-helper form.
   The reader contract is also in checker form.
   No separate PA block exists.
   TCS and TES dispatch forms do not exist.
4. PA applies the clipmask test and trivial reject.
   PA also applies general frustum clipping.
   The clip form is a faithful `do_clip_tri` transcription.
   Planes run in clip-mask order.
   T-selection is the exact t-selection of draw.
   Interpolation is `out + t*(in - out)`.
   Clipped polygons fan in the emit order of draw.
5. PA applies the viewport transform.
   The transform uses the exact fmaf form of the shim.

**SETUP**

6. SETUP normalizes orientation as an output contract.
   A negative-area triangle swaps v0 and v1.
   Attributes swap with the vertices.
   SETUP flips the front-facing flag.
   The swap and flip precede planes and coefficients.
   PA and SETUP do not split from front-facing determination.
   The block boundary is VF, TG, PA, and SETUP as drawn.
7. SETUP computes fixed-point half-edge planes.
   The form is the scalar form of `lp_setup_tri.c`.
8. SETUP computes interpolant coefficients for 8 channels.
   Computation uses the exact float walk of llvmpipe.
   Coefficients anchor at the original v0 of the primitive.
   A new anchor is invisible on color ramps.
   A new anchor is decisive at NEAREST texel boundaries.
   The v1 GEOM path keeps the swap in its coefficient path.
   That path has a known ulp-level deviation.
9. SETUP writes the BIN side of the bin arena.
   SETUP emits the touched-tile list into the arena.
   Each entry carries a bbox stamp-count cost.
   The arena is the medium between SETUP and BIN.
   Top HW section 3.1 and section 3.2 give that split.
   The per-prim arena2 form also exists.

### Binning and Rasterizer — BIN, RAST, and INTERP

This block is a GPU native process.
One instance exists per slice.
Its source directory is `blocks/rast/`.
Top Base section 3.3 gives the slice geometry blocks.
Top HW section 3.2 gives the rasterizer form.

1. BIN reads the per-tile bin lists of the arena.
   The arena2 form carries per-prim and per-tile requests.
   The request wait is a watch on the ring head.
   Top Fabric section 2.7 gives that wait.
2. RAST walks stamps per tile.
   The walk domain is tile, bbox, and scissor intersection.
   Coverage comes from int64 edge evaluation of setup planes.
   A stamp is inside only when every plane value is positive.
   That rule is the scalar form of the `lp_rast_tri_tmp.h`
   mask rule.
3. RAST publishes the final stamp count of a tile.
   The count goes in the tileinfo record of the tile.
   Publication precedes stamp emission.
   Firmware drain ordering reads the count after RAST
   completion.
4. RAST emits one fragment record per covered stamp to SH.
   The record holds a lane-order coverage mask.
   The record holds interp coefficient triples.
   The record holds a perspective w triple.
   The record holds position z and w triples.
   The v2 form has 4 channels.
5. RAST throttles stamp production by tunnel backpressure.
   The blocking push of the FS_STAMP tunnel paces stamps.
   The pace matches the warp rate of SH.
6. INTERP transports SETUP coefficients to SH.
   Transport is in the fragment record.
   Per-lane interpolant evaluation is not in this block.
   Evaluation is the `interp` instruction of SH.
   ISA section 5.4 defines that instruction.
   The evaluation form is a0 + dadx*x + dady*y.
   Evaluation is perspective-corrected.
7. RAST applies HiZ reject.
   The built walk has no HiZ stage.
   This entry is ***derived, unexercised***.

### SH — Xe Vector Engines, SH-V, SH-F, and SH-C

SH is a GPU native process.
One instance exists per core.
Its source directory is `blocks/sh/`.
SH is in Top Base sections 3.3 and 3.4.
Top HW section 3.3 gives the Xe-core form.
The execution engine is a C warp interpreter.

Its source is `lp_lgpu_interp.c`.
A block shell drives the interpreter.
One block serves all three stage roles.

1. SH executes Xlgpu warp programs.
   Programs are VS, FS, and CS launches.
   The base is RV64IMAFD with the Xlgpu groups.
   Groups cover divergence and mask forms.
   Groups cover collectives and tex sends.
   Groups cover trace sends and graphics I/O.
   Groups cover sync forms and SFU forms.

   SFU forms follow the SFU contract of ISA section 8.
   SFU output is bit-exact against the block reference.
2. SH marshals launches from the pinned records.
   Param blocks follow ISA section 9 per stage.
   VS marshaling uses input and output record arrays.
   FS marshaling uses stamp records.
   One stamp of 4x4 lanes goes to one warp.
   Param qwords 0 to 3 hold descriptor table bases and sizes.
   Param qword 4 plus slot holds a handle.

   Param qword 36 holds the FS constant-buffer base.
   Param qwords 52 to 67 hold FS SSBO bases.
   Param qwords 68 and up hold position coefficients.
   CS param blocks hold SSBO bases.
   CS param blocks hold constant-buffer bases.
   Qwords 48 to 83 hold the appended handle area.

   Qwords 48 to 51 hold descriptor tables.
   Qwords 52 to 83 hold handles.
   SH publishes that area in zeroed form.
   Block CS kernels issue no tex form.
   Qword 32 points to the push bytes of the desc record.
   The push bytes stay in place.

   Qword 33 points to the per-workgroup descriptor heap.
   SH builds that heap in GPU space.
3. SH schedules resident warps.
   At most 8 warps are resident.
   Each runnable warp gets one slice per pass.
   Commit is ordered.
   Fragments reach BE in dispatch order.
   Ordered commit gives the depth-ordering guarantee.
4. SH applies scoreboard interlock to send-class results.
   Per-register pending bits cover tex and trace results.
   An instruction that reads a pending register parks the
   warp.
   A WAW write to a pending register also parks the warp.
   Responses install by request_id between slices.
   A result for a killed lane drops at install.
   A result for an exited lane drops at install.

   Dropped results are counted.
5. SH marshals tex sends from the lanes of a warp.
   The request is the pinned tex request.
   Handles are per lane.
   Coordinates cover the full quad.
   SH posts the request and suspends the warp.
   Tex is a suspension cause beside bar.wg.
   The per-warp outstanding queue has depth 8.

   Issue into a full queue parks the warp at issue.
6. SH marshals trace sends with the same discipline.
   The send form is `trace.query`.
   The instruction gives the TLAS handle.
   The instruction gives flags and cull values.
   Rays are per lane.
   The 8-word hit summary pends in place.
7. SH applies implicit drains.
   `bar.wg` does not take effect with tex stores outstanding.
   A scoped fence does not take effect in that state.
   `syncwarp` does not take effect in that state.
   `endpgm` does not take effect in that state.
   ISA section 7 gives the memory-model clause.
8. SH serves CS workgroups.
   One request carries one workgroup.
   A cooperative generation scheduler serves `bar.wg`.
   A warp runs only at its generation.
   The generation releases when all live warps arrive or
   finish.
   SLM is a per-workgroup GPU-space region.

   Access uses the SLM aperture of the ISA.
   SH provides the CS CSR values.
   Those CSRs are tid, wgid, wgsize, and gridsize.
   Those CSRs are also warpid, stage, and slmsize.
9. SH commits fragments to BE as FRAG records.
   The records carry rtwrite results.
   SH suppresses fragments from warps with no RT write.
   That suppression is zero-rt suppression.
10. SH runs each warp under an offset window.
    Block-visible memory values are GPU offsets.
    SH translates offsets into its own mapping.
    Pointer-form launch state from SH passes through.
11. SH provides the per-stage CSR file from the request
    record.
    Values cover pix coordinates and facing.
    Values cover stage and lane and vertex ids.
12. SH raises a hard error on a warp fault.
    SH raises a hard error on an out-of-subset send.
    A tex send in a CS warp faults.
    No TEX path exists in the CS path.
13. SH marshals framebuffer-fetch sends.
    The send form is an `fbfetch` send.
    Its gfxio funct3 value is 2.
    The attachment selector comes from instruction registers.
    The sample index comes from instruction registers.
    Fragment position is not shader data.
    Position comes from the launch state of the warp.

    SH posts the request to BE.
    The four-word texel group pends in the scoreboard.
    The pending form follows item 4 for send-class results.
    TEX never sees the framebuffer.
    No tex send forms for an input attachment.
    The block interpreter decodes the send.

    The scoreboard accounts for its register group.
    No BE fetch service connects to a block FS launch.
    The send therefore faults as an out-of-subset send.
    The fault form matches a tex send in a CS warp in item 12.
    BE item 9 gives the fetch function.

### TEX — samplers

TEX is a GPU native process.
One instance exists per core.
Its source directory is `blocks/tex/`.
TEX is in Top Base section 3.4.

1. TEX serves tex requests in asynchronous form.
   TEX ingests the TEX_REQ tunnel.
   Requests enter a 16-entry in-flight table.
   TEX serves requests from a rotating cursor.
   Responses post to the TEX_RESP tunnel as room allows.
   Bursts complete out of order by construction.
   Correctness uses request_id.
2. TEX bounds-checks every handle.
   ISA section 5.3 defines the handle rules.
   A handle is aligned to its descriptor size.
   A handle is fully inside the byte size of the table.
   A violation returns FAULT.
   SH then faults the warp.

   That check covers the handle only.
   It does not cover data access through the descriptor.
3. TEX samples with a calculating sampler.
   Its source is `lgpu_tex_sample.c` in plain C.
   The sampler computes from the descriptor pair as data.
   Arithmetic is a bit-exact transcription.
   The source arithmetic is gallivm `lp_build_sample_soa_code`.
   The covered set includes the fixed-point s8 AoS path.
   The covered set includes the float SoA path.

   That path serves min not equal to mag.
   That path uses per-element LOD.
   Derivatives and rho compute on the sampler side.
   Their source is the full-quad coordinates of the request.
   A form outside the covered set faults.
   The JIT service remains in the Mesa fork.

   That service serves the sim phase.
   That service is the checker reference.
   The gallivm sampler is a fixed-point s8 design.
   It is not a float filtering design.
4. TEX decodes LGPU descriptors.
   The decode produces a per-level table for the sampler.
   The decode also produces sampler-state data.
5. TEX answers `tex.size` from the descriptors directly.
6. TEX serves `tex.load` and `tex.store` forms.
   Access is direct level-0 descriptor access.
   The handle rules of item 2 apply.
   Store data rides in payload slots of the pinned request.
   The marshaling convention is in `lgpu_m3.h`.
   An out-of-range lane drops silently.
   This entry is *(directed)*.
7. TEX groups lanes by image entry and sampler entry.
   Execution is in 8-lane blocks.
   Four consecutive lanes form one 2x2 quad.
   Helper lanes seed as in the sim callback.

### Render Backends — ZS, ROP, and WB

The render backend is a GPU native process.
One instance exists per slice.
Its source directory is `blocks/be/`.
Top Base section 3.4 gives the render backend blocks.
Top HW section 3.4 gives the render backend form.

**ZS**

1. ZS tests depth against the tile-resident depth buffer.
   Pipe functions run from NEVER to ALWAYS.
   The `LGPU_DEPTH_FUNC` macro decodes the function.
   The source is the mode word of the draw state.
   The field holds the Vulkan-style function plus 1.
2. ZS writes depth back for passing lanes.
   Write-back needs the write bit of the mode.
   Lane depth is fragcoord.z through the SH interp sequence.
   An FS write of gl_FragDepth replaces that depth.
3. ZS passes fragments through with no depth attachment.
   The depth tile region still initializes.

**ROP**

4. ROP commits covered lanes into the resident tile color
   buffer.
   One tile is resident.
   The tile loads on first touch.
   One resident tile is a harness configuration.
   It is not a grouping statement.
5. ROP packs float values to UNORM form.
   The pack uses round-to-nearest-even.
   The conversion is the round-to-int form of the soft-FP
   seam.
   Its header is `lgpu_sfp.h`.
   The conversion is the gallivm conversion.
   It is not round-half-up.
6. ROP fills the framebuffer region for CLEAR.
   The fill value is the packed clear color.
7. ROP applies blending and logic operations.
   ROP applies write masks.
   ROP converts formats beyond R8G8B8A8_UNORM.
   ROP resolves MSAA samples.
   The built commit path is replace-store only.
   Replace-store writes the rtwrite color.
   No stencil write exists in the built path.

   This entry is ***derived, unexercised***.

**WB**

8. WB flushes the resident tile to the framebuffer image.
   Flush occurs at the stamp count of the tile.
   Flush also occurs on a FLUSH token from the firmware.
   Only the firmware knows the last fragment of a tile.
   Prims interleave across tiles in D2.
   Writeback covers color and depth.
   WB marks the tile DONE in tileinfo.

**FBFETCH**

9. BE serves framebuffer fetch requests from SH.
   A request holds an attachment selector and a sample index.
   SH item 13 gives the send form.
   BE reads the attachment texel of the resident tile.
   The texel position is tile-relative.
   The position is the position of the requesting fragment.
   BE returns the texel in the format of the attachment.

   Conversion follows that format.
   BE computes the Tile SRAM offset.
   Inputs are fragment position and residency metadata.
   Metadata holds texel size and per-sample plane stride.
   Metadata also holds layer offset.
   Tile SRAM is not addressable.

   Only the backends of this slice touch Tile SRAM.
   Top HW section 3.5 gives that rule.
   Residency needs no check.
   The fragment executes in this slice.
   Its tile is resident in this slice.
   A cross-subpass read sees writes of the earlier subpass.

   The tile holds those writes.
   A same-draw fetch sees earlier fragment writes at a pixel.
   Per-pixel ordering in the tile gives that visibility.
   No block execution surface exists for the fetch.
   A block FS executes captured demo programs.
   No render-pass machinery exists on the block side.

   No subpass machinery exists on the block side.
   The functional sim has an fbfetch service.
   That service uses render-target state of the draw.
   Its surface is memory-resident.
   That service is the executed form.
   This entry is ***derived, unexercised*** in the block
   model.

### RT — ray traversal unit

RT is a GPU native process.
One instance exists per core.
Its source directory is `blocks/rt/`.
RT is in Top Base section 3.4.
RT performs traversal only.
Acceleration structure build is software.

MEM items 7 and 8 give the build storage and encode forms.
COMP item 1 gives kernel compilation.
SH item 8 gives kernel execution.

1. RT fetches acceleration structure nodes.
   Node types are header, box, triangle, AABB, and instance.
   The layout is the pinned Lavapipe layout.
   Top HW section 6.6 gives that layout.
   A header node is 40 B.
   A box node is 56 B.
   A triangle node is 48 B.

   An AABB node is 32 B.
   An instance node is 120 B.
   A node reference is a 32-bit offset and type tag.
2. RT tests a box node over both children.
   The test form is a dual-AABB test.
3. RT tests triangles in watertight form.
   The form is the shear and permutation form of Mesa.
4. RT transforms instances from world to object space.
   The transform uses the wto matrix of the node.
   The transform switches between TLAS and BLAS levels.
5. RT manages the traversal stack.
6. RT applies committed-closest-hit query semantics.
   RT applies TerminateOnFirstHit query semantics.
   The candidate and commit discipline is a transcription.
   Its source is `lvp_nir_ray_tracing.c`.
   The core form is scalar C in `lgpu_trav.c`.
   The header form is `lgpu_trav.h`.

RT serves the RT_REQ tunnel.
Service uses an in-flight table and a rotating cursor.
The in-flight cap is 16.
Completion is out of order by request_id.
Status is per request.
Status values are OK, CANDIDATE, and BAD_TLAS.

AABB candidates are not in the built list.
Non-opaque any-hit flows are not in the built list.
RT reports those cases as CANDIDATE.
SH then faults.
That boundary is the opaque-subset boundary.
Multi-level TLAS nesting is ***derived, unexercised***.

SBT record fetching is ***derived, unexercised***.
The SBT offset in rtquery is 0.
No hit shader runs.

### QRY — queries

QRY is in Top Base section 3.2.
No QRY process exists.
No workload issues a query.
The QRY list is ***derived, unexercised*** in full.

1. QRY counts occlusion queries over committed fragments.
   Results write back at a pass boundary.
2. QRY captures timestamps at packet boundaries.
3. QRY signals query-result availability.
   The signal uses the completion path.
   Top Base section 4.8 gives the query buffer.

### MMU, L2, and tile SRAM

MMU, L2, and tile SRAM are not processes.
They are transparent in this model.
No walker exists.
No cache exists.
No SRAM model exists.
Tile buffers are plain GPU-space regions.

Tile buffer budgets size those regions.
Page-table formats are MEM item 9.

## The AS-build flow

The AS-build flow spans several blocks.
It is a flow, not a block.
REC and COMP issue the build.
COMP item 1 compiles the four LBVH kernels.
The kernels are leaf, morton_sort, lbvh_main, and
lbvh_generate_ir.
MEM owns acceleration structure storage and scratch.

MEM sequences build and encode in items 7 and 8.
The kernels execute as SH-C compute dispatches.
Dispatch uses the DISPATCH path of EXEC.
EXEC items 7 to 9 and SH item 8 give that path.
RT starts from the finished acceleration structure.
That structure is in GPU DRAM.
