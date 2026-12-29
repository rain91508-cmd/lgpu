# LGPU Implementation Plan — from Lavapipe to Verilog RTL

**Final goal.** Working **LGPU Verilog RTL** plus its **software stack**
(a Vulkan driver derived from Lavapipe that runs real applications on
the RTL), reached through models of increasing fidelity. This plan
defines the stages, their order, their exit criteria, and the decisions
that gate them. It builds on the architecture set already written:
`Base_Model_Spec_LAVA-GPU.md` (functional record),
`LAVA-GPU_HW_Architecture.md`, `LAVA-GPU_SW_Architecture_and_Mapping.md`,
`docs/records/LAVA-GPU_Block_Deep_Dive.md`, `Intel_GPU_Architecture_Overview.md`.

**Method (per the project direction).** The cycle-level (CL) model and
the RTL are both written in **PyMTL3**; the RTL is restricted to
PyMTL3's synthesizable subset so it converts directly to Verilog.
PyMTL3's FL/CL/RTL levels share interfaces and testbenches, which is
what makes the refinement chain practical for a small team.

---

## 0. Guiding principles

1. **Lavapipe is the golden reference — literally.** The same Vulkan
   workload run on stock Lavapipe (llvmpipe) produces the reference
   framebuffer; every LGPU model must reproduce it. We already own
   validated golden outputs: the triangle demo and the 4K Mandelbulb
   demo (built and verified on Mesa 26.3.1), plus their sources.
   No stage invents its own test content until the golden demos pass.
2. **Vertical slice first, then widen.** One draw call (the triangle)
   must flow through *every* stage end-to-end before any stage is
   broadened. Breadth (more Vulkan features, more blocks) is added
   only behind a passing slice.
3. **One software stack for all stages.** The driver emits LGPU
   command packets (HW doc §6.1) from day one. FL, CL, and RTL models
   all consume the *same* packet streams — via **recorded trace
   replay** (primary) and a live host bridge (later). The SW stack is
   therefore built once, in Stage 1, and never rebuilt per stage.
4. **Interfaces freeze before implementations.** Packet formats,
   descriptor formats, the bin-arena format, and the shader ISA are
   contracts (HW doc §6). A block may be re-implemented at each level;
   its interfaces may not drift without a spec change.
5. **Parameters, not constants** (standing rule from the spec work):
   slice count, tile size, cache sizes, queue depths are parameters
   with the spec's defaults. Models are built **single-slice first**
   and scaled by parameter, per the §7 scaling rules.
6. **Ruled scope stays ruled.** D1–D5 bind all stages: phase-separated
   passes, pull tile scheduling, tile/batch compute interleave, single
   context/no preemption, 4× MSAA worst case. Deviations recorded in
   the Intel study (no TSU, no POSH) stay out of v1.
7. **PyMTL3 discipline from the CPU project carries over:** per-block
   tests before integration tests, a regression script per level,
   green means *every expected suite ran* (the CI-coverage rule), and
   nothing is "done" on a summary — only on reproduced results.

## 1. The shape of the whole thing

```
 Vulkan app (triangle / Mandelbulb / tests)
        │
 ┌──────▼─────────────────────────────────────────────┐
 │ SW stack (host, C): Lavapipe-derived driver        │
 │  FE (Vulkan) · REC (record LGPU packets) ·         │
 │  COMP (NIR → LGPU ISA) · MEM · SUBMISSION · WSI    │
 └──────┬─────────────────────────────────────────────┘
        │  LGPU packet ring / recorded packet traces
 ┌──────▼─────────────────────────────────────────────┐
 │ LGPU model — one of three interchangeable backends │
 │  Stage 1: FL model   (Python, untimed)             │
 │  Stage 2: CL model   (PyMTL3, cycle-timed)         │
 │  Stage 3: RTL        (PyMTL3 RTL → Verilog)        │
 └──────┬─────────────────────────────────────────────┘
        │  framebuffer in "DRAM" (model memory)
        ▼
   PNG compare vs llvmpipe golden
```

The models share a **model-memory** abstraction (a DRAM image the SW
stack also uses for buffers/images/descriptors), so a packet trace +
initial memory image + shader binaries fully determine a run. That
determinism is what makes FL→CL→RTL differential testing possible.

## 2. Stage 0 — Decisions and foundations (gates everything)

Small, paper-and-scaffold stage. Exit = the decisions below are ruled
and the repo skeleton + harness exist.

