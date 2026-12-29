# LAVA-GPU — Hardware Architecture

**Scope: silicon only.** This document specifies the LAVA-GPU hardware:
its blocks, organization, interfaces, physical storage, the data formats
the hardware itself interprets, and the mechanisms fixed by the D1–D5
rulings. It contains no software: no driver, no API, no allocation
policy, no compiler.

**Diagram:** `diagrams/lava_gpu.svg` / `diagrams/lava_gpu.png` — the
hardware below a labeled HW/SW interface line, the software stack
above it, and the SW-built structures shown as DRAM content.

**Boundary rule.** A thing belongs to this document if and only if it is
physical hardware, or a format/state that hardware directly interprets.
Things that are *built* by software — even when hardware consumes their
format (command buffers, descriptor tables, page tables, the bin arena)
— are specified here only in their **hardware-visible format**; their
construction, allocation, and lifecycle policy belong to the software
architecture (`LAVA-GPU_SW_Architecture_and_Mapping.md`). The combined
functional record (Lavapipe block mapping, data management, data flow,
rulings) remains `Base_Model_Spec_LAVA-GPU.md`; this document is its
hardware projection.

Conventions: classes **S/A/C** and block codes are the partition
report's. Parameters in `CAPS` are configuration constants (§7).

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

Replication rule: everything inside a slice replicates with
`NUM_SLICES`. The Command Streamer, tile scheduler, copy engine, MMU,
L2, and memory controllers exist once. The host interface is a boundary,
not a block: the hardware exposes doorbell registers, DMA access to
device DRAM, and a completion interrupt — nothing above that line is
hardware.

## 2. Control hardware

### 2.1 Command Streamer (CS) [EXEC · C-class function, in hardware]
- **Function:** fetch command packets (§6.1) from device memory through
  the MMU; decode sequentially; write state registers in target slices
  and the copy engine; issue dispatches (draw batches to slices,
  workgroup batches to Xe-cores, copy jobs to the copy engine); execute
  barrier operations (§5.3); wait on and signal semaphore/fence values
  in memory; collect query results; raise the completion interrupt.
- **Interfaces:** in — packet stream (DRAM), doorbell, semaphore memory
  locations; out — state writes + dispatch tokens to slices/copy
  engine, fence writes, IRQ.
- **Internal state:** packet fetch pointer per queue (2 queues: render/
  compute, copy), current pipeline state shadow (so state packets are
  deltas), dispatch counters for completion tracking.
- **Fixed scope (ruled, D4):** exactly one context and one render/
  compute queue; no preemption mechanism; a context switch is a full
  drain. The designated future switching points are the drain points of
  §5.1/§5.4 (phase, tile, batch boundaries) — no other provision is
  made in hardware.

### 2.2 Tile Scheduler (inside the CS) [part of EXEC/BIN · A]
- **Function:** own the tile work queue for the current render pass:
  accept tile work items (tile coordinate + bin-list pointer + cost
  estimate) as binning produces them; issue tiles to slices on request
  (pull), highest estimated cost first, with soft affinity for the
  requesting slice's own binned tiles when costs are comparable
  (ruled, D2).
- **Interfaces:** in — tile registrations from slices' binning units,
  tile-free requests from slices; out — tile assignments.
- **State:** per-pass tile table (≤ tiles per framebuffer), each entry:
  coordinate, bin-list head, cost, state (unissued / issued / done).

### 2.3 Copy Engine [DMA · A]
- **Function:** execute copy jobs from its own queue: buffer↔buffer,
  buffer↔image (pitch/layout conversion, format conversion),
  image fills, standalone MSAA resolves. All traffic streams through
  L2.
- **Interfaces:** in — copy packets (from its queue, programmed by the
  CS or submitted directly); out — L2 read/write streams, completion
  events to the CS.
- **State:** queue fetch pointer, current job registers. The engine has
  no access to tile SRAM; resolving a just-rendered image requires the
  producing tiles to have been flushed (an ordering the CS enforces via
  §5.3 barriers, not an engine feature).

### 2.4 MMU / TLB [part of MEM · A]
- **Function:** translate every device-side access (CS fetch, VF,
  shader load/store, TEX, copy engine, RTU, WB) from device VA to DRAM
  PA, walking page tables in DRAM (format §6.4); TLB hierarchy: shared
  TLB in front of L2 plus per-slice mini-TLBs. Page sizes 4 KB /
  64 KB / 2 MB.
