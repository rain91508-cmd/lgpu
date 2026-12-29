# LAVA-GPU — Software Architecture and SW→HW Mapping

All statements in this file are requirements. This file specifies the
LAVA-GPU software stack. The stack is the driver and its runtime. It
specifies data structures that software builds. It specifies policies
that software owns.

It specifies the map from software to hardware. Top HW specifies that
hardware.

The functional source material is Lavapipe and llvmpipe. The Mesa
version is 26.3.1. Each stack component below is a Lavapipe component.
Its target changes from host-thread execution. Its new target is build
and submission for LAVA-GPU hardware.

Software owns the API and its object model. It owns all construction.
Construction covers command buffers and descriptor tables. It covers
page tables and shader binaries. Software owns all allocation and
lifecycle policy.

It owns all analysis with results in state. Early-z eligibility is one
example. It owns sequencing decisions that the API leaves to the driver.
Examples are barrier placement, pass splitting, and upload staging.

Hardware owns execution of all submitted work. It owns the formats that
it interprets. Top HW section 6 gives the formats. Some Lavapipe blocks
straddle the seam. Section 4.1 gives the exact seam cut for each block.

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

All six components are host-resident. They are class C in the partition.
None of them executes rendering work. Hardware does all rendering work.
Lavapipe components are the renderer itself.

Here they are its control plane. That difference is the largest
difference from Lavapipe.

## 2. Components

### 2.1 Frontend (FE)

FE is the Lavapipe `lvp_*` frontend. Its scope is unchanged. It owns
Vulkan object creation and lifetime. It owns format and capability
tables. It owns descriptor-set layout bookkeeping.

It does validation by construction. It produces driver-private records
in host memory. It touches hardware only through the other five
components.

### 2.2 Recorder (REC)

REC translates each `vkCmd*` call into packet format. Top HW section 6.1
gives the format. Packets stand in a host-side command buffer. State
packets come from current bindings. Action packets cover draws,
dispatches, and copies.

Sync packets stand where application barriers require them. Driver
analysis also places sync packets. Section 6 gives the obligations.

REC work is pure translation. REC reads frontend records. It appends
bytes. Lavapipe records typed structs instead. It then re-interprets
them at submit in `lvp_execute.c`.

Here the recorded bytes are the hardware format. Submission is copy and
doorbell only.

### 2.3 Compiler (COMP)

COMP is the toolchain. It translates SPIR-V to NIR. Lavapipe `nir/`
lowering passes apply. It then produces LAVA-GPU ISA binaries. There is
one binary for each shader stage.

Each pipeline also has two derived products.

- **State template:** The template is fixed-function state. The CS
  programs it at bind time. It holds backend blend, depth, and stencil
  state. It holds vertex input state. It holds interpolation modes.

  It is data, not code.
- **Early-z eligibility flag:** COMP sets the flag under three
  conditions. The fragment shader cannot discard. It cannot write depth.
  It has no order-dependent reads. Each condition needs proof.

  Hardware trusts the flag. Top HW section 5.5 gives the hardware rule.
  A wrong flag is a compiler correctness defect. The analysis therefore
  lives in COMP. It does not live in hardware.

Pipeline and disk caches follow Lavapipe. The cache form is
`lvp_pipeline_cache`. Compilation is the heaviest host cost. A large
fragment shader costs about 1.3 s cold. A cached compile costs about
0.08 s.

The cache makes compilation a one-time cost.

Fixed functions are not fused into shader binaries. There is one binary
for each stage of each shader. The llvmpipe JIT variant explosion does
not exist here. JIT variants key on blend, depth, format, and sampler
state. That state lives in the state template instead.

### 2.4 Memory manager (MEM)

MEM owns device DRAM and the device VA space.

- **Allocator:** A buddy allocator manages DRAM. Vulkan memory types map
  to three attribute sets. They are device-local, host-visible through
  BAR, and host-cached. No paging exists. No oversubscription exists.

  Top Base section 5.2 gives that rule. Allocation failure is an API
  error. It is never a fault with retry.
- **Page tables:** MEM builds and updates page tables. The MMU walks the
  tables. Top HW section 6.4 gives the format. Updates go to DRAM. They
  take effect for new submissions.

  A submission can reference a VA. The submission runtime orders it
  after the mapping update. Section 2.5 gives that rule.
- **Stage uploads:** Initial-data uploads follow the Vulkan pattern. The
  host writes a host-visible staging allocation. REC emits a copy
  packet. A barrier packet makes the result visible.
- **Bin-arena policy:** Arena formats are hardware. Top HW section 6.3
  gives the formats. Arena allocation is MEM policy. There is one arena
  for each in-flight render pass. The default size is 64 MB.

  A dedicated pool supplies arenas. A pass can overflow its arena. REC
  then splits the pass at a draw boundary. Split means flush and a new
  arena. Split is a performance event.

  It is invisible to the application. Arena memory returns to the pool
  at pass completion. The completion fence marks that point.