| # | Decision / task | Recommendation |
|---|---|---|
| S0-1 | **Shader ISA (the critical path).** The XVE needs a real ISA before any shader runs anywhere. | **Direction set 2026-11-27: base the ISA on RISC-V with a custom GPU extension, executed SIMT-style (NVIDIA model) — each thread is a scalar RISC-V core; a warp shares fetch/decode across its lanes under an execution mask.** Base = RV64I + M + A + F (FP32 FMA and AMOs come free from the standard extensions; AMOs execute at L2 per the atomics ruling). Custom extension (working name **Xlgpu**) in the RISC-V custom opcode space: texture sample/gather/fetch (the `send` equivalents), quad derivative/shuffle ops, vote/ballot, workgroup barrier, mask manipulation, render-target write, discard, special-register reads (thread/warp/block IDs via custom CSRs), RT trace (deferred). Explicitly **not** RVV — SIMT lanes are the vector model. Sub-decisions with recommendations: **warp width 16** (= XVE SIMD16; one fragment warp = one 4x4 stamp, quads = 2x2 subspans); **divergence = compiler-managed exec mask** (AMD-style: mask is per-warp state, branches are warp-uniform, reconvergence at structured post-dominators — NIR control flow is structured, so this is tractable; no hardware mask stack, no independent thread scheduling in v1); **no scalar/uniform unit in v1** (uniform work executes on all lanes; the coalescer broadcasts same-address lanes); per-thread stack in memory (sp is a per-lane register; spills go through L1 like CUDA local memory). FP32 = IEEE round-to-nearest; denormal policy and SFU approximations specified (SFU excluded from bitwise tests). Write it as a spec doc + a Python ISA definition shared by the FL interpreter, the compiler, and the RTL decoder — one source of truth. |
| S0-2 | **Vulkan scope for v1.** | The subset the demos + a functional test set need: graphics pipelines (VS/FS first; HS/DS/GS stubbed as pass-through or omitted), compute dispatch, copies, barriers per the base spec §6 table, MSAA ≤ 4×, the texture formats the sampler implements functionally. RT: FL-only in v1 (see Stage 1), CL/RTL deferred to Stage 4. Mesh/task shading: out. |
| S0-3 | **Repo layout.** | One repo: `sw/` (driver fork), `isa/` (ISA spec + shared defs), `model/fl/`, `model/cl/`, `model/rtl/`, `tests/` (golden workloads + traces), `tools/` (trace record/replay, PNG compare). Mesa 26.3.1 stays an external pinned dependency (whss5 tree is the reference build). |
| S0-4 | **Trace-replay harness.** | Recorder in the driver's submission path (packets + memory image + binaries → trace file); replayer per model level. This harness is built *before* the FL model — it is the integration contract. |
| S0-5 | **Arithmetic-exactness policy.** | FL defines the arithmetic; CL and RTL must match FL bit-for-bit on integer and FP32 ALU paths (same operation order is achievable: one stamp = one thread, no cross-lane reassociation). Sampler filtering arithmetic is specified exactly (fixed-point where Intel/llvmpipe use it). Anything not bitwise (SFU) is enumerated and excluded from exact compares. |

