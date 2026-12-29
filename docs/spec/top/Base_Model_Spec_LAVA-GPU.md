# Base Model Spec — A Lavapipe-Function GPU on the Intel Xe2 Organization

**Model name: LAVA-GPU.** The short form is **LGPU**.
Lavapipe functions run on the Xe2 organization.
This document is the base architecture specification, v0.1.
All statements in this file are requirements.

Hardware owns execution and the formats it interprets.
Software owns the API and all construction.
Software also owns all allocation and lifecycle policy.
The two sides meet only in DRAM, through formats.

The Intel Xe2 Render Slice organization is the base model.
Its replicated unit contains the whole graphics pipeline.
That shape matches the llvmpipe per-tile worker shape.

Companion documents state separated views of this architecture.
Top HW states the silicon view.
It states blocks, interfaces, and hardware-visible formats.
It also states mechanisms and physical parameters.
Top SW states the driver stack view.

It states software-owned structures and policies.
It also states the per-block HW/SW seam table.
The record `docs/records/LAVA-GPU_Block_Deep_Dive.md` states the per-block view.
It states the Mesa code for each block.
It also states detailed function and data-path class per hop.

Block Function Lists states the function partition.
ISA states the shader instruction set.

This document specifies every Lavapipe function block.
For each block, it specifies the LAVA-GPU location.
It specifies the function and the connections.
It specifies the data that the block touches.
It then specifies data management.

Data management covers memory spaces, allocation, and caches.
It covers coherence and tile memory.
It then specifies data flow.
Data flow covers submission, draw, fragment, and texture flow.
It covers output, compute, copy, and ray tracing flow.

It covers synchronization, scheduling, and scaling.

Block classes are S, A, and C.
Class S is the shader array.
Class S blocks are programmable and compute-dense.
Class A blocks are fixed or configurable and dense.
Class C blocks are control blocks.

Class C blocks run on the host CPU or the command processor.

Block codes are `FE`, `REC`, `EXEC`, and `COMP`.
Block codes are `MEM`, `VF`, `SH-V`, `SH-F`, and `SH-C`.
Block codes are `TG`, `PA`, `SETUP`, `BIN`, and `RAST`.
Block codes are `INTERP`, `TEX`, `ZS`, `ROP`, and `WB`.
Block codes are `DMA`, `RT`, and `QRY`.

Section 3 defines each code at its block entry.

---

## 1. Design principles

P1. **The slice is the unit of everything.**
A Render Slice contains the complete graphics pipeline.
It contains geometry fixed-function blocks and the rasterizer.
It contains shader cores, samplers, and the ray unit.
It contains the render backends.

Every per-vertex function exists inside the slice.
Every per-primitive function exists inside the slice.
Every per-fragment function exists inside the slice.
Each such function is replicated with the slice.
Only the shared L2 is chip-global on the dense data path.

Only the command front-end is also chip-global.

P2. **Tile ownership, as in llvmpipe.**
The screen is divided into 64×64-pixel tiles.
The tile size is llvmpipe `TILE_ORDER 6`.
Exactly one slice renders a tile end to end.
Rasterization for the tile happens in that slice.

Fragment shading for the tile happens in that slice.
Depth and stencil work happens in that slice.
Tile blending happens in that slice.
All tile work uses tile-local SRAM buffers.
Depth and color read-modify-write traffic never leaves the slice.

Per-pixel API ordering is automatic.
One owner processes the fragments of a pixel in submission order.
Blend order and depth order follow that order.
Slices never synchronize with each other mid-draw.

P3. **Classify by function, not by llvmpipe implementation.**
llvmpipe JIT-fuses interpolation and sampling into the fragment shader binary.
It also JIT-fuses depth test and blending into that binary.
In LAVA-GPU, these functions are unfused.
They are fixed blocks beside the shader cores.

The interpolators are in the rasterizer.
Samplers and backends are separate fixed blocks.
The shader cores execute only user-programmable code.

P4. **Control stays sequential and central.**
Class C work lives on the host CPU or in one Command Streamer.
Host CPU work is the API, recording, compilation, and allocation.
Command Streamer work is fetch, decode, dispatch, and sync.
There is exactly one command front-end.

It is never on the dense path.

P5. **One shared memory tier.**
All slices share a single L2 cache.
The L2 is the point of coherence for the whole device.
Section 5.3 states the coherence rules.
The base model has no third cache tier.

It has no Infinity-Cache analog.
DRAM bandwidth is provisioned to match slice count.
Section 7 states the scaling ratios.

P6. **Parameters, not constants.**
Every organizational quantity is a configuration parameter.
Section 2.2 states the parameters.
The defaults mirror the Arc B580 (BMG-G21).
No statement in this spec depends on those exact values.


## 2. Top-level organization

```
                        HOST CPU
   ┌──────────────────────────────────────────────────────┐
   │ Vulkan driver:  FE · REC · COMP · MEM · WSI          │  (class C)
   │ shader compiler (SPIR-V→NIR→Gen-ISA), allocator      │
   └───────────────┬──────────────────────┬───────────────┘
              PCIe │ command buffers      │ pinned upload/readback
                   ▼                      ▼
   ════════════════════════ LAVA-GPU GPU ═══════════════════════
     ┌─────────────────────────────┐   ┌──────────────────┐
     │ COMMAND STREAMER  [EXEC · C]│   │ COPY ENGINE [DMA]│
     │ fetch/decode/state/dispatch │   │ copies, fills,   │
     │ sync (fences, semaphores)   │   │ format convert   │
     └──────────────┬──────────────┘   └────────┬─────────┘
                    │ dispatch                   │ transfers
     ┌──────────────▼───────────────────────────▼─────────┐
     │              SHARED L2  [coherence point]          │
     └──┬──────────┬──────────┬──────────┬──────────┬─────┘
        ▼          ▼          ▼          ▼          ▼
     ┌───────┐  ┌───────┐  ┌───────┐  ┌───────┐  ┌───────┐
     │SLICE 0│  │SLICE 1│  │SLICE 2│  │SLICE 3│  │SLICE 4│   × NUM_SLICES
     │ geom  │  │  ...  │  │  ...  │  │  ...  │  │  ...  │
     │ rast  │  └───────┘  └───────┘  └───────┘  └───────┘
     │ cores │
     │ bkend │
     └───────┘
                    │
     ┌──────────────▼──────────────┐
     │ Memory controllers → GDDR   │  device DRAM [MEM]
     └─────────────────────────────┘

   One Render Slice (detail):
   ┌────────────────────────────────────────────────────────┐
   │ Geometry front-end [VF · TG · PA · SETUP · A]          │
   │ Rasterizer [BIN · RAST · INTERP · A]  (+ HiZ)          │
   │ Xe-cores ×4:                                           │
   │   XVE ×8 [SH · S]   samplers ×8 [TEX · A]              │
   │   RTU ×1 [RT · A]   XMX ×8 [S, aux]                    │
   │   texture cache 32 KB · L1 · shared local memory       │
   │ Render backends [ZS · ROP · WB · A]                    │
   │ Tile buffers (color + depth SRAM)                      │
   └────────────────────────────────────────────────────────┘
```

### 2.1 What is replicated, what is shared

| Replicated per slice | Shared chip-wide | Host-resident |
|---|---|---|
| Geometry front-end, rasterizer, Xe-cores, samplers, RTU, render backends, tile buffers, per-core L1/texture caches | Command Streamer, copy engine, L2, memory controllers, MMU/TLB front-end | Vulkan driver (FE/REC/COMP/MEM/WSI), shader binaries before upload |

### 2.2 Configuration parameters (defaults = B580-class)

| Parameter | Default | Meaning |
|---|---|---|
| `NUM_SLICES` | 5 | Render Slices per chip |
| `CORES_PER_SLICE` | 4 | Xe-cores per slice |
| `XVE_PER_CORE` | 8 | Vector engines per Xe-core |
| `XVE_SIMD` | 16 | Physical SIMD width, in lanes, of one XVE datapath. The architectural warp is 32 threads (ISA section 1.2). One warp instruction executes in 2 passes at this default. The pass count is the ceiling of 32 divided by `XVE_SIMD`. |
| `THREADS_PER_XVE` | 8 | Hardware threads interleaved per XVE |
| `SAMPLERS_PER_CORE` | 8 | Texture samplers per Xe-core |
| `TEXCACHE_PER_CORE` | 32 KB | Texture cache per Xe-core |
| `SLM_PER_CORE` | 256 KB | Unified L1/SLM per Xe-core. The size is the Xe2-documented size. Compute workgroups draw from it. |
| `TILE_W × TILE_H` | 64 × 64 | Screen tile. The tile equals the llvmpipe tile. |
| `TILE_COLOR_SRAM` | 512 KB / slice | Tile color buffers. Section 8 D5 states the worst case. RGBA16F with 4 attachments needs 128 KB at 1×. The size is 64·64·8 B·4. Four samples at 4× MSAA need 512 KB. |
| `TILE_DEPTH_SRAM` | 128 KB / slice | Tile depth and stencil. D32F_S8 needs 32 KB per sample. The size is 64·64·8 B. Four samples need 128 KB. |
| `L2_SIZE` | 18 MB | Shared L2, point of coherence |
| `DRAM` | 192-bit GDDR6, 456 GB/s | Device memory. It scales with `NUM_SLICES` (section 7). |
| `BIN_ARENA` | in L2/DRAM | Per-render-pass bin store (section 5.4) |

