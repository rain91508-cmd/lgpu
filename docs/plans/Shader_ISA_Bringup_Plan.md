# LGPU Shader ISA Bring-up Plan — Compilation and Execution First

Status: proposed 2026-11-28. Scope: the shader path only, ahead of
the Stage 1 driver/pipeline work in LGPU_Implementation_Plan.md.
Goal: a shader written in C (with Xlgpu builtins) compiles to an
Xlgpu ELF, and that ELF executes with verified-correct results on
two executors — Spike (single-thread semantics oracle) and the FL
warp interpreter (the SIMT semantics definition). This de-risks
the two hardest unknowns — the compiler retarget and the ISA
semantics — before any driver, packet, or rasterizer work, and it
produces the shader binaries and the FL shader core that Stage 1
consumes.

## 0. Scoping decisions (proposed)

- **Front door for bring-up is C + LLVM IR, not SPIR-V/NIR.**
  clang targets riscv64 with an Xlgpu builtins header; cases C
  cannot express are written as hand LLVM IR. The SPIR-V/NIR front
  end is Stage 1 driver work and lands on the *same* intrinsic
  interface defined here, so nothing in this plan is throwaway.
- **No LLVM fork for v0.** Xlgpu instructions are emitted as
  RISC-V `.insn` directives: intrinsics in IR are lowered by a
  small pass/script to inline asm carrying the exact encodings
  from isa/lgpu_isa.py, and the stock assembler produces the ELF.
  A real TableGen target in a patched LLVM is deferred until the
  ISA has survived bring-up (it is a milestone-sized job of its
  own and teaches nothing about the ISA).
- **Spike's role is single-thread only** (the user's framing):
  base-ISA semantics + thread-local Xlgpu ops + identity CSRs.
  Warp collectives are *defined* by the FL interpreter; Spike
  never models a warp.
- Everything runs on whss5; new code lives in this repo
  (sw/compiler/, sw/spike_xlgpu/, model/fl/, tests/shaders/,
  tools/).

## 1. Compilation path (workstream A)

- A1. Toolchain inventory (day 1 checks): does the prebuilt LLVM
  20.1.8 on whss5 include the RISC-V backend and llvm-mc/lld?
  Does the ACT4 environment (/Local/chenpeng/act4-env.sh) already
  provide a RISC-V gcc/clang usable for Spike test programs?
  Record findings in this doc's appendix as they land.
- A2. `sw/compiler/lgpu_builtins.h`: clang builtins/intrinsics for
  every Xlgpu group (divergence/mask, lane exchange, tex sends,
  graphics I/O, sync, SFU), typed per the ISA spec §5/§9 ABI.
- A3. `.insn` lowering: intrinsic → inline-asm `.insn` with
  encodings generated from isa/lgpu_isa.py (one source of truth;
  the generator is a build step, not hand-copied tables).
- A4. Shader binary format v0: a RISC-V ELF (lld, linker script
  in sw/compiler/) with entry symbol, a header section carrying
  stage, register usage, SLM bytes, and the §9 entry-register
  contract; consumed identically by Spike harness, FL, and
  (later) the driver.
- A5. `tools/lgpu_dis.py`: Python disassembler for Xlgpu words
  (base ISA via llvm-objdump; Xlgpu via lgpu_isa.py) — the
  bring-up debugging lens.
- A6. Shader ladder (tests/shaders/), one rung per ISA area:
  (i) SAXPY compute; (ii) divergence + ballot/shfl with
  hand-computed expectations; (iii) global memory + atomics;
  (iv) SLM + bar.wg reduction; (v) tex.* against a populated
  descriptor table; (vi) VS/FS triangle pair against
  harness-fed stamps.

## 2. Execution path 1 — Spike oracle (workstream B)

- B1. Build Spike from /Local/chenpeng/riscv-isa-sim @ 6e188877
  (host build; record missing deps, e.g. dtc, as they surface).
- B2. Validate the oracle before trusting it: run the relevant
  RV64 arch-test suites (the machinery the user already operates
  for the CPU project) against this Spike for the base string
  rv64imafd_zfh_zba_zbb_zbs_zca. Green = the base is a reference.