**S0-1 refinements from the NVIDIA SIMT/PTX study** (2026-11-28;
`NVIDIA_SIMT_PTX_Study.md`): PTX validates the scalar-thread ISA
choice; all Xlgpu collectives take **explicit member masks** from v1
(Volta's retrofit, adopted pre-emptively); fences/AMOs carry
**`.wg/.gpu/.sys` scopes** (`.gpu` orders at L2); the divergence
mask/PC stack is **hardware-managed and invisible to the thread**
(the compiler only marks reconvergence points — the IPDOMs from
NIR's structured control flow); the uniform datapath is deferred to v2 *below* the ISA, as
NVIDIA itself did (SASS uniform registers); warp width is exposed as
a queryable constant rather than hidden. Part 2 of the study
specifies warp execution on the Xe-core end to end.

**ISA spec drafted** (2026-11-28): `LGPU_Shader_ISA_Spec.md` v0.1 —
base `rv64imaf_zicsr_zba_zbb_zbs_zca_xlgpu` (LR/SC excluded, D/Zfh
optional profiles, RVV excluded), CSR map for identity/graphics/
config, Xlgpu groups (setrecon/syncwarp/ballot/vote/kill, shfl/redux
with explicit member masks, tex.* sends, interp/rtwrite/zwrite/
endpgm, bar.wg + scoped fences, SFU set), scoped memory-model
summary (RVWMO + .wg/.gpu/.sys, moral strength), encoding plan
(custom-0/custom-1), launch ABI. Six decisions (ADR-0001..ADR-0006) and six
open items (O1–O6) recorded in its §11 for ruling. AMD ISA study
(2026-11-28) informed the contra-decisions: no waitcnt (scoreboard
interlock instead), no EXP (VS outputs are stores), deferred kill
(whole-quad lesson absorbed).

**Warp width revised** (2026-11-28, user ruling): the architectural
warp is **32 threads** (was 16 in the S0-1 sub-decisions), matching
NVIDIA and AMD-graphics; the physical SIMD width is an
implementation choice and a warp may execute over multiple cycles
(the v1 model keeps physical width 16 = two passes per warp
instruction). Conformed across the ISA spec (ADR-0010), the SIMT
study, the base spec, and the HW doc: masks are 32-bit, the mask
stack bound is 31 live entries at depth = warp width 32, and a
fragment warp pairs two 4×4 stamps of one primitive.

## 3. Stage 1 — Functional model + the software stack

Goal: **real Vulkan applications running on a functional LGPU**, with
the production SW stack. Two workstreams in parallel; they meet at the
packet ring.

### 3a. SW stack (fork of Lavapipe, Mesa 26.3.1 base)
- **FE/WSI/MEM:** keep Lavapipe's Vulkan frontend, object model, and
  memory management almost untouched — this is the payoff of basing
  the SW on Lavapipe rather than writing a driver.
- **REC:** replace `lvp_execute.c`'s interpreter with a **recorder**
  that translates the recorded `vk_cmd_type` stream into LGPU packets
  (HW doc §6.1 families) in a submission ring. `lvp_execute` is the
  seam the SW architecture doc already identified (REC+CS).
- **COMP:** NIR→LGPU-ISA via LLVM, reusing Mesa's own machinery:
  **gallivm already translates NIR to LLVM IR** (it is how llvmpipe
  JITs); we retarget the backend from x86 JIT to the **standard LLVM
  RISC-V backend**, with Xlgpu operations carried as intrinsics that
  lower to the custom instructions, plus a register-allocation
  constraint set matching the SIMT ABI (per-lane GRF, per-lane sp).
  FS input interpolation lowers to the model's INTERP contract (the
  compiler must produce the early-z proof flag the SW doc obliges).
  Compute kernels in C/OpenCL C enter through clang/SPIR-V into the
  same path. This is still the largest single SW work item, but it is
  now a *retargeting* of two existing compilers (gallivm, LLVM-RISC-V)
  rather than a new backend; it starts as soon as S0-1 lands and
  initially targets the FL interpreter's ISA semantics.
- **SUBMISSION:** writes packet rings + memory images to the model
  (trace file for replay; shared-memory ring for live runs).

### 3b. FL model (Python; untimed; one component per HW block)
Implementation order follows data flow, each block landing with unit
tests against hand-computed cases before integration:
1. **Model memory + CS interpreter** — packets in, work items out;
   barriers executed as the base spec §6 table mechanizes them.
2. **XVE interpreter** — executes LGPU ISA; one thread = one SIMD16
   vector; `send` serviced by the functional sampler/data-port models.
   This is also the ISA's executable spec — disagreements between
   interpreter and compiler are ISA bugs, resolved in `isa/`.
3. **Geometry path** — VF (gather from model memory), VS via XVE,
   PA/clip, SETUP producing setup records, BIN appending to the arena
   (the exact §6.3 formats — FL writes the real bytes, not a stand-in,
   so traces stay valid for CL/RTL).
4. **Raster path** — RAST (edge equations, 4×4 stamps), INTERP,
   FS via XVE, TEX (functional filtering), ZS (incl. HiZ model),
   ROP (blend/logic/MSAA resolve), WB (tile load/store to memory,
   compression modeled as identity-with-metadata in FL).
5. **Copy engine + compute dispatch** (SH-C via XVE; workgroup
   batches per D3).
6. **RT (functional only)** — traversal implementing the Lavapipe BVH
   semantics (base spec §4.7) in software on the XVE interpreter's
   behalf; exists so RT workloads are functionally covered; no
   performance intent.

**Stage 1 exit criteria**
- Triangle demo: app → driver → packets → FL model → PNG,
  **pixel-exact vs the llvmpipe golden**.
- Mandelbulb 4K: same path, pixel-exact except enumerated SFU pixels
  (target: exact; the demo's shader is ALU-heavy and is the XVE/
  compiler shakedown).
- A small functional suite (clears, copies, textured quad, MSAA quad,
  compute histogram) passing through the *live* bridge, not only
  replay.
- Traces recorded for every passing workload (they become Stage 2/3
  regression inputs verbatim).

## 4. Stage 2 — Cycle-level model (PyMTL3)

Goal: **the same workloads, cycle-counted**, with the architecture's
performance questions answerable (the deep-dive record's R11 taxes, D2
scheduling behavior, L2 sizing).

Method: re-implement each FL block as a PyMTL3 CL component behind the
*frozen* interfaces (elastic valid/ready channels; packets and arena
bytes unchanged). FL remains the golden reference: CL components are
validated by differential runs on Stage 1 traces (same inputs →
bit-identical memory image out; cycle counts are the new information).
The SW stack and harness do not change at all.

Order (risk-first):
1. **Memory system** — L2 (banked, parameterized), DRAM model with
   bandwidth/latency parameters, MMU/TLB walk timing. Everything else
   queues behind this.
2. **CS + tile scheduler** — packet fetch/decode timing, D2 pull queue
   with cost ordering, D3 interleave at tile/batch granularity.
3. **XVE CL** — the long pole, now concretely shaped by S0-1: a
   **warp scheduler + 16 scalar RV64 lanes** (up to 8 warps resident
   per XVE), shared fetch/decode per warp, exec-mask writeback,
   per-warp memory coalescer in the data port, `send` latency hiding.
   Microarchitecture is *chosen here* (issue width, warp scheduling
   policy, register-file banking) and recorded as CL-level decisions
   feeding Stage 3. The lane is a scalar RISC-V core minus private
   fetch — the project's existing PyMTL3 RISC-V work (decode, ALU,
   CSR handling) is the starting point, not a blank page.