The derived default totals follow from the parameters.
The chip has 20 Xe-cores and 160 XVEs.
It has 2,560 FP32 lanes and 160 samplers.
The sampler count is 8 × 20 cores.
It has 20 RTUs and 160 XMX engines.


## 3. Block-by-block mapping

Each entry states five items.
- **Maps to** states the LAVA-GPU block and location.
- **Function** states the work of the block.
- **Interfaces** states inputs and outputs.
- **Data** states the structures and the access pattern.
- **Notes** states the difference from llvmpipe, if any.

### 3.1 Host-resident class C blocks

#### FE — Vulkan API frontend
- **Maps to:** the host Vulkan driver. FE has no hardware counterpart.
- **Function:** FE creates objects and manages object lifetime.
  The objects are devices, queues, images, and buffers.
  The objects are also descriptor sets and pipelines.
  FE holds the capability and format tables.
  FE gives validation by construction.
  The scope is identical to the Lavapipe `lvp_*` frontend scope.

  That frontend is about 18.6k LOC.
- **Interfaces:** application Vulkan calls enter FE.
  Driver-private object records in host memory leave FE.
  FE emits work only via REC, MEM, and COMP.
- **Data:** the application supplies the structs.
  The data is small, irregular, and pointer-heavy.
- **Notes:** FE is unchanged from Lavapipe.
  The hardware model begins where the frontend ends.
  Its inputs are recorded commands and allocated memory.

#### REC — Command buffer recording
- **Maps to:** the host driver recorder.
  REC produces command buffers in the LAVA-GPU command format.
  Section 6.1 states the submission flow.
  Lavapipe records an internal command list instead.
- **Function:** REC translates each `vkCmd*` call to LAVA-GPU packets.
  State packets carry pipeline state and viewport state.
  State packets also carry descriptor state.
  Action packets carry draw, dispatch, and copy actions.
  Action packets also carry barrier and query actions.
  The recording step is pure translation.

  REC touches no device state.
- **Interfaces:** Vulkan calls enter REC.
  Command buffer bytes leave REC in host memory.
  The bytes are later copied or pinned for the Command Streamer.
- **Data:** REC appends sequentially to growing allocations.
  Each packet is tens of bytes.
  REC moves no bulk data.
- **Notes:** Lavapipe records typed structs.
  It re-interprets the structs at submit time.
  LAVA-GPU records the wire format instead.
  The Command Streamer consumes that wire format.
  Submit-time work in EXEC is therefore decode only.

#### COMP — Shader compilation
- **Maps to:** the host compiler, in the IGC role.
  The path is SPIR-V to NIR to LAVA-GPU ISA.
  COMP also carries the NIR lowering passes of Lavapipe.
  Those passes are in the Lavapipe NIR frontend.
- **Function:** COMP compiles each pipeline stage to a native binary.
  For each pipeline, COMP produces a **shader bundle**.
  The bundle has one binary per stage.
  The bundle has a state template.
  The state template is the fixed-function state for bind time.
  The CS programs that state at bind time.

  The bundle has binding metadata.
  The metadata covers descriptor layout and the push-constant map.
  COMP has pipeline caches in memory and on disk.
  The caches match the Lavapipe `lvp_pipeline_cache`.
- **Interfaces:** SPIR-V and pipeline state enter COMP.
  The shader bundle leaves COMP in host memory.
  MEM and DMA upload the bundle to device DRAM.
  The upload happens at pipeline creation.
- **Data:** COMP uses whole-program compiler structures.
  The cost is one-off.
  A large fragment shader costs about 1.3 s cold.
  That cost is for the demo profile.
  The same shader costs about 0.08 s from cache.
- **Notes:** llvmpipe compiles variants.
  A variant key includes the shader.
  The key also includes blend, depth, format, and sampler state.
  Those functions are fused into the llvmpipe binary.
  LAVA-GPU unfuses them under P3.
  One binary exists per shader stage.

  Blend, depth, and format state become backend state packets.
  That state is not code.

#### MEM — Memory management (host side)
- **Maps to:** the host allocator and device MMU programming.
  Sections 5.1 and 5.2 state the memory rules.
- **Function:** MEM allocates device DRAM for buffers and images.
  MEM also allocates device DRAM for shader bundles.
  MEM maintains the device virtual address space.
  MEM maintains the page tables.
  MEM maps and unmaps memory for CPU access.
  MEM tracks residency.

  MEM itself never touches bulk data.
  Uploads are DMA work.
- **Interfaces:** Vulkan allocation calls enter MEM.
  Device VA assignments leave MEM.
  Page-table updates leave MEM.
  DMA writes the page-table updates to DRAM.
  Allocation handles leave MEM.
- **Data:** allocator metadata lives in host memory.
  Page tables live in device DRAM.

#### WSI — Presentation
- **Maps to:** the host driver and the copy engine.
  Present is a scheduled copy or blit.
  The copy moves the finished image to the scanout surface.
  The data movement is class A.
  The control is class C.
  The form matches Lavapipe.


### 3.2 Chip-level blocks (one per device)

#### EXEC — Command execution / submission
- **Maps to:** the **Command Streamer (CS)**.
- **Function:** EXEC fetches command buffers from device memory.
  EXEC decodes packets.
  EXEC programs slice state.
  It writes state registers in the target slices.
  EXEC dispatches draws, dispatches, and copies.
  The dispatch targets are slices and the copy engine.

  EXEC executes barriers.
  Barriers are cache flush and invalidate commands.
  Section 6.4 states barrier semantics.
  EXEC waits on fences and semaphore values in memory.
  EXEC signals fences and semaphore values in memory.

  EXEC raises completion interrupts to the host.
  The function matches the `lvp_execute.c` command walk.
  The walk is a sequential hardware decoder here.
- **Interfaces:** command buffers in DRAM enter EXEC.
  State writes and dispatch tokens leave EXEC.
  The tokens go to slices and the copy engine.
  Completion writes leave EXEC to DRAM.
  The completion writes carry fence values.
  Interrupts leave EXEC to the host.

- **Data:** the packet stream is strictly sequential.
  EXEC chases pointers into state objects.
  The state objects are descriptor tables and shader bundles.
  The pattern is irregular, order-sensitive, and compute-light.
- **Notes:** one CS serves all slices.
  One CS serves both queue classes.
  Render and compute dispatches are packets in one stream model.
  A second CS serves the copy engine queue.
  Section 3.2 DMA states that queue.
  Preemption is out of scope for the base model.

  Context switching is out of scope for the base model.
  The base model has a single context.
  Section 8 D4 states the decision.

#### DMA — Copies, clears, resolves
- **Maps to:** the **copy (blitter) engine**.
  The engine has its own mini command streamer.
  A copy queue feeds that streamer.
- **Function:** DMA copies buffers to buffers.
  DMA copies buffers to images and images to buffers.
  Those copies convert row pitch and layout.
  Those copies also convert format.
  DMA fills and clears images.
  DMA resolves MSAA images.

  DMA assists tile flush for WB.
  Section 3.4 WB states tile writeback.
  DMA replaces the `memcpy` work in `lvp_execute.c`.
- **Interfaces:** copy packets enter DMA.
  The packets come from the CS or from the DMA queue.
  Sequential reads and writes leave DMA through L2 to DRAM.
- **Data:** the streams are pure sequential streams at DRAM bandwidth.
  Image paths add pitch conversion.
  DMA never touches tile SRAM.
  A resolve reads the resolved-source image from DRAM.
  That read happens after tile flush.
  The backend may instead resolve in place at tile flush.

  The in-place form is preferred.
  Section 3.4 WB states the flush path.
- **Notes:** copies run concurrently with slice work.
  Semaphore and fence values synchronize the two queues.
  Section 6.4 states the synchronization rules.
  The queues share no internal state.

#### QRY — Queries and timestamps
- **Maps to:** small counters at the event locations.
  Timestamp registers are in the CS at packet boundaries.
  Occlusion counters are per-slice counters in the render backends.
  The CS writes results to a query buffer in DRAM.
  The write happens at query-end packets.
- **Function:** QRY serves Vulkan timestamp queries.
  QRY serves occlusion queries.
  QRY serves pipeline-statistics queries.
  The role matches the `lp_query.c` role.
- **Data:** the bandwidth is negligible.
  Counter reads are control-path reads.

### 3.3 Slice geometry and raster blocks (class A)

