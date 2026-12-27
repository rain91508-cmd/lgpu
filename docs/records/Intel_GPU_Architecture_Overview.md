---
kind: landing
date: 2026-12-01
topic: intel-gpu-architecture-overview
queue-id: none
blocks: []
supersedes: []
---

# Intel GPU Architecture — Detailed Overview (from Intel's published specifications)

**What this is.** A study of Intel's GPU architecture from Intel's own
published hardware specifications, written for cross-checking the
LAVA-GPU model (whose organization is based on Intel Xe2). Every fact
is tagged with its source level, because the levels differ sharply:

- **[PRM]** — Intel's open-source Programmer's Reference Manuals, from
  the page under study
  (https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/hardware-specs.html).
  That page's newest *complete* PRM sets are **Gen12 Xe (Tiger Lake,
  2020-21) and DG1 (Iris Xe MAX)** — 14 volumes each, register-level.
  Volumes cited below: TGL Vol 3 (GPU Overview), Vol 4
  (Configurations), Vol 7 (Memory Cache), Vol 9 (Render Engine).
- **[GUIDE]** — Intel's public developer guides for Arc (Xe-HPG/DG2):
  the Arc A-series Gaming API Guide and the Arc RTRT Developer Guide
  (doc 741983). Architecture-level, no registers.
- **[SPEC]** — Intel product specifications and briefing-derived
  secondary reporting for Xe2/Battlemage (BMG-G21). **No Xe2 PRM
  exists** — a coverage check confirms Battlemage has no published
  PRM volumes at all, and DG2 has only partial volumes (e.g. display)
  in the newer developer-reference edition. Everything about Xe2 in
  this document is therefore [SPEC]/[GUIDE]-level, and the PRM-level
  architecture description (§2–§8) is Gen12 Xe — the newest Intel GPU
  architecture Intel has fully documented. §9 gives the Xe-HPG/Xe2
  deltas; §10 cross-checks LAVA-GPU against all of it.

---

## 1. Top level: engines, not one pipeline [PRM]

An Intel GPU is a set of semi-independent engines sharing a memory
system (TGL Vol 3):

- **Render Engine** — 3D rendering + GPGPU compute (the subject of
  most of this document).
- **Blitter Engine** — 2D block transfers (its own command streamer).
- **Video Codec Engine (VCE/MFX)** — fixed-function decode/encode
  (AVC/VC1/MPEG2/HEVC…), with its own command streamer (VCS) and
  internal units (BSD/VMC/VIP/VIT/VLF, encoder adds VFT/BSC).
- **Media Engine** — programmable media + generic work via a Video
  Front End and Thread Spawner (in TGL: 2 VDBox, 1 VEBox, 2 SFC,
  per-DSS VME/AVS samplers).
- **Display Engine** — scanout, controlled mainly by MMIO.

Control model: the CPU drives the device through MMIO registers
directly (display, blitter) and through **command streams in memory**
for the 3D/media pipelines (Vol 3). On an SoC the GPU shares the
system memory subsystem and the CPU's last-level cache; a discrete
part (DG1) carries its own memory.

## 2. Command streamers and submission [PRM]

The render engine is fronted by a small complex of command streamers
(Vol 9, "Workload Submission" / "Render Engine Preemption"):

- **RCS** (Render CS): fetches/decodes ring-buffer and batch-buffer
  commands, programs pipeline state, dispatches to the 3D front end
  (VF) and to GPGPU. It runs in 3D mode or Media/GPGPU mode
  (`PIPELINE_SELECT`).
- **CCS** (Compute CS): additional streamers, Media/GPGPU mode only;
  count varies by SKU.
- **POCS** (Position-Only CS): a dedicated streamer for the POSH
  pipeline (§4), executing the *same* context's ring in parallel with
  the RCS.
- Each CS is independent, with its own submit port and **execution
  list**; work within one CS executes serially. Submission is by
  **execlists**: software (in practice the GuC firmware scheduler)
  submits context descriptors; the CS DMAs execlists from memory,
  raises context-switch interrupts, and saves/restores **logical
  contexts** (full engine state images) on switches.

