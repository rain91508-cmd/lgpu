# AMD GPU ISA Architecture — Research Report

## Summary

AMD's GCN/RDNA shader ISA is a **SIMT design with an explicit split between a scalar (per-wavefront) and a vector (per-lane) machine**, and almost every question in this study reduces to that split:

- One **scalar unit** per wavefront executes `s_` instructions on **SGPRs** (106 user SGPRs on RDNA, plus VCC at SGPR 106/107 and 16 trap-temporary TTMPs), owns **all control flow**, and manipulates the 64-bit **EXEC** mask.
- The **vector unit** executes `v_` instructions on **VGPRs** (up to 256 per work-item), one 32-bit value per lane.
- **Divergence is entirely compiler-managed.** There is no hardware reconvergence stack and no reconvergence instruction in any manual read: the compiler saves EXEC into an SGPR with the `s_*_saveexec_b64` family, branches on `s_cbranch_execz/vccz`, and *restores* EXEC (`s_or_b64 exec, saved` / `s_mov_b64 exec, saved`) at the merge point — confirmed both by the ISA manuals' instruction definitions and by LLVM's `SILowerControlFlow.cpp` lowering description.
- **Wave size is a compile/launch property, not a runtime switch:** GCN and CDNA are wave64-only; RDNA supports wave32 natively and wave64 as a mode (kernel descriptor bit `ENABLE_WAVEFRONT_SIZE32` on GFX10–11 per LLVM).
- Memory completion is tracked by **four hardware counters** (VMcnt, VScnt, EXPcnt, LGKMcnt) that the compiler drains explicitly with `s_waitcnt` — there is no implicit scoreboarding visible to software.

Primary sources: AMD's official *RDNA 3.5 Instruction Set Architecture Reference Guide* (23-Jul-2024, 644 pp.) and *RDNA 2 Instruction Set Architecture Reference Guide* (30-Nov-2020, 283 pp.), plus LLVM's *User Guide for AMDGPU Backend* (AMDGPUUsage) and LLVM doxygen for `SILowerControlFlow.cpp` / `SIWholeQuadMode.cpp`. All evidence was gathered via the web index (fetched document text) on 2026-11-28; no live-browser verification was performed, which is appropriate for static PDF manuals but is flagged per-claim below. Generation differences (GCN vs RDNA2 vs RDNA3.5) are flagged inline with ⚠.

---

## Findings

### 1. Register model: SGPRs vs VGPRs

**The two register files.** The RDNA 3.5 manual defines the terms directly (§1.1 Terminology): an **SGPR** is a "32-bit register shared by work-items in each wave"; a **VGPR** is a "32-bit register private to each work-item in a wave". Ch. 2 ("Shader Concepts") states the processor groups "up to 32 or 64 work-items into a wave"; the **scalar ALU** "operates on one value per wave (common to all work-items)" while the **vector ALU** "operates on unique values per work-item", and "Program control flow is handled using scalar ALU instructions. This includes if/else, branches and looping."

**Counts per wavefront** (RDNA 3.5 §3.1 Table 4, §3.3.1.1, §3.3.2.1):

| Resource | Amount |
|---|---|
| VGPRs | `V0–V255` — up to **256**, each 32 bits × (32 or 64) lanes; allocated in blocks of 16 (wave32) or 8 (wave64); a wave may not be created with zero VGPRs |
| SGPRs | `S0–S105` — **106 normal SGPRs** per wave |
| VCC | Physically SGPRs **106 (VCC_LO) and 107 (VCC_HI)** |
| Trap temporaries | **TTMP0–TTMP15** (SGPR encodings 108–123), privileged / trap-handler only |

Scalar operand encoding (§3.3.1.4): 0–105 = SGPR, 106/107 = VCC_LO/HI, 108–123 = TTMP0–15, 124–127 = {NULL, M0, EXEC_LO, EXEC_HI}. 64-bit scalar data requires even-aligned SGPR pairs (§3.3.1.3). ⚠ Generation note: CDNA parts expose **104** SGPRs (ROCm hardware-spec table, secondary source); the 106 figure is RDNA.

**What each unit executes.** SALU instructions operate on whole-wave values — up to two SGPR sources plus literals — and cover arithmetic/logic on uniform values, all branches, EXEC manipulation, and scalar memory (SMEM) address setup. VALU instructions typically take up to three operands drawn from VGPRs, SGPRs, or literals and compute per lane; vector compares and add-with-carry produce a **bit-per-work-item mask into an SGPR (or VCC/EXEC)** — this is the bridge from per-lane data back to scalar control flow. Scalar memory loads (SMEM, Ch. 8) load 1–16 DWORDs from memory into SGPRs through the constant cache with no format conversion, "intended primarily for loading ALU constants and for indirect T#/S# lookup".