#### VF — Vertex fetch & format conversion
- **Maps to:** the slice **geometry front-end fetch unit**.
- **Function:** VF reads index buffers and vertex buffers.
  VF decodes packed and interleaved attributes to FP32 lanes.
  The attribute forms include normalized ints and half floats.
  VF presents vertex batches to the Xe-cores for SH-V.
  For indexed draws, VF reads the index stream sequentially.
  Attribute reads then become an indexed gather through L2.

  A small **post-shader vertex cache** is in the front-end.
  The cache is keyed by index.
  It absorbs index-locality reuse before SH-V runs again.
- **Interfaces:** vertex and index buffer addresses enter VF.
  Vertex input state from CS state enters VF.
  Batches of decoded vertices leave VF to a Xe-core.
  One batch has `XVE_SIMD` vertices, 16 at the default.
  Shaded vertices leave VF to PA.
- **Data:** VF streams reads from DRAM via L2.
  Non-indexed reads are sequential.
  Indexed reads are gathers.
  The state is a few dozen bytes per draw.
- **Notes:** llvmpipe JIT-compiles this decode into the draw module.
  The llvmpipe form is an LLVM path.
  LAVA-GPU has a format-decode unit in front of the cores.
  Shaders always see FP32 attributes.
  SH-V binaries are therefore format-independent.
  One variant dimension is removed.

  Section 3.1 COMP states the variant rule.

#### SH-V — Vertex / tessellation / geometry / mesh shader execution
- **Maps to:** **XVE threads on the Xe-cores of the slice**.
  The same cores run SH-F and SH-C.
  Stage is a property of the dispatch.
  Stage is not a property of separate hardware.
- **Function:** SH-V runs the user VS, TCS, TES, and GS binaries.
  SH-V also runs task and mesh binaries.
  The work is arbitrary ALU and FP work per vertex.
  The layout is SoA across the 32-lane warp.
  One warp holds 32 vertices.
  The default datapath is physical SIMD16.

  One warp therefore takes two passes at the default.
  llvmpipe SoA batching maps onto the warp.
  It maps in the same way onto llvmpipe software vectors.
- **Interfaces:** decoded attributes enter SH-V.
  Uniforms and push constants enter SH-V by broadcast.
  They are preloaded into the thread register file.
  They may instead be preloaded into the constant cache.
  A clip-space vertex stream leaves SH-V to PA.
  Per-vertex varyings leave SH-V to PA.

  For TCS, patch data leaves SH-V to the tessellation path.
  Section 3.3 TG states that path.
- **Data:** inputs stream from VF.
  Descriptor and buffer accesses use the core load/store path.
  The path is send messages to L1 to L2.
  Outputs form a sequential stream.
  The stream enters a slice-local **post-VS FIFO/SRAM**.
  The FIFO size decouples shading rate from PA rate.

- **Notes:** llvmpipe runs geometry shading on host threads.
  Those threads also run all other llvmpipe work.
  LAVA-GPU geometry shading is slice-local.
  Primitive ranges assign a draw to slices.
  Section 6.2 states the assignment.
  Each slice shades its own vertices.

  There is no chip-wide vertex pool.

#### TG — Tessellation generator
- **Maps to:** the dedicated **tessellator** in the slice geometry front-end.
  TG sits between TCS execution and TES execution on the Xe-cores.
  TCS is the hull stage.
  TES is the domain stage.
- **Function:** TG receives per-patch tessellation factors.
  TG generates the subdivision grid.
  The grid forms are points, lines, and triangles.
  TG generates parametric coordinates for each generated vertex.
  TG streams the coordinates to TES threads.
  The core is an FXP 15.16 integer core.

  TG has no FP datapath.
  The rate width is parameterizable.
  The width is 1, 2, or 4 points per cycle.
  The default width is 2 points per cycle.
  Placement lanes are replicated per width.

  Stitch issue runs at 2×width triangles per cycle.
  Beat emit slices the scalar stream.
  The sliced stream is bit-identical at every width.
  Generation cycles equal the larger beat count.
  The counts are point beats and index beats.

  The exactness contract is bit-exact transcription.
  The transcription target is the Microsoft FXP form.
  No clean-room subdivision form exists.
- **Interfaces:** patch factors enter TG.
  The factors are 24 B from the TCS output record.
  A generated-point stream leaves TG to SH-V and TES.
  The stream carries parametric coordinates.
  An index stream leaves TG through a staging FIFO.
  The FIFO holds 64 indices, 128 B.

  The index stream enters the per-draw L2 index arena.
  Firmware posts per-patch jobs to TG.
  Firmware polls TG completion.
  The block model form is a Q_TG ring and a doorbell.
  Firmware reserves and advances the arena.

- **Data:** the input is narrow and the output is wide.
  Level 64 gives 4,225 points per patch.
  Level 64 gives 24,576 indices per patch.
  Generation is dense.
  Points stream on-slice.
  Indices append monotonically to the L2 arena.

  Factor-derived count sums size the arena.
  Append offsets are computable ahead of generation.
  Arena writes are no-allocate and evict-first.
  Arena writes never enter the tex cache or a slice cache.
  Arena traffic is write-once and read-once and sequential.

  Arena data has no reuse.
  TG state is sub-KB, plus the staging FIFO.
  TG materializes no worst-case output.
- **Notes:** the split matches llvmpipe.
  Programmable hull and domain stages run on the array.
  The fixed generator is ASIC.
  The block model carries TG as its own process.
  The mesa CTS path runs the identical core in the draw module.

#### PA — Primitive assembly, clipping, culling, viewport
- **Maps to:** the back half of the slice **geometry front-end**.
- **Function:** PA assembles points, lines, and triangles.
  The input is the post-VS stream.
  PA clips against the frustum and the guardband.
  The clip step uses plane tests.
  The clip step splits vertices at clip planes.
  Generated vertices get interpolated varyings.

  PA culls back faces by signed area.
  PA culls small primitives.
  PA transforms clip space to NDC to window space.
  PA selects viewport and scissor.
- **Interfaces:** a clip-space vertex stream enters PA.
  Window-space primitives leave PA to SETUP.
  A primitive carries vertex positions and varyings.
  A primitive also carries a primitive id.
  For tessellated draws, the index stream comes from the L2 index arena.
  Section 3.3 TG states the arena.

  PA prefetches indices sequentially.
  The append addresses are computable ahead.
  PA reads each index once and drops it.
  The binning scope stays global, as in the existing tile flow.
- **Data:** PA processes a sequential stream on slice-local SRAM.
  Arena index reads are the one sequential L2 stream.
  The work is per-primitive scalar work at full primitive rate.
- **Notes:** llvmpipe runs clip in C code in the draw module.
  The function is unchanged.
  The stream pattern is unchanged.
  Only the placement changes.

#### SETUP — Triangle setup
- **Maps to:** the **setup unit** in each slice.
  The unit sits at the geometry front-end and rasterizer boundary.
- **Function:** SETUP computes edge equations per triangle.
  SETUP computes scissor and depth plane equations.
  SETUP computes per-varying interpolation coefficients.
  The coefficients are a0, dadx, and dady.
  The llvmpipe `lp_rast_plane` code computes the same quantities.
  SETUP computes the bounding box.

  SETUP computes the overlapped 64×64 tile list.
- **Interfaces:** window-space primitives enter SETUP.
  **Setup records** leave SETUP to BIN.
  A record carries edge coefficients and interpolation coefficients.
  A record also carries a primitive header.
  Records are stored once per primitive in the bin arena.
  Section 5.4 states the arena.

  Records are never duplicated per tile.
- **Data:** SETUP reads the primitive stream once.
  SETUP writes one setup record per primitive.
  The write stream is append-only into the arena.
- **Notes:** setup is scalar per-triangle work.
  It gates all downstream work.
  It is the primitive-rate bottleneck risk.
  LAVA-GPU provisions one setup unit per slice.
  The unit count scales with `NUM_SLICES`.
  Tiny-triangle workloads remain setup-bound.

  The same bound holds in llvmpipe and in hardware.
  The bandwidth parameter is `LGPU_SETUP_PRIMS_PER_CYCLE`.
  Its default is 1.
  The parameter is coupled to TG width.
  TG width is at least ceil(SETUP/2).

  A SETUP rate past 1 primitive per cycle changes both parameters.
  TG then does not become the bottleneck.

#### BIN — Tile binning
- **Maps to:** the **binning function of the rasterizer complex**.
  BIN operates on the shared bin arena.
  Section 5.4 states the arena.
- **Function:** BIN appends a **bin entry** for each setup record.
  A bin entry is a 32-bit primitive reference.
  The reference is the arena offset of the setup record.
  BIN appends the entry to each overlapped tile bin list.
  The binning pass is a distinct pass over the draw primitives.
  The pass completes before tile rasterization begins.

  The form matches the llvmpipe scene model.
  A tile primitive list is therefore complete before tile render.
  No slice renders the tile before that point.