Command format: **MI commands** (memory-interface: `MI_SEMAPHORE_WAIT/
SIGNAL`, `MI_ATOMIC`, `MI_BATCH_BUFFER_START/END` — batch buffers are
second-level command buffers, i.e. chaining — `MI_USER_INTERRUPT`,
`MI_STORE_DATA_IMM`, `MI_REPORT_HEAD`, conditional batch end, wait-for-
event) and **3DSTATE commands**: mostly *pointer* commands that bind
state objects living in memory (binding tables, state pools managed by
a Resource Streamer unit) rather than embedding all state inline —
e.g. `3DSTATE_VS`, `3DSTATE_WM`, `3DSTATE_PS`, pointer variants for
blend/depth-stencil/viewport/CC state.

**Preemption is a first-class, documented feature** — the sharpest
contrast with a minimal design. Levels: command-boundary and
object-boundary (3D), thread-group (GPGPU; the only mode compute CSes
support), and **mid-thread** preemption (EU threads spill state via a
system routine). Registers exist purely to support it
(`BB_PREEMPT_ADDR`, per-context preemption hints, `PREEMPTION_STATUS`),
and preemption can be triggered by a new execlist submission. The RCS
also preempts the POCS in lockstep when a POSH-enabled context is
switched out.

The **Command Streamer also manages the URB** (allocation of URB
space among pipeline stages) and the constant-URB-entry (CURBE)
mechanism (Vol 3).

## 3. The compute complex: slices, dual-subslices, EUs [PRM]

Gen12 organization (Vol 4), named `slices × dual-subslices × EUs`:

- A **dual-subslice (DSS)** = 16 EUs + shared functions: a sampler
  (described as a double sampler; 8 tex/clk point/bilinear at 32 bpp),
  a data port (HDC — the load/store/atomic path), an instruction
  cache (48 KB), and SLM (128 KB per DSS at full config).
- A **slice** = up to 6 DSS (Tiger Lake GT2: 1×6×16 = **96 EUs**) plus
  **slice common**: the geometry/raster fixed function (§4), one **Z
  pipe** (HiZ at 128 px/clk, incremental-Z at 32 px/clk, stencil at
  128 px/clk), **3 color pipes** (8 px/clk each → 24 px/clk fill/blend
  at 32 bpp), and the render caches (§6).
- **EU** [Vol 3/4/9]: the programmable unit. Multi-issue SIMD;
  **8 FP32 lanes** (FMAD/FMUL/FADD all 8 ops/EU/clk; FP16 at 2× rate →
  GT2 peaks: 1,536 FP32 MAD-FLOPs/clk, 3,072 FP16); **7 hardware
  threads per EU**, each with a dedicated GRF register file and
  independent state; SIMD branch; transcendental pipe at 2 ops/clk.
  GT2 total: 672 threads.
- **Thread dispatch** [Vol 3/9]: fixed-function stages and the Thread
  Spawner request threads; a **Thread Dispatcher** arbitrates,
  assigns threads to EUs, allocates GRF space, and initializes thread
  registers from fixed-function payloads and the URB.
- **Shared functions via `send`** [Vol 3]: anything not worth
  replicating per EU — sampling, data-port load/store/atomics, render
  target write, math assists — is a *shared function* invoked by a
  **message**: the kernel packs operands in GRF registers and issues
  `send` with a shared-function ID; dependency hardware sleeps the
  thread until the response lands in GRF. This message fabric, not
  direct wiring, is how EUs reach the rest of the machine.
- **GPGPU** [Vol 9]: compute work is dispatched as thread groups by
  the Thread Spawner; a workgroup's threads are placed within a DSS
  so SLM and barrier semantics stay local; the GPGPU pipeline shares
  the EUs with 3D and is the mode the compute CSes drive.

Addressing: 48-bit graphics VA, 39-bit PA (TGL) [Vol 4]. GT interface
to the SoC: 128 B/clk read + 128 B/clk write, sized for ~100 GB/s.

## 4. The 3D pipeline [PRM]

One geometry pipeline per slice (TGL has one slice; "Geometry pipes:
1"). Stages, in order (Vol 9, from the 3DSTATE unit map and pipeline
chapters):

1. **VF** — Vertex Fetch: indexed/sequential gather, format decode,
   instancing.
2. **VS** — vertex shader threads on EUs.
3. **HS / TE / DS** — hull shader, fixed **Tessellator**, domain
   shader.
4. **GS** — geometry shader; **SO** — stream-out to memory.
5. **CLIP** — clipper (frustum/user planes, culling).
6. **SF** — Strips & Fans: primitive setup for rasterization.
7. **SBE** — Setup Backend Engine (attribute setup for the pixel
   shader payload).
