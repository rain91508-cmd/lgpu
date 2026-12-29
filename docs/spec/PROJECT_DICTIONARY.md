# Project dictionary

One dictionary serves all spec sets (Top, Block, ISA). Each term
has one meaning and one part of speech. The home column names the
mechanism home that defines the term. Other files use the term
exactly as registered and reference the home; they do not
redefine it. Seeded 2026-12-28 (queue Q12) from the ISA spec and
the top set. Definitions lift spec text; where the spec states a
term only by use, the definition says so by its home reference.

## Terms

| Term | Part of speech | Definition | Home | Prohibited synonyms |
|---|---|---|---|---|
| thread | noun | One scalar lane's worth of architectural state. Every instruction is defined as if executed by one thread on its own registers. | ISA section 1.1 |  |
| lane | noun | One thread position inside a warp. Lane index runs 0 to 31. | ISA sections 1, 4 |  |
| warp | noun | 32 threads executed by one XVE under one PC. The architectural warp width is 32 (ADR-0010). | ISA sections 1.2, 3 | wave, wavefront, wave32 (for the architectural warp) |
| workgroup | noun | The set of warps launched together into one Xe-core, sharing SLM and bar.wg. | ISA section 1 | threadgroup, thread block, CTA |
| Xe-core | noun | The shader core that executes warps. One workgroup is resident in one Xe-core. | ISA section 1; Top HW section 3.3 | SM, CU (as LGPU block names) |
| XVE | noun | The execution unit that fetches, decodes, and issues one instruction stream per warp. | ISA section 1.2; Top Base section 2.2 |  |
| physical SIMD width | noun | The datapath width of one XVE, an implementation parameter at most 32. A narrower datapath executes one warp instruction over several cycles. | ISA section 1.2 |  |
| execution mask (exec mask) | noun | The 32-bit mask of lanes in which an instruction takes effect. Masked-off lanes produce no register writeback, no memory effect, and no fault. | ISA sections 1.2, 3 | guard, predicate (for the mask) |
| member mask | noun | The explicit mask operand of a collective. Participants are the lanes in the current exec mask and the member mask. | ISA sections 5, 5.2 |  |
| participant | noun | A lane that takes part in a collective or rendezvous: exec mask intersected with the member mask, minus exited and parked lanes as the form states. | ISA sections 5.1, 5.2 |  |
| divergent branch | noun | A base-ISA branch whose condition is not uniform across the active mask. The XVE serializes the taken paths under sub-masks. | ISA section 1.3 |  |
| reconvergence point | noun | The code address where serialized divergent paths rejoin under the restored mask. Named by setrecon. | ISA sections 1.3, 5.1 | join point (unqualified) |
| setrecon | noun | The standalone marker instruction before a potentially divergent branch. It declares the reconvergence point of the next divergent branch (ADR-0007). | ISA section 5.1 | SSY (as the LGPU name; SSY is the NVIDIA analogue) |
| reach tier | noun | One setrecon encoding form by target range: base, .far, .xfar, .wide. Encoders emit the narrowest tier that reaches (ADR-0014). | ISA sections 5.1, 8 |  |
| escape point | noun | A loop exit (break) or continue point that lanes may park at beside the merge reconvergence point. Named by setrecon.break and setrecon.continue. | ISA section 5.1 |  |
| parked lane | noun | A lane waiting at an escape point until the remaining lanes arrive there. Parked lanes are not subgroup participants. | ISA section 5.1 |  |
| mask/PC stack | noun | The hardware stack of saved masks and reconvergence targets for divergent regions. Depth equals the warp-width parameter (ADR-0009). It is not addressable state. | ISA sections 1.3, 3 |  |
| scoreboard interlock | noun | The latency rule: the warp stalls if an instruction reads a register with an outstanding producer (ADR-0003). | ISA section 1.6 | wait counter, s_waitcnt (as an LGPU mechanism) |
| send class | noun | Instructions that issue to another unit and complete asynchronously under the scoreboard interlock: tex, iatom, stex, rtwrite forms. | ISA sections 1.6, 5.3, 5.4 |  |
| dead lane | noun | A lane marked dead by kill. It keeps feeding quad data flow and loses all side effects (ADR-0005). | ISA section 5.1 | discarded lane (for the lane state) |
| helper lane | noun | A fragment lane outside coverage, present for derivatives. Named by the lgpu.helper CSR. | ISA section 4 |  |
| clean fault | noun | A fault that stops the warp, records the address and access kind against the launch, and notifies the driver. Shaders never take traps. | ISA sections 1.7, 6 | trap (for shader-visible handling) |
| Xlgpu | noun | The custom RISC-V extension that carries the shader instruction groups. It occupies the RISC-V custom opcode space. | ISA sections 2, 5, 8 |  |
| inx form | noun | A Zfinx, Zdinx, or Zhinx form: FP values are bit patterns in x-registers. There is no f register file (ADR-0015). | ISA sections 2, 3 | FLEN (retired with ADR-0015) |
| even-odd pair | noun | Two consecutive x-registers holding one 64-bit value, low word in the even register. FP64 values, 64-bit integers, and AMOCAS.D use pairs. | ISA section 3 |  |
| param block | noun | The per-launch block that carries descriptor table bases, tex-slot handles, constant-buffer bases, and stage data at fixed word indices. | ISA section 9 | push constants (for the whole block) |
| tex slot | noun | One deduplicated descriptor reference traced by the compiler. Its param-block word carries the slot handle. At most 32 slots per program. | ISA section 9 |  |
| launch context | noun | The per-warp launch state (stage, workgroup ID, stamp or primitive identity) from which the identity CSRs are derived. | ISA section 3 |  |
| output slot | noun | The per-vertex memory slot a VS writes position and varyings to with ordinary stores (ADR-0004). | ISA sections 5.4, 9 | export slot, EXP |
| SLM | noun | Shared local memory: core-local storage shared by one workgroup, reached through the SLM aperture. Accesses never leave the executing Xe-core. | ISA section 6 | shared memory (unqualified, where SLM is meant) |
| SLM aperture | noun | The fixed architectural address range that maps each core's own SLM. Only the low lgpu.slmsize bytes are valid. | ISA section 6 |  |
| scope | noun | The ordering domain of a fence or atomic: wg (workgroup), gpu (L2, the device coherence point), sys (host and peer visible). | ISA sections 5.5, 7 |  |
| address-determined scope | noun | The atomic rule: scope follows the address. SLM addresses execute in-core, global addresses at L2 (ADR-0002). | ISA section 5.5 | scoped AMO (as an encoding form) |
| CAS retry loop | noun | The compiler sequence built from AMOCAS that implements 64-bit and floating-point RMWs without a standard encoding. | ISA sections 2, 5.5 |  |
| handle | noun | An opaque 32-bit byte offset of a descriptor within its resident table, carried in an x-register. Hardware bounds-checks it (ADR-0013). | ISA section 5.3 | descriptor address, raw address (for a handle) |
| resident descriptor table | noun | One of two driver-managed tables in device memory, image or sampler. Bases and sizes are CS launch state. | ISA section 5.3 |  |
| image descriptor | noun | The 32-byte memory object that describes one image view. Its byte format stands in the HW formats and isa/lgpu_isa.py. | ISA section 5.3; Top HW section 6.2 |  |
| sampler descriptor | noun | The 16-byte memory object that describes one sampler. Image and sampler handles stay separate operands. | ISA section 5.3 | combined texture-object handle |
| iatom group | noun | The image-atomic send group beside tex on custom-1. The atomic applies to the first component of the addressed texel. | ISA section 5.3 |  |
| stex group | noun | The sparse texture and image send group beside tex and iatom. Every form writes the per-lane residency code to x[B+4] on completion. | ISA section 5.3 |  |
| residency code | noun | The per-lane sparse result code beside the texel. Nonzero means resident. Codes from several ops combine by AND. | ISA section 5.3 |  |
| register group base (B) | noun | The x-register group base named by the rd field of a tex, iatom, or stex form. Coordinates and results occupy consecutive registers from B, in place. | ISA section 5.3 |  |
| stamp | noun | One 4x4 fragment block of one primitive. A fragment warp covers two stamps of one primitive. | ISA section 5.4 | tile (for a stamp; tile is the binning unit) |
| quad | noun | Four lanes of one stamp that share derivative computation. Quads never cross the stamp boundary. | ISA section 5.4 |  |
| interp | noun | The interpolated attribute fetch instruction. The INTERP unit computes the value from the stamp plane equations. | ISA section 5.4 |  |
| rtwrite | noun | The render-target write instruction. It delivers per-lane color and live or dead state to the ZS and ROP path. | ISA section 5.4 | export (for rtwrite) |
| collective | noun | A lane data exchange form with an explicit member mask: shfl and redux forms. | ISA section 5.2 |  |
| SFU contract | noun | The published per-op error bounds plus one FL-defined algorithm per SFU op. CL and RTL reproduce the algorithm bit-for-bit (ADR-0012). | ISA section 8; Top SFU_Algorithms |  |
| SPR | noun | The scratchpad register space: 256 registers of 32 bits, 32 banks of 8 slots. The texture unit operand space under the SPR redesign. | ISA section 5.3; record docs/records/LGPU_SPR_RV32_Design.md |  |
| SPR bank | noun | Eight consecutive SPR slots. A window of 3 consecutive banks backs x8 to x31. | ISA section 5.3 |  |
| GPR window | noun | The 3-bank SPR window that backs x8 to x31. The mapped triple is per-lane state in the lgpu.sprmap CSR. | ISA section 5.3 |  |
| slot | noun | One 32-bit SPR position. A form source layout occupies slots in a fixed order; results occupy the destination bank. | Top LGPU_SPR_Slot_Table section 0 |  |
| FE | noun | Vulkan API frontend. Host-resident class C block. | Top Base section 3.1 |  |
| REC | noun | Command buffer recording. Host-resident class C block. | Top Base section 3.1 |  |
| COMP | noun | Shader compilation. Host-resident class C block. | Top Base section 3.1 |  |
| MEM | noun | Memory management, host side, plus the MMU and TLB hardware part. | Top Base section 3.1; Top HW section 2.4 |  |
| WSI | noun | Presentation. Host-resident class C block. | Top Base section 3.1 |  |
| EXEC | noun | Command execution and submission. Chip-level block; the Command Streamer is its hardware form. | Top Base section 3.2; Top HW section 2.1 | CS (unqualified, where EXEC is meant) |
| DMA | noun | Copies, clears, and resolves. Chip-level block; the Copy Engine is its hardware form. | Top Base section 3.2; Top HW section 2.3 |  |
| QRY | noun | Queries and timestamps. Chip-level block. | Top Base section 3.2 |  |
| VF | noun | Vertex fetch and format conversion. Slice geometry block. | Top Base section 3.3 |  |
| SH | noun | Shader execution, qualified by stage: SH-V, SH-F, SH-C. The block that executes warps on Xe-cores. | Top Base sections 3.3, 3.4 |  |
| TG | noun | Tessellation generator. Slice geometry block. | Top Base section 3.3 |  |
| PA | noun | Primitive assembly, clipping, culling, viewport. Slice geometry block. | Top Base section 3.3 |  |
| SETUP | noun | Triangle setup. It produces the setup record that BIN, RAST, and INTERP consume. | Top Base section 3.3 |  |
| BIN | noun | Tile binning. It produces bin entries and bin lists for RAST. | Top Base section 3.3 |  |
| RAST | noun | Rasterizer and coverage. Slice geometry block. | Top Base section 3.3 |  |
| INTERP | noun | Varying interpolation. It owns the stamp plane equations behind the interp instruction. | Top Base section 3.3 |  |
| TEX | noun | Texture sampling. Slice shading block and the sampler unit behind the tex send group. | Top Base section 3.4 |  |
| ZS | noun | Depth and stencil test. Render backend block. | Top Base section 3.4; Top HW section 3.4 |  |
| ROP | noun | Blending, logic ops, color write. Render backend block. | Top Base section 3.4; Top HW section 3.4 |  |
| WB | noun | Tile writeback. Render backend block. | Top Base section 3.4 |  |
| RT | noun | Ray tracing. Slice block; the RTU is its hardware reader of acceleration structures. | Top Base section 3.4; Top HW section 3.3 |  |
| XMX | noun | Matrix engines, auxiliary, with no Lavapipe counterpart. | Top Base section 3.4 |  |
| slice | noun | One replicated geometry, shading, and output partition. NUM_SLICES is a configuration parameter. | Top Base section 2; Top HW section 3 |  |
| tile | noun | The binning and rasterization unit of work. Tile buffers are GPU-space regions; tile SRAM is the physical storage. | Top Base sections 3.3, 4.6; Top HW section 3.5 | stamp (for a tile) |
| setup record | noun | The SETUP output record consumed by BIN, RAST, and INTERP. One hardware-visible format of the HW/SW contract. | Top Base section 4.2; Top HW section 6.3 |  |
| bin entry | noun | One entry of a bin list: the primitives assigned to one tile. | Top Base section 4.3 |  |
| acceleration structure | noun | The Lavapipe BVH: a header plus node arrays. Build and encode are software; the RTU is the only hardware reader. | Top Base section 4.7; Top HW section 6.6 | BVH (unqualified, where the format is meant) |
| command stream | noun | The REC to EXEC packet stream. Command packets are one hardware-visible format. | Top Base section 4.1; Top HW section 6.1 |  |
| ISA | noun | Reference prefix for the ISA spec set, docs/spec/isa/. Example: ISA section 5.1. | docs/spec/REQUIREMENTS.md |  |
| Top | noun | Reference prefix for the top spec set, docs/spec/top/. | docs/spec/REQUIREMENTS.md |  |
| Block | noun | Reference prefix for the block spec set, docs/spec/block/. | docs/spec/REQUIREMENTS.md |  |

