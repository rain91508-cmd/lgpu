# LGPU Shader ISA Specification — RISC-V Base + Xlgpu Extension

This specification defines the instruction set for shader threads.
Shader threads execute on the LGPU Xe-core.
All statements in this file are requirements.

**Conventions.** A *thread* is one scalar lane of architectural state.
A *warp* is 32 threads under one PC in one XVE.
A *workgroup* is the set of warps in one launch into one Xe-core.
The warps of a workgroup share SLM and `bar.wg`.
"Must" statements about compiler output are ABI obligations (§9).

They are not hardware checks, unless a statement says otherwise.

---

## 1. Execution model

### 1.1 Per-thread scalar semantics

Every instruction has a definition for one thread.
The thread executes the instruction on its own registers.
Execution follows program order.
The memory model (§7) applies to the execution.
This definition is the only semantic contract.

SIMT is an execution property.

### 1.2 Warp execution

The XVE fetches one instruction stream for each warp.
The XVE decodes and issues the same stream.
The architectural warp width is 32.
The physical SIMD width is an implementation parameter.
The physical width is at most 32.

A narrower datapath executes one warp instruction in several cycles.
It executes the instruction lane-group by lane-group.
The semantics apply to the full warp instruction.
The semantics are identical for every physical width.
The v1 model configuration uses physical width 16.

The base configuration parameter is `XVE_SIMD`.
That configuration uses two passes for each warp instruction.
An instruction takes effect only in lanes with a set mask bit.
The mask is the warp execution mask.
Masked-off lanes produce no register writeback.

Masked-off lanes produce no memory effect and no fault.

### 1.3 Divergence

A divergent branch is a base-ISA branch with a non-uniform condition.
The condition varies across the active mask.
The XVE serializes the taken paths under sub-masks.
A hardware mask/PC stack holds the saved state.
The paths reconverge at the point from the latest `setrecon` (§5.1).

The stack and the mask are not addressable state.
A thread observes them only through `activemask` and timing.
Reconvergence is intra-warp only.
Cross-warp coordination exists only as `bar.wg` (§5.5).

### 1.4 No predication

Instructions carry no guard field.
Selective execution uses the exec mask at the branch layer.
Selective execution uses `csel`-style selects at the value layer.

### 1.5 No independent thread scheduling

Threads of a warp cannot make independent forward progress.
Intra-warp synchronization through memory has no termination guarantee.
The guarantee needs one condition on the two lane sets.
The producing lanes and the consuming lanes are active together.
They are active under the same mask at a `syncwarp` (§5.1).

All warp collectives take an explicit member mask.

### 1.6 Latency interlock

Loads issue asynchronously.
Send-class instructions (§5.3, §5.4) also issue asynchronously.
The scoreboard interlock applies at first use.
The warp stalls on a read of a register with an outstanding producer.
No wait counter instruction exists in v1.

### 1.7 Faults

A faulting memory access faults the warp.
An illegal instruction in an active lane also faults the warp.
Execution stops at the fault.
The engine records the fault against the launch.
The engine notifies the driver.

Shaders never take traps.
No shader-visible trap handler exists.

## 2. Base ISA selection

The shader core executes the extensions in the next list.
The list is `RV32GC + Zicsr + Zba + Zbb + Zbs + Zacas`.
The list continues with `Zfinx + Zdinx + Zhinx + Zhinxmin`.
The Xlgpu custom extension (§5) is also present.
The march string is as follows.

`rv32imac_zicsr_zba_zbb_zbs_zacas_zfinx_zdinx_zhinx_zhinxmin_xlgpu`
The march string spells out each extension.
The G shorthand names the separate-file F and D extensions.
The Zfinx family replaces those extensions.
One 32-bit register file holds integers and FP bit patterns (§3).

Device addresses are 32-bit GPU addresses (§6).

| Component | Verdict | Function |
|---|---|---|
| **RV32I** | **Required** | The scalar thread core. Device addresses are 32-bit GPU addresses (§6). One per-lane register holds one address. A 64-bit integer is a register pair. A 64-bit integer is never an address. |
| **M** | **Required** | Integer multiply and divide. Division is rare. Division must exist architecturally. |
| **A** | **Required, AMO subset** | AMO operations are the atomic primitive set. Section 7 states the execution rules. No LR/SC form exists in v1, and an LR/SC encoding raises illegal-instruction. |
| **Zacas** | **Required** | `AMOCAS.W` and `AMOCAS.D` are the compare-and-swap primitives. The .D form operates on an even–odd register pair. It is the only 64-bit RMW with a standard encoding. The compiler builds CAS retry loops from it. The loops implement 64-bit and floating-point RMWs (§5.5). |
| **Zfinx** | **Required** | FP32 arithmetic with the FMA forms `fmadd/fmsub/fnmadd/fnmsub`. Execution uses the integer register file. FP values are bit patterns in x-registers. No separate FP register file exists. No f↔x move instruction exists. Rounding follows the standard `fcsr`. Zfinx retains `fcsr`. The default shader rounding mode is round-to-nearest-even. Launch sets the default mode. |
| **Zdinx (FP64)** | **Required** | Standard RISC-V double precision in even–odd register pairs. Support is architectural. Throughput is an implementation parameter. An implementation can use a narrow multi-cycle datapath. One example rate is 1/16. |
| **Zhinx / Zhinxmin (FP16)** | **Required** | Standard RISC-V scalar half precision. The forms include converts to and from FP32 and FP64. A value sits in the low half of a 32-bit register. The Zhinx rules NaN-box the value. No packed `f16x2` form exists in Xlgpu. Throughput is an implementation parameter, as for FP64. |
| **Zicsr** | **Required** | The CSR instruction mechanism. Xlgpu identity and config CSRs (§4) use the mechanism. |
| **Zba** | **Required** | Address-generation shifts `sh1add` to `sh3add`. |
| **Zbb** | **Required** | `clz/ctz/cpop` implement `bitCount`, `findMSB`, and `findLSB`. Each form is one instruction. The set also has `andn/orn/xnor` and `rol/ror`. The set also has `rev8` and `sext`. |
| **Zbs** | **Required** | Single-bit set, clear, invert, and extract forms. Zba, Zbb, and Zbs together are the ratified B extension set. |
| **Zca (C)** | **Required** | Compressed instructions. Fetch and decode are warp-shared. The decode cost applies once for each warp. The cost does not apply for each lane. The Zfinx family has no compressed FP loads. Zcf does not apply. |
| **V (RVV)** | **Excluded** | The warp is the vector. No second per-thread vector model exists. |
| **H / privileged** | **Excluded** | Shaders execute in one flat environment (§3). No paging is visible to shader code. No interrupt or privilege transition is visible to shader code. |

**Environment.** Shader code runs with a flat 32-bit device VA (§6).
The MEM block MMU and TLB perform translation.
Translation is invisible, except for faults (§1.7).
No shader-visible timer facility exists in v1.
No shader-visible interrupt or debug facility exists in v1.

## 3. Architectural state

**Per lane.** The state below belongs to each thread.

- `x0–x31` are 32-bit general registers with RISC-V semantics. `x0` reads 0. `x2` is `sp` by ABI (§9). The `sp` value is per-lane. This file is the only register file. Under the Zfinx family, FP values are bit patterns in these registers. An FP32 value occupies one register. An FP64 value occupies an even–odd register pair. The low word sits in the even register. An FP16 value occupies the low half of a register. The Zhinx rules NaN-box the FP16 value. A 64-bit integer is also an even–odd pair. The standard `fcsr` remains under Zfinx. It holds the rounding mode and the accrued flags. It is per-lane state. Its values are warp-uniform in practice.
- The thread has a private stack in device memory. The `sp` register addresses the stack.

