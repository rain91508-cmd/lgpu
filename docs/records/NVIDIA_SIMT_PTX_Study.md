---
kind: landing
date: 2026-12-01
topic: nvidia-simt-ptx-study
queue-id: none
blocks: []
supersedes: []
---

# NVIDIA SIMT & PTX — Study Notes, and Warp Execution on the LGPU Xe-Core

**Purpose.** Ground the LGPU shader-core design (RISC-V + Xlgpu, SIMT —
`LGPU_Implementation_Plan.md` S0-1) in how NVIDIA's SIMT model and PTX
ISA actually work, then specify how a warp executes on our Xe-core.
Sources: CUDA Programming Guide 13.1 §3.2.2/§5.1, PTX ISA 8.3,
Volta Tuning Guide §1.4.1 (NVIDIA official docs, read 2026-11-28).
Caveats carried from the sources: NVIDIA does not document SASS —
everything about SASS encodings, control bundles, and uniform registers
is reverse-engineered literature, not contract; warp-scheduler counts
(4/SM) are per-generation facts (Volta guide), not architectural
guarantees.

---

## Part 1 — What the study established

### 1.1 SIMT fundamentals
- A **warp** = 32 threads of **consecutive, increasing thread IDs**
  (first warp = threads 0–31); a thread's lane is `%laneid` ∈ [0, 32).
  Warp size is 32 on every current compute capability, exposed to code
  as `WARP_SZ` — machine-dependent in principle, fixed in practice.
- A warp **executes one common instruction at a time**; full efficiency
  only when all lanes agree on the path. Threads conceptually have
  their own PC and register state — "SIMT instructions specify the
  execution and branching behavior of a single thread," unlike SIMD,
  which exposes the width (CPG §3.2.2.1).
- Warps are scheduled by **warp schedulers** (Volta: 4 per SM, one per
  SM sub-partition; a warp is resident on one partition for life) at
  ~1 warp-instruction/cycle/partition. Execution context (PCs,
  registers) lives on-chip for the warp's whole life, so **switching
  warps costs nothing**; SMs issue in order, with **no branch
  prediction and no speculation**.
- Latency hiding is therefore entirely **barrel interleaving** of many
  resident warps: while warp A waits on a load, the scheduler issues
  B, C, … **Occupancy** (resident ÷ max warps per SM; max = 32–64 by
  generation) is limited by registers/thread, shared memory, and block
  slots — and is a means, not a goal: ILP hides latency too, and
  capping registers to force occupancy can lose more to `.local`
  spills than it gains.

### 1.2 Divergence: two eras, one lesson
- Model statement (both eras): a warp that diverges "executes each
  branch path taken, **disabling threads that are not on that path**";
  divergence exists only *within* a warp; cost is serial in the number
  of distinct paths taken.
- **Pre-Volta:** one shared warp PC + an active mask. The classic
  realization (microarchitecture, *not* PTX-specified) is a per-warp
  SIMT stack of {mask, next PC, reconvergence PC}: at a divergent
  branch, push the **immediate post-dominator (IPDOM)** as the
  reconvergence point, run each taken path under its sub-mask, restore
  the full mask at the IPDOM. Programmers relied on the resulting
  *warp-synchronous* lockstep.
- **Volta+ Independent Thread Scheduling:** per-thread PC and call
  stack; threads may diverge/reconverge at sub-warp granularity; a
  schedule optimizer regroups active lanes into SIMT units. Forward
  progress *within* a warp becomes possible (locks/producer-consumer
  no longer deadlock) — but **lockstep is no longer guaranteed at
  all**, so correctness must be explicit: `__syncwarp(mask)` /
  `bar.warp.sync`, and every collective became a `*_sync` form taking
  an **explicit member mask** (`vote.sync`, `shfl.sync`, …).
- **What PTX guarantees:** per-thread semantics only. For divergent
  control flow, "the optimizing code generator automatically determines
  points of re-convergence" — reconvergence *placement* is delegated to
  the backend; `bra.uni` is an assertion that a branch is warp-uniform,
  not a mechanism. PTX does not specify masks, stacks, or scheduling
  order.

### 1.3 PTX is a per-thread scalar ISA — the key structural fact
- "PTX programs specify the execution of a given thread" (§2.2.1).
  Ordinary instructions are scalar on per-thread registers with
  per-thread predication (`@p`): `add.f32`, `ld.global.b32` — **no
  vector width anywhere**. SIMT *emerges* from instantiating the same
  scalar stream across threads grouped into warps. The only
  intrinsically multi-thread instructions are the explicitly collective
  ones, and each names its participating group.
