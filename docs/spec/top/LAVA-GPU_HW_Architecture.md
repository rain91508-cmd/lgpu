# LAVA-GPU — Hardware Architecture

All statements in this file are requirements. This file specifies the
LAVA-GPU hardware only. It specifies blocks, organization, and
interfaces. It specifies physical storage. It specifies the data formats
that hardware interprets.

It specifies the fixed mechanisms of §5. It contains no software. It has
no driver, no API, no allocation policy, and no compiler.

The diagram is `diagrams/lava_gpu.svg`. A PNG form is
`diagrams/lava_gpu.png`. Hardware stands below a labeled HW/SW interface
line. The software stack stands above the line. SW-built structures
appear as DRAM content.

A thing belongs in this file under one condition. It is physical
hardware, or hardware interprets its format or state directly. Software
builds some structures that hardware consumes. Examples are command
buffers, descriptor tables, and page tables. The bin arena is another
example.

This file specifies only the hardware-visible format of such structures.
Construction, allocation, and lifecycle policy stand in Top SW. The
combined functional record stands in Top Base. That record holds the
Lavapipe block mapping and data management. It holds data flow and the
fixed mechanisms.

This file is the hardware projection of that record.

Classes S, A, and C are partition classes. Block codes are partition
codes. Parameters in `CAPS` are configuration constants. Section 7 gives
the parameters.

---

## 1. Top-level organization

```
        host interface (PCIe, doorbell, IRQ)
                    │
   ┌────────────────▼─────────────────────────────────────┐
   │ COMMAND STREAMER            TILE SCHEDULER           │
   │ packet fetch/decode/state   pull queue, cost-ordered │
   │ dispatch, barrier engine,   (inside CS)              │
   │ fence/semaphore unit                                 │
   └───────┬──────────────────────────────┬───────────────┘
           │ dispatch                     │ copy queue
   ┌───────▼──────────────────────┐  ┌────▼─────────────┐
   │ MMU / TLB                    │  │ COPY ENGINE      │
   │ (all device-side accesses)   │  │ stream + convert │
   └───────┬──────────────────────┘  └────┬─────────────┘
           │                              │
   ┌───────▼──────────────────────────────▼───────────────┐
   │ SHARED L2 — point of coherence                       │
   └──┬────────┬────────┬────────┬────────┬───────────────┘
      ▼        ▼        ▼        ▼        ▼
   SLICE 0  SLICE 1  SLICE 2  SLICE 3  SLICE 4      × NUM_SLICES
   ┌─────────────────────────────────────────────┐
   │ Geometry Front-End                          │
   │ Rasterizer (binning + coverage + interp)    │
   │ Xe-cores ×4 (XVE, samplers, RTU, XMX, SLM)  │
   │ Render Backends                             │
   │ Tile SRAM (color 512 KB + depth 128 KB)     │
   └─────────────────────────────────────────────┘
           │
   ┌───────▼──────────────────────┐
   │ Memory controllers → GDDR6   │
   └──────────────────────────────┘
```

Everything inside a slice replicates with `NUM_SLICES`. The Command
Streamer exists once. The tile scheduler, copy engine, and MMU exist
once. L2 and the memory controllers exist once. The host interface is a
boundary, not a block.

Hardware exposes doorbell registers and DMA access to device DRAM. It
exposes a completion interrupt. Nothing above that line is hardware.

## 2. Control hardware

### 2.1 Command Streamer (CS) [EXEC · C-class function, in hardware]

- **Function:** The CS fetches command packets from device memory. Fetch
  goes through the MMU. Packet format stands in §6.1. The CS decodes
  packets in sequence. It writes state registers in target slices and
  the copy engine.

  It issues dispatches. Draw batches go to slices. Workgroup batches go
  to Xe-cores. Copy jobs go to the copy engine. It executes barrier
  operations from §5.3.

  It waits on semaphore and fence values in memory. It signals semaphore
  and fence values. It collects query results. It raises the completion
  interrupt.
