# LGPU Shader ISA Specification — RISC-V Base + Xlgpu Extension

**Status:** v0.1 draft, 2026-11-28. Defines the instruction set executed
by shader threads on the LAVA-GPU (LGPU) Xe-core, per
`LGPU_Implementation_Plan.md` S0-1. References: the RISC-V unprivileged
ISA; PTX ISA 8.3 and the CUDA Programming Guide (per
`NVIDIA_SIMT_PTX_Study.md`); the AMD RDNA 2 / RDNA 3.5 ISA reference
guides and LLVM AMDGPU documentation (per the 2026-11-28 AMD ISA
study). Companion documents: `LAVA-GPU_HW_Architecture.md` (the
hardware this ISA runs on; §6 formats), `Base_Model_Spec_LAVA-GPU.md`.

**Conventions.** A *thread* is one scalar lane's worth of architectural
state. A *warp* is 32 threads executed by one XVE under one PC. A
*workgroup* is the set of warps launched together into one Xe-core,
sharing SLM and `bar.wg`. "Must" statements about compiler output are
ABI obligations (§9), not hardware checks, unless stated otherwise.

---

## 1. Execution model (normative summary)

1. **Per-thread scalar semantics.** Every instruction is defined as if
   executed by one thread on its own registers, in program order,
   subject to the memory model (§7). This is the only semantic
   contract; SIMT is an execution property (PTX §2.2.1 precedent).
2. **Warp execution.** The XVE fetches, decodes, and issues one
   instruction stream per warp. The architectural warp width is 32;
   the *physical* SIMD width is an implementation parameter (≤ 32) —
   a narrower datapath executes one warp instruction over several
   cycles, lane-group by lane-group, with semantics defined per warp
   instruction and identical for any physical width (the AMD
   wave64-on-wave32 precedent; D-ISA-10). The v1 model configuration
   uses physical width 16 (base spec `XVE_SIMD`): two passes per
   warp instruction. An instruction takes effect only in
   lanes whose bit is set in the warp's **execution mask**; masked-off
   lanes produce no register writeback, no memory effect, and no
   fault.
3. **Divergence.** A base-ISA branch whose condition is not uniform
   across the active mask is a *divergent branch*. The XVE serializes
   the taken paths under sub-masks using a **hardware mask/PC stack**,
   reconverging at the point named by the most recent `setrecon`
   instruction (§5.1). The stack and mask are not addressable state;
   a thread cannot observe them except through `activemask` and
   timing. Reconvergence is **intra-warp only**; cross-warp
   coordination exists solely as `bar.wg` (§5.5).
4. **No predication.** Instructions carry no guard field (decided
   2026-11-28: predication is a scalar convenience, not a SIMT
   requirement). Selective execution = exec mask at the branch layer,
   `csel`-style selects at the value layer.
5. **No independent thread scheduling.** Threads of a warp cannot
   make independent forward progress; intra-warp producer/consumer
   synchronization through memory is not guaranteed to terminate
   unless the producing and consuming lanes are active under the same
   mask at a `syncwarp` (§5.1). All warp collectives take an explicit
   member mask (Volta lesson, adopted from day one).
6. **Latency interlock.** Loads and send-class instructions (§5.3,
   §5.4) are asynchronous in issue but **scoreboard-interlocked at
   first use**: the warp stalls if an instruction reads a register
   with an outstanding producer. There are no compiler-managed wait
   counters in v1 (AMD's `s_waitcnt` is the documented alternative;
   rejected for v1 because the interlock keeps the FL model and the
   ISA contract simpler, and wait counts are microarchitecture-shaped
   state that does not belong in a first ISA).
7. **Faults.** A faulting memory access or illegal instruction in any
   active lane faults the *warp*: execution stops, the engine records
   the fault against the launch, and the driver is notified. Shaders
   never take traps; there is no shader-visible trap handler.

## 2. Base ISA selection

The shader core executes **RV32GC + Zicsr + Zba + Zbb + Zbs + Zacas
+ Zfinx + Zdinx + Zhinx + Zhinxmin**, plus the **Xlgpu** custom
extension (§5). March string:
`rv32imac_zicsr_zba_zbb_zbs_zacas_zfinx_zdinx_zhinx_zhinxmin_xlgpu`
(spelled out: the G shorthand would drag in the separate-file F/D
extensions, which the Zfinx family replaces).

*History: the base was RV64IMAFD + Zfh through 2026-12-08. The
SPR/RV32 design record (docs/spec/top/LGPU_SPR_RV32_Design.md, ruled
2026-12-08) pivoted it to the form below — one 32-bit register file
holding integers and FP bit patterns alike, and one 32-bit GPU
address space — and Landing 1 (2026-12-12) carried the pivot into
the pin, this spec, and every executor.*

| Component | Verdict | Rationale |
|---|---|---|
| **RV32I** | **Required** | The scalar thread core. 32-bit because device addresses are 32-bit GPU addresses (§6) held in single per-lane registers; a 64-bit integer is a register pair, never an address. |
| **M** | **Required** | Integer multiply/divide: addressing, loop math, and the integer half of real shaders. Division is rare but must exist architecturally. |
| **A** | **Required, AMO subset** | AMO operations are the atomic primitive set (executed per §7). **LR/SC are excluded in v1**: a per-lane reservation under a shared warp PC has no clean meaning (lanes reserve independently but issue jointly; a failed SC in a subset re-opens divergence inside the retry loop), and neither PTX nor AMD exposes a load-linked primitive to shaders — both expose atomic *operations*. LR/SC encodings raise illegal-instruction in the shader environment. |
| **Zacas** | **Required** | `AMOCAS.W` / `AMOCAS.D` (the .D form operates on an even–odd register pair) are the compare-and-swap primitives: the only 64-bit RMW with a standard encoding, and the mechanism the compiler's CAS retry loops for 64-bit and floating-point RMWs are built from (§5.5). |
| **Zfinx** | **Required** | FP32 arithmetic including the FMA forms (`fmadd/fmsub/fnmadd/fnmsub`), executed on the **integer register file**: FP values are bit patterns in x-registers and there is no separate FP register file and no f↔x move instructions. FP32 is the graphics workhorse. Rounding follows the standard `fcsr` (which Zfinx retains); the default shader rounding mode is round-to-nearest-even, set at launch. |
| **Zdinx (FP64)** | **Required (D-ISA-11)** | Standard RISC-V double precision, full stop — no profile — in even–odd register pairs. Support is architectural; *throughput* is an implementation parameter (an implementation may give FP64 a narrow, multi-cycle datapath, e.g. 1/16 rate). |
| **Zhinx / Zhinxmin (FP16)** | **Required (D-ISA-11)** | Standard RISC-V scalar half precision, including converts to/from FP32/FP64, held in the low half of a 32-bit register (NaN-boxed per the Zhinx rules). **Packed `f16x2` forms are excluded** — no packed-half instruction group exists in Xlgpu; packed math, if ever wanted, is a future decision on throughput data. Throughput is an implementation parameter, as for FP64. |
| **Zicsr** | **Required** | The CSR instruction mechanism itself; Xlgpu identity/config CSRs (§4) are accessed through it. |
| **Zba** | **Required** | Address-generation shifts (`sh1add`–`sh3add`) — the single most common shader arithmetic pattern after FMA is base + index×scale. |
| **Zbb** | **Required** | `clz/ctz/cpop` implement GLSL/SPIR-V `bitCount`, `findMSB`, `findLSB` in one instruction instead of library sequences; `andn/orn/xnor`, `rol/ror`, `rev8`, `sext` are all shader-common. |
| **Zbs** | **Required** | Single-bit set/clear/invert/extract — flag and mask manipulation in shader control code. (Zba+Zbb+Zbs together are the ratified B extension set.) |
| **Zca (C)** | **Required** | Compressed instructions for I-cache density. Fetch/decode is warp-shared, so the variable-length decode cost is paid once per warp, not per lane; code size is the binding constraint on shader I$ residency. (The Zfinx family has no compressed FP loads; Zcf does not apply.) |
| **V (RVV)** | **Excluded** | The warp *is* the vector. A second, per-thread vector model would double the register state and contradict the SIMT design (plan S0-1, explicit). |
| **H / privileged** | **Excluded** | Shaders execute in a single flat environment (§3). No paging, interrupts, or privilege transitions are visible to shader code. |