- **Interfaces:** setup records enter BIN.
  Tile-overlap lists from SETUP enter BIN.
  Per-tile bin lists in the arena leave BIN.
  Tile work items leave BIN to the tile scheduler.
  Section 6.3 states tile scheduling.
- **Data:** BIN writes are append-only.
  Cross-bin locality is poor.
  One primitive touches many bins.
  The owning slice reads each list back exactly once.
  The read is sequential.
  The arena lives in DRAM and is cached by L2.

  Bin lists are the only write-streaming geometry structure.
- **Notes:** explicit binning deviates from real Xe2.
  The Xe2 rasterizer tiles internally and invisibly.
  LAVA-GPU keeps llvmpipe explicit binning.
  Explicit binning makes P2 tile ownership implementable.
  Ownership assignment needs enumerable tile work before tile render.
  The cost is one extra bin-entry write and read through L2.

  The cost unit is one primitive-tile pair.

#### RAST — Rasterizer / coverage
- **Maps to:** the slice **rasterizer**.
- **Function:** RAST works on each tile assigned to the slice.
  RAST walks the bin list of the tile.
  For each primitive, RAST evaluates edge equations over the tile.
  Evaluation uses 4×4 stamps.
  The stamp size is llvmpipe `LP_RASTER_BLOCK_SIZE 4`.
  One 4×4 stamp is one physical SIMD16 fragment vector.

  One fragment warp pairs two stamps of one primitive.
  Section 3.3 INTERP and ISA section 5.4 state the pairing.
  RAST produces coverage masks.
  RAST runs hierarchical-Z coarse rejection.
  The rejection test uses the stored tile depth summary.

  The test runs before fragment dispatch.
  RAST handles point and line rasterization.
  RAST handles the trivial full-tile fast path.
  That path is llvmpipe linear quad generation.
  It serves fullscreen primitives.

- **Interfaces:** bin lists and setup records enter RAST.
  Fragment quads leave RAST to INTERP and SH-F.
  A quad is 2×2 fragments.
  Quads are grouped as 4×4 stamps.
  Barycentric inputs leave RAST with the quads.
  Coverage decisions consume ZS early-test results.

  Depth-reject decisions consume ZS early-test results.
  Section 3.4 ZS states the test.
- **Data:** RAST reads bin lists sequentially per tile.
  All working state is tile-local.
  Steady-state DRAM traffic is zero.
- **Notes:** rasterization order within a tile is bin order.
  Bin order is submission order.
  That order gives the P2 ordering guarantee.

#### INTERP — Varying interpolation
- **Maps to:** **interpolator units in the rasterizer**.
  The units feed the Xe-cores.
  INTERP is not shader code, under P3.
- **Function:** INTERP evaluates each varying per fragment.
  The evaluation form is `a0 + dadx·x + dady·y`.
  Perspective correction divides by interpolated 1/w.
  The sample mode is flat, centroid, or center, per state.
  INTERP computes screen-space derivatives of varyings.
  INTERP computes screen-space derivatives of texture coordinates.

  The derivative values are the `dFdx/dFdy` values.
  The texture derivatives are TEX LOD inputs.
  Derivatives are per 2×2 quad.
- **Interfaces:** setup-record coefficients enter INTERP.
  Fragment x, y, and w enter INTERP.
  Interpolated varying vectors leave INTERP at dispatch.
  The vectors enter the fragment thread registers.
  Derivatives leave INTERP to TEX.
- **Data:** coefficients are per-primitive constants.
  Coefficients broadcast across the stamp.
  The math is pure FMA per pixel per varying.
  The data is register-local.
- **Notes:** llvmpipe computes interpolation in the fragment function.
  That function is JIT-compiled `lp_bld_interp.c` code.
  The math is identical here.
  The coefficients are identical here.
  The data pattern is identical here.
  Only the executor changes.

  SH-F issue slots and registers stay free for user code.

### 3.4 Slice shading and output blocks

#### SH-F — Fragment shader execution
- **Maps to:** **XVE threads** on the Xe-cores of the slice.
- **Function:** SH-F runs the user fragment binary per fragment.
  The work is arbitrary ALU and FP work.
  The exec mask handles SIMD divergence in control flow.
  Buffer and image loads and stores use send messages.
  Sampler requests go to TEX.
  Discard kills the backend write of the lane.

  The shader may output fragment depth.
  Depth output forces late-z.
  Section 3.4 ZS states late-z.
- **Interfaces:** interpolated varyings enter SH-F.
  Coverage from RAST and INTERP enters SH-F.
  Per-fragment outputs leave SH-F.
  The outputs are colors per attachment.
  The outputs may include depth.
  Outputs enter the fragment queues of the render backends.

  One fragment warp occupies one XVE warp slot for its lifetime.
  A fragment warp is two 4×4 stamps of one primitive.
  A fragment warp has 32 lanes.
- **Data:** varyings stream into SH-F.
  Texture accesses are gathers with 2D locality.
  SSBO accesses have arbitrary patterns.
  Accesses pass through L1 and texture cache to L2 to DRAM.
  Uniforms broadcast to SH-F.
  In the demo profile, SH-F is about 93% of GPU-side frame time.

  The shader array hides gather latency by thread oversubscription.
  The array size is 160 XVE × 8 threads.
- **Notes:** early-z eligibility is a compile-time property.
  COMP records the property in the shader bundle.
  Eligibility needs no discard and no depth write.
  Eligibility needs no order-dependent reads.
  Backends may then test before SH-F dispatch.
  llvmpipe makes the same decision by FS analysis in gallivm.


#### TEX — Texture sampling
- **Maps to:** the **samplers**, 8 per Xe-core.
  TEX includes the per-core 32 KB texture cache.
- **Function:** TEX generates addresses from coordinates and LOD.
  LOD comes from INTERP derivatives.
  LOD may instead come from explicit bias or explicit LOD.
  TEX selects the mip level.
  TEX filters with nearest, bilinear, trilinear, or anisotropic filtering.
  TEX applies wrap and border modes.

  TEX decodes block-compressed formats in the BC family.
  TEX expands sRGB values.
  TEX converts formats to FP32 lanes.
  Sampler state is a small descriptor in the sampler unit.
- **Interfaces:** sample requests enter TEX as send messages.
  XVE threads send the requests.
  A request carries coordinates, a texture handle, and a sampler handle.
  Filtered texel vectors return to the requesting thread.
  Returns are **out of order**.
  That behavior matches Xe2.

  A thread stalls only at result consumption.
  Other threads on the XVE proceed regardless.
- **Data:** TEX gathers from texture allocations.
  One allocation holds the mip chain.
  LOD selects the level.
  Locality is strong 2D spatial locality.
  The path is texture cache to L2 to DRAM.
  TEX is the highest random-access bandwidth consumer in the pipeline.

  Adjacent fragments reuse texel neighborhoods.
  Filter taps also reuse texel neighborhoods.
  The 32 KB per-core cache holds that reuse.
- **Notes:** llvmpipe fuses sampling into the FS binary.
  The fused code is `lp_bld_sample*` code.
  The LAVA-GPU sampler has the same algorithm set.
  The sampler is a dedicated unit.
  Texture throughput therefore scales independently of shader issue rate.

#### ZS — Depth/stencil test
- **Maps to:** the slice **render backends**.
  ZS operates on the tile depth buffer in slice SRAM.
- **Function:** ZS compares fragment depth per fragment.
  All Vulkan compare ops are supported.
  ZS runs the stencil test and stencil ops.
  The ops are keep, replace, increment, decrement, and invert.
  ZS writes depth.
  In **early-z** mode, the test runs before SH-F dispatch.

  The test path is the rasterizer and backend path.
  Early-z applies to shaders that COMP marked eligible.
  Early-z kills occluded fragments before shader thread use.
  Otherwise, ZS runs in **late-z** mode.
  The backend maintains HiZ summaries.

  A summary is per-tile minimum and maximum depth.
  RAST consumes summaries for coarse rejection.
- **Interfaces:** fragment depth and coverage enter ZS.
  The source is RAST or SH-F.
  Pass and fail results leave ZS.
  Updated tile depth and stencil leave ZS.
  Pass results gate ROP.
- **Data:** read-modify-write traffic stays in tile SRAM.
  Depth reaches DRAM only at tile flush in WB.
  Depth may be compressed at flush.
- **Notes:** llvmpipe makes the same early and late choice per variant.
  LAVA-GPU makes the choice per shader bundle and pipeline state.
  COMP records the choice.

#### ROP — Blending, logic ops, color write
- **Maps to:** the slice **render backends**, on the tile color buffers.
- **Function:** ROP applies per-attachment blend equations and factors.
  Dual-source blending is included.
  ROP applies logic ops and write masks.
  ROP converts format on write, per format.
  ROP operates at MSAA sample level under multisampling.
  Tile buffers then hold per-sample values.

  Section 5.5 states tile memory rules.