### 2.5 Submission runtime (EXEC, software half)

The runtime owns queues from the host side. It copies recorded command
buffers into DRAM. It can pin them instead. It appends fence-signal
packets. It writes page-table updates ahead of dependent submissions.

It rings the doorbell.

The doorbell is the host-to-device ordering point. All prior host writes
are visible to the CS at doorbell observation. The runtime services
completion. Service covers interrupts. It covers fence and semaphore
waits.

It covers query-result readback. It covers reclamation at fence
completion. Reclaimed items are command buffers, arenas, and staging.

The hardware half of EXEC is the Command Streamer. Top HW section 2.1
gives it. The seam is the doorbell. The DRAM packet stream completes the
seam.

### 2.6 WSI

WSI owns swapchain acquisition and present. It negotiates formats and
modes with the display stack. It schedules presentation as a copy-engine
job. The job is after the render fence. No hardware counterpart exists
beyond the copy engine.

## 3. Software-owned data structures

| Structure | Built by | Lives in | Consumed by (HW) | Policy owned by SW |
|---|---|---|---|---|
| Command buffer | REC | host memory, then DRAM at submit | Command Streamer | packet emission, barrier placement |
| Shader bundle with binaries, state template, and early-z flag | COMP | host memory, then DRAM at pipeline creation | CS at bind, XVEs, backends | caching, eligibility analysis |
| Descriptor tables | FE and REC | DRAM | XVEs for loads, samplers, CS | layout, update batching |
| Page tables | MEM | DRAM | MMU walker | VA layout, mapping granularity |
| Bin arena | MEM for allocation | DRAM | SETUP and BIN append, RAST reads | sizing, per-pass lifecycle, pass splitting |
| Staging buffers | MEM | host-visible DRAM | Copy engine | upload batching |
| Query buffers | REC | DRAM | CS and backend counters | pool management |
| Acceleration structures | LBVH kernels on SH-C, plus host encode | DRAM | RTU | build scheduling. Encode flattens subtrees. |
| Fence and semaphore objects | SUBMISSION | host records and DRAM values | CS, device side | wait and signal policy |

Every row has one pattern. Software builds the structure in DRAM.
Hardware interprets its format. That pattern is the whole HW/SW
interface of this machine. Command buffers and page tables use the same
pattern on shipping GPUs.

## 4. The mapping

### 4.1 Seam table — all 22 Lavapipe function blocks

| Block | SW part | HW part | Where the seam cuts |
|---|---|---|---|
| FE | entire block | — | no HW counterpart |
| REC | packet emission | packet format, Top HW section 6.1 | at the recorded bytes |
| COMP | entire toolchain | none. Binaries are data to HW. | at the shader bundle |
| MEM | allocator, VA space, page-table construction, arena policy | MMU walker and TLBs, Top HW section 2.4 | at the page-table format |
| EXEC | submission, doorbell, completion, reclamation | Command Streamer and Tile Scheduler, Top HW sections 2.1 and 2.2 | at the doorbell and packet stream |
| VF | vertex-input state in state template | fetch and format-decode unit, Top HW section 3.1 | at the state packet |
| SH-V | compiled VS, TCS, TES, and GS binaries | XVE execution, Top HW section 3.3 | at the binary |
| TG | tessellation state from factor source shaders | tessellator, Top HW section 3.1 | at patch data flow |
| PA | viewport and scissor state packets | clip, cull, and viewport unit, Top HW section 3.1 | at the state packet |
| SETUP | — | setup unit, Top HW section 3.1 | record format is HW, Top HW section 6.3. No SW part exists. |
| BIN | arena allocation and pass splitting | BIN unit and scheduler registration, Top HW sections 3.1 and 2.2 | at arena base and size in pass state |
| RAST | — | rasterizer, Top HW section 3.2 | bin-list format is HW, Top HW section 6.3 |
| INTERP | interpolation modes in state template | interpolators, Top HW section 3.2 | at the state packet |
| SH-F | compiled FS binary and early-z analysis | XVE execution, Top HW section 3.3 | at the binary and eligibility flag |
| TEX | sampler descriptors in tables | samplers and texture cache, Top HW section 3.3 | at the sampler entry format |
| ZS | depth and stencil state in state template | backends on tile SRAM, Top HW section 3.4 | at the state packet |
| ROP | blend state in state template | backends, Top HW section 3.4 | at the state packet |
| WB | store-op intent in pass state | flush path, Top HW section 3.4 | at the pass-end packet |
| DMA | copy jobs as packets | copy engine, Top HW section 2.3 | at the copy packet |
| SH-C | compiled CS binary | XVE execution, Top HW section 3.3 | at the binary |
| RT | compiled hit, miss, and raygen binaries. BVH build uses LBVH kernels and host encode. Encode flattens subtrees in `lvp_encode_as`. | RTU traversal and intersection, Top HW sections 3.3 and 6.6 | at the BVH node format |
| QRY | query pool management, readback | CS and backend counters, Top HW sections 2.1 and 3.4 | at the query buffer format |