- **Interfaces:** in — VA requests from all requesters, page-table base
  register (written by the CS on state packets); out — PA requests to
  L2, fault interrupts to the CS/host.
- **State:** TLB contents only. The MMU *walks* tables; it does not
  build, allocate, or free them (software, see SW doc).

## 3. Slice hardware (replicated × NUM_SLICES)

### 3.1 Geometry Front-End [VF · TG · PA · SETUP · A]
Sub-blocks, in stream order:
- **Vertex fetch unit (VF):** reads index/vertex buffers via L2;
  decodes packed/interleaved attribute formats (normalized integer,
  half float, etc.) to FP32; emits vertex batches of `XVE_SIMD` (16).
  Post-shader **vertex cache**: small CAM keyed by vertex index,
  absorbs indexed-draw reuse before re-dispatching to a core.
- **Tessellator (TG):** dedicated fixed subdivision
  generator between hull and domain shader execution (ADR-0016,
  Q8.1 ruled (a)): integer FXP 15.16 datapath (factor front-end,
  reciprocal-LUT point placement, ring stitch sequencer; no FP),
  24 B of factors per patch in, domain points streamed to TES
  warp formation and indices toward PA. Rate width is
  parameterizable 1/2/4 points/cycle, default 2 (ADR-0018,
  Q8.4 ruled (b) wider, against the scalar recommendation):
  width replicated placement lanes, stitch sequencer issuing
  2*width triangles/cycle in ring order trailing placement,
  points/indices emitting in beats that slice the scalar
  stream consecutively (bit-identical at every width).
  Exactness contract (ADR-0019, Q8.5 ruled (a)): bit-exact
  transcription of the Microsoft FXP reference generator —
  identical point/index streams vs the host oracle; clean-
  room subdivision rejected. Sub-KB
  state per slice; worst-case buffers (4,225 points + 24,576
  indices at level 64) stream, never materialize. Index
  carriage is Q8.2 ruled (a) (ADR-0017): indices stream out
  through a small staging FIFO (64 indices = 128 B, burst
  absorption only) into a per-draw **L2 index arena**,
  append-only and monotonic within the draw, writes
  no-allocate/evict-first and never through the texture or
  slice caches — the stream is write-once/read-once
  sequential with no reuse. The arena is sized/reserved from
  the factor-derived index-count sums before the draw, so
  each patch's append offset (base + sum of prior counts) is
  computable ahead.
- **Primitive assembly / clip / cull (PA):** assembles primitives from
  the post-shader stream; for tessellated draws it reads the
  index arena sequentially with prefetch on the computable
  append addresses, read-once and drop (ADR-0017); frustum +
  guardband clipping with vertex splitting; back-face and
  small-primitive culling; viewport transform. Binning stays
  global at PA/SETUP/BIN as in the existing tile flow.
- **Setup unit (SETUP):** per surviving primitive, computes edge
  equations, depth plane, and per-varying interpolation coefficients
  (a0, dadx, dady, 1/w plane); emits one **setup record** (§6.3) to the
  arena write port; computes the primitive's tile bounding box for BIN.
  Bandwidth is the parameter `LGPU_SETUP_PRIMS_PER_CYCLE`
  primitives/cycle (default 1, one unit per slice), coupled to
  TG width (ADR-0018): TG produces ~2 primitives per generated
  point, so TG width >= ceil(SETUP/2) keeps TG from
  bottlenecking geometry if SETUP widens past 1 primitive/cycle
  (width 2 covers SETUP 2, width 4 covers SETUP 4).
- **Binning unit (BIN, write side):** appends one 32-bit bin entry
  (§6.3) per overlapped tile to that tile's bin list in the arena;
  registers completed tiles with the Tile Scheduler.
- **Interfaces:** in — draw-batch tokens + state from the CS, vertex
  data via L2; out — setup records + bin entries to DRAM via L2, tile
  registrations to the scheduler.
- **Stream discipline:** all internal flow is sequential FIFOs between
  sub-blocks; the only random-access traffic is indexed vertex gather
  and arena appends. One setup unit per slice: setup throughput scales
  with `NUM_SLICES` and is the known primitive-rate ceiling.