**Environment.** Shader code runs with a flat 32-bit device VA (§6),
translation performed by the MEM block's MMU/TLB, invisible except for
faults (§1.7). There is no shader-visible timer, interrupt, or
debug facility in v1.

## 3. Architectural state

**Per lane (per thread):**
- `x0–x31`: 32-bit general registers, standard RISC-V semantics;
  `x0` reads 0. `x2` is `sp` by ABI (§9); the value is per-lane.
  This is the only register file: under the Zfinx family, FP
  values are bit patterns in these registers — an FP32 value in
  one register, an FP64 value in an even–odd register pair (low
  word in the even register), an FP16 value in the low half of a
  register, NaN-boxed per the Zhinx rules. A 64-bit integer is
  likewise an even–odd pair. The standard `fcsr` (rounding mode +
  accrued flags) remains, per Zfinx; it is per-lane state with
  warp-uniform values in practice.
- The thread's private stack in device memory, addressed via `sp`.

**Per warp (engine state; visible only as §5 defines):**
- PC (shared), execution mask (32 bits), mask/PC stack (hardware;
  depth = **the warp-width parameter** — 32 entries at warp width 32,
  D-ISA-9. This is provably sufficient, not a heuristic: along any
  chain of nested divergent regions each level's active mask is a
  proper subset of its parent's (a divergent split produces two
  non-empty parts), mask sizes strictly decrease from 32, and a
  1-lane mask cannot split — so at most 31 entries are ever live for
  two-way divergence, and multi-way dispatch stays within the bound
  by deferring the union of the remaining lanes as one entry and
  re-dispatching on pop. Overflow beyond the implementation's depth
  faults the warp; at depth = warp width it is unreachable by
  construction, an assertion rather than a policy, and the compiler
  owes no depth accounting. Escape parking (pinned 2026-12-25)
  adds parked entries beside the divergence frames — lanes parked
  at a loop exit/continue point accumulate across iterations of an
  elect-peeling loop — so the implementation bound must cover
  frames plus parked sets (the FL sim bound is 128 entries;
  overflow faults the warp), return-address
  state for warp-level calls (§9), scoreboard state (§1.6), and the
  launch context (stage, workgroup ID, stamp/primitive identity for
  FS) from which the CSRs of §4 are derived.

**Per workgroup:** the SLM contents (§6), barrier arrival state.

**Register-count note.** Unlike PTX's unbounded virtual registers,
Xlgpu threads have exactly the RISC-V architectural register files;
register allocation is the compiler's problem at compile time, and
occupancy (§1 of the PTX study) is set by the XVE's physical register
file and allocation granularity — microarchitecture, Stage 2.

## 4. CSR map

CSRs live in the RISC-V **custom** address space and are accessed with
standard Zicsr instructions. Read-only CSRs raise illegal-instruction
on write attempts. A CSR read returns the executing lane's value for
per-lane CSRs, and the same value in every lane for uniform CSRs.
Addresses below are v0.1 assignments.

**Identity — per-lane, read-only:**
| CSR | Name | Value |
|---|---|---|
| 0x8C0 | `lgpu.laneid` | Lane index within the warp, 0–31 |
| 0x8C1–0x8C3 | `lgpu.tid.x/y/z` | Thread ID within the workgroup (CS); for FS, undefined |
| 0x8CD | `lgpu.warpid` | Warp ID within the workgroup |

**Identity — uniform, read-only:**
| CSR | Name | Value |
|---|---|---|
| 0x8C4–0x8C6 | `lgpu.wgid.x/y/z` | Workgroup ID within the grid (CS) |
| 0x8C7–0x8C9 | `lgpu.wgsize.x/y/z` | Workgroup dimensions in threads |
| 0x8CA–0x8CC | `lgpu.gridsize.x/y/z` | Grid dimensions in workgroups |
| 0x8CE | `lgpu.coreid` | Xe-core ID within the chip |
| 0x8CF | `lgpu.sliceid` | Slice ID |