**Per warp.** The engine state below is visible only as §5 defines.

- The PC is shared by the warp.
- The execution mask has 32 bits.
- The mask/PC stack is hardware state. Its depth equals the warp-width parameter. At warp width 32, the depth is 32 entries. Overflow beyond the implementation depth faults the warp. At depth equal to warp width, overflow is unreachable. The compiler owes no depth accounting.
- Escape parking adds parked entries beside the divergence frames. Parked lanes sit at a loop exit or continue point. They accumulate across iterations of an elect-peeling loop. The implementation bound covers frames plus parked sets. The FL sim bound is 128 entries. Overflow faults the warp.
- Return-address state serves warp-level calls (§9).
- Scoreboard state implements the interlock (§1.6).
- The launch context holds the stage and the workgroup ID. For FS, it also holds the stamp or primitive identity. The CSRs of §4 derive from the launch context.

**Per workgroup.** The state is the SLM contents (§6).
The state also includes barrier arrival state.

**Register count.** Xlgpu threads have exactly the RISC-V architectural register files.
Register allocation is a compiler task at compile time.
Occupancy depends on the XVE physical register file.
Occupancy also depends on allocation granularity.
Both are microarchitecture parameters.

## 4. CSR map

CSRs live in the RISC-V custom address space.
Standard Zicsr instructions access the CSRs.
A write to a read-only CSR raises illegal-instruction.
A per-lane CSR read returns the executing lane value.
A uniform CSR read returns one value in every lane.

The addresses below are the v0.1 assignments.

**Identity — per-lane, read-only:**
| CSR | Name | Value |
|---|---|---|
| 0x8C0 | `lgpu.laneid` | Lane index within the warp, 0–31 |
| 0x8C1–0x8C3 | `lgpu.tid.x/y/z` | Thread ID within the workgroup (CS). For FS, the value is undefined. |
| 0x8CD | `lgpu.warpid` | Warp ID within the workgroup |

**Identity — uniform, read-only:**
| CSR | Name | Value |
|---|---|---|
| 0x8C4–0x8C6 | `lgpu.wgid.x/y/z` | Workgroup ID within the grid (CS) |
| 0x8C7–0x8C9 | `lgpu.wgsize.x/y/z` | Workgroup dimensions in threads |
| 0x8CA–0x8CC | `lgpu.gridsize.x/y/z` | Grid dimensions in workgroups |
| 0x8CE | `lgpu.coreid` | Xe-core ID within the chip |
| 0x8CF | `lgpu.sliceid` | Slice ID |

**Graphics — per-lane, read-only, stage-dependent:**
| CSR | Name | Stage | Value |
|---|---|---|---|
| 0x8D0 | `lgpu.pix.x` | FS | Pixel x within the render target |
| 0x8D1 | `lgpu.pix.y` | FS | Pixel y within the render target |
| 0x8D2 | `lgpu.primid` | FS | Primitive ID of the primitive for the stamp |
| 0x8D3 | `lgpu.sampleid` | FS | Sample index (MSAA). The value is 0 when MSAA is off. |
| 0x8D4 | `lgpu.facing` | FS | Value 1 means front-facing. Value 0 means back-facing. |
| 0x8D5 | `lgpu.helper` | FS | 1 is a helper invocation. The lane is outside coverage. The lane is present for derivatives. |
| 0x8D6 | `lgpu.vertexid` | VS | Vertex ID |
| 0x8D7 | `lgpu.instanceid` | VS | Instance ID |
| 0x8D8 | `lgpu.baseinstance` | VS | First instance of the draw. The value is the start-instance parameter. |
| 0x8D9 | `lgpu.viewindex` | VS/FS | Multiview view index of the draw |
| 0x8DB | `lgpu.samplemaskin` | FS | Sample mask in, a per-pixel coverage bitmask. The source name is `gl_SampleMaskIn`. Bit s is set only if sample s is covered. The value is 1 in a non-multisampled target. |
| 0x8DE | `lgpu.drawid` | VS | Draw ID within the multi-draw. The source name is `gl_DrawID`. The value is 0 for a single draw. |
| 0x8DF | `lgpu.firstvertex` | VS | First vertex of the draw. The source name is `gl_FirstVertex`. The value is the `vertex_id_offset` of the draw. |
| 0x8E3–0x8E5 | `lgpu.tesscoord.x/y/z` | TES | Domain-point coordinates as f32 bit patterns. The source name is `gl_TessCoord`. For triangle domains, z is the barycentric `1-u-v`. In other domains, z is 0. |
| 0x8E6 | `lgpu.patchverticesin` | TES/TCS | Input patch vertex count. The source name is `gl_PatchVerticesIn`. |

**Configuration — uniform, read-only:**
| CSR | Name | Value |
|---|---|---|
| 0x8E0 | `lgpu.warpwidth` | 32, the warp width. The value is exposed. |
| 0x8E1 | `lgpu.stage` | Shader stage enum. The values are 0 VS, 1 FS, and 2 CS. The values continue with 3 TES, 4 TCS, and 5 GS. The last values are 6 MESH and 7 TASK. A value names the launch stage. |
| 0x8E2 | `lgpu.slmsize` | SLM size in bytes for this workgroup |

**State — per-lane, read-only through Zicsr:**
| CSR | Name | Value |
|---|---|---|
| 0x8DA | `lgpu.sprmap` | SPR window base bank, 0..29, reset 0. Only `spr.map` (§5.3) changes the value. |

**Dynamic counters — uniform at any instant, read-only:**
The value changes over time.
Two reads can therefore differ.

| CSR | Name | Value |
|---|---|---|
| 0x8DC | `lgpu.clock.lo` | Shader clock, low word |
| 0x8DD | `lgpu.clock.hi` | Shader clock, high word |

The shader clock is the host monotonic clock in nanoseconds.
The quantity equals the `clockARB` quantity.
The quantity also equals the `OpReadClockKHR` quantity.
A reader reads the value as two 32-bit halves.
A reader for the 64-bit value reads lo first.

The reader then reads hi.
The assembled pair is then monotonic.

No writable Xlgpu CSR exists in v1.
FP control is the standard `fcsr`.

## 5. The Xlgpu extension — instruction groups

Xlgpu occupies the RISC-V custom opcode space (§8).
A mask operand is a 32-bit lane set.
The set sits in the low bits of an x-register.
Unless a statement says otherwise, participants have a fixed definition.
Participants are the lanes in the current exec mask.

Participants are also in the member mask argument.

### 5.1 Divergence and mask control