- **Interfaces:** shaded colors from SH-F enter ROP.
  The ZS pass mask enters ROP.
  Updated tile color buffers leave ROP.
  ROP has no direct DRAM path.
- **Data:** read-modify-write traffic stays in tile SRAM.
  Exactly one slice owns the tile, under P2.
  Blend ordering per pixel is therefore submission order.
  No cross-slice coordination is needed.
- **Notes:** llvmpipe blending is gallivm code in the FS variant.
  That code is `lp_bld_blend*` code.
  LAVA-GPU blending is backend state.
  REC and COMP supply the blend state packet.
  Fixed logic applies the state.

#### WB — Tile writeback
- **Maps to:** the **flush path** of the backends to L2 and DRAM.
  The copy engine assists large flushes.
- **Function:** WB runs at tile completion.
  WB also runs at tile SRAM reclamation under pressure.
  WB converts tile color and depth to the DRAM image layout.
  The source layout is the internal tile layout.
  WB applies MSAA resolve if the resolve target differs.
  WB applies lossless color and depth compression on the DRAM side.

  WB writes through L2.
  Later readers then see coherent data.
  The readers are TEX, DMA, and the host.
  Section 6.4 states the visibility rules.
- **Interfaces:** tile buffers enter WB.
  Sequential DRAM writes leave WB.
  Flush completion events leave WB to the CS.
  The events serve fence and query accounting.
- **Data:** WB traffic is pure streaming whole-tile writes.
  The traffic class is DMA-class traffic.
  WB traffic is the only output-path DRAM traffic.

#### SH-C — Compute shader execution
- **Maps to:** **XVE threads**.
  The CS dispatches SH-C directly to Xe-cores.
  SH-C bypasses the geometry path entirely.
- **Function:** SH-C runs compute kernels over a 3D workgroup grid.
  Workgroups are assigned to Xe-cores in any slice.
  Workgroups use `SLM_PER_CORE` of SLM.
  Workgroups synchronize at in-core workgroup barriers.
  Global memory ops use the core load/store path.
  The path is L1 to L2.

- **Interfaces:** a dispatch packet enters SH-C from the CS.
  The packet carries grid dimensions, the shader bundle, and the descriptor table.
  Only memory traffic leaves SH-C.
  The CS counts completion.
- **Data:** SH-C gathers and scatters to buffers and images.
  Workgroup-shared data lives in core-local SLM.
  That data never lives in DRAM.
  The llvmpipe thread-pool model is `lp_cs_tpool.c`.
  Core assignment gives the same semantics as that model.
  No inter-workgroup ordering exists except through memory and barriers.

  No inter-workgroup synchronization exists except through memory and barriers.
  Section 6.4 states barrier rules.
- **Notes:** compute and graphics share the cores.
  Interleave granularity is tile and workgroup batch.
  The Xe-core is the switching agent.
  Section 8 D3 states the decision.
  A core runs one kernel workgroup batch at a time.
  A core joins slice tile work only at tile boundaries.

  Thread-level co-residency is not modeled.
  That exclusion covers a draw and a dispatch on one core.

#### RT — Ray tracing
- **Maps to:** the per-core **RTU** and **XVE threads**.
  The RTU does traversal and intersection.
  XVE threads run raygen, hit, miss, and callable shaders.
- **Function:** the RTU walks the acceleration structure in DRAM.
  L2 caches the structure.
  The RTU tests ray against box and ray against triangle.
  At a leaf decision, the RTU invokes a shader on the XVE.
  The shader is the hit shader or the miss shader.
  Shaders may emit new rays.

  Recursion is re-dispatch to the RTU.
- **Interfaces:** trace requests enter RT.
  The sources are SH-F threads, SH-C threads, and raygen dispatch.
  Hit records return to threads.
- **Data:** traversal is random-access pointer chasing.
  Traversal is latency-bound.
  Locality is the worst locality in the system.
  L2 hit rate dominates RT performance.
  Instance and geometry data reads are gathers.
- **Notes:** the traversal and shading split matches llvmpipe RT support.
  Traversal is fixed and shaders are programmable.
  The split also matches all three vendor designs.
  The acceleration structure format is the Lavapipe format.
  Build pipeline, node format, and traversal algorithm map from Lavapipe.
  Section 4.7 states the format.

  Only RTU placement comes from the Xe2 base.
  Placement is one RTU per core.

#### XMX — Matrix engines (auxiliary, no Lavapipe counterpart)
- XMX is present in the base organization, per Xe2.
- XMX serves matrix-dense user code from shaders.
- The paths are cooperative-matrix and ML upscaling paths.
- Lavapipe exposes no distinct function block here.
- llvmpipe executes such math as ordinary SIMD.
- XMX is an optional execution resource of the Xe-core.
- XMX is not a pipeline stage.
- ML workloads land on XMX if the model serves them later.

### 3.5 Mapping summary

| Lavapipe block | Class | LAVA-GPU location | Replicated? |
|---|---|---|---|
| `FE`, `REC`, `COMP`, `MEM`, `WSI` | C | Host driver | n/a |
| EXEC | C | Command Streamer | 1 per device |
| DMA | A | Copy engine | 1 per device |
| QRY | A | CS + backend counters | counters per slice |
| `VF`, `TG`, `PA`, `SETUP` | A | Slice geometry front-end | per slice |
| BIN, RAST, INTERP | A | Slice rasterizer complex | per slice |
| SH-V, SH-F, SH-C | S | Xe-core XVEs | per core |
| TEX | A | Samplers + texture cache | per core |
| RT | A+S | RTU + XVEs | per core |
| ZS, ROP, WB | A | Slice render backends + tile SRAM | per slice |

## 4. Data structures

This section states the structures that blocks exchange.
Sizes are model defaults.
The defaults are implementable sizes.
The defaults are not copied from Intel IP.

### 4.1 Command stream (REC → EXEC)
Command buffers are arrays of fixed-header packets in device DRAM.
The packet header form is `{opcode:16, length:16, payload…}`.
Packet families are state, action, and sync packets.
- **State packets** carry pipeline bind state.
  Pipeline bind state is a shader bundle address and a backend state template.
  State packets carry vertex input state.
  State packets carry the viewport and scissor array.
  State packets carry the descriptor table pointer.
  State packets carry the push-constant block.

  State packets carry blend, depth, and stencil state.
  State packets carry render-pass begin and end state.
  That state covers attachments, tile dimensions, and clear values.
- **Action packets** carry draw actions.
  Draw state covers vertex counts, index counts, first index, and instance range.
  Action packets carry draw-indirect actions.
  Draw-indirect state is an argument buffer address.
  Action packets carry dispatch actions with grid dimensions.
  Action packets carry copy, fill, and resolve actions.

  Those actions go to the copy engine queue.
  Action packets carry trace-rays actions.
- **Sync packets** carry barrier actions.
  Barrier state covers scope and cache operations.
  Section 6.4 states barrier semantics.
  Sync packets carry semaphore wait and signal actions.
  Semaphore state is an address and a value.
  Sync packets carry fence signal actions.

  Sync packets carry query begin and end actions.
  Sync packets carry timestamp actions.

Indirect argument buffers live in DRAM.
The CS reads them at dispatch time.
That behavior is Execute-Indirect behavior.
The host never reads indirect argument buffers.

### 4.2 Setup record (SETUP → BIN/RAST/INTERP)
One setup record exists per primitive.
The record is stored once in the bin arena.
- The header carries the primitive type.
  The header carries the tile bounding box.
  Box coordinates are x0, y0, x1, and y1 in tile units.
  The header carries draw id and primitive id.
  The header carries state references.
  The references cover interpolation modes, cull result, and viewport index.

- The record carries 3 edge equations.
  Each edge equation has a, b, and c.
  The record carries the depth plane equation.
- For each varying, the record carries one coefficient triple.
  The triple is a0, dadx, and dady.
  The record carries the 1/w plane coefficients.
  Those coefficients serve perspective correction.
- The footprint is about 64 B of header.
  The footprint adds 12 B per varying per vertex-plane set.
  An 8-varying triangle is about 300–400 B.
  At 1 M triangles per render pass, setup data is about 350 MB.
  That size is the worst case with no culling.
  PA culling runs before SETUP in practice.

  Frustum culling and back-face culling reduce the arena load.
  The arena is sized per render pass.
  The arena is recycled at pass end.
  Section 5.4 states arena management.

### 4.3 Bin entry and bin lists (BIN → RAST)
A bin entry is one 32-bit word.
The word is the arena offset of the setup record.
The high bits carry a 2-bit class tag.
Tag values are normal, full-tile-cover, and point-line.
Each tile owns one bin list.

A list has a header and a chunked entry array.
The header carries entry count and an arena chunk pointer.
Chunks are 4 KB and chained.
Lists therefore grow without preallocation.
A primitive that overlaps k tiles costs k entries.