4. **Geometry/binning path** — VF gather throughput, SETUP rate,
   arena write bandwidth (validates R2's staging design), RAST stamp
   throughput, backend rates at the D5 worst case.
5. **Sampler, ZS/ROP, copy engine** — rate models matched to the
   Intel-class numbers in the vendor spec where applicable.
6. **RTU CL (optional in this stage)** — traversal latency model over
   the Lavapipe BVH; may slip to Stage 4 without blocking RTL.

**Stage 2 exit criteria**
- All Stage 1 traces run bit-identical on CL with plausible cycle
  counts; a performance report on the two demos (where cycles go;
  DRAM bytes vs the R11 estimates; sensitivity to slices ∈ {1, 5},
  L2 size, DRAM bandwidth).
- CL microarchitecture decisions for XVE written down (they are the
  RTL's requirements).

## 5. Stage 3 — RTL (PyMTL3 RTL → Verilog)

Goal: **synthesizable Verilog** that runs the demos.

Method: refine CL components to the PyMTL3 RTL subset one block at a
time; the CL component for a block stays as its testbench reference
(lockstep compare on the block's interfaces, then on traces). Order is
leaves-first so the XVE — the only genuinely large block — is reached
with every surrounding block already real:

1. **Infrastructure** — model memory as an AXI-like slave model +
   on-chip SRAM macros as PyMTL3 memory components; clock/reset
   discipline (single clock domain in v1).
2. **Copy engine + CS** — packet fetch/decode, ring management,
   barrier/sync semantics in gates. (Small, control-dense, proves the
   Verilog flow end-to-end early.)
3. **WB + tile buffers + ROP/ZS backends** — the D5 SRAM budgets become
   real memories; MSAA resolve in gates.
4. **RAST + SETUP + BIN** — edge-equation datapaths, arena appenders
   with R2's chunk protocol.
5. **Sampler** — fixed-point filtering pipeline; format decode.
6. **VF + geometry front end.**
7. **XVE RTL** — a deliberately simple in-order SIMT pipeline: one
   warp fetch/decode feeding 16 scalar RV64 lane datapaths (multi-cycle
   ops acceptable; the CL model bounds the performance cost of each
   simplification before it's taken). Lane decode/ALU/CSR logic reuses
   the PyMTL3 RISC-V components from the CPU project where they fit.
   Largest block; expect it to dominate the stage. The scalar half of
   the ISA is validatable with the RISC-V arch-test machinery the
   project already operates (riscv-tests / ACT-style suites run
   lane-uniformly) — GPU-specific extension ops get targeted block
   tests.
8. **Integration** — one slice + CS + memory at the default parameters,
   then the 5-slice configuration by parameter change only.

Verification per block: PyMTL3 unit tests (the pyo3 block-test
pattern), CL-lockstep, then trace replay at chip level. Verilog is
generated continuously (not as a final step): every block's RTL is
translated and linted/simulated in Verilator as it lands, so
translation blockers (unsupported constructs, memory inference) are
found per block, not at integration.

**Stage 3 exit criteria**
- Generated Verilog, simulated in Verilator, runs the triangle trace
  end-to-end with a framebuffer **bit-identical** to FL golden;
  Mandelbulb (reduced resolution first, then 4K if simulation budget
  allows) likewise.
- Synthesis smoke test (open-source flow, e.g. Yosys) on each block
  and the 1-slice configuration: no latches/black boxes, area/timing
  reported for information.
- The live SW stack drives the RTL simulation through the bridge
  (not only replay) for at least the triangle demo.

## 6. Stage 4 — Deferred, by design

Explicitly *not* in the path to first RTL: RTU in CL/RTL (Lavapipe BVH
traversal hardware), multi-context/preemption, TSU, POSH, mesh/task
pipelines, video/media engines, display engine, >4× MSAA, texture
compression formats beyond the v1 set, performance-closure work
(OOO XVE, wider issue). Each is an additive project on top of a
working v1, and none changes v1 interfaces if the §6 formats hold.

## 7. Cross-cutting

- **Verification ladder** (applies at every stage): block unit tests →
  trace differential vs the level above → golden-PNG workloads →
  randomized packet-stream fuzzing at CS level (Stage 2+) comparing
  FL vs CL/RTL memory images.
- **CI discipline:** one regression entry point per level
  (`run_fl.sh`, `run_cl.sh`, `run_rtl.sh`) in the pyo3 style; a run is
  green only if every expected suite executed with nonzero counts
  (the standing CI-coverage rule); traces are versioned artifacts.
- **Effort shape (relative, not calendar):** Stage 0 = S. Stage 1 =
  L (compiler backend and FL raster path are the bulk). Stage 2 = M–L
  (XVE CL dominates). Stage 3 = L (XVE RTL dominates; everything else
  is steady refinement). The plan is sequenced so the two L stages
  each end with a demonstrable system, not a pile of parts.
- **Risks and mitigations:**
  | Risk | Mitigation |
  |---|---|
  | Compiler balloons (register allocation, FS lowering) | No new backend: gallivm (NIR→LLVM IR) retargeted to LLVM's RISC-V backend; Xlgpu ops as intrinsics; VS/FS/compute only in v1 |
  | RISC-V fits GPUs imperfectly (no predication, no native subgroup ops, 64-bit lanes cost register-file area) | Exec-mask extension ops (AMD precedent); warp width and per-thread register count are parameters — a 128-register cap halves RF area vs CUDA-class 256; RV32 remains a documented fallback if RF area dominates at Stage 2 |
  | PyMTL3 Verilog translation rejects CL idioms | RTL written in the synthesizable subset from the start; per-block translation in CI from its first commit |
  | Pixel-exactness lost to FP ordering | S0-5 policy: FL is the arithmetic definition; no reassociation anywhere; SFU enumerated |
  | Scope creep from Vulkan's surface | S0-2 subset is contractual; new features enter via the functional suite, one at a time, behind the vertical slice |
  | Single-slice assumptions baked in | Parameters from day one; Stage 2 exit includes a 5-slice CL run before RTL begins |

## 8. Immediate next steps (in order)

1. **Rule S0-1's shape** — ISA v1 scope (instruction classes, GRF
   size, send set) and write the ISA spec skeleton in `isa/`.
2. **Scaffold the repo + trace-replay harness** (S0-3/S0-4) against
   the existing whss5 Mesa 26.3.1 build; record a trace from the
   *unmodified* lvp execute path as a format shakedown (packets will
   initially be a debug superset; they converge to §6.1 as REC lands).
3. **Open the Stage 1 work plan** — block-by-block task list for the
   FL model + REC, with the triangle as the first integration target.