**Graphics — per-lane, read-only (stage-dependent):**
| CSR | Name | Stage | Value |
|---|---|---|---|
| 0x8D0 | `lgpu.pix.x` | FS | Pixel x within the render target |
| 0x8D1 | `lgpu.pix.y` | FS | Pixel y within the render target |
| 0x8D2 | `lgpu.primid` | FS | Primitive ID of the stamp's primitive |
| 0x8D3 | `lgpu.sampleid` | FS | Sample index (MSAA); 0 when MSAA off |
| 0x8D4 | `lgpu.facing` | FS | 1 = front-facing, 0 = back-facing |
| 0x8D5 | `lgpu.helper` | FS | 1 = helper invocation (lane outside coverage, present for derivatives) |
| 0x8D6 | `lgpu.vertexid` | VS | Vertex ID |
| 0x8D7 | `lgpu.instanceid` | VS | Instance ID |
| 0x8D8 | `lgpu.baseinstance` | VS | First instance of the draw (its start-instance parameter) |
| 0x8D9 | `lgpu.viewindex` | VS/FS | Multiview view index of the draw |
| 0x8DE | `lgpu.drawid` | VS | Draw ID within the multi-draw (gl_DrawID; 0 for a single draw) |
| 0x8DF | `lgpu.firstvertex` | VS | First vertex of the draw (gl_FirstVertex; the draw's vertex_id_offset, capability tranche) |
| 0x8E3–0x8E5 | `lgpu.tesscoord.x/y/z` | TES | Domain-point coordinates as f32 bit patterns (gl_TessCoord); z is the barycentric `1-u-v` for triangle domains, else 0 (stage execution landing 1) |
| 0x8E6 | `lgpu.patchverticesin` | TES/TCS | Input patch vertex count (gl_PatchVerticesIn) |

**Configuration — uniform, read-only:**
| CSR | Name | Value |
|---|---|---|
| 0x8E0 | `lgpu.warpwidth` | 32 (the warp width; exposed, not hidden — PTX `WARP_SZ` precedent) |
| 0x8E1 | `lgpu.stage` | Shader stage enum: 0 VS, 1 FS, 2 CS, 3 TES, 4 TCS, 5 GS, 6 MESH, 7 TASK (TES/TCS/GS/MESH/TASK pinned at stage execution landing 1; a value names the launch stage, execution lands per stage) |
| 0x8E2 | `lgpu.slmsize` | SLM size in bytes available to this workgroup |

No writable Xlgpu CSRs exist in v1. FP control is the standard `fcsr`.

## 5. The Xlgpu extension — instruction groups

Xlgpu occupies the RISC-V custom opcode space (§8). Operands named
*mask* are 32-bit lane sets carried in the low bits of an x-register.
Unless stated otherwise, an instruction's *participants* are the
lanes in (current exec mask ∩ member mask argument).

### 5.1 Divergence and mask control

| Instruction | Semantics |
|---|---|
| `setrecon target` | **Reconvergence marker** (SSY analogue). Declares that the reconvergence point of the next divergent branch executed by this warp is `target` (a code address, assembler-resolved label). Must dominate the branch it serves and name its immediate post-dominator. The hardware pushes {restore mask, `target`} when that branch diverges. A `setrecon` whose branch turns out uniform is a no-op. The compiler must emit `setrecon` before every potentially divergent branch (ABI obligation, §9); a divergent branch with no live `setrecon` reconverges at warp end (defined, but a compiler bug in practice). |
| `setrecon.far target` | **Wide-reach form of `setrecon`** (adopted 2026-11-29, D-ISA-14). Identical semantics; only the target offset field is wider (18 bits, §8), for shaders whose reconvergence point sits beyond the base form's ±4 KiB reach (large shaders — the S5 fractal FS is ~78 KiB). Encoders must emit the base form whenever its offset fits and `setrecon.far` only when it cannot reach; decoders accept both. |
| `setrecon.xfar target` | **Third reach tier of `setrecon`** (D-ISA-14 amendment, pinned 2026-12-27). Identical semantics and the `setrecon.far` split layout, but the 18-bit field is a signed **word** offset (byte offset >> 2), range −524288..524284 step 4 — the `.far` family already requires 4-byte-aligned targets, so scaling loses nothing. Encoders must emit the narrowest form that reaches (base, then `.far`, then `.xfar`), so every previously encodable program is bit-identical; decoders accept all tiers, and an older decoder faults cleanly on the new funct7 values rather than misdecoding. `.break.xfar` / `.continue.xfar` companions mirror the escape forms. |
| `setrecon.wide target` | **Fourth reach tier of `setrecon`** (D-ISA-14 amendment, pinned 2026-12-27). Two words: `setrecon.wide.hi` arms the executor pending-hi state with `offset[35:18]` (sign-extended imm18, `.far` split layout), and the immediately following `setrecon.wide` / `.break.wide` / `.continue.wide` consumes it with `offset[17:0]`, forming a signed 36-bit byte offset relative to the consumer word's PC (range −2³⁵..2³⁵−4 step 4). Identical merge/escape semantics to the single-word tiers; the consumer clears pending-hi (0 at program start, preserved across warp slice suspend/resume). Encoders emit the pair only when no single-word tier reaches, so every previously encodable program is bit-identical; older decoders fault cleanly on the new funct7 values. |
| `setrecon.break target` / `setrecon.continue target` | **Escape-point companions to `setrecon`** (pinned 2026-12-25, reconvergence maximal landing). A divergent branch inside a loop names, beside its merge reconvergence point, the loop exit (`break`) and the loop continue point (`continue`: the continue-construct block, else the header) its lanes may escape to; the companions follow the merge `setrecon`, which clears escape points armed for an earlier branch. Lanes arriving at an escape point park there until the remaining lanes reconverge at that point — a partial loop escape (arm lanes split between breaking out and falling through to the merge) reconverges with the deferred arm at the merge while the broken lanes rejoin only at the exit, and continued lanes rejoin at the continue point for the next iteration (or run it alone if every remaining lane breaks). The compiler emits both companions for every branch inside a loop, even when neither arm escapes, so the executor can tell deferred lanes still in the loop from a deferred arm outside it. Parked lanes are not subgroup participants (`groupmask` excludes them). Wide-reach `.far` forms mirror `setrecon.far`. |
| `syncwarp rs1` | **Explicit convergence + ordering.** Participants = lanes named in `rs1` ∩ live lanes. Each participating lane waits until all participants have arrived, then all proceed with the exec mask restored to the participant set. Acts as an acquire+release fence among the participating lanes. This is the `bar.warp.sync` analogue; it is the *only* guaranteed reconvergence point other than a `setrecon` IPDOM. **Mask uniformity (D-ISA-8):** the `rs1` value must be identical in all participating lanes — a compiler obligation, discharged by construction (legal masks originate from `ballot`/`activemask`/`vote`, whose results agree across participants). If the values nevertheless differ, the value presented by the **lowest-numbered participating lane** defines the rendezvous (deterministic in FL/CL/RTL; not undefined behavior). |
| `activemask rd` | `rd` = the warp's current execution mask (identical value in every active lane). |
| `groupmask rd` | `rd` = the subgroup participant mask (identical value in every active lane): the execution mask of the innermost `setrecon` region — divergence not named by a `setrecon` (compiler-created branches, e.g. an expanded select) does not remove lanes — minus exited lanes and, outside full-quads launch mode, dead/helper lanes. Pinned 2026-12-25 (subgroups fix landing): partial subgroups and fragment helper lanes are not subgroup participants (in full-quads mode helper lanes are participants, matching gallivm's group-op mask), and a deferred lane of a compiler-created branch still is. |
| `ballot rd, rs1` | `rd` (in every active lane) = mask of participants whose `rs1` ≠ 0. Participants = the `groupmask` lanes; a participant lane's `rs1` is read whether or not it is currently executing (deferred-kill data flow, as for `shfl`). |
| `vote.all rd, rs1` / `vote.any` / `vote.uni` | `rd` (uniform result in every active lane) = AND / OR / (all-equal) of (`rs1` ≠ 0) across participants = the `groupmask` lanes. |
| `kill` | **Discard** (FS; a no-op in other stages). Marks the executing lanes *dead*: they produce no further memory effects, no `rtwrite` contribution, and no barrier participation. **Deferred-kill semantics** (the AMD whole-quad lesson): a dead lane's register values remain readable by `shfl`/derivative lowering and its quad still completes derivative computations; the lane is removed from side effects, not from the warp's data flow. |

Branch semantics under Xlgpu (base-ISA branches, restated): if the
branch condition is uniform across the active mask, the branch is a
plain warp branch — no stack action. Otherwise the hardware pushes
the live `setrecon` entry, executes the taken side under its
sub-mask, on reaching the reconvergence PC executes the deferred
side under the complementary sub-mask, and on its reaching the same
PC restores the saved mask and continues (the two-arrival pop of the
study, Part 1 §1.2). A side may instead arrive at a named escape
point (`setrecon.break` / `setrecon.continue`, pinned 2026-12-25):
those lanes park at the loop exit / continue point and rejoin the
active mask only when the remaining lanes arrive there, so merge
code runs with exactly the lanes that fell through to it. Calls (`jal/jalr`) behave identically: the
return address is warp state; a callee executes under the caller's
mask at the call point, and divergent control flow inside the callee
uses the same stack.

### 5.2 Lane data exchange (collectives)

All collectives take an explicit **member mask** operand; lanes
outside (exec mask ∩ member mask) do not participate and read
undefined source values. Result registers of non-participants are
unchanged.

| Instruction | Semantics |
|---|---|
| `shfl.idx rd, rs1, rs2, rs3(mask)` | Each participant lane *i* receives the `rs1` value of participant lane `rs2[i]` (per-lane source index, PTX `shfl.sync.idx` semantics). x-register form. |
| `shfl.f.idx rd, rs1, rs2, rs3(mask)` | As above; the moved value is an f32 bit pattern (under Zfinx both forms move x-register values — the class bit is retained in the encoding). |
| `shfl.up / shfl.down rd, rs1, rs2(delta), rs3(mask)` | Source = own lane ∓ delta, within aligned segments of `width` lanes (segment width in a format field; width = 32 = whole warp; width = 4 = within quad — the derivative lowering). Out-of-segment sources return the lane's own value. x- and f-forms. |
| `shfl.bfly rd, rs1, rs2(xormask), rs3(mask)` | Source = own lane XOR xormask, segmented as above. x- and f-forms. Derivatives lower to `shfl.f.bfly` with width = 4 plus `fsub.s` (no dedicated derivative opcode — NVIDIA and AMD both reach derivatives this way; AMD uses DPP under whole-quad mode). |
| `redux.op rd, rs1, rs2(mask)` | Reduction of `rs1` across participants, result broadcast to every participant's `rd`. `op` ∈ {add, min, max} × {f32, s32, u32} and {and, or, xor} × {s32}. FP add reduction order is implementation-defined (documented non-determinism, as in PTX `redux.sync`). |

### 5.3 Texture and image access (send class)

Descriptors are memory objects in the HW formats (HW doc §6): an
**image descriptor** (32 B) and a **sampler descriptor** (16 B).
Instructions reference them by **handle** (**D-ISA-13**, the NVIDIA
bindless model): two **resident descriptor tables** — one image,
one sampler — live in device memory, allocated and populated by
the driver; their base addresses and sizes are launch state set by
the CS, not instruction operands. A handle is an opaque 32-bit
value in an x-register: the byte offset of the descriptor within
its table. The sampler unit forms the descriptor address as
table base + handle and **bounds-checks the handle against the
table size** (out of range faults the warp); descriptors are
therefore always driver-built and driver-validated, never
shader-shaped. Handles are ordinary data — the driver publishes
them in the param block for static bindings, and in handle arrays
in memory for descriptor indexing, where a shader loads the handle
it needs (per-lane handles are legal and are how non-uniform
indexing works; warp-uniform handles are the fast path).
Coordinates and results occupy consecutive x-registers starting at
the named base register. These instructions are *sends*: they
issue to the sampler unit and complete asynchronously under the
§1.6 interlock.

**Pinned encoding (S3, erratum E-S3-1):** all tex ops are custom-1
with funct7 = (aux<<5)|0x03 and funct3 selecting the op; the rd
field names the single x-register group base `B` used in the table
below (coordinates and results share the group, in place), and the
handles are x-register operands in rs1/rs2. The descriptor byte
formats and the param-block handle area are pinned in
isa/lgpu_isa.py (IMG_DESC_FIELDS / SAMP_DESC_FIELDS,
PARAM_*_W).

| Instruction | Operands | Result |
|---|---|---|
| `tex.sample xB, rs1(imghandle), rs2(samphandle)` | coords = x[B..B+3]: (u, v, w/layer, —) per dimensionality in the descriptor; LOD computed by the sampler from derivatives the hardware derives from the warp's quad values (implicit LOD, FS) or 0 (CS) | x[B..B+3] = (r, g, b, a) filtered texels, per lane (in place) |
| `tex.sample.lod … ` | as `sample`, explicit per-lane LOD in x[B+4] | as above |
| `tex.sample.bias … ` | as `sample`, LOD bias in x[B+4] added | as above |
| `tex.fetch xB, rs1(imghandle)` | integer texel coords in x[B..B+3] (as bit patterns), no filtering, no sampler | x[B..B+3] raw texel (converted per descriptor format) |
| `tex.gather xB, rs1, rs2, comp` | as `sample`; `comp` (the aux field, 0–3) selects the component gathered from the 2×2 footprint | x[B..B+3] = the four footprint values of `comp` |
| `tex.load xB, rs1(imghandle)` | storage-image load (no sampler, no filtering); texel coords in x[B..B+3] as bit patterns | x[B..B+3] |
| `tex.store xB, rs1(imghandle)` | storage-image store: texel coords in x[B..B+3], data = x[B+4..B+7] | — |
| `tex.size rd, rs1(imghandle), rs2(lod)` | image dimensions query | `rd` = packed (width, height, depth/layers) fields; `tex.levels rd, rs1` gives mip count; `tex.samples rd, rs1` gives the sample count (rs2 unused) |

Image atomics are the **iatom group** (pinned 2026-12-07, user
ruling (a')): a sibling send group beside tex on custom-1, with
funct7 = (aux<<5)|0x04 — the low-5 tag 0x04 was free on custom-1
(interp 0x01, gfxio 0x02, tex 0x03, trace 0x7F) — a fresh funct3
space for the atomic ops, and tex's operand format shared
unchanged: `rs1` = image handle, `rs2` unused/0, and the rd field
names the x-register group base `B`. Coordinates are read from
x[B..B+3] as integer bit patterns on the descriptor axes (as for
`tex.store`), the value operand from x[B+4] and the
compare-exchange operand from x[B+5]; the OLD texel value is
written back to x[B]. The atomic applies to the FIRST component
of the addressed texel (the GLSL / SPIR-V rule for image atomics)
at the level the handle names (storage handles name one level;
there is no lod operand). funct3 names the op family and aux the
form within it: ADD (0 = iadd, 1 = fadd, 2 = inc_wrap,
3 = dec_wrap), SUB (0 = isub), MIN (0 = imin, 1 = umin, 2 = fmin),
MAX (0 = imax, 1 = umax, 2 = fmax), AND / OR / XOR (0), XCHG
(0 = exchange, 1 = cmpxchg, 2 = fcmpxchg); all other (funct3,
aux) combinations are reserved. inc_wrap computes
`(old == operand) ? 0 : old + 1` and dec_wrap
`(old == 0) ? operand : old - 1`. The RMW itself is performed by
the texture unit as one indivisible operation at the texel (the
§5.5 rule: atomics live where the data is coherent). Render-target
atomics still do not exist in this architecture — ROP blending is
a backend function, not a shader atomic.

Sparse texture and image access is the **stex group** (pinned
2026-12-07, user rulings: residency at x[base+4] on the sparse
forms only, sibling group tag): a sibling send group beside tex
and iatom on custom-1, with funct7 = (aux<<5)|0x05 — the low-5
tag 0x05 was free (interp 0x01, gfxio 0x02, tex 0x03, iatom
0x04, trace 0x7F). A flag bit inside tex was not available:
tex.gather's aux is the component selector (both bits), so
sparseness is the group tag instead. The funct3 space mirrors
tex for the forms that have sparse variants — sample,
sample.lod, sample.bias, gather, fetch, load — with aux
mirroring tex per funct3 (gather's aux is the component
selector 0–3); there is no sparse store or size query, so
funct3 6/7 are reserved. Operands are tex's unchanged: `rs1` =
image handle, `rs2` = sampler handle (unused/0 for fetch and
load), and the rd field names the x-register group base `B`;
coordinates are read from x[B..B+3] and the texel result is
written back to x[B..B+3] in place, as for tex. The one new
result: **every stex form writes the per-lane residency code
to x[B+4] on completion** — the code the sparse result carries
beside the texel (nonzero = resident; codes from several ops
combine by AND, the lavapipe NIR convention). The write lands
after the op's inputs are consumed, so on the forms whose
x[B+4] first carries an input (sample.lod's LOD, sample.bias's
bias, fetch/load's level) it overwrites that input. Plain tex
ops never write x[B+4] as a result; the fifth destination
exists only in this group. On the device record side, the TEX
response carries the per-lane codes in the `residency[32]`
field claimed from its reserved words (the M2 header,
`lgpu_tex_resp`); the block model's TEX has no sparse path and
produces no codes — the field reads 0 there.

Two further custom-1 groups serve the scratchpad register
space (256 registers of 32 bits, 32 banks of 8 slots) that
the SPR redesign makes the texture unit's operand space:
the **spr window switch group** (funct7 = (aux<<5)|0x06) and
the **spr push/pop group** (funct7 = (aux<<5)|0x07). The
switch group was the spr transfer group from its 2026-12-08
pin through Landing 2; **Landing 3 (user ruling 2026-12-14)
retired the transfers and reused tag 0x06 for the switch**
(docs/spec/top/LGPU_SPR_RV32_Design.md §1.2 as amended). All 256 SPR
words carry absolute names (spr0..spr255); spr0..spr23 alias
x8..x31 — banks 0–2 are the GPR window's home banks. A
window of 3 consecutive banks backs x8..x31; the mapped
triple is per-lane architectural state in CSR `lgpu.sprmap`
(0x8DA, reset base 0), changed only by `spr.map`: `rs1` =
target base bank (0..29; 30/31 are illegal), aux bit 0 =
wait (`spr.map.sync` stalls until the target triple is idle,
then remaps — a pure wait when the target is the current
mapping), aux bit 1 = divergent-context marker (translator
elimination-pass metadata; executors ignore it). Push/pop
save and restore 1 or 2 consecutive banks (aux = banks − 1)
to and from the per-lane stack: funct3 0 = `spr.push`, 1 =
`spr.pop`, `rs1` = first bank; push/pop name banks
absolutely and are unchanged by Landing 3.

### 5.4 Graphics I/O

| Instruction | Semantics |
|---|---|
| `interp rd, attr, mode` | **Interpolated attribute fetch** (FS). `attr` = attribute index (imm, 0–31). Returns in `rd` (an f32 bit pattern) this lane's interpolated value of the attribute for the current primitive, computed by the INTERP unit from the stamp's plane equations. `mode` bits: perspective-correct (default) / no-perspective, flat (provoking-vertex value broadcast), centroid, at-sample. The p1/p2 split of AMD's form is microarchitecture here; the ISA presents one operation. In non-FS stages this is an illegal instruction. |
| `rtwrite rs1(rtidx), datbase` | **Render-target write** (FS). Send-class. Delivers, for the warp's stamp: per-lane color x[datbase..datbase+3] (datbase occupies the rd-position field), the stamp identity (from launch context), and each lane's live/dead state to the slice backends (ZS/ROP path). `rtidx` is the x-register named by rs1, holding the target index 0–7. A lane dead by `kill` contributes nothing. Executed once per written target in the shader epilogue; ordering against `zwrite` and other targets follows program order per stamp. |
| `zwrite datreg` | **Depth override** (FS, `gl_FragDepth`). Sets this lane's depth for the stamp to the f32 bit pattern in x[datreg] (datreg occupies the rd-position field), replacing the interpolated depth in the backend path. Must precede the stamp's `rtwrite`s in program order to take effect for them. |
| `endpgm` | **Thread exit.** The executing lanes terminate (equivalent to PTX `exit` / AMD `s_endpgm`). In FS, lanes that have not executed their `rtwrite`s contribute nothing. The warp retires when all its lanes have exited or the warp PC passes the shader's final instruction with all lanes dead. |

**Fragment-warp composition.** A fragment warp covers **two 4×4
stamps of one primitive**: lanes 0–15 are stamp A, lanes 16–31 stamp
B, and the launch context carries both stamp identities (so
`interp` and `rtwrite` route per half-warp). Quads never cross the
stamp boundary, so derivatives are unaffected. A primitive with only
one stamp in flight launches with the second half inactive — the
standard small-primitive occupancy cost, identical in kind to
NVIDIA's.

Vertex-shader outputs deliberately have **no export instruction**
in v1: the VS writes position and varyings with ordinary stores to
its per-vertex output slot (§9 ABI), which the clip/setup path reads
from L2. AMD's EXP exists to stream outputs into a parameter cache
without a memory round trip; in the LGPU data flow the vertex output
buffer is already the designed hand-off (base spec, SETUP inputs),
so a streaming export would optimize a path that is not on the
critical list for v1. Revisit if Stage 2 profiles say otherwise.

### 5.5 Synchronization and ordering

| Instruction | Semantics |
|---|---|
| `bar.wg` | **Workgroup barrier.** All warps of the workgroup resident in this Xe-core must arrive before any proceeds. Includes an acquire+release fence at `.wg` scope (§7) covering SLM and global accesses of the workgroup's threads. Lanes dead by `kill` or exited do not block arrival (their warps arrive with their live lanes). |
| `fence.acq.scope` / `fence.rel.scope` / `fence.acqrel.scope` | Scoped fences; `scope` ∈ {`wg`, `gpu`, `sys`} encoded in the instruction. `gpu` orders at L2, the device coherence point; `sys` orders with respect to host/peer-visible memory. Extends RVWMO ordering with PTX-style scopes (§7). |
| base AMOs (`amo*.w` and Zacas `amocas.w/d`, `.aq/.rl` forms) | Execute **at the scope of the address**: SLM addresses → the core's SLM unit, `.wg` scope; global addresses → L2 atomic units, `.gpu` scope (HW doc / deep-dive R8). Ordering bits follow RVWMO. This address-determined scope matches how the hardware is built (atomics live where the data is coherent) and avoids a scoped-AMO encoding explosion. |

## 6. Address spaces and the device VA map

One flat 32-bit VA per launch context, translated by the MEM MMU.
Every shader-visible address — buffer bases, stack pointers,
buffer-device-address values — is a GPU address in this one space;
host addresses never appear in shader-visible registers. The
*kind* of an access is determined by its address:

| Range | Space | Properties |
|---|---|---|
| All other VAs | **Global** (device DRAM via L2) | Cached in L1/L2; the default for loads, stores, AMOs, descriptor fetches, stacks. |
| `0xFFFE_0000 + [0, slmsize)` | **SLM aperture** | Core-local shared memory: accesses never leave the executing Xe-core, are not L1-cached (the SLM *is* the storage), and AMOs to them execute in-core. The aperture base is a fixed architectural constant; each core maps its own SLM there (AMD FLAT-aperture precedent). Only the low `lgpu.slmsize` bytes are valid; beyond → fault. |
| Per-lane stack ranges | **Private** | Ordinary global addresses by construction (the driver allocates per-thread stack slots in DRAM); "private" is an allocation convention, not an address space — exactly PTX's `.local` realization. Stack traffic is L1-cached and typically coalesces poorly; that is accepted, as on NVIDIA. |

An access to an address that belongs to no mapped object is a
**clean fault**: the access traps with the faulting GPU address
and the access kind (load / store / AMO) recorded, and the launch
fails diagnosably. It is never zero-filled and never satisfied
from unrelated memory. (In the functional simulator the mapping
is the launch's region table: the driver registers every object
a launch can touch, and the interpreter's memory path translates
through it — the same discipline the block model's bus applies
to GPU-space addresses.)

Texture/image accesses do not use this map from the shader's point
of view (they name descriptors, §5.3) and are outside the memory
model (§7), as in PTX.

## 7. Memory model (summary)

The base model is **RVWMO** applied per thread, extended with PTX-
style **scopes**, because a GPU's synchronization domains are the
machine hierarchy, not the whole system:

- Scopes: `.wg` (the workgroup, within one Xe-core) ⊂ `.gpu` (the
  whole device, ordered at L2) ⊂ `.sys` (host and peer devices).
- Strong operations are `fence.*.scope`, `bar.wg` (`.wg` scope),
  `syncwarp` (warp scope), and AMOs with `.aq/.rl`. Plain loads and
  stores are relaxed.
- **Moral strength, adopted from PTX §8.7:** two operations
  synchronize only if they are program-order related, or both strong
  with scopes that include each other's thread. A `.wg`-scoped
  release in one workgroup and a `.wg`-scoped acquire in another do
  not synchronize — silently, by construction. Compilers must emit
  scope from the source language's synchronization domain
  (workgroup ↔ `.wg`, device ↔ `.gpu`, host-shared ↔ `.sys`).
- Texture/image accesses (§5.3) and `rtwrite` are outside this model:
  their ordering is by pipeline construction (a pass's outputs are
  visible to later passes through the pass-boundary synchronization
  in the packet stream, HW doc §6.1), not by fences.
- **Tex store visibility (implicit synchronization only).** There
  is no tex wait or drain instruction: the §1.6 scoreboard
  interlock is the whole synchronization mechanism for tex
  *results*. Memory is different. A warp's `tex.store` is not
  visible to its own later loads until a sync point intervenes:
  `bar.wg`, a scoped fence (§5.5), or `endpgm` implicitly drains
  the warp's outstanding tex stores before taking effect, and a
  load issued after the sync point observes the store. The
  scoreboard park on a pending result register orders the
  operation's *value*, not memory — it does not make an
  outstanding store visible. This is the Vulkan image-coherence
  rule, adopted deliberately: an invocation's image stores are
  not coherent with its own later reads without an intervening
  barrier.
- Within a warp, a lane's own accesses are program-ordered; accesses
  of *different lanes* to the same address are ordered only through
  the synchronization above — never by lockstep timing (§1.5).

The full axiomatic treatment is deferred to the FL model stage,
where this summary becomes executable litmus tests (Stage 1 exit
criteria include the standard RVWMO + scope litmus set).

## 8. Encoding plan

Xlgpu uses the standard RISC-V custom opcodes: **custom-0
(`0x0B`)** for warp/collective/control instructions and **custom-1
(`0x2B`)** for send-class instructions (texture, graphics I/O).
Two format families:

- **XW format** (custom-0): R4-type field layout — `rs3` carries the
  member mask for collectives; `funct7` selects the operation,
  `funct3` the data type/variant.
- **XS format** (custom-1): `rd`/`fs1` name *base* registers of
  register groups (coords, results); `rs1/rs2` name descriptor
  handles; `funct3` selects the operation, immediate fields carry
  small indices (attribute, RT, component).

v0.1 funct assignments (stability not yet guaranteed — this table is
the reservation, bit-level polish is Stage 2 work):

| Opcode | funct7/funct3 | Instructions |
|---|---|---|
| custom-0 | f7=0x00 | `setrecon` (13-bit target offset in bits [24:12]) |
| custom-0 | f7=0x04 | `setrecon.far` (18-bit target offset: imm[12:0] in bits [24:12], imm[17:13] in bits [11:7]) (pinned 2026-11-29, D-ISA-14) |
| custom-0 | f7=0x01 | `syncwarp`, `bar.wg` (f3 distinguishes) |
| custom-0 | f7=0x02 | `activemask` (f3=0), `ballot` (f3=1), `vote.all/any/uni` (f3=2/3/4), `groupmask` (f3=5, pinned 2026-12-25); rs1 = predicate, rd = result, rs2 = 0; ballot/vote participants = groupmask lanes (pinned M5, E-M5-3) |
| custom-0 | f7=0x03 | `kill`, `endpgm` (f3) |
| custom-0 | f7=0x05–0x07 | `shfl.idx` (f7=0x05), `shfl.up`/`shfl.down` (f7=0x06, f3 bit 0 = down), `shfl.bfly` (f7=0x07); f3 bit 1 = f class (the moved value is an f32 bit pattern; under Zfinx both classes move x-register values), rs2 = source selector (absolute lane / delta / xor mask), rd = destination; participants = current exec mask, segment width = warp (pinned M5, E-M5-3) |
| custom-0 | f7=0x08 | `redux.*` (f3 = op/type) |
| custom-0 | f7=0x09 / 0x0A | `setrecon.break` / `setrecon.continue` (13-bit target offset in bits [24:12]) (pinned 2026-12-25) |
| custom-0 | f7=0x0B / 0x0C | `setrecon.break.far` / `setrecon.continue.far` (18-bit target offset, `setrecon.far` layout) (pinned 2026-12-25) |
| custom-0 | f7=0x0D | `setrecon.xfar` (18-bit signed word offset, `setrecon.far` layout; byte range −524288..524284) (D-ISA-14 amendment, pinned 2026-12-27) |
| custom-0 | f7=0x0E / 0x0F | `setrecon.break.xfar` / `setrecon.continue.xfar` (word-offset layout as `setrecon.xfar`) (pinned 2026-12-27) |
| custom-0 | f7=0x13 | `setrecon.wide.hi` (imm18 = offset[35:18], `setrecon.far` layout; arms pending-hi) (D-ISA-14 amendment, pinned 2026-12-27) |
| custom-0 | f7=0x14 / 0x15 / 0x16 | `setrecon.wide` / `setrecon.break.wide` / `setrecon.continue.wide` (imm18 = offset[17:0]; signed 36-bit byte offset relative to the consumer PC) (pinned 2026-12-27) |
| custom-0 | f7=0x10–0x12 | `fence.acq/rel/acqrel` (f3 = scope) |
| custom-0 | f7=0x20–0x26 | `sfu.rcp/rsqrt/sqrt.approx/sin/cos/exp2/log2` (f-reg R-type) (funct3=0, rs2=0; pinned S5, E-S5-2) |
| custom-1 | f7=(aux<<5)+0x03, f3=0x0–0x3 | `tex.sample`, `tex.sample.lod`, `tex.sample.bias`, `tex.gather` (pinned S3, E-S3-1) |
| custom-1 | f7=(aux<<5)+0x03, f3=0x4–0x6 | `tex.fetch`, `tex.load`, `tex.store` |
| custom-1 | f7=(aux<<5)+0x03, f3=0x7 | `tex.size`, `tex.levels`, `tex.samples` (aux distinguishes: 0 = size, 1 = levels, 2 = samples) |
| custom-1 | f7=(aux<<5)+0x04 | `iatom.*` — image atomic RMW (f3 = op family, aux = form; rs1 = image handle, rs2 = 0, rd = f-group base: coords f[B..B+3], value f[B+4], compare f[B+5], old value out at f[B]) (pinned 2026-12-07, user ruling (a')) |
| custom-1 | f7=(aux<<5)+0x05 | `stex.*` — sparse tex/image access (f3 mirrors tex: sample, sample.lod, sample.bias, gather, fetch, load; aux mirrors tex per f3; rs1 = image handle, rs2 = sampler handle, rd = f-group base: texel in place at f[B..B+3], residency code out at f[B+4]) (pinned 2026-12-07, user rulings) |
| custom-1 | f7=(aux<<5)+0x06 | `spr.map` / `spr.map.sync` — SPR window switch (rs1 = target base bank 0..29, 30/31 illegal; aux bit 0 = wait/stall-until-idle, bit 1 = divergent-context marker; window base in CSR lgpu.sprmap 0x8DA) (Landing 3, ruling 2026-12-14; replaces the retired spr.st/spr.ld transfer group of the 2026-12-08 pin) |
| custom-1 | f7=(aux<<5)+0x07 | `spr.push` / `spr.pop` (f3) — SPR bank save/restore to the per-lane stack (aux = banks − 1: 1 or 2 consecutive banks; rs1 = first bank, rs2/rd = 0) (encoding pinned 2026-12-08, execution reserved) |
| custom-1 | f7=0x01 | `interp` (mode in imm) |
| custom-1 | f7=0x02 | `rtwrite`, `zwrite` (f3) |
| custom-1 | f7=0x7F | `trace.query` — ray query send (RTU): rs1 = TLAS handle, rs2 = packed query word (ray flags [15:0], cull mask [23:16]), rd = f-group base (ray in, committed hit record out, in place) (pinned M5, E-M5-1) |

The `setrecon` forms (pinned in `isa/lgpu_isa.py`): all are
custom-0 with the target carried as a signed byte offset relative
to the instruction's own PC, and decoders match on funct7 alone
(the offset's low bits occupy the funct3 position, E-S4-2). The
base form (f7=0x00) carries a 13-bit offset in bits [24:12] with
bits [11:7] = 0, range −4096..4094. `setrecon.far` (f7=0x04)
splits an 18-bit offset across bits [24:12] (imm[12:0]) and bits
[11:7] (imm[17:13]), range −131072..131068. The escape companions
share these layouts: `setrecon.break` (f7=0x09) and
`setrecon.continue` (f7=0x0A) are the 13-bit forms,
`setrecon.break.far` (f7=0x0B) and `setrecon.continue.far`
(f7=0x0C) the 18-bit forms (pinned 2026-12-25). The third tier
(D-ISA-14 amendment, pinned 2026-12-27) reuses the 18-bit split
layout with the field scaled by 4 — a signed word offset:
`setrecon.xfar` (f7=0x0D), `setrecon.break.xfar` (f7=0x0E),
`setrecon.continue.xfar` (f7=0x0F), byte range
−524288..524284 step 4. The fourth tier (D-ISA-14 amendment,
pinned 2026-12-27) is two words: `setrecon.wide.hi` (f7=0x13)
carries imm18 = offset[35:18] (sign-extended) in the `.far` split
layout and arms the executor pending-hi state; the immediately
following consumer — `setrecon.wide` (f7=0x14),
`setrecon.break.wide` (f7=0x15) or `setrecon.continue.wide`
(f7=0x16) — carries imm18 = offset[17:0] and clears pending-hi.
The signed 36-bit byte offset is relative to the consumer word's
PC, range −2³⁵..2³⁵−4 step 4; pending-hi is 0 at program start
and preserved across warp slice suspend/resume. Encoders choose
the narrowest tier that reaches; the wide pair is emitted only
when no single-word tier can reach.

SFU precision contract (**D-ISA-12**, PTX-form): the ISA publishes
per-op error bounds, adopting PTX's documented `.approx` bounds —
`rcp/rsqrt` ≤ 2 ULP; `exp2/log2` ≤ 2 ULP in the primary range;
`sin/cos` ≤ 2⁻²¹·²⁵ absolute error on inputs in [−π, π];
`sqrt.approx` ≤ 2 ULP. The FL model implements **one specific
algorithm per op** and CL/RTL must match it **bit-for-bit**: SFU
results stay inside the bitwise-compare set across our own models
and are excluded only when comparing against llvmpipe (plan S0-5).
The hardware trig domain is [−π, π]; for larger arguments the
**compiler** emits software range reduction before the SFU op (no
shipping GPU builds full-range reduction in hardware). The bound
numbers are frozen as the FL implementation lands them, within the
adopted PTX ceilings. Precise forms: `fsqrt` from F; the rest via
library sequences on the SFU seeds (the PTX `.approx` vs `.rn`
split, adopted). The one algorithm per op that the FL model
implements (and CL/RTL reproduce bit-for-bit) is specified in
docs/spec/top/SFU_Algorithms.md, with its reference implementation in
tools/sfu_ref.py (pinned S5, E-S5-2).

## 9. Launch ABI and calling convention

**Intra-thread code** follows the standard RISC-V psABI (ILP32
conventions with the Zfinx family: integer and FP arguments alike
ride in `a0–a7` as values / bit patterns, FP64 and 64-bit integer
arguments in even–odd register pairs), `sp` = x2 per-lane
stack pointer, `ra` = x1. A call executes under the caller's current
mask; the return address value is identical in all participating
lanes. Callee-saved registers are per-lane state and are saved to
the per-lane stack by ordinary code. There is no separate scalar
register file in v1 (no uniform unit — plan S0-1), so uniform values
simply occupy per-lane registers with identical contents.

**Entry state** (set by hardware at launch; all other registers
undefined):

| Stage | a0 | a1 | a2 | a3 | sp |
|---|---|---|---|---|---|
| CS | param block ptr | workgroup linear ID | — | — | per-lane stack top |
| VS | param block ptr | vertex input (attribute) buffer ptr | per-vertex output slot base | output slot stride (bytes) | per-lane stack top |
| FS | param block ptr | — | — | — | per-lane stack top |
| TES | param block ptr | patch input array ptr (`[32][slots][4]` f32, shared by all lanes; patch inputs at vertex row 0) | per-lane output record base | output slot stride (bytes) | per-lane stack top |
| TCS | param block ptr | patch input array ptr (`[32][slots][4]` f32, shared by all lanes; patch inputs at vertex row 0) | shared output array ptr (`[32][slots][4]` f32; patch outputs, tessellation levels included, at vertex row 0) | output slot stride (bytes) | per-lane stack top |
| GS | param block ptr | per-lane input array ptr (`[6][slots][4]` f32; adjacency rows included) | per-lane current-vertex output record ptr (`[slots][4]` f32) | per-lane emit state record ptr (header, per-stream counters, primitive-length log; names the emit log) | per-lane stack top |
| MESH | param block ptr | workgroup linear ID | output array ptr (`[rows][slots][4]` f32, rows = align8(max(max_vertices_out, max_primitives_out)), shared by all lanes) | state record ptr (vertex/primitive counts, payload record GPU address + declared size, maxima) | per-lane stack top |
| TASK | param block ptr | workgroup linear ID | payload record GPU address (grid xyz in words 0..2, payload data at +12) | state record ptr (payload record GPU address + declared size; mesh count/maxima words unused) | per-lane stack top |

TES lanes are tessellation domain points (batches of 32); TCS lanes
are the patch invocations (one warp per patch, `vertices_out`
lanes, so `lgpu.laneid` is `gl_InvocationID` and a `bar.wg` arrival
is trivially complete — every invocation is a lane of the one warp,
and shared memory is the patch's SLM buffer); GS lanes are the
input primitives of one draw-stage call (at most 4, one call per
GS invocation, so `gl_InvocationID` is uniform per call and rides
the a3 state record's invocation word; `gl_PrimitiveID` is the
per-lane `lgpu.primid` CSR). The tessellator is
host fixed-function. TES/TCS/GS outputs are ordinary stores to the
output record/array (§5.4 precedent — no export instruction);
GS emit/end-primitive are shim memory carriage on the a3 state
record (emit copies the current-vertex record into the per-lane
emit log `[4 streams][primitive_boundary][slots][4]`, with the
native clamp semantics: a stream past the shader's stream count
is a no-op, emit past `max_output_vertices` per stream lands in
the sink slot without advancing the counters, end-primitive with
no current vertices records nothing, and the shim applies the
implicit final end-primitive per stream at shader end before
scattering the log into the native per-stream vertex regions);
Mesh lanes are the workgroup invocations (as CS, ISA 8-lane
subgroups); per-vertex/per-primitive outputs are ordinary stores
to the a2 output array (channel-linear addressing, primitive
indices and cull-primitive ordinary per-primitive slots), the
set-count stores land in the a3 state record predicated to local
invocation 0 (the native scalar semantics), and task-payload
accesses are ordinary memory accesses at the payload record
named by the a3 record, +12+offset (grid words first). The shim
zero-initializes the array and converts it into the native io
layout after the workgroup, counts clamped to the declared
maxima. Task lanes are the workgroup invocations (as CS/mesh);
task-payload accesses are ordinary memory accesses at the payload
record named by the a3 record, +12+offset, and the launch stores
the mesh grid into the record's words 0..2 predicated to local
invocation 0 (the native scalar semantics); the host reads the
grid back after the workgroup to size the mesh dispatch, and the
same record crosses to the mesh workgroups by GPU address only —
no host pointer is published to either stage. Set-count and
launch are shim memory carriage, not new ISA ops. Patch IO addressing
is channel-linear (`base*4 + component + io_offset`, the offset in
channel units), which carries compact variables — the TCS
tessellation levels are a compact `float[4]` patch output — and
dynamic vertex/io indices as address arithmetic over the arrays. The
TES/TCS/GS/MESH/TASK param blocks reuse the CS/VS 484-word layout
word-for-word under per-stage constants (`PARAM_<stage>_*` in
`lgpu_isa.py`); the one tail exception is TES, whose block appends
the patch tessellation levels at words 484–489 (outer 4, inner 2,
f32 — the levels the host tessellator consumed for this patch).

The **param block** is a driver-built, read-only memory object
(uniforms, descriptor handles, push constants); its layout is a
software contract (SW doc), not ISA. The block is an array of
32-bit words (re-packed from 64-bit qwords at Landing 1,
2026-12-12: every value in it is a 32-bit GPU address or a 32-bit
id, so the word indices are numerically the old qword indices and
the block halves in bytes). For FS, the block's layout is pinned (S3/S5, reconciled
2026-11-29, D-ISA-14) as one map:

| Words | Contents |
|---|---|
| 0..3 | Resident descriptor tables: image table base VA, image table size (bytes), sampler table base VA, sampler table size (bytes) |
| 4..35 | Tex-slot handles, one word per slot. A slot is one deduplicated descriptor reference (constant-buffer index, byte offset, image-vs-sampler kind) traced by the compiler; its word carries the slot's handle (an opaque 32-bit table offset, D-ISA-13). A tex instruction names an image slot and a sampler slot and reads both handles from their words. At most 32 slots per program (the compiler declines beyond that), so this area ends at word 35 by construction |
| 36..51 | Constant-buffer base VAs, one per constant buffer (16; push constants ride UBO 0), read by FS `load_ubo` |
| 52..67 | SSBO base VAs, one per SSBO binding (16), read by FS `load_ssbo` / `store_ssbo` (pinned M5, E-M5-2; previously reserved) |
| 68.. | Position slot's z/w plane coefficients at PARAM_FS_POS_W = 68 (six f32, byte offset 272) |
| 106..137 | Dynamic-slot count words, one per tex slot (2026-12-24 amendment): the launch-resolved element count of a dynamically-indexed descriptor-array slot whose count the shader does not declare; the compiler's index guard loads it. CS/VS carry the same area at words 132..163 |

The allocation rule that keeps the areas disjoint is the slot
cap: handles can never reach word 36 because a program holds at
most 32 of them, and the constant-buffer area is exactly the 16
words that follow. The position coefficients sit at word 68,
past both, so gl_FragCoord.z/.w evaluate from the same
coefficient convention as interp while .x/.y come from the pix
CSRs plus 0.5 (pinned S5, E-S5-1). (The CS param block is a
separate layout on the same pointer: SSBO bases at words
0..31, constant-buffer bases at 32..47, and — by the
2026-12-07 amendment to this section — the FS-identical
handle area appended after the buffer area: descriptor
table bases/sizes at words 48..51 and tex-slot handles at
52..83, so the CS block is 84 words. The compiler reads
handles through the stage-dependent base (word 4 in FS,
word 52 in CS); the CS launch marshaller publishes the
tables and handles with the same builder the FS marshaller
uses.) IDs beyond the entry registers
are read from CSRs (§4) at any point — the `%tid`-style model, not
AMD's launch-register packing, because CSR reads keep entry state
minimal and let rarely-used IDs cost nothing.

**Compiler obligations** (part of the ABI): emit `setrecon` before
every potentially divergent branch, with the branch's IPDOM computed
from structured control flow (NIR guarantees structure); pass
explicit member masks to every collective, derived from the
currently-live lane set — never assume the full warp; lower
derivatives to quad-segment `shfl.f.bfly` + `fsub` while the quad's
lanes are still live (before any `kill` that could deaden a needed
source lane — §5.1 deferred-kill makes this legal); never emit LR/SC.

**Subgroup interface to source languages:** subgroup = warp = 32
lanes; subgroup operations in GLSL/SPIR-V map to §5.2 collectives
with member mask = the compiler-tracked live set.

## 10. Worked examples

**Divergent if/else** (per-lane condition in `a0`'s low bit; the
hardware stack does the serialization — the compiler only marks R):

```
        setrecon R            # reconvergence point for the branch below
        andi    t0, a0, 1
        beqz    t0, ELSE      # divergent: hardware pushes {mask, R},
                              # runs taken side, then deferred side
        # then-path (subset of lanes active)
        ...
        j       R             # first arrival at R: pop → run ELSE side
ELSE:   # else-path (complementary subset)
        ...
R:      # second arrival: mask restored, warp converged
```

**Workgroup exchange through SLM with a barrier** (CS; SLM aperture
base in `t1` from the VA map, §6):

```
        slli    t0, tid_x, 2          # tid via CSR read, elided
        add     t2, t1, t0
        sw      a1, 0(t2)             # SLM[tid] = value
        bar.wg                        # all warps arrived; .wg fence included
        lw      a2, 16(t2)            # read neighbour's slot, ordered by bar.wg
```

**Fragment epilogue** (sample → shade → write):

```
        tex.sample  x10, a1, a2   # a1/a2 = image/sampler handles
                                      # addrs from the param block; coords
                                      # at x10..; colour returns in place,
                                      # x10..x13
        # ... shading arithmetic on x10..x13 ...
        rtwrite     t6, x10           # t6 = target index; MRT[t6] ←
                                      # x10..x13 for this stamp, live
                                      # lanes only
        endpgm
```

## 11. Decisions taken in this draft, and open items

**Decisions (recommendations, for the user's ruling):**
- **D-ISA-1** Base = `rv64imaf_zicsr_zba_zbb_zbs_zca_xlgpu` (§2).
- **D-ISA-2** LR/SC excluded; AMOs only, scope determined by address
  (§2, §5.5).
- **D-ISA-3** Latency handling by hardware scoreboard interlock; no
  wait-counter instructions (contra AMD `s_waitcnt`) (§1.6).
- **D-ISA-4** No VS export instruction; VS outputs are ordinary
  stores to the output slot (contra AMD EXP) (§5.4).
- **D-ISA-5** `kill` has deferred semantics: dead lanes keep feeding
  quad data flow, lose all side effects (AMD whole-quad lesson)
  (§5.1).
- **D-ISA-6** IDs via CSRs, minimal entry registers (contra AMD's
  packed launch SGPRs/VGPRs) (§4, §9).
- **D-ISA-7** `setrecon` encoding **RULED (a) 2026-11-28**:
  standalone instruction before the branch (NVIDIA SSY/BSSY form);
  base branches stay standard. Only the funct assignment remains
  Stage 2 polish.
- **D-ISA-8** `syncwarp` mask disagreement **RULED (a) 2026-11-28**:
  uniformity is a compiler obligation; on disagreement the
  lowest-numbered participating lane's mask is authoritative
  (defined, not UB) (§5.1).
- **D-ISA-9** Mask-stack depth **RULED (a) 2026-11-28, as
  parameterized**: depth = the warp-width parameter (never a
  hardcoded constant), overflow faults the warp. At depth = warp
  width, overflow is provably unreachable for structured divergence
  (§3), so no spill mechanism and no compiler depth accounting
  exist in the design. Amended 2026-12-25 (escape points): parked
  escape sets sit on the same stack and accumulate across loop
  iterations, so the implementation bound covers divergence frames
  plus parked sets (FL sim: 128); overflow still faults.
- **D-ISA-10** Warp width **RULED 2026-11-28 (user)**: the
  architectural warp is **32 threads** (superseding the earlier
  width-16 sub-decision), matching NVIDIA and AMD-graphics. The
  physical SIMD width is an implementation choice; a warp may
  execute over multiple cycles. Consequences absorbed across the
  documents: masks are 32-bit, the D-ISA-9 stack bound becomes 31
  live entries at depth 32, a fragment warp pairs two 4×4 stamps
  of one primitive (§5.4), and per-warp register state is 32
  threads' worth regardless of physical width (residency in warps
  is where implementations pay for the wider warp).

- **D-ISA-11** FP16/FP64 **RULED 2026-11-28 (user)**: both are
  **supported in the base ISA** via the standard extensions (Zfh,
  D) — not profiles, and **no packed forms**. Throughput per data
  type is an implementation parameter, decoupled from architectural
  support exactly as physical warp width is (D-ISA-10): e.g. an
  implementation may run FP32 at reduced rate and FP64 at 1/16.
  FLEN is therefore 64. (The example ratios were the user's
  illustration of the principle, confirmed 2026-11-28. Real-life
  anchors from the 2026-11-28 NVIDIA throughput study, per-SM
  per-clock with FP32 = 1: FP64 = 1/2 on datacenter parts, 1/64 on
  consumer parts; CUDA-core FP16 = 1× FP32 on consumer, 2× on
  Hopper; integer multiply = 1/2; SFU = 1/8 on every generation.
  Stage 2 picks LGPU's own ratios from these anchors.)

- **D-ISA-12** SFU precision contract **RULED (a) 2026-11-28**:
  PTX-form — published per-op error bounds (PTX `.approx` ceilings),
  one FL-defined algorithm per op, CL/RTL bit-identical to FL;
  hardware trig domain [−π, π] with compiler range reduction
  outside it (§8).

- **D-ISA-13** `tex.*` descriptor reference **RULED (b, revised
  toward NVIDIA) 2026-11-28 (user)**: **handles into resident
  descriptor tables** (§5.3) — the NVIDIA bindless model. Two
  driver-managed tables (image, sampler) in device memory; bases
  and sizes are CS launch state; a handle is an opaque 64-bit
  table offset in an x-register; hardware bounds-checks handles,
  so descriptors are always driver-validated and Vulkan image
  robustness stays implementable (the security analysis that
  preceded the ruling: raw addresses would make bad references
  indistinguishable from shader-shaped bytes). *Lavapipe
  adoption:* operand encodings are unchanged from the address
  draft (same registers, same forms — only the value's meaning
  and provenance change), the descriptor formats are unchanged
  (the table is an array of the existing §6 descriptors, which
  Lavapipe already builds as memory arrays), and the compiler
  change is nil — the driver gains a table allocator and
  publishes handles via the param block (static bindings) or
  handle arrays (descriptor indexing). Deliberate difference
  from NVIDIA: image and sampler handles stay **separate**
  operands, matching Vulkan's separate image/sampler objects
  and free sampler reuse across images, rather than one
  combined texture-object handle.

- **D-ISA-14** S5 fork-local pins adopted **RULED 2026-11-29
  (user)**: `setrecon.far` (custom-0 f7=0x04, 18-bit offset) is a
  spec'd second `setrecon` form alongside the 13-bit base form
  (§5.1, §8; the §8 `shfl` reservation narrows to f7=0x05–0x07 —
  `shfl` remains unencoded, so nothing implemented changes), and
  the FS param-block layout is one authoritative map (§9):
  descriptor tables at qwords 0..3, one handle qword per tex slot
  at 4..35 (32-slot cap), constant-buffer bases at 36..51,
  reserved 52..67, position coefficients at 68. The adoption
  changes no implementation behavior; it conforms the contract
  to what the Mesa sim and Spike extlib already execute.
  *Amendment 2026-12-27 (deferred batch):* `setrecon.xfar` trio
  (f7=0x0D/0x0E/0x0F, §5.1/§8) — third reach tier, `.far` layout
  with the field a signed word offset, ±512 KiB. Encoding-clean
  and backward-compatible: narrowest-tier encoding leaves every
  previously encodable program bit-identical; old decoders fault
  on the new funct7 values. Retires the descriptor-buffer
  multiple/push codegen declines (fixup offsets to 227,628).
  *Amendment 2026-12-27 (fallback311 RT family):*
  `setrecon.wide` two-word tier (f7=0x13 hi + 0x14/0x15/0x16
  consumers, §5.1/§8) — fourth reach tier, signed 36-bit byte
  offset relative to the consumer PC, for reconvergence points
  past `.xfar` range (ray-query traversal in tessellation stages,
  4096-shader RT dispatchers; text to ~1.5 MiB). Encoding-clean
  and backward-compatible: funct7 0x13–0x16 were unallocated in
  custom-0 (0x10–0x12 are fence), the pair is emitted only on
  the translator retry path after a single-word reach decline,
  so every previously encodable program is bit-identical, and
  old decoders fault on the new funct7 values rather than
  misdecoding. (D-ISA-15 is the earlier base pivot; this tier
  amends D-ISA-14 like `.xfar`.)

- **D-ISA-15** Base pivot + address space **RULED 2026-12-08
  (user)**, landed as Landing 1 (2026-12-12); design record
  docs/spec/top/LGPU_SPR_RV32_Design.md: the base becomes **RV32GC +
  Zfinx/Zdinx/Zhinx/Zhinxmin + Zacas** (§2) — one 32-bit register
  file, FP as bit patterns in x-registers (FP64 in even–odd
  pairs), no f register file, superseding D-ISA-1's RV64 base and
  restating D-ISA-11's FP16/FP64 support in the *inx forms
  (FLEN is gone; there is no FLEN). Shader addresses are 32-bit
  GPU addresses in one space (§6); an unmapped access is a clean
  fault with the address and access kind recorded. Handles
  (D-ISA-13) become opaque **32-bit** table offsets. The param
  block (§9) is re-packed to 32-bit words at the same indices.
  Memory atomics are standard `AMO*.W` + Zacas `AMOCAS.W/D`;
  64-bit and floating-point RMWs without a standard encoding are
  compiler CAS retry loops, not custom encodings. Image atomics
  stay in the iatom group (§5.3).

**Open items:**
- *(none — the v0.1 open-item queue closed 2026-11-28 with
  D-ISA-13; the S5 reconciliation items closed 2026-11-29 with
  D-ISA-14.)*

*End of v0.1 draft.*