Each entry is 4 B.
Total bin traffic is 4 B times the primitive tile overlap sum.

### 4.4 Descriptor tables (FE/COMP → all consumers)
The host driver materializes descriptor sets as tables in DRAM.
A table is an array of handles.
The handle form is `{device VA, size/format}`.
Handles cover buffers, images, and samplers.
Sampler state itself is a 16 B descriptor.

TEX consumes the sampler descriptor.
Shaders receive a table base pointer in dispatch state.
Shaders index the table directly.
The table index form is bindless-style within a set.
The CS validates nothing per access.

Bounds are a shader-compile-time matter.
Bounds are also an API-contract matter, as in Vulkan.

Hardware checks a handle at resolution only.
Hardware does no per-access check on descriptor data.
Push constants arrive as part of dispatch state.
Push constants are preloaded into the receiving core.
The preload target is the constant cache or the registers.

Push constants are the broadcast channel of the model.
The channel matches llvmpipe broadcast uniforms.

### 4.5 Texture/image layout (MEM/TEX/WB/DMA)
Images in DRAM use a swizzled tiled layout.
The order is Morton order within 64×64-element blocks.
TEX access is 2D-local.
WB and DMA access is tile-shaped.
Both access forms share one layout.

Mip levels are sub-allocations of one image allocation.
TEX computes level offsets from the image descriptor.
Linear layout is supported for host-visible images only.
Render targets use the same tiled layout.
WB layout conversion is therefore swizzle-only in the common case.

A real conversion happens only for a linear host-visible target.

### 4.6 Tile buffers (RAST/ZS/ROP/WB)
Tile buffers are per slice, in SRAM, while a tile is resident.
- Color buffers exist per attachment.
  Color size is `TILE_W × TILE_H × bytes-per-pixel × samples`.
- Depth and stencil buffers have the same geometry.
  The default format is D32F_S8.
- A per-tile HiZ summary exists.
  The summary is minimum and maximum depth per 8×8 block.
  ZS maintains the summary.
- Residency metadata exists per tile.
  Metadata covers tile coordinate and render-pass id.
  Metadata covers a dirty mask per attachment.
  Clean attachments skip writeback.
  Metadata covers the MSAA sample mask.

One tile is resident per slice at a time in the base model.
Section 2.2 SRAM budgets size exactly one worst-case tile.
The worst case is 4× MSAA at 4 HDR attachments.
Section 8 D5 states the decision.
A slice may hold a second tile buffer set.

That form needs a small enough attachment set.
The choice is an implementation choice.
The choice is not architectural.

### 4.7 Acceleration structures (RT)
The acceleration structure is the Lavapipe format end to end.
The format uses Mesa shared Vulkan-runtime machinery.
The format also uses the Lavapipe encode pass.
Structures live in ordinary DRAM allocations.
- **Build (software):** an LBVH build produces an intermediate binary tree.
  The build uses Morton codes and radix sort.
  Compute shaders express the build.
  In this model, the build kernels are SH-C kernels.
  A host encode pass converts the tree to the final format.
  The encode pass is `lvp_encode_as`.

  Conversion includes **subtree flattening**.
  Selected subtrees are rebuilt flatter.
  The flattening step shortens traversal.
- **Final format (hardware-visible, frozen):** a header comes first.
  The header carries bounds, sizes, and instance count.
  The header carries the leaf-nodes offset.
  Nodes follow the header.
  A 32-bit offset and type-tag reference each node.
  Node layouts are the Lavapipe `lvp_bvh_*` layouts.

  A **box node is 56 B**.
  It holds both child fp32 AABBs inline.
  It holds 2 child offsets.
  One fetch therefore tests both children.
  The box node is the prefetch unit of the format.

  A **triangle node is 48 B**.
  It holds fp32 vertex coordinates inline.
  It holds primitive and geometry ids.
  It holds no bounds.
  The parent box carries the bounds.

  An **AABB (procedural) node is 32 B**.
  An **instance node is 120 B**.
  It holds a BLAS pointer and a custom index.
  It holds a visibility mask.
  It holds an SBT offset and flags.

  It holds both transform directions.
  The directions are object-to-world and world-to-object.
- **Traversal (hardware):** the RTU consumes this format directly.
  The RTU implements the Lavapipe NIR lowering traversal algorithm.
  Traversal is a stack walk.
  Ray and box tests use the inline child bounds.
  Ray and triangle tests are watertight.
  Shared-edge rules apply to triangle tests.

  Cache storage exists only in L2 and the per-core node cache.
  The RTU traversal stack also holds state.
  The stack is per in-flight ray, in core-local storage.
- **Cost note:** nodes are binary, fp32, and uncompressed.
  Trees are deeper than a native wide tree.
  Dependent fetches are more numerous than in a native wide tree.
  The dual-bounds box node compensates inside the format.
  Encode-time flattening also compensates inside the format.
  A wider encode is a software-only change.


### 4.8 Query buffer (QRY)
The query buffer is a DRAM buffer of 64-bit slots.
Slots hold timestamps from the CS clock.
Slots hold occlusion counts.
The CS sums per-slice backend counts at query end.
Slots hold pipeline statistics.

Only the CS writes the query buffer.
The host reads the buffer after the associated fence signals.

## 5. Data management

### 5.1 Address spaces and translation
- **Device virtual address space (per context):** all device-side accesses use device VAs.
  The accesses are CS fetch, VF, and shader loads and stores.
  The accesses are also TEX, DMA, and RTU accesses.
  An MMU translates device VAs.
  Page tables live in DRAM.
  MEM on the host programs the page tables.

  A shared TLB sits in front of L2.
  Per-slice mini-TLBs cache translations.
  Mini-TLBs serve the geometry and shader paths.
  The base page size is 4 KB.
  Large pages are 64 KB and 2 MB.

  Large pages serve big allocations.
  Big allocations include textures and render targets.
  Large pages keep TLB reach sane.
- **Host access:** host-visible allocations map into the host address space.
  The mapping is over PCIe, as a BAR mapping.
  Host reads and writes go through L2.
  A mapped write is visible to the device after the host barrier.
  Section 6.4 states the host barrier.
  In practice, visibility follows the submitting fence.

  That fence belongs to the consuming queue.
  An explicit flush packet also gives visibility.
- Command buffers are ordinary device-VA allocations.
  Page tables are ordinary device-VA allocations.
  Descriptor tables are ordinary device-VA allocations.
  The CS fetches through the same translation path as all blocks.
  No separate physical command channel exists.

### 5.2 Allocation and residency
- The host allocator in MEM carves device DRAM.
  The allocator is a buddy allocator.
  Vulkan memory types map to device-local memory.
  Device-local memory is DRAM only.
  Memory types map to host-visible memory.
  Host-visible memory is DRAM plus a BAR mapping.

  Host-cached and uncached forms are map attributes.
- Everything allocated is resident.
  The base model has **no paging and no oversubscription**.
  No demand-fault machinery exists.
  Allocation failure is reported to the API.
  Vulkan permits that report.
  llvmpipe also never pages.

  llvmpipe allocates with malloc.
- Initial data uploads follow the Vulkan pattern.
  The host writes a staging allocation.
  The staging allocation is host-visible.
  DMA copies staging data to the device-local allocation.
  A barrier packet makes the data visible.
  Section 6.4 states barrier semantics.


### 5.3 Cache hierarchy and coherence
The hierarchy starts at the per-XVE register file.
Next are per-core L1 for shader data and the texture cache.
Next are per-slice small caches in the geometry path.
Next is the **shared L2, the point of coherence**.
DRAM is last.


Rules:
1. **L2 is always coherent.**
   Every block reads and writes DRAM data through L2.
   Data in L2 is visible to every other block.
   Visibility is in order, without further action.
2. **L1 and texture caches are not coherent.**
   They are read-mostly caches for shader and sample data.
   Shader writes go to L2, write-through from L1.
   Stale read copies may sit in L1 caches of other cores.
3. **Coherence is restored at barriers, and only at barriers.**
   The rule mechanizes the Vulkan memory model.
   A barrier packet names a scope.
   Section 6.4 states barrier packets.
   Scopes are dispatch, draw, render-pass, and queue.
   The CS issues the matching operations.

   Operations flush tile buffers after a render-pass producer.
   Operations write back and invalidate L1 and texture caches.
   The affected cores are the cores in scope.
   Operations order L2 traffic.
   Between barriers, same-memory producers and consumers share one dispatch.

   They may instead share one draw or one tile.
   Hardware locality guarantees visibility in those cases.
   The cases are workgroup SLM, tile SRAM, and same-thread access.
4. **Tile SRAM is private coherence-free storage.**
   Contents are visible to no block until WB writes through L2.
   The write happens at tile end.
   A sample of a render target under render is defined at pass granularity.
   Definition needs flush plus barrier first.
   The rule matches the Vulkan render-pass dependency model.