| Instruction | Semantics |
|---|---|
| `setrecon target` | **Reconvergence marker.** The instruction declares the reconvergence point of the next divergent branch. The point is `target`, a code address. The target is an assembler-resolved label. The marker must dominate the branch it serves. The marker must name the immediate post-dominator of the branch. The hardware pushes the restore mask and `target` at divergence. A uniform branch makes the marker a no-op. The compiler must emit `setrecon` before a branch. That duty covers every potentially divergent branch. The obligation is an ABI obligation (§9). A divergent branch can have no live `setrecon`. It then reconverges at warp end. That behavior is defined. |
| `setrecon.far target` | **Wide-reach form of `setrecon`.** The semantics are identical to `setrecon`. Only the target offset field is wider. The field has 18 bits (§8). The form reaches beyond the base form reach. The base reach is ±4 KiB. Encoders must emit the base form when its offset fits. Encoders must emit `setrecon.far` only when the base cannot reach. Decoders accept both forms. |
| `setrecon.xfar target` | **Third reach tier of `setrecon`.** The semantics are identical to `setrecon`. The split layout is the `setrecon.far` layout. The 18-bit field is a signed word offset. The word offset is the byte offset shifted right by 2. The byte range is −524288..524284 in steps of 4. The `.far` family requires 4-byte-aligned targets. Encoders must emit the narrowest form that reaches. The order is base, then `.far`, then `.xfar`. Decoders accept all tiers. A decoder without this tier faults cleanly on its funct7 values. It does not misdecode the values. The `.break.xfar` and `.continue.xfar` companions mirror the escape forms. |
| `setrecon.wide target` | **Fourth reach tier of `setrecon`.** The form has two words. `setrecon.wide.hi` arms the executor pending-hi state. It carries `offset[35:18]` as a sign-extended imm18. The layout is the `.far` split layout. The next word consumes the pending-hi state. The consumer is `setrecon.wide`, `.break.wide`, or `.continue.wide`. The consumer carries `offset[17:0]`. The pair forms a signed 36-bit byte offset. The offset is relative to the consumer word PC. The range is −2³⁵..2³⁵−4 in steps of 4. Merge and escape semantics match the single-word tiers. The consumer clears pending-hi. Pending-hi is 0 at program start. Suspend and resume of a warp slice preserve pending-hi. Encoders emit the pair only under one condition. No single-word tier reaches the target. A decoder without this tier faults cleanly on its funct7 values. |
| `setrecon.break target` / `setrecon.continue target` | **Escape-point companions to `setrecon`.** A divergent branch in a loop names three points. It names its merge reconvergence point. It also names the loop exit and the loop continue point. The exit name is `break`. The continue point is the continue-construct block. Without that block, the continue point is the header. Lanes can escape to the exit or the continue point. The companions follow the merge `setrecon`. The merge `setrecon` clears escape points for an earlier branch. Lanes at an escape point park there. They park until the remaining lanes reconverge at that point. A partial loop escape has two lane groups. One group breaks out of the loop. One group falls through to the merge. The fall-through group reconverges with the deferred arm at the merge. The broken lanes rejoin only at the exit. Continued lanes rejoin at the continue point. They rejoin for the next iteration. They can also run the iteration alone. That case needs every remaining lane to break. The compiler emits both companions for each loop branch. It emits them even when neither arm escapes. The executor then separates two deferred lane kinds. One kind is still in the loop. One kind is a deferred arm outside the loop. Parked lanes are not subgroup participants. `groupmask` excludes parked lanes. Wide-reach `.far` forms mirror `setrecon.far`. |
| `syncwarp rs1` | **Explicit convergence and ordering.** Participants are the lanes in `rs1`. Participants are also live lanes. Each participant waits for all participants to arrive. All participants then proceed together. The exec mask then equals the participant set. The instruction is an acquire and release fence. The fence covers the participating lanes. It is the only guaranteed reconvergence point of its kind. The other kind is a `setrecon` IPDOM. The `rs1` value must be identical in all participants. That uniformity is a compiler obligation. Legal masks come from `ballot`, `activemask`, or `vote`. Those results agree across participants. The values can still differ in a faulty program. The lowest-numbered participant value then defines the rendezvous. The result is deterministic. The behavior is not undefined. |
| `activemask rd` | `rd` receives the current execution mask of the warp. The value is identical in every active lane. |
| `groupmask rd` | `rd` receives the subgroup participant mask. The value is identical in every active lane. The mask is the exec mask of the innermost `setrecon` region. Divergence without a `setrecon` name does not remove lanes. A compiler-created branch is one example. An expanded select is another example. The mask excludes exited lanes. Outside full-quads launch mode, it excludes dead lanes. Outside that mode, it also excludes helper lanes. Partial subgroups are not subgroup participants. Fragment helper lanes are not subgroup participants. In full-quads mode, helper lanes are participants. A deferred lane of a compiler-created branch is a participant. |
| `ballot rd, rs1` | `rd` receives a mask in every active lane. The mask names participants with `rs1` ≠ 0. Participants are the `groupmask` lanes. The hardware reads a participant `rs1` value in all cases. It reads the value even without current execution. Deferred-kill data flow applies, as for `shfl`. |
| `vote.all rd, rs1` / `vote.any` / `vote.uni` | `rd` receives one uniform result in every active lane. The result is AND, OR, or all-equal over participants. The tested value is `rs1` ≠ 0. Participants are the `groupmask` lanes. |
| `kill` | **Discard.** The instruction applies in FS. It is a no-op in other stages. It marks the executing lanes dead. Dead lanes produce no further memory effects. Dead lanes produce no `rtwrite` contribution. Dead lanes take no part in a barrier. **Deferred-kill semantics** apply to dead lanes. A dead lane register value remains readable. `shfl` and derivative lowering can read the value. The quad still completes derivative computations. The lane leaves the side effects only. The lane stays in the data flow of the warp. |

Branch semantics under Xlgpu follow the rules below.
A uniform branch condition gives a plain warp branch.
The condition is uniform across the active mask.
No stack action occurs for a uniform branch.
A divergent branch pushes the live `setrecon` entry.

The hardware executes the taken side under its sub-mask.
At the reconvergence PC, it executes the deferred side.
The deferred side runs under the complementary sub-mask.
At the same PC, the hardware restores the saved mask.
Execution then continues under the restored mask.

A side can arrive at a named escape point instead.
The escape forms are `setrecon.break` and `setrecon.continue`.
Those lanes park at the loop exit or continue point.
They rejoin the active mask at one time only.
The remaining lanes must arrive at that point.

Merge code then runs with the fall-through lanes only.

Calls behave in the same way.
The call forms are `jal` and `jalr`.
The return address is warp state.
A callee executes under the caller mask at the call point.
Divergent control flow in the callee uses the same stack.

### 5.2 Lane data exchange (collectives)

All collectives take an explicit member mask operand.
Lanes outside the participant set do not participate.
The participant set is the exec mask and the member mask intersection.
Non-participants read undefined source values.
Result registers of non-participants stay unchanged.

| Instruction | Semantics |
|---|---|
| `shfl.idx rd, rs1, rs2, rs3(mask)` | Each participant lane i receives one `rs1` value. The source is participant lane `rs2[i]`. The source index is per-lane. This row is the x-register form. |
| `shfl.f.idx rd, rs1, rs2, rs3(mask)` | The form matches `shfl.idx`. The moved value is an f32 bit pattern. Under Zfinx, both forms move x-register values. The class bit stays in the encoding. |
| `shfl.up / shfl.down rd, rs1, rs2(delta), rs3(mask)` | The source is the own lane minus or plus delta. The source stays in an aligned segment of width lanes. A format field holds the segment width. Width 32 is the whole warp. Width 4 is one quad, for derivative lowering. An out-of-segment source returns the own lane value. The group has x-forms and f-forms. |
| `shfl.bfly rd, rs1, rs2(xormask), rs3(mask)` | The source is the own lane XOR xormask. Segmentation matches the `shfl.up` form. The group has x-forms and f-forms. Derivatives lower to `shfl.f.bfly` with width 4. The lowering adds `fsub.s`. No dedicated derivative opcode exists. |
| `redux.op rd, rs1, rs2(mask)` | The instruction reduces `rs1` across participants. It broadcasts the result to each participant `rd`. The op set has add, min, and max. Those ops take f32, s32, and u32 types. The op set also has and, or, and xor. Those ops take the s32 type. FP add reduction order is implementation-defined. That non-determinism is documented. |

### 5.3 Texture and image access (send class)

Descriptors are memory objects.
Top HW section 6.2 states the descriptor byte formats.
An image descriptor has 32 B.
A sampler descriptor has 16 B.
Instructions reference descriptors by handle.