- Hierarchy: thread < warp (32) < warpgroup (4 warps, Hopper) < CTA
  (≤1024 threads; `.shared` + `bar.sync`) < cluster (sm_90+) < grid.
  Identity is read from **special registers**: `%tid/%ntid/%ctaid/
  %nctaid`, `%laneid`, `%lanemask_*`, `%smid`, `%clock64`, …
- **State spaces** are part of the programming model, not an
  afterthought: `.reg` (per-thread, unaddressable), `.sreg`, `.const`,
  `.global`, `.local` (**per-thread, DRAM-backed** — spills and stacks
  live here, L1/L2-cached), `.param`, `.shared` (per-CTA on-chip),
  opaque texture/surface handles. Registers are virtual and unbounded;
  physical allocation is the backend's problem.
- Instruction inventory relevant to an ISA designer: `bra/bra.uni/
  call/ret/exit`; `bar.sync` (16 named CTA barriers), `bar.warp.sync`;
  `atom/red` with `.sem` × `.scope`; `vote/shfl/redux/match.sync`;
  `ld/st` with cache hints that are *hints, never semantics*; `tex/
  tld4`, surface ops (outside the memory model); SFU `.approx` forms
  (ex2/lg2/rcp/rsqrt/sin/cos/tanh) with documented ULP bounds beside
  precise `.rn` forms; `mma/wgmma` for tensor cores.

### 1.4 Memory model: scoped, weak, morally strong
- Default ordering is `.weak`; strong ops carry `.relaxed/.acquire/
  .release/.acq_rel` **and a scope**: `.cta ⊂ .cluster ⊂ .gpu ⊂ .sys`.
  There are no `.sc` loads/stores — SC is `fence.sc` + relaxed ops.
- Synchronization exists only between **morally strong** pairs:
  program-order-related, or both strong with scopes that *include each
  other's thread*, same proxy, fully overlapping accesses. A `.cta`-
  scoped release in one CTA and a `.cta`-scoped acquire in another
  **silently do not synchronize**. Narrower scope = cheaper (`.gpu`
  must reach L2, the device coherence point; `.sys` reaches the CPU).
- Lesson: an ISA without scopes forces every synchronization to device
  strength and pays for it on every barrier-adjacent access.

### 1.5 What ptxas/SASS adds (i.e., what a virtual ISA may omit)
Physical register allocation (≤255/thread; sets occupancy), constant
banks, instruction selection/fusion (`mul+add→FFMA`, precise divide →
MUFU seed + Newton), static scheduling control (Volta+ control
bundles: stall counts, scoreboard wait masks, reuse flags), and —
Turing onward per reverse engineering — **uniform registers + a scalar
uniform datapath**: values proven warp-uniform are computed once per
warp instead of per lane. None of this is in PTX; all of it arrived
*below* the ISA, a decade into the architecture's life.

---

## Part 2 — How a warp executes on the LGPU Xe-core