8. **WM** — **Windower/Masker**: the rasterizer proper — coverage,
   multisample rasterization, sample mask, chroma key, stipple — and,
   with the IZ unit, **early depth test** (`3DSTATE_WM_HZ_OP` drives
   HiZ operations). The Windower dispatches pixel-shader threads.
9. **PS** — pixel shader threads on EUs, dispatched **SIMD16 over a
   4×4 pixel footprint organized as 2×2 subspans** (the dispatch mask
   is four 4-bit groups, one per 2×2 subspan) [Vol 9, EU chapter].
10. **Pixel backend (slice common)** — PS threads emit *Render Target
    Write* messages; the **color pipes** perform blending/format
    conversion into the Render Color Cache and the **Z pipe** performs
    depth/stencil into the Z/stencil caches (§6). Ordering is by
    construction of the dispatch + message path.

**POSH — the position-only pipeline** [Vol 9]: a parallel geometry
pipeline (with its own streamer, POCS, §2) that runs *position-only
vertex shaders* ahead of the main pipe and performs **visibility
tests** on the results, so the main pipe can skip or expedite work
whose positions are already known. It is Intel's documented answer to
geometry-visibility preprocessing — a pre-pass over positions, *not*
a tiling/binning structure.

**URB** [Vol 3/7]: stage outputs in the geometry pipeline are not
register streams — they are written into the **Unified Return
Buffer**, a managed region carved out of the L3 (§5), allocated by
the CS among stages (VS/GS/DS outputs, clipper I/O, PS payloads).
Geometry dataflow is *memory-mediated by design*, through a
hardware-managed FIFO space.

## 5. Memory system: the L3 complex [PRM]

The shared cache is **L3**, and it is the center of the machine
(Vol 7):

- **Banked and scalable:** L3 is built from independent 480 KB banks
  (64 B lines, 120 ways/bank, ECC, 64 B/clk/bank, MESI states).
  "With each additional compute block, both the size and bandwidth of
  L3 scale" — banks are added with subslices while remaining one
  monolithic, single-copy cache (TGL GT2: 8 banks ≈ 3.84 MB).
- **Way-partitioned among client pools**, programmed per bank:
  **URB** (a dedicated, *untagged* carve-out — min 64 KB/bank, up to
  128 KB), **DC** (shader data), **RO** (instructions/state/constants/
  textures), **Z** and **Color** partitions, a **Unified Tile Cache**
  (Z+Color combined), and a **command-buffer** section. Allocations
  are way-granular (8 KB steps); published performance configs
  include one literally named **"deferred rendering"** (tile-cache
  heavy) alongside immediate-mode configs — a cache-partitioning
  choice, not a different pipeline.
- **Clients:** the data cluster (shader load/store), sampler L2,
  instruction cache, state/constant caches on the cache side; the
  thread dispatcher, SF backend, clipper, tessellator, GS, stream-out,
  and VF on the URB side. One port (the data port) can reach both
  spaces.
- **Atomics execute in L3**: each bank has **Atomic Processing Units**
  that perform atomic RMW on cached data — the coherence point is the
  atomic point.
- Policies: allocate-on-fill, 1-bit LRU, a "SuperQ" scheduler
  enforcing ordering only where causality requires it; the L3 can
  operate in both the GPU's own VA space and the IA-coherent space
  (SoC LLC sits behind it on integrated parts).

## 6. Render caches and the pixel backend's storage [PRM]

Depth and color do **not** stream to DRAM per fragment. Slice common
holds dedicated caches (Vol 4, GT2 sizes): **Z cache 32 KB, HiZ cache
12 KB, stencil cache 8 KB, Render Color Cache 32 KB × 3 (one per
color pipe), MSAA/compression cache 16 KB × 3**. Behind them, the
L3's Z/Color/Tile-Cache partitions absorb the working set, and
render-target **compression** is applied on the path to memory.
Rasterization is nevertheless **immediate-mode**: primitives flow
Windower → PS → pixel backend in stream order; the caches and the
tile-cache partition provide locality, but there is no binning pass
and no per-tile SRAM residency anywhere in the documented design.

## 7. Media, blitter, display [PRM]

Briefly (Vol 3/4/9–12): the blitter has its own CS and does 2D copies/
fills; the codec engine is a fixed pipeline (bitstream decode →
motion compensation → intra prediction → inverse transform → loop
filter, plus encode-side forward transform/bitstream encode) with
media samplers (VME/AVS) living in the DSSs; SFC converts codec output
for display; the display engine is register-driven. These engines
share L3/LLC and memory with the render engine but not its pipelines.