### 5.4 Bin arena management
- The arena is a per-render-pass ring allocation in DRAM.
  L2 caches the arena.
  The driver sizes the arena from the pass draw list.
  The default size is 64 MB.
  Arena chaining grows the arena.
- SETUP appends setup records to the arena.
  BIN appends bin entries to the arena.
  Both streams are append-only.
  Write cursors are per slice.
  Slices bin the primitives that they set up.
  Section 6.2 states the geometry phase.

  No cross-slice write contention exists.
  Chunks go to one writer at a time.
- The arena is **freed wholesale at render-pass end**.
  The free happens after the last tile flush.
  No per-record lifetime exists.
  No fragmentation exists.
  No garbage collection exists.
  A pass may overflow the arena.

  The CS then splits the pass at a draw boundary.
  The CS flushes tiles and starts a new arena.
  The split is a performance event only.
  The split is never a correctness event.

### 5.5 Tile memory management
- The tile scheduler allocates tile SRAM at tile claim.
  Section 6.3 states tile scheduling.
  A slice claims the tile.
  SRAM is released at flush.
  Allocation is static, from the section 2.2 budgets.
  No allocation failure mode exists.

  The worst-case tile equals the budget.
  The worst case is 4× MSAA at the maximum attachment set.
  Section 8 D5 states the decision.
- **Load:** tile start may need previous contents.
  Load and preserve load ops need previous contents.
  The backend then streams tile color and depth from DRAM to SRAM.
  The stream passes through L2.
  Clear ops initialize SRAM directly.
  Clear ops cost zero DRAM traffic.

- **Store:** WB writes back dirty attachments at tile end.
  Tiles with `store-op = don't-care` skip writeback entirely.
  MSAA tiles hold per-sample data in SRAM.
  Resolve happens during writeback.
  The resolve target is the single-sample resolve target.
  Resolve never re-reads DRAM.

- **Pressure:** saturated DRAM bandwidth slows tile completion.
  SRAM residency is per tile and bounded.
  No thrash mode exists.
  Worst-case on-chip state is `NUM_SLICES × one tile`.

### 5.6 Compression
- Render-target data in DRAM may be losslessly compressed.
- Depth data in DRAM may be losslessly compressed.
- Block compression sits in the L2-to-DRAM path.
- Compression metadata lives in a side allocation.
- Compression is transparent to every block except WB and L2 readers.
- WB compresses data on flush.
- Readers via L2 decompress data on fill.
- Texture content compression is separate.
- BC format decode is TEX work.
- Section 3.4 TEX states the decode.
- Host-visible images are never compressed.
- Linear images are never compressed.

### 5.7 Data lifetime summary

| Data | Created by | Lives in | Consumed by | Freed |
|---|---|---|---|---|
| Command buffer | REC (host) | host mem → DRAM | CS | after fence signals |
| Shader bundle | COMP | host mem → DRAM | CS (bind), XVEs | at pipeline destroy |
| Vertex/index data | app via MEM/DMA | DRAM | VF (via L2) | at buffer destroy |
| Setup records + bins | SETUP/BIN | bin arena (DRAM/L2) | RAST/INTERP | render-pass end |
| Tile color/depth | RAST/ZS/ROP | slice SRAM | WB | tile end |
| Textures | app via MEM/DMA | DRAM (tiled layout) | TEX (via tex cache/L2) | at image destroy |
| Render target contents | WB | DRAM (compressed) | TEX/DMA/host/present | at image destroy |
| Acceleration structure | LBVH kernels (SH-C) + encode (SW) | DRAM | RTU | at AS destroy |
| Query results | CS/backends | DRAM | host | at query pool reset |

## 6. Data flow

### 6.1 Submission flow
1. The application records command buffers on the host in REC.
   The application calls submit with fence and semaphore objects.
2. The host driver copies or pins the command buffer into device DRAM.
   That driver part is the host half of EXEC.
   The driver appends a fence-signal packet.
   The driver rings the queue doorbell.
   The doorbell write is the host-to-device ordering point.
   All prior host writes are visible to the CS at doorbell observation.

   Prior writes include the command buffer.
   Prior writes include mapped-memory updates.
3. The CS fetches packets sequentially.
   The CS programs state and dispatches work.
   Later sections state the dispatch forms.
   Two queues exist.
   The **render/compute queue** runs on the CS.
   The **copy queue** runs on the copy engine.

   Packets execute in order within a queue.
   Only semaphore values order work across queues.

### 6.2 Draw flow (one render pass, step by step)
1. **Pass begin.** The CS decodes the render-pass packet.
   The packet carries the attachment list and the tile grid.
   Tile grid size is framebuffer size divided by 64×64.
   The packet carries clear values and load and store ops.
   The CS allocates the bin arena.
   Section 5.4 states the arena.

   The CS programs every slice with pass state.
2. **Geometry phase.** The CS splits each draw primitive range into batches.
   The default batch is 1,024 primitives.
   The CS assigns batches round-robin to slices.
   In each slice, VF fetches and decodes attributes for its batch.
   SH-V then runs on the Xe-cores of the slice.
   SH-V processes 16 vertices per thread.

   PA then assembles, clips, and culls.
   SETUP then emits setup records.
   BIN then appends bin entries to each overlapped tile list.
   Vertex data flows from DRAM to L2 to slice.
   Shaded vertices never leave the slice.

   Setup records leave the slice only into the L2-cached arena.
3. **Phase barrier (internal).** Tile rendering starts after geometry completion.
   Geometry completion covers the whole render pass.
   The form matches the llvmpipe scene model.
   Section 8 D1 states the decision.
   Passes overlap each other.
   Slices may render tiles of pass n.

   Geometry for pass n+1 may already enter a second arena.
   Overlap needs non-conflicting attachments.
4. **Tile phase.** The tile scheduler hands tiles to slices.
   Section 6.3 states the scheduler.
   The owning slice loads or clears tile buffers per load ops.
   The slice walks the tile bin list in order.
   For each primitive, RAST evaluates edges over 4×4 stamps.
   HiZ rejects dead stamps.

   Early-z in ZS runs where eligible.
   INTERP evaluates varyings.
   SH-F threads shade fragments.
   TEX requests issue from SH-F as needed.
   Late-z runs if required.

   ROP blends results into tile color.
   Every step after the bin walk is slice-local.
   Shared traffic is TEX and SSBO gathers through L2.
   Shared traffic also includes setup-record reads.
5. **Tile end.** WB flushes dirty attachments through L2 to DRAM.
   MSAA resolve applies if configured.
   SRAM is released.
   The slice pulls the next tile.
6. **Pass end.** The last tile flush ends the pass.
   The CS collects occlusion counts.
   The CS performs pass-end barrier operations.
   Section 6.4 states those operations.
   The CS frees the arena.
   The CS continues the packet stream.


### 6.3 Tile scheduling and load balancing
- Tiles are claimed from a **global pull queue** in the CS.
  Section 8 D2 states the decision.
  A slice requests the next tile after tile completion.
  Assignment is pull assignment.
  Assignment is not push assignment or static partitioning.
  Tile cost varies by orders of magnitude.

  An empty sky tile and a dense geometry tile differ greatly.
  Static screen partitioning strands slices on heavy regions.
- The scheduler orders the queue by estimated cost.
  Bin entry count is the cost estimate.
  The scheduler issues heavy tiles first.
  Order is longest-job-first.
  At comparable cost, the scheduler prefers self-binned tiles.
  A self-binned tile is a tile that the requesting slice binned.

  The preference is soft affinity.
  Affinity never overrides cost order.
- The binning slice and the render slice are independent.
  Setup records are read through L2.
  The shared L2 gives that decoupling.

### 6.4 Synchronization — barrier semantics mechanized
Vulkan synchronization maps onto LAVA-GPU mechanisms as follows.
Unlisted synchronization costs nothing.
Packet order or tile ownership already guarantees it.

| Dependency | LAVA-GPU mechanism |
|---|---|
| Packet → packet, same queue | CS sequential decode (free) |
| Draw → draw, same render pass | Shared bin arena + phase order (free) |
| Fragment ordering within a pixel | Single tile owner + in-order bin walk + in-order backend queue (free) |
| Render pass → sampled as texture | Pass end flushes all tiles. Texture caches and L1 caches are then invalidated. The CS stalls dependent dispatch until flush-complete counters drain. |
| Shader write → shader read (later dispatch) | A CS barrier packet writes back and invalidates L1 on all cores. L2 is the ordering point. Consumer dispatch waits for the invalidate broadcast ack. |
| Workgroup-internal | SLM + in-core barrier (never leaves the core) |
| Queue → queue | The producer CS writes a semaphore value to DRAM through L2. The write is flushed. The consumer CS polls or waits on the value. Dispatch past the wait packet waits for the value. |
| Device → host | A fence packet makes the CS write the fence value through L2. The CS raises the interrupt. The host observes completion only after global visibility. |
| Host (mapped write) → device | The submit doorbell orders the write (section 6.1). No separate flush packet exists in the base model. |
| Copy engine ↔ render queue | Semaphores only. A render-target copy also needs the producing pass flush. Semaphore chain order puts the copy after the pass-end barrier. |