Our Xe-core: 4 XVEs per slice; each XVE is one warp-issue unit for
**32-thread warps** with **up to 8 warps resident** (the "8 threads
per XVE" of the Xe2 organization, reinterpreted per S0-1). The
physical SIMD width is an implementation choice (D-ISA-10): the
model's XVE is physically 16 lanes wide, so one warp instruction
executes in two passes. A thread is a scalar RISC-V core's worth of
state; the warp is the fetch/decode/issue unit.

| NVIDIA | LGPU Xe-core |
|---|---|
| SM sub-partition + warp scheduler | XVE + its warp scheduler |
| Warp = 32 consecutive thread IDs | Warp = **32** threads (compute: consecutive IDs; fragment: two 4×4 stamps of one primitive) |
| ≤64 warps resident / SM (16/partition) | ≤8 warps resident / XVE (**64 warps = 2,048 threads per Xe-core**) |
| Per-thread registers, ≤255 after ptxas | Per-lane RV64 GRF, count a parameter (128 cap recommended) |
| `.local` = per-thread DRAM stack | Per-lane `sp`, stack in DRAM via L1 — identical construction |
| `.shared` per CTA | SLM per workgroup, in the core's unified L1/SLM |
| `bar.sync` (CTA) | `bar.wg` — workgroup barrier across the core's resident warps of that workgroup |
| `.cta/.gpu/.sys` scopes | `.wg / .gpu / .sys` scopes on fences and AMOs (`.gpu` orders at L2) |
| SFU `MUFU` via `.approx` | Xlgpu SFU ops, specified approximations (plan S0-5) |
| Uniform datapath (SASS-level, Turing+) | **Deferred** — v2 candidate, below the ISA exactly as NVIDIA did it |

**Warp state** (per resident warp, on-chip for its whole life):
shared PC; 32-bit **exec mask**; per-lane GRF bank slice; per-lane
`sp` (a GRF value); warp-uniform call/return stack; scoreboard bits
for outstanding sends/loads; barrier arrival state. Warp switch =
scheduler picks another warp — zero cost, as on an SM.

**Execution walk-through:**
1. **Formation.** Compute: the thread spawner slices a workgroup into
   warps of 32 consecutive linearized thread IDs (lane = ID mod 32 —
   the CUDA rule). Fragment: RAST emits one warp per **two 4×4 stamps
   of one primitive** (lanes 0–15 stamp A, 16–31 stamp B), lanes in
   raster order, so each 2×2 subspan is a **quad**
   (lanes 4k..4k+3) — derivatives are intra-quad shuffles, exactly the
   stamp↔warp correspondence the architecture already assumed.
2. **Launch state.** Per-lane: `a0–a7` kernel params / shader inputs
   (FS: interpolated values arrive via the INTERP payload into GRF),
   `sp` → the thread's stack frame in DRAM; IDs read from Xlgpu CSRs
   (`tid`, `warp_id`, `wg_id`, `lane_id` — the `%tid/%laneid`
   analogues). Inactive-at-birth lanes (partial stamp, workgroup tail)
   start with mask bits clear.
3. **Issue.** The XVE scheduler picks any *ready* warp (not stalled on
   a scoreboard bit, not at a barrier) and issues **one instruction to
   all 32 lanes** (two passes on the model's physical-16 XVE).
   Scalar RV64 ops execute per lane on private
   operands; masked-off lanes suppress writeback and drop memory ops.
   There is no branch prediction and no speculation — latency is hidden
   by the other 7 resident warps, per §1.1.
4. **Branches and divergence (pre-Volta model, hardware-managed).**
   A branch whose condition is warp-uniform executes as an ordinary
   RISC-V branch (`bra.uni` semantics — the compiler must prove
   uniformity, as with NIR uniform analysis). A divergent branch is
   serialized by the XVE hardware: it pushes {restore mask,
   reconvergence PC} on the warp's mask/PC stack, runs the taken side
   under the sub-mask, then the other side under the complement, and
   pops at the reconvergence PC — serial in taken paths, as on NVIDIA.
   **The stack and the mask are invisible to the thread** (confirmed
   2026-11-28): a thread's semantics are purely its own scalar control
   flow, exactly as a CPU thread never sees the return-address stack
   behind its calls. The compiler's only contribution is *marking*
   reconvergence points — it alone knows the IPDOM from NIR's
   structured control flow (NVIDIA's SSY is the precedent); stack
   push/pop, mask narrowing, and path serialization are hardware
   work. **Level check (PTX, verified 2026-11-28):** PTX itself has
   *no* reconvergence instruction — its §"Divergence of Threads in
   Control Constructs" says the optimizing code generator
   "automatically determines points of re-convergence," i.e. PTX
   delegates the marker to ptxas, which emits it in SASS (SSY/BSSY).
   Xlgpu sits at SASS's level — a hardware ISA with no code
   generator beneath it — so the reconvergence marker **is an Xlgpu
   instruction the compiler emits** (an SSY analogue, or a field on
   the divergent-branch encoding); that form is the design center,
   with only the encoding left to Stage 2. (`bar.warp.sync` is not
   this: it is an explicit convergence *synchronization*, not the
   automatic branch-reconvergence marker.)
   All Xlgpu collectives take an **explicit member mask** from day one
   (the Volta lesson — no warp-synchronous assumptions anywhere in the
   ABI, so a future ITS-style scheduler remains legal).
5. **Memory.** A load/store is 32 per-lane addresses presented to the
   data port's **coalescer**: one address across lanes → broadcast;
   consecutive → burst transactions; scattered → up to 32 separate
   transactions (the half/quarter-warp coalescing concern at width
   32). Results return per lane; the warp's scoreboard bit clears when
   the instruction's data lands, not before. AMOs are RISC-V `A`
   instructions forwarded to the **L2 atomic units** (the model's
   coherence point), with Xlgpu scope bits selecting `.wg/.gpu/.sys`
   ordering — PTX's scoped model mapped onto RVWMO fences.
6. **Sends (sampler / RT / RT-write).** Xlgpu send instructions package
   per-lane operands (texture coords, ray params, RT values) to the
   shared unit and set a scoreboard bit; the warp may retire the send
   and continue until a consuming instruction stalls on the bit. The
   sampler returns per-lane texels out of order across warps (Xe2
   behavior); within a warp, the consuming instruction waits for the
   full vector, as a PTX thread waits for its scalar result.
7. **Synchronization.** `bar.wg` stalls the warp at the Xe-core barrier
   unit until all warps of the workgroup arrive (workgroups are placed
   within one Xe-core, so this never leaves the core — the D3 batch
   rule already guarantees placement). Mask-convergence ops
   (`syncwarp`-analogue) re-merge sub-masks inside a warp where the
   compiler cannot prove reconvergence statically.
8. **Fragment exit.** `discard` clears the lane's mask bit and marks
   the lane dead for the stamp's ZS/ROP payload (no RT write from that
   lane; early-z bookkeeping already done by the backend path). A
   fragment warp ends with the RT-write send carrying per-lane color +
   the stamp's coverage/dead masks to the slice backends.
9. **Retirement.** When the warp's PC exits and its sends drain, its
   slot, GRF slice, and stack are freed and the spawner backfills —
   pull-based, like tile scheduling elsewhere in the model.

**Worked micro-example** (compute warp, `if (tid % 2) saxpy else nop`):
warp of lanes 0–31 issues the condition compare (32 scalar compares),
ballot folds even lanes into mask `0x55555555`; the scheduler issues the
saxpy block with writeback enabled only on even lanes (odd lanes'
loads dropped by the coalescer); mask restores to `0xFFFFFFFF` at
the IPDOM; the warp proceeds converged. One divergent region = one
extra pass over the taken path — the same accounting as CUDA.

---

## Part 3 — Design updates adopted into S0-1 / Xlgpu

1. **Scalar-thread ISA: validated.** PTX's central choice — a scalar
   per-thread ISA with SIMT as an execution property — is exactly the
   RISC-V base decision. Nothing in the study argues for vector
   registers in the shader ISA.
2. **Explicit member masks on every collective, from v1** (`vote`,
   `shfl`, `bar.warp`, redux) — Volta's retrofit, adopted pre-emptively;
   warp-synchronous code is incorrect-by-construction in our ABI.
3. **Scoped synchronization in the ISA**: fences and AMOs carry
   `.wg/.gpu/.sys` scopes; `.gpu` = order at L2. Omitting scopes was
   PTX's documented pre-7.0 weakness; we do not repeat it.
4. **The mask/PC stack is hardware-managed and thread-invisible**
   (user framing, confirmed 2026-11-28): it belongs to the XVE the
   way fetch redirection and the return stack belong to a CPU core.
   The ISA contract is only per-thread semantics + reconvergence no
   later than the IPDOM; the compiler marks reconvergence points
   (the IPDOMs it knows from NIR's structured control flow), and
   hardware does everything else. This supersedes the earlier
   "compiler-managed mask" phrasing: compiler-emitted mask arithmetic
   (AMD-style) would satisfy the same contract, but the LGPU design
   center is the hardware stack.
5. **Uniform datapath: deferred, deliberately.** NVIDIA shipped a
   decade of SIMT without one and added it *below* the ISA (SASS/UR).
   Our v1 all-lanes-uniform execution is the same starting point; a
   uniform register file + scalar pipe is a v2 XVE option that changes
   no ISA contract.
6. **Predication: not required — CLOSED 2026-11-28 (user).** PTX
   predicates nearly every instruction (`@p`), but predication is a
   *scalar-ISA convenience*, not a SIMT requirement: it buys
   if-conversion of short divergent regions and no-fault speculative
   loads, and nothing semantic — any predicated sequence rewrites to
   branches + exec mask + `select`. Existence proofs: SPIR-V has no
   general predication (structured control flow + `OpSelect` only),
   and AMD's GCN/RDNA ISA likewise selects via exec mask + `cndmask`
   rather than per-instruction guards. Xlgpu v1 therefore has **no
   predication**: selective execution = exec mask at the branch layer
   + `select` at the value layer; predicated-load speculation is
   replaced by short masked segments. Accepted cost: a few
   mask/branch instructions per short divergent region (both sides
   are issued either way, so the delta is overhead, not work).
7. **Warp width 32** (revised 2026-11-28, user ruling; was 16):
   the architectural warp matches NVIDIA and AMD-graphics, and the
   physical SIMD width is decoupled from it as an implementation
   choice — a warp may execute over multiple cycles (our model's
   XVE: physical 16, two passes). PTX's warning is absorbed: warp
   size leaks into software (subgroup size, shuffle masks,
   `WARP_SZ`) no matter what the ISA promises — so Xlgpu exposes
   `warp_width` as a queryable constant (CSR) rather than
   pretending it is hidden.