- **Interfaces:** Inputs are the packet stream in DRAM, the doorbell,
  and semaphore memory locations. Outputs are state writes and dispatch
  tokens. They go to slices and the copy engine. Outputs also include
  fence writes and IRQ.
- **Internal state:** The CS holds one packet fetch pointer for each
  queue. The queues are render/compute and copy. It holds a shadow of
  current pipeline state. State packets are therefore deltas. It holds
  dispatch counters for completion tracking.
- **Fixed scope:** Exactly one context exists. Exactly one
  render/compute queue exists. No preemption mechanism exists. A context
  switch is a full drain. Future switching points are the drain points
  of §5.1 and §5.4.

  Those points are phase, tile, and batch boundaries. Hardware makes no
  other provision.

### 2.2 Tile Scheduler (inside the CS) [part of EXEC/BIN · A]

- **Function:** The scheduler owns the tile work queue of the current
  render pass. It accepts tile work items from binning. An item holds a
  tile coordinate and a bin-list pointer. It also holds a cost estimate.
  The scheduler issues tiles to slices on request.

  Issue is by pull. The highest estimated cost goes first. Soft affinity
  applies at comparable costs. Affinity favours tiles from the
  requesting slice.
- **Interfaces:** Inputs are tile registrations from slice BIN units.
  Inputs also include tile-free requests from slices. Outputs are tile
  assignments.
- **State:** The scheduler holds a per-pass tile table. The table has at
  most one entry for each framebuffer tile. An entry holds coordinate,
  bin-list head, and cost. It holds a state of unissued, issued, or
  done.

### 2.3 Copy Engine [DMA · A]

- **Function:** The engine executes copy jobs from its own queue. Jobs
  are buffer to buffer and buffer to image. Image jobs include pitch and
  layout conversion. They include format conversion. Jobs also include
  image fills.

  Standalone MSAA resolves are jobs. All traffic streams through L2.
- **Interfaces:** Inputs are copy packets from the engine queue. The CS
  programs some packets. Other packets arrive by direct submission.
  Outputs are L2 read and write streams. Outputs also include completion
  events to the CS.
- **State:** The engine holds a queue fetch pointer. It holds current
  job registers. It has no access to tile SRAM. A resolve of a new image
  needs flushed tiles first. The CS enforces that order with §5.3
  barriers.

  The order is not an engine feature.

### 2.4 MMU / TLB [part of MEM · A]

- **Function:** The MMU translates every device-side access. It
  translates device VA to DRAM PA. Requesters are CS fetch, VF, shader
  load/store, TEX, copy engine, RTU, and WB. It walks page tables in
  DRAM. Table format stands in §6.4.

  A shared TLB stands in front of L2. Per-slice mini-TLBs complete the
  hierarchy. Page sizes are 4 KB, 64 KB, and 2 MB.
- **Interfaces:** Inputs are VA requests from all requesters. The
  page-table base register is an input. The CS writes it on state
  packets. Outputs are PA requests to L2. Outputs also include fault
  interrupts to the CS and host.
- **State:** State is TLB contents only. The MMU walks tables. It does
  not build, allocate, or free tables. Software owns those functions.
  Top SW specifies them.

## 3. Slice hardware (replicated × NUM_SLICES)

### 3.1 Geometry Front-End [VF · TG · PA · SETUP · A]

Sub-blocks stand in stream order.

- **Vertex fetch unit (VF):** VF reads index and vertex buffers through
  L2. It decodes packed and interleaved attribute formats to FP32.
  Formats include normalized integer and half float. It emits vertex
  batches of `XVE_SIMD`, which is 16. A post-shader vertex cache follows
  VF.

  The cache is a small CAM with vertex index keys. It absorbs
  indexed-draw reuse. Reuse hits do not dispatch to a core again.