## 8. Configurations (Gen12, as documented) [PRM]

| | GT1 (1×2×16) | GT1.xf (1×3×16 / 1×5×16) | GT2 (1×6×16) |
|---|---|---|---|
| EUs / threads | 32 / 224 | 48–80 / 336–560 | 96 / 672 |
| Samplers (3D) | 2 | 3–5 | 6 |
| L3 banks / total | 4 / 1.92 MB | 6 / 2.88 MB | 8 / 3.84 MB |
| URB / SLM (total) | 256 KB / 256 KB | 384–512 KB / 384–640 KB | 512 KB / 768 KB |
| I$ | 2×48 KB | 3–5×48 KB | 6×48 KB |
| RCC / MSC / HiZC / ZC / STC | 1×32K / 1×16K / 12K / 32K / 8K | 2–3× / 2–3× / 12K / 32K / 8K | 3×32K / 3×16K / 12K / 32K / 8K |
| Pixel fill/blend (32 bpp) | 8/clk | 12–20/clk | 24/clk |
| HiZ / IZ / stencil | 128 / 32 / 128 px/clk (all SKUs — slice-common rates) | | |
| LLC (SoC) | 12 MB | 12 MB | 12–24 MB |

DG1 (Iris Xe MAX) is the same Xe-LP architecture as a discrete part
(96 EU class) with dedicated memory; its PRM set mirrors TGL's.

## 9. Xe-HPG (DG2) and Xe2 (Battlemage) — what changes [GUIDE]/[SPEC]

No PRMs; the following is from Intel's Arc guides and product data,
and matches the configuration arithmetic of shipping parts:

- **Xe-core replaces the DSS as the scaling unit.** Xe-HPG Xe-core:
  16 XVEs (128 FP32 lanes — the XVE is an 8-lane FP32 datapath
  executing SIMD8/16 dispatches), 16 XMX matrix engines, 192 KB
  shared L1/SLM. Xe2 Xe-core: **8 XVEs of 16 lanes** (128 FP32 lanes),
  8 XMX, **256 KB shared L1/SLM** per core.
- **Render Slice** = geometry + rasterizer + **4 Xe-cores** + pixel
  backends. DG2 ACM-G10 (A770): 8 slices, 32 Xe-cores, **L2 16 MB**,
  256-bit GDDR6. Xe2 BMG-G21 (B580): **5 slices, 20 Xe-cores, 160
  XVE/XMX/TMU, 80 ROPs (= 2 pixel backends × 8 per slice), 20 RTUs,
  L2 18 MB**, 192-bit GDDR6 at 456 GB/s, PCIe 4.0 ×8. (B570: 18
  cores, L2 13.5 MB — L2 scales down with the configuration.)
- The shared cache is now called **L2** (not L3) and is a plain large
  cache; the URB/L3-partition machinery of Gen12 does not carry over
  by name. Per-core L1/SLM absorbs the local-storage role.
- **Ray tracing** [GUIDE]: one **RTU per Xe-core** (traversal,
  ray/box, ray/triangle, instance transforms, hit-shader dispatch);
  rays are issued as a **SIMD TraceRay message** (one ray per lane)
  after which the sending thread *terminates*. The RTU keeps ray
  state in registers *during* a traversal segment but is otherwise
  **stateless**: continuation state lives in per-ray **stacks in
  memory** (driver-allocated, via L1; ≥ 256 B/ray minimum), resumed
  via TraceRay_Continue. A **Thread Sorting Unit (TSU)** — absent
  from Gen12 documentation — bins hit/callable shader dispatches by
  shader-record address in an on-chip sorting cache and re-emits
  them as coherent SIMD groups, dispatched to the *same* Xe-core as
  the parent ray.
- Mesh shading, sampler feedback, and VRS Tier 2 arrive with Xe-HPG;
  the fixed-function geometry path gains a task/mesh front end in
  place of the classic IA path for mesh pipelines.

## 10. Cross-check against LAVA-GPU

LAVA-GPU's base organization is Xe2 (§9). The study confirms most of
what the model took from it, sharpens several mechanisms to their
documented forms, and isolates the model's true deviations:

**Confirmed (documented Intel design = model choice):**
1. **Send-message fabric.** Shaders reach samplers, data ports, RTU,
   and render-target write only via `send` messages with sleep-on-
   response [PRM] — the model's Xe-core send port and out-of-order
   sampler returns are Intel's actual mechanism, not a convenience.
