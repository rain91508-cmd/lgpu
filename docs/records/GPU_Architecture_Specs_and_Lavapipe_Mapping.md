---
kind: landing
date: 2026-12-01
topic: gpu-architecture-specs-and-lavapipe-mapping
queue-id: none
blocks: []
supersedes: []
---

# Architecture Specs: NVIDIA Blackwell · AMD RDNA 4 · Intel Xe2

**Graphics-pipeline focus, block-by-block functionality, and mapping to the
Lavapipe/llvmpipe function blocks** from the partition report
(`Lavapipe_HW_GPU_Partition_Report.md`).

Reference configurations: NVIDIA GB202 (GeForce RTX 5090), AMD Navi 48
(Radeon RX 9070 XT), Intel BMG-G21 (Arc B580) — each vendor's latest
graphics architecture as of late 2026. Sources: vendor whitepapers and
documentation (NVIDIA RTX Blackwell whitepaper; AMD Hot Chips 2025 RDNA 4
deck and architecture deep-dives; Intel Xe-HPG/Xe2 material and Battlemage
analyses), listed at the end.

**Diagrams** (in `diagrams/`, SVG + PNG, blocks color-coded by partition
class — blue S, green A, amber C, violet memory — and labeled with the
Lavapipe codes below): `nvidia_blackwell` (GPC → TPC → SM grouping),
`amd_rdna4` (Shader Engine → WGP → CU grouping), `intel_xe2` (Render
Slice → Xe-core grouping).

**Lavapipe block key** (used in all mapping tables):
`FE` Vulkan frontend/objects · `REC` command recording · `EXEC` command
execution/submission/sync · `COMP` shader compilation · `MEM` memory
management · `VF` vertex fetch + format conversion · `SH-V` vertex/tess/
geometry shader execution · `TG` tessellation generator · `PA` primitive
assembly/clip/cull/viewport · `SETUP` triangle setup + interpolation
coefficients · `BIN` tile binning · `RAST` rasterizer/coverage ·
`INTERP` varying interpolation · `SH-F` fragment shader execution ·
`TEX` texture sampling · `ZS` depth/stencil test · `ROP` blend/logic-op/
color write · `WB` tile writeback/surface flush · `DMA` copies/clears/
resolves · `SH-C` compute dispatch · `RT` ray traversal + hit shaders ·
`QRY` queries/timestamps. Classes: **S** shader array, **A** ASIC,
**C** control CPU.

---

## 1. NVIDIA Blackwell (GB202 / RTX 5090)

### 1.1 Organization at a glance

| Level | Contents |
|---|---|
| Chip (full GB202) | 12 GPCs, 96 TPCs, 192 SMs, 24,576 CUDA cores, 768 texture units, 192 RT cores, 768 tensor cores, 128 MB L2, 512-bit GDDR7 (16 × 32-bit controllers). RTX 5090 enables 11 GPCs / 170 SMs / 176 ROPs / 96 MB L2, 1,792 GB/s |
| GPC (Graphics Processing Cluster) | 1 Raster Engine, 8 TPCs, 2 ROP partitions × 8 ROPs = 16 ROPs |
| TPC (Texture Processing Cluster) | 1 PolyMorph Engine + 2 SMs |
| SM | 4 processing blocks; 128 unified FP32/INT32 CUDA cores, 4 texture units, 4 tensor cores (5th gen), 1 RT core (4th gen), 256 KB register file, 128 KB unified L1/shared memory, 4 warp schedulers |

### 1.2 Graphics pipeline, block by block (in data-flow order)

1. **Host interface + GigaThread Engine (global work distributor).**
   Receives command buffers from the host driver over PCIe, fetches and
   decodes pushbuffer commands, performs global scheduling: distributes
   draw/dispatch work to GPCs, manages graphics/compute queues, contexts,
   and preemption. Blackwell adds the **AI Management Processor (AMP)**, a
   dedicated on-chip scheduling processor that time-slices and prioritizes
   AI/inference work against graphics work so neural-rendering workloads
   don't stall the frame.
2. **Vertex fetch & attribute processing — PolyMorph Engine (per TPC).**
   The PolyMorph Engine is the geometry front-end for its TPC: it fetches
   vertex attributes from memory (via L2), feeds the SMs running vertex
   shaders, and handles the fixed geometry bookkeeping around them —
   primitive assembly inputs, tessellation work distribution to the SMs,
   and post-tessellation vertex handling. (Vertex *shading* itself runs as
   a program on the SMs.)
