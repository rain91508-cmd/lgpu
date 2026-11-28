# NVIDIA CUDA SIMT Programming Model and PTX ISA — Study Report

## Summary

PTX is a **per-thread scalar, virtual ISA**: a PTX program “specifies the execution of a
given thread” (PTX ISA, §2.2.1), and SIMT behaviour is what the hardware/ptxas make of
thousands of those scalar threads when they are grouped into 32-thread **warps**.
The warp — not a vector register — is the scheduling/issue unit. Divergence is
serialized execution under masks (pre-Volta: one warp PC + active mask; Volta/CC 7.0+:
per-thread PC and call stack, Independent Thread Scheduling, reconvergence only where
the program explicitly synchronizes, e.g. `__syncwarp` / `bar.warp.sync` and the
`*_sync` warp intrinsics). Everything else a shader-ISA designer should copy is
explicit in PTX and absent from most CPU ISAs: the thread hierarchy in special
registers, named **state spaces**, scoped synchronization (`… .cta/.cluster/.gpu/.sys`)
and a **scoped, weak memory model** whose synchronization only counts for
*morally strong* operation pairs. What PTX does **not** express — physical register
allocation, warp-uniform (uniform-register) execution, instruction scheduling/
scoreboarding — is invented by `ptxas` in the undocumented SASS lowering.

Primary sources, read 2026-11-28:

- **[CPG]** *CUDA Programming Guide* 13.1, §3.2.2 “Hardware Implementation”
  (§3.2.2.1 SIMT Execution Model, §3.2.2.1.1 Independent Thread Scheduling,
  §3.2.2.2 Hardware Multithreading), §5.1 Compute Capabilities.
  https://docs.nvidia.com/cuda/archive/13.1.0/cuda-programming-guide/03-advanced/advanced-kernel-programming.html
- **[PTX]** *PTX ISA* 8.3 (structure unchanged in 8.4/8.5/9.x; chapter/section
  numbers below are 8.3 unless noted): Ch. 1 Introduction, Ch. 2 Programming Model,
  Ch. 3 PTX Machine Model, Ch. 5 State Spaces/Types, Ch. 8 Memory Consistency Model,
  Ch. 9 Instruction Set, Ch. 10 Special Registers.
  https://docs.nvidia.com/cuda/archive/12.3.1/parallel-thread-execution/index.html
- **[VTG]** *Volta Tuning Guide*, §1.4.1.1–1.4.1.2.
  https://docs.nvidia.com/cuda/volta-tuning-guide/index.html

Caveat flagged throughout: NVIDIA does **not** document SASS. Claims about SASS
encodings/control codes/uniform registers in §6 come from secondary/reverse-engineered
literature and NVIDIA forums, not from [CPG]/[PTX].

---

## Findings

### 1. SIMT execution fundamentals

**Warp definition and lane mapping**

- “Each SM creates, manages, schedules, and executes threads in groups of **32
  parallel threads called warps**” [CPG §3.2.2.1]. Warp size is 32 for every compute
  capability in the current table [CPG §5.1, Table 30/33]; PTX phrases it more
  abstractly: a warp is “a maximal subset of threads from a single CTA, such that
  the threads execute the same instructions at the same time… The warp size is a
  machine-dependent constant. **Typically, a warp has 32 threads**”, exposed to code
  as the immediate constant `WARP_SZ` [PTX §2.2.1].
- Partitioning is fixed and software-visible in effect: “each warp contains threads
  of **consecutive, increasing thread IDs with the first warp containing thread 0**”
  [CPG §3.2.2.2; PTX §3.1]. A block of *T* threads has `ceil(T/32)` warps. The
  linearized thread ID is derived from `%tid` within the CTA (see §3), so lanes
  0–31 are the first 32 consecutive IDs, 32–63 the next warp, etc. A thread’s lane
  is `%laneid ∈ [0, WARP_SZ-1]` [PTX §10, Special Registers: `%laneid`].
- “A warp executes **one common instruction at a time**, so full efficiency is
  realized when all 32 threads of a warp agree on their execution path” [CPG
  §3.2.2.1]. Individual threads “start together at the same program address, but
  they have their own instruction address counter and register state and are
  therefore free to branch and execute independently” — that sentence is the whole
  SIMT-vs-SIMD distinction in miniature.
- Half-warp = first/second 16 threads; quarter-warp = 8 [CPG §3.2.2.1]. These
  matter historically for memory coalescing / `ldmatrix` fragment layouts, not as
  scheduling units.

**Scheduling and issue on an SM**

- When an SM is given blocks, “it partitions them into warps and **each warp gets
  scheduled for execution by a warp scheduler**” [CPG §3.2.2.2]. “The execution
  context (program counters, registers, etc.) for each warp … is maintained on-chip
  throughout the warp’s lifetime. Therefore, **switching between warps incurs no
  cost**. At each instruction issue cycle, a warp scheduler selects a warp with
  threads ready to execute its next instruction (the active threads of the warp)
  and issues the instruction to those threads.”
- SMs are **in-order issue, no branch prediction, no speculative execution**;
  instructions are pipelined and parallelism comes from ILP within a thread plus
  “extensive thread-level parallelism through simultaneous hardware multithreading”
  [CPG §3.2.2 preamble].