**Compiler-visible distinction.** The prefix *is* the unit: `s_` = scalar formats (SOP1/SOP2/SOPK/SOPC/SOPP for SALU, SMEM for scalar loads), `v_` = vector formats (VOP1/VOP2/VOPC/VOP3…), with separate families `buffer_`/`image_`/`global_`/`flat_` (VMEM), `ds_` (LDS), and `exp` (export). A programmer/compiler chooses the unit by choosing the instruction; there is no dynamic dispatch. Uniform values (loop counters, base addresses, descriptors) live in SGPRs; per-thread values live in VGPRs.

### 2. EXEC mask and divergence

**Representation** (RDNA 3.5 §3.2.2): EXEC is a **64-bit mask, one bit per thread**; 1 = execute, 0 = do not execute. It "can be read and written via scalar instructions, and can also be written as a result of a vector-alu compare. EXEC affects: vector-alu, vector-memory, LDS, GDS and export instructions. It does not affect scalar execution or branches." In wave32 only bits 31:0 are used. The summary bit **EXECZ** (EXEC == 0) is a branch condition, letting the compiler skip a block entirely when no lane is active. Dormant lanes treat vector instructions as NOPs (Ch. 2); §3.2.3 additionally documents opportunistic hardware skipping of whole instructions when EXEC==0 (VALU, and VMEM/LDS under counter conditions).

**Manipulation — the saveexec family** (RDNA 2 ISA §12.3 SOP1, opcodes 36–43, 55–57 — exact pseudocode, identical semantics in RDNA 3.5):

```
S_AND_SAVEEXEC_B64:  D.u64 = EXEC;  EXEC = S0.u64 & EXEC;   SCC = (EXEC != 0)
S_OR_SAVEEXEC_B64:   D.u64 = EXEC;  EXEC = S0.u64 | EXEC;   SCC = (EXEC != 0)
S_XOR_SAVEEXEC_B64:  D.u64 = EXEC;  EXEC = S0.u64 ^ EXEC;   SCC = (EXEC != 0)
```
plus `S_ANDN2/ORN2/NAND/NOR/XNOR/ANDN1/ORN1_SAVEEXEC_B64` and the `S_*_WREXEC_B64` variants (destination receives the *result* instead of the old EXEC; "intended to accelerate waterfalling"). The pattern is uniform: **destination SGPR pair ← old EXEC; EXEC ← EXEC op source; SCC ← (new EXEC ≠ 0)**.

**Branches are all scalar** (RDNA 3.5 §5.4, Table 17): `S_BRANCH`, and `S_CBRANCH_<cond>` with conditions **SCC0/SCC1, VCCZ/VCCNZ, EXECZ/EXECNZ** — i.e. `s_cbranch_execz`, `s_cbranch_execnz`, `s_cbranch_vccz`, `s_cbranch_vccnz`, `s_cbranch_scc0/1`. Scalar compares set **SCC**; vector compares (`V_CMP`, §3.4.6) write a per-lane mask to **VCC**, an SGPR pair, or EXEC (not both), and VCCZ is auto-updated on any VCC write. `S_SETPC_B64`/`S_SWAPPC_B64`/`S_GETPC_B64`/`S_CALL_B64` provide computed control transfer.

**Divergence = compiler stack in SGPRs, not hardware.** LLVM's `SILowerControlFlow.cpp` (llvm.org doxygen, file header) states it plainly: "All control flow is handled using predicated instructions and a predicate stack", and gives the canonical lowering:

- `SI_IF vcc` → `sgpr0 = S_AND_SAVEEXEC_B64 vcc` ; `S_CBRANCH_EXECZ label` (skip the then-block if no lane passes)
- `SI_ELSE` → `S_OR_SAVEEXEC_B64` + `S_XOR_B64` to invert the live bits against the saved mask
- `SI_END_CF` → `exec = S_OR_B64 exec, sgpr0` — "Re-enable saved exec mask bits"

**Reconvergence answer: there is no hardware reconvergence instruction and no hardware reconvergence stack in the GCN/RDNA ISA as documented.** At a merge point the compiler simply restores EXEC from the SGPR where a saveexec (or plain `s_mov_b64`) stashed it. Nested divergence = nested SGPR saves, managed entirely by the compiler's register allocator. (This is an absence claim: no reconvergence opcode appears in the RDNA 3.5 Ch. 5/Ch. 16 or RDNA 2 Ch. 12 instruction listings.)

**Whole-quad / whole-wavefront helpers** (RDNA 2 §12.3, opcodes 9/10 and 44/45):