3. **Shader stages — SMs.** Vertex, hull/domain (tessellation), geometry,
   mesh/task, pixel, and compute shaders all execute on the same SM array.
   Each SM issues from 4 warp schedulers (32-thread warps), with the
   unified FP32/INT32 datapath (INT32 at full FP32 rate in Blackwell),
   tensor cores for matrix ops (incl. cooperative-vector "neural shader"
   work), and the RT core for BVH traversal + ray/triangle intersection
   when ray queries/tracing pipelines run.
4. **Tessellation.** Hull and domain shaders run on SMs; the fixed
   subdivision and patch distribution are coordinated by the PolyMorph
   Engine. Mesh-shader pipelines replace the whole vertex/geometry chain:
   task/mesh shaders on SMs generate primitives that feed the rasterizer
   directly ("Mega Geometry" extends this to cluster-based geometry for
   RT as well).
5. **Clip, cull, viewport, setup — Raster Engine front half (per GPC).**
   Post-shader vertices return to the GPC's Raster Engine: frustum/guardband
   clipping, back-face and small-primitive culling, viewport/scissor
   transform, then triangle setup (edge equations, attribute gradients).
6. **Rasterization — Raster Engine.** Scan-converts triangles into
   fragments in screen-space tiles (NVIDIA rasterizers internally bin work
   into tiles for locality, a behavior in place since Maxwell), performs
   coarse hierarchical-Z culling of occluded fragments before shading,
   and dispatches fragment quads (2×2) to the SMs of its GPC with
   interpolated attributes evaluated by the SM-side attribute interpolators.
7. **Texture sampling — Texture units (4 per SM).** Address computation,
   LOD/mipmap selection from derivatives, filtering (point/bilinear/
   trilinear/anisotropic), texture-format decode incl. block compression,
   served by the SM's L1/tex cache backed by the chip-wide L2. Blackwell
   doubles point-sampling rate vs. Ada (used by neural texture
   decompression, which itself runs partly on tensor cores).
8. **Depth/stencil — in the ROP path, with early-z assist.** Fragment
   depth is tested in the ROPs (below); the raster engine's hierarchical-Z
   and the SM's early-z decisions kill fragments before shading where the
   pipeline state allows.
9. **ROP partitions (2 × 8 per GPC, attached through L2).** Per-fragment
   fixed-function output stage: depth/stencil test and write, blending
   (incl. dual-source), logic ops, MSAA sample handling and resolve,
   color compression to memory. ROPs are physically tied to the L2/memory
   partitions, not to the SMs — shaded pixels are routed across the chip
   fabric to the ROP that owns their framebuffer tile.
10. **Memory system.** 128 MB unified L2 is the rendezvous for everything
    (vertex data, textures, RT acceleration structures, ROP traffic);
    16 memory controllers to GDDR7. Dedicated **copy engines** on the host
    interface perform DMA transfers (uploads, readbacks, copies) without
    SM involvement; NVENC/NVDEC and the display engine are outside the
    graphics pipeline proper.

### 1.3 Mapping to Lavapipe blocks

| Lavapipe block | Blackwell counterpart | Notes |
|---|---|---|
| FE, REC, MEM (C) | Host driver (Vulkan ICD) | Unchanged split: API objects, recording, allocation stay on the host CPU |
| COMP (C) | Host driver compiler (SPIR-V→SASS) | Same as llvmpipe's host JIT, but ahead-of-time per pipeline |
| EXEC (C) | GigaThread Engine + AMP | On-chip command processor: fetch/decode/distribute; AMP adds AI/graphics co-scheduling llvmpipe doesn't model |
| VF (A) | PolyMorph Engine | Attribute fetch from L2; format decode in the fetch path |
| SH-V, SH-F, SH-C (S) | SMs | All shader stages on one array; VS/FS/CS differ only in dispatch source |
| TG (A) | PolyMorph Engine + SM domain/hull shaders | Fixed subdivision/distribution in PolyMorph, programmable stages on SMs |
| PA, SETUP (A) | Raster Engine (front) | Clip/cull/viewport/setup in the GPC raster unit |
| BIN (A) | Raster Engine (internal tiling) | Screen-tile binning inside rasterization; not exposed, no full-scene bin list like llvmpipe's |
| RAST (A) | Raster Engine | Edge evaluation + hierarchical-Z culling, quad dispatch to SMs |
| INTERP (A) | SM attribute interpolators fed by setup gradients | Same math as llvmpipe's a0/dadx/dady, evaluated at quad launch |
| TEX (A) | Texture units + L1/tex cache (per SM) | Plus tensor-core assist for neural texture decompression |
| ZS, ROP (A) | ROP partitions (per GPC, via L2) | Depth/blend/MSAA in ROPs; early-z assist in raster/SM path |
| WB (A) | ROP→L2→GDDR7 write path with color compression | No explicit tile flush: ROPs cache in L2 rather than tile SRAM |
| DMA (A) | Copy engines | Async DMA on the host interface |
| RT (S+A) | RT core (traversal/intersection, A) + SM hit shaders (S) | Direct analog of the report's split |
| QRY (A) | GPC/SM performance & pipeline statistics units | Fed back through the driver |