2. **Atomics at the shared cache.** Gen12 L3 banks contain atomic
   processing units [PRM] — the deep dive's R8 (atomics execute at
   L2, the coherence point) is exactly Intel's placement.
3. **Cache scales with compute.** Intel states the rule for L3 banks
   [PRM]; the model's §7 rule (~90 GB/s and ~3.6 MB L2 per slice) is
   the same rule in Xe2 terms — and BMG-G21's numbers obey it
   (18 MB / 5 slices, 456 GB/s / 5 ≈ 91 GB/s).
4. **Fragment dispatch quantum.** PS threads are dispatched SIMD16
   over 4×4 pixels as 2×2 subspans [PRM] — the model's 4×4 stamp =
   one XVE thread is Intel's granularity, inherited via llvmpipe.
5. **Early depth + HiZ at the rasterizer**, driven by explicit HiZ-op
   state [PRM] — functionally the model's early-z path (placement
   differs: see deviation 1).
6. **Command packet families.** MI semaphores, batch chaining,
   user interrupts, report/store commands [PRM] map 1:1 onto the
   model's sync/action packet families; Intel binds most pipeline
   state by *pointer to state objects in memory*, which is what the
   model's descriptor/state tables already assume.
7. **RT shape.** RTU per Xe-core; traversal + intersection + instance
   transforms in HW; hit work as shader dispatches; SIMD trace
   message, one ray per lane [GUIDE] — the model's RT block, with two
   refinements below.
8. **Xe2 configuration numbers** used by the model (5 slices × 4
   cores, 8 XVE/SIMD16, 8 XMX, 8 samplers, 1 RTU per core, L2 18 MB,
   456 GB/s) all verified [SPEC]; the study adds **16 ROPs per slice**
   (2 pixel backends × 8) and **256 KB unified L1/SLM per Xe-core**.

**Refinements adopted from the study:**
- **R-A (RT execution model):** the RTU is stateless between shader
  invocations — ray state lives in RTU registers during a traversal
  segment and spills to **per-ray stacks in memory (via L1)** at
  shader dispatches, resumed by a continue message [GUIDE]. The
  model's "traversal stack in core-local storage" is refined to this
  two-part form.
- **R-B (per-core local storage):** the model's `SLM_PER_CORE` 64 KB
  default is far below the base organization's **256 KB unified
  L1/SLM per Xe-core** [SPEC]; the parameter is raised to match
  (deep-dive/HW-doc parameter tables).

**Deliberate deviations (confirmed as deviations, kept by ruling):**
1. **Binning + tile SRAM.** No documented Intel generation bins.
   Intel is immediate-mode at every level: render caches + an L3/L2
   tile-cache *partition* absorb locality [PRM]. LAVA-GPU's explicit
   binning, phase separation (D1), and per-slice tile SRAM (D5) come
   from llvmpipe, and remain the model's largest structural deviation
   from its Intel base — with the consequence that Intel's pixel
   backend (slice-common pipes + small caches) maps onto per-slice
   backends + tile SRAM in the model, not 1:1.
2. **Contexts and preemption.** Intel documents multi-context
   execlist submission and preemption down to mid-thread [PRM];
   the model's D4 (single context, no preemption) is a v1 scope
   decision, now characterized precisely rather than approximately.
3. **POSH.** Intel runs a position-only pipeline with its own
   streamer for visibility preprocessing [PRM]. The model has no
   equivalent; its D1 geometry phase is a pass-level serialization,
   not a parallel position-only pipe.
4. **TSU.** Intel sorts hit/callable dispatches by shader record in
   hardware [GUIDE]; the model's RTU dispatches unsorted. Recorded
   as a known gap, candidate for a future ruling.
5. **URB-mediated geometry flow.** Intel's geometry stages exchange
   data through a managed L3 carve-out [PRM]; the model streams
   stage-to-stage (P0). (llvmpipe's draw module, which materializes
   vertices in memory, is ironically closer to Intel here.)

*Sources: Intel PRM index page (above); TGL PRM Vol 3 (doc 703052),
Vol 4 (703057), Vol 7 (703061), Vol 9 (703063), cdrdv2.intel.com;
Intel Arc RTRT Developer Guide (doc 741983, cdrdv2-public.intel.com);
Intel Arc A-series Gaming API Guide (intel.com); BMG-G21/ACM-G10
configuration data as tabulated by TechPowerUp/Tom's Hardware from
Intel product specifications.*
