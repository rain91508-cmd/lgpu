# Base Model Spec — A Lavapipe-Function GPU on the Intel Xe2 Organization

**Model name: LAVA-GPU** (short form **LGPU**; Lavapipe functions on the
Xe2 organization).
**Status:** base architecture specification, v0.1 — all §8 decisions
ruled (2026-11-27). **Block diagram:** `diagrams/lava_gpu.svg` /
`diagrams/lava_gpu.png` (same style as the vendor diagrams, with the
ruled parameters and D1–D5 annotations).
**Document set:** this combined spec is the functional record. The
architecture is also projected into two separated documents —
`LAVA-GPU_HW_Architecture.md` (silicon only: blocks, interfaces,
hardware-visible formats, ruled mechanisms, physical parameters) and
`LAVA-GPU_SW_Architecture_and_Mapping.md` (the driver stack, the
software-owned structures and policies, and the per-block HW/SW seam
table), and `docs/records/LAVA-GPU_Block_Deep_Dive.md` (per block: the Mesa code it
maps from, detailed function, data-path class per hop, key data
structures, and the refinements R1–R11 the dive exposes). The boundary rule: hardware owns execution and the formats it
interprets; software owns the API, all construction, and all
allocation/lifecycle policy; the two sides meet only in DRAM, through
formats.
**Inputs:** the Lavapipe/llvmpipe partition report (Mesa 26.3.1 source;
`Lavapipe_HW_GPU_Partition_Report.md`), the three vendor architecture
specs and mapping (`GPU_Architecture_Specs_and_Lavapipe_Mapping.md`), and
the organization decision recorded there: **Intel Xe2's Render Slice
organization is the base model**, because it is the only one of the three
whose replicated unit contains the whole graphics pipeline — the same
self-contained shape as llvmpipe's per-tile worker.

This document specifies, for every Lavapipe function block: where it
lives in the LAVA-GPU organization, what it does, what it connects to, and
what data it touches. It then specifies data management (memory spaces,
allocation, caches, coherence, tile memory) and data flow (submission,
draw, fragment, texture, output, compute, copy, ray tracing,
synchronization, scheduling, scaling).

Block codes and classes are the partition report's: **S** = shader array
(programmable, compute-dense), **A** = ASIC (fixed/configurable, dense),
**C** = control (host CPU or command processor). Codes: `FE` frontend,
`REC` recording, `EXEC` execution/submission, `COMP` compilation, `MEM`
memory management, `VF` vertex fetch, `SH-V/SH-F/SH-C` shader execution,
`TG` tessellation generator, `PA` primitive assembly/clip/cull/viewport,
`SETUP` triangle setup, `BIN` binning, `RAST` rasterizer, `INTERP`
interpolation, `TEX` texture sampling, `ZS` depth/stencil, `ROP`
blend/color write, `WB` writeback, `DMA` copies/clears/resolves, `RT`
ray tracing, `QRY` queries.

---

## 1. Design principles

P1. **The slice is the unit of everything.** A Render Slice contains the
complete graphics pipeline: geometry fixed-function, rasterizer, shader
cores, samplers, ray unit, and render backends. Any function that runs
per-vertex, per-primitive, or per-fragment exists inside the slice,
replicated with it. Nothing on the dense data path is chip-global except
the shared L2 and the command front-end.