```
S_WQM_B32/B64:       D[i] = (any bit set in S0's quad containing i)   // expand mask to whole quads
S_QUADMASK_B32/B64:  D[i] = (S0[4i+3 : 4i] != 0)                     // reduce: one bit per quad
```
`S_WQM` computes the whole-quad mask; the compiler writes it to EXEC when derivatives or quad-uniform operations need all four lanes live. LLVM `SIWholeQuadMode.cpp` documents the usage: WQM "is required for derivative computations, but interferes with shader side effects (stores and atomics)"; prolog pattern `S_MOV_B64 LiveMask, EXEC; S_WQM_B64 EXEC, EXEC`, with exact blocks bracketed by `S_AND_SAVEEXEC_B64 Tmp, LiveMask … S_MOV_B64 EXEC, Tmp`, and strict whole-wavefront mode via `S_OR_SAVEEXEC_B64 Tmp, -1 … S_MOV_B64 EXEC, Tmp`.

### 3. Wavefront sizes: wave32 vs wave64

RDNA 3.5 §2.1 ("Wave32 and Wave64"): **both sizes are supported for all operations, and "shader programs must be compiled for and run as a particular wave size"** — it is a property of the compiled shader and the wave launch, not something an instruction toggles mid-wave (no wave-size-switch instruction exists in the manuals). Behavioural differences in wave64:

- Each instruction typically **issues twice** (lanes 31–0, then 63–32) for VALU/VMEM; **SALU, SMEM, branch, message and export instructions issue only once** regardless of wave size.
- Both passes use pre-instruction state; the second pass uses the next SGPR for carry in/out, `v_cndmask`, `v_cmp` → VCC_HI, `v_cmpx` → EXEC_HI.
- Upper 32 bits of EXEC/VCC are ignored in wave32; EXECZ/VCCZ reflect the low 32 bits.
- VGPR allocation granularity differs: blocks of 16 (wave32) vs 8 (wave64) (§3.3.2.1).

**Generation split** ⚠: **GCN (GFX6–9 graphics) and CDNA are wave64-only.** RDNA (GFX10+) is natively wave32 with wave64 supported (GPUOpen RDNA Performance Guide: "GCN runs shader threads in groups of 64… RDNA runs… 32"). **How the ISA/ABI exposes it:** on the LLVM/HSA side, the kernel descriptor carries `ENABLE_WAVEFRONT_SIZE32` (Code Object V3 kernel descriptor, bit 458: "GFX10–GFX11: if 0 execute in wavefront size 64 mode; if 1 execute in native wavefront size 32 mode", AMDGPUUsage); RDNA2-era shader binaries self-describe via `s_version … UC_VERSION_W64_BIT` and a `wave_size(64)` header (secondary source). Per-instruction, wave size is implicit — the same encodings serve both modes.

### 4. Graphics: exports, interpolation, pixel shaders

**EXP / export** (RDNA 2 ISA Ch. 11; RDNA 3.5 Ch. 14). "The export instruction copies pixel or vertex shader data from VGPRs into a dedicated output buffer" — position, parameters, colour, depth, primitive data. Exports are **EXEC-masked**: only lanes with EXEC=1 contribute. Each target may be exported **only once**; the last pixel-shader export (or last vertex position export) must set **DONE**.

EXP encoding fields (RDNA 2 §11.1, Table 56 — the classic form):

| Field | Meaning |
|---|---|
| `VM` (1 bit) | Valid Mask: EXEC on this export is the wavefront's valid mask for the colour buffer; **must be sent at least once per pixel shader** (final value used); send data-less via the NULL target to update only the mask |
| `DONE` (1 bit) | Final pixel/position export; **zero for parameters** |
| `COMPR` (1 bit) | Data is 16 bits/component (packed two per VGPR) instead of 32 |
| `TARGET` (6 bits) | **0–7 = MRT0–7, 8 = Z, 9 = Null (no data), 12–16 = Position 0–4, 20 = Primitive data, 32–63 = Param 0–31** |
| `EN` (4 bits) | VSRC enables. COMPR=1: valid values 0x0, 0x3, 0xC, 0xF; [0] enables VSRC0 carrying {R,G}, [2] VSRC1 carrying {B,A}. COMPR=0: bits 0–3 enable VSRC0–3 (X,Y,Z,W or R,G,B,A) |
| `VSRC0–3` | Source VGPRs |

Pixel-shader rules (RDNA 2 §11.2.1 / RDNA 3.5 §14.1): ≥1 export required; last executed export has DONE=1; at least one export with VM=1; the shader itself does 32→16-bit conversion and alpha test; depth/sample-mask data goes on the first export. Vertex shaders (§11.2.2): ≥1 position vector to POS0, last position export DONE=1, parameters to Param targets. Exports are two-phase and tracked by **EXPcnt** — `s_waitcnt expcnt(...)` before overwriting EXEC or source VGPRs (§11.4 / §14.3); STATUS.SKIP_EXPORT=1 makes all exports NOPs.