### 3.2 Rasterizer [BIN read · RAST · INTERP · A]
- **Function:** for the slice's currently assigned tile: walk the
  tile's bin list in order; per primitive, evaluate edge equations over
  4×4 stamps (one stamp = one physical SIMD16 fragment vector; a
  fragment warp pairs two stamps of one primitive — ISA spec §5.4); consult HiZ
  summaries to reject dead stamps before dispatch; generate fragment
  quads with coverage masks; evaluate interpolants per fragment
  (a0 + dadx·x + dady·y, perspective-corrected) and screen-space
  derivatives; dispatch fragment threads to the slice's Xe-cores.
  Handles point/line rasterization and the full-tile fast path.
- **Interfaces:** in — tile assignment (scheduler), bin lists + setup
  records (via L2), tile depth summary (backends); out — fragment
  thread dispatches to Xe-cores, early-z requests to the backends.
- **State:** current tile coordinate, bin-walk pointer, per-primitive
  coefficient registers. No DRAM writes; reads are arena streams via L2.

### 3.3 Xe-core (× CORES_PER_SLICE per slice)
- **Vector engines (XVE ×8) [SH · S]:** SIMD16 native datapath (FP32/
  INT), 8 hardware threads per XVE, per-thread register file; executes
  all shader stages (vertex, tessellation, geometry, mesh, fragment,
  compute, RT shaders) — the stage is a property of the dispatch, not
  of the engine. Divergence by predication. A 4×4 fragment stamp
  occupies exactly one thread.
- **Load/store path:** shader memory operations leave the XVE as
  messages via the **send port** to the core's LSU: L1 (per core,
  non-coherent, write-through to L2) → shared L2. Scatter/gather native.
- **Shared local memory (SLM):** `SLM_PER_CORE` SRAM for compute
  workgroups; workgroup barriers are resolved inside the core.
- **Samplers (× SAMPLERS_PER_CORE) [TEX · A]:** address generation,
  LOD from derivatives, mip selection, filtering (point→anisotropic),
  BC decompression, sRGB expansion, format conversion; fed by the
  per-core texture cache (`TEXCACHE_PER_CORE`); results return to
  threads **out of order** — a thread stalls only on consumption.
- **Ray Tracing Unit (×1 per core) [RT · A]:** BVH traversal over the
  Lavapipe BVH format (§6.6, consumed directly from DRAM via L2) and
  ray/box + ray/triangle intersection — the fixed-function form of
  Lavapipe's NIR traversal, including its watertight triangle test;
  per-ray traversal stack in core-local storage; on a hit/miss
  decision it requests shader-thread launches on the XVEs.
- **Matrix engines (XMX ×8) [auxiliary · S]:** dense matrix units
  reachable from shader code; no pipeline role in the base model.
- **Interfaces:** in — thread dispatches (geometry from §3.1 via the
  front-end, fragment from §3.2, compute/raygen from the CS), sampler
  and memory messages out via send port; out — fragment results to the
  backends' queues, memory traffic to L2, trace requests to the RTU.

### 3.4 Render Backends [ZS · ROP · WB · A]
- **Function:** per-fragment depth/stencil test and update against the
  tile depth buffer (all compare ops, stencil ops); **early-z** path —
  test in the rasterizer/backend path before fragment dispatch for
  shader bundles marked early-z-eligible in their state (a hardware-
  visible flag in the pipeline state packet; who decides eligibility is
  software); blending (incl. dual-source), logic ops, write masks,
  per-format conversion against the tile color buffers; maintenance of
  the tile HiZ summary; **writeback (WB):** on tile completion or
  eviction, stream dirty tile buffers through L2 to DRAM with MSAA
  resolve and lossless compression applied in the L2↔DRAM path.
- **Interfaces:** in — fragment results + coverage from Xe-cores,
  early-z queries from the rasterizer, tile load/flush commands from
  the CS/scheduler path; out — flushed tile data via L2, flush-complete
  events to the CS, HiZ summaries to the rasterizer.
- **Ordering hardware:** fragment results for a tile enter the backends
  through per-tile in-order queues; combined with single-tile ownership
  (§5.2) this is the entire mechanism behind per-pixel API ordering —
  there is no cross-slice ordering hardware.

### 3.5 Tile SRAM [physical storage]
- **Contents:** one resident tile per slice: color buffers
  (`TILE_COLOR_SRAM` = 512 KB), depth/stencil buffer
  (`TILE_DEPTH_SRAM` = 128 KB), HiZ summary, residency metadata (tile
  coordinate, pass id, per-attachment dirty masks).
- **Sizing rule (ruled, D5):** the budgets hold the worst legal tile —
  64×64, 4× MSAA, 4 RGBA16F attachments, D32F_S8 depth — so residency
  allocation is static and cannot fail. There is no spill, split, or
  fallback path in hardware.