Two resident descriptor tables live in device memory.
One table holds image descriptors.
One table holds sampler descriptors.
The driver allocates and populates the tables.
Table bases and sizes are launch state.

The CS sets that launch state.
Table bases and sizes are not instruction operands.

A handle is an opaque 32-bit value in an x-register.
The value is the descriptor byte offset in its table.
The sampler unit forms the descriptor address from two values.
The address is the table base plus the handle.
The sampler unit bounds-checks the handle against the table size.

An out-of-range handle faults the warp.

That check covers the handle only.
It does not cover data access through the descriptor.
Descriptors are therefore driver-built and driver-validated.
Descriptors are never shader-shaped.
Handles are ordinary data.
The driver publishes handles in the param block for static bindings.

The driver also publishes handles in handle arrays in memory.
Handle arrays serve descriptor indexing.
A shader loads the handle it needs from an array.
Per-lane handles are legal.
Per-lane handles implement non-uniform indexing.

Warp-uniform handles are the fast path.
Coordinates and results occupy consecutive x-registers.
The sequence starts at the named base register.
These instructions are sends.
They issue to the sampler unit.

They complete asynchronously under the interlock in §1.6.

All tex ops are custom-1.
The funct7 value is `(aux<<5)|0x03`.
The funct3 value selects the op.
The rd field names the x-register group base `B`.
Coordinates and results share the group in place.

The handles are x-register operands in rs1 and rs2.
Three constants pin the descriptor formats and handle area.
The constants are `IMG_DESC_FIELDS` and `SAMP_DESC_FIELDS`.
The third constant family is `PARAM_*_W`.

| Instruction | Operands | Result |
|---|---|---|
| `tex.sample xB, rs1(imghandle), rs2(samphandle)` | Coords are x[B..B+3]. The coord tuple is u, v, w or layer, and —. The descriptor dimensionality selects the axes. The sampler computes LOD from hardware derivatives. The derivatives come from the quad values of the warp. That implicit LOD applies in FS. In CS, the LOD is 0. | x[B..B+3] receives r, g, b, and a per lane. The texels are filtered. The result is in place. |
| `tex.sample.lod … ` | The form matches `sample`. An explicit per-lane LOD sits in x[B+4]. | The result matches `sample`. |
| `tex.sample.bias … ` | The form matches `sample`. The sampler adds the LOD bias in x[B+4]. | The result matches `sample`. |
| `tex.fetch xB, rs1(imghandle)` | Integer texel coords sit in x[B..B+3] as bit patterns. No filtering applies. No sampler applies. | x[B..B+3] receives the raw texel. The descriptor format converts the texel. |
| `tex.gather xB, rs1, rs2, comp` | The form matches `sample`. The `comp` aux field has values 0–3. It selects one component from the 2×2 footprint. | x[B..B+3] receives the four footprint values of `comp`. |
| `tex.load xB, rs1(imghandle)` | The form is a storage-image load. No sampler applies. No filtering applies. Texel coords sit in x[B..B+3] as bit patterns. | x[B..B+3] receives the texel. |
| `tex.store xB, rs1(imghandle)` | The form is a storage-image store. Texel coords sit in x[B..B+3]. Data sits in x[B+4..B+7]. | No result register exists. |
| `tex.size rd, rs1(imghandle), rs2(lod)` | The form queries image dimensions. | `rd` receives packed width, height, and depth or layers fields. `tex.levels rd, rs1` gives the mip count. `tex.samples rd, rs1` gives the sample count. The rs2 operand is unused in those two forms. |

Image atomics are the iatom group.
The group is a sibling send group beside tex on custom-1.
The funct7 value is `(aux<<5)|0x04`.
The group has a fresh funct3 space for the atomic ops.
The operand format matches the tex format.

The `rs1` operand is the image handle.
The `rs2` operand is unused and is 0.
The rd field names the x-register group base `B`.

Coordinates come from x[B..B+3] as integer bit patterns.
The coordinates use the descriptor axes, as for `tex.store`.
The value operand comes from x[B+4].
The compare-exchange operand comes from x[B+5].
The old texel value goes back to x[B].

The atomic applies to the first component of the texel.
The texel level is the level in the handle.
Storage handles name one level.
No lod operand exists.
The funct3 field names the op family.

The aux field names the form in the family.
The ADD family has 0 iadd, 1 fadd, 2 inc_wrap, and 3 dec_wrap.
The SUB family has 0 isub.
The MIN family has 0 imin, 1 umin, and 2 fmin.
The MAX family has 0 imax, 1 umax, and 2 fmax.

The AND, OR, and XOR families have form 0.
The XCHG family has 0 exchange, 1 cmpxchg, and 2 fcmpxchg.
All other funct3 and aux combinations are reserved.
The inc_wrap form computes `(old == operand) ? 0 : old + 1`.
The dec_wrap form computes `(old == 0) ? operand : old - 1`.

The texture unit performs the RMW at the texel.
The RMW is one indivisible operation.
Section 5.5 states the atomic placement rule.
No render-target atomic exists in this architecture.
ROP blending is a backend function.

ROP blending is not a shader atomic.

Sparse texture and image access is the stex group.
The group is a sibling send group beside tex and iatom.
The group is on custom-1.
The funct7 value is `(aux<<5)|0x05`.
The funct3 space mirrors tex for sparse forms.

The sparse forms are sample, sample.lod, and sample.bias.
The sparse forms also include gather, fetch, and load.
The aux field mirrors tex for each funct3.
The gather aux field is the component selector 0–3.
No sparse store form exists.

No sparse size query form exists.
Funct3 values 6 and 7 are therefore reserved.

The operands match the tex operands.
The `rs1` operand is the image handle.
The `rs2` operand is the sampler handle.
For fetch and load, `rs2` is unused and is 0.
The rd field names the x-register group base `B`.

Coordinates come from x[B..B+3].
The texel result goes back to x[B..B+3] in place.
That placement matches tex.
Every stex form writes one new result on completion.
The result is the per-lane residency code in x[B+4].

The code sits beside the texel in the sparse result.
A nonzero code means resident.
Codes from several ops combine by AND.
The write lands after the op consumes its inputs.
On some forms, x[B+4] first carries an input.

Those forms are sample.lod, sample.bias, fetch, and load.
The inputs are LOD, bias, and level values.
The residency write overwrites that input.
Plain tex ops never write x[B+4] as a result.
The fifth destination exists only in this group.

On the device record side, one field carries the codes.
The TEX response carries the per-lane codes.
The field name is `residency[32]` in `lgpu_tex_resp`.
The block model TEX has no sparse path.
It produces no codes.

The field reads 0 in the block model.

Two further custom-1 groups serve the scratchpad register space.
The space has 256 registers of 32 bits.
The space has 32 banks of 8 slots.
The SPR design makes the space the texture unit operand space.
The spr window switch group has funct7 `(aux<<5)|0x06`.

The spr push/pop group has funct7 `(aux<<5)|0x07`.
All 256 SPR words have absolute names, spr0 to spr255.
Words spr0 to spr23 alias x8 to x31.
Banks 0–2 are the home banks of the GPR window.
A window of 3 consecutive banks backs x8 to x31.

The mapped triple is per-lane architectural state.
The state sits in CSR `lgpu.sprmap` at 0x8DA.
The reset base is 0.
Only `spr.map` changes the mapped triple.
The `rs1` operand is the target base bank, 0..29.

Banks 30 and 31 are illegal targets.
Aux bit 0 is the wait bit.
The `spr.map.sync` form stalls until the target triple is idle.
It then remaps the window.
It is a pure wait for the current mapping as target.