---

## 2. AMD RDNA 4 (Navi 48 / RX 9070 XT)

### 2.1 Organization at a glance

| Level | Contents |
|---|---|
| Chip (Navi 48) | 4 Shader Engines, 64 CUs, 128 ROPs (RB+), 64 ray accelerators, 8 MB L2, 64 MB 3rd-gen Infinity Cache, 256-bit GDDR6 @ 20 Gbps (4 × 64-bit controllers), central Command Processor |
| Shader Engine (SE) | 8 Workgroup Processors, 1 Rasterizer + Primitive Unit, 4 RB+ render backends |
| Workgroup Processor (WGP) = Dual Compute Unit | 2 CUs sharing instruction cache and scheduling resources |
| CU | Dual SIMD32 vector units (128 FP32 lanes total across the dual unit structure), scalar unit, matrix accelerator (3rd gen, WMMA incl. FP8 + sparsity), 1 ray accelerator (3rd gen), texture units (4 per CU), local L1/CU cache (aggregate CU cache on chip: 2 MB), dynamic register allocation (new in RDNA 4) |

### 2.2 Graphics pipeline, block by block

1. **Command Processor (CP), center of the chip.** Fetches command
   buffers (PM4 packets) from memory ring buffers, decodes them, programs
   pipeline state, and dispatches draws to the Geometry Processor and
   dispatches to the shader engines. RDNA 4's CP has enhanced packet
   accelerators and branch prediction for packet fetch. Compute dispatches
   go through **Asynchronous Compute Engines (ACEs)** — independent queue
   front-ends managed with the CP by the Hardware Scheduler (HWS) /
   MES-class firmware, so graphics and compute queues proceed in parallel.
2. **Geometry Processor (GP).** The global geometry front-end: vertex
   fetch from memory, index processing, vertex reuse caching, distribution
   of vertex work to the SEs/CUs for vertex shading, tessellation factor
   processing and patch distribution, geometry/mesh shader amplification
   handling (RDNA's NGG — Next Generation Geometry — path lets vertex,
   primitive, and mesh-style work run as compute-like shaders on CUs).
3. **Vertex/primitive shading — CUs.** Vertex, hull, domain, geometry,
   and mesh/task-equivalent shaders all run as wavefronts (wave32 native)
   on CUs; the scalar unit handles uniform control flow and address math
   once per wave.
4. **Primitive Unit + Rasterizer (per SE).** After shading: primitive
   assembly, clipping, back-face/small-triangle culling, viewport
   transform, triangle setup, and scan conversion. AMD's rasterizer works
   on screen tiles internally (the "draw binner" lineage): primitives are
   sorted into screen-space bins so each RB+ works on a compact region,
   and hierarchical-Z rejects occluded fragments early.
5. **Fragment shading — CUs.** Pixel shaders run as wave32 wavefronts on
   the SE's CUs. Interpolated attributes are evaluated by the CU-side
   interpolation hardware (SPI — Shader Processor Input — delivers
   barycentrics/interpolants to the waves). Out-of-order rasterization
   between bins is permitted; ordering is restored where the API requires
   it (ROPs + explicit ordering for UAV accesses).
6. **Texture sampling — texture units per CU.** Address generation, LOD
   from derivatives, filtering incl. anisotropic, block-compression
   decode, backed by per-CU L1 texture cache → shared L2 (8 MB) →
   Infinity Cache (64 MB) → GDDR6.
7. **Render Backends — RB+ (4 per SE, the ROP block).** Per-fragment:
   depth/stencil test and write (with depth compression), blending,
   logic ops, MSAA, and color writes with render-target compression,
   operating on tile-local data fed by the rasterizer's binning. RB+ in
   RDNA 4 has enhanced throughput for depth and color operations.