- B3. `sw/spike_xlgpu/`: a Spike extension (extlib) implementing
  thread-local Xlgpu ops (SFU per the ADR-0012 contract, CSR
  identity reads returning the harness-configured thread's IDs)
  and trapping on warp-collective ops (out of Spike's scope by
  design, §0).
- B4. Shader-runner harness: loads a shader ELF + a memory image,
  sets the §9 entry state (a0 = param block), runs one thread,
  dumps registers/memory for comparison.

## 3. Execution path 2 — FL warp interpreter (workstream C)

- C1. `model/fl/`: a Python interpreter executing whole warps
  (32 lanes) exactly per ISA spec §1 — hardware mask/PC stack,
  setrecon, collectives with explicit member masks, deferred
  kill, scoreboard interlock modeled functionally. Decode is
  driven by isa/lgpu_isa.py.
- C2. Memory via the model-memory abstraction shared with the
  trace harness (tools/trace/); SLM per workgroup; multi-warp
  workgroups with bar.wg; AMOs at their address-determined scopes (ADR-0002).
- C3. tex.* functional sampler: descriptor fetch through the
  ADR-0013 resident tables (handles bounds-checked), point and
  bilinear filtering per the HW descriptor formats; graphics I/O
  stubs (interp from harness-supplied plane equations; rtwrite
  captured as per-stamp records) so the VS/FS ladder rung runs
  without a rasterizer.
- C4. SFU: one Python implementation of the ADR-0012 contract —
  this is the arithmetic definition every other executor diffs
  against (plan S0-5).

## 4. Verification (workstream D)

- D1. Scalar differential: every ladder rung that is
  single-threadable runs on Spike and on FL lane 0; register and
  memory results must be bit-identical (SFU included — both
  implement the ADR-0012 algorithm; any divergence is a bug in
  one of them, by construction of the contract).
- D2. Warp differential: collective/divergence rungs check
  against hand-computed golden vectors in tests/shaders/.
- D3. Stress rung: the Mandelbulb fragment computation recast as
  a compute kernel over a pixel grid; compare against the
  llvmpipe golden PNG with an explicit SFU-tolerance report
  (S0-5: SFU is the enumerated exception vs llvmpipe only).
- D4. Every ISA ambiguity or contradiction found is logged as a
  spec erratum in this doc's appendix and folded back into
  docs/spec/isa/LGPU_Shader_ISA_Spec.md as a ruling or a fix — bring-up is
  the ISA's first real review.

## 5. Milestones (each has an exit test)

- M1 Toolchain smoke: SAXPY in C → Xlgpu ELF → lgpu_dis
  round-trips every Xlgpu word. (A1–A5, ladder i)
- M2 Spike oracle: arch-test base suites green; shader-runner
  executes SAXPY single-thread; results match a Python-computed
  expectation. (B1–B4)
- M3 FL warp core: scalar + divergence + collectives; ladder
  i–ii warp-wide; scalar differential vs Spike green. (C1, D1–D2)
- M4 Memory and sync: ladder iii–iv; multi-warp workgroups;
  a small set of hand-checked memory-model cases. (C2)
- M5 Texture and graphics I/O: ladder v–vi; tex results match a
  Python reference sampler on a known image; interp matches
  plane-equation math. (C3)
- M6 Stress + errata: Mandelbulb compute rung with the
  SFU-tolerance report; errata list folded into the ISA spec.
  (D3–D4)

## 6. Risks and open questions

- LLVM prebuilt may lack the RISC-V backend → fallback order:
  ACT4 toolchain, distro packages, source build (largest).
- Spike's extension API covers instruction decode hooks; if any
  thread-local op cannot be expressed, it moves to the FL-only
  set and Spike traps on it (documented in B3's README).
- `.insn` emission keeps operands in fixed registers for some
  forms; acceptable for bring-up, revisited with the TableGen
  target.
- glslang/SPIR-V is deliberately out of scope here (§0); the
  first GLSL shader arrives with the Stage 1 NIR path.

## Appendix (to be filled during bring-up)

- A1 findings: (toolchain inventory results)
- Spec errata log: (D4 entries)
  - E-S2-1 (2026-11-28, Mesa-sim S2): interp attr semantics clarified
    at encoding pinning. Spec §5.4's "attr = attribute index (imm,
    0–31)" is superseded: the pinned attr (isa/lgpu_isa.py
    enc_interp, custom-1 funct7=0x01) is the flat scalar channel
    index into the FS input coefficient arrays (a0/dadx/dady) exactly
    as llvmpipe's NIR builder indexes its input array (position slot
    excluded): attr = input_slot*4 + component, input_slot = the NIR
    driver_location, range 0–255. Layout: fd in rd [11:7],
    attr[4:0] in [19:15], attr[7:5] in [14:12], mode in [24:20];
    mode bits: 0x01 noperspective, 0x02 flat, 0x04 centroid,
    0x08 at-sample, 0 = perspective-correct default. The perspective
    w plane is launch state, not an interp channel.

  - E-S3-1 (2026-11-28, Mesa-sim S3): tex operand form pinned at
    encoding time. Spec §5.3's (fd, fs1, fs2, xs1, xs2) sketch is
    superseded by the pinned group form (isa/lgpu_isa.py enc_tex,
    custom-1, funct7 = (aux<<5)|0x03): coordinates and results share
    one consecutive f-register group named by the rd field (in
    place), the lod/bias scalar sits at group_base+4, tex.store data
    at group_base+4..+7, and the two handles are x-register operands
    in rs1/rs2. Descriptor byte formats (§6.2 contents) pinned in
    isa/lgpu_isa.py (IMG_DESC_FIELDS/SAMP_DESC_FIELDS): image
    descriptor 32 B with one entry per mip level (level l at
    handle + l*32), sampler descriptor 16 B; format/target/wrap/
    filter bytes carry the gallium pipe enum values. Param-block
    handle area pinned: qwords 0-3 publish the table bases/sizes;
    per-index image/sampler handles at qwords 4+2i / 5+2i.

  - E-S4-1 (2026-11-28, Mesa-sim S4): sync group funct3 assignments
    pinned (isa/lgpu_isa.py enc_syncwarp / enc_barwg / enc_fence).
    Spec section 8 reserved custom-0 funct7=0x01 for syncwarp /
    bar.wg with "funct3 distinguishes" and funct7=0x10-0x12 for
    fence.acq / fence.rel / fence.acqrel with funct3 = scope,
    without fixing the values. Pinned: syncwarp funct3=0 (rs1 =
    member-mask register), bar.wg funct3=1 (no operands); fence
    funct3 = scope (0 = .wg, 1 = .gpu, 2 = .sys), register fields 0.
    Also pinned at S4: the CS param-block buffer area (software
    contract, spec section 9) — qwords [0,32) hold SSBO base VAs by
    binding, qwords [32,48) constant-buffer base VAs by binding
    (isa/lgpu_isa.py PARAM_CS_*).

  - E-S4-2 (2026-11-29, Mesa-sim S4): the setrecon encoding note in
    isa/lgpu_isa.py said "funct3 = 0", which is inconsistent with
    the pinned 13-bit signed byte offset in bits [24:12] — the
    offset's low 3 bits occupy the funct3 position, and
    enc_setrecon allows any even offset (e.g. 84, whose bits [14:12]
    are 100). Decoders match setrecon on funct7 = 0x00 alone (the
    Spike extlib already did; the Mesa interpreter's extra
    funct3 == 0 check faulted legal setrecons and was removed).
    The S1-S3 shaders were unaffected only because their
    reconvergence offsets happened to be multiples of 8. The
    encoding itself is unchanged.

  - E-S5-1 (2026-11-29, Mesa-sim S5): FS position (gl_FragCoord)
    ABI pinned (software contract, spec section 9; pinned in
    isa/lgpu_isa.py as PARAM_FS_POS_QW). gl_FragCoord.x/.y come from
    the pix CSRs (0x8D0/0x8D1) plus 0.5f; the z and w (1/w) plane
    coefficients are published in the FS param block at qword 68
    (byte offset 544) as six consecutive f32 [z_a0, z_dadx, z_dady,
    w_a0, w_dadx, w_dady], in the interp coefficient convention, so
    the position slot is evaluated exactly like llvmpipe's
    lp_bld_interp.c attrib 0 (chan 0/1 = pixoff + 0.5 pos_offset,
    chan 2/3 = linear interp with no perspective divide). Qword 68
    is the first qword past the handle area, which bounds the FS
    handle area at 32 sampler indices (qwords 4..67). The
    translator lowers load_input of the position slot to CSR reads
    plus these two plane evaluations; the position slot is not an
    interp target (see E-S2-1).

  - E-S5-2 (2026-11-29, Mesa-sim S5): SFU funct3/rs2 pinned
    (isa/lgpu_isa.py SFU_FUNCT7 / enc_sfu). Spec section 8 reserved
    custom-0 funct7 0x20-0x26 for the SFU ops in listed order
    (sfu.rcp 0x20, sfu.rsqrt 0x21, sfu.sqrt.approx 0x22, sfu.sin
    0x23, sfu.cos 0x24, sfu.exp2 0x25, sfu.log2 0x26) as "f-reg
    R-type" without fixing funct3/rs2. Pinned: funct3 = 0, rs2 = 0,
    rd = destination f-register, rs1 = source f-register. The
    ADR-0012 algorithms (one per op, FL-defined, CL/RTL
    bit-identical) are specified in docs/spec/top/SFU_Algorithms.md and
    implemented in tools/sfu_ref.py.

  - E-M5-1 (2026-11-29, block-validation M5): `trace` pinned
    (isa/lgpu_isa.py TRACE_FUNCT7 / enc_trace). Spec section 8
    reserved custom-1 funct7 = 0x7F for the RTU send without
    fixing the operand layout. Pinned: funct3 = 0 (trace.query);
    rd = the f-register group base B (B <= 24) of an in-place
    group -- at issue f[B..B+7] = origin.xyz, direction.xyz,
    tmin, tmax; on completion f[B..B+7] = the committed hit
    record (hit word with type in bits [1:0] and front-face at
    bit 8, t, barycentrics.xy, primitive id, geometry id,
    instance custom index, instance node offset within the TLAS);
    rs1 = the x-register holding the TLAS handle (device
    address, ADR-0013 discipline); rs2 = the x-register holding
    the packed query word (ray flags in bits [15:0] with the
    SPIR-V RayFlags mask values, cull mask in bits [23:16]).
    Completion is asynchronous under the section 1.6 scoreboard
    interlock, tex-class (the M3/G7 discipline). The remaining
    committed getters (instance id, ObjectToWorld /
    WorldToObject, object-space ray) are ordinary loads from
    TLAS handle + instance node offset + the node's field
    offsets. One trace.query runs one query to completion; the
    emitted subset is the opaque path (the query's flags carry
    Opaque, so every accepted hit commits in the RTU) --
    candidate (non-committed) intersection flows decline at
    translation, as they have no one-shot send form.
    Correction (2026-11-30, M5): the TRACE_RAY_FLAG_* values
    first pinned in isa/lgpu_isa.py assigned
    SkipClosestHitShader's bit (0x008) to SkipTriangles,
    shifting CullBackFacing / CullFrontFacing / CullOpaque /
    CullNoOpaque / SkipTriangles / SkipAABBs one bit each.
    The pinned values are the SPIR-V RayFlags masks (spirv.h
    SpvRayFlags*Mask): Opaque 0x001, NoOpaque 0x002,
    TerminateOnFirstHit 0x004, SkipClosestHitShader 0x008,
    CullBackFacing 0x010, CullFrontFacing 0x020, CullOpaque
    0x040, CullNoOpaque 0x080, SkipTriangles 0x100, SkipAABBs
    0x200. Corrected in isa/lgpu_isa.py, the generated
    lgpu_enc.h copies, and both traversal copies (block
    lgpu_trav.c, fork lp_lgpu_trav.c). Only the directed RT
    checker's cull-flag ray exposed the defect; rtquery's two
    flag words (0x1, 0x5) were unaffected.

  - E-M5-2 (2026-11-29, block-validation M5): FS SSBO bases
    pinned (isa/lgpu_isa.py PARAM_FS_SSBO_BASE_QW). The FS param
    map (spec section 9) left qwords 52..67 reserved (published
    as zero); FS load_ssbo / store_ssbo had no base area (the CS
    map carries its own at qwords [0,32)). Pinned: qwords
    52..67 carry the base VAs of the 16 FS SSBO bindings, the FS
    counterpart of the CS map. First consumer: rtquery's FS,
    which fetches hit-triangle vertices from an SSBO.

  - E-M5-3 (2026-11-30, block-validation M5): ballot / vote /
    activemask and shfl encodings pinned (isa/lgpu_isa.py
    MASK_FUNCT7 / enc_ballot / enc_vote / enc_activemask,
    SHFL_*_FUNCT7 / enc_shfl_*). The LBVH build kernels are the
    first consumers of the subgroup collectives, so the spec
    section 8 reservations are pinned now. Mask group: custom-0,
    funct7 = 0x02, R-type with rs2 = 0; funct3 0 = activemask,
    1 = ballot, 2/3/4 = vote.all/any/uni; rs1 is the predicate
    register, rd the result. Shfl group: funct7 0x05 = shfl.idx,
    0x06 = shfl.up/down (funct3 bit 0 = down), 0x07 = shfl.bfly;
    funct3 bit 1 selects the f-register class; rs1 = value,
    rs2 = the source selector (absolute lane id for idx, delta
    for up/down, xor mask for bfly), rd = destination in the
    same class. Two deliberate simplifications against the
    section 5 signatures, recorded here: the pinned forms carry
    NO explicit member-mask operand (the XW format's rs3 field
    is deferred) -- participants are the current execution mask,
    which is exactly the semantics of the source-language
    subgroup ops the translator lowers; and the up/down segment
    width is the full warp (32), the only width the M5 kernels
    use. A source lane's register value is readable whether or
    not the source lane participates (the deferred-kill
    data-flow rule).