Aux bit 1 is the divergent-context marker.
The marker is translator elimination-pass metadata.
Executors ignore the marker.
Push and pop save and restore consecutive banks.
The count is 1 or 2 banks.

The aux value is the bank count minus 1.
The stack is the per-lane stack.
Funct3 0 is `spr.push`.
Funct3 1 is `spr.pop`.
The `rs1` operand is the first bank.

Push and pop name banks absolutely.

### 5.4 Graphics I/O

| Instruction | Semantics |
|---|---|
| `interp rd, attr, mode` | **Interpolated attribute fetch** in FS. The `attr` operand is an attribute index immediate, 0–31. `rd` receives an f32 bit pattern. The value is the interpolated attribute value for this lane. The attribute belongs to the current primitive. The INTERP unit computes the value from stamp plane equations. The `mode` bits select perspective-correct or no-perspective. Perspective-correct is the default. The bits also select flat, centroid, and at-sample. Flat mode broadcasts the provoking-vertex value. The ISA presents one operation. In non-FS stages, the instruction is illegal. |
| `rtwrite rs1(rtidx), datbase` | **Render-target write** in FS. The instruction is send-class. It delivers data for the stamp of the warp. The data is per-lane color in x[datbase..datbase+3]. The datbase value occupies the rd-position field. It also delivers the stamp identity from launch context. It also delivers the live or dead state of each lane. The destination is the slice backend ZS and ROP path. The `rtidx` value is the x-register in rs1. It holds the target index 0–7. A lane dead by `kill` contributes nothing. Execution is once for each written target. Execution sits in the shader epilogue. The order against `zwrite` follows program order for the stamp. The order against other targets also follows program order. |
| `zwrite datreg` | **Depth override** in FS, for `gl_FragDepth`. It sets the depth of this lane for the stamp. The depth is the f32 bit pattern in x[datreg]. The datreg value occupies the rd-position field. The value replaces the interpolated depth in the backend path. The instruction must precede the stamp `rtwrite` forms. Program order gives that precedence. Only then does it take effect for them. |
| `endpgm` | **Thread exit.** The executing lanes terminate. In FS, one lane case contributes nothing. That case is a lane without its `rtwrite` forms. The warp retires under two conditions. All lanes have exited, or one PC condition holds. The warp PC passes the final shader instruction. All lanes are dead in that second case. |

**Fragment-warp composition.** A fragment warp covers two stamps.
Each stamp is 4×4.
Both stamps belong to one primitive.
Lanes 0–15 are stamp A.
Lanes 16–31 are stamp B.

The launch context carries both stamp identities.
The `interp` and `rtwrite` forms therefore route per half-warp.
Quads never cross the stamp boundary.
Derivatives are therefore unaffected.
A primitive can have one stamp in flight.

It then launches with the second half inactive.

Vertex-shader outputs have no export instruction in v1.
The VS writes position and varyings with ordinary stores.
The stores go to the per-vertex output slot (§9).
The clip and setup path reads the slot from L2.

### 5.5 Synchronization and ordering

| Instruction | Semantics |
|---|---|
| `bar.wg` | **Workgroup barrier.** All resident warps of the workgroup must arrive. The warps are resident in this Xe-core. No warp proceeds before all arrivals. The barrier includes an acquire and release fence. The fence scope is `.wg` (§7). The fence covers SLM and global accesses. The accesses belong to the workgroup threads. Lanes dead by `kill` do not block arrival. Exited lanes also do not block arrival. Their warps arrive with their live lanes. |
| `fence.acq.scope` / `fence.rel.scope` / `fence.acqrel.scope` | Scoped fences. The `scope` value is `wg`, `gpu`, or `sys`. The instruction encodes the scope. The `gpu` scope orders at L2. L2 is the device coherence point. The `sys` scope orders against host-visible memory. It also orders against peer-visible memory. The forms extend RVWMO ordering with scopes (§7). |
| base AMOs (`amo*.w` and Zacas `amocas.w/d`, `.aq/.rl` forms) | The forms execute at the scope of the address. An SLM address goes to the SLM unit of the core. That scope is `.wg`. A global address goes to the L2 atomic units. That scope is `.gpu`. The ordering bits follow RVWMO. Atomics live where the data is coherent. |

## 6. Address spaces and the device VA map

One flat 32-bit VA serves each launch context.
The MEM MMU translates the VA.
Every shader-visible address is a GPU address in this space.
Buffer bases are GPU addresses.
Stack pointers are GPU addresses.

Buffer-device-address values are GPU addresses.
Host addresses never appear in shader-visible registers.
The address determines the kind of an access.

| Range | Space | Properties |
|---|---|---|
| All other VAs | **Global**, device DRAM through L2 | The space is cached in L1 and L2. It is the default for loads and stores. It is the default for AMOs and descriptor fetches. It is also the default for stacks. |
| `0xFFFE_0000 + [0, slmsize)` | **SLM aperture** | The space is core-local shared memory. Accesses never leave the executing Xe-core. Accesses are not L1-cached. The SLM itself is the storage. AMOs to the aperture execute in-core. The aperture base is a fixed architectural constant. Each core maps its own SLM at the base. Only the low `lgpu.slmsize` bytes are valid. An access beyond those bytes faults. |
| Per-lane stack ranges | **Private** | The ranges are ordinary global addresses. The driver allocates per-thread stack slots in DRAM. Private is an allocation convention. Private is not an address space. Guest-visible stack addresses are logical per lane. They are contiguous per lane. `sp` arithmetic is ordinary arithmetic. Frame offsets are ordinary offsets. Private-array addressing is ordinary addressing. The physical backing of one warp slice is transposed SoA. One word sits at logical offset o in lane l. Its physical offset is `(o/4)·128 + l·4` in the slice. The word size is 4 bytes. Same-offset accesses from all 32 lanes touch one row. The row is contiguous and has 128 bytes. Those accesses coalesce in L1. The interleave sits below the guest address. It sits in the memory path. It changes no shader-visible address or value. Accesses across a word boundary use the same mapping. They gather and scatter through the mapping. |

An unmapped address access is a clean fault.
The address belongs to no mapped object in that case.
The access records the faulting GPU address.
The access also records the access kind.
The kinds are load, store, and AMO.

The launch then fails with a diagnosis.
The access is never zero-filled.
No unrelated memory satisfies the access.
In the functional simulator, the mapping is a region table.
The table belongs to the launch.

The driver registers every object a launch can touch.
The interpreter memory path translates through the table.
The block model bus applies the same discipline.
It applies the discipline to GPU-space addresses.

Texture and image accesses do not use this map.
From the shader view, they name descriptors (§5.3).
They are outside the memory model (§7).

## 7. Memory model

The base model is RVWMO for each thread.
Scopes extend the base model.
The scopes are the machine hierarchy domains.