- **Sub-partitions / schedulers:** [CPG]’s architecture-common text deliberately
  does not fix the scheduler count — it is per-generation in the tuning guides /
  whitepapers. Volta’s guide states “Each Volta SM includes **4 warp-scheduler
  units**” [VTG §1.4.1.1], and the 4-partition SM (SMSP = SM sub-partition, one warp
  scheduler + its own register-file slice and execution pipes, warp resident on
  that partition for life) has remained the template through Ampere/Hopper/
  Blackwell in NVIDIA’s architecture material. The commonly documented sustained
  rate for Volta–Hopper is **1 warp instruction issued per cycle per
  sub-partition, i.e. up to 4 warp-instructions/cycle/SM** (secondary/Nsight
  documentation; not stated as an architectural guarantee in [CPG]). Do not treat
  “4” as a PTX/CUDA guarantee — a shader ISA should treat scheduler count and
  dual-issue (some generations could issue a second instruction from the same/different
  warp in limited cases) as microarchitecture, not model.
- A warp is issued to a *pipe*, not to 32 identical “cores” in the abstract: FP32,
  INT, FP64, SFU/MUFU, LSU, tensor pipes have different widths/throughputs per SMSP,
  so a 32-lane instruction may occupy a narrower pipe for multiple cycles. Those
  throughputs are in [CPG §5.1] per-CC throughput tables, not in PTX.

**Why many resident warps: latency hiding and occupancy**

- There is no out-of-order window or large cache hierarchy to hide the hundreds-of-
  cycles latency of a global load or the multi-cycle latency of dependent ALU ops.
  The SM hides it by **barrel-style interleaving**: while warp A stalls, its scheduler
  issues warp B, C, … — free, because all resident warps’ registers/PCs are already
  on chip (above). If no warp in a partition is *eligible* (all stalled on scoreboard/
  barrier/memory), that partition’s issue slot is simply lost.
- **Occupancy** = active (resident) warps per SM ÷ maximum resident warps per SM
  [CPG Occupancy section; Nsight definition]. Concrete maxima [CPG §5.1]:
  max resident warps/SM = **32 on CC 7.5 (1024 threads), 64 on CC 8.0 and 9.0
  (2048 threads), 48 on CC 8.6 / 8.9 / 12.x (1536 threads)**; max 1024 threads/block;
  max resident blocks/SM 16–32 depending on CC.
- Residency is limited by whichever runs out first: warp/thread slots, block slots,
  **registers** (the SM register file is partitioned among resident warps — more
  registers/thread ⇒ fewer warps) and **shared memory per block** [CPG §3.2.2.2].
  If a block cannot fit even once, launch fails.
- Design lesson, with the standard caveat: occupancy is a *means* to latency hiding,
  not a goal. ILP within a thread (independent instructions, multiple accumulators)
  hides latency with fewer warps, and forcing occupancy by capping registers can
  cause `.local` spills that cost more than the extra warps gain — NVIDIA’s own
  occupancy guidance and Volta guide (max 64 warps/SM on Volta, as on Pascal
  [VTG §1.4.1.3]) make this trade-off explicit.

### 2. Thread divergence and reconvergence

**The model-level statement (both eras)**

> “If threads of a warp diverge via a data-dependent conditional branch, the warp
> executes each branch path taken, **disabling threads that are not on that path**”
> [CPG §3.2.2.1]. “Branch divergence occurs **only within a warp**; different warps
> execute independently regardless of whether they are executing common or disjoint
> code paths.”

Cost is therefore serial in the number of distinct paths *actually taken* by a warp:
a 2-way split costs both sides at partial lane utilization; a 32-way split can cost
~32 passes. Predication (`@p`, `selp`/`slct`) is the short-sequence alternative to
branching.

**Pre-Volta (CC < 7.0): single PC + active mask + reconvergence stack**

- Official description: “warps used a **single program counter shared amongst all
  32 threads in the warp together with an active mask** specifying the active
  threads of the warp. As a result, threads from the same warp in divergent regions
  or different states of execution cannot signal each other or exchange data, and
  algorithms requiring fine-grained sharing of data guarded by locks or mutexes can
  lead to deadlock” [CPG §3.2.2.1.1; identical text in PTX §3.2].
- The classic hardware realization (described in NVIDIA’s older guides/talks and
  the microarchitecture literature, **not** specified by PTX): a per-warp **SIMT
  stack**. Each entry is `{active mask, next PC, reconvergence PC}`. At a divergent
  branch the hardware pushes the reconvergence point — the **immediate
  post-dominator (IPDOM)** of the branch, i.e. the nearest instruction that all
  paths from the branch must reach — executes one taken path under its sub-mask,
  then the other, then pops and restores the full mask at the IPDOM. In SASS this
  was made explicit with `SSY` (set synchronization point) / `SYNC` instructions
  emitted by the compiler; nested divergence nests stack entries. Reconverging at
  the IPDOM rather than at function end is what makes structured `if/else` cheap.
- Consequence programmers relied on (and Volta broke): *warp-synchronous* execution —
  implicit lockstep, shared-memory exchange within a warp with no synchronization,
  and implicit reconvergence at the IPDOM after every divergent region.

**Volta+ (CC ≥ 7.0): Independent Thread Scheduling (ITS)**