8. **Ray accelerators (1 per CU, 3rd gen).** BVH traversal assist and
   ray/box + ray/triangle intersection at 2× RDNA 3 rates, BVH8 node
   traversal, oriented bounding boxes, hardware instance transforms —
   traversal *shading* stays on the CUs.
9. **Matrix accelerators (per CU).** WMMA wave-level matrix units (FP16/
   BF16/FP8, structured sparsity) — the ML block used by FSR-class
   upscaling; not part of the classic pipeline but resident in the CU.
10. **Memory system + SDMA.** 8 MB L2 surrounds the CP; 64 MB Infinity
    Cache sits between L2 and the memory controllers as a bandwidth
    amplifier (effective bandwidth ≫ raw GDDR6). **SDMA engines** are the
    DMA blocks for copies/transfers. Display (Radiance Display Engine)
    and media engines sit outside the pipeline.

### 2.3 Mapping to Lavapipe blocks

| Lavapipe block | RDNA 4 counterpart | Notes |
|---|---|---|
| FE, REC, MEM (C) | Host driver (Vulkan ICD / PAL) | Same host-side split |
| COMP (C) | Host driver compiler (SPIR-V→RDNA ISA, LLVM-based) | AMD's compiler is LLVM-based like llvmpipe's JIT, run on the host |
| EXEC (C) | Command Processor + ACEs + HWS/MES firmware | CP = packet fetch/decode/dispatch; ACEs = async compute queues; closest vendor analog to a documented scheduler (MES doc) |
| VF (A) | Geometry Processor | Vertex/index fetch + reuse cache, distribution to SEs |
| SH-V, SH-F, SH-C (S) | CUs (WGP pairs) | All stages as wave32 waves; NGG path runs geometry stages as compute-like waves |
| TG (A) | Geometry Processor (tess distribution) + CU hull/domain shaders | Fixed/programmable split as in llvmpipe |
| PA, SETUP (A) | Primitive Unit (per SE) | Clip/cull/viewport/setup |
| BIN (A) | Rasterizer's internal screen-tile binning | Same purpose as llvmpipe binning: locality for RB+; internal, not a full-scene pass |
| RAST (A) | Rasterizer (per SE) | Scan conversion + hierarchical-Z |
| INTERP (A) | SPI interpolators feeding CUs | Barycentric evaluation at wave launch |
| TEX (A) | Texture units + L1 (per CU) | L2/Infinity Cache behind them |
| ZS, ROP (A) | RB+ render backends (per SE) | Depth/stencil/blend/MSAA/color compression — the ROP analog, co-located with its SE's rasterizer (unlike NVIDIA's L2-attached ROPs) |
| WB (A) | RB+ → L2 → Infinity Cache → GDDR6 | Compression in flight; no explicit tile flush |
| DMA (A) | SDMA engines | Dedicated copy DMA |
| RT (S+A) | Ray accelerator per CU (A) + CU shading (S) | Traversal assist in-unit, shading on CUs |
| QRY (A) | CP/SE performance counters | — |

---

## 3. Intel Xe2 "Battlemage" (BMG-G21 / Arc B580)

### 3.1 Organization at a glance

| Level | Contents |
|---|---|
| Chip (BMG-G21) | 5 Render Slices, 20 Xe-cores, 160 Xe Vector Engines, 2,560 FP32 lanes, 20 ray tracing units, 80 ROPs, 18 MB shared L2, 192-bit GDDR6 @ 19 Gbps (456 GB/s) |
| Render Slice | 4 Xe-cores + the slice's fixed-function graphics hardware: geometry front-end (vertex fetch, tessellation, rasterization), texture samplers' slice-side resources, render backends (color/depth), slice caches |
| Xe-core | 8 Xe Vector Engines (XVE), 8 Xe Matrix Extensions engines (XMX), 1 ray tracing unit (RTU), 8 texture samplers (TMUs) with 32 KB texture cache, shared instruction cache, 256 KB shared L1/SLM |
| XVE | Native SIMD16 vector engine (Xe2 dropped SIMD8 execution modes), up to 8 hardware threads per XVE, dual ALU ports (FP/INT), branch unit, "send" port for memory/sampler messages; per-thread register file (GRF) |

### 3.2 Graphics pipeline, block by block

1. **Command Streamer (CS).** The front door: fetches command buffers
   (batch buffers) from memory, decodes the instruction stream, programs
   the pipeline state of the render and compute engines, dispatches 3D
   and compute work to the render slices, and handles synchronization
   (semaphores, fences, cache flushes). Documented at register/instruction
   level in Intel's PRMs (for Xe2's predecessors; the block's role is
   unchanged). Separate copy (blitter) and media command streamers feed
   their own engines.