- The `.wg` scope is the workgroup in one Xe-core. The `.gpu` scope is the whole device, ordered at L2. The `.sys` scope covers host and peer devices. The `.wg` scope sits inside the `.gpu` scope. The `.gpu` scope sits inside the `.sys` scope.
- Strong operations have four forms. The forms are `fence.*.scope` and `bar.wg` at `.wg` scope. The forms also include `syncwarp` at warp scope. AMOs with `.aq` or `.rl` are also strong. Plain loads and stores are relaxed.
- **Moral strength** governs synchronization. Two operations synchronize under two cases only. They are program-order related, or both are strong. In the strong case, each scope includes the other thread. A `.wg` release and a `.wg` acquire can fail to synchronize. That case needs two different workgroups. The failure is silent by construction. Compilers must emit scope from the source domain. The workgroup domain maps to `.wg`. The device domain maps to `.gpu`. The host-shared domain maps to `.sys`.
- Texture and image accesses (§5.3) are outside this model. The `rtwrite` form is also outside this model. Pipeline construction orders those accesses. Pass outputs are visible to later passes. Pass-boundary synchronization gives that visibility. The synchronization sits in the packet stream. Top HW section 6.1 states the packet stream.
- **Tex store visibility** uses implicit synchronization only. No tex wait instruction exists. No tex drain instruction exists. The scoreboard interlock in §1.6 covers tex results. It is the whole synchronization mechanism for results. Memory follows a different rule. A `tex.store` from a warp has limited visibility. It is not visible to later loads of the same warp. A sync point must intervene for visibility. The sync point can be `bar.wg`. It can be a scoped fence (§5.5). It can also be `endpgm`. The `endpgm` form drains outstanding tex stores implicitly. The drain occurs before `endpgm` takes effect. A load after the sync point observes the store. The scoreboard park orders the operation value. The park is on a pending result register. It does not make an outstanding store visible. An image store has no coherence with later reads. That rule covers reads from the same invocation. An intervening barrier is necessary for coherence.
- A lane has program-ordered accesses within a warp. Different lanes can access the same address. Only the synchronization above orders those accesses. Lockstep timing never orders those accesses (§1.5).

## 8. Encoding plan

Xlgpu uses the standard RISC-V custom opcodes.
Custom-0 is `0x0B` for warp, collective, and control instructions.
Custom-1 is `0x2B` for send-class instructions.
Send-class instructions cover texture and graphics I/O.
Two format families exist.

- **XW format** is the custom-0 format. The field layout is R4-type. The `rs3` field carries the member mask for collectives. The `funct7` field selects the operation. The `funct3` field selects the data type or variant.
- **XS format** is the custom-1 format. The `rd` and `fs1` fields name base registers. The bases start register groups for coords and results. The `rs1` and `rs2` fields name descriptor handles. The `funct3` field selects the operation. Immediate fields carry small indices. The indices cover attribute, RT, and component values.

The table states the v0.1 funct assignments.
Stability is not yet guaranteed.
The table is the reservation.

| Opcode | funct7/funct3 | Instructions |
|---|---|---|
| custom-0 | f7=0x00 | `setrecon`, with a 13-bit target offset in bits [24:12] |
| custom-0 | f7=0x04 | `setrecon.far`, with an 18-bit target offset. Bits [24:12] hold imm[12:0]. Bits [11:7] hold imm[17:13]. |
| custom-0 | f7=0x01 | `syncwarp` and `bar.wg`. The f3 field distinguishes the forms. |
| custom-0 | f7=0x02 | `activemask` has f3=0. `ballot` has f3=1. `vote.all/any/uni` has f3=2, 3, and 4. `groupmask` has f3=5. The rs1 field is the predicate. The rd field is the result. The rs2 field is 0. Ballot and vote participants are the groupmask lanes. |
| custom-0 | f7=0x03 | `kill` and `endpgm`. The f3 field distinguishes the forms. |
| custom-0 | f7=0x05–0x07 | `shfl.idx` has f7=0x05. `shfl.up` and `shfl.down` have f7=0x06. F3 bit 0 selects down. `shfl.bfly` has f7=0x07. F3 bit 1 is the f class. The moved value is then an f32 bit pattern. Under Zfinx, both classes move x-register values. The rs2 field is the source selector. The selector is an absolute lane, delta, or xor mask. The rd field is the destination. Participants are the current exec mask. The segment width is the warp. |
| custom-0 | f7=0x08 | `redux.*`, with f3 as the op and type |
| custom-0 | f7=0x09 / 0x0A | `setrecon.break` and `setrecon.continue`. Each form has a 13-bit target offset in bits [24:12]. |
| custom-0 | f7=0x0B / 0x0C | `setrecon.break.far` and `setrecon.continue.far`. Each form has an 18-bit target offset. The layout is the `setrecon.far` layout. |
| custom-0 | f7=0x0D | `setrecon.xfar`, with an 18-bit signed word offset. The layout is the `setrecon.far` layout. The byte range is −524288..524284. |
| custom-0 | f7=0x0E / 0x0F | `setrecon.break.xfar` and `setrecon.continue.xfar`. The word-offset layout matches `setrecon.xfar`. |
| custom-0 | f7=0x13 | `setrecon.wide.hi`, with imm18 as offset[35:18]. The layout is the `setrecon.far` layout. The form arms pending-hi. |
| custom-0 | f7=0x14 / 0x15 / 0x16 | `setrecon.wide`, `setrecon.break.wide`, and `setrecon.continue.wide`. Each form carries imm18 as offset[17:0]. The pair forms a signed 36-bit byte offset. The offset is relative to the consumer PC. |
| custom-0 | f7=0x10–0x12 | `fence.acq/rel/acqrel`, with f3 as the scope |
| custom-0 | f7=0x20–0x26 | `sfu.rcp/rsqrt/sqrt.approx/sin/cos/exp2/log2` in f-reg R-type. The funct3 value is 0. The rs2 value is 0. |
| custom-1 | f7=(aux<<5)+0x03, f3=0x0–0x3 | `tex.sample`, `tex.sample.lod`, and `tex.sample.bias`. The group also has `tex.gather`. |
| custom-1 | f7=(aux<<5)+0x03, f3=0x4–0x6 | `tex.fetch`, `tex.load`, and `tex.store` |
| custom-1 | f7=(aux<<5)+0x03, f3=0x7 | `tex.size`, `tex.levels`, and `tex.samples`. Aux 0 is size. Aux 1 is levels. Aux 2 is samples. |
| custom-1 | f7=(aux<<5)+0x04 | `iatom.*` is the image atomic RMW group. The f3 field is the op family. The aux field is the form. The rs1 field is the image handle. The rs2 field is 0. The rd field is the f-group base. Coords sit in f[B..B+3]. The value sits in f[B+4]. The compare value sits in f[B+5]. The old value goes to f[B]. Section 5.3 states the semantics. |
| custom-1 | f7=(aux<<5)+0x05 | `stex.*` is the sparse tex and image access group. The f3 field mirrors tex. The forms are sample, sample.lod, and sample.bias. The forms also include gather, fetch, and load. The aux field mirrors tex for each f3. The rs1 field is the image handle. The rs2 field is the sampler handle. The rd field is the f-group base. The texel sits in place at f[B..B+3]. The residency code goes to f[B+4]. Section 5.3 states the semantics. |
| custom-1 | f7=(aux<<5)+0x06 | `spr.map` and `spr.map.sync` switch the SPR window. The rs1 field is the target base bank, 0..29. Banks 30 and 31 are illegal. Aux bit 0 is the wait bit. The wait form stalls until the target is idle. Aux bit 1 is the divergent-context marker. The window base sits in CSR `lgpu.sprmap` at 0x8DA. Section 5.3 states the semantics. |
| custom-1 | f7=(aux<<5)+0x07 | `spr.push` and `spr.pop` use the f3 field. The forms save and restore SPR banks. The stack is the per-lane stack. Aux is the bank count minus 1. The count is 1 or 2 consecutive banks. The rs1 field is the first bank. The rs2 and rd fields are 0. Execution is reserved. Section 5.3 states the semantics. |
| custom-1 | f7=0x01 | `interp`, with the mode in imm |
| custom-1 | f7=0x02 | `rtwrite` and `zwrite`. The f3 field distinguishes the forms. |
| custom-1 | f7=0x7F | `trace.query` is the ray query send to the RTU. The rs1 field is the TLAS handle. The rs2 field is the packed query word. Ray flags sit in bits [15:0]. The cull mask sits in bits [23:16]. The rd field is the f-group base. The ray goes in through the group. The committed hit record comes out in place. |