- **Tessellator (TG):** TG is a dedicated fixed subdivision generator.
  It stands between hull and domain shader execution. Its datapath is
  integer FXP 15.16. It has a factor front-end. It has reciprocal-LUT
  point placement.

  It has a ring stitch sequencer. It has no FP. Input is 24 B of factors
  for each patch. Domain points stream to TES warp formation. Indices go
  toward PA.
- **TG rate width:** Rate width is a parameter. Values are 1, 2, and 4
  points each cycle. The default is 2. Placement lanes replicate with
  width. The stitch sequencer issues 2×width triangles each cycle.

  Issue order is ring order. Stitch issue trails placement. Points and
  indices emit in beats. Beats slice the scalar stream in sequence. The
  stream is bit-identical at every width.
- **TG exactness contract:** TG is a bit-exact transcription of the
  Microsoft FXP reference generator. Its point stream is identical to
  the host oracle stream. Its index stream is identical to the host
  oracle stream. No clean-room subdivision form exists.
- **TG state and buffers:** State is under 1 KB for each slice.
  Worst-case buffers stream. They never materialize. At level 64, the
  worst case is 4,225 points. It is also 24,576 indices.
- **TG index carriage:** Indices stream through a staging FIFO. The FIFO
  holds 64 indices, which is 128 B. It absorbs bursts only. Indices then
  enter a per-draw L2 index arena. Arena append is append-only.

  Append is monotonic inside the draw. Arena writes are no-allocate and
  evict-first. They never go through the texture cache. They never go
  through slice caches. The stream is write-once and read-once.

  It is sequential, with no reuse.
- **TG arena sizing:** Arena size comes from factor-derived index-count
  sums. Reservation happens before the draw. Each patch append offset is
  computable ahead. The offset is the base plus the sum of prior counts.
- **Primitive assembly / clip / cull (PA):** PA assembles primitives
  from the post-shader stream. For tessellated draws, PA reads the index
  arena in sequence. It prefetches on the computable append addresses.
  It reads each index once and drops it. PA does frustum and guardband
  clipping.

  Vertex splitting applies. PA culls back faces and small primitives. It
  does the viewport transform. BIN work stays global at PA, SETUP, and
  BIN. The tile flow is the existing tile flow.
- **Setup unit (SETUP):** SETUP works on each surviving primitive. It
  computes edge equations and the depth plane. It computes per-varying
  interpolation coefficients. Coefficients are a0, dadx, and dady. It
  computes the 1/w plane.

  It emits one setup record to the arena write port. Record format
  stands in §6.3. It computes the tile bounding box of the primitive for
  BIN.
- **SETUP bandwidth:** Bandwidth is the parameter
  `LGPU_SETUP_PRIMS_PER_CYCLE`. The unit is primitives each cycle. The
  default is 1, with one unit for each slice. TG width couples to SETUP
  bandwidth. TG produces about 2 primitives for each generated point.

  The coupling rule is width at least ceil(SETUP/2). The rule keeps TG
  clear of the geometry bottleneck. It applies if SETUP widens past 1
  primitive each cycle. Width 2 covers SETUP 2. Width 4 covers SETUP 4.
- **BIN unit (write side):** BIN appends one bin entry for each
  overlapped tile. The entry is 32 bits. Format stands in §6.3. Entries
  go to the bin list of that tile in the arena. BIN registers completed
  tiles with the Tile Scheduler.
- **Interfaces:** Inputs are draw-batch tokens and state from the CS.
  Vertex data arrives through L2. Outputs are setup records and bin
  entries. They go to DRAM through L2. Outputs also include tile
  registrations to the scheduler.
- **Stream discipline:** Internal flow uses sequential FIFOs between
  sub-blocks. Indexed vertex gather is random-access traffic. Arena
  appends are random-access traffic. No other random-access traffic
  exists inside the front-end. One setup unit stands in each slice.

  Setup throughput scales with `NUM_SLICES`. It is the known
  primitive-rate ceiling.

