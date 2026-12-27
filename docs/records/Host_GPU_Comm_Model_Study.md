---
kind: landing
date: 2026-12-01
topic: host-gpu-comm-model-study
queue-id: none
blocks: []
supersedes: []
---

# Host↔GPU Communication Model — Verification Study (Intel Xe / AMD amdgpu)

*Study, 2026-11-29. Question posed by the user during the block-decomposition
grill round for the post-sim validation phase: is the proposed LGPU
host↔device communication model the model Intel and AMD actually use?
Checked element by element against primary sources: Intel's open PRMs and
the i915/Xe kernel-driver documentation and source; AMD's amdgpu kernel
documentation and source, and the GPUOpen RDNA 3 MES firmware document.
Vendor-doc pointers are the set collected in
`docs/GPU_Architecture_Docs_Reference.md`.*

## 1. The model as stated

The proposed LGPU communication model has four elements:

1. **Two memory spaces.** Host software and the GPU see *different* memory
   spaces (host/system space vs GPU/device space).
2. **DMA-only bulk transfer.** Bulk data moves between the spaces *only*
   through a DMA/copy engine that can see both spaces.
3. **Register control path.** A second, control-only path exists: a set of
   control registers that live in the GPU's on-die controller (a RISC-V CPU
   running firmware) and are MMIO-mapped into the host's space.
4. **Bidirectional interrupts.** Those control registers can raise
   interrupts in *both* directions — to the host CPU and to the GPU
   controller — to signal events (submission, completion, faults).

Grill 1 of the decomposition phase was ruled (a) — every block a separate
process, all inter-block traffic as formats in one shared DRAM image —
*before* this amendment. The amendment splits the DRAM image in two and
restricts what may cross. This study checks each element against the two
vendors the project has been using as references.

## 2. Intel findings (Xe / i915, GuC)

### 2.1 Memory spaces

