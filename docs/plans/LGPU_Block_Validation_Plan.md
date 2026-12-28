# LGPU Block Validation — Execution Plan

Status: ruled 2026-11-29. This plan executes the phase that follows
the Mesa LGPU sim phase (`docs/plans/Mesa_LGPU_Sim_Plan.md`, closed — see
`docs/records/Mesa_LGPU_Sim_Phase_Summary.md`): where the sim phase proved
the Xlgpu ISA executes real shaders inside llvmpipe's monolith, this
phase takes llvmpipe apart. Every block of the hardware diagram
(`docs/spec/top/LAVA-GPU_HW_Architecture.md`, diagram v2) is built as its own
C/C++ program, the blocks are wired together only through the
interfaces the hardware design claims exist, and the existing
workloads are run end-to-end through the resulting pipeline. The
Python FL / PyMTL3 stages of `docs/plans/LGPU_Implementation_Plan.md`
remain deferred; this phase's outputs (per-block function lists,
interface formats) are their specification input.

## 0. Goal, deliverables, non-goals

**Goal:** validate two claims of the architecture, by construction:

1. **The SW/HW partition is feasible** — the six host components,
   the firmware, and the shader programs, as divided by
   `docs/spec/top/LAVA-GPU_SW_Architecture_and_Mapping.md`, can between them
   run the full stack with no function left homeless and no hidden
   cross-boundary dependency.
2. **The HW functional grouping is feasible** — each hardware
   block's function set is self-contained at the diagram's cut
   lines: a block consumes only its specified inputs and produces
   only its specified outputs.