P2. **Tile ownership, as in llvmpipe.** The screen is divided into
64×64-pixel tiles (llvmpipe's `TILE_ORDER 6`). A tile is rendered
end-to-end by exactly one slice: rasterization, fragment shading,
depth/stencil, and blending for that tile all happen in that slice,
against tile-local SRAM buffers. Consequences: depth/color
read-modify-write traffic never leaves the slice; per-pixel API ordering
(blending order, depth ordering) is automatic, because one owner
processes a pixel's fragments in submission order; slices never need to
synchronize with each other mid-draw.

P3. **Classify by function, not by llvmpipe's implementation.** llvmpipe
JIT-fuses interpolation, sampling, depth test, and blending into the
fragment shader binary. In LAVA-GPU they are unfused into the fixed blocks
beside the shader cores (interpolators in the rasterizer, samplers,
backends), as in all three vendor architectures. The shader cores execute
only user-programmable code.

P4. **Control stays sequential and central.** Everything class C that
llvmpipe does with pointer-chasing and per-command state lives either on
the host CPU (API, recording, compilation, allocation) or in one Command
Streamer (fetch/decode/dispatch/sync). There is exactly one command
front-end; it is never on the dense path.

P5. **One shared memory tier.** All slices share a single L2 cache, which
is the point of coherence for the whole device (see §5.3). There is no
third cache tier (no Infinity-Cache analog) in the base model; DRAM
bandwidth is provisioned to match slice count instead (§7).

P6. **Parameters, not constants.** Every organizational quantity is a
configuration parameter (§2.2). The defaults mirror the Arc B580
(BMG-G21) so the model can be sanity-checked against a real chip, but
nothing in the spec depends on those exact values.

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
| `XVE_SIMD` | 16 | *Physical* SIMD width (lanes) of one XVE datapath. The architectural warp is 32 threads (ISA section 1.2). a warp instruction executes in ⌈32 / `XVE_SIMD`⌉ = 2 passes at this default |
| `THREADS_PER_XVE` | 8 | Hardware threads interleaved per XVE |
| `SAMPLERS_PER_CORE` | 8 | Texture samplers per Xe-core |
| `TEXCACHE_PER_CORE` | 32 KB | Texture cache per Xe-core |
| `SLM_PER_CORE` | 256 KB | Unified L1/SLM per Xe-core (Xe2-documented size; compute workgroups draw from it) |
| `TILE_W × TILE_H` | 64 × 64 | Screen tile (= llvmpipe tile) |
| `TILE_COLOR_SRAM` | 512 KB / slice | Tile color buffers, sized for the ruled worst case (§8 D5): RGBA16F ×4 attachments = 64·64·8 B·4 = 128 KB at 1×, ×4 samples at 4× MSAA = 512 KB |
| `TILE_DEPTH_SRAM` | 128 KB / slice | Tile depth/stencil, same ruling: D32F_S8 = 64·64·8 B = 32 KB per sample, ×4 samples = 128 KB |
| `L2_SIZE` | 18 MB | Shared L2, point of coherence |
| `DRAM` | 192-bit GDDR6, 456 GB/s | Device memory (scales with `NUM_SLICES`, §7) |
| `BIN_ARENA` | in L2/DRAM | Per-render-pass bin store (§5.4) |

Derived default totals: 20 Xe-cores, 160 XVEs, 2,560 FP32 lanes,
160 samplers (8 × 20 cores), 20 RTUs, 160 XMX engines.

## 3. Block-by-block mapping

Each entry: **Maps to** (LAVA-GPU block and location) · **Function** ·
**Interfaces** (in → out) · **Data** (structures touched, access pattern)
· **Notes** (difference from llvmpipe, if any).

### 3.1 Host-resident class C blocks

#### FE — Vulkan API frontend
- **Maps to:** host Vulkan driver (no hardware counterpart).
- **Function:** object creation/lifetime (devices, queues, images,
  buffers, descriptor sets, pipelines), capability/format tables,
  validation-by-construction — identical scope to Lavapipe's `lvp_*`
  frontend (~18.6k LOC).
- **Interfaces:** application Vulkan calls in → driver-private object
  records in host memory; emits work only via REC/MEM/COMP.
- **Data:** app-supplied structs; small, irregular, pointer-heavy.
- **Notes:** unchanged from Lavapipe. The hardware model begins where
  the frontend ends: recorded commands and allocated memory.

#### REC — Command buffer recording
- **Maps to:** host driver recorder; produces **command buffers in the
  LAVA-GPU command format** (§6.1) instead of Lavapipe's internal command list.
- **Function:** translate each `vkCmd*` into a sequence of LAVA-GPU packets:
  state packets (pipeline state, viewport, descriptors) and action
  packets (draw, dispatch, copy, barrier, query). Recording is pure
  translation; no device state is touched.
- **Interfaces:** Vulkan calls in → command buffer bytes appended in host
  memory, later copied/pinned for the Command Streamer.
- **Data:** sequential appends to growing allocations; per-packet tens of
  bytes; no bulk data.
- **Notes:** Lavapipe records *typed structs* and re-interprets them at
  submit; LAVA-GPU records the wire format the Command Streamer consumes, so
  submit-time work (EXEC) is decode-only.

#### COMP — Shader compilation
- **Maps to:** host compiler (IGC-role): SPIR-V → NIR → LAVA-GPU ISA, plus
  the NIR lowering passes Lavapipe carries in `frontends/lavapipe/nir/`.
- **Function:** compile each pipeline stage to a native binary; produce,
  per pipeline, a **shader bundle**: one binary per stage + a state
  template (the fixed-function state the CS programs at bind time) +
  binding metadata (descriptor layout, push-constant map). Pipeline
  caches (memory + disk) exactly as Lavapipe's `lvp_pipeline_cache`.
- **Interfaces:** SPIR-V + pipeline state in → shader bundle stored in
  host memory, uploaded to device DRAM at pipeline creation (MEM/DMA).
- **Data:** whole-program compiler structures; one-off cost (~1.3 s cold
  for a large fragment shader in the demo profile; ~0.08 s from cache).
- **Notes:** llvmpipe compiles *variants* keyed by shader + blend/depth/
  format/sampler state, because those functions are fused into the
  binary. LAVA-GPU unfuses them (P3), so **the variant explosion collapses**:
  one binary per shader stage, full stop. Blend/depth/format state
  becomes backend state packets, not code. This is the single largest
  simplification the hardware split buys over llvmpipe's software design.

#### MEM — Memory management (host side)
- **Maps to:** host allocator + device MMU programming (§5.1, §5.2).
- **Function:** allocate device DRAM for buffers/images/shader bundles;
  maintain the device virtual address space and page tables; map/unmap
  for CPU access; track residency. Bulk data is never touched by MEM
  itself (uploads are DMA work).
- **Interfaces:** Vulkan allocation calls in → device VA assignments,
  page-table updates (written to DRAM via DMA), allocation handles.
- **Data:** allocator metadata in host memory; page tables in device DRAM.

#### WSI — Presentation
- **Maps to:** host driver + copy engine (present = a scheduled copy/
  blit of the finished image to the scanout surface, class A data
  movement under class C control), as in Lavapipe.

### 3.2 Chip-level blocks (one per device)

#### EXEC — Command execution / submission
- **Maps to:** the **Command Streamer (CS)**.
- **Function:** fetch command buffers from device memory; decode
  packets; program slice state (write state registers in the target
  slices); dispatch draws/dispatches/copies to slices and the copy
  engine; execute barriers (cache flush/invalidate commands, §6.4);
  wait/signal fences and semaphore values in memory; raise completion
  interrupts to the host. This is `lvp_execute.c`'s command walk,
  hardened into a sequential hardware decoder.
- **Interfaces:** command buffers (DRAM) in → state writes + dispatch
  tokens to slices/copy engine; completion writes (fence values) to
  DRAM; interrupts to host.
- **Data:** strictly sequential packet stream with pointer chasing into
  state objects (descriptor tables, shader bundles) — the classic
  command-processor pattern: irregular, order-sensitive, compute-light.
- **Notes:** one CS serves all slices and both queues classes (render
  and compute dispatches are packets in the same stream model; a second
  CS for the copy engine's queue, §3.2 DMA). Preemption and context
  switching are out of scope for the base model — single context,
  ruled (§8, D4 — RULED (a)).

#### DMA — Copies, clears, resolves
- **Maps to:** the **copy (blitter) engine**, with its own mini command
  streamer fed from a copy queue.
- **Function:** buffer↔buffer copies, buffer↔image copies with
  row-pitch/layout conversion and format conversion, image fills/clears,
  MSAA resolves, tile flush assist (WB, §3.4). Replaces Lavapipe's
  `memcpy` in `lvp_execute.c` with a real engine.
- **Interfaces:** copy packets (from CS or its own queue) → streaming
  reads/writes through L2 to DRAM.
- **Data:** pure sequential streams at DRAM bandwidth; image paths add
  pitch conversion. Never touches tile SRAM — resolves read the
  resolved-source image from DRAM (post-flush) unless the backend
  resolves in place at tile flush (preferred, §3.4 WB).
- **Notes:** copies run concurrently with slice work; synchronization
  between the copy queue and render queue is by semaphore/fence values
  only (§6.4), never by shared internal state.

#### QRY — Queries and timestamps
- **Maps to:** small counters distributed where the events occur —
  timestamp registers in the CS (packet boundaries) and per-slice
  occlusion counters in the render backends — with results written to a
  query buffer in DRAM by the CS at query-end packets.
- **Function:** Vulkan timestamp, occlusion, and pipeline-statistics
  queries (`lp_query.c`'s role).
- **Data:** negligible bandwidth; counter reads are control-path.

### 3.3 Slice geometry and raster blocks (class A)

#### VF — Vertex fetch & format conversion
- **Maps to:** the slice **geometry front-end fetch unit**.
- **Function:** read index buffers and vertex buffers, decode packed/
  interleaved attributes (normalized ints, half floats, etc.) into
  FP32 lanes, and present vertex batches to the Xe-cores for SH-V.
  Indexed draws: index stream read sequentially, attribute reads become
  an indexed gather through L2. A small **post-shader vertex cache** in
  the front-end (keyed by index) absorbs index-locality reuse before
  re-running SH-V.
- **Interfaces:** vertex/index buffer addresses + vertex input state
  (from CS state) in → batches of `XVE_SIMD` (16) decoded vertices to a
  Xe-core; shaded vertices out to PA.
- **Data:** streaming reads (sequential for non-indexed; gather for
  indexed) from DRAM via L2; state is a few dozen bytes per draw.
- **Notes:** in llvmpipe this decode is JIT'd into the draw module's
  LLVM path. In LAVA-GPU it is a format-decode unit in front of the cores —
  shaders always see FP32 attributes, so SH-V binaries are
  format-independent (another variant dimension removed, cf. COMP).

#### SH-V — Vertex / tessellation / geometry / mesh shader execution
- **Maps to:** **XVE threads on the slice's Xe-cores** (the same cores
  that run SH-F/SH-C; stage is a property of the dispatch, not of
  separate hardware).
- **Function:** run the user's VS/TCS/TES/GS (or task/mesh) binaries:
  arbitrary ALU/FP per vertex, SoA across the 32-lane warp = 32
  vertices per warp (two passes over the physical SIMD16 datapath at
  the default configuration; llvmpipe's SoA batching maps onto the
  warp the same way it maps onto its software vectors).
- **Interfaces:** decoded attributes + uniforms/push constants
  (broadcast, preloaded into the thread's register file / constant
  cache) in → clip-space vertex stream + per-vertex varyings out to PA
  (or, for TCS, patch data to the tessellation path, §TG).
- **Data:** inputs streaming (from VF); descriptor/buffer accesses via
  the core's load/store path (send messages → L1 → L2); outputs written
  as a sequential stream into a slice-local **post-VS FIFO/SRAM**, sized
  to decouple shading rate from PA rate.
- **Notes:** llvmpipe's draw module runs these on the same host threads
  as everything else; LAVA-GPU's only structural choice is that geometry
  shading is slice-local — a draw is assigned to slices by primitive
  ranges (§6.2), and each slice shades its own vertices. There is no
  chip-wide vertex pool.

#### TG — Tessellation generator
- **Maps to:** the dedicated **tessellator** in the slice
  geometry front-end, between TCS (hull) and TES (domain)
  execution on the Xe-cores (ADR-0016, Q8.1 ruled (a)).
- **Function:** given per-patch tessellation factors, generate the
  subdivision grid (points/lines/triangles) and the parametric
  coordinates for each generated vertex; stream them to TES threads.
  FXP 15.16 integer core; no FP datapath. Rate width
  parameterizable 1/2/4 points/cycle, default 2 (ADR-0018,
  Q8.4 ruled (b)): replicated placement lanes + stitch issue
  at 2*width triangles/cycle, beat emit slicing the scalar
  stream (bit-identical at every width), generation cycles
  max(point beats, index beats). Exactness contract
  ADR-0019 (Q8.5 ruled (a)): bit-exact Microsoft FXP
  transcription; clean-room subdivision rejected.
- **Interfaces:** patch factors (24 B, from the TCS output record)
  in → generated-point stream (parametric coords) to SH-V/TES,
  index stream through a 64-index (128 B) staging FIFO into
  the per-draw L2 index arena (ADR-0017, Q8.2 ruled (a)).
  Firmware posts per-patch jobs and polls completion (block
  model: Q_TG ring + doorbell) and reserves/advances the
  arena.
- **Data:** narrow input, wide output (level 64: 4,225 points +
  24,576 indices per patch), dense generation; points stream
  on-slice, indices append monotonically to the L2 arena
  (sized from factor-derived count sums, append offsets
  computable ahead, writes no-allocate/evict-first, never
  tex/slice cache; write-once/read-once sequential, no
  reuse). Sub-KB state + staging FIFO; no worst-case
  materialization.
- **Notes:** identical split to llvmpipe: programmable hull/domain on
  the array, fixed generator in ASIC. The block model carries TG
  as its own process (`blocks/geom/lgpu_tg.c`); the mesa CTS path
  runs the identical core in the draw module.

#### PA — Primitive assembly, clipping, culling, viewport
- **Maps to:** the back half of the slice **geometry front-end**.
- **Function:** assemble points/lines/triangles from the post-VS stream;
  frustum + guardband clipping (plane tests, vertex splitting with
  varying interpolation for generated vertices); back-face culling by
  signed area; small-primitive culling; clip→NDC→window transform;
  viewport/scissor selection.
- **Interfaces:** clip-space vertex stream in → window-space primitives
  (vertex positions + varyings + primitive id) to SETUP. For
  tessellated draws, the index stream comes from the L2 index
  arena (ADR-0017): sequential prefetch on computable append
  addresses, read-once/drop, binning global as in the
  existing tile flow.
- **Data:** sequential stream processing on slice-local SRAM; arena
  index reads are the one sequential L2 stream. Per-primitive
  scalar work at full primitive rate.
- **Notes:** llvmpipe runs clip in C code in the draw module; the
  function and its stream pattern are unchanged, only the placement.

#### SETUP — Triangle setup
- **Maps to:** the **setup unit** at the geometry front-end / rasterizer
  boundary in each slice.
- **Function:** per triangle: edge equations, scissor/depth plane
  equations, per-varying interpolation coefficients (a0, dadx, dady —
  the exact quantities llvmpipe's `lp_rast_plane` computes), bounding
  box, and the list of 64×64 tiles the triangle overlaps.
- **Interfaces:** window-space primitives in → **setup records** (edge
  coefficients + interpolation coefficients + primitive header) to BIN;
  records are stored once per primitive in the bin arena (§5.4), never
  duplicated per tile.
- **Data:** reads the primitive stream once; writes one setup record per
  primitive (append-only stream into the arena).
- **Notes:** setup is the known primitive-rate bottleneck risk from the
  partition report: it is scalar per-triangle work gating everything
  downstream. LAVA-GPU provisions one setup unit per slice and scales it with
  `NUM_SLICES`; tiny-triangle workloads remain setup-bound by design
  honesty, as they are in llvmpipe (frontend thread) and in hardware.
  Bandwidth parameter `LGPU_SETUP_PRIMS_PER_CYCLE` (default 1),
  coupled to TG width (ADR-0018): width >= ceil(SETUP/2), so
  widening SETUP past 1 primitive/cycle flips both parameters
  and TG does not become the bottleneck.

#### BIN — Tile binning
- **Maps to:** the **binning function of the rasterizer complex**,
  operating on the shared bin arena (§5.4).
- **Function:** for each setup record, append a **bin entry** (a 32-bit
  primitive reference: arena offset of the setup record) to the bin list
  of every tile the primitive overlaps. Binning runs as a distinct pass
  over the draw's primitives before rasterization of the render pass's
  tiles begins (llvmpipe's scene model), so a tile's full primitive list
  is known before any slice renders it.
- **Interfaces:** setup records + tile-overlap lists (from SETUP) in →
  per-tile bin lists in the arena; tile work items out to the tile
  scheduler (§6.3).
- **Data:** append-only writes with poor cross-bin locality (one
  primitive touches many bins), read back exactly once per tile,
  sequentially, by the owning slice. Arena lives in DRAM, cached by L2;
  bin lists are the only write-streaming structure on the geometry path.
- **Notes:** this is a deliberate deviation from real Xe2, whose
  rasterizer tiles internally and invisibly. LAVA-GPU keeps llvmpipe's
  explicit binning because it is what makes P2 (tile ownership)
  implementable: ownership can only be assigned if the tile's work is
  enumerable before rendering. Cost: one extra write+read of bin entries
  through L2 per primitive-tile pair — small next to fragment traffic.

#### RAST — Rasterizer / coverage
- **Maps to:** the slice **rasterizer**.
- **Function:** for each tile assigned to the slice: walk the tile's bin
  list; per primitive, evaluate edge equations over the tile in 4×4
  stamps (llvmpipe's `LP_RASTER_BLOCK_SIZE 4` — a 4×4 stamp is one
  physical SIMD16 fragment vector, and a fragment warp pairs two
  stamps of one primitive, §INTERP / ISA spec §5.4); produce coverage masks; run
  hierarchical-Z (HiZ) coarse rejection against the tile's stored depth
  summary before fragment dispatch; handle point/line rasterization and
  the trivial full-tile fast path (llvmpipe's "linear" path = full-tile
  quad generation for fullscreen primitives).
- **Interfaces:** bin lists + setup records in → fragment quads (2×2,
  grouped as 4×4 stamps) with barycentric inputs to INTERP/SH-F;
  coverage/depth-reject decisions consume ZS early-test results (§3.4).
- **Data:** bin lists read sequentially per tile; all working state
  tile-local; **zero DRAM traffic** in steady state.
- **Notes:** rasterization order within a tile is bin order = submission
  order, which is what makes P2's ordering guarantee hold.

#### INTERP — Varying interpolation
- **Maps to:** **interpolator units in the rasterizer**, feeding the
  Xe-cores (not shader code — P3).
- **Function:** per fragment, evaluate each varying as
  `a0 + dadx·x + dady·y` with perspective correction (divide by
  interpolated 1/w), flat/centroid/center sampling per state; compute
  screen-space derivatives of varyings and texture coordinates (the
  `dFdx/dFdy` values and TEX's LOD inputs) per 2×2 quad.
- **Interfaces:** setup-record coefficients + fragment (x, y, w) in →
  interpolated varying vectors delivered into the fragment thread's
  registers at dispatch; derivatives to TEX.
- **Data:** coefficients are per-primitive constants, broadcast across
  the stamp; pure FMA per pixel per varying; register-local.
- **Notes:** llvmpipe computes these inside the JIT'd fragment function
  (`lp_bld_interp.c`); the math, the coefficients, and the data pattern
  are identical — only the executor changes, freeing SH-F issue slots
  and registers for user code.

### 3.4 Slice shading and output blocks

#### SH-F — Fragment shader execution
- **Maps to:** **XVE threads** on the slice's Xe-cores.
- **Function:** run the user's fragment binary per fragment: arbitrary
  ALU/FP, control flow with SIMD divergence handled by predication,
  buffer/image loads and stores via send messages, sampler requests to
  TEX, discard (kills the lane's backend write), and optional fragment
  depth output (forces late-z, §ZS).
- **Interfaces:** interpolated varyings + coverage (from RAST/INTERP) in
  → per-fragment outputs: color(s) per attachment, optional depth,
  written to the render backends' fragment queues; a fragment warp
  (two 4×4 stamps of one primitive, 32 lanes) occupies one XVE warp
  slot for its lifetime.
- **Data:** varyings streaming; texture/SSBO accesses are gathers with
  2D locality (textures) or arbitrary patterns (buffers) through
  L1/texture cache → L2 → DRAM; uniforms broadcast. In the demo profile
  this block is ~93% of GPU-side frame time — the shader array is sized
  (160 XVE × 8 threads) to hide gather latency by thread oversubscription.
- **Notes:** early-z eligibility is a *compile-time* property recorded
  in the shader bundle by COMP (no discard, no depth write, no
  order-dependent reads → backends may test before shading); llvmpipe
  makes the same decision by FS analysis in gallivm.

#### TEX — Texture sampling
- **Maps to:** the **samplers** (8 per Xe-core) with the per-core 32 KB
  texture cache.
- **Function:** address generation from coordinates + LOD (from INTERP
  derivatives or explicit bias/LOD), mip selection, nearest/bilinear/
  trilinear/anisotropic filtering, wrap/border modes, block-compressed
  format decode (BC family), sRGB expansion, format conversion to FP32
  lanes; sampler state is a small descriptor in the sampler unit.
- **Interfaces:** sample requests (send messages from XVE threads:
  coordinates, texture handle, sampler handle) in → filtered texel
  vectors returned to the requesting thread, **out of order** (Xe2
  behavior): a thread stalls only when it consumes a result, and other
  threads on the XVE proceed regardless.
- **Data:** gathers from texture allocations (mip chain in one
  allocation, level selected by LOD) with strong 2D spatial locality;
  texture cache → L2 → DRAM. Highest random-access bandwidth consumer
  in the pipeline; the 32 KB/core cache exists because adjacent
  fragments and filter taps reuse texel neighborhoods.
- **Notes:** llvmpipe fuses sampling into the FS binary
  (`lp_bld_sample*`); LAVA-GPU's sampler is the same algorithm set in a
  dedicated unit, which is also what makes texture throughput scale
  independently of shader issue rate.

#### ZS — Depth/stencil test
- **Maps to:** the slice **render backends**, operating on the tile
  depth buffer in slice SRAM.
- **Function:** per-fragment depth compare (all Vulkan compare ops),
  stencil test + ops (keep/replace/increment/decrement/invert),
  depth write; **early-z** mode: test runs in the rasterizer/backend
  path *before* SH-F dispatch for shaders COMP marked eligible, killing
  occluded fragments before they consume shader threads; **late-z**
  otherwise. HiZ summaries (per-tile min/max depth) are maintained by
  the backend and consumed by RAST for coarse rejection.
- **Interfaces:** fragment depth + coverage (from RAST or SH-F) in →
  pass/fail + updated tile depth/stencil; pass results gate ROP.
- **Data:** read-modify-write confined to tile SRAM — the extreme-
  locality pattern that justifies tiling (P2). Depth reaches DRAM only
  at tile flush (WB), optionally compressed.
- **Notes:** llvmpipe makes the identical early/late choice per variant;
  LAVA-GPU makes it per shader bundle + pipeline state, recorded by COMP.

#### ROP — Blending, logic ops, color write
- **Maps to:** the slice **render backends**, on the tile color buffers.
- **Function:** per-attachment blend equations/factors (incl.
  dual-source), logic ops, write masks, per-format conversion on write;
  MSAA sample-level operation when multisampling (tile buffers hold
  per-sample values, §5.5).
- **Interfaces:** shaded colors (from SH-F) + ZS pass mask in →
  updated tile color buffers; no direct DRAM path.
- **Data:** read-modify-write on tile SRAM only. Because the tile has
  exactly one owner slice (P2), blend ordering per pixel is submission
  order with no cross-slice coordination — the property immediate-mode
  hardware has to work much harder to approximate.
- **Notes:** in llvmpipe this is gallivm code (`lp_bld_blend*`) inside
  the FS variant; in LAVA-GPU it is backend state (blend state packet from
  REC/COMP), applied by fixed logic.

#### WB — Tile writeback
- **Maps to:** the backends' **flush path** to L2/DRAM (with copy-engine
  assist for large flushes).
- **Function:** when a tile completes (or its SRAM is reclaimed under
  pressure): convert tile color/depth from internal layout to the image
  layout in DRAM, apply MSAA resolve if the resolve target differs,
  apply lossless color/depth compression on the DRAM side; write
  through L2 so subsequent readers (TEX, DMA, host) see coherent data
  after the §6.4 visibility rules.
- **Interfaces:** tile buffers in → streaming DRAM writes; flush
  completion events to the CS (for fence/query accounting).
- **Data:** pure streaming, whole-tile writes — DMA-class traffic, the
  only DRAM traffic the output path ever generates.

#### SH-C — Compute shader execution
- **Maps to:** **XVE threads**, dispatched by the CS directly to
  Xe-cores, bypassing the geometry path entirely.
- **Function:** run compute kernels over a 3D workgroup grid; workgroups
  are assigned to Xe-cores (any slice), use `SLM_PER_CORE` of shared
  local memory, synchronize at workgroup barriers in-core; global
  memory ops go through the core's load/store path (L1 → L2).
- **Interfaces:** dispatch packet (grid dims, shader bundle, descriptor
  table) from CS in → memory traffic only; completion counted by CS.
- **Data:** gather/scatter to buffers/images; workgroup-shared data in
  core-local SLM, never in DRAM. llvmpipe's thread-pool model
  (`lp_cs_tpool.c`) maps to core assignment with the same semantics:
  no inter-workgroup ordering or synchronization except through memory
  + barriers (§6.4).
- **Notes:** compute and graphics share the cores, interleaved at
  tile / workgroup-batch granularity with the Xe-core as the switching
  agent (ruled, §8 D3): a core runs one kernel's workgroup batch at a
  time, and joins its slice's tile work only at tile boundaries.
  Thread-level co-residency of a draw and a dispatch on the same core
  is not modeled.

#### RT — Ray tracing
- **Maps to:** the per-core **RTU** (traversal + intersection) plus
  **XVE threads** (raygen/hit/miss/callable shaders).
- **Function:** RTU walks the BVH (in DRAM, cached in L2), performs
  ray/box and ray/triangle tests, and invokes the appropriate hit/miss
  shader on the XVE when traversal reaches a leaf decision; shaders may
  emit new rays (recursion via re-dispatch to the RTU).
- **Interfaces:** trace requests (from SH-F/SH-C threads or a raygen
  dispatch) → hit records back to threads.
- **Data:** BVH traversal is random-access, latency-bound pointer
  chasing — the worst locality in the system; L2 hit rate dominates RT
  performance. Instance/geometry data read as gathers.
- **Notes:** the traversal/shading split is identical to llvmpipe's RT
  support (traversal fixed, shaders programmable) and to all three
  vendor designs. The BVH itself is Lavapipe's — build pipeline, final
  node format, and traversal algorithm all map from Lavapipe (§4.7);
  only the RTU's placement (one per core) comes from the Xe2 base.

#### XMX — Matrix engines (auxiliary, no Lavapipe counterpart)
- Present in the base organization (per Xe2) for matrix-dense user code
  reachable from shaders (cooperative-matrix / ML upscaling paths).
  Lavapipe exposes no distinct function block here — llvmpipe executes
  such math as ordinary SIMD — so XMX is specified as an optional
  execution resource of the Xe-core, not a pipeline stage. If the model
  is later used for ML workloads, this is where they land.

### 3.5 Mapping summary

| Lavapipe block | Class | LAVA-GPU location | Replicated? |
|---|---|---|---|
| FE, REC, COMP, MEM, WSI | C | Host driver | n/a |
| EXEC | C | Command Streamer | 1 per device |
| DMA | A | Copy engine | 1 per device |
| QRY | A | CS + backend counters | counters per slice |
| VF, TG, PA, SETUP | A | Slice geometry front-end | per slice |
| BIN, RAST, INTERP | A | Slice rasterizer complex | per slice |
| SH-V, SH-F, SH-C | S | Xe-core XVEs | per core |
| TEX | A | Samplers + texture cache | per core |
| RT | A+S | RTU + XVEs | per core |
| ZS, ROP, WB | A | Slice render backends + tile SRAM | per slice |


## 4. Data structures

The concrete structures the blocks exchange. Sizes are model defaults,
chosen to be implementable, not copied from Intel IP.

### 4.1 Command stream (REC → EXEC)
Command buffers are arrays of fixed-header packets in device DRAM:
`{opcode:16, length:16, payload…}`. Packet families:
- **State packets** — pipeline bind (shader bundle address + backend
  state template), vertex input state, viewport/scissor array,
  descriptor table pointer, push-constant block, blend/depth/stencil
  state, render-pass begin/end (attachments, tile dimensions, clear
  values).
- **Action packets** — draw (vertex/index counts, first index, instance
  range), draw-indirect (argument buffer address), dispatch (grid dims),
  copy/fill/resolve (to the copy engine's queue), trace-rays.
- **Sync packets** — barrier (scope + cache operations, §6.4),
  semaphore wait/signal (address + value), fence signal, query
  begin/end, timestamp.
Indirect argument buffers live in DRAM and are read by the CS at
dispatch time (Execute-Indirect behavior), never by the host.

### 4.2 Setup record (SETUP → BIN/RAST/INTERP)
One per primitive, stored once in the bin arena:
- Header: primitive type, tile bounding box (x0,y0,x1,y1 in tile units),
  draw id, primitive id, state references (interpolation modes, cull
  result, viewport index).
- 3 edge equations (a, b, c per edge) + depth plane equation.
- Per varying: (a0, dadx, dady) coefficient triple + the 1/w plane
  coefficients for perspective correction.
- Footprint: ~64 B header + 12 B per varying per vertex-plane set; a
  8-varying triangle ≈ 300–400 B. At 1 M triangles/render pass the arena
  holds ~350 MB of setup data worst case if nothing is culled — in
  practice frustum/back-face culling in PA runs *before* SETUP, and the
  arena is sized per render pass and recycled at pass end (§5.4).

### 4.3 Bin entry and bin lists (BIN → RAST)
A bin entry is one 32-bit word: the setup record's arena offset (plus a
2-bit class tag in the high bits: normal / full-tile-cover / point-line).
Each tile owns a bin list: a header (entry count, arena chunk pointer)
plus a chunked array of entries (4 KB chunks, chained), so lists grow
without preallocation. A primitive overlapping k tiles costs k entries
(4 B each) — total bin traffic is 4 B × Σ(primitive tile overlaps),
orders of magnitude below fragment traffic.

### 4.4 Descriptor tables (FE/COMP → all consumers)
Descriptor sets are materialized by the host driver as tables in DRAM:
arrays of `{device VA, size/format}` handles for buffers, images, and
samplers (sampler state itself is a 16 B descriptor consumed by TEX).
Shaders receive a table base pointer in their dispatch state and index
it directly (bindless-style within a set); the CS validates nothing per
access — bounds are a shader-compile-time and API-contract matter, as
in Vulkan. Push constants arrive as part of dispatch state and are
preloaded into the constant cache/registers of the receiving core —
they are the model's broadcast channel (llvmpipe's broadcast uniforms).

### 4.5 Texture/image layout (MEM/TEX/WB/DMA)
Images in DRAM use a swizzled tiled layout ( Morton-order within
64×64-element blocks) so that 2D-local access from TEX and tile-shaped
access from WB/DMA share one layout; mip levels are sub-allocations of
one image allocation, level offsets computed by TEX from the image
descriptor. Linear layout is supported for host-visible images only.
Render targets use the same tiled layout; WB's "layout conversion" is
therefore swizzle-only in the common case, and a real conversion only
when the target is a linear host-visible image.

### 4.6 Tile buffers (RAST/ZS/ROP/WB)
Per slice, in SRAM, while a tile is resident:
- Color: per attachment, `TILE_W × TILE_H × bytes-per-pixel × samples`.
- Depth/stencil: same geometry, D32F_S8 default.
- A per-tile HiZ summary (min/max depth per 8×8 block) maintained by ZS.
- Residency metadata: tile coordinate, render-pass id, dirty mask per
  attachment (clean attachments skip writeback), MSAA sample mask.
One tile is resident per slice at a time in the base model (the SRAM
budgets in §2.2 are sized for exactly one worst-case tile — 4× MSAA at
4 HDR attachments, ruled §8 D5); a slice may hold a second tile's
buffers only if the attachment set is small enough — an implementation
choice, not an architectural one.

### 4.7 Acceleration structures (RT) — the Lavapipe BVH
The BVH is Lavapipe's own, end to end (Mesa's shared Vulkan-runtime
BVH machinery plus Lavapipe's encode pass), in ordinary DRAM
allocations:
- **Build (software):** an LBVH build (Morton codes + radix sort)
  expressed as compute shaders — SH-C kernels in this model — produces
  an intermediate binary BVH; a host encode pass (`lvp_encode_as`)
  converts it to the final format, including **subtree flattening**:
  selected subtrees are rebuilt flatter to shorten traversal.
- **Final format (hardware-visible, frozen):** header {bounds, sizes,
  instance count, leaf-nodes offset}, then nodes referenced by 32-bit
  **offset | type-tag**. Layouts (Lavapipe's `lvp_bvh_*`): **box node,
  56 B** — both children's fp32 AABBs inline + 2 child offsets, so one
  fetch tests both children (it is the format's prefetch unit);
  **triangle node, 48 B** — fp32 vertex coordinates inline, primitive
  and geometry ids, and *no* bounds (the parent box carries them);
  **AABB (procedural) node, 32 B**; **instance node, 120 B** — BLAS
  pointer, custom index + visibility mask, SBT offset + flags, and
  both transform directions (object→world and world→object).
- **Traversal (hardware):** the RTU consumes this format directly,
  implementing the traversal algorithm of Lavapipe's NIR lowering
  (stack walk; ray/box against the inline child bounds; watertight
  ray/triangle with shared-edge rules). Nothing is cached anywhere
  except L2, the per-core node cache, and the RTU's traversal stack
  (per in-flight ray, in core-local storage).
- **Cost note:** the nodes are binary, fp32, and uncompressed — deeper
  trees and more dependent fetches than a native wide BVH. The dual-
  bounds box node and encode-time flattening are the format's built-in
  compensations; a wider encode would be a software-only change.

### 4.8 Query buffer (QRY)
A DRAM buffer of 64-bit slots: timestamps (CS clock), occlusion counts
(per-slice backend counts summed by the CS at query end), pipeline
statistics. Written only by the CS; read by the host after the
associated fence signals.

## 5. Data management

### 5.1 Address spaces and translation
- **Device virtual address space (per context):** all device-side
  accesses (CS fetch, VF, shader loads/stores, TEX, DMA, RTU) use
  device VAs, translated by an MMU whose page tables live in DRAM and
  are programmed by MEM (host). A shared TLB sits in front of L2;
  per-slice mini-TLBs cache translations for the geometry and shader
  paths. Page size 4 KB base, 64 KB/2 MB large pages for big
  allocations (textures, render targets) to keep TLB reach sane.
- **Host access:** host-visible allocations are mapped into the host's
  address space over PCIe (BAR mapping); host reads/writes go through
  L2, so a mapped write is visible to the device after the §6.4 host
  barrier (in practice: after the submitting fence of the queue that
  consumes it, or an explicit flush packet).
- Command buffers, page tables, and descriptor tables are ordinary
  device-VA allocations; the CS fetches through the same translation
  path as everyone else. There is no separate physical command channel.

### 5.2 Allocation and residency
- The host allocator (MEM) carves device DRAM with a buddy allocator;
  Vulkan memory types map to: device-local (DRAM only), host-visible
  (DRAM + BAR mapping), host-cached vs uncached as mapping attributes.
- Everything allocated is resident: the base model has **no paging or
  oversubscription** (no demand-fault machinery). Allocation failure is
  reported to the API, as Vulkan permits. This is a deliberate scope
  cut: llvmpipe "allocates" with malloc and never pages either.
- Uploads of initial data follow the Vulkan pattern: host writes a
  staging (host-visible) allocation, DMA copies to the device-local
  allocation, a barrier packet makes it visible (§6.4).

### 5.3 Cache hierarchy and coherence
Hierarchy: per-XVE register file → per-core L1 (shader data) and
texture cache → per-slice small caches in the geometry path → **shared
L2 (point of coherence)** → DRAM.

Rules:
1. **L2 is always coherent.** Every block that reads or writes DRAM
   data does so through L2. Any data that has reached L2 is visible to
   every other block, in order, without further action.
2. **L1 and texture caches are not coherent.** They are read-mostly
   caches for shader/sample data. A shader's own writes go to L2
   (write-through from L1) but may sit in other cores' L1s as stale
   read copies.
3. **Coherence is restored at barriers, and only at barriers** — the
   Vulkan memory model, mechanized: a barrier packet (§6.4) names a
   scope (dispatch / draw / render-pass / queue) and the CS issues the
   matching operations: flush tile buffers (if the producer was a
   render pass), write back + invalidate L1/texture caches of the
   affected cores, and order L2 traffic. Between barriers, producers
   and consumers of the same memory must be in the same dispatch/draw
   or the same tile — the cases where hardware locality already
   guarantees visibility (workgroup SLM, tile SRAM, same-thread).
4. **Tile SRAM is private coherence-free storage.** Its contents are
   visible to no one until WB writes them through L2 at tile end.
   Sampling a render target that is still being rendered is therefore
   only defined at render-pass granularity (after flush + barrier) —
   matching Vulkan's render-pass dependency model exactly.

### 5.4 Bin arena management
- The arena is a per-render-pass ring allocation in DRAM (L2-cached),
  sized by the driver from the pass's draw list (default 64 MB,
  growable by chaining).
- SETUP appends setup records; BIN appends bin entries; both are
  append-only streams with per-slice write cursors (slices bin the
  primitives they set up; §6.2), so no cross-slice write contention —
  chunks are allocated to one writer at a time.
- The arena is **freed wholesale at render-pass end** (after the last
  tile flush): no per-record lifetime, no fragmentation, no garbage
  collection. If a pass overflows the arena, the CS splits the pass at
  a draw boundary (flush tiles, start a new arena) — visible only as a
  performance event, never a correctness one.

### 5.5 Tile memory management
- A tile's SRAM is allocated by the tile scheduler when a slice claims
  the tile (§6.3) and released at flush. Allocation is static (the
  §2.2 budgets), so there is no allocation failure mode: worst-case
  tile = budget (4× MSAA at the maximum attachment set, ruled §8 D5).
- **Load:** at tile start, if the render pass's load op requires the
  previous contents (load, or preserve), the backend streams the tile's
  color/depth from DRAM into SRAM (through L2); clear ops initialize
  SRAM directly at zero DRAM cost.
- **Store:** at tile end, dirty attachments are written back (WB);
  `store-op = don't-care` tiles skip writeback entirely. MSAA tiles
  hold per-sample data in SRAM and resolve during writeback into the
  single-sample resolve target (resolve never re-reads DRAM).
- **Pressure:** if DRAM bandwidth saturates, tiles simply complete
  more slowly — SRAM residency is per-tile and bounded, so there is no
  thrash mode. This boundedness is the core reason the tile model is
  predictable: worst-case on-chip state is `NUM_SLICES × one tile`.

### 5.6 Compression
- Render-target and depth data in DRAM may be stored losslessly
  compressed (block compression in the L2↔DRAM path, metadata in a
  side allocation). Compression is transparent to every block except
  WB (compresses on flush) and readers via L2 (decompress on fill).
  Texture *content* compression (BC formats) is separate and is TEX's
  decode job (§3.4 TEX).
- Host-visible and linear images are never compressed.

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
| BVH | LBVH kernels (SH-C) + encode (SW) | DRAM | RTU | at AS destroy |
| Query results | CS/backends | DRAM | host | at query pool reset |


## 6. Data flow

### 6.1 Submission flow
1. The application records command buffers on the host (REC) and calls
   submit with fence/semaphore objects.
2. The host driver (EXEC's host half) copies or pins the command buffer
   into device DRAM, appends a fence-signal packet, and rings the queue
   doorbell. The doorbell write is the host→device ordering point: all
   prior host writes (command buffer, mapped-memory updates) are visible
   to the CS when it observes the doorbell.
3. The CS fetches packets sequentially, programs state, and dispatches
   work as the sections below describe. Two queues exist: the
   **render/compute queue** (CS) and the **copy queue** (copy engine).
   Within a queue, packets execute in order; across queues, only
   semaphore values order anything.

### 6.2 Draw flow (one render pass, step by step)
1. **Pass begin.** CS decodes the render-pass packet: attachment list,
   tile grid (framebuffer size ÷ 64×64), clear values, load/store ops.
   It allocates the bin arena (§5.4) and programs every slice with the
   pass state.
2. **Geometry phase.** For each draw packet, the CS splits the
   primitive range into batches (default 1,024 primitives) and assigns
   batches round-robin to slices. In each slice, for its batch:
   VF fetches and decodes attributes → SH-V runs on the slice's Xe-cores
   (16 vertices per thread) → PA assembles/clips/culls → SETUP emits
   setup records → BIN appends bin entries to every overlapped tile's
   list. Vertex data flows DRAM→L2→slice; shaded vertices and setup
   records never leave the slice except into the L2-cached arena.
3. **Phase barrier (internal).** Tile rendering starts only when the
   pass's geometry phase completes — llvmpipe's scene model, kept by
   ruling (§8, D1 — RULED (a)). Passes overlap each other: while slices render
   pass *n*'s tiles, geometry for pass *n+1* may already be binned into
   a second arena if its attachments don't conflict.
4. **Tile phase.** The tile scheduler (§6.3) hands tiles to slices. Per
   tile, in the owning slice: load/clear tile buffers per load ops →
   walk the tile's bin list in order → per primitive: RAST evaluates
   edges over 4×4 stamps, HiZ rejects dead stamps → early-z (ZS) where
   eligible → INTERP evaluates varyings → SH-F threads shade (TEX
   requests as issued) → late-z if required → ROP blends into tile
   color. Every step after the bin walk is slice-local; the only shared
   traffic is TEX/SSBO gathers through L2 and setup-record reads.
5. **Tile end.** WB flushes dirty attachments (with MSAA resolve if
   configured) through L2 to DRAM; SRAM is released; the slice pulls
   the next tile.
6. **Pass end.** After the last tile flush: CS collects occlusion
   counts, performs the pass-end barrier operations (§6.4), frees the
   arena, and continues the packet stream.

### 6.3 Tile scheduling and load balancing
- Tiles are claimed from a **global pull queue** in the CS (ruled,
  §8 D2): a slice that finishes a tile requests the next one. Pull (not
  push/static partitioning) because tile cost varies by orders of
  magnitude (an empty sky tile vs. a dense geometry tile); static
  screen partitioning strands slices on heavy regions.
- The scheduler orders the queue by estimated cost — bin entry count
  is a free, decent proxy — issuing heavy tiles first (longest-job-
  first), which measurably improves tail behavior in tile renderers.
  When costs are comparable it prefers a tile the requesting slice
  binned itself (soft affinity; never overrides cost order).
- Which slice *binned* a tile's primitives is irrelevant to which slice
  *renders* it: setup records are read through L2. This decoupling is
  what the shared L2 buys, and it is the one place LAVA-GPU is deliberately
  *less* local than llvmpipe (whose binning thread and raster thread
  share host cache by accident of the same machine).

### 6.4 Synchronization — barrier semantics mechanized
Vulkan synchronization maps onto LAVA-GPU mechanisms as follows. Anything
not listed costs nothing (packet order or tile ownership already
guarantees it).

| Dependency | LAVA-GPU mechanism |
|---|---|
| Packet → packet, same queue | CS sequential decode (free) |
| Draw → draw, same render pass | Shared bin arena + phase order (free) |
| Fragment ordering within a pixel | Single tile owner + in-order bin walk + in-order backend queue (free) |
| Render pass → sampled as texture | Pass end flushes all tiles → invalidate texture caches and L1s → CS stalls dependent dispatch until flush-complete counters drain |
| Shader write → shader read (later dispatch) | CS barrier packet: L1 writeback/invalidate on all cores, L2 is the ordering point; dispatch of the consumer waits for the invalidate broadcast ack |
| Workgroup-internal | SLM + in-core barrier (never leaves the core) |
| Queue → queue | Semaphore: producer queue's CS writes a value to DRAM (through L2, flushed); consumer's CS polls/waits on the value before dispatching past the wait packet |
| Device → host | Fence packet: CS writes the fence value through L2 and raises the interrupt; host observes completion only after the write is globally visible |
| Host (mapped write) → device | Ordered by the submit doorbell (§6.1); no separate flush packet in the base model |
| Copy engine ↔ render queue | Semaphores only; a copy of a render target additionally requires the producing pass's flush, enforced by ordering the copy after the pass-end barrier on the semaphore chain |

Cache maintenance is thus **explicit, barrier-scoped, and CS-driven** —
the same contract Vulkan gives the driver, with the CS playing the
driver's role on-device.

### 6.5 Compute flow
A dispatch packet carries grid dimensions and the shader bundle. The
CS assigns workgroup batches to Xe-cores across slices (pull model,
like tiles). A core runs a batch's workgroups with SLM allocated per
workgroup; global traffic goes L1→L2. Sharing with graphics follows
the ruled interleave (§8, D3 — RULED (a)): the switching agent is the
Xe-core, but the quanta differ — a workgroup batch engages one core,
while a tile engages all of its slice's cores. A core therefore
leaves fragment work only when its slice's resident tile completes,
and takes compute batches individually whenever its slice holds no
tile. Switching never happens mid-tile or mid-workgroup-batch, so
neither graphics nor compute state is ever preempted in flight.

### 6.6 Copy flow
Copy packets (on the copy queue) stream source→destination through L2
with format/pitch conversion in the engine. Clears are fill operations
in the same engine (or, for render-pass clears, free in tile SRAM at
tile load — the common case never reaches the copy engine). Resolves
normally happen in WB at tile flush; a standalone resolve packet is
provided for images rendered elsewhere, reading and writing DRAM via L2.

### 6.7 Ray-tracing flow
A trace-rays dispatch is a compute-like dispatch of raygen workgroups.
Within any shader (raygen, hit, miss, or a graphics/compute shader
using ray queries), a trace request goes from the XVE thread to its
core's RTU with the ray parameters; the RTU traverses the Lavapipe
BVH (§4.7) from L2/DRAM using its per-ray stack, and on reaching a
hit/miss decision
launches the corresponding shader as a new thread on the same core,
returning the payload when it completes. Traversal and shading
alternate on the same core; no other slice is involved unless the
application's own shaders write shared data (then §6.4 applies).

### 6.8 Readback and presentation flow
Readback = a copy-queue copy from the device image to a host-visible
buffer, ordered after the render fence; the host reads the buffer after
its own fence wait. Presentation (WSI) = the same copy targeted at the
scanout surface, scheduled by the host driver; the GPU-side machinery
is identical.

## 7. Scaling rules

Scaling `NUM_SLICES` scales, linearly and by construction: vertex
throughput, setup/binning rate, raster rate, shader throughput, sampler
throughput, backend (ZS/ROP) rate, and total tile SRAM. The following
shared resources **must** be scaled by hand or they become the ceiling:

| Shared resource | Default ratio to preserve | Failure mode if not scaled |
|---|---|---|
| DRAM bandwidth | ≈ 90 GB/s per slice (456 ÷ 5) | TEX gathers and WB flushes starve; slices idle |
| L2 size / bandwidth | ≈ 3.6 MB and one L2 port-group per slice | Setup-record reads + gathers contend; tile decoupling (§6.3) degrades |
| CS dispatch rate | ≥ 1 draw-batch dispatch per slice per geometry phase | Small-draw workloads become CS-bound (the classic command-processor ceiling; mitigated by indirect draws, which move loop work into the CS's packet fetch) |
| Bin arena bandwidth | ∝ primitive rate × avg tile overlap | Geometry phase lengthens; fragment phase starves |

What does **not** scale and is accepted: host driver work per submit
(constant, amortized over bigger frames), and the phase barrier in
§6.2 (geometry of a pass fully precedes its fragments — the price of
tile ownership; bounded by overlapping passes).

## 8. Deviations from real Xe2, and ruled decisions

Deliberate deviations (LAVA-GPU is a Lavapipe model on Xe2's organization,
not a Xe2 clone):
1. **Explicit binning pass** with a DRAM bin arena (Xe2 tiles inside
   its rasterizer, invisibly). Required by tile ownership (P2).
2. **Tile size fixed at llvmpipe's 64×64** and tile SRAM budgeted for
   one worst-case tile per slice; Xe2's internal tile geometry is
   undisclosed and certainly different.
3. **Phase-separated geometry/fragment execution** within a render
   pass (llvmpipe scene semantics; ruled, §8 D1); real hardware
   overlaps them.
4. **One Command Streamer, one context, no preemption, no paging** —
   llvmpipe has none of these either; they are product features, not
   pipeline features. (Context/preemption ruled, §8 D4.) Intel's
   documented design is the opposite pole: multiple streamers with
   execlist submission and preemption at command, object,
   thread-group, and mid-thread granularity (see
   `Intel_GPU_Architecture_Overview.md` §2).
5. **No Thread Sorting Unit.** Intel's RT path sorts hit/callable
   shader dispatches by shader record in hardware (TSU); the model's
   RTU dispatches unsorted. Recorded gap, not ruled.
6. **No position-only (POSH) pipeline.** Intel runs position-only
   vertex shaders on a parallel pipe with its own streamer for
   visibility preprocessing; the model's D1 geometry phase is a
   pass-level serialization, not a parallel position-only pipe.

Decisions — all five ruled (a) on 2026-11-27; the rejected arms are
recorded with each ruling:
- **D1 — Streaming binning. RULED (a), 2026-11-27: phase-separated
  per pass.** Geometry (binning) for a whole render pass completes
  before any of its tiles render; overlap happens between passes, not
  within one. Streaming binning (tile re-open or delayed flush) is
  rejected for v1 and may be revisited only as a performance
  refinement that changes no block boundary.
- **D2 — Tile assignment. RULED (a), 2026-11-27: pull queue,
  cost-ordered.** Slices claim tiles from the global pull queue (§6.3);
  the scheduler issues the highest-estimated-cost unclaimed tile first
  (bin entry count as the estimate), with a soft preference for a tile
  the requesting slice binned itself when costs are comparable. Static
  partitioning (interleaved or regional, with or without stealing) is
  rejected: tile cost variance dominates, and fragment locality — the
  locality that matters — is slice-internal under every option.
- **D3 — Compute/graphics co-residency. RULED (a), 2026-11-27:
  interleave at tile / workgroup-batch granularity, switching agent =
  the Xe-core.** The two work kinds arrive in different-sized quanta:
  compute is assigned per Xe-core (a workgroup batch), graphics per
  slice (a tile engages all of the slice's Xe-cores). A core engaged
  in its slice's resident tile stays on fragment work until the tile
  completes; a core whose slice holds no tile may take compute batches
  individually, so one slice can run several different batches at
  once. Switching never happens mid-tile or mid-workgroup-batch, and
  no preemption state exists. Fine-grained co-residency (b) and
  dedicated compute slices (c) are rejected for v1.
- **D4 — Preemption and multi-context. RULED (a), 2026-11-27: single
  context, no preemption in v1.** One packet stream owns the device
  until it drains. The drain points created by D1/D3 (render-pass
  phase boundaries, tile boundaries, workgroup-batch boundaries) are
  the designated future switching points: cooperative multi-context
  switching (b) is the named v2 extension and is an addition to the CS
  only — no slice or core changes. Full preemption with thread-state
  save/restore (c) is rejected.
- **D5 — MSAA ceiling. RULED (a), 2026-11-27: 4× MSAA guaranteed at
  the worst case.** Tile SRAM is raised to 512 KB color + 128 KB depth
  per slice (§2.2), sized for 4× MSAA at 4 RGBA16F attachments plus
  D32F_S8 depth, so the one-tile-resident invariant holds for every
  legal pipeline and tile memory management keeps no fallback path.
  (This ruling also corrects the earlier text: the previous budgets —
  256 KB + 64 KB — in fact guaranteed only 2× at that worst case.)
  The tile-split fallback (b) and the 2× cap (c) are rejected; 8× MSAA
  remains out of scope for v1.

## 9. What this spec does not cover
The shader ISA (direction set in the implementation plan: RISC-V
base + a custom GPU extension, executed SIMT-style — see
`LGPU_Implementation_Plan.md` S0-1), exact packet encodings beyond
§4.1's families, physical design
(clocks, power, process), and performance targets. Those are downstream documents; everything they need from the
architecture — block boundaries, data structures, flows, coherence and
scaling rules — is fixed here.

*Companion documents: `Lavapipe_HW_GPU_Partition_Report.md` (the
function partition), `GPU_Architecture_Specs_and_Lavapipe_Mapping.md`
(the vendor survey and the organization decision),
`LAVA-GPU_HW_Architecture.md` (the hardware projection of this spec),
`LAVA-GPU_SW_Architecture_and_Mapping.md` (the software projection and
the SW→HW mapping), `docs/records/LAVA-GPU_Block_Deep_Dive.md` (the per-block
expansion of §3–§6), `diagrams/` (block diagrams, including the Xe2
base organization this spec elaborates).*