- “*Independent thread scheduling* allows full concurrency between threads,
  regardless of warp… the GPU **maintains execution state per thread, including a
  program counter and call stack**, and can yield execution at a per-thread
  granularity… A schedule optimizer determines how to group active threads from
  the same warp together into SIMT units. This retains the high throughput of SIMT
  execution… but with much more flexibility: **threads can now diverge and
  reconverge at sub-warp granularity**” [CPG §3.2.2.1.1; PTX §3.2].
- What that enables: forward progress between divergent threads of one warp —
  producer/consumer and lock/mutex algorithms *within* a warp that could deadlock
  pre-Volta, and per-thread yielding while waiting on data produced by another
  thread of the same warp.
- What it removes: any guarantee of lockstep or of *when* reconvergence happens.
  “Warp-synchronous code … should be revisited… Developers should **explicitly
  synchronize such code using `__syncwarp()`**” [CPG §3.2.2.1.1]. In PTX terms:
  - `bar.warp.sync mask` (see §4) — reconverges and memory-orders the named lanes;
    CUDA `__syncwarp(mask)`.
  - All collective warp ops became explicit-participation forms: `vote.sync`,
    `shfl.sync`, `match.sync`, `redux.sync`, `activemask` — the caller supplies the
    **member mask** of lanes that must arrive; using the old non-`.sync` forms /
    assuming the full warp is present is incorrect under ITS [VTG §1.4.1.2: warp
    intrinsics must move to the `*_sync` counterparts taking an explicit mask;
    reads/writes exchanged via memory inside a warp need `__syncwarp()` between
    steps; a `bar.sync` must be reached by all non-exited threads of the block].
  - Starvation/deadlock caveat inverts: with ITS the *scheduler* is allowed, but
    not required, to interleave divergent paths in a particular order, so code must
    not depend on a specific interleave either.

**What PTX itself guarantees vs. leaves to the implementation**

- PTX defines a **per-thread** semantics: each thread has its own registers, PC
  (conceptually) and execution; instructions are predicated per thread (`@p`);
  a thread’s own program order is respected subject to the memory model (§5).
- PTX § on divergence of threads in control constructs (Ch. 9, control-flow
  introduction / `bra`): all control constructs are **assumed divergent unless
  marked `.uni`**; “for divergent control flow, the **optimizing code generator
  automatically determines points of re-convergence**” — i.e. reconvergence-point
  *placement* is explicitly delegated to ptxas/SASS, and a PTX author “can ignore
  the issue of divergent threads” for correctness, using `.uni` only as a
  performance assertion that a branch is warp-uniform (all active threads have the
  same predicate/target — using `bra.uni` on a genuinely divergent branch is
  outside the contract).
- PTX does **not** specify: the SIMT stack, SSY/SYNC, IPDOM computation, mask
  representation, scheduling order of divergent paths, or any lockstep timing.
  Those are SASS/microarchitecture. Conversely, PTX **does** specify the explicit
  convergence/synchronization instructions (`bar.warp.sync`, `*.sync` collectives,
  `bar.sync`) and the memory-model consequences of omitting them — under ITS,
  correctness must be expressed with those, never inferred from execution timing.

### 3. PTX as a virtual ISA

**Scalar-first design**

- “PTX defines a virtual machine and ISA for general purpose parallel thread
  execution. PTX programs are **translated at install time to the target hardware
  instruction set**” [PTX §1.1–1.2]. Goals: a stable, machine-independent ISA
  spanning GPU generations, a code-distribution format, and a common target for
  C/C++/other compilers — i.e. exactly the role a virtual shader ISA plays.
- A PTX instruction names **scalar operands belonging to one thread**:
  `add.f32 %f2, %f2, 0.5;` `ld.global.b32 %r2, [%rd1];` `mov.u32 %r1, %tid.x;`
  [PTX §4.3 example]. There is no vector length in an ordinary arithmetic/load
  instruction, no lane operand, and branching is per-thread (`@%p bra label;`).
  SIMT emerges because the *same* PTX instruction stream is instantiated for every
  thread, threads are grouped into warps by the machine model (Ch. 3), and the
  hardware issues a warp’s common next instruction once across its lanes.
  [CPG §3.2.2.1 states the contrast explicitly: “SIMD vector organizations expose
  the SIMD width to the software, whereas SIMT instructions specify the execution
  and branching behavior of a single thread.”]
- The exceptions prove the rule — the only PTX instructions whose semantics are
  intrinsically multi-thread are the explicitly collective ones in §4
  (`vote/shfl/redux/match`, `bar.*`, `mma/wgmma`, `ldmatrix`), and each names its
  participating group (mask, `.sync.aligned`, warpgroup) in the instruction.
  Even there, operands/accumulators are described as per-thread *fragments* of a
  distributed matrix.
- Predication is first-class and scalar: most instructions take an optional guard
  `@p` / `@!p` where `p` is a `.pred` register [PTX §4.3.2]. This is how short
  divergent sequences are lowered without branches, and how SASS predication is
  seeded.
- Registers are **virtual and unbounded in number** (declared `.reg .b32 %r<100>;`
  etc.); physical allocation is ptxas’s job (§6).

**Thread hierarchy exposed by PTX [PTX §2.2]**