Intel discrete GPUs have exactly the two physical memories of element 1:
**SMEM** (system memory) and **LMEM** (device-local memory, DG1/DG2 and
later). But they are not two disjoint address spaces. The GPU has *one*
graphics virtual address space per process — the **PPGTT** (per-process
graphics translation table), plus the shared **GGTT** aperture — and a
buffer object (BO) placed in *either* physical memory is mapped into that
one VA space; placement is a performance/policy choice made by the driver
(TTM), not an accessibility wall. Evidence in the GuC code itself: the
Host↔GuC command-transport buffers may live in SMEM or in LMEM — the
driver's write barrier for the H2G tail update is a plain `wmb()` if the
CT object is in SMEM and a register write if it is in LMEM
([Intel-gfx patch, "Ensure H2G buffer updates visible before tail update",
2021](https://www.mail-archive.com/intel-gfx@lists.freedesktop.org/msg259992.html)).
The GuC reaches its mailboxes through GGTT addresses regardless of which
physical memory backs them (GuC self-config KLVs carry "64 bit Global Gfx
address" of the CT buffers — i915 kernel documentation, *GuC ABI / GuC
Self Config KLVs*, https://docs.kernel.org/gpu/i915.html).

On integrated parts there is no LMEM at all: the GPU works entirely in
system memory, coherent with the CPU's LLC ([PRM], TGL Vols 3/7; project
study `docs/Intel_GPU_Architecture_Overview.md` §1, §5). The two-space
*physical* statement is a discrete-GPU statement; the *virtual* model —
one GPU VA space, placement domains underneath — is what is invariant.

**Who addresses what.** The host CPU addresses system memory directly and
LMEM only through the PCIe BAR mapping (slow; used for upload/readback
fallbacks and debug — the Xe driver falls back to CPU `memcpy` through the
BAR when a tile has no copy engine,
[intel-xe patch, 2026-11-21](https://lore-kernel.gnuweeb.org/intel-xe/20261121182317.48981-32-stuart.summers@intel.com/raw)).
The GPU addresses both memories, but only through its own page tables
(GGTT/PPGTT walked by the GPU's MMU): command streamers DMA ring buffers,
batch buffers and execlists straight out of memory ([PRM]; project study
§2), and shaders/textures/state are likewise fetched from wherever the
PPGTT points — system memory included. There is no requirement that data
be copied into LMEM before the GPU can use it.

### 2.2 Copy engines — and what does *not* use them

Intel has the copy engine of element 2: the **Blitter Engine** (BCS), an
independent engine with its own command streamer ([PRM] TGL Vol 3;
project study §1, §7). In the Xe driver the **migrate layer** runs on a
per-GT migrate engine and "is used to generate jobs which can copy memory
(eviction), clear memory, or program tables (binds)" — i.e. the copy
engine is the *migration and page-table-maintenance* engine: it moves BOs
between VRAM and system memory on eviction/placement changes and writes
page-table updates ([drm/xe kernel documentation, *Migrate Layer*](https://www.kernel.org/doc./html/latest/gpu/xe/xe_migrate.html)).
It is programmed by the kernel driver through its own exec queue; userspace
does not submit to it directly in the normal path.

But element 2's "only" fails on Intel, in three distinct ways:

- **Engines fetch in place.** The render/compute command streamers fetch
  ring and batch buffers, and the EUs fetch instructions, textures and
  data, directly from either physical memory through the PPGTT. A texture
  or command buffer resident in system memory is *read where it sits*
  over PCIe; no blitter pass stages it into LMEM first.
- **The firmware's own mailboxes are memory.** The GuC CT buffers (§2.4)
  are ordinary memory the GuC DMAs; nothing copies them anywhere.
- **The CPU itself is a copy path** through the VRAM BAR (fallback above).

So on Intel the copy engine is the mechanism for *changing placement*,
not the mechanism for *access*. Conflating the two is the model's main
error (see §5).

### 2.3 Control path: MMIO, scratch registers, doorbells

The MMIO register space of element 3 is real and central on Intel: the
whole device register file is BAR-mapped and host-visible — engine
registers, the command streamers' registers, interrupt registers, and
the GuC's registers alike. Two precisions against the model:

- **The registers do not "live in" the firmware controller.** They are the
  register files of the individual engines/IP blocks; the GuC owns only a
  small slice. Submission registers, for example, belong to the command
  streamers (execlist submit port, ring head/tail), not to the GuC.
- **The GuC's register interface is a boot/bootstrap path, not the runtime
  path.** Host↔GuC MMIO communication uses 16 software **scratch
  registers** (0xC180–0xC1B8; Gen11+ adds 0x190240–0x19024C): the driver
  writes an HXG message into them and triggers a GuC interrupt by writing
  a second register (0xC4C8, `HOST2GUC_INTERRUPT`); the firmware writes
  the result back into the action register and the driver polls. The
  kernel documentation states this MMIO mode "is mainly used during
  driver initialization phase to setup the CTB based communication that
  will be used afterwards" (i915 kernel documentation, *GuC-based
  command submission* and *GuC MMIO based communication*,
  https://docs.kernel.org/gpu/i915.html).

**Doorbells.** In the Gen9–11 GuC submission model, each GuC client owns
a **doorbell**: "Doorbells are interrupts to uKernel. A doorbell is a
single cache line (QW) mapped into process space" — the doorbell, the
process descriptor and the workqueue all live in one GEM object in
memory, and the client writes a work item into the memory workqueue and
rings the doorbell to interrupt the GuC firmware
([i915_guc_submission.c, DOC: GuC-based command submission](http://cregit.origin.kernel.org/code/4.13/drivers/gpu/drm/i915/i915_guc_submission.c.html)).
Note the shape: even Intel's "doorbell" of that era is a *memory
location*, not a register in a controller. On Gen12+/Xe, per-client
doorbells were replaced by the CT mechanism of §2.4: the driver updates
the context's LRC tail *in memory* and sends an H2G CT message; the
notify is a single register write (§2.4). Direct (non-GuC) submission
historically used the execlist submit port registers — again engine
registers, written by the host with a pair of context descriptors.

### 2.4 The firmware controller: GuC, and host↔firmware communication

The **GuC** (Graphics microcontroller, on-die since Gen9) is Intel's
analogue of the proposed RISC-V controller, and it does roughly what the
model wants its controller to do: low-latency graphics context
**scheduling** (it is the scheduler in GuC-submission mode), GT power
management, and authentication of the HuC (i915 kernel documentation,
*GuC*; `intel_guc.c` DOC). It is not the only firmware processor: **HuC**
(media), **DMC** (display power), and on DG2+ the **GSC** (security) run
their own firmware — the host-visible control surface is partitioned
among several controllers, not concentrated in one.

Runtime host↔GuC communication is the **CT (Command Transport)**: a pair
of one-directional circular buffers in memory — one H2G (host→GuC), one
G2H (GuC→host) — each with a descriptor holding head/tail/status, carrying
HXG messages (request/event/response). "Buffer based command transport
is a replacement for MMIO based mechanism. It can be used to perform
both host-2-guc and guc-to-host communication"
([patch introducing CT](https://patchwork.kernel.org/project/intel-gfx/patch/20170524121403.73508-1-michal.wajdeczko@intel.com/);
full ABI in i915 kernel documentation, *GuC ABI / CTB based
communication*). The buffers are allocated by the driver as a GEM object
in the GGTT — i.e. **the firmware mailbox lives in memory, addressed in
the GPU's own address space**, exactly the opposite placement from
element 3's "registers in the controller".

**Signalling, both directions (element 4).**

- *Host → GuC:* after writing an H2G message and updating the descriptor
  tail, the driver calls `intel_guc_notify()`, which writes
  `GUC_SEND_TRIGGER` to the GuC's notify register — "the FW currently
  treats all values the same way (H2G interrupt)" (`intel_guc.c`,
  drivers/gpu/drm/i915/gt/uc/). So host→firmware *is* an interrupt, but
  it is raised by a one-dword register write whose only job is notify;
  the payload travelled through memory.
- *GuC → host:* the GuC raises a hardware interrupt to the host (part of
  the GT interrupt complex delivered to the CPU as a PCIe MSI); the
driver's GuC interrupt handler then drains the G2H CT buffer — context
  registration/deregistration responses, scheduling notifications, fault
  and error events arrive as G2H messages, woken by the interrupt, not
  carried in registers (i915 kernel documentation, *GuC-based command
  submission*: every register/deregister/schedule operation completes
  via "the corresponding G2H"). Engine-level events that do not involve
  the GuC (context-switch interrupts from the CS in execlist mode,
  MI_USER_INTERRUPT from a batch, page faults) likewise reach the host
  as device interrupts, with detail in memory (context state, fault
  registers/buffers), not in a controller register file.

**Verdict preview for Intel:** the *topology* of the model (two physical
memories, a copy engine, an MMIO control path, a firmware scheduler,
interrupts both ways) is Intel's topology. The *placement* claims are
not: the mailbox is in memory, the registers belong to the engines, and
the copy engine is not the only — or even the main — way data crosses
between the memories.

## 3. AMD findings (amdgpu: SDMA, doorbells, IH, MES, PSP)

### 3.1 Memory spaces

AMD names the placements **memory domains**, and the amdgpu documentation
lists them explicitly ([amdgpu kernel documentation, *Core Driver
Infrastructure — Memory Domains*](https://www.kernel.org/doc/html/v6.6/gpu/amdgpu/driver-core.html)):

- `AMDGPU_GEM_DOMAIN_CPU` — system memory *not* GPU-accessible;
- `AMDGPU_GEM_DOMAIN_GTT` — "GPU accessible system memory, mapped into
  the GPU's virtual address space via gart. Gart memory linearizes
  non-contiguous pages of system memory, allows GPU access system memory
  in a linearized fashion";
- `AMDGPU_GEM_DOMAIN_VRAM` — local video memory (on APUs, carved out of
  system RAM by the BIOS);
- `AMDGPU_GEM_DOMAIN_DOORBELL` — an MMIO region (§3.3);
- plus on-chip domains (GDS/GWS/OA).

So AMD, like Intel, has **one GPU virtual address space per process**
(GPUVM — "the GPU's MMU… These allow the GPU to remap VRAM and system
resources into GPU virtual address spaces", [amdgpu glossary](https://www.kernel.org/doc/html/next/gpu/amdgpu/amdgpu-glossary.html)),
under which both physical memories appear. The **GART** (Graphics
Address Remapping Table) is the GPUVM page table that "remaps system
resources (memory or MMIO space) into the GPU's address space so the GPU
can access them" (glossary). A buffer in GTT is not copied anywhere for
the GPU to use it: the GPU's memory hubs (GMC/MMHub/GFXHub) translate and
fetch it over PCIe on demand. As on Intel, the two-space split is
physical (and collapses on APUs, where VRAM is a system-RAM carve-out);
the programming model is placement within one VA space.

### 3.2 SDMA — and what does *not* use it

**SDMA (System DMA)** is AMD's copy engine, present in multiple
instances: "a multi-purpose DMA engine. The kernel driver uses it for
various things including paging and GPU page table updates. It's also
exposed to userspace for use by user mode drivers (OpenGL, Vulkan,
etc.)" ([amdgpu driver-core documentation](https://www.kernel.org/doc/html/v6.6/gpu/amdgpu/driver-core.html)).
"Paging" is TTM placement migration — moving buffer objects between
VRAM and GTT under memory pressure — and SDMA also writes GPU page-table
entries (the driver's `vm_pte_funcs` are SDMA functions). SDMA engines
are programmed through their own ring buffers and doorbells (§3.3), by
the kernel driver and, as a userspace copy queue, by UMDs. This matches
element 2's copy engine precisely — including the property that it sees
both spaces, since its rings address GPU VA, which spans VRAM and GART.

And again, "only" fails:

- **Every engine fetches in place.** Command processors fetch ring
  buffers and follow **IB (Indirect Buffer)** pointers: "the hardware
  will then follow the pointer and execute the commands in the memory"
  (driver-core documentation, *IB*). Rings and IBs may sit in VRAM or in
  GTT system memory; shaders read textures from either domain through
  GPUVM. No SDMA staging pass is involved in normal execution.
- **Queue state is memory.** User-queue ring buffers, rptr/wptr buffers
  and MQDs all live in GPU-accessible memory (§3.4).
- **The CPU reaches VRAM through its BAR** (the driver maps buffer
  objects for CPU access — `amdgpu_bo_kmap`/`kptr`, driver-core
  documentation), a slow but real non-DMA data path.

### 3.3 Control path: MMIO BARs and the doorbell aperture

AMD's register space is PCIe-BAR MMIO, like Intel's: engine registers
(programmed by the kernel driver), plus a **dedicated doorbell
aperture** — a separate BAR region whose slots are assigned per queue
and per IP. The kernel's doorbell assignment table gives the flavour:
slots for KIQ/HIQ/DIQ, the MEC compute rings, user queues, the GFX ring,
both SDMA engines, the **IH**, and VCN — 64-bit doorbells in a 2 KB
assignment space on the Vega-era map (`AMDGPU_DOORBELL64_*` assignments,
drivers/gpu/drm/amd/amdgpu/amdgpu.h lineage). The doorbell domain is a
first-class memory domain in the driver (`AMDGPU_GEM_DOMAIN_DOORBELL`,
"an MMIO region for signalling user mode queues").

**What a doorbell write signals.** For user queues the kernel
documentation is exact: "A doorbell is a piece of one of the device's
MMIO BARs which can be mapped to specific user queues. When the
application writes to the doorbell, it will signal the firmware to take
some action. Writing to the doorbell wakes the firmware and causes it
to fetch the wptr and start processing the packets in the queue"
([amdgpu kernel documentation, *User Mode Queues*](https://docs.kernel.org/next/_sources/gpu/amdgpu/userq.rst.txt)).
Note the division of labour, identical to Intel's CT: the *data* (the
ring, the wptr value in its memory buffer) lives in memory; the doorbell
write is a pure wake-up. For kernel-owned rings the same pattern holds
with the roles reduced: software updates the ring's wptr (via the
wptr register or the doorbell, per engine) and the engine starts
fetching ([amdgpu kernel documentation, *Ring Buffer*](https://docs.kernel.org/next/gpu/amdgpu/ring-buffer.html)).
Doorbells are also used in the reverse housekeeping direction: on
SOC15+ the *driver* returns the IH ring's read pointer to the IH block
through a doorbell (the "selfring" doorbell aperture programmed by
NBIO — `nbio_v7_7_enable_doorbell_selfring_aperture`,
`nbio_v7_7_ih_doorbell_range`, drivers/gpu/drm/amd/amdgpu/nbio_v7_7.c).

### 3.4 Firmware controllers: PSP, MES, CP microcontrollers — and interrupts (IH)

AMD does not have one on-die controller; it has a *population* of them,
and the driver-core documentation lists the load-bearing ones
([driver-core, *GPU Hardware Structure*](https://www.kernel.org/doc/html/v6.6/gpu/amdgpu/driver-core.html)):

- **PSP (Platform Security Processor)** — "handles security policy for
  the SoC and executes trusted applications, and validates and loads
  firmwares for other blocks." It is the root of the boot chain: every
  other firmware (CP, SDMA, MES, RLC…) is authenticated and loaded
  through it.
- **CP microcontrollers (PFP, ME, CE, MEC)** — "The firmware that runs on
  these microcontrollers provides the driver interface to interact with
  the GFX/Compute engine." MEC controls the compute queues.
- **MES (MicroEngine Scheduler)** — RDNA 3's scheduling firmware:
  "MES firmware is responsible for the scheduling of the graphics and
  compute work on the AMD RDNA 3 GPUs", working with the **Queue
  Manager** hardware that maps user queues onto hardware queue slots
  ([GPUOpen, *AMD MES firmware* document](https://gpuopen.com/amd-gpu-architecture-programming-documentation/);
  driver-core: MES is "a new engine for managing queues"). MES is the
  closest AMD analogue of the GuC and of LGPU's proposed RISC-V
  controller — and notably it schedules *queues described by memory
  structures* (MQD → HQD), it does not hold queue state in registers.
- **SMU** (power management microcontroller) and **RLC** (GFX power)
  complete the set.

**Host↔firmware communication** uses the same two ingredients as Intel,
assembled per controller:

- *Queues + doorbells* for the scheduling path (above): the **KIQ**
  (Kernel Interface Queue) is "a control queue used by the kernel driver
  to manage other gfx and compute queues" (driver-core) — a memory ring
  consumed by CP/MEC firmware, through which the kernel asks firmware to
  map/unmap queues.
- *Register mailboxes + memory rings* for the PSP: the driver talks to
  the PSP bootloader through the **C2PMSG** mailbox registers — it
  writes the firmware address to `C2PMSG_36` and the command
  (`PSP_BL__LOAD_SYSDRV` / `LOAD_SOS`) to `C2PMSG_35`, then polls for the
  response (`psp_v3_1.c`, drivers/gpu/drm/amd/amdgpu/). Runtime PSP GFX
  commands use a hybrid defined in `psp_gfx_if.h`: a small block of
  "SRBM-to-PSP mailbox registers (total 8 registers)" holding a
  command/response dword and the *write/read pointers of two rings in
  memory* (the RBI and GPCOM rings), whose addresses the registers
  carry — registers as the doorbell, memory as the mailbox, again
  ([psp_gfx_if.h](https://git.embedded.cherry.de/jaguar-linux.git/tree/drivers/gpu/drm/amd/amdgpu/psp_gfx_if.h?id=f8b2cce430d92ec927915ba4bc8088fe99659dbc)).

**Interrupts (element 4).** AMD centralises device→host interrupts in a
dedicated IP the model does not have: **IH (Interrupt Handler)** —
"the interrupt controller on the GPU. All of the IPs feed their
interrupts into this IP and it aggregates them into a set of ring
buffers that the driver can parse to handle interrupts from different
IPs" (driver-core). The flow: an IP raises an interrupt → IH writes an
interrupt-vector entry into an IH ring buffer *in memory* (with
additional dedicated IH rings for page-migration/translation-fault
logging — `AMDGPU_DOORBELL64_IH_RING1/RING2` assignments) → IH raises a
PCIe **MSI/MSI-X** to the host → the driver's IRQ handler parses the
ring and dispatches per source ([driver-core, *Interrupt Handling*](https://www.kernel.org/doc/html/v6.6/gpu/amdgpu/driver-core.html)).
GPUVM page faults arrive this way, as IH entries, not as register
reads. Host→device signalling is the doorbell/MMIO writes of §3.3 —
including, on the firmware side, doorbell writes that *interrupt the
MES/CP firmware* to wake it. So AMD matches element 4's bidirectionality
with the same correction as Intel: one direction is a true CPU
interrupt (MSI) whose payload is a memory ring; the other is a register
write that functions as an interrupt to on-die firmware.

## 4. Verdict table

| # | Model element | Intel (Xe/i915 + GuC) | AMD (amdgpu) | Verdict |
|---|---|---|---|---|
| 1 | Host and GPU see different memory spaces | Two physical memories (SMEM/LMEM) on discrete parts, but **one** GPU VA space (GGTT/PPGTT) spans both; placement is policy. Integrated parts: one physical memory. | Two physical memories (GTT system RAM / VRAM) on discrete parts, but **one** per-process GPU VA space (GPUVM + GART) spans both. APUs: VRAM is a system-RAM carve-out. | **Matches both, with a correction:** the split is physical *placement* inside a single device address space, not two disjoint address spaces. |
| 2 | Bulk transfer between spaces **only** by a DMA/copy engine that sees both | Blitter/copy engine (BCS; Xe migrate engine) does migration, clears and page-table updates — and sees both spaces via its VM. **But** CS/EUs fetch commands, textures, state in place from either memory via the PPGTT; GuC mailboxes are memory; CPU copies via the VRAM BAR as a fallback. | SDMA does paging (TTM migration) and GPU page-table updates, is userspace-exposed — and sees both spaces via GPU VA. **But** CP follows IB pointers and all engines fetch in place from VRAM or GTT via GPUVM; queue state is memory; CPU reaches VRAM via its BAR. | **Matches neither as stated.** The copy engine exists and does exactly the stated job *for placement migration*; the "only" is false on both — direct MMU-mediated access to host space is the normal execution path. |
| 3 | Control registers live in the on-die firmware controller, MMIO-mapped to the host | MMIO BAR register space is real and total, but registers belong to the **engines/IPs**, not the GuC. The GuC's own register interface (16 scratch registers + interrupt trigger) is a **boot-time** path, explicitly replaced at runtime by memory CT buffers. Legacy GuC doorbells were cache lines *in memory*. | MMIO BARs real (engine registers + a dedicated **doorbell aperture**). Firmware controllers have small register mailboxes (PSP C2PMSG / SRBM-to-PSP), but runtime control traffic is memory rings + doorbells (user queues, KIQ, PSP RBI/GPCOM rings). | **Matches both in shape, wrong in placement.** An MMIO control path exists on both; but the centre of gravity is *memory-resident control structures*, with registers demoted to notify/doorbell duty — and the register file belongs to the device, not to the firmware CPU. |
| 4 | Control registers raise interrupts in both directions (submission, completion, faults) | Host→GuC: register write (`GUC_SEND_TRIGGER` to the notify register) raises an **H2G interrupt** in the firmware — after the payload was queued in memory. GuC→host: GuC/engine events raise a PCIe **MSI**; payload (G2H messages, context/fault detail) is read from memory. Faults arrive as interrupt events + memory/register detail. | Host→firmware/engines: **doorbell writes** wake MES/CP firmware and start queue fetch. Device→host: the **IH** block aggregates all IP interrupts into memory rings and raises **MSI/MSI-X**; page faults are IH ring entries. | **Matches both in substance, with mechanism corrections.** Both directions exist and carry exactly the stated event classes — but the device→host direction is an interrupt *aggregator + memory ring + MSI*, not a register in the controller; and the host→device "interrupt" is a doorbell/notify register write, with payload always in memory. |

## 5. Differences and omissions that matter for LGPU

Ordered by how much they would change the LGPU design if ignored.

**D1. The GPU MMU's reach into host memory is the main data path, not an
exception.** On both vendors, the device address space spans host and
device memory, and command buffers, rings, descriptor/state tables,
textures and shader data are routinely fetched *in place* from host
memory. Element 2 as stated would forbid the Command Streamer from
fetching a command buffer out of host DRAM and force an explicit DMA
staging of every upload. LGPU's HW/SW contract already puts command
buffers, the bin arena, descriptor tables and shader bundles in DRAM
formats (HW architecture §6) — the open decision the model must make
explicit is: *which* DRAM, and may GPU blocks read host DRAM in place?
Both vendors answer "host DRAM, in place, via the GPU MMU"; the copy
engine is reserved for placement migration and page-table maintenance.
If LGPU deliberately wants DMA-only crossing, that is a *deviation* from
both references, with real costs (upload latency, staging memory, a
placement manager in the host driver) — it should be ruled as a
deviation, not assumed as the vendor model.

**D2. The firmware mailbox lives in memory; registers are just the
doorbell.** Intel replaced register mailboxes with CT buffers after
Gen9 boot experience; AMD's PSP interface is registers *pointing at*
memory rings; AMD user queues are memory rings + an MMIO doorbell slot.
Convergent design: a small notify register (or doorbell slot) + a
circular buffer pair in memory with head/tail descriptors, in the
device's address space. For LGPU's RISC-V controller this means the
MMIO register file should be designed as *notify + a few boot/config
registers*, and the submission/completion protocol should be a
CT-buffer-like mailbox in DRAM — which is also exactly what the ruled
grill-1(a) "formats in DRAM" position would have produced. Element 3's
register-centric version would not scale to queue state, scheduling
policy, or per-context data.

**D3. Completion is signalled in memory; interrupts only wake.** Both
vendors write completion state into memory — fences/semaphores
(MI_SEMAPHORE / MI_STORE_DATA on Intel; fence writeback addresses on
AMD rings), rptr writeback locations, G2H/IH records — and use
interrupts (often coalesced) purely to wake the consumer. A design in
which "control registers raise interrupts" carry completion will
reinvent this badly; LGPU should specify memory fence/semaphore objects
plus an interrupt as the completion mechanism from the start.

**D4. There is a dedicated interrupt-aggregation function.** Hundreds of
engine interrupt sources cannot each be a controller register bit that
"raises an interrupt". AMD built a whole IP for it (IH: aggregate →
memory ring → one MSI); Intel has the GT interrupt controller complex
feeding one MSI, with the GuC originating its own G2H events. In LGPU
terms this function has to live *somewhere*: either a small IH-like
ASIC block in front of the RISC-V controller (which also fields engine
interrupts on the device side), or the RISC-V firmware polls/aggregates
engine status itself. The proposed model should name which — it is a
block-level decision, and it interacts with the HW functional grouping
this phase is validating.

**D5. The "controller" is a population, and boot/security is its own
job.** Intel: GuC + HuC + DMC + GSC. AMD: PSP (validates and loads *all*
other firmware, owns the security policy) + SMU (power) + CP
microcontrollers + MES + RLC. LGPU's single RISC-V controller is a
legitimate v1 simplification — but two functions in the vendors'
population do not disappear when merged: (a) **authenticated firmware
loading / boot chain** (PSP's raison d'être; Intel loads GuC firmware
via DMA and authenticates it before the GuC runs), and (b) **power
management** as a separate always-on domain (SMU/DMC). The LGPU model
should state where boot/auth and power live, even if the answer is
"the same RISC-V, v1".

**D6. Doorbells are numerous, per-queue, and not kernel-only.** AMD
assigns doorbell slots per queue per IP and maps the doorbell BAR into
*user processes* so UMDs submit without syscalls (user queues); Intel's
legacy GuC doorbell was likewise a client-owned cache line. If LGPU
ever wants user-mode submission, the MMIO/doorbell space must be
page-granular and per-queue assignable from the start. For v1 this only
needs the *address-space layout* reserved, not the feature.

**D7. The host CPU also "sees both spaces".** On both vendors the CPU
can read/write device memory through the (resizable) VRAM BAR — used
for small uploads, readback, debug, and as the Xe driver's no-copy-
engine fallback. Element 2's "only the DMA engine sees both" is false
for the CPU as well. For the LGPU *model* this matters at validation
time: the host processes in the block decomposition will be tempted to
use exactly this path (it is what the sim phase's identity memory map
already does); the design should say whether BAR-style host access is
in-contract or a modelling shortcut.

**D8. What the model gets right, and should keep.** Two physical
memories with a placement manager (element 1, corrected); a real copy
engine as the migration mechanism, programmed by the driver and usable
by userspace (element 2, minus "only"); an on-die firmware scheduler as
the submission authority (GuC/MES ≅ the RISC-V controller — this is the
strongest match in the whole model, and both vendors converged on it
after starting with host-driven submission); MMIO doorbell/notify as
the wake-up mechanism (elements 3/4, corrected); interrupts in both
directions for submission/completion/fault (element 4). The model's
skeleton is the vendors' skeleton. Its errors are all of one kind:
it puts in registers and in the copy engine things the vendors
learned to put in memory and in the MMU.

## 6. Sources

Intel:
- i915 kernel documentation — *GuC*, *GuC-based command submission*
  (scratch registers, CTBs), *GuC ABI* (HXG, MMIO and CTB communication,
  CTB descriptors, self-config KLVs), *HuC*: https://docs.kernel.org/gpu/i915.html
- `intel_guc.c` (GuC role; `intel_guc_notify()` — notify-register write
  as H2G interrupt) and `intel_guc_ct.c` (CT write/barrier), in
  drivers/gpu/drm/i915/gt/uc/; CT introduction patch:
  https://patchwork.kernel.org/project/intel-gfx/patch/20170524121403.73508-1-michal.wajdeczko@intel.com/
- `i915_guc_submission.c`, DOC comment (doorbell = cache line in memory;
  workqueue; scratch registers):
  http://cregit.origin.kernel.org/code/4.13/drivers/gpu/drm/i915/i915_guc_submission.c.html
- H2G barrier patch (CT buffers in SMEM vs LMEM):
  https://www.mail-archive.com/intel-gfx@lists.freedesktop.org/msg259992.html
- drm/xe kernel documentation — *Migrate Layer* (copy/clear/bind jobs on
  the migrate engine): https://www.kernel.org/doc./html/latest/gpu/xe/xe_migrate.html
- Xe CPU-copy fallback patch (BAR memcpy when no copy engine):
  https://lore-kernel.gnuweeb.org/intel-xe/20261121182317.48981-32-stuart.summers@intel.com/raw
- Intel PRMs (TGL Vols 3/4/7/9) via the project study
  `docs/Intel_GPU_Architecture_Overview.md` (engines and their own
  command streamers; command streams in memory; integrated = system
  memory + LLC coherence).

AMD:
- amdgpu kernel documentation — *Core Driver Infrastructure* (IP list:
  GMC, IH, PSP, SDMA, CP/MEC/MES, RLC; IB; memory domains incl. GTT and
  DOORBELL; buffer objects; Interrupt Handling / MSI):
  https://www.kernel.org/doc/html/v6.6/gpu/amdgpu/driver-core.html
- amdgpu glossary (GART, GPUVM, GTT):
  https://www.kernel.org/doc/html/next/gpu/amdgpu/amdgpu-glossary.html
- amdgpu kernel documentation — *User Mode Queues* (ring/wptr/rptr in
  memory; doorbell = MMIO BAR slot; write wakes firmware):
  https://docs.kernel.org/next/_sources/gpu/amdgpu/userq.rst.txt
- amdgpu kernel documentation — *Ring Buffer*:
  https://docs.kernel.org/next/gpu/amdgpu/ring-buffer.html
- GPUOpen — *AMD MES firmware* (RDNA 3 scheduling architecture; MES +
  Queue Manager): https://gpuopen.com/amd-gpu-architecture-programming-documentation/
- `psp_gfx_if.h` (SRBM-to-PSP mailbox registers; RBI/GPCOM rings):
  https://git.embedded.cherry.de/jaguar-linux.git/tree/drivers/gpu/drm/amd/amdgpu/psp_gfx_if.h?id=f8b2cce430d92ec927915ba4bc8088fe99659dbc
- `psp_v3_1.c` (C2PMSG mailbox flow for firmware loading), via Bootlin:
  https://fossd.anu.edu.au/linux/v6.11-rc6/source/drivers/gpu/drm/amd/amdgpu/psp_v3_1.c
- `nbio_v7_7.c` (doorbell aperture, IH doorbell range, IH selfring),
  drivers/gpu/drm/amd/amdgpu/; doorbell assignment table
  (`AMDGPU_DOORBELL64_*`), drivers/gpu/drm/amd/amdgpu/amdgpu.h lineage.

Project references: `docs/GPU_Architecture_Docs_Reference.md`,
`docs/GPU_Architecture_Specs_and_Lavapipe_Mapping.md`,
`docs/Intel_GPU_Architecture_Overview.md`,
`docs/LAVA-GPU_HW_Architecture.md`.