**Deliverables (the phase's product, beyond the running system):**

- the **exact function list each block must implement**, written
  per block at M6 from what the block actually grew;
- the **interface formats** between blocks, pinned as they are
  built (HW doc §6 formats are consumed as-is; new inter-block
  formats are documented in the same style);
- a phase report, including any **grouping findings** — places
  where a llvmpipe fusion proved load-bearing and the diagram's
  cut could not be made without moving a function across it
  (G6: reported, not worked around).

**Non-goals:** performance and timing (no cycle claims anywhere);
the memory hierarchy (transparent this phase, §2); preemption and
error recovery (out by G3/D4); tessellation and query workloads
(the gate set exercises neither TG nor QRY — their function lists
are derived from the HW/SW docs and the seam table, and are marked
*unexercised* in the M6 lists rather than silently implied);
multi-context anything.

## 1. Basis — the ruled decisions

These are decisions, taken in the 2026-11-29 grill round and the
studies it commissioned. The plan executes them; it does not
re-open them.

| # | Decision |
|---|---|
| G1 | **Process isolation.** Every block is a separate process. Host SW and GPU blocks see **different memory spaces**. The DMA/Copy Engine — the one block that sees both spaces — is the only bulk data path between them. A second, control-only path exists: control registers internal to the GPU controller, MMIO-mapped to the host, able to raise interrupts in both directions. |
| G2 | **Vendor comm model + placement policy** (per `docs/records/Host_GPU_Comm_Model_Study.md`). In-place fetch through the GPU MMU is legal for GPU blocks — a block may read a structure where it sits in either placement; the copy engine is the *migration* mechanism, not the access mechanism. MEM places bulk data in GPU space by policy (Copy Engine migrates it); control structures may live in either space. The firmware mailbox is a **CT-style circular-buffer pair in GPU DRAM** (H2G/G2H, descriptor head/tail/status, Intel GuC CT shape). MMIO is reduced to doorbell/notify + boot/config registers. Completion is signalled **in memory** (fences, completion records); interrupts only wake the consumer. |
| G3 | **Full EXEC in firmware.** Submission consumption, command-packet parsing, D1 phase orchestration (geometry phase → tile phase), the D2 cost-ordered pull queue, D3 compute/graphics interleave at tile/workgroup-batch quanta, and fence/completion handling are firmware: C cross-compiled to RISC-V, running on Spike (branch `lgpu-dev`). Error recovery and preemption are out (D4: one context, no preemption). |
| G4 | **Interrupt-ready register file, polled this phase.** The register file is specified with pending/mask/status semantics. The firmware waits only through a HAL (poll implementation this phase); the host waits via OS events. **Interrupt aggregation lives in the firmware** (per-block doorbell/status bits in the register file; no separate aggregator block — the diagram has none). A later phase may swap poll for true interrupts without touching interfaces or firmware logic above the HAL. |
| G5 | **SH engine = the sim's C interpreter; Spike = checker.** The SH block's execution engine is the sim phase's warp interpreter (`lp_lgpu_interp.c`), extracted from the Mesa fork into a standalone block program. The Xlgpu Spike is the differential checker — per-shader directed differentials in the S2–S5 pattern (scalar captures, tex/SFU suites) — not the executor. |
| G6 | **Cuts at the diagram's boundaries everywhere.** Geometry Front-End = VF·TG·PA·SETUP; Binning+Rasterizer = BIN·RAST·INTERP; Render Backends = ZS·ROP·WB; TEX its own block; Copy Engine its own block; RT = traversal only. llvmpipe is reused at **algorithm granularity** (setup math, stamp walking, coefficient evaluation, sampling code), not at module granularity. A fusion that proves load-bearing is a grouping finding for the report. |
| G7 | **TEX asynchronous, synchronization implicit only.** TEX is its own process. A tex send parks the issuing warp while other warps run — tex is a suspension cause beside `bar.wg` in the interpreter's resumable machinery. There is **no tex.sync instruction** (ADR-0003, scoreboard interlock with no wait instructions, stands): reading a register with a pending tex result parks the warp; `bar.wg`, scoped fences, and `endpgm` implicitly drain outstanding tex *stores*; a full per-warp outstanding queue parks at issue. Memory-model clause (to the ISA spec at M6): a warp's own tex store is not visible to its own later loads until a sync point intervenes (Vulkan image-coherence rule). |
| G8 | **Full scope, including RT.** The RT sign-off workload is `tests/workloads/rtquery.c` against golden md5 `dd9cc4b60f89f4252fea3680d620ca70` (`docs/plans/RT_Demo_Selection.md`). AS build is **not** RT-block hardware: it lands in SW (REC/COMP issue the build, MEM owns AS storage/scratch) with the LBVH kernels executing as SH-C compute dispatches on the SH block. The RT block is **traversal-only**, reached from SH by tex-class async sends under the G7 model; its input is a built BVH in GPU DRAM in the frozen Lavapipe format (HW doc §6.6). |

Standing rulings this phase inherits without restating: D1–D5
(phase-separated binning; pull queue, cost-ordered; tile/batch
interleave quanta; one context; 512 KB color + 128 KB depth tile
budgets), ADR-0012 (SFU contract), ADR-0013 (descriptor handles),
ADR-0014 (`setrecon.far`, FS param map).

## 2. The machine being built (model configuration)

- **Two memory spaces, one backing store each.** Host space holds
  host-SW structures; GPU space holds everything HW doc §6 calls
  DRAM content (command buffers, bin arena, descriptor tables,
  page tables, shader bundles, textures, render targets, AS
  buffers, the CT mailbox). Each space is a single backing store
  that the processes seeing that space map. The MMU is not
  modelled (G2): a GPU-space address is an offset into the GPU
  backing store, and in-place fetch is a read from it. Page-table
  *formats* (HW doc §6.4) are still built by MEM — the tables are
  data the phase produces and checks, even though no walker
  consumes them yet.
- **Tile buffers are plain regions of GPU space.** No tile SRAM
  is modelled; ZS/ROP read-modify-write the tile region directly,
  WB streams it to the target image at tile end. The D5 budgets
  remain the sizing rule for the regions.
- **Replication follows HW doc §7 as configuration.** Slice blocks
  replicate ×`NUM_SLICES` (default 5), Xe-core blocks
  ×`CORES_PER_SLICE` (default 4). The model's replication counts
  are fixed at M0 as an implementation parameter of the harness
  (the gates must pass at the chosen counts; the counts are not
  a ruling).
- **One context, two queues** (render/compute + copy), per D4.
- **No native fallback.** Unlike the sim phase — where a shader
  outside the translator's subset declined to the native JIT —
  the block pipeline has no native path behind it. A decline is
  unimplemented subset: milestone work, never a silent pass.
  Every gate audits translation counts and block-traffic counts
  for the same reason (the sim phase's false-green lessons:
  cold-cache numbers, decline audits, never trust the picture).

## 3. Shared infrastructure (built first, M0)

Nothing block-specific starts until these exist:

1. **Process harness + transport.** A supervisor that launches
   the block processes, wires their channels, and tears the
   system down deterministically. Transport rule, from G1/G2:
   payloads live in the owning space's backing store; a message
   between blocks in the same space is a descriptor + doorbell
   flag, never a payload copy; a payload that must change spaces
   goes through the DMA block, full stop. Channels to and from
   the firmware Spike are the special case (§3.5).
2. **The two backing stores + space maps.** Allocation of both
   stores, the offset discipline per space, and the per-process
   map (each process maps exactly the spaces it may see: host
   processes → host space; GPU blocks → GPU space; DMA → both;
   firmware Spike → GPU space + register page).
3. **Register file + doorbell mechanics.** The register file is
   a small shared page: internal to the controller, MMIO to the
   host (G1), specified with pending/mask/status semantics (G4).
   Contents at minimum: boot/config registers, the CT mailbox
   doorbells (H2G notify, G2H notify), per-block doorbell/status
   bits for firmware aggregation, and the completion-interrupt
   notify. A doorbell write is a value write + a wake (OS event
   for native processes; a register-page flag for the Spike,
   observed through its HAL poll).
4. **DMA block's copy service.** The Copy Engine process in its
   minimal, load-bearing form: copy jobs (buffer↔buffer,
   buffer↔image with pitch/layout conversion, fills) submitted
   as packets on the copy queue, completion events to the
   firmware. Every cross-space byte in the phase moves through
   this service, so it lands in M0 even though its full gate is
   M4.
5. **Spike platform for the firmware.** The `lgpu-dev` Spike
   gains a platform, not core changes: an **mmap-backed DRAM
   window** (the GPU backing store mapped as the firmware's
   memory — this is what makes in-place fetch and the in-memory
   CT mailbox real rather than simulated), the **register page**
   mapped at a fixed MMIO address, and a boot path that loads
   the firmware ELF and releases it on the host's boot-register
   write. The firmware's HAL (G4) is the only firmware code that
   touches the register page's wait mechanics.
6. **Checker harness.** The S2–S5 differential pattern as a
   reusable tool: run a shader (or shader fragment) on the
   Xlgpu Spike from the same DRAM-resident bundle the pipeline
   used, compare scalar captures against the SH block's results.
   Gates name the differentials they require; the harness makes
   them one command.

## 4. Block inventory

Classes and codes are the partition report's (S shader / A ASIC /
C control). "Source" is where the implementation comes from in
Mesa 26.3.1 — algorithm granularity per G6.