| Level | Size / identity | Notes |
|---|---|---|
| Thread | one scalar agent; unique `tid` in its CTA | executes the PTX program |
| Warp | typically 32 threads, sequentially numbered lanes | maximal subset of one CTA executing the same instruction at the same time; `WARP_SZ` |
| Warpgroup | **4 warps = 128 threads** (Hopper, `sm_90+`) | the issuing group for `wgmma.mma_async`; consecutive warps of a CTA. (Definition from the `wgmma` instruction section, PTX Ch. 9; CUTLASS/Hopper material states it identically.) |
| CTA (cooperative thread array) = CUDA thread block | 1D/2D/3D shape `ntid`; max 1024 threads in CUDA terms | threads communicate via `.shared`, synchronize with `bar.sync`; one CTA runs on one SM |
| Cluster ( `sm_90+`) | group of CTAs, 1D/2D/3D `cluster_nctaid`, rank `cluster_ctarank` | CTAs co-resident (on one GPC), can access each other’s shared memory (distributed shared memory) and synchronize cluster-wide; explicit vs implicit (1×1×1) launch distinguished by `%is_explicit_cluster` |
| Grid | grid of clusters / of CTAs, shape `nctaid` / `nclusterid`, temporal `%gridid` | independent CTAs/clusters; no inter-cluster synchronization in the model |

**Special registers [PTX Ch. 10, §4.4 Table 3]** — predefined, read-only, in
`.sreg`, read with `mov`/`cvt`:

- Thread/CTA: `%tid.{x,y,z}` (`.v4.u32`), `%ntid.{x,y,z}`, `%ctaid.{x,y,z}`,
  `%nctaid.{x,y,z}` — CUDA `threadIdx/blockDim/blockIdx/gridDim`.
- Warp/lane: `%laneid` (0…`WARP_SZ-1`), `%warpid` (warp ID — documented as not
  stable/only loosely specified across an execution; do not use for correctness
  beyond identification), `%nwarpid`, `%lanemask_{eq,lt,le,gt,ge}` (bitmask of lanes
  with laneid equal/less/greater than own — the building block for segmented
  collectives).
- Cluster: `%clusterid`, `%nclusterid`, `%cluster_ctaid`, `%cluster_nctaid`,
  `%cluster_ctarank`, `%cluster_nctarank`, `%is_explicit_cluster`.
- Machine/misc: `%smid`, `%nsmid`, `%gridid`, `%clock`, `%clock64`, `%pm0–%pm7`
  (perf counters), `%envreg<32>`, plus dynamic/reserved shared-memory size
  registers in newer versions (`%dynamic_smem_size`, `%total_smem_size`, …).

**State spaces [PTX §5.1, Tables 6–7]** — a state space is part of the variable
declaration *and* effectively of the memory instruction (`ld.global`, `st.shared`),
not of a unified pointer type; generic addressing + `cvta`/`isspacep` bridges spaces.

| Space | Sharing | Access | Addressable | Meaning |
|---|---|---|---|---|
| `.reg` | per-thread | R/W | No | virtual registers, fast |
| `.sreg` | per-CTA (values per-thread) | RO | No | special registers above |
| `.const` | per-grid/context | RO | Yes | host-initialized constant memory (constant-cache backed) |
| `.global` | context (all threads + host) | R/W | Yes | device memory, persistent across launches |
| `.local` | per-thread | R/W | Yes | private spill/stack/array space — physically backed by device memory (L1/L2 cached), *not* registers |
| `.param` | per-grid for kernel params (RO); per-thread for function params | RO / R/W resp. | Yes (restricted) | kernel/function arguments (`.param::entry` / `::func` in newer PTX) |
| `.shared` | per-CTA, visible cluster-wide as `.shared::cta` vs `.shared::cluster` | R/W | Yes | on-chip SMEM, lifetime of the defining CTA |
| `.tex` | context | RO | No (opaque refs) | legacy texture space, deprecated as a state space; textures/surfaces are now opaque objects accessed by `tex`/`suld` family |

**Data types [PTX §5.2]**

- Integer: `.s8/.u8, .s16/.u16, .s32/.u32, .s64/.u64`; untyped bits
  `.b8/.b16/.b32/.b64/.b128`; predicate `.pred` (1-bit).
- Floating point: `.f16, .f32, .f64`, plus alternate formats carried in bit types:
  `.bf16` (8 exp/7 mant), `.tf32` (in `.b32`), FP8 `.e4m3/.e5m2`, and in newer PTX
  FP6/FP4 packed formats — the register *declaration* type and the instruction’s
  arithmetic type can differ for these.
- Packed/vector forms: `.v2/.v4` vectors of scalars and packed SIMD-in-register
  types such as `.f16x2, .bf16x2, .s32x2/.u8x4` (version-dependent) — note these are
  *within-thread* packing (one register holding 2–4 sub-words), unrelated to warp
  width. This is PTX’s only concession to “vector” arithmetic, and it is per-thread.
- Opaque handles: `.texref, .samplerref, .surfref` (64-bit handles), tensor-map
  (`.tensormap`, 128-byte object, Hopper+).

### 4. PTX instruction categories most relevant to designing a GPU shader ISA

All in [PTX Ch. 9]. Syntax pattern: `opcode{.qualifiers}.type dst, srcs;` with
optional `@p` guard.

**Control flow (§9.7.14 in 8.3 numbering; “Control Flow Instructions”)**

- `bra{.uni} target;` — (possibly predicated) branch. `.uni` asserts warp-uniform
  (see §2). Unconditional form is the loop/back-edge workhorse.