### 3.2 Rasterizer [BIN read · RAST · INTERP · A]

- **Function:** The rasterizer works on the assigned tile of its slice.
  It walks the bin list of the tile in order. For each primitive, it
  evaluates edge equations over 4×4 stamps. One stamp is one physical
  SIMD16 fragment vector. A fragment warp pairs two stamps of one
  primitive.

  ISA section 5.4 gives the stamp rule. The rasterizer consults HiZ
  summaries. It rejects dead stamps before dispatch. It generates
  fragment quads with coverage masks. It evaluates interpolants for each
  fragment.

  The form is a0 + dadx·x + dady·y. Evaluation is perspective-corrected.
  It evaluates screen-space derivatives. It dispatches fragment threads
  to the Xe-cores of the slice. It handles point and line rasterization.

  It handles the full-tile fast path.
- **Interfaces:** Inputs are the tile assignment from the scheduler. Bin
  lists and setup records arrive through L2. The tile depth summary
  comes from the backends. Outputs are fragment thread dispatches to
  Xe-cores. Outputs also include early-z requests to the backends.
- **State:** State is the current tile coordinate. It includes the
  bin-walk pointer. It includes per-primitive coefficient registers. The
  rasterizer writes no DRAM. Its reads are arena streams through L2.

### 3.3 Xe-core (× CORES_PER_SLICE per slice)

- **Vector engines (XVE ×8) [SH · S]:** Each XVE has a SIMD16 native
  datapath. The datapath covers FP32 and INT. Each XVE has 8 hardware
  threads. Each thread has a register file. XVEs execute all shader
  stages.

  Stages are vertex, tessellation, geometry, mesh, fragment, compute,
  and RT. The stage is a property of the dispatch. It is not a property
  of the engine. Divergence uses the execution mask. A 4×4 fragment
  stamp occupies exactly one thread.
- **Load/store path:** Shader memory operations leave the XVE as
  messages. They use the send port to the LSU of the core. The path is
  L1, then shared L2. L1 is per core and non-coherent. L1 writes through
  to L2.

  Scatter and gather are native.
- **Shared local memory (SLM):** SLM is `SLM_PER_CORE` SRAM for compute
  workgroups. Workgroup barriers resolve inside the core.
- **Samplers (× SAMPLERS_PER_CORE) [TEX · A]:** Samplers do address
  generation. They compute LOD from derivatives. They select mips and
  filter. Filter range is point to anisotropic. They do BC
  decompression and sRGB expansion.

  They do format conversion. The per-core texture cache feeds the
  samplers. Its size is `TEXCACHE_PER_CORE`. Results return to threads
  out of order. A thread stalls only on consumption.
- **Ray Tracing Unit (×1 per core) [RT · A]:** The RTU does traversal
  over the acceleration structure. The format is the Lavapipe format of
  §6.6. Data comes directly from DRAM through L2. The RTU does ray/box
  intersection. It does ray/triangle intersection.

  It is the fixed-function form of Lavapipe NIR traversal. Its triangle
  test is watertight. Each ray has a traversal stack in core-local
  storage. A hit or miss decision requests shader-thread launches on the
  XVEs.
- **Matrix engines (XMX ×8) [auxiliary · S]:** XMX units are dense
  matrix units. Shader code can reach them. They have no pipeline role
  in the base model.
- **Interfaces:** Inputs are thread dispatches. Geometry dispatches come
  from §3.1 through the front-end. Fragment dispatches come from §3.2.
  Compute and raygen dispatches come from the CS. Sampler and memory
  messages leave through the send port.

  Outputs are fragment results to backend queues. Outputs also include
  memory traffic to L2. Trace requests go to the RTU.

### 3.4 Render Backends [ZS · ROP · WB · A]