| Block | Class | Process form | Implementation source |
|---|---|---|---|
| FE (Vulkan frontend) | C | host native | lavapipe `lvp_*` frontend: objects, state, capability tables |
| REC (recorder) | C | host native | New packet emission in the `lvp_execute.c` translation role — records HW §6.1 packets directly (the recorded bytes *are* the hardware format) |
| COMP (compiler) | C | host native | SPIR-V→NIR (lavapipe toolchain) → the sim phase's scalar NIR→Xlgpu translator (`lp_lgpu_nir.c`, extracted); state template + early-z analysis per SW doc §2.3 |
| MEM (memory manager) | C | host native | New, per SW doc §2.4: allocator over GPU space, VA/page-table construction, arena policy (one arena per in-flight pass, pass splitting), staging policy (G2 placement) |
| SUBMISSION (EXEC, SW half) | C | host native | New, per SW doc §2.5: pin/copy command buffers into GPU space (via DMA), page-table ordering, CT H2G enqueue + doorbell, completion service, reclamation |
| WSI | C | host native (in the workload harness) | The offscreen demo harness's present = PNG writeout, as in the sim workloads; swapchain negotiation out of scope |
| EXEC — Command Streamer + Tile Scheduler | C (firmware) | **Spike process** (RISC-V firmware ELF) | New C firmware (G3). No Mesa counterpart exists — llvmpipe's equivalent decisions are smeared across its host driver; the firmware is the phase's one genuinely new component |
| Copy Engine (DMA) | A | GPU native process | Job semantics from llvmpipe's copy paths (`lp`/lvp buffer↔image copy + layout conversion code), re-homed behind the copy-queue packet interface |
| Geometry Front-End (VF·TG·PA·SETUP) | A | GPU native process, ×slices | draw module: vertex fetch/format decode (`draw_pt_fetch` + format tables), primitive assembly/clip/cull/viewport (`draw` PA stages), setup math (edge equations, planes — `lp_setup` / rasterizer setup code). TG: subdivision generator per HW §3.1 (derived; unexercised by gates) |
| Binning + Rasterizer (BIN·RAST·INTERP) | A | GPU native process, ×slices | `lp_rast` tile walking + `lp_scene` bin structures at algorithm granularity: bin-list walk, stamp coverage from edge equations, HiZ reject, interpolant evaluation (a0 + dadx·x + dady·y, perspective-corrected — the gallivm plane math the sim already replicated exactly). BIN's write side is driven from the Geometry Front-End stream; its read side lives here; the arena is the medium (HW §3.1/§3.2 split) |
| SH — Xe Vector Engines (SH-V·SH-F·SH-C) | S | GPU native process, ×cores | The extracted C warp interpreter (G5) + its launch machinery: per-stage dispatch (VS/FS/CS), SLM as a GPU-space region per workgroup, `bar.wg` via the resumable scheduler, tex/RT sends as suspension causes (G7) |
| TEX (samplers) | A | GPU native process, ×cores | gallivm sampling behind the block interface: `lp_build_sample_soa_code` semantics (the sim's JIT-wrapper service, re-homed into the TEX process) — filtering arithmetic is gallivm's by construction, as in S3; address generation, LOD/rho from quad context carried in the request, format conversion |
| Render Backends (ZS·ROP·WB) | A | GPU native process, ×slices | The fused stamp-commit logic of `lp_rast`/gallivm's FS epilogue, unfused per G6: depth/stencil test+update, blending/logic ops/write masks, per-format conversion — all against the tile region; WB streams finished tiles to the image in GPU space with MSAA resolve |
| RT (traversal) | A | GPU native process, ×cores | Lavapipe's NIR BVH traversal (the `nir` lowering behind ray queries in the Vulkan runtime) re-implemented as a block over the frozen BVH format (HW §6.6): box-node fetch + dual-AABB test, watertight triangle test, instance transform, traversal stack; response = committed hit record (RT doc §4) |
| MMU / L2 / Tile SRAM | A | **not processes** | Transparent this phase (§2): no walker, no cache, no SRAM model. Page-table formats are produced by MEM and checked as data |

**AS build (a flow, not a block):** REC/COMP issue the build and
MEM owns AS storage + scratch (SW); the LBVH kernels
(`src/vulkan/runtime/bvh/` — `lbvh_main.comp` et al.) are compiled
by COMP and dispatched as SH-C compute on the SH block; host-side
encode/flatten (`lvp_encode_as`, `lvp_flatten_as`, driven from
`lvp_acceleration_structure.c`) is re-homed into REC/MEM. The RT
block's world starts at a built BVH in GPU DRAM (G8).

**Shader bundles are the only shader form.** COMP emits the
bundle (binaries per stage + state template + early-z flag) into
host space; SUBMISSION/MEM place it in GPU space; from there,
every consumer — firmware (bind), SH (execute), backends (state)
— reads it from GPU DRAM. No block ever sees a host-space shader
or an in-process JIT product (the sim phase's in-process forms
die at extraction).

## 5. Interface formats (the contract surface)

Formats fixed by HW doc §6 are consumed bit-exact as specified:
command packets (§6.1), descriptor entries (§6.2), setup records
+ bin entries (§6.3), page tables (§6.4), image layout (§6.5),
BVH nodes (§6.6), and the ISA-level formats already pinned
(descriptor tables and param block, ADR-0013/ADR-0014; shader bundle =
SW doc §3). Formats this phase must pin as it builds, each owned
by the milestone that first needs it:

- **CT mailbox format** (M0): H2G/G2H circular buffers, descriptor
  layout, message set (submit, boot/config, completion, fence
  signal) — GuC CT shape per G2.
- **Register file map** (M0): boot/config, doorbells, per-block
  status/pending/mask, completion notify — with G4 semantics.
- **DMA job descriptor + completion event** (M0 minimal, M4 full).
- **Dispatch tokens** (M1): firmware→slice/core work assignment
  (draw batch, tile assignment with bin-list pointer + cost,
  workgroup batch) and their completion counters.
- **Fragment records** (M1/M2): rasterizer→SH stamp dispatch
  (coverage mask, interpolants/quad context), SH→backends
  fragment results (color/depth candidates + coverage), the
  early-z query path.
- **Tex request/response** (M3): per-warp request (handles,
  per-lane coordinates, quad context for derivatives) and
  filtered-texel response, under the G7 async model; the
  outstanding-queue discipline is part of the format's contract.
- **RT request/response** (M5): ray + traversal parameters in;
  committed hit record out (RT doc §4 field list), any-hit
  terminate-on-first-hit variant for shadow queries.

## 6. Milestones and gates

Gate discipline carried from the sim phase, restated because it
is load-bearing: all gate numbers from clean state (cold caches,
fresh backing stores); translation and per-block traffic counts
audited at every gate (a gate that passes with a block idle is a
failed gate); no tolerances widened silently — a missed gate is
investigated or reported, never re-baselined.

**M0 — Infrastructure + heartbeat.**
Lands: §3 items 1–6 (harness, both spaces, register file, DMA
copy service, Spike platform, checker harness), the CT mailbox
and register-file formats, and a **null pipeline**: SUBMISSION
enqueues an empty submission; the firmware boots, consumes it,
runs the D1 sequencer over zero draws, writes the completion
record, rings G2H; SUBMISSION observes the fence.
*Gate:* heartbeat round-trip green end-to-end; boot via the
register path only; a byte moved host→GPU and GPU→host **only**
through the DMA service (audited: no other cross-space path
exists in the harness); firmware image is a RISC-V ELF running
on the `lgpu-dev` Spike.

**M1 — Host SW + firmware bring-up; triangle.**
Lands: FE/REC/COMP/MEM/SUBMISSION in pipeline-driving form;
firmware EXEC with packet decode, state shadowing, D1
orchestration, fences; Geometry Front-End, Binning+Rasterizer,
SH (interpreter extracted), Render Backends in first form;
dispatch-token and fragment-record formats.
*Gate:* `triangle` rendered **through the block pipeline**,
pixel-exact vs the LGPU-contract golden (md5
`c04b34ff919861e468cd9fe3f76f9df9` — for this shader the contract
and stock goldens coincide); every block on the path shows
traffic; the VS/FS bundles executed are the DRAM-resident ones
(audit by construction: no other copy exists); Spike checker
differential on both shaders in the S2 pattern.

**M2 — Graphics blocks completed; texquad.**
Lands: the full fixed-function surface the gate set needs —
vertex formats, clipping, viewport, HiZ reject, blending/depth
state space of the workloads; TEX in **synchronous-first** form
behind its final request/response format (the async discipline
lands at M3; the format does not change); descriptor tables
built by FE/REC and consumed by TEX/SH from GPU DRAM.
*Gate:* `texquad` pixel-exact vs the contract golden (md5
`0904bd97202d8cf4efd65d78a6eb52ac`, = stock for this shader);
triangle regression exact; Spike tex differential (S3 suite,
38/38 class) run against the TEX block's service.

**M3 — TEX async + implicit sync; Mandelbulb.**
Lands: tex as a warp suspension cause in the SH block (park on
issue-return, resume on response; outstanding queue +
backpressure), the G7 implicit-sync rules in the interpreter
(scoreboard pending bits; store drain at `bar.wg`/fences/
`endpgm`), TEX concurrency (multiple warps' requests in flight).
*Gate:* `Mandelbulb` at 800×600 through the block pipeline,
**pixel-exact vs the LGPU-contract golden** (md5
`e05bda4d9a7a777bad0faebfe7f19f98`); the stock-golden delta
reported alongside, as in S5 (99.6825%, 1,524 px, max delta 81 —
the sanctioned SFU divergence, expected to reproduce exactly);
triangle/texquad regressions exact; a directed multi-tex shader
test demonstrating ≥2 outstanding tex ops from one warp with
correct results (the G7 model exercised, not just present);
Spike SFU differential (S5 suite) re-run against the extracted
interpreter.

**M4 — Compute path + Copy Engine migration.**
Lands: CS dispatch through the firmware (workgroup batches per
D3, interleave with graphics quanta), SLM workgroups + `bar.wg`
across the block SH scheduler; the DMA block's full job set,
with MEM's placement policy live: bulk data starts in host
space, migrates to GPU space via Copy Engine jobs ordered by
the firmware; in-place fetch of control structures exercised
deliberately (a command buffer consumed where it sits).
*Gate:* SAXPY and the SLM tree reduction **bit-exact** vs the
S4 goldens (md5 `9b86fc537969567a8d61a55fa7b00633` and
`62778836f7f40cf0cc601b0327130c1c`), run as block-pipeline
dispatches from cold state; migration audit: the SAXPY buffers'
bytes crossed spaces exclusively inside DMA jobs; graphics
regressions exact.

**M5 — RT traversal; rtquery.**
Lands: AS-build staging (LBVH kernels as SH-C via COMP, host
encode/flatten re-homed, BVH in GPU DRAM in the §6.6 format);
the RT block process (traversal over box/triangle/instance
nodes, any-hit path); RT request/response format; FS ray
queries as tex-class sends from SH.
*Gate:* `rtquery` rendered through the block pipeline,
**pixel-exact (0 mismatched pixels)** vs the golden (md5
`dd9cc4b60f89f4252fea3680d620ca70`) via `tools/pngcmp.py`;
primary + shadow queries both exercised (traffic audit on the
RT block, both hit and miss populations present in the image,
per the RT doc's content checks); all prior gates regress
exact/bit-exact.

**M6 — Closure.**
Lands: the deliverables of §0 — **per-block function lists**
(written from the built blocks, each function traced to the
block that owns it; TG and QRY lists marked *derived,
unexercised*), the **interface format documents** for every
§5 format, the **memory-model clause** of G7 into the ISA
spec, and the **phase report**: gate table M0–M5, grouping
findings (any G6 fusions that proved load-bearing, with the
evidence), partition findings (any function that had to move),
and the honest list of what remains unvalidated (timing,
hierarchy, TG/QRY execution, recovery).

## 7. Golden policy

- **Block-pipeline gates use the LGPU-contract goldens** — the
  `LGPU_REF_SFU=1` reference build's outputs
  (`docs/plans/LGPU_Reference_Build.md`), because the pipeline
  implements the ADR-0012 contract and must be judged against a
  reference that does. For triangle and texquad the contract
  and stock goldens are byte-identical, so the distinction is
  moot there; for Mandelbulb the contract golden (md5
  `e05bda4d…`) is the gate and the stock delta is reported, as
  in S5.
- **The stock upstream goldens remain the upstream reference.**
  Nothing in this phase re-baselines them, and the distance
  between the two references stays reproducible from either
  side.
- **rtquery's golden is a stock-lavapipe golden** (md5
  `dd9cc4b6…`): the workload's shader arithmetic is plain fp32
  with no SFU-class divergence (RT doc §4), so stock *is* the
  contract reference for it, and pixel-exact is the target with
  no sanctioned residue.
- Compute goldens are the S4 sim outputs (bit-exact standard,
  no pixel tolerance anywhere in the phase).

## 8. Risks and open implementation details

Implementation-level unknowns the milestones must resolve.
None of these re-opens a §1 decision; each names the milestone
that owns it.

- **Spike shared-DRAM mmap mechanics (M0).** Spike's stock
  memory system owns its DRAM; mapping the GPU backing store as
  the firmware's memory (and the register page as MMIO) needs a
  platform device in the `lgpu-dev` fork whose bus semantics
  (width, alignment, byte enables) match what compiled firmware
  emits. Fallback if the stock bus fights back: a thin device
  model in the fork's platform code — priced as fork work, not
  a design change.
- **Register-file transport into the Spike (M0).** Native
  processes wake on OS events; the firmware observes the
  register page by HAL poll. The poll cadence vs harness
  latency (a busy-poll burns host CPU; a sleepy poll slows
  every gate) and the exact wake path for G2H→host (page flag →
  harness → SUBMISSION's event wait) are engineering details
  with no semantic content — but they decide whether gates run
  in seconds or minutes.
- **Interpreter extraction seams (M1).** `lp_lgpu_interp.c` and
  `lp_lgpu_nir.c` grew inside llvmpipe's state (param blocks
  built from `lp_jit` structs, tex via in-process callbacks,
  SLM = `thread_data->shared`). Extraction means replacing each
  such coupling with a §5 format or a block-local re-derivation
  — the count and depth of these couplings is the phase's main
  scoping unknown, and M1's real work. The SFU helper block and
  the mask-stack core are expected to move verbatim.
- **Scheduling determinism (M0/M1).** Gates are byte-exact, so
  the multi-process system must be output-deterministic: tile
  pull order (D2 cost order with ties broken deterministically),
  DMA job interleaving, and TEX/RT response order must never
  change a result. Any nondeterminism found is a defect in the
  model (a missing ordering rule), and M6 reports where the
  rules had to be added.
- **IPC volume on the fragment path (M1–M3).** Per-stamp
  records between rasterizer, SH, TEX, and backends at
  800×600 are ~30k stamps/frame before quads — trivial counts,
  but the Mandelbulb FS is long-running per stamp; harness
  transport must not serialize warps that the model says run
  concurrently within a block process. Functional only — but a
  transport that accidentally lock-steps the system would hide
  exactly the async behaviors M3 exists to exercise.
- **LBVH kernel sourcing (M5).** Mesa's BVH build shaders are
  GLSL in the Vulkan runtime, compiled to SPIR-V→NIR in the
  stock flow. COMP must translate them to Xlgpu bundles (they
  are compute shaders with atomics and barriers — inside the
  S4-proven CS subset, to be verified, not assumed), and
  `lvp_encode_as`/`lvp_flatten_as` must be re-homed without
  their `lvp` device state. If a build kernel uses a NIR feature
  outside the translator subset, that is a translator-widening
  task inside M5, reported as such.
- **Replication counts for the model (M0).** HW defaults are
  5 slices × 4 cores; the harness must fix the model's counts.
  Fewer instances reduce process count and gate time; the
  gates are written to be count-insensitive (outputs are
  per-pixel/per-element, and D2/D3 are order-insensitive by
  the determinism rule above) — M0 records the chosen counts
  and the reasoning.
- **WSI surface (M1).** The workloads are offscreen; "present"
  is a PNG write. The WSI block therefore exists as a harness
  component with a one-function list (acquire/writeout) — the
  M6 list says so plainly rather than dressing it up.

## 9. Relationship to the other plans

- **Mesa_LGPU_Sim_Plan.md (predecessor, closed):** this phase
  consumes its products — the translator becomes COMP's back
  end, the interpreter becomes the SH block (G5), the
  descriptor model and SFU contract carry over unchanged, and
  its false-green discipline (cold state, decline/traffic
  audits) becomes §6's gate discipline. The sim itself remains
  the differential reference for the interpreter's behavior
  during extraction (M1/M3 re-run its suites against the
  extracted code).
- **Shader_ISA_Bringup_Plan.md:** `lgpu_isa.py` stays the one
  source of truth for encodings; this phase adds no ISA
  instructions (G7 explicitly declines one) and one spec clause
  (the G7 memory-model clause, at M6).
- **LGPU_Implementation_Plan.md (Stages 1–3, deferred):** the
  FL and PyMTL3 stages inherit this phase's function lists and
  interface formats as their block specifications, and its
  goldens as their gates — the same role the sim's outputs play
  for this phase.
- **HW/SW architecture docs:** the architecture of record. If
  building a block contradicts them, the contradiction is a
  finding for the M6 report and a doc correction with the
  user's ruling — never a silent deviation in the code.