- `brx.idx` — indexed multi-way branch through a table (switch lowering).
- `call{.uni} (rets), func, (args);` / `ret{.uni};` — device functions with a PTX
  ABI in `.param` space; `.uni` asserts uniform call/return (all participating
  threads call the same function together), which permits a cheaper shared return
  address; non-uniform calls need per-thread return state — under ITS this maps to
  the per-thread call stack.
- `exit;` — terminate this thread (remaining lanes continue; exited threads are
  excluded from barriers — “non-exited threads” language in `bar` semantics).
  Also `trap;`, `brkpt;`.

**Synchronization and atomics (Parallel Synchronization & Communication)**

- `bar.sync id{, count};` / `barrier.cta.sync{.aligned}` — CTA barrier over the
  16 named barrier resources (0–15) of a CTA; `count` (multiple of warp size)
  enables named/sub-group barriers; default = all CTA threads. Includes memory
  ordering: prior accesses of participating threads are performed/visible before
  post-barrier accesses. Variants: `bar.arrive` (split arrive/wait), `bar.red.
  {popc,and,or}` (barrier + cross-thread reduction, the `__syncthreads_count/and/or`
  lowering). `barrier.cluster.arrive/wait{.aligned}` extends the idea cluster-wide.
- `bar.warp.sync mask;` — warp barrier: waits until all lanes named in the 32-bit
  `mask` have arrived, reconverges them, and orders their prior memory accesses
  for each other. This is `__syncwarp(mask)`, the ITS-era replacement for assumed
  lockstep.
- `membar.level;` (legacy: `.cta`, `.gl`, `.sys`) and its modern replacement
  `fence{.sem}{.scope};` with `.sem ∈ {.sc, .acq_rel, .acquire, .release}`
  (default `.acq_rel`) and `.scope ∈ {.cta, .cluster, .gpu, .sys}`; plus
  `fence.proxy.*` for ordering between memory *proxies* (generic vs async/TMA/
  tensormap — required e.g. between ordinary `st.shared` and a `wgmma`/TMA read of
  the same bytes), and `mbarrier.*` (Hopper async barriers in shared memory:
  `init/arrive/expect_tx/try_wait`, used with TMA/`cp.async.bulk`).
- `atom{.sem}{.scope}{.ss}.op.type` and `red{...}.op` (same, result discarded):
  ops `add, min, max, inc, dec, and, or, xor, exch, cas` (and float `add`, newer
  `min/max` on FP, `.noftz` variants). `.sem ∈ {.relaxed, .acquire, .release,
  .acq_rel}` (default `.relaxed` in the scoped forms), scope as for `fence`.
  Semantics are per-location RMW atomicity *at the stated scope* — an `.cta`-scoped
  atom on global memory is only guaranteed atomic w.r.t. that CTA’s observers in
  the model (§5). `red` is the fire-and-forget form compilers emit when the old
  value is unused.

**Warp-level primitives**

- `vote{.sync}.{all,any,uni}.pred p, q, membermask;` and
  `vote{.sync}.ballot.b32 r, q, membermask;` — reduce a per-lane predicate across
  the named lanes: all/any/uniform, or a 32-bit ballot bitmask (bit *i* = lane *i*’s
  predicate). Legacy non-`.sync` `vote` assumes implicit convergence.
- `shfl.sync.{idx,up,down,bfly} d{|p}, a, lane/delta, segmask, membermask;` —
  register-to-register lane exchange with no memory: `idx` = arbitrary source lane
  (broadcast when constant), `up/down` = lane ± delta, `bfly` = lane XOR butterfly
  value (reductions/scans in log₂32 = 5 steps). The third operand bounds/segments
  the shuffle (width/segment mask, e.g. 31 = full warp), enabling sub-warp segments.
  Optional predicate output reports whether the source lane was in-segment/active.
- `redux.sync.op{.type} d, a, membermask;` (sm_80+) — single-instruction warp
  reduction: `add/min/max/and/or/xor` over integers (FP32 forms on newer targets),
  replacing a 5-step `shfl` tree when only the total is needed (result delivered
  to all participating lanes).
- `match.sync.{any,all}` — group lanes holding equal values (histogram/aggregation);
  `activemask.b32` — mask of lanes currently converged with the caller at this PC
  (the honest way to build a member mask under ITS); `elect.sync` (Hopper+) —
  elect one lane of the named set (e.g. the single thread that issues a TMA op).
- `movmatrix.sync.aligned.m8n8{.trans}.b16 d, a;` — register-fragment transpose/
  redistribution of an 8×8 `.b16` matrix tile across the warp, companion to `mma`.

**Memory instructions**

- `ld{.sem/.weak/.volatile}{.ss}{.cache-op}{.vec}.type d, [addr];` /
  `st{.sem/.weak/.volatile}{.ss}{.cache-op}.type [addr], a;` plus `ldu` (uniform/
  through-texture-path load, legacy), `prefetch`, `discard`.
  - Cache operators are *hints, never semantics*: loads `.ca` (all levels, default),
    `.cg` (L2 only), `.cs` (streaming/evict-first), `.lu` (last use), `.cv`
    (volatile, don’t cache/re-fetch), `.nc` via `ld.global.nc` (non-coherent/texture
    path, read-only data); stores `.wb` (default), `.cg`, `.cs`, `.wt`
    (write-through), plus L2 eviction-policy / `createpolicy` hints on newer PTX.
  - `.volatile` = the access must actually be performed and not be merged/elided
    by the compiler — explicitly **not** a synchronization operation (contrast
    C `volatile` misuse); `.weak` (default for plain `ld/st`) = no synchronization,
    ordering only from data dependence and explicit fences/barriers (§5).
  - `.vec` (`.v2/.v4`) widens one thread’s access (e.g. `ld.global.v4.f32` = 128-bit
    load) — per-thread vectorization for coalescing/bandwidth, again not warp width.