- **Function:** Backends do per-fragment depth and stencil tests. They
  update the tile depth buffer. All compare ops and stencil ops apply.
  The early-z path tests before fragment dispatch. The test stands in
  the rasterizer/backend path.

  It applies to bundles with an early-z-eligible mark. The mark is a
  flag in pipeline state. Software decides eligibility. Backends do
  blending, with dual-source blending included. They do logic ops and
  write masks.

  They do per-format conversion against tile color buffers. They
  maintain the tile HiZ summary.
- **Writeback (WB):** WB streams dirty tile buffers through L2 to DRAM.
  It acts on tile completion or eviction. MSAA resolve applies in the
  stream. Lossless compression applies in the L2-to-DRAM path.
- **Interfaces:** Inputs are fragment results and coverage from
  Xe-cores. Early-z queries come from the rasterizer. Tile load and
  flush commands come from the CS/scheduler path. Outputs are flushed
  tile data through L2. Flush-complete events go to the CS.

  HiZ summaries go to the rasterizer.
- **Order hardware:** Fragment results for a tile enter per-tile
  in-order queues. Single-tile ownership from §5.2 applies with the
  queues. Together they give per-pixel API ordering. No cross-slice
  ordering hardware exists.

### 3.5 Tile SRAM [physical storage]

- **Contents:** One resident tile stands in each slice. Color buffers
  use `TILE_COLOR_SRAM`, which is 512 KB. The depth/stencil buffer uses
  `TILE_DEPTH_SRAM`, which is 128 KB. Contents also include the HiZ
  summary. Residency metadata holds tile coordinate and pass id.

  It holds per-attachment dirty masks.
- **Sizing rule:** The budgets hold the worst legal tile. That tile is
  64×64 with 4× MSAA. It has 4 RGBA16F attachments. It has D32F_S8
  depth. Residency allocation is static.

  It cannot fail. No spill path exists in hardware. No split or fallback
  path exists.
- **Access:** Only the rasterizer and backends of the owning slice touch
  tile SRAM. Tile SRAM is not addressable. It is not coherent. It is
  invisible to every other block. WB writes its contents through L2 at
  flush.

## 4. Memory-system hardware

### 4.1 Shared L2 [coherence point]

- **Function:** L2 is the single shared cache. It serves all slices, the
  CS, and the copy engine. It is the point of coherence. Data at L2 is
  visible to all requesters, in order. Host accesses through the PCIe
  BAR pass through L2.

  `L2_SIZE` is 18 MB by default.
- **Coherence machinery:** L2 itself is always coherent. Other caches
  are non-coherent. They are per-core L1, texture caches, and geometry
  mini-caches. Explicit CS barrier operations restore their coherence.
  Section 5.3 gives the operations.

  Barriers broadcast invalidate and writeback commands. Commands name
  cache sets. The CS waits on completion acknowledgments.
- **Compression:** Lossless render-target and depth compression applies
  in the L2-to-DRAM path. Metadata stands in a side region of DRAM.
  Compression is transparent to all requesters.

### 4.2 Memory controllers and DRAM

`DRAM` is 192-bit GDDR6. Bandwidth is 456 GB/s at defaults. Controllers
are conventional. The architectural requirement is the scaling ratio of
§7. The ratio is about 90 GB/s for each slice.

No controller feature is a requirement.

## 5. Hardware mechanisms

### 5.1 Phase sequencing

The CS sequences two phases inside a render pass. It issues draw batches
for geometry. It accepts tile registrations. The Tile Scheduler issues
no tile of the pass at that time. Issue waits for the geometry phase
complete signal of the pass.

Tile rendering then proceeds.

Passes can overlap. Geometry for pass n+1 can dispatch during pass n
tile rendering. Attachment conflicts limit the overlap. The CS tracks
those conflicts. No hardware path renders a tile during binning of its
pass.

### 5.2 Tile ownership

The scheduler assigns a tile to exactly one slice at a time. Only that
slice rasterizer reads its bin list. Only its backends modify its SRAM.
Ownership ends at flush-complete. No inter-slice communication exists on
the fragment path.