- **Access:** only the owning slice's rasterizer/backends touch tile
  SRAM. It is not addressable, not coherent, and invisible to every
  other block until WB writes its contents through L2.

## 4. Memory-system hardware

### 4.1 Shared L2 [coherence point]
- **Function:** the single shared cache for all slices, the CS, and the
  copy engine; **the point of coherence** — any data that has reached
  L2 is visible to all requesters, in order. Host accesses via the PCIe
  BAR also pass through L2. `L2_SIZE` = 18 MB default.
- **Coherence machinery:** L2 itself is always coherent. Coherence of
  the *non-coherent* caches (per-core L1, texture caches, geometry
  mini-caches) is restored only by explicit CS barrier operations
  (§5.3): broadcast invalidate / writeback commands to named cache
  sets, with completion acknowledgments the CS waits on.
- **Compression:** lossless render-target/depth compression is applied
  in the L2↔DRAM path (metadata in a side region of DRAM); transparent
  to all requesters.

### 4.2 Memory controllers and DRAM
- `DRAM`: 192-bit GDDR6, 456 GB/s at defaults. Controllers are
  conventional; the architectural requirement is the scaling ratio of
  §7 (≈90 GB/s per slice), not any controller feature.

## 5. Hardware mechanisms (the rulings, as silicon behavior)

### 5.1 Phase sequencing (D1)
Within a render pass, the CS sequences two phases: it issues draw
batches (geometry) and accepts tile registrations, but the Tile
Scheduler does not issue any tile of the pass until the pass's geometry
phase is signalled complete; tile rendering then proceeds. Passes may
overlap: geometry for pass *n+1* may be dispatched while pass *n*'s
tiles render, subject to attachment conflicts tracked by the CS. There
is no hardware path for a tile to render while its pass is still
binning.

### 5.2 Tile ownership (P2, mechanized)
A tile is assigned to exactly one slice at a time by the scheduler;
only that slice's rasterizer reads its bin list, only its backends
modify its SRAM. Ownership ends at flush-complete. No inter-slice
communication exists on the fragment path.

### 5.3 Barriers (coherence + ordering)
Barrier packets carry a scope and an operation set; the CS executes
them as combinations of: (i) stall dispatch until named completion
counters drain (tile flushes, dispatches, copy jobs); (ii) broadcast
cache writeback/invalidate to L1/texture/mini-cache sets with ack
collection; (iii) semaphore/fence memory operations. Execution
dependencies inside a queue are free (sequential decode); per-pixel
ordering is free (§3.4); everything else costs exactly the barrier
packet that names it. This is the complete coherence mechanism of the
machine.

### 5.4 Compute/graphics interleave (D3)
The CS assigns work in two quanta: **tiles to slices** (graphics) and
**workgroup batches to individual Xe-cores** (compute). A core engaged
in its slice's resident tile is not offered compute work; when the tile
completes, the slice's cores become individually available for batches
until the slice takes another tile. No state is saved or restored at a
switch; switches occur only at tile-complete and batch-complete events.

### 5.5 Early-z eligibility
A per-pipeline hardware flag (in the state packet) enables the
early-z path of §3.4. The hardware trusts the flag; determining that a
shader may use it (no discard, no depth output, no order-dependent
reads) is a software responsibility (SW doc §4).

## 6. Hardware-visible formats (the HW/SW contract surface)

These formats are fixed by hardware. Software builds all of them;
hardware interprets all of them. (Construction and policy: SW doc.)

### 6.1 Command packets
Fixed header `{opcode:16, length:16}` + payload, in device memory.
Families: **state** (pipeline bind — shader binary addresses + backend
state template + early-z flag; vertex input; viewport/scissor;
descriptor table pointer; push constants; blend/depth/stencil state;
render-pass begin/end with attachment list, tile grid, clear values),
**action** (draw, draw-indirect, dispatch, trace-rays, copy-queue
submission), **sync** (barrier with scope + op set, semaphore wait/
signal {address, value}, fence signal, query begin/end, timestamp).

### 6.2 Descriptor entries
Tables in device memory, indexed by shaders and by the CS. Buffer
entry: `{VA, size}`. Image entry: `{VA, format, dims, mip offsets,
tiling}`. Sampler entry: 16 B of filter/wrap/LOD state consumed
directly by the samplers. The hardware performs no per-access bounds
checking beyond what the shader binary itself encodes.