- `ldmatrix.sync.aligned.m8n8.x{1,2,4}{.trans}.shared.b16` / `stmatrix` — each lane
  supplies one row address; hardware loads 8×8 `.b16` tiles from shared memory
  directly into the register-fragment layout `mma` consumes, with optional on-the-fly
  transpose. The canonical example of an instruction whose *sole* purpose is feeding
  a collective math op without register shuffles.

**Texture / surface (Texture Instructions; Surface Instructions)**

- `tex.{1d,2d,3d,cube,…}{.level}.v4.type d, [texref, coords…];` — sampled fetch
  through a texture object: addressing modes, filtering, and format conversion are
  properties of the opaque object, not the instruction stream.
- `tld4` — texture gather (returns one component from the 2×2 texel footprint,
  for shadow/gather filtering); `txq` — texture query (size/levels); `istex`
  family in newer naming.
- `suld` (surface load), `sust` (surface store), `sured` (surface reduction),
  `suq` (surface query) — surfaces are the *writable* counterpart of textures,
  addressed by byte/pixel coordinates through a `.surfref`.
- Model note: texture/surface accesses are **outside the PTX memory consistency
  model** (§5) and their caches are not coherent with global writes in the same
  kernel [PTX §2.3, §8.1].

**Special-function approximations (Floating-Point / SFU instructions)**

- Suffix `.approx` selects the hardware special-function-unit approximation
  (MUFU in SASS) instead of a correctly-rounded software sequence; `.ftz` flushes
  denormals. The shader-relevant set, all `.f32` (with `.f16/.f16x2` forms for some):
  `ex2.approx` (2ˣ), `lg2.approx` (log₂x), `rcp.approx` (1/x), `rsqrt.approx`,
  `sqrt.approx`, `sin.approx`, `cos.approx` (argument in *turns/radians as
  documented per instruction — `sin/cos` take radians after range reduction in PTX,
  hardware works in revolutions*), `tanh.approx` (`.f32`, and `.f16` on sm_75+ —
  the transformer-activation fast path). Precise forms (`div.rn`, `sqrt.rn`,
  `rcp.rn` where available) cost multi-instruction Newton refinement seeded by the
  approximation. Accuracy bounds for each `.approx` form (max ULP error) are
  tabulated in [CPG]’s Mathematical Functions appendix — a designer must publish
  equivalents; “approx” without a stated error bound is not implementable from PTX
  alone. (*Implementation note, secondary sources: compilers fold `exp(x)` into
  `mul by log2(e)` + `ex2.approx`.)
- Integer/video packed ops (`dp4a`, `vadd/vmin/vmax` etc.) exist for the same
  reason: cheap per-thread sub-word SIMD for inference/media kernels.

**Tensor / matrix instructions (survey)**

- `mma.sync.aligned.mMnNkK{.row/.col}.dtype.atype.btype.dtype` (Volta+, sm_70) —
  warp-synchronous `D = A·B + C` on register fragments distributed over 32 lanes.
  Canonical shapes: `m16n8k16` (FP16/BF16→FP32), `m16n8k8` (TF32/FP64 variants),
  `m16n8k32` (INT8), `m8n8k4` (FP64), plus sparse `mma.sp` (2:4 structured sparsity
  with metadata operand) and FP8 `e4m3/e5m2` forms on Hopper+. `.aligned` asserts
  all lanes execute the same instruction — a convergence contract, not a hint.
- `wmma.*` — the older, more abstract warp-matrix API surface in PTX
  (`wmma.load/mma/store` with opaque fragments); largely superseded by explicit
  `mma.sync` + `ldmatrix` in performance code.
- `wgmma.mma_async.sync.aligned.m64nNkK…` (Hopper, sm_90a) — **warpgroup** (128
  threads) asynchronous MMA: `M=64`, `N=8…256`, A from registers or shared memory
  (64-bit matrix descriptor), B **only** from shared memory via descriptor,
  accumulator in registers. Lifecycle is explicit and unlike any scalar op:
  `wgmma.fence` (before first use / between register reuse) → issue one or more
  `wgmma.mma_async` → `wgmma.commit_group` → `wgmma.wait_group N` (wait until ≤ N
  groups outstanding before reading accumulators). This asynchrony — tensor pipe
  running while scalar pipes prefetch — is the Hopper performance model.
  (Blackwell adds `tcgen05.mma` with accumulators in tensor memory; beyond survey
  scope here, same fence/commit/wait pattern.)

### 5. The PTX memory consistency model

Chapter 8 of [PTX], applicable to programs on **sm_70+** (the model was formalized
with PTX 6.0 / Volta). Axiomatic, in the style of modern CPU weak-memory models
(relations: program order `po`, reads-from, coherence, causality/synchronizes-with,
with axioms forbidding certain cycles/outcomes), but with two GPU-specific twists:
**scopes** and **proxies**.