### 5.3 Barriers (coherence + ordering)

Barrier packets carry a scope and an operation set. The CS executes them
as combinations of three forms. One form stalls dispatch until named
completion counters drain. Counters cover tile flushes, dispatches, and
copy jobs. One form broadcasts cache writeback and invalidate.

Targets are L1, texture, and mini-cache sets. The CS collects
acknowledgments. One form does semaphore and fence memory operations.

Execution dependencies inside a queue are free. Sequential decode gives
that property. Per-pixel ordering is free under §3.4. Every other
ordering costs its barrier packet. The packet names the ordering.

This mechanism is the complete coherence mechanism of the machine.

### 5.4 Compute/graphics interleave

The CS assigns work in two quanta. Graphics quanta are tiles to slices.
Compute quanta are workgroup batches to Xe-cores. A core in the resident
tile of its slice gets no compute offer. Tile completion frees the cores
of the slice.

They are then individually available for batches. Availability ends when
the slice takes another tile. No state saves or restores at a switch.
Switches occur only at tile-complete events. They also occur at
batch-complete events.

### 5.5 Early-z eligibility

A per-pipeline hardware flag enables the early-z path of §3.4. The flag
stands in the state packet. Hardware trusts the flag. Software
determines shader eligibility for the path. Top SW section 4 gives the
conditions.

## 6. Hardware-visible formats (the HW/SW contract surface)

Hardware fixes these formats. Software builds all of them. Hardware
interprets all of them. Construction and policy stand in Top SW.

### 6.1 Command packets

The fixed header is `{opcode:16, length:16}`. A payload follows the
header. Packets stand in device memory.

State packets bind a pipeline. They carry shader binary addresses and a
backend state template. They carry the early-z flag. They carry vertex
input and viewport/scissor state. They carry a descriptor table pointer
and push constants.

They carry blend, depth, and stencil state. Render-pass begin and end
are state packets. They carry an attachment list and a tile grid. They
carry clear values.

Action packets are draw and draw-indirect. They are dispatch,
trace-rays, and copy-queue submission. Sync packets are barrier,
semaphore wait, and semaphore signal. A barrier carries scope and an op
set. Semaphore packets carry an address and a value.

Sync packets also include fence signal. They include query begin, query
end, and timestamp.

### 6.2 Descriptor entries

Tables stand in device memory. Shaders and the CS index the tables. A
buffer entry is `{VA, size}`. An image entry is `{VA, format, dims, mip offsets, tiling}`. A sampler entry is 16 B of filter, wrap, and LOD
state.

Samplers consume it directly.

Hardware checks a handle one time. The check is at handle
resolution. The handle must lie fully inside its table.
Top Formats section 10 gives that check.

Hardware does no per-access bounds checking on descriptor
data. Buffer and image data access has no range check.
The only checking on data access is in the shader binary
itself.

### 6.3 Setup records and bin entries (arena formats)

The arena is a DRAM region. Render-pass state gives its address and size
to hardware. Internal allocation is software policy. Top SW gives that
policy. Hardware fixes the formats inside the arena.

- **Setup record:** SETUP writes the record. RAST and INTERP read it.
  The header holds primitive type and tile bounding box. It holds draw
  and primitive ids. It holds viewport and interpolation modes.

  The record holds 3 edge equations. It holds the depth plane. It holds
  per-varying coefficients a0, dadx, and dady. It holds 1/w plane
  coefficients.
- **Bin entry:** BIN writes the entry. RAST reads it. The entry is 32
  bits. It holds a setup-record arena offset. It holds a 2-bit class
  tag.

  Classes are normal, full-tile-cover, and point-line. Per-tile bin
  lists are chunked arrays. Chunks are 4 KB and chained. A header stands
  on each list. The rasterizer walks the header.

### 6.4 Page tables