⚠ **RDNA 3.5 differences:** its Ch. 14 target table adds **20 = NGG Primitive data (connectivity), 21 = dual-source blend Left, 22 = dual-source blend Right** (dual-source exports go back-to-back with EXEC split by even/odd lanes), and in the NGG/mesh flow parameters are passed via memory/LDS rather than Param exports (GS §14.2: position by export, parameter data by memory stores); the extracted RDNA 3.5 Ch. 14 table does **not** list Param 32–63 / Null 9 / a VM bit — treat the classic Param/VM form as GCN–RDNA2-documented and the RDNA3.5 table as the NGG-era form (see "Could not verify").

**Interpolation.** Two generations ⚠:

- *GCN / RDNA2 (VINTRP form, RDNA 2 §10.4.2):* parameters sit in LDS; `V_INTERP_P1_F32: D = P10·S + P0`; `V_INTERP_P2_F32: D = P20·S + D` (accumulates); `V_INTERP_MOV_F32: D = {P10,P20,P0}[S]` with S∈{0,1,2} selecting the coefficient (used for flat/constant reads, e.g. prim_id-style data). Final value = P0 + P10·I + P20·J. Fields: `ATTR` 6 bits (attribute 0–32 per the manual text), `ATTRCHAN` 2 bits (X/Y/Z/W), `VSRC` = VGPR holding I or J. **M0 must be preloaded** with `{1'b0, new_prim_mask[15:1], lds_param_offset[15:0]}` — one mask bit per quad (first quad omitted, always a new primitive) and the byte offset of parameters in LDS. 16-bit variants (`V_INTERP_P1LL_F16`, `V_INTERP_P2_F16`) use the VOP3 format.
- *RDNA 3.5 (Ch. 12.2–12.3):* split into `LDS_PARAM_LOAD` (LDSDIR format; fetches P0/P10/P20 of one attribute into lanes 0,1,2 of each quad; tracked by **EXPcnt**, M0 format as above, CU mode only) followed by `V_INTERP_P10_F32` (tmp = P0 + I·P10) and `V_INTERP_P2_F32` (D = tmp + J·P20) in a dedicated VINTERP format with a built-in waitEXPcnt field; `LDS_DIRECT_LOAD` broadcasts one LDS DWORD to all lanes.

**Pixel-shader specifics.**