**Operations and strength [PTX §8.4–8.6]**

- Every memory op is a read, write, or RMW on bytes; plain `ld/st` default to
  **`.weak`** — no ordering or atomicity guarantee beyond per-location behaviour
  for non-racing accesses.
- A **strong** operation is a fence, or an op qualified `.relaxed`, `.acquire`,
  `.release`, `.acq_rel` (also `.volatile`/`.mmio` count as strong for atomicity
  classification in current versions). Strength is orthogonal to scope:
  - `.relaxed` — atomic (single-copy atomicity vs. morally strong peers) but
    orders nothing else.
  - `.acquire` — no later (in `po`) memory op of this thread may be observed
    before it; pairs with a release to form synchronizes-with.
  - `.release` — no earlier `po` op may be observed after it.
  - `.acq_rel` — both (RMWs, fences); `fence.sc` additionally participates in a
    single total order of `.sc` fences per scope — PTX has no `.sc` loads/stores;
    sequential consistency is recovered as `fence.sc.scope` + relaxed ops (see the
    PTX Writers’ Guide Atomics ABI mappings for C++ `seq_cst`).
- **Scopes** [PTX §8.5]: `.cta` ⊂ `.cluster` ⊂ `.gpu` ⊂ `.sys` — the set of threads
  an operation is ordered/atomic *with respect to*. Legacy `membar` levels map as
  `.cta→.cta`, `.gl→.gpu`, `.sys→.sys`. Narrower scope = cheaper (CTA scope can be
  satisfied on-SM; `.gpu` must reach the device-wide coherence point, conventionally
  L2; `.sys` must reach system memory / CPU and peer devices).

**Morally strong operations [PTX §8.7] — the key definition**

> Two operations are *morally strong* relative to each other iff (1) they are
> related in program order, **or** each is strong and **specifies a scope that
> includes the thread executing the other**; (2) both are performed via the **same
> proxy**; and (3) if both are memory operations, they **overlap completely**.

Almost every axiom is stated only over morally strong pairs. Consequences:

- A `.cta`-scoped release in CTA 0 and a `.cta`-scoped acquire in CTA 1 reading the
  same flag **do not synchronize** — each scope fails to include the other thread —
  even though both are “acquire/release”. The same code with `.gpu` does. Scope
  mismatch is a silent non-synchronization, not an error.
- Only morally strong conflicting ops get single-copy atomicity / coherence
  guarantees; conflicting ops that are *not* morally strong and not ordered by
  causality are a **data race**. Unlike C/C++, PTX gives racy programs defined
  (if weak) behaviour in most cases — the model does not declare the whole program
  undefined — **except** programs with *mixed-size* data races, to which the axioms
  do not apply at all [PTX §8.7.1 and following].
- Proxies (formalized in PTX 7.5+): ordinary ops use the *generic* proxy; TMA/async
  copies and tensor ops use the *async* proxy; texture/surface have their own.
  Morally strong requires the same proxy — hence `fence.proxy.async` is needed
  between generic-proxy writes and async-proxy reads of the same shared bytes,
  on top of any barrier.

**How this differs from a CPU memory model (e.g. x86-TSO, Arm, C++11)**

| Aspect | CPU models | PTX |
|---|---|---|
| Default ordering | x86: fairly strong (TSO); Arm/C++: weak but *unscoped* | Weak (`.weak` default) **and scoped** — ordering is always “ordering *for whom*” |
| Synchronization domain | Whole system (or shareability domains on Arm — the closest analogue: inner/outer shareable ≈ `.gpu`/`.sys`) | Four explicit domains mirroring the machine hierarchy (CTA/cluster/GPU/system); programmers routinely synchronize at sub-device scope for performance |
| SC | Default-ish on x86; `seq_cst` ops in C++ | No SC loads/stores; only `fence.sc.scope`, expensive and rarely emitted except for C++ `seq_cst` ABI lowering |
| Races | C/C++: UB; hardware models: defined but discouraged | Defined weak semantics for ordinary races; only mixed-size races escape the model |
| Heterogeneity | One agent type | Threads, async copy engines, tensor units and the CPU are distinct *proxies*/agents; cross-proxy ordering needs its own fences |
| Exclusions | — | Texture/surface (and `ld.global.nc`) accesses are outside the model entirely [PTX §8.1] |

Design takeaway: PTX’s model is “C++11-style acquire/release, *plus* a scope on
every strong operation, *plus* moral strength as a precondition for synchronization
to exist at all”. A shader ISA that omits scopes forces all synchronization to
system/device strength and pays for it on every barrier-adjacent access.

### 6. What the PTX-to-SASS step adds that PTX does not express

PTX → cubin is done by **`ptxas`**, the “optimizing backend compiler [that]
optimizes and assembles PTX source modules to produce corresponding binary object
files” [PTX §4], invoked at install/JIT time by the driver or offline by `nvcc`.
SASS is the real, per-architecture machine code (fixed 128-bit instructions since
Volta, per secondary sources) and is **not documented by NVIDIA** — everything
below beyond ptxas’s existence is from reverse engineering (Jia et al. Volta/Turing
dissections and successors) and should be treated as observed behaviour, not contract.