2. **Geometry front-end (per Render Slice, fixed function).** Vertex
   fetch (3× Xe1 throughput on Xe2, with improved vertex distribution
   across the pipeline), vertex shading dispatch to the slice's Xe-cores,
   tessellation (fixed tessellator between hull/domain shaders), geometry
   shader support, mesh/task shading support, clipping, culling, and
   viewport transform.
3. **Shader execution — Xe-cores.** All programmable stages (vertex,
   hull, domain, geometry, mesh, pixel, compute) run as hardware threads
   on the XVEs: the compiler picks SIMD8/16/32 sub-group widths (native
   SIMD16 in Xe2), each XVE interleaves up to 8 threads to hide latency,
   and memory/sampler operations are issued as *messages* through the
   send port to shared units rather than executed in the EU itself.
   XMX engines handle matrix math (XeSS upscaling) alongside.
4. **Rasterizer (per Render Slice, fixed function).** Scan conversion
   into fragments — immediate-mode, not a binning design: locality
   comes from the render caches and, in the PRM-documented Gen12, a
   "tile cache" partition carved out of the shared L3 (a cache
   allocation, not tile residency or a binning pass), plus
   hierarchical-Z and coarse pixel shading / variable rate shading
   support. (See `Intel_GPU_Architecture_Overview.md` §5–§6.)
5. **Texture sampling — samplers (8 per Xe-core).** Filtering (incl.
   anisotropic), format decompression, LOD; 32 KB texture cache per core
   returning 128 B/cycle to the XVEs; Xe2 adds out-of-order sampling
   (results return without stalling the thread in order) and 2×
   unfiltered sampling throughput.
6. **Depth/stencil + blending — Render Backends (per Render Slice).**
   The slice's output stage (16 ROPs per slice on BMG-G21: 2 pixel
   backends × 8): depth/stencil test and write (with HiZ-style
   early rejection from the rasterizer side), blending, logic ops, MSAA,
   and color/depth writes into the shared L2 (18 MB on B580) and on to
   GDDR6, with render-target compression.
7. **Ray Tracing Unit (1 per Xe-core, enlarged in Xe2).** BVH traversal
   and ray/triangle intersection in fixed function with a reorganized
   pipeline vs. Xe1; hit/miss shading runs on the XVEs. Two documented
   mechanisms complete the picture (Intel Arc RTRT Guide): the RTU is
   stateless between shader invocations — continuation state lives in
   per-ray stacks in memory — and a **Thread Sorting Unit** sorts
   hit/callable dispatches by shader record for SIMD coherence.