The `setrecon` forms are all custom-0.
The target is a signed byte offset.
The offset is relative to the PC of the instruction.
Decoders match on funct7 alone.
The low offset bits occupy the funct3 position.

The base form has f7=0x00.
It carries a 13-bit offset in bits [24:12].
Bits [11:7] are 0 in the base form.
The base range is −4096..4094.
The `setrecon.far` form has f7=0x04.

It splits an 18-bit offset across two fields.
Bits [24:12] hold imm[12:0].
Bits [11:7] hold imm[17:13].
The far range is −131072..131068.

The escape companions share these layouts.
The `setrecon.break` form has f7=0x09.
The `setrecon.continue` form has f7=0x0A.
Those two forms are the 13-bit forms.
The `setrecon.break.far` form has f7=0x0B.

The `setrecon.continue.far` form has f7=0x0C.
Those two forms are the 18-bit forms.
The third tier reuses the 18-bit split layout.
The field scale is 4, as a signed word offset.
The `setrecon.xfar` form has f7=0x0D.

The `setrecon.break.xfar` form has f7=0x0E.
The `setrecon.continue.xfar` form has f7=0x0F.
The byte range is −524288..524284 in steps of 4.

The fourth tier has two words.
The `setrecon.wide.hi` form has f7=0x13.
It carries imm18 as offset[35:18], sign-extended.
The layout is the `.far` split layout.
It arms the executor pending-hi state.

The consumer word follows immediately.
The consumer is `setrecon.wide` with f7=0x14.
The consumer can also be `setrecon.break.wide` with f7=0x15.
The consumer can also be `setrecon.continue.wide` with f7=0x16.
The consumer carries imm18 as offset[17:0].

The consumer clears pending-hi.
The signed 36-bit byte offset is relative to the consumer PC.
The range is −2³⁵..2³⁵−4 in steps of 4.
Pending-hi is 0 at program start.
Suspend and resume of a warp slice preserve pending-hi.

Encoders choose the narrowest tier that reaches.
The wide pair appears only under one condition.
No single-word tier reaches the target.

The SFU precision contract publishes per-op error bounds.
The `rcp` and `rsqrt` bounds are at most 2 ULP.
The `exp2` and `log2` bounds are at most 2 ULP.
That bound applies in the primary range.
The `sin` and `cos` bound is an absolute error bound.

The bound is at most 2⁻²¹·²⁵ on inputs in [−π, π].
The `sqrt.approx` bound is at most 2 ULP.
The FL model implements one specific algorithm for each op.
CL and RTL must match that algorithm bit-for-bit.
SFU results stay in the bitwise-compare set for LGPU models.

Exclusion applies only in a comparison against llvmpipe.
The hardware trig domain is [−π, π].
For larger arguments, the compiler emits range reduction.
The reduction is software code before the SFU op.
The bound numbers stand within the adopted ceilings.

Precise forms use two sources.
The `fsqrt` form comes from F.
The rest use library sequences on the SFU seeds.
Top SFU Algorithms states the one algorithm for each op.
CL and RTL reproduce that algorithm bit-for-bit.

## 9. Launch ABI and calling convention

Intra-thread code follows the standard RISC-V psABI.
The conventions are ILP32 with the Zfinx family.
Integer arguments ride in `a0–a7` as values.
FP arguments ride in `a0–a7` as bit patterns.
FP64 arguments use even–odd register pairs.

64-bit integer arguments also use even–odd register pairs.
The `sp` register is x2, the per-lane stack pointer.
The `ra` register is x1.
A call executes under the current mask of the caller.
The return address value is identical in all participants.

Callee-saved registers are per-lane state.
Ordinary code saves them to the per-lane stack.
No separate scalar register file exists in v1.
Uniform values occupy per-lane registers.
The contents are identical in each lane.

**Entry state.** Hardware sets the entry state at launch.
All other registers are undefined at launch.

| Stage | a0 | a1 | a2 | a3 | sp |
|---|---|---|---|---|---|
| CS | param block ptr | workgroup linear ID | — | — | per-lane stack top |
| VS | param block ptr | vertex input (attribute) buffer ptr | per-vertex output slot base | output slot stride (bytes) | per-lane stack top |
| FS | param block ptr | — | — | — | per-lane stack top |
| TES | param block ptr | patch input array ptr. The array is `[32][slots][4]` f32. All lanes share the array. Patch inputs sit at vertex row 0. | per-lane output record base | output slot stride (bytes) | per-lane stack top |
| TCS | param block ptr | patch input array ptr. The array is `[32][slots][4]` f32. All lanes share the array. Patch inputs sit at vertex row 0. | shared output array ptr. The array is `[32][slots][4]` f32. Patch outputs sit at vertex row 0. Tessellation levels are in the patch outputs. | output slot stride (bytes) | per-lane stack top |
| GS | param block ptr | per-lane input array ptr. The array is `[6][slots][4]` f32. Adjacency rows are in the array. | per-lane current-vertex output record ptr. The record is `[slots][4]` f32. | per-lane emit state record ptr. The record has a header and per-stream counters. It also has a primitive-length log. It names the emit log. | per-lane stack top |
| MESH | param block ptr | workgroup linear ID | output array ptr. The array is `[rows][slots][4]` f32. The row count is `align8(max(max_vertices_out, max_primitives_out))`. All lanes share the array. | state record ptr. The record has vertex and primitive counts. It has a payload record GPU address and declared size. It also has the maxima. | per-lane stack top |
| TASK | param block ptr | workgroup linear ID | payload record GPU address. Grid xyz sits in words 0..2. Payload data sits at +12. | state record ptr. The record has a payload record GPU address. It also has a declared size. Mesh count and maxima words are unused. | per-lane stack top |

TES lanes are tessellation domain points.
The points arrive in batches of 32.
TCS lanes are the patch invocations.
One warp serves one patch.
The lane count is `vertices_out`.

The `lgpu.laneid` value is therefore `gl_InvocationID`.
A `bar.wg` arrival is trivially complete.
Every invocation is a lane of the one warp.
Shared memory is the SLM buffer of the patch.

GS lanes are the input primitives of one draw-stage call.
The count is at most 4.
One call serves one GS invocation.
The `gl_InvocationID` value is uniform for the call.
It rides in the invocation word of the a3 state record.

The `gl_PrimitiveID` value is the per-lane `lgpu.primid` CSR.
The tessellator is TG.
TG is the dedicated scalar fixed-function generator for each slice.
TES lanes consume the streamed domain points from TG.

TES, TCS, and GS outputs are ordinary stores.
The stores go to the output record or array.
No export instruction exists for those outputs.
GS emit and end-primitive use shim memory carriage.
The carriage sits on the a3 state record.

Emit copies the current-vertex record into the emit log.
The emit log is per-lane.
Its shape is `[4 streams][primitive_boundary][slots][4]`.
Native clamp semantics apply to emit.

A stream past the stream count of the shader is a no-op.
Emit past `max_output_vertices` for one stream has a sink case.
The emit lands in the sink slot.
The counters do not advance in that case.
End-primitive with no current vertices records nothing.

The shim applies one implicit action at shader end.
It applies the final end-primitive for each stream.
It then scatters the log into native vertex regions.
The regions are per-stream regions.

Mesh lanes are the workgroup invocations, as in CS.
The subgroup form is the ISA 8-lane subgroup.
Per-vertex outputs are ordinary stores to the a2 array.
Per-primitive outputs are also ordinary stores to that array.
The array addressing is channel-linear.

Primitive indices are ordinary per-primitive slots.
Cull-primitive values are also ordinary per-primitive slots.
Set-count stores land in the a3 state record.
The stores are predicated to local invocation 0.
That form is the native scalar semantics.