1. **Physical register allocation.** PTX registers are unlimited virtuals; ptxas
   allocates the finite per-thread register file (≤255 registers/thread on most
   targets), decides spilling to `.local`, sets the kernel’s register count — and
   thereby *determines occupancy* (§1). It also does liveness-driven reuse,
   rematerialization, and constant-bank (`c[bank][offset]`) placement for immediates
   and kernel parameters.
2. **Uniform registers / uniform datapath.** Where the target provides it, ptxas
   performs warp-uniformity analysis: a value provably identical in all 32 lanes
   (kernel arguments, `%ctaid`-derived bases, uniform loop counters, `bra.uni`
   conditions) is allocated to a **uniform register (`URx`)** — one copy per warp in
   a small separate register file — and computed once on a scalar **uniform
   datapath** (`UADD/UIMAD/ULDC/…` SASS ops, uniform predicates `UPx`), freeing
   per-thread registers and vector-pipe slots. PTX has no uniform type, register
   class, or instruction for any of this; `bra.uni` is merely a hint that helps the
   analysis. (Attribution nuance: uniform registers are clearly documented in
   reverse engineering of **Turing (sm_75) onward**; sources differ on Volta
   (sm_70) SASS, which introduced the 128-bit encoding and scheduling control but
   a more limited uniform facility. The mission’s “Volta+” framing is right for
   the encoding/scheduler changes, loose for URs specifically.)
3. **Instruction scheduling control.** Volta+ SASS instructions carry an embedded
   **control bundle** chosen statically by ptxas: fixed stall counts, yield bit,
   read/write scoreboard barriers (wait masks) for variable-latency results, and
   operand **reuse-cache flags**. PTX expresses none of this — it has no latency,
   scoreboard, or dual-issue model; ptxas software-pipelines, reorders within the
   memory model, forms dual-issued pairs where the target allows, and inserts the
   `SSY/SYNC`-style (pre-Volta) or convergence-barrier (`BSSY/BRA`, `BAR.SYNC` —
   Volta+) SASS that realizes §2’s reconvergence.
4. **Instruction selection and fusion.** One PTX op may become several SASS ops
   (precise `div.rn.f32` → MUFU seed + Newton iterations + fixups; 64-bit arithmetic
   → carry chains) or several PTX ops one SASS op (`mul+add` → `FFMA`, 3-input logic
   → `LOP3`, shift-add → `SHF/LEA`); `.approx` ops become single `MUFU.*`. Address
   arithmetic is folded into SASS memory-operand forms (`[R+UR<<scale+imm]`) that
   PTX, with its explicit `add`/`shl`/`cvta` sequence, does not have.
5. **ABI and launch reality.** Calling conventions (which params go in constant
   bank vs registers, stack layout in `.local`, `.maxnreg` enforcement), texture/
   surface handle binding, relocation, and the final per-`sm_XX` cubin are all
   ptxas/driver products. This is why PTX is forward-compatible (old PTX JITs onto
   new hardware) but SASS is not, and why two PTX-identical kernels can differ in
   performance after a toolkit upgrade: the contract is PTX; the performance lives
   in SASS.

---

## Could not verify

- **Exact per-generation scheduler counts/issue rates as an official guarantee:**
  [CPG]’s common sections do not state “4 schedulers, 1 issue/cycle/partition”;
  the “4 warp schedulers” figure is official for Volta [VTG §1.4.1.1] and in
  per-architecture whitepapers, but should not be quoted as architecture-invariant.
- **SASS details (§6 items 2–4):** NVIDIA publishes no SASS ISA reference; control-bundle
  fields, UR counts, and opcode forms are reverse-engineered and version-dependent.
- **Pre-Volta SIMT-stack entry format / SSY semantics:** well attested in the
  microarchitecture literature and older SASS dumps, but not specified in current
  [CPG]/[PTX]; presented above as realization, not specification.
- PTX section numbers shift slightly between ISA versions (8.3 vs 9.x renumbering
  of Ch. 9 subsections); instruction names/semantics cited are stable across them.

## Sources

- CUDA Programming Guide 13.1, §3.2.2, §5.1 — https://docs.nvidia.com/cuda/archive/13.1.0/cuda-programming-guide/03-advanced/advanced-kernel-programming.html and https://docs.nvidia.com/cuda/archive/13.1.0/cuda-programming-guide/05-appendices/compute-capabilities.html — read 2026-11-28, verified live (browser_open / index).
- PTX ISA 8.3 — https://docs.nvidia.com/cuda/archive/12.3.1/parallel-thread-execution/index.html — read 2026-11-28, verified live (browser_open, Ch. 1–5, §8.7 via index).
- Volta Tuning Guide, §1.4.1 — https://docs.nvidia.com/cuda/volta-tuning-guide/index.html — read 2026-11-28, index.
- PTX Writer’s Guide to Interoperability, Atomics ABI — https://docs.nvidia.com/cuda/archive/13.0.1/hopper-tuning-guide/ptx-writers-guide-to-interoperability/atomic-abi.html — read 2026-11-28, index.
- Lustig, Cooksey & Giroux, “A Formal Analysis of the NVIDIA PTX Memory Consistency Model”, ASPLOS 2019 (background on moral strength / scopes) — https://raw.githubusercontent.com/NVlabs/ptxmemorymodel/master/PTXMemoryModelASPLOS2019.pdf — index.
- Secondary SASS material (flagged non-official in §6): Jia et al. Volta/Turing dissections and successors, summarized at https://florianmattana.com/posts/sass_king/ — index.