- **Kill via EXEC:** the `V_CMPX` family is `V_CMP` with the result written **directly to EXEC** instead of VCC (in wave64's second pass it writes EXEC_HI). Clearing a lane's EXEC bit kills it for all subsequent vector/memory/export work. LLVM lowers a discard/kill to `V_CMPX_LE_F32` (lane killed if operand < 0); a constant kill degenerates to `s_mov_b64 exec, 0` (LLVM backend behaviour, from LLVM sources, not manual text).
- **Derivatives:** no dedicated derivative opcode exists in the manuals; derivatives are computed in VALU from quad-neighbour values (DPP/quad permute) and therefore **require whole-quad mode** — hence the standard PS prolog `s_mov_b64 s[12:13], exec; s_wqm_b64 exec, exec; v_interp_…; s_mov_b64 exec, s[12:13]` seen in compiled RDNA2 shaders, and LLVM's SIWholeQuadMode pass (§2 above).
- **SPI input setup** (RDNA 3.5 §3.5.3.1, §3.5.4.1): SGPRs first receive 0–32 user-data registers, then `{bc_optimize, prim_mask[14:0], lds_offset[15:0]}`, optionally wave id/index and provoking-vertex info. VGPR inputs are enabled by `SPI_PS_INPUT_ENA`/`SPI_PS_INPUT_ADDR` and **pack toward VGPR0** as terms are disabled; full-load order: PERSP_SAMPLE I,J → v0,v1; PERSP_CENTER I,J → v2,v3; PERSP_CENTROID I,J → v4,v5; PERSP_PULL_MODEL I/W,J/W,1/W → v6,v7,v8; LINEAR_SAMPLE I,J → v9,v10; LINEAR_CENTER → v11,v12; LINEAR_CENTROID → v13,v14; LINE_STIPPLE_TEX → v15; POS_X/Y/Z/W_FLOAT → v16–v19; FRONT_FACE → v20; ANCILLARY (render-target array index, sample number, eye id, VRS rates, prim type) → v21; SAMPLE_COVERAGE → v22; POS_FIXED_PT {Y,X} → v23. Only PS waves have LDS pre-initialised with the vertex parameters (§3.5.5), and PS runs only in CU mode (§3.3.4).

### 5. Texture/image, buffer, flat/global instructions

**Descriptors live in SGPRs; addresses/data live in VGPRs** — the recurring pattern for all VMEM families.

**Buffer (MUBUF/MTBUF, RDNA 3.5 Ch. 9).** The buffer resource **V#** is a **128-bit descriptor in 4 consecutive quad-aligned SGPRs** (SRSRC), passed with every instruction: base_address[47:0], stride[61:48], num_records[95:64], dst_sel, format, index_stride, add_tid_enable, OOB_SELECT (§9.6). An all-zero V# is unbound (loads return 0, stores ignored). Families: `BUFFER_LOAD/STORE_{U8,I8,U16,I16,B32,B64,B96,B128}`, `BUFFER_LOAD/STORE_FORMAT_{X,XY,XYZ,XYZW}` (format from V#), `TBUFFER_*` (format in the instruction), `BUFFER_ATOMIC_*` (returns pre-op value iff GLC=1). **Address split (§9.4):** final address = V#.base + **SOFFSET** (an SGPR / M0 / NULL / inline constant — the scalar base offset) + 12-bit instruction offset + (IDXEN ? VGPR index × stride : 0) + (OFFEN ? VGPR offset : 0). So the *uniform* part of addressing is scalar and the *per-lane* part is in VGPRs, exactly as the question frames it. Out-of-bounds loads return 0; OOB stores/atomics are dropped.

**Image (MIMG, RDNA 3.5 Ch. 10).** The image resource **T#** is a **128- or 256-bit descriptor in 8 consecutive SGPRs** (SRSRC; R128 bit selects size); the sampler **S#** is **128 bits in 4 consecutive SGPRs** (SSAMP) defining clamp/wrap, filtering, LOD bias/min/max, anisotropy, depth-compare, border colour (§10.6). Per-lane operands are VGPRs: **VADDR** = first address VGPR (coordinates/derivatives/LOD packed sequentially; NSA=1 allows up to 5 non-sequential address VGPRs via an extra DWORD), **VDATA** = first data/destination VGPR. **DMASK** (4 bits) selects returned/stored components, packed consecutively from VDATA (DMASK=1001 → R in VDATA, A in VDATA+1). Other fields: DIM (1D/2D/3D/cube/array/MSAA), A16/G16/D16 (16-bit address/gradient/data), UNRM (must be 1 for stores/atomics), TFE/LWE append one status VGPR. Families: `IMAGE_SAMPLE*` (suffixes for bias `_B`, LOD `_L`, clamp `_LZ`, compare `_C`, gradients `_G16`…), `IMAGE_GATHER4`, `IMAGE_LOAD{_MIP,_PCK,_PCK_SGN}`, `IMAGE_MSAA_LOAD`, `IMAGE_STORE{_MIP,_PCK}`, `IMAGE_ATOMIC_{SWAP,CMPSWAP,ADD,SUB,SMIN,UMIN,SMAX,UMAX,AND,OR,XOR,INC,DEC}` (pre-op return iff GLC=1), `IMAGE_GET_RESINFO`, `IMAGE_GET_LOD`, `IMAGE_BVH_INTERSECT_RAY` (ray tracing). Encoding concept: MIMG is a 64- or 96-bit format carrying opcode + DMASK + DIM + the SGPR descriptor pointers + VGPR address/data bases — the descriptor is *referenced by SGPR number*, never embedded. Assembler form (RDNA2-era example): `image_sample v[0:3], v[2:4], s[4:11], s[12:15] dmask:0xf`.

**Flat / Global / Scratch (RDNA 3.5 Ch. 11).** FLAT needs **no descriptor**: a per-lane 64-bit VGPR address is aperture-checked and routed to global, LDS, or scratch. Consequently FLAT increments **both** VMcnt/VScnt **and** LGKMcnt, and "the only sensible S_WAITCNT value to use after Flat instructions is zero". GLOBAL is the same minus LDS/private routing (only VMcnt/VScnt; LDS access = MEMVIOL). Address forms (§11.2): GV = `VGPR_u64 + inst_offset`; GVS = `SGPR_u64 + VGPR_u32 + inst_offset`; GT (e.g. `GLOBAL_LOAD_ADDTID_B32`) = `SGPR_u64 + inst_offset + ThreadID×4` with no address VGPR. FLAT transfers 0–4 consecutive DWORDs in VGPRs with no format conversion.

### 6. LDS, barrier, s_waitcnt, cache operations

**LDS** (RDNA 3.5 §3.3.4, Ch. 12): 128 KiB per WGP (two 64 KiB CU-affiliated blocks), 64 banks × 512 × 4 B; work-group allocation 0–64 KiB in 1024-byte blocks, shared by all waves of the work-group. **DS instructions** (64-bit DS format): address = per-lane VGPR byte offset + 16-bit immediate {offset1,offset0}; data in DATA0/DATA1 VGPRs, result to VDST; a GDS bit redirects to global data share. RDNA2 names the same ops `DS_READ_*`/`DS_WRITE_*` ⚠ (renamed `DS_LOAD_*`/`DS_STORE_*` in RDNA 3.5). Families: loads/stores B8–B128 (+ READ2/WRITE2 two-address forms, D16 variants), `DS_{READ,WRITE}_ADD_TID` (address = LDS_BASE + imm + TID×4 + M0, no address VGPR), a full atomic set (`DS_ADD/SUB/INC/DEC/MIN/MAX/AND/OR/XOR/CMPSTORE…` with `_RTN` variants returning the pre-op value), lane ops `DS_PERMUTE_B32`/`DS_BPERMUTE_B32` (32-lane scope — in wave64 the two halves are independent), `DS_SWIZZLE_B32`, and GDS-only `DS_ORDERED_COUNT`, `DS_GWS_*`. Indexed/atomic DS ops are tracked by **LGKMcnt** and stay ordered against other LDS ops from the same wave.

**`s_barrier`** (RDNA 3.5 §5.1, §5.5): "Synchronize waves within a work-group. If not all waves in group have been created yet, waits for entire group before proceeding. Waves that have ended do not prevent barriers from being satisfied. Waves not in a work-group (or work-group size = 1 wave) treat this as S_NOP." Work-groups cap at 1024 work-items (16 wave64 / 32 wave32). Note: `s_barrier` is synchronisation only — it does **not** itself drain the wait counters; ordering of memory traffic around a barrier is the compiler's job via `s_waitcnt` (compiler practice; the manual assigns barrier no counter semantics).

**`s_waitcnt` — the core mechanism** (RDNA 3.5 §3.1, §5.6 Table 18). Four hardware counters count **outstanding instructions (not threads)**:

| Counter | Width | Counts |
|---|---|---|
| **VMcnt** | 6-bit | VMEM loads & samples issued-not-completed (texture/buffer/global/scratch/flat loads, atomics with return) |
| **VScnt** | 6-bit | VMEM stores & atomics without return |
| **EXPcnt** | 3-bit | Exports, GDS, and LDS parameter/direct loads outstanding |
| **LGKMcnt** | 6-bit | LDS indexed ops, GDS/GWS, SMEM scalar loads, messages |

`S_WAITCNT` stalls until each counter is ≤ the encoded value; SIMM16 packs {VMcnt[5:0], LGKMcnt[5:0], 1'b0, EXPcnt[2:0]}. Assembler syntax: `s_waitcnt vmcnt(0) expcnt(0) lgkmcnt(0)`; bare `s_waitcnt 0` waits for everything. Split forms `S_WAITCNT_VMCNT/VSCNT/EXPCNT/LGKMCNT` take the threshold from an SGPR pair (RDNA 2 §12.2). Returns are in-order within a counter class, out-of-order across classes. Two subtleties the manuals stress: (1) **SMEM loads can return fully out of order** and LGKMcnt increments 1 per 1-DWORD fetch but 2 per ≥2-DWORD fetch, so "the only sensible way to use this counter is S_WAITCNT LGKMcnt 0" after SMEM (§8.2); (2) the worked example in §5.6 issues two `global_load_b32`s and waits `VMcnt ≤ 1` before consuming the first result — i.e. the compiler tracks *how many* ops are outstanding, not just zero/non-zero. In LLVM this insertion is the job of the **SIInsertWaitcnts** pass, and the AMDGPU memory model (AMDGPUUsage, memory-model tables) is specified in exactly these terms — e.g. a workgroup-scope acquire is `s_waitcnt vmcnt(0)` + `buffer_inv`, a local acquire is `s_waitcnt lgkmcnt(0)`.

**Cache operations.** RDNA 3.5 documents: `BUFFER_GL0_INV` (invalidate shader L0/texture cache for the wave) and `BUFFER_GL1_INV` (invalidate GL1/L1 for the wave's VMID) in the MUBUF table (§9.1); `S_GL1_INV` and `S_DCACHE_INV` as SMEM opcodes (§8.1) — no operands, completion known only after `s_waitcnt lgkmcnt(0)` (§8.2); `S_ICACHE_INV` (invalidate the WGP's L1 instruction cache, §5.1). ⚠ **`buffer_wbinvl1` is a GCN (Southern Islands) MUBUF opcode** — "write back and invalidate the shader L1" — and was **not found in the RDNA 3.5 manual**; RDNA splits the operation into the separate invalidate ops above plus scope bits (`sc0/sc1`) on memory instructions in the LLVM memory model. `s_dcache_wb` was likewise not verified in any RDNA manual read.

### 7. Special state, IDs, termination, scratch

**Per-wavefront state outside the GPRs** (RDNA 3.5 §3.1 Table 4, §3.4), accessed via `S_GETREG_B32`/`S_SETREG_B32`/`S_SETREG_IMM32_B32` with hardware-register IDs:

- **PC** — 48-bit, DWORD-aligned; readable/writable only through scalar control-flow instructions.
- **EXEC / EXECZ, VCC / VCCZ, SCC** — §2 above; SCC is STATUS bit 0.
- **MODE** (32-bit, writable) — FP_ROUND[3:0], FP_DENORM[7:4], DX10_CLAMP[8], IEEE[9], LOD_CLAMPED[10], TRAP_AFTER_INST[11], EXCP_EN[21:12], FP16_OVFL[23].
- **STATUS** (32-bit, read-only) — PRIV, TRAP_EN, EXPORT_RDY (bit 8), EXECZ (9), VCCZ (10), IN_WG, IN_BARRIER, HALT, VALID, SKIP_EXPORT (18), LDS_PARAM_RDY (25), MUST_EXPORT (27 — PS must export-done before terminating), SCRATCH_EN (29).
- **M0** (32-bit, SALU-writable only) — the multi-purpose implicit operand: MOVREL GPR indexing, LDS param/direct-load address+datatype, GDS base/size (M0[15:0]=size, [31:16]=base on RDNA2), SMEM offset, `S_SENDMSG` payload, mesh-export row.
- **TRAPSTS** (32-bit) — sticky exception bits EXCP[8:0], ILLEGAL_INST, BUFFER_OOB, HOST_TRAP, WAVE_START/WAVE_END; plus **TBA/TMA** (48-bit trap base / trap memory address, per-VMID) and the four wait counters themselves.
- **FLAT_SCRATCH** (48/64-bit scratch base) — read-only to user shaders, writable only in the trap handler.

**Launch state / IDs.** EXEC is initialised to the mask of active threads; EXEC==0 waves are "null waves" that exit immediately (§3.5.1). FLAT_SCRATCH is initialised to the wave's scratch base or 0 (§3.5.2).

- *Compute (HSA/LLVM ABI, AMDGPUUsage "Initial Kernel Execution State"):* SGPRs are packed densely from SGPR0 in a fixed order, each present only if enabled in the kernel descriptor: Private Segment Buffer (4 SGPRs, a V#), Dispatch Ptr (2), Queue Ptr (2), Kernarg Segment Ptr (2), Dispatch Id (2), Flat Scratch Init (2), Private Segment Size (1), preloaded kernargs, then **Work-Group Id X, Y, Z (1 each)**, Work-Group Info (1: {first_wavefront, ordered_append_term, threadgroup_size_in_wavefronts}), Scratch Wavefront Offset (1). This matches the ISA manual's CS SGPR load order (§3.5.3.4: user SGPRs, then TGID X/Y/Z, then the workgroup-info word). VGPRs: **Work-Item Id X always in VGPR0**, Y in VGPR1 if enabled, Z in VGPR2 if enabled — ⚠ except on "Packed work-item IDs" targets (GFX90A/GFX942/GFX950), where all three are packed into VGPR0 as 10-bit fields [9:0]/[19:10]/[29:20].
- *Graphics:* PS SGPR/VGPR setup is in §4 above; GS/HS receive their program address in SGPR0/1 and TGIDs in fast-launch mode (§3.5.3.2–3).

**Termination** (RDNA 3.5 §5.1 Table 12): `S_ENDPGM` — "Terminates the wave. It can appear anywhere in the shader program and can appear multiple times." `S_ENDPGM_SAVED` — "Terminates the wave due to context save. Intended for use only within the trap handler" (i.e. it ends a wave whose state was saved for context switch/preemption, as opposed to a normal completion). Related: `S_TRAP` (saves {trapID, PC} into TTMP0/1, jumps to TBA, PRIV=1), `S_RFE_B64` (return from trap handler), `S_SETKILL` (sets KILL → immediate endpgm; mainly debugging), `S_SETHALT`. Shaders must be padded with 64 DWORDs (256 B) past the end (recommended `S_CODE_END`) because of instruction prefetch (§2.4).

**Scratch (per-thread private memory).** Three views of the same mechanism:
1. *ISA (RDNA 3.5 Ch. 11):* FLAT scratch modes address `FLAT_SCRATCH_BASE + (offset/4)·4·index_stride + (offset%4) + TID·4`, with the swizzle hard-coded and index_stride = 32 (wave32) / 64 (wave64) — i.e. per-lane DWORD-interleaved.
2. *LLVM memory spaces (AMDGPUUsage):* private address → physical mapping is `wavefront-scratch-base + (private-address × wavefront-size × 4) + (lane-id × 4)`.
3. *ABI:* kernels access scratch either via FLAT/SCRATCH instructions against the FLAT_SCRATCH register pair, or via buffer instructions using the **Private Segment Buffer V# (first 4 SGPRs)** plus the per-wavefront **Scratch Wavefront Offset** SGPR; LLVM reserves SGPR0–3 as the scratch V# when stack use is known at instruction selection, and SGPR32/SGPR33 serve as stack/frame pointers in the kernel prolog conventions.

---

## Could not verify / open questions

1. **Hardware reconvergence** — no reconvergence instruction or stack appears in the RDNA 3.5 or RDNA 2 instruction listings; the "compiler restores EXEC" conclusion rests on that absence plus LLVM's `SILowerControlFlow.cpp` documentation. An absence claim cannot be proven from excerpts alone, but two full manuals' tables of contents/instruction chapters were checked.
2. **RDNA 3.5 Param/Null exports and the VM bit** — the extracted RDNA 3.5 Ch. 14 target table lists MRT 0–7, Z=8, Position 12–16, Primitive 20, dual-source 21/22, but not Param 32–63, Null 9, or VM (all present in RDNA 2 §11.1 Table 56). Whether this is an NGG-only presentation in that chapter or a real encoding removal was not resolved from the fetched text; the RDNA2 form is cited as authoritative for GCN–RDNA2.
3. **`buffer_wbinvl1` / `s_dcache_wb` on RDNA** — verified only for GCN/Southern Islands; not found in RDNA 3.5. RDNA equivalents appear to be `BUFFER_GL0_INV`/`BUFFER_GL1_INV`/`S_DCACHE_INV`/`S_GL1_INV` plus `sc0/sc1` scope bits, but a one-to-one mapping is not stated in the manuals.
4. **Derivative instructions** — no dedicated derivative opcode was identified; the "VALU + DPP + WQM" account is supported by LLVM's SIWholeQuadMode documentation and compiled-shader prologs, not by a manual section naming a derivative instruction.
5. **Exact RDNA 3.5 hwreg IDs** for MODE/STATUS/TRAPSTS in the `S_GETREG/S_SETREG` table were garbled in extraction and are therefore not quoted numerically.
6. All sources were read as fetched text via the web index on 2026-11-28 (the RDNA 2 PDF crawl copy is dated 2025-06-20, but it is a static 2020 manual); nothing was verified in a live browser session, and no claim depends on current availability/pricing.

## Sources

- **RDNA 3.5 Instruction Set Architecture: Reference Guide** (AMD, 23-July-2024) — primary source for §§1–7 (register model §3.1/§3.3, EXEC §3.2.2, wave32/64 §2.1, branches §5.4, waitcnt §5.6, buffer Ch. 9, image Ch. 10, flat Ch. 11, LDS Ch. 12, export Ch. 14, launch state §3.5, special registers §3.4): https://gpuopen.com/download/rdna35_instruction_set_architecture.pdf
- **RDNA 2 Instruction Set Architecture: Reference Guide** (AMD, 30-November-2020) — saveexec/WQM/QUADMASK pseudocode §12.3, split waitcnt opcodes §12.2, LDS/interpolation §10.4, EXP encoding §11.1 Table 56 and operations §11.2: https://www.amd.com/content/dam/amd/en/documents/radeon-tech-docs/instruction-set-architectures/rdna2-shader-instruction-set-architecture.pdf
- **LLVM — User Guide for AMDGPU Backend (AMDGPUUsage)** — kernel descriptor incl. `ENABLE_WAVEFRONT_SIZE32`, Initial Kernel Execution State (SGPR/VGPR set-up order tables), Private Segment Buffer / Flat Scratch, memory-model lowering to `s_waitcnt`/`buffer_inv`: https://llvm.org/docs/AMDGPUUsage.html
- **LLVM doxygen — SILowerControlFlow.cpp** — SI_IF/SI_ELSE/SI_END_CF → saveexec lowering, "predicate stack" statement: https://llvm.org/doxygen/SILowerControlFlow_8cpp.html
- **LLVM doxygen — SIWholeQuadMode.cpp** — WQM/WWM prolog patterns and save/restore of EXEC: https://llvm.org/docs/doxygen/SIWholeQuadMode_8cpp.html
- Secondary/context only: GPUOpen RDNA Performance Guide (GCN wave64 vs RDNA wave32 summary) https://gpuopen.com/learn/rdna-performance-guide/ ; ROCm GPU architecture specs (SGPR counts incl. CDNA 104) https://rocm.docs.amd.com/en/docs-6.2.4/reference/gpu-arch-specs.html ; GPUOpen RDNA2 ISA announcement https://gpuopen.com/rdna2-isa-available/