Task-payload accesses are ordinary memory accesses.
They target the payload record in the a3 record.
The offset form is +12+offset, with grid words first.
The shim zero-initializes the array.
It converts the array into the native io layout.

The conversion occurs after the workgroup.
Counts clamp to the declared maxima.

Task lanes are the workgroup invocations, as in CS and mesh.
Task-payload accesses are ordinary memory accesses.
They target the payload record in the a3 record.
The offset form is +12+offset.
The launch stores the mesh grid in record words 0..2.

The stores are predicated to local invocation 0.
That form is the native scalar semantics.
The host reads the grid back after the workgroup.
The host sizes the mesh dispatch from the grid.
The same record crosses to the mesh workgroups.

It crosses by GPU address only.
No host pointer goes to either stage.
Set-count and launch are shim memory carriage.
They are not new ISA ops.

Patch IO addressing is channel-linear.
The form is `base*4 + component + io_offset`.
The offset unit is the channel unit.
The form carries compact variables.
The TCS tessellation levels are one compact variable.

The levels form a `float[4]` patch output.
The form also carries dynamic vertex and io indices.
Those indices are address arithmetic over the arrays.
Five param blocks reuse the CS and VS layout.
The stages are `TES/TCS/GS/MESH/TASK`.

The layout has 484 words.
Reuse is word-for-word under per-stage constants.
The constant family is `PARAM_<stage>_*`.
TES is the one tail exception.
Its block appends the patch tessellation levels.

The levels sit at words 484–489.
The outer levels have 4 values.
The inner levels have 2 values.
The values are f32.
TG consumed those levels for this patch.

The param block is a driver-built read-only memory object.
It holds uniforms, descriptor handles, and push constants.
Its layout is a software contract.
The layout is not ISA.
The block is an array of 32-bit words.

Every value is a 32-bit GPU address or a 32-bit id.
The FS block layout is one pinned map.

| Words | Contents |
|---|---|
| 0..3 | Resident descriptor tables. The words hold the image table base VA and size in bytes. They also hold the sampler table base VA and size in bytes. |
| 4..35 | Tex-slot handles, one word for each slot. A slot is one deduplicated descriptor reference. The reference has a constant-buffer index and a byte offset. It also has an image or sampler kind. The compiler traces each slot. The word carries the handle of the slot. The handle is an opaque 32-bit table offset. A tex instruction names an image slot and a sampler slot. It reads both handles from their words. A program has at most 32 slots. The compiler declines a program past that count. The area therefore ends at word 35. |
| 36..51 | Constant-buffer base VAs, one for each constant buffer. The count is 16. Push constants ride UBO 0. FS `load_ubo` reads the bases. |
| 52..67 | SSBO base VAs, one for each SSBO binding. The count is 16. FS `load_ssbo` and `store_ssbo` use the bases. |
| 68.. | Position slot z and w plane coefficients. The base constant is `PARAM_FS_POS_W = 68`. The coefficients are six f32 values. The byte offset is 272. |
| 106..137 | Dynamic-slot count words, one for each tex slot. Each word is the launch-resolved element count. The slot is a dynamically-indexed descriptor-array slot. The shader does not declare the count for that slot. The index guard of the compiler loads the count. CS and VS carry the same area at words 132..163. |

The slot cap keeps the areas disjoint.
Handles never reach word 36.
A program holds at most 32 handles.
The constant-buffer area is the next 16 words.
The position coefficients sit at word 68, past both areas.

The `gl_FragCoord.z` and `gl_FragCoord.w` values use those coefficients.
The coefficient convention matches interp.
The x and y values come from the pix CSRs plus 0.5.

The CS param block is a separate layout.
It sits on the same pointer.
SSBO bases sit at words 0..31.
Constant-buffer bases sit at words 32..47.
Descriptor table bases and sizes sit at words 48..51.

Tex-slot handles sit at words 52..83.
The CS block therefore has 84 words.
The compiler reads handles through a stage-dependent base.
The base is word 4 in FS.
The base is word 52 in CS.

The CS launch marshaller publishes tables and handles.
It uses the same builder as the FS marshaller.
IDs beyond the entry registers come from CSRs (§4).
A shader can read those IDs at any point.

**Compiler obligations** are part of the ABI.

- The compiler must emit `setrecon` before a branch. That duty covers every potentially divergent branch. It computes the IPDOM from structured control flow. NIR guarantees the structure.
- The compiler must pass explicit member masks to collectives. It derives each mask from the currently-live lane set. It must never assume the full warp.
- The compiler must lower derivatives to quad-segment forms. The form is `shfl.f.bfly` plus `fsub`. The quad lanes must still be live at the lowering. The lowering precedes any `kill` with a needed source lane. Deferred-kill semantics (§5.1) make that order legal.
- The compiler must never emit LR/SC.

**Subgroup interface.** The subgroup is the warp.
The subgroup has 32 lanes.
Subgroup operations in GLSL and SPIR-V map to §5.2 collectives.
The member mask is the compiler-tracked live set.

## 10. Worked examples

**Divergent if/else.** The per-lane condition sits in `a0`.
The condition bit is the low bit.
The hardware stack does the serialization.
The compiler only marks R.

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

**Workgroup exchange through SLM with a barrier.** The stage is CS.
The SLM aperture base sits in `t1` from the VA map (§6).

```
        slli    t0, tid_x, 2          # tid via CSR read, elided
        add     t2, t1, t0
        sw      a1, 0(t2)             # SLM[tid] = value
        bar.wg                        # all warps arrived; .wg fence included
        lw      a2, 16(t2)            # read neighbour's slot, ordered by bar.wg
```

**Fragment epilogue.** The sequence is sample, shade, and write.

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

## 11. Decision index

The decisions behind this spec stand in the ADR set.
This section is an index only.
Current behavior stands in sections 1 to 10.
Provenance and supersession stand in the ADR entries.

| ADR | Decision | Home in this spec |
|---|---|---|
| ADR-0001 | RV64 base ISA, not current | section 2 |
| ADR-0002 | AMOs only, no LR/SC | sections 2, 5.5 |
| ADR-0003 | Scoreboard interlock, no wait counters | section 1.6 |
| ADR-0004 | No VS export instruction | section 5.4 |
| ADR-0005 | Deferred kill semantics | section 5.1 |
| ADR-0006 | IDs via CSRs, minimal entry registers | sections 4, 9 |
| ADR-0007 | Standalone setrecon before the branch | section 5.1 |
| ADR-0008 | Syncwarp mask disagreement is defined | section 5.1 |
| ADR-0009 | Mask-stack depth equals the warp-width parameter | section 3 |
| ADR-0010 | Architectural warp width is 32 threads | sections 1.2, 3 |
| ADR-0011 | FP16 and FP64 in the base ISA, no packed forms | section 2 |
| ADR-0012 | SFU precision contract, PTX form | section 8 |
| ADR-0013 | Descriptor handles into resident tables | section 5.3 |
| ADR-0014 | Setrecon reach tiers and the FS param-block map | sections 5.1, 8, 9 |
| ADR-0015 | RV32 base pivot and 32-bit address space | sections 2, 3, 6, 9 |
| ADR-0016 | Dedicated scalar tessellation generator per slice | none in this spec |
| ADR-0017 | TG index carriage in an L2 index arena | none in this spec |
| ADR-0018 | TG width parameter, coupled to SETUP bandwidth | none in this spec |
| ADR-0019 | TG bit-exact transcription contract | none in this spec |
| ADR-0020 | Containment at handle resolution only | section 5.3 |

No open item stands in this section.