8. **Memory system + copy engine.** All slices share the 18 MB L2 — the
   only L2, no extra cache tier (contrast AMD's Infinity Cache). A
   dedicated **copy/blitter engine** performs buffer/image copies and
   fills independently of the render slices; display and media engines
   are separate blocks.

### 3.3 Mapping to Lavapipe blocks

| Lavapipe block | Xe2 counterpart | Notes |
|---|---|---|
| FE, REC, MEM (C) | Host driver (Vulkan ICD) | Same host split |
| COMP (C) | Host driver compiler (IGC, SPIR-V→Gen ISA) | Host-side, LLVM-derived |
| EXEC (C) | Command Streamer | The best-documented control block of the three vendors (PRM command reference) |
| VF (A) | Slice geometry front-end (vertex fetch unit) | 3× fetch throughput was a headline Xe2 fix |
| SH-V, SH-F, SH-C (S) | Xe-cores (XVEs) | All stages as HW threads; sampler/memory ops leave via send messages |
| TG (A) | Slice tessellator | Fixed tessellation between programmable hull/domain |
| PA, SETUP (A) | Slice geometry/raster front-end | Clip/cull/viewport/setup |
| BIN (A) | Rasterizer's tile-based rendering mode | Hardware can bin a render target into tiles with on-chip residency — the closest structural match to llvmpipe's explicit binning |
| RAST (A) | Slice rasterizer | Scan conversion + HiZ culling |
| INTERP (A) | Rasterizer→backend attribute path / XVE setup | Interpolants delivered with fragment threads |
| TEX (A) | Samplers (8 per Xe-core, 32 KB tex cache) | Out-of-order return in Xe2 |
| ZS, ROP (A) | Render Backends (per slice) | Depth/blend/MSAA/compression, co-located with the slice |
| WB (A) | Backend → shared L2 → GDDR6 | Tile residency flush when in tiled mode |
| DMA (A) | Copy (blitter) engine | Independent command streamer + engine |
| RT (S+A) | RTU per Xe-core (A) + XVE shading (S) | — |
| QRY (A) | Slice/EU performance counters (OA unit) | Intel's observation architecture is PRM-documented |

---

## 4. Cross-vendor summary matrix

| Lavapipe block (class) | NVIDIA Blackwell | AMD RDNA 4 | Intel Xe2 |
|---|---|---|---|
| EXEC (C) | GigaThread Engine + AMP | Command Processor + ACE/HWS | Command Streamer |
| VF (A) | PolyMorph Engine | Geometry Processor | Slice vertex fetch |
| SH-V/F/C (S) | SM | CU (in WGP) | Xe-core (XVE) |
| TG (A) | PolyMorph Engine | Geometry Processor | Slice tessellator |
| PA + SETUP (A) | Raster Engine | Primitive Unit | Slice geometry FF |
| BIN (A) | Raster Engine (internal tiles) | Rasterizer (internal bins) | Rasterizer (tiled RT mode) |
| RAST (A) | Raster Engine | Rasterizer per SE | Rasterizer per slice |
| TEX (A) | Texture units per SM | Texture units per CU | Samplers per Xe-core |
| ZS + ROP (A) | ROP partitions (via L2) | RB+ per SE | Render Backends per slice |
| WB (A) | ROP→L2 (compression) | RB+→L2→Infinity Cache | Backend→L2 |
| DMA (A) | Copy engines | SDMA | Copy/blitter engine |
| RT (A part) | RT core per SM | Ray accelerator per CU | RTU per Xe-core |
| Extra cache tier | 128 MB L2 (huge, unified) | 64 MB Infinity Cache beyond L2 | None (18 MB L2 only) |
| Matrix block | Tensor cores per SM | Matrix accelerator per CU | XMX per Xe-core |

**Structural observations for the Lavapipe-based model**

1. **All three vendors converge on the same partition the Lavapipe report
   derived**: a programmable array (SM/CU/Xe-core) for everything the user
   can code, fixed ASIC around it for fetch/geometry/raster/sample/output,
   and a small command processor (GigaThread/CP+ACE/Command Streamer) for
   control — with compilation and API work left on the host CPU in every
   case. The Lavapipe class boundaries are the industry's boundaries.
2. **The grouping differs, and it matters for data movement.** NVIDIA
   groups raster + ROPs per GPC but routes pixels to ROPs *through L2*;
   AMD co-locates rasterizer + RB+ per Shader Engine; Intel co-locates
   *everything* graphics (geometry, raster, backends) per Render Slice.
   llvmpipe's per-tile thread model is closest to Intel's slice locality
   and AMD's SE locality, not to NVIDIA's crossbar-to-ROP design.
3. **Binning is universal but implicit in hardware.** llvmpipe bins the
   whole scene into 64×64 tiles in software. All three vendors bin or
   tile internally (NVIDIA raster tiles, AMD draw binning, Intel tiled
   render targets) — the function exists in every design; only its
   granularity and visibility differ.
4. **Depth/blend locality is the design center everywhere**: NVIDIA keeps
   it in L2-attached ROPs, AMD/Intel in slice/SE-local backends, llvmpipe
   in per-tile buffers — three implementations of the same rule from the
   partition report: ROP traffic must not cross the chip (or the memory
   system) per fragment.
5. **Where llvmpipe fuses, hardware splits.** llvmpipe JIT-fuses
   interpolation, sampling, depth, and blend into the fragment binary.
   In all three architectures those are separate fixed blocks beside the
   shader core (texture units/samplers, ROP/RB+/render backends) — the
   strongest confirmation that the report's by-function classification,
   not llvmpipe's by-implementation one, is the right template for a
   hardware model.

*Sources: NVIDIA, "NVIDIA RTX Blackwell GPU Architecture" whitepaper
v1.1 (GB202/GPC/SM/ROP details); AMD, Hot Chips 2025 "RDNA 4 — Radeon
9000 Series" deck and RDNA 4 architecture deep-dive material (Navi 48
organization, CP/ACE, caches); Intel Xe-HPG architecture whitepaper and
Xe2/Battlemage architecture coverage (Render Slice/Xe-core organization,
B580 configuration, XVE/sampler details). Vendor doc index:
`GPU_Architecture_Docs_Reference.md` in this folder.*
