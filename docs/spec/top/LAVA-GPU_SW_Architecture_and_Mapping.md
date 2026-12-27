# LAVA-GPU — Software Architecture and SW→HW Mapping

**Scope: everything that is not silicon.** This document specifies the
LAVA-GPU software stack (the driver and its runtime), the data
structures software builds, the policies software owns, and — the point
of the document — **how the software maps onto the hardware** specified
in `LAVA-GPU_HW_Architecture.md`. The functional source material is
Lavapipe/llvmpipe (Mesa 26.3.1): every stack component below is a
Lavapipe component, re-targeted from "execute on host threads" to
"build for, and submit to, the LAVA-GPU hardware."

**Boundary rule (mirror of the HW doc's).** Software owns: the API and
its object model, all *construction* (of command buffers, descriptor
tables, page tables, shader binaries), all *allocation and lifecycle
policy*, all *analysis* whose result is baked into state (e.g. early-z
eligibility), and all *sequencing decisions the API leaves to the
driver* (barrier placement, pass splitting, upload staging). Hardware
owns: execution of everything submitted, and the formats it interprets
(HW doc §6). Where a Lavapipe function block straddles the seam, §4.1
says exactly where the seam cuts.

---

## 1. The stack at a glance

```
Application
    │ Vulkan API
┌───▼────────────────────────────────────────────────────────┐
│ FRONTEND (FE)        objects, state, capability tables     │
│ RECORDER (REC)       vkCmd* → LAVA-GPU packet stream       │
│ COMPILER (COMP)      SPIR-V → NIR → ISA; pipeline cache;   │
│                      early-z eligibility; state templates  │
│ MEMORY MGR (MEM)     DRAM allocator, VA space, page tables,│
│                      residency, staging uploads            │
│ SUBMISSION (EXEC-sw) queue submit, fences/semaphores,      │
│                      doorbell, completion handling         │
│ WSI                  swapchain, present scheduling         │
└───┬────────────────────────────────────────────────────────┘
    │ command buffers · descriptor tables · page tables ·
    │ shader bundles · bin-arena allocation   (all in DRAM)
┌───▼────────────────────────────────────────────────────────┐
│ LAVA-GPU HARDWARE  (HW doc)                                │
└────────────────────────────────────────────────────────────┘
```

All six components are host-resident (class C in the partition). None
of them executes rendering work; the hardware does all of that. This
is the single biggest difference from Lavapipe itself, where the same
components *are* the renderer — here they are its control plane.

## 2. Components

### 2.1 Frontend (FE)
Lavapipe's `lvp_*` frontend, unchanged in scope: Vulkan object
creation/lifetime, format and capability tables, descriptor-set layout
bookkeeping, validation-by-construction. Produces driver-private
records in host memory; touches hardware only through the other five
components.

### 2.2 Recorder (REC)
Translates each `vkCmd*` call into the LAVA-GPU packet format (HW doc
§6.1) in a host-side command buffer: state packets from current
bindings, action packets for draws/dispatches/copies, sync packets
where the application's barriers and the driver's own analysis require
them (§6 obligations). Recording is pure translation — it reads
frontend records and appends bytes. Unlike Lavapipe (which records
typed structs and re-interprets them at submit in `lvp_execute.c`),
the recorded bytes are already the hardware format, so submission is
copy + doorbell, nothing more.

### 2.3 Compiler (COMP)
The toolchain: SPIR-V → NIR (including Lavapipe's `nir/` lowering
passes) → LAVA-GPU ISA binaries, one per shader stage, plus two
derived products per pipeline:
- the **state template**: the fixed-function state the CS must program
  at bind time (backend blend/depth/stencil state, vertex input state,
  interpolation modes) — data, not code;
- the **early-z eligibility flag**: set only if the fragment shader
  provably cannot discard, cannot write depth, and has no
  order-dependent reads. The hardware trusts this flag (HW doc §5.5);
  a wrong flag is a rendering-correctness bug in the compiler, which
  is why the analysis lives here and not in hardware.
Pipeline and disk caches as in Lavapipe (`lvp_pipeline_cache`):
compilation is the heaviest host cost in the system (~1.3 s cold for a
large fragment shader in the project profile; ~0.08 s cached) and the
cache is what makes it a one-time cost. Because fixed functions are
*not* fused into shader binaries in LAVA-GPU (base spec P3), there is
**one binary per stage per shader** — the variant explosion of
llvmpipe's JIT (keyed by blend/depth/format/sampler state) does not
exist here; that state lives in the state template instead.

### 2.4 Memory manager (MEM)
Owns device DRAM and the device VA space:
- **Allocator:** buddy allocator over DRAM; Vulkan memory types map to
  device-local / host-visible (BAR-mapped) / host-cached attributes.
  No paging or oversubscription (base spec §5.2): allocation failure
  is an API error, never a fault-and-retry.
- **Page tables:** builds and updates the tables the MMU walks (format:
  HW doc §6.4). Updates are written to DRAM and become effective for
  new submissions; a submission that references a VA is guaranteed by
  the submission runtime (§2.5) to be ordered after the table update
  that maps it.
- **Staging:** initial-data uploads follow the Vulkan pattern —
  host writes a host-visible staging allocation, the recorder emits a
  copy packet, a barrier packet makes the result visible.
- **Bin-arena policy (the arena is software's):** the arena's *formats*
  are hardware (HW doc §6.3); its allocation is a MEM policy: one arena
  per in-flight render pass, default 64 MB, allocated from a dedicated
  pool; if a pass's draws would overflow it, the recorder splits the
  pass at a draw boundary (flush + new arena) — a performance event,
  invisible to the application. Arena memory returns to the pool at
  the pass's completion fence.

### 2.5 Submission runtime (EXEC, software half)
Owns queues from the host side: copies or pins recorded command
buffers into DRAM, appends fence-signal packets, writes page-table
updates ahead of dependent submissions, rings the doorbell (the
host→device ordering point: all prior host writes are visible to the
CS once it observes the doorbell), and services completion —
interrupts, fence/semaphore waits, query-result readback, and
reclamation (command buffers, arenas, staging) at fence completion.
The hardware half of EXEC is the Command Streamer (HW doc §2.1); the
seam between them is exactly the doorbell + DRAM packet stream.

### 2.6 WSI
Swapchain acquisition/present: negotiates formats/modes with the
display stack, and schedules presentation as a copy-engine job ordered
after the render fence. No hardware counterpart beyond the copy
engine.

## 3. Software-owned data structures

| Structure | Built by | Lives in | Consumed by (HW) | Policy owned by SW |
|---|---|---|---|---|
| Command buffer | REC | host mem → DRAM at submit | Command Streamer | packet emission, barrier placement |
| Shader bundle (binaries + state template + early-z flag) | COMP | host mem → DRAM at pipeline creation | CS (bind), XVEs, backends | caching, eligibility analysis |
| Descriptor tables | FE/REC | DRAM | XVEs (loads), samplers, CS | layout, update batching |
| Page tables | MEM | DRAM | MMU walker | VA layout, mapping granularity |
| Bin arena | MEM (allocation) | DRAM | SETUP/BIN (append), RAST (read) | sizing, per-pass lifecycle, pass splitting |
| Staging buffers | MEM | host-visible DRAM | Copy engine | upload batching |
| Query buffers | REC | DRAM | CS + backend counters | pool management |
| Acceleration structures (BVH) | LBVH kernels (SH-C) + host encode | DRAM | RTU | build scheduling, encode-time subtree flattening |
| Fence/semaphore objects | SUBMISSION | host records + DRAM values | CS (device side) | wait/signal policy |

Note the pattern: **every row is "software builds it in DRAM, hardware
interprets its format."** That is the whole HW/SW interface of this
machine, and it is the same interface pattern as command buffers and
page tables on every shipping GPU.

## 4. The mapping

### 4.1 Seam table — all 22 Lavapipe function blocks

| Block | SW part | HW part | Where the seam cuts |
|---|---|---|---|
| FE | entire block | — | no HW counterpart |
| REC | packet emission | packet *format* (HW §6.1) | at the recorded bytes |
| COMP | entire toolchain | — (binaries are data to HW) | at the shader bundle |
| MEM | allocator, VA space, page-table construction, arena policy | MMU walker + TLBs (HW §2.4) | at the page-table format |
| EXEC | submission, doorbell, completion, reclamation | Command Streamer + Tile Scheduler (HW §2.1–2.2) | at the doorbell + packet stream |
| VF | vertex-input state (in state template) | fetch + format-decode unit (HW §3.1) | at the state packet |
| SH-V | compiled VS/TCS/TES/GS binaries | XVE execution (HW §3.3) | at the binary |
| TG | tessellation state (factors' source shaders) | tessellator (HW §3.1) | at patch data flow |
| PA | viewport/scissor state packets | clip/cull/viewport unit (HW §3.1) | at the state packet |
| SETUP | — | setup unit (HW §3.1) | record *format* is HW (§6.3); no SW part |
| BIN | arena allocation + pass splitting | binning unit + scheduler registration (HW §3.1, §2.2) | at the arena base/size in pass state |
| RAST | — | rasterizer (HW §3.2) | bin-list format is HW (§6.3) |
| INTERP | interpolation modes (state template) | interpolators (HW §3.2) | at the state packet |
| SH-F | compiled FS binary + early-z analysis | XVE execution (HW §3.3) | at the binary + eligibility flag |
| TEX | sampler descriptors (built into tables) | samplers + texture cache (HW §3.3) | at the sampler entry format |
| ZS | depth/stencil state (state template) | backends on tile SRAM (HW §3.4) | at the state packet |
| ROP | blend state (state template) | backends (HW §3.4) | at the state packet |
| WB | store-op intent (pass state) | flush path (HW §3.4) | at the pass-end packet |
| DMA | copy jobs recorded as packets | copy engine (HW §2.3) | at the copy packet |
| SH-C | compiled CS binary | XVE execution (HW §3.3) | at the binary |
| RT | compiled hit/miss/raygen binaries; BVH build = LBVH compute kernels + host encode with subtree flattening (`lvp_encode_as`) | RTU traversal/intersection over the Lavapipe BVH format (HW §3.3, §6.6) | at the BVH node format |
| QRY | query pool management, readback | CS + backend counters (HW §2.1, §3.4) | at the query buffer format |

Reading of the table: **5 blocks are pure SW** (FE, REC, COMP, and the
policy halves of MEM/EXEC), **11 are pure HW** once their state is
programmed (VF, TG, PA, SETUP, RAST, INTERP, TEX, ZS, ROP, WB, DMA),
and **the shader blocks are split at the binary** — software produces
code, hardware executes it, and neither side does the other's job.
Every seam is a *format*, not a call: the two sides meet in DRAM.

### 4.2 Component → hardware exercised
- FE → nothing directly (records only).
- REC → CS (packets), Tile Scheduler (pass state), copy engine (copy
  packets).
- COMP → XVEs + backends (via bundles and state templates the CS
  programs).
- MEM → MMU (page tables), copy engine (staging copies), all blocks
  indirectly (every address they touch).
- SUBMISSION → CS doorbell, fence/semaphore memory, IRQ.
- WSI → copy engine.

### 4.3 Lavapipe → LAVA-GPU, concept by concept
For readers coming from the Mesa tree: `lvp_execute.c`'s command walk
splits into REC (translation, once, at record time) + the CS
(decode/dispatch, in hardware) — the walk itself disappears.
llvmpipe's JIT variant cache becomes COMP's pipeline cache with one
binary per stage. The draw module's fetch/shade pipeline becomes
VF + XVE dispatches. `lp_scene` becomes the bin arena (same data
structure, new owner: MEM allocates, hardware appends/reads).
`lp_rast` tile threads become slices pulling tiles. The thread pool
(`lp_cs_tpool`) becomes CS workgroup-batch assignment. Gallivm's fused
fragment function is *unfused*: user code to the XVEs, interpolation
to the rasterizer, sampling to the samplers, depth/blend to the
backends.

## 5. Software-driven flows

**Pipeline creation.** App creates a pipeline → COMP compiles stages
(cache lookup first) → bundle + state template stored in DRAM via a
staging copy → frontend record points at the bundle. No hardware state
changes until the pipeline is bound in a command buffer.

**Memory allocation.** App allocates → MEM carves DRAM, assigns VA,
builds page tables → tables written to DRAM → effective from the next
submission that references the VA (ordering guaranteed by §2.5).

**Frame submission.** REC has recorded: pass-begin (attachments, arena
base/size from MEM), draws, barriers, pass-end, fence. SUBMISSION
copies the buffer to DRAM, rings the doorbell. Hardware runs the
phases (HW doc §5.1): geometry (VF→SH-V→PA→SETUP→BIN into the arena),
then tiles (scheduler → slices → backends → WB), executing barrier
packets where REC placed them. Completion interrupt → SUBMISSION
signals the host fence, reclaims the arena and command buffer.

**Texture upload.** Host writes staging → copy packet (staging →
device-local image, layout conversion in the copy engine) → barrier
packet (copy-complete → sampler-visible: the CS's cache operations
make it so) → later draws sample it.

**Present.** WSI acquires a swapchain image, the frame renders into
it (or into a render image + copy), the copy engine blits to the
scanout surface after the render fence, WSI presents.

## 6. Software obligations (invariants the hardware relies on)
1. **Formats are exact.** Command packets, descriptor entries, setup
   records' *allocation regions*, page tables, and BVH buffers must
   match HW doc §6 bit-for-bit; hardware does not validate them.
2. **The early-z flag is a proof.** COMP sets it only under the §2.3
   conditions; hardware trusts it unconditionally.
3. **Arenas fit, or passes are split.** REC/MEM guarantee the arena
   named in a pass-begin packet can hold the pass's setup records and
   bin entries, splitting the pass otherwise. Hardware appends without
   bounds negotiation.
4. **Barriers are placed where Vulkan requires them.** Hardware
   provides barrier *operations* (HW doc §5.3); choosing where they
   belong is the recorder's translation of the application's sync
   primitives. A missing barrier is a software bug with hardware
   symptoms (stale L1/texture data), by design — the same contract as
   every real GPU.
5. **Mappings precede use.** A VA is mapped (tables in DRAM, ordered
   before the doorbell) before any submitted packet references it.
6. **One context (D4).** The stack serializes submissions from all
   host threads into the single hardware stream; multi-process use is
   mediated by the host OS/driver above this stack, not by the GPU.

*Companions: `LAVA-GPU_HW_Architecture.md` (the hardware this maps
onto), `Base_Model_Spec_LAVA-GPU.md` (the combined functional record:
partition, per-block mapping in Lavapipe terms, data management and
flow, and the D1–D5 rulings both documents project).*