Cache maintenance is explicit, barrier-scoped, and CS-driven.
The contract matches the Vulkan driver contract.
The CS has the driver role on-device.

### 6.5 Compute flow
A dispatch packet carries grid dimensions and the shader bundle.
The CS assigns workgroup batches to Xe-cores across slices.
Assignment is a pull model, like tile assignment.
A core runs the workgroups of a batch.
SLM is allocated per workgroup.

Global traffic goes from L1 to L2.
Graphics sharing follows the interleave in section 8 D3.
The Xe-core is the switching agent.
The quanta differ by work kind.
A workgroup batch engages one core.

A tile engages all cores of its slice.
A core leaves fragment work only at resident tile completion.
A core takes compute batches individually at other times.
That form needs no tile in the slice of the core.
A switch never happens mid-tile.

A switch never happens mid-workgroup-batch.
Graphics state is never preempted in flight.
Compute state is never preempted in flight.

### 6.6 Copy flow
Copy packets run on the copy queue.
Copies stream from source to destination through L2.
The engine converts format and pitch.
Clears are fill operations in the same engine.
Render-pass clears are free in tile SRAM at tile load.

The common clear case never reaches the copy engine.
Resolves normally happen in WB at tile flush.
A standalone resolve packet also exists.
That packet serves images rendered elsewhere.
It reads and writes DRAM via L2.


### 6.7 Ray-tracing flow
A trace-rays dispatch is a compute-like raygen workgroup dispatch.
A trace request may come from a raygen shader.
A trace request may come from a hit or miss shader.
A trace request may come from a graphics or compute shader.
That shader form uses ray queries.

The request goes from the XVE thread to the core RTU.
The request carries the ray parameters.
The RTU traverses the acceleration structure from L2 and DRAM.
Section 4.7 states the structure.
The RTU uses its per-ray stack.

At a hit or miss decision, the RTU launches a shader.
The shader is the corresponding hit or miss shader.
The shader runs as a new thread on the same core.
The payload returns at shader completion.
Traversal and shading alternate on the same core.

No other slice is involved.
Application shader writes to shared data are the exception.
Section 6.4 then applies.

### 6.8 Readback and presentation flow
Readback is a copy-queue copy.
The copy moves a device image to a host-visible buffer.
The copy is ordered after the render fence.
The host reads the buffer after its fence wait.
Presentation in WSI is the same copy form.

The copy target is the scanout surface.
The host driver schedules the presentation copy.
GPU-side machinery is identical for both flows.

## 7. Scaling rules

`NUM_SLICES` scaling is linear by construction.
Vertex throughput scales with slice count.
Setup and binning rate scale with slice count.
Raster rate scales with slice count.
Shader throughput scales with slice count.

Sampler throughput scales with slice count.
Backend ZS and ROP rate scales with slice count.
Total tile SRAM scales with slice count.
Shared resources need manual scaling.
Unscaled shared resources become the ceiling.


| Shared resource | Default ratio to preserve | Failure mode if not scaled |
|---|---|---|
| DRAM bandwidth | ≈ 90 GB/s per slice (456 ÷ 5) | TEX gathers and WB flushes starve. Slices idle. |
| L2 size / bandwidth | ≈ 3.6 MB and one L2 port-group per slice | Setup-record reads and gathers contend. Tile decoupling degrades (section 6.3). |
| CS dispatch rate | ≥ 1 draw-batch dispatch per slice per geometry phase | Small-draw workloads become CS-bound. Indirect draws mitigate the bound. Indirect draws move loop work into CS packet fetch. |
| Bin arena bandwidth | ∝ primitive rate × avg tile overlap | The geometry phase lengthens. The fragment phase starves. |

Host driver work per submit does not scale.
That work is constant per submit.
Bigger frames amortize that work.
The section 6.2 phase barrier does not scale away.
Pass geometry fully precedes pass fragments.

That order is the price of tile ownership.
Pass overlap bounds the price.

## 8. Deviations from real Xe2, and decisions

LAVA-GPU is a Lavapipe model on the Xe2 organization.
LAVA-GPU is not a Xe2 clone.
Deviations from real Xe2 follow.
1. **Explicit binning pass.** Binning uses a DRAM bin arena.
   Xe2 tiles inside its rasterizer, invisibly.
   Tile ownership in P2 requires explicit binning.
   Section 3.3 BIN states the pass.
2. **Tile size and tile SRAM.** Tile size is fixed at llvmpipe 64×64.
   Tile SRAM holds one worst-case tile per slice.
   Xe2 internal tile geometry is undisclosed.
   Xe2 tile geometry differs from this tile geometry.
   Sections 2.2 and 4.6 state the budgets.
3. **Phase-separated execution.** Geometry and fragment execution are phase-separated.
   Separation is within one render pass.
   The form matches llvmpipe scene semantics.
   Real hardware overlaps the two phases.
   Section 6.2 states the phases.
   Decision D1 below states the scope.

4. **One streamer and one context.** The model has one Command Streamer.
   The model has one context.
   The model has no preemption and no paging.
   llvmpipe has none of these features either.
   The features are product features, not pipeline features.
   Decision D4 below states the scope.

5. **No TSU.** The model has no Thread Sorting Unit. Intel RT sorts shader dispatches in hardware.
   The sorted dispatches are hit and callable shader dispatches.
   Sort order is by shader record, in the TSU.
   The model RTU dispatches unsorted.
   The gap is recorded and open.
6. **No position-only pipeline.** Intel runs position-only vertex shaders separately.
   That pipe is a parallel POSH pipe with its own streamer.
   The pipe serves visibility preprocessing.
   The model has no such pipe.
   The D1 geometry phase is pass-level serialization.
   The phase is not a parallel position-only pipe.


Decisions D1 to D5 follow.
Each decision states scope that no other section states.
Mechanism statements stand at their home sections.
Each decision references its home section.
- **D1 — Streaming binning.** Geometry for a whole render pass completes first.
  Tile rendering starts after that completion.
  Overlap happens between passes, not within one pass.
  Section 6.2 states the mechanism.
  The streaming binning form is not in v1.
  Tile re-open and delayed flush forms are not in v1.

  A later form is a performance refinement only.
  Such a form changes no block boundary.
- **D2 — Tile assignment.** Slices claim tiles from the global pull queue.
  The scheduler issues the highest-estimated-cost unclaimed tile first.
  Bin entry count is the cost estimate.
  Soft affinity prefers a self-binned tile at comparable cost.
  Section 6.3 states the mechanism.
  Static partitioning is not in the model.

  Interleaved and regional forms are not in the model.
  Forms with work stealing are not in the model.
  Forms with no work stealing are not in the model.
- **D3 — Compute and graphics co-residency.** Interleave granularity is tile and workgroup batch.
  The Xe-core is the switching agent.
  Section 6.5 states the mechanism.
  Section 3.4 SH-C states core sharing.
  Fine-grained co-residency is not in v1.
  Dedicated compute slices are not in v1.

  No preemption state exists.
- **D4 — Preemption and multi-context.** The model has a single context.
  The model has no preemption in v1.
  One packet stream owns the device until it drains.
  Section 3.2 EXEC states the scope.
  Drain points are the future switching points.
  Drain points are render-pass phase boundaries.

  Drain points are tile boundaries.
  Drain points are workgroup-batch boundaries.
  Cooperative multi-context switching is the named v2 extension.
  That extension changes the CS only.
  That extension changes no slice and no core.

  Full preemption is not in the model.
  Thread-state save and restore forms are not in the model.
- **D5 — MSAA ceiling.** 4× MSAA is guaranteed at the worst case.
  Tile SRAM is 512 KB color and 128 KB depth per slice.
  Section 2.2 states the budgets.
  Sizing covers 4× MSAA at 4 RGBA16F attachments.
  Sizing also covers D32F_S8 depth.
  The one-tile-resident invariant holds for every legal pipeline.

  Section 4.6 states residency.
  Tile memory management keeps no fallback path.
  Section 5.5 states tile memory rules.
  A tile-split fallback is not in the model.
  A 2× MSAA cap is not in the model.

  8× MSAA is out of scope for v1.

## 9. What this spec does not cover
This spec does not cover the shader ISA.
ISA states the shader instruction set.
The ISA base is RISC-V with a custom GPU extension.
Execution is SIMT-style.
This spec does not cover exact packet encodings.

Section 4.1 states packet families only.
Top HW section 6.1 states command packet formats.
This spec does not cover physical design.
Physical design covers clocks, power, and process.
This spec does not cover performance targets.

Block boundaries are fixed here.
Data structures and flows are fixed here.
Coherence and scaling rules are fixed here.
Downstream documents take those items from this spec.