## Prohibited terms

Retired-design names. A prohibited term is permitted in spec text
only inside a prohibition statement. It is banned elsewhere.

| Term | Rule |
|---|---|
| LR/SC | No load-linked or store-conditional form exists. AMOs and AMOCAS are the atomic primitives (ADR-0002). Permitted only in prohibition statements. |
| s_waitcnt, wait counter | No wait-counter instruction exists. Latency is scoreboard interlock (ADR-0003). |
| tex.sync | No tex sync instruction exists. Completion is scoreboard interlock at first use (ADR-0003). |
| EXP, export instruction | No VS export instruction exists. VS outputs are stores to the output slot (ADR-0004). |
| SGPR, VGPR | No packed launch register classes exist. IDs are CSRs (ADR-0006). |
| packed f16x2 | No packed-half instruction group exists in Xlgpu (ADR-0011). |
| combined texture-object handle | Image and sampler handles stay separate operands (ADR-0013). |
| raw descriptor address | A tex operand is a handle, never a raw descriptor address (ADR-0013). |
| FLEN | Retired by ADR-0015. There is no f register file and no FLEN. |
| RV64 base | Superseded by ADR-0015. The base is RV32 with inx forms. |
| guard field, predication | Instructions carry no guard field. Selective execution is the exec mask and value selects (ISA section 1.4). |
| independent thread scheduling | Threads of a warp cannot make independent forward progress (ISA section 1.5). |
| wave, wavefront | Not names for the architectural warp. The term is warp (ADR-0010). |
| host pointer (in a shader) | A shader must never see host pointers. Shader addresses are 32-bit GPU addresses (ADR-0015). |

## Audit state

83 terms and 14 prohibited terms are registered.
The used-but-unregistered and registered-but-unused audit is part
of the content-conformance price in the Q11/Q12 audit record.
Block names FE to XMX are registered from the Top Base headings.
Stage names (VS, FS, CS, TES, TCS, GS, MESH, TASK) are the
lgpu.stage enum values of ISA section 4 and are not separate
dictionary terms.