Five blocks are pure SW. They are FE, REC, and COMP. The policy halves
of MEM and EXEC complete the five. Eleven blocks are pure HW after state
programming. They are VF, TG, PA, SETUP, RAST, INTERP, TEX, ZS, ROP, WB,
and DMA.

Shader blocks split at the binary. Software produces code. Hardware
executes it. Neither side does the job of the other side. Every seam is
a format, not a call.

The two sides meet in DRAM.

### 4.2 Component to hardware exercised

- FE exercises nothing directly. It produces records only.
- REC exercises the CS through packets. It exercises the Tile Scheduler
  through pass state. It exercises the copy engine through copy packets.
- COMP exercises XVEs and backends. Bundles and state templates are the
  path. The CS programs them.
- MEM exercises the MMU through page tables. It exercises the copy
  engine through staging copies. It exercises all blocks indirectly.
  Every address they touch is the path.
- SUBMISSION exercises the CS doorbell. It exercises fence and semaphore
  memory. It exercises IRQ.
- WSI exercises the copy engine.

### 4.3 Lavapipe to LAVA-GPU, concept by concept

The command walk in `lvp_execute.c` splits in two. REC does translation
once, at record time. The CS does decode and dispatch in hardware. The
walk itself does not exist. The llvmpipe JIT variant cache becomes the
COMP pipeline cache.

It holds one binary for each stage. The draw module fetch and shade
pipeline becomes VF and XVE dispatches.

`lp_scene` becomes the bin arena. The data structure is the same. The
owner changes. MEM allocates the arena. Hardware appends and reads it.

`lp_rast` tile threads become slices. Slices pull tiles. The thread pool
`lp_cs_tpool` becomes CS workgroup-batch assignment.

Gallivm fused fragment code is unfused. User code goes to XVEs.
Interpolation goes to the rasterizer. Sample work goes to samplers.
Depth and blend go to backends.

## 5. Software-driven flows

**Pipeline creation.** The application creates a pipeline. COMP compiles
stages, with cache lookup first. The bundle and state template go to
DRAM. A staging copy moves them. A frontend record points at the bundle.

No hardware state changes at creation. Change waits for bind in a
command buffer.

**Memory allocation.** The application allocates memory. MEM carves DRAM
and assigns VA. It builds page tables. Tables go to DRAM. They take
effect from the next referencing submission.

Section 2.5 guarantees the order.

**Frame submission.** REC records pass-begin, draws, and barriers. It
records pass-end and fence. Pass-begin carries attachments. It carries
arena base and size from MEM. SUBMISSION copies the buffer to DRAM.

It rings the doorbell. Hardware runs the phases of Top HW section 5.1.
Geometry runs VF, SH-V, PA, SETUP, and BIN into the arena. Tiles then
run through scheduler, slices, backends, and WB. Barrier packets execute
at REC placement points.

A completion interrupt follows. SUBMISSION signals the host fence. It
reclaims the arena and command buffer.

**Texture upload.** The host writes staging. A copy packet moves staging
to a device-local image. Layout conversion happens in the copy engine. A
barrier packet follows. It makes the copy sampler-visible.

CS cache operations give that visibility. Later draws sample the image.

**Present.** WSI acquires a swapchain image. The frame renders into that
image. It can render into a render image instead, with a copy. The copy
engine blits to the scanout surface. The blit is after the render fence.

WSI then presents.

## 6. Software obligations

These invariants are obligations that hardware relies on.

1. **Formats are exact.** Command packets and descriptor entries match
   Top HW section 6 bit-for-bit. Setup record allocation regions also
   match. Page tables and BVH buffers also match. Hardware does not
   validate them.
2. **The early-z flag is a proof.** COMP sets it only under the §2.3
   conditions. Hardware trusts it without condition.
3. **Arenas fit, or passes split.** REC and MEM guarantee arena
   capacity. The pass-begin packet names the arena. It holds setup
   records and bin entries of the pass. Otherwise the pass splits.
   Hardware appends without bounds negotiation.
4. **Barriers stand where Vulkan requires them.** Hardware provides
   barrier operations. Top HW section 5.3 gives them. REC translation of
   application sync primitives chooses placement. A missing barrier is a
   software defect. Its symptoms are hardware symptoms, such as stale L1
   data.

   Stale texture data is another symptom. The contract matches shipping
   GPUs.
5. **Mappings precede use.** Tables stand in DRAM before use. Order
   against the doorbell is fixed. Only then can a submitted packet
   reference the VA.
6. **One context exists.** The stack serializes submissions from all
   host threads. They enter the single hardware stream. Multi-process
   use goes through the host OS and driver. That layer stands above this
   stack. The GPU does not mediate it.

Top HW specifies the hardware of this map. Top Base holds the combined
functional record. That record holds partition and per-block Lavapipe
mapping. It holds data management and flow. It holds the fixed
mechanisms of both files.