### 6.3 Setup records and bin entries (arena formats)
The arena is a DRAM region whose *address and size* are given to the
hardware in the render-pass state; its internal allocation is
software's (SW doc). Hardware-fixed formats inside it:
- **Setup record** (written by SETUP, read by RAST/INTERP): header
  (primitive type, tile bounding box, draw/primitive ids, viewport,
  interpolation modes), 3 edge equations, depth plane, per-varying
  (a0, dadx, dady) + 1/w plane coefficients.
- **Bin entry** (written by BIN, read by RAST): 32 bits — setup-record
  arena offset + 2-bit class tag (normal / full-tile-cover /
  point-line). Per-tile bin lists are chunked arrays (4 KB chunks,
  chained) with a header the rasterizer walks.

### 6.4 Page tables
Two-level (extensible to three) tables in DRAM: entries carry PA, page
size, and access permissions. The MMU walker (§2.4) is the only
hardware that reads them. Table *format* is hardware; table *contents*
are software.

### 6.5 Image memory layout
Tiled (Morton-order within 64×64-element blocks) layout for device
images, implemented by the address generators in TEX, WB, and the copy
engine — the three must agree, so the layout is hardware. Linear layout
is supported for host-visible images. Mip levels are sub-regions with
offsets from the image descriptor (§6.2).

### 6.6 BVH node format (the Lavapipe BVH, frozen)
An acceleration-structure buffer: a header {bounds, sizes, instance
count, leaf-nodes offset} followed by nodes addressed by 32-bit
**offset | type-tag** references. **Box node, 56 B:** both children's
fp32 AABBs inline + 2 child offsets — one fetch tests both children.
**Triangle node, 48 B:** fp32 vertex coordinates inline, primitive id,
geometry id + flags; no bounds (the parent box carries them). **AABB
node, 32 B** (procedural geometry). **Instance node, 120 B:** BLAS
address, custom index + visibility mask, SBT offset + flags, both
transform matrices (object→world, world→object), instance id. Build
and encode are software (SW doc §4.1); the RTU (§3.3) is the only
hardware reader.

## 7. Physical parameters (defaults; all ruled values marked)

| Parameter | Default | Source |
|---|---|---|
| `NUM_SLICES` | 5 | Xe2 base organization |
| `CORES_PER_SLICE` | 4 | Xe2 base |
| `XVE_PER_CORE` / `XVE_SIMD` / `THREADS_PER_XVE` | 8 / 16 / 8 | Xe2 base |
| `SAMPLERS_PER_CORE` / `TEXCACHE_PER_CORE` | 8 / 32 KB | Xe2 base |
| `SLM_PER_CORE` | 256 KB | Xe2 unified L1/SLM per core (Intel-documented) |
| `TILE_W × TILE_H` | 64 × 64 | llvmpipe tile |
| `TILE_COLOR_SRAM` | **512 KB / slice** | **ruled (D5)** |
| `TILE_DEPTH_SRAM` | **128 KB / slice** | **ruled (D5)** |
| `L2_SIZE` | 18 MB | Xe2 base |
| `DRAM` | 192-bit GDDR6, 456 GB/s | Xe2 base |
| DRAM bandwidth per slice (scaling rule) | ≈ 90 GB/s | base spec §7 |
| L2 per slice (scaling rule) | ≈ 3.6 MB | base spec §7 |
| Queues / contexts | 2 queues / **1 context** | **ruled (D4)** |
| Tile assignment | **pull, cost-ordered** | **ruled (D2)** |
| Pass phasing | **geometry phase → tile phase** | **ruled (D1)** |
| Compute interleave | **tile / workgroup-batch quanta** | **ruled (D3)** |

Derived totals at defaults: 20 Xe-cores, 160 XVEs, 2,560 FP32 lanes,
160 samplers, 20 RTUs, 640 KB tile SRAM per slice (3.2 MB chip-wide).

## 8. Explicitly not hardware (pointers to the SW document)
Vulkan API and object model; command *construction*; shader
compilation and early-z *eligibility analysis*; memory allocation,
residency, and page-table *management*; bin-arena *allocation and
sizing policy* (its formats are §6.3); descriptor table *construction*;
pipeline caching; submission, fences, and presentation from the host
side; WSI. All of it is specified in
`LAVA-GPU_SW_Architecture_and_Mapping.md`, which also contains the
per-block HW/SW seam table for all 22 Lavapipe function blocks.