Tables in DRAM have two levels. Extension to three levels is possible.
Entries carry PA, page size, and access permissions. The MMU walker of
§2.4 is the only hardware reader. Table format is hardware.

Table contents are software.

### 6.5 Image memory layout

Device images use a tiled layout. Order is Morton order inside
64×64-element blocks. Address generators implement the layout. They
stand in TEX, WB, and the copy engine. The three must agree.

The layout is therefore hardware. Linear layout is supported for
host-visible images. Mip levels are sub-regions. Offsets come from the
image descriptor of §6.2.

### 6.6 BVH node format (the Lavapipe BVH, frozen)

An acceleration-structure buffer has a header. Nodes follow the header.
The header holds bounds and sizes. It holds instance count and
leaf-nodes offset. Node references are 32-bit values.

A reference is an offset with a type tag.

A box node is 56 B. It holds both child fp32 AABBs inline. It holds 2
child offsets. One fetch tests both children. A triangle node is 48 B.

It holds fp32 vertex coordinates inline. It holds primitive id and
geometry id. It holds flags. It holds no bounds. The parent box carries
the bounds.

An AABB node is 32 B. It serves procedural geometry. An instance node is
120 B. It holds a BLAS address. It holds custom index and visibility
mask.

It holds SBT offset and flags. It holds both transform matrices.
Transforms are object-to-world and world-to-object. It holds instance
id. Build and encode are software.

Top SW section 4.1 gives them. The RTU of §3.3 is the only hardware
reader.

## 7. Physical parameters (defaults)

| Parameter | Default | Note |
|---|---|---|
| `NUM_SLICES` | 5 | Xe2 base organization |
| `CORES_PER_SLICE` | 4 | Xe2 base |
| `XVE_PER_CORE` / `XVE_SIMD` / `THREADS_PER_XVE` | 8 / 16 / 8 | Xe2 base |
| `SAMPLERS_PER_CORE` / `TEXCACHE_PER_CORE` | 8 / 32 KB | Xe2 base |
| `SLM_PER_CORE` | 256 KB | Xe2 unified L1/SLM for each core |
| `TILE_W × TILE_H` | 64 × 64 | llvmpipe tile |
| `TILE_COLOR_SRAM` | **512 KB / slice** | fixed budget, §3.5 |
| `TILE_DEPTH_SRAM` | **128 KB / slice** | fixed budget, §3.5 |
| `L2_SIZE` | 18 MB | Xe2 base |
| `DRAM` | 192-bit GDDR6, 456 GB/s | Xe2 base |
| DRAM bandwidth for each slice | about 90 GB/s | scale rule, Top Base section 7 |
| L2 for each slice | about 3.6 MB | scale rule, Top Base section 7 |
| Queues / contexts | 2 queues / **1 context** | fixed scope, §2.1 |
| Tile assignment | **pull, cost-ordered** | §2.2 |
| Pass phasing | **geometry phase, then tile phase** | §5.1 |
| Compute interleave | **tile and workgroup-batch quanta** | §5.4 |

Derived totals at defaults are 20 Xe-cores and 160 XVEs. Totals include
2,560 FP32 lanes and 160 samplers. They include 20 RTUs. Tile SRAM is
640 KB for each slice. Chip-wide tile SRAM is 3.2 MB.

## 8. Explicitly not hardware

The Vulkan API and object model are not hardware. Command construction
is not hardware. Shader compilation is not hardware. Early-z eligibility
analysis is not hardware. Memory allocation and residency are not
hardware.

Page-table management is not hardware. Bin-arena allocation and sizing
policy are not hardware. Arena formats stand in §6.3. Descriptor table
construction is not hardware. Pipeline caching is not hardware.

Host-side submission and fences are not hardware. Presentation and WSI
are not hardware.

Top SW specifies all of those items. It also holds the per-block HW/SW
seam table. The table covers all 22 Lavapipe function blocks.
