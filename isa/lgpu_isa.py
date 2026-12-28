"""Shared Xlgpu shader ISA definition for LGPU (LAVA-GPU).

This module is the machine-readable companion to LGPU_Shader_ISA_Spec.md
(in this directory) and the ONE source of truth shared by the FL model,
the compiler retarget, and the RTL decoder: CSR addresses, instruction
group membership, and descriptor constants live here and nowhere else.
If this file and the spec disagree, that is a bug in one of them — fix
both together.

Base ISA: rv32imac_zicsr_zba_zbb_zbs_zacas_zfinx_zdinx_zhinx_zhinxmin_xlgpu
(RV32GC + Zicsr + Zba/Zbb/Zbs + Zacas + the Zfinx family + the Xlgpu
custom extension; Landing 1 pivot, ruled 2026-12-08: FP lives in the
integer registers — Zfinx/Zdinx/Zhinx/Zhinxmin replace F/D/Zfh, so
there is no separate FP register file; ADR-0011's FP16/FP64 support
carries over through the *inx forms, no packed forms. The march
string is spelled out rather than "rv32gc_..." because the G
shorthand drags in the separate-file F/D extensions the Zfinx family
replaces. Explicitly not RVV — SIMT lanes are the vector model.)

Skeleton only: definitions, no execution logic.
"""

# ---------------------------------------------------------------------------
# Architectural constants
# ---------------------------------------------------------------------------

MARCH = "rv32imac_zicsr_zba_zbb_zbs_zacas_zfinx_zdinx_zhinx_zhinxmin_xlgpu"

# ADR-0010: the architectural warp is 32 threads. The physical SIMD width
# is an implementation choice (model/common/params.py: PHYS_SIMD_WIDTH);
# a warp may execute over multiple cycles.
WARP_WIDTH = 32

# Mask-stack depth equals the warp width; overflow is provably
# unreachable for two-way divergence (ADR-0009) and faults the warp
# defensively.
MASK_STACK_DEPTH = WARP_WIDTH

# Descriptor formats (HW doc section 6). Descriptors are referenced by
# handle into the resident descriptor tables (ADR-0013), never by raw
# address from shader code.
IMAGE_DESC_BYTES = 32
SAMPLER_DESC_BYTES = 16

# SLM aperture (spec section 6): core-local shared memory is mapped at
# SLM_APERTURE_BASE + [0, lgpu.slmsize) in the 32-bit GPU address
# space. Accesses never leave the core.
SLM_APERTURE_BASE = 0xFFFE_0000

# ---------------------------------------------------------------------------
# CSR map (spec section 4)
#
# Custom CSRs, accessed with standard Zicsr instructions. All Xlgpu CSRs
# are read-only in v1; a write raises illegal-instruction. A read returns
# the executing lane's value for per-lane CSRs and the same value in
# every lane for uniform CSRs.
# ---------------------------------------------------------------------------

# Identity — per-lane, read-only.
CSR_IDENTITY_PER_LANE = {
    0x8C0: "lgpu.laneid",   # lane index within the warp, 0-31
    0x8C1: "lgpu.tid.x",    # thread ID within the workgroup (CS)
    0x8C2: "lgpu.tid.y",
    0x8C3: "lgpu.tid.z",
    0x8CD: "lgpu.warpid",   # warp ID within the workgroup
}

# Identity — uniform, read-only.
CSR_IDENTITY_UNIFORM = {
    0x8C4: "lgpu.wgid.x",      # workgroup ID within the grid (CS)
    0x8C5: "lgpu.wgid.y",
    0x8C6: "lgpu.wgid.z",
    0x8C7: "lgpu.wgsize.x",    # workgroup dimensions in threads
    0x8C8: "lgpu.wgsize.y",
    0x8C9: "lgpu.wgsize.z",
    0x8CA: "lgpu.gridsize.x",  # grid dimensions in workgroups
    0x8CB: "lgpu.gridsize.y",
    0x8CC: "lgpu.gridsize.z",
    0x8CE: "lgpu.coreid",      # Xe-core ID within the chip
    0x8CF: "lgpu.sliceid",     # slice ID
}

# Graphics — per-lane, read-only, stage-dependent.
CSR_GRAPHICS = {
    0x8D0: "lgpu.pix.x",       # FS: pixel x within the render target
    0x8D1: "lgpu.pix.y",       # FS: pixel y within the render target
    0x8D2: "lgpu.primid",      # FS: primitive ID of the stamp's primitive
    0x8D3: "lgpu.sampleid",    # FS: sample index (MSAA); 0 when MSAA off
    0x8D4: "lgpu.facing",      # FS: 1 = front-facing, 0 = back-facing
    0x8D5: "lgpu.helper",      # FS: 1 = helper invocation
    0x8D6: "lgpu.vertexid",    # VS: vertex ID
    0x8D7: "lgpu.instanceid",  # VS: instance ID
    0x8D8: "lgpu.baseinstance",  # VS: first instance of the draw
    0x8D9: "lgpu.viewindex",     # VS/FS: multiview view index
    0x8DB: "lgpu.samplemaskin",  # FS: sample mask in (per-pixel coverage bitmask)
    0x8DE: "lgpu.drawid",        # VS: draw ID within the multi-draw (gl_DrawID)
    0x8DF: "lgpu.firstvertex",   # VS: first vertex of the draw (gl_FirstVertex / DrawParameters base vertex; capability tranche DGC check_draw_params)
    0x8E3: "lgpu.tesscoord.x",   # TES: domain-point u coordinate, f32 bits (stage execution landing 1)
    0x8E4: "lgpu.tesscoord.y",   # TES: domain-point v coordinate, f32 bits
    0x8E5: "lgpu.tesscoord.z",   # TES: barycentric w = 1-u-v for triangle domains, else 0, f32 bits
    0x8E6: "lgpu.patchverticesin",  # TES/TCS: input patch vertex count (gl_PatchVerticesIn)
}

# Configuration — uniform, read-only.
CSR_CONFIG = {
    0x8E0: "lgpu.warpwidth",  # 32; exposed, not hidden (PTX WARP_SZ precedent)
    0x8E1: "lgpu.stage",      # stage enum: 0 VS, 1 FS, 2 CS, 3 TES, 4 TCS, 5 GS, 6 MESH, 7 TASK
    0x8E2: "lgpu.slmsize",    # SLM bytes available to this workgroup
}

# Mutable architectural state — per-lane. Read-only through Zicsr
# like every other Xlgpu CSR (any writing CSR form is illegal);
# the state changes only through its own instruction (Landing 3:
# the SPR window mapping changes only through spr.map).
CSR_STATE = {
    0x8DA: "lgpu.sprmap",     # SPR window base bank (0..29); reset 0
}

# Dynamic counters — uniform at any instant, read-only.  The
# value changes over time, so two reads need not agree.  The
# shader clock is the host monotonic clock in nanoseconds (the
# quantity the native JIT's get_time_hook returns), read as two
# 32-bit halves; a reader that needs a 64-bit value reads lo
# first, then hi (xlate-smalls).
CSR_DYNAMIC = {
    0x8DC: "lgpu.clock.lo",  # shader clock, low word
    0x8DD: "lgpu.clock.hi",  # shader clock, high word
}

# All Xlgpu CSRs, address -> name.
CSRS = {}
for _group in (CSR_IDENTITY_PER_LANE, CSR_IDENTITY_UNIFORM,
               CSR_GRAPHICS, CSR_CONFIG, CSR_STATE, CSR_DYNAMIC):
    CSRS.update(_group)
del _group

# Shader stage enum (lgpu.stage). TES/TCS/GS/MESH/TASK pinned by
# stage execution landing 1 (2026-12-26, diag-stages.md section 1):
# TES executes on the sim from that landing; the other four values
# are pinned now so each later landing only adds execution, never
# renumbers. A stage value names the launch's stage; it does not by
# itself claim the stage executes on the sim.
STAGE_VS = 0
STAGE_FS = 1
STAGE_CS = 2
STAGE_TES = 3
STAGE_TCS = 4
STAGE_GS = 5
STAGE_MESH = 6
STAGE_TASK = 7

# ---------------------------------------------------------------------------
# Xlgpu instruction groups (spec section 5)
#
# Mnemonic lists only — encodings live in spec section 8 and are pinned
# down when the FL decoder lands. Unless stated otherwise, an
# instruction's participants are the lanes in (current exec mask AND
# member mask argument); all collectives take an explicit member mask
# (adopted from the NVIDIA SIMT/PTX study).
# ---------------------------------------------------------------------------

# 5.1 Divergence and mask control. The mask/PC stack is hardware-managed
# and invisible from a single thread (ADR-0007/ADR-0008/9 rulings).
DIVERGENCE_MASK = [
    "setrecon",    # reconvergence marker before a divergent branch (SSY-style)
    "syncwarp",    # explicit convergence + ordering over a member mask
    "activemask",  # rd = current execution mask
    "ballot",      # rd = mask of participants whose predicate is true
    "vote.all",    # uniform AND of predicate across participants
    "vote.any",    # uniform OR of predicate across participants
    "vote.uni",    # uniform all-equal of predicate across participants
    "kill",        # discard (FS): deferred kill — dead lanes lose side
                   # effects but keep feeding quad data flow
]

# 5.2 Lane data exchange (collectives). shfl forms move 32-bit
# x-register values; the "shfl.f.*" forms name the same move of a
# value the shader treats as f32 bits (one register file under
# Zfinx, so the class bit selects no different storage). redux.op:
# op in {add, min, max} x {f32, s32, u32} and {and, or, xor} x {s32};
# FP add reduction order is implementation-defined (documented, as
# in PTX).
LANE_EXCHANGE = [
    "shfl.idx", "shfl.f.idx",
    "shfl.up", "shfl.f.up",
    "shfl.down", "shfl.f.down",
    "shfl.bfly", "shfl.f.bfly",
    "redux.add.f32", "redux.min.f32", "redux.max.f32",
    "redux.add.s32", "redux.min.s32", "redux.max.s32",
    "redux.add.u32", "redux.min.u32", "redux.max.u32",
    "redux.and.s32", "redux.or.s32", "redux.xor.s32",
]

# 5.3 Texture and image access (send class). Operands carry descriptor
# handles (ADR-0013); coordinates/results occupy consecutive
# x-registers from the named base register. Sends issue to the
# sampler unit and complete asynchronously under the hardware
# scoreboard interlock.
TEX_SENDS = [
    "tex.sample",      # filtered sample, implicit LOD from quad derivatives
    "tex.sample.lod",  # filtered sample, explicit per-lane LOD
    "tex.sample.bias", # filtered sample, LOD bias added
    "tex.fetch",       # integer texel fetch, no filtering, no sampler
    "tex.gather",      # gather one component from the 2x2 footprint
    "tex.load",        # storage-image load (no sampler, no filtering)
    "tex.store",       # storage-image store
    "dquery.size",     # descriptor query: image dimensions (Landing 2)
    "dquery.levels",   # descriptor query: mip level count
    "dquery.samples",  # descriptor query: sample count
    "dquery.lodq",     # descriptor query: textureQueryLod (B-LODQ)
    "dquery.size32",   # descriptor query: one full-32-bit dimension
                       # (entrants L3, 2026-12-25)
]

# 5.4 Graphics I/O. No VS export instruction in v1 (ADR-0004): VS outputs
# are ordinary stores to the per-vertex output slot.
GRAPHICS_IO = [
    "interp",   # FS interpolated attribute fetch (INTERP unit, plane equations)
    "rtwrite",  # FS render-target write (send class, to ZS/ROP backends)
    "zwrite",   # FS depth override (gl_FragDepth); forces late-z for the stamp
    "endpgm",   # thread exit
]

# 5.5 Synchronization and ordering. AMOs are base-ISA (A extension) and
# execute at the scope of the address: SLM addresses in-core (.wg),
# global addresses at L2 (.gpu). fence.* scopes: wg / gpu / sys.
SYNC = [
    "bar.wg",          # workgroup barrier + .wg acquire-release fence
    "fence.acq",       # fence.acq.{wg,gpu,sys}
    "fence.rel",       # fence.rel.{wg,gpu,sys}
    "fence.acqrel",    # fence.acqrel.{wg,gpu,sys}
]

# SFU approximations (spec section 8, custom-0). Precision is contractual
# per ADR-0012: PTX .approx error ceilings, one FL-defined algorithm per
# op, CL/RTL bit-identical to FL. Precise forms come from F (fsqrt) or
# library sequences on these seeds.
SFU = [
    "sfu.rcp",
    "sfu.rsqrt",
    "sfu.sqrt.approx",
    "sfu.sin",   # hardware domain [-pi, pi]; compiler reduces outside it
    "sfu.cos",   # hardware domain [-pi, pi]; compiler reduces outside it
    "sfu.exp2",
    "sfu.log2",
]

# All Xlgpu instruction groups, name -> mnemonic list.
INSTRUCTION_GROUPS = {
    "divergence_mask": DIVERGENCE_MASK,
    "lane_exchange": LANE_EXCHANGE,
    "tex_sends": TEX_SENDS,
    "graphics_io": GRAPHICS_IO,
    "sync": SYNC,
    "sfu": SFU,
}

# The Stage 4 RTU's `trace` opcode (custom-1 space) was reserved
# here through the sim phase; it is pinned at block-validation
# milestone M5 (see the trace group in the encoding section below
# and erratum E-M5-1 in docs/plans/Shader_ISA_Bringup_Plan.md).
RESERVED_OPCODES = []

# ---------------------------------------------------------------------------
# Xlgpu instruction encodings (spec section 8)
#
# Section 8 reserves the custom-0 / custom-1 funct space; the bit-level
# assignments below were pinned at Mesa-sim milestone S1 (2026-11-28) for
# the instructions the FL/interpreter path implements first. All other
# section-5 mnemonics remain reserved-but-unencoded until their milestone.
# Encoders here are the single source used by tools/lgpu_asm.py; the C
# interpreter decodes exactly these layouts.
# ---------------------------------------------------------------------------

OP_CUSTOM0 = 0x0B  # standard RISC-V custom-0 major opcode
OP_CUSTOM1 = 0x2B  # standard RISC-V custom-1 major opcode

# setrecon (custom-0): standalone reconvergence marker placed before a
# potentially divergent branch (ADR-0007). The 13-bit signed byte offset
# in bits [24:12] gives the reconvergence point relative to the
# setrecon's own PC; the branch that follows decides divergence.
# funct7 = 0x00, rd field = 0. Bits [24:12] are the imm13 in full:
# its low 3 bits sit in the funct3 position, so decoders match on
# funct7 alone (erratum E-S4-2: an earlier "funct3 = 0" phrase here
# was inconsistent with the 13-bit field; enc_setrecon allows any
# even offset).
SETRECON_FUNCT7 = 0x00

# setrecon.far (custom-0): the wide-reach form of setrecon, adopted
# into the contract 2026-11-29 (spec ADR-0014) after the S5 fractal
# FS showed the 13-bit form cannot span large shaders (~78 KiB of
# .text, reconvergence points up to ~74 KiB from their setrecon).
# Same semantics as setrecon; only the offset field is wider:
# funct7 = 0x04, the 18-bit signed byte offset is split imm[12:0] in
# bits [24:12] and imm[17:13] in bits [11:7] (the rd field position).
# Range -131072..131068, offset a multiple of 4. Encoders choose the
# base form whenever the offset fits it; .far is emitted only when
# the base form cannot reach.
SETRECON_FAR_FUNCT7 = 0x04

# setrecon.break / setrecon.continue (custom-0): escape-point
# companions to setrecon, pinned 2026-12-25 (reconvergence maximal
# landing). A divergent branch inside a loop names, beside its
# merge reconvergence point, the loop exit (break) and the loop
# continue point (continue construct block, else header) its lanes
# may escape to. Lanes arriving at an escape point park there
# until the remaining lanes reconverge at that point; this is what
# a partial loop escape requires -- an arm whose lanes split
# between breaking out and falling through to the merge
# reconverges with the deferred arm at the merge, while the broken
# lanes rejoin only at the exit (continued lanes at the continue
# point, for the next iteration). The translator emits the
# companions for every if inside a loop, even when neither arm
# escapes, so the executor can tell deferred lanes still in the
# loop from a deferred arm outside it. A plain setrecon clears
# any escape points armed for an earlier branch; the companions
# follow it. Same offset layouts as setrecon (13-bit, funct7
# 0x09/0x0A) and setrecon.far (18-bit split, funct7 0x0B/0x0C);
# encoders choose the near form whenever the offset fits.
SETRECON_BREAK_FUNCT7 = 0x09
SETRECON_CONTINUE_FUNCT7 = 0x0A
SETRECON_BREAK_FAR_FUNCT7 = 0x0B
SETRECON_CONTINUE_FAR_FUNCT7 = 0x0C

# setrecon.xfar / .break.xfar / .continue.xfar (custom-0): third
# reach tier, ADR-0014 amendment pinned 2026-12-27. Same split
# 18-bit layout as .far, but the field is a signed WORD offset
# (byte offset >> 2): range -524288..524284, step 4. The .far
# family already requires 4-byte-aligned targets (translator
# fixup, -c codegen, prog[pc/4] fetch), so scaling loses nothing.
# Encoders choose near, then .far, then .xfar; every previously
# encodable program is bit-identical, and old decoders fault
# cleanly on the new funct7 values rather than misdecoding.
SETRECON_XFAR_FUNCT7 = 0x0D
SETRECON_BREAK_XFAR_FUNCT7 = 0x0E
SETRECON_CONTINUE_XFAR_FUNCT7 = 0x0F

# setrecon.wide (custom-0): fourth reach tier, ADR-0014 amendment
# pinned 2026-12-27 (fallback311 RT family). Two words: a
# setrecon.wide.hi word (funct7 0x13) arms the executor's pending-hi
# state with imm18 = offset[35:18] (sign-extended), and the
# immediately following setrecon.wide / .break.wide /
# .continue.wide word (funct7 0x14/0x15/0x16) consumes it with
# imm18 = offset[17:0]; both words use the .far imm split
# (imm[12:0] in bits [24:12], imm[17:13] in bits [11:7]). The
# signed 36-bit byte offset is relative to the consumer word's PC,
# range -(2**35)..2**35-4 step 4. The consumer clears pending-hi;
# pending-hi is 0 at program start and is preserved across warp
# slice suspend/resume. Encoders emit the pair only when no
# single-word tier reaches (the translator's retry path), so every
# previously encodable program is bit-identical; old decoders fault
# cleanly on funct7 0x13..0x16 (previously unallocated in custom-0:
# 0x10..0x12 are fence.acq/rel/acqrel) rather than misdecoding.
SETRECON_WIDE_HI_FUNCT7 = 0x13
SETRECON_WIDE_FUNCT7 = 0x14
SETRECON_BREAK_WIDE_FUNCT7 = 0x15
SETRECON_CONTINUE_WIDE_FUNCT7 = 0x16

# kill / endpgm (custom-0): R-type layout, rs1/rs2/rd = 0.
# funct7 = 0x03, funct3 selects: 0 = kill, 1 = endpgm.
MASKCTL_FUNCT7 = 0x03
KILL_FUNCT3 = 0
ENDPGM_FUNCT3 = 1

# rtwrite / zwrite / fbfetch / stwrite / smaskwrite (custom-1, send
# class): funct7 = 0x02, funct3 selects: 0 = rtwrite, 1 = zwrite,
# 2 = fbfetch, 3 = stwrite, 4 = smaskwrite. For rtwrite,
# rs1 names the x-register holding the render-target index and the
# rd-position field [11:7] names the first of four consecutive
# x-registers (r, g, b, a). For zwrite the rd-position field names the
# single x-register holding depth; rs1 = 0. fbfetch (gates item 5,
# ruled 2026-12-14: the dedicated framebuffer-fetch path -- the
# texture unit never sees the framebuffer) reads the fragment's own
# texel of a subpass input attachment: rs1 names the x-register
# holding the attachment selector (the fetch-entry handle the launch
# published for the shader's subpass slot), rs2 names the x-register
# holding the sample index (multisample attachments; 0 otherwise),
# and the rd-position field names the first of four consecutive
# texel. The shader supplies no
# coordinates: the executor takes the fragment position from its own
# launch state. In the block model the request goes to the render
# backend, which reads the slice's Tile SRAM at the fragment's
# tile-relative position; in the functional sim the same request is
# serviced from the draw's render-target state against the
# memory-resident surface.
# stwrite (xlate B-OUT tail, 2026-12-20): the shader-written stencil
# reference (gl_FragStencilRef / VK_EXT_shader_stencil_export). The
# layout is zwrite's: the rd-position field names the single
# x-register holding the stencil value (its low 8 bits are the
# reference; the executor records value & 0xFF, the S8 max mask the
# native path ANDs with); rs1 = 0. The interpreter records the value
# per lane and the FS shim's late stencil test consumes it as the
# reference for BOTH faces in place of the launch's state refs,
# exactly as the native backend substitutes the shader value for
# both stencil_refs (lp_state_fs.c).
# smaskwrite (xlate B-OUT tail, 2026-12-20): one word of the
# shader-written sample mask (gl_SampleMask[]). rs1 names the
# x-register holding the sample-mask word index and the rd-position
# field names the single x-register holding the mask word (rtwrite's
# field usage: index in rs1, value at rd). The interpreter records
# the word per lane; the FS shim ANDs each recorded word into the
# fragment's commit coverage for its samples, the output-side
# mirror of the sample-mask-in launch state. A word index at or
# beyond the model's word count ((LP_MAX_SAMPLES + 31) / 32 = 1
# word at the pinned 8 samples) faults, as an out-of-range rtwrite
# target does.
GFXIO_FUNCT7 = 0x02
RTWRITE_FUNCT3 = 0
ZWRITE_FUNCT3 = 1
FBFETCH_FUNCT3 = 2
STWRITE_FUNCT3 = 3
SMASKWRITE_FUNCT3 = 4


def enc_setrecon(offset):
    """setrecon offset: offset is a signed byte offset, -4096..4094, even."""
    if offset % 2 or not -4096 <= offset <= 4094:
        raise ValueError("setrecon offset out of range: %r" % (offset,))
    imm13 = offset & 0x1FFF
    return ((SETRECON_FUNCT7 << 25) | (imm13 << 12) | (0 << 7) | OP_CUSTOM0)


def enc_setrecon_far(offset):
    """setrecon.far offset: signed byte offset, -131072..131068,
    a multiple of 4 (see the layout comment at SETRECON_FAR_FUNCT7)."""
    if offset % 4 or not -131072 <= offset <= 131068:
        raise ValueError("setrecon.far offset out of range: %r" % (offset,))
    imm18 = offset & 0x3FFFF
    return ((SETRECON_FAR_FUNCT7 << 25) | ((imm18 & 0x1FFF) << 12)
            | (((imm18 >> 13) & 0x1F) << 7) | OP_CUSTOM0)


def enc_setrecon_xfar(offset):
    """setrecon.xfar offset: signed byte offset, -524288..524284,
    a multiple of 4; stored scaled by 4 (word offset)."""
    if offset % 4 or not -524288 <= offset <= 524284:
        raise ValueError("setrecon.xfar offset out of range: %r" % (offset,))
    imm18 = (offset >> 2) & 0x3FFFF
    return ((SETRECON_XFAR_FUNCT7 << 25) | ((imm18 & 0x1FFF) << 12)
            | (((imm18 >> 13) & 0x1F) << 7) | OP_CUSTOM0)


def enc_setrecon_wide(offset, kind="merge"):
    """setrecon.wide pair: signed byte offset relative to the
    consumer (second) word's PC, -(2**35)..2**35-4, multiple of 4.
    kind is "merge", "break" or "continue". Returns (hi_word,
    consumer_word); the pair must be emitted adjacently."""
    if offset % 4 or not -(2**35) <= offset <= 2**35 - 4:
        raise ValueError("setrecon.wide offset out of range: %r" % (offset,))
    f7 = {"merge": SETRECON_WIDE_FUNCT7,
          "break": SETRECON_BREAK_WIDE_FUNCT7,
          "continue": SETRECON_CONTINUE_WIDE_FUNCT7}[kind]
    hi = (offset >> 18) & 0x3FFFF
    lo = offset & 0x3FFFF
    return ((SETRECON_WIDE_HI_FUNCT7 << 25) | ((hi & 0x1FFF) << 12)
            | (((hi >> 13) & 0x1F) << 7) | OP_CUSTOM0,
            (f7 << 25) | ((lo & 0x1FFF) << 12)
            | (((lo >> 13) & 0x1F) << 7) | OP_CUSTOM0)


def decode_setrecon(word):
    """Decode a setrecon / setrecon.far word. Returns a dict with
    mnemonic and the signed byte offset, or None if the word is not
    a setrecon form (custom-0 with funct7 0x00/0x04 merge,
    0x09/0x0B/0x0E break, 0x0A/0x0C/0x0F continue). The wide
    pair decodes per word: setrecon.wide.hi returns offset_hi
    (sign-extended imm18) and a wide consumer returns offset_lo
    (unsigned imm18); the full offset is (offset_hi << 18) |
    offset_lo, relative to the consumer word's PC."""
    if (word & 0x7F) != OP_CUSTOM0:
        return None
    funct7 = (word >> 25) & 0x7F
    if funct7 == SETRECON_FUNCT7:
        off = (word >> 12) & 0x1FFF
        if off >= 0x1000:
            off -= 0x2000
        return {"mnemonic": "setrecon", "funct7": funct7, "offset": off}
    if funct7 == SETRECON_FAR_FUNCT7:
        off = (((word >> 12) & 0x1FFF) | (((word >> 7) & 0x1F) << 13))
        if off >= 0x20000:
            off -= 0x40000
        return {"mnemonic": "setrecon.far", "funct7": funct7,
                "offset": off}
    if funct7 in (SETRECON_BREAK_FUNCT7, SETRECON_CONTINUE_FUNCT7):
        off = (word >> 12) & 0x1FFF
        if off >= 0x1000:
            off -= 0x2000
        return {"mnemonic": "setrecon.break"
                if funct7 == SETRECON_BREAK_FUNCT7
                else "setrecon.continue",
                "funct7": funct7, "offset": off}
    if funct7 in (SETRECON_XFAR_FUNCT7, SETRECON_BREAK_XFAR_FUNCT7,
                  SETRECON_CONTINUE_XFAR_FUNCT7):
        off = (((word >> 12) & 0x1FFF) | (((word >> 7) & 0x1F) << 13))
        if off >= 0x20000:
            off -= 0x40000
        return {"mnemonic": {SETRECON_XFAR_FUNCT7: "setrecon.xfar",
                             SETRECON_BREAK_XFAR_FUNCT7:
                                 "setrecon.break.xfar",
                             SETRECON_CONTINUE_XFAR_FUNCT7:
                                 "setrecon.continue.xfar"}[funct7],
                "funct7": funct7, "offset": off << 2}
    if funct7 == SETRECON_WIDE_HI_FUNCT7:
        off = (((word >> 12) & 0x1FFF) | (((word >> 7) & 0x1F) << 13))
        if off >= 0x20000:
            off -= 0x40000
        return {"mnemonic": "setrecon.wide.hi", "funct7": funct7,
                "offset_hi": off}
    if funct7 in (SETRECON_WIDE_FUNCT7, SETRECON_BREAK_WIDE_FUNCT7,
                  SETRECON_CONTINUE_WIDE_FUNCT7):
        off = (((word >> 12) & 0x1FFF) | (((word >> 7) & 0x1F) << 13))
        return {"mnemonic": {SETRECON_WIDE_FUNCT7: "setrecon.wide",
                             SETRECON_BREAK_WIDE_FUNCT7:
                                 "setrecon.break.wide",
                             SETRECON_CONTINUE_WIDE_FUNCT7:
                                 "setrecon.continue.wide"}[funct7],
                "funct7": funct7, "offset_lo": off}
    if funct7 in (SETRECON_BREAK_FAR_FUNCT7,
                  SETRECON_CONTINUE_FAR_FUNCT7):
        off = (((word >> 12) & 0x1FFF) | (((word >> 7) & 0x1F) << 13))
        if off >= 0x20000:
            off -= 0x40000
        return {"mnemonic": "setrecon.break.far"
                if funct7 == SETRECON_BREAK_FAR_FUNCT7
                else "setrecon.continue.far",
                "funct7": funct7, "offset": off}
    return None


def enc_kill():
    return (MASKCTL_FUNCT7 << 25) | (KILL_FUNCT3 << 12) | OP_CUSTOM0


def enc_endpgm():
    return (MASKCTL_FUNCT7 << 25) | (ENDPGM_FUNCT3 << 12) | OP_CUSTOM0


def enc_rtwrite(rs1, fbase):
    if not 0 <= rs1 <= 31 or not 0 <= fbase <= 31:
        raise ValueError("rtwrite operands out of range")
    return ((GFXIO_FUNCT7 << 25) | (rs1 << 15) | (RTWRITE_FUNCT3 << 12)
            | (fbase << 7) | OP_CUSTOM1)


def enc_zwrite(fbase):
    if not 0 <= fbase <= 31:
        raise ValueError("zwrite operand out of range")
    return ((GFXIO_FUNCT7 << 25) | (ZWRITE_FUNCT3 << 12)
            | (fbase << 7) | OP_CUSTOM1)


def enc_fbfetch(rs1, rs2, fbase):
    if not 0 <= rs1 <= 31 or not 0 <= rs2 <= 31 or not 0 <= fbase <= 31:
        raise ValueError("fbfetch operands out of range")
    return ((GFXIO_FUNCT7 << 25) | (rs2 << 20) | (rs1 << 15)
            | (FBFETCH_FUNCT3 << 12) | (fbase << 7) | OP_CUSTOM1)


def enc_stwrite(fbase):
    if not 0 <= fbase <= 31:
        raise ValueError("stwrite operand out of range")
    return ((GFXIO_FUNCT7 << 25) | (STWRITE_FUNCT3 << 12)
            | (fbase << 7) | OP_CUSTOM1)


def enc_smaskwrite(rs1, fbase):
    if not 0 <= rs1 <= 31 or not 0 <= fbase <= 31:
        raise ValueError("smaskwrite operands out of range")
    return ((GFXIO_FUNCT7 << 25) | (rs1 << 15) | (SMASKWRITE_FUNCT3 << 12)
            | (fbase << 7) | OP_CUSTOM1)


# interp (custom-1, send class): funct7 = 0x01 (spec section 8 reserves
# custom-1 funct7=0x01 for interp, "mode in imm"). Pinned at Mesa-sim
# milestone S2 (2026-11-28). XS-style layout, all non-opcode fields are
# immediates except the destination:
#   [11:7]   rd   = destination x-register (f32 bit pattern)
#   [19:15]  attr[4:0]
#   [14:12]  attr[7:5]  (the funct3 field is immediate payload here;
#                        interp is the only funct7=0x01 op, so no
#                        funct3 selector is needed)
#   [24:20]  mode (5 bits, bit flags below)
# attr is the FLAT SCALAR CHANNEL index into the FS input coefficient
# arrays (a0 / dadx / dady) exactly as llvmpipe's NIR builder indexes
# them (params.inputs): attr = input_slot * 4 + component, where
# input_slot is the NIR driver_location of the shader input. The
# position slot (coefficient slot 0) is NOT an interp target and is
# excluded from this indexing; the perspective w plane is launch
# state, not a channel. Range 0..255 (64 input slots x 4 components).
# This pinning supersedes spec section 5.4's pre-pinning wording
# "attribute index (imm, 0-31)"; see the D4 erratum E-S2-1 in
# docs/plans/Shader_ISA_Bringup_Plan.md.
INTERP_FUNCT7 = 0x01

# interp mode bits (spec section 5.4). mode = 0 is the default:
# perspective-correct (smooth) interpolation at the pixel center.
INTERP_MODE_NOPERSPECTIVE = 0x01  # linear (no perspective divide)
INTERP_MODE_FLAT = 0x02           # provoking-vertex value (a0) broadcast
INTERP_MODE_CENTROID = 0x04       # evaluate at the centroid
INTERP_MODE_AT_SAMPLE = 0x08      # evaluate at the named sample
# Mode bit 4 (xlate B-INTERPIDX, 2026-12-20): the evaluation point
# is carried in staging registers, not taken from launch state --
# the documented-convention carriage for the two interpolation
# intrinsics whose operand the interp word has no field for
# (interp_deref_at_sample / interp_deref_at_offset), in the style
# of fbfetch's t2 sample index above. With AT_SAMPLE also set, the
# sample index rides t2 (x7) -- the same register fbfetch's rs2
# field names -- and the executor evaluates at that sample's
# position in the launch-published sample-position table. With
# neither AT_SAMPLE nor CENTROID set, the offset pair rides
# t4/t5 (x29/x30) as f32 bit patterns (the shfl.idx operand
# staging, under the interp t6 result): the executor evaluates at
# the base point plus the launch's center displacement (0.5 at
# coverage > 1, else 0 -- the native builder's gated
# pix_center_offset add) plus the staged offset, in that order.
# EXPLICIT with CENTROID is an undefined combination and faults.
# Without EXPLICIT, AT_SAMPLE keeps its pinned launch-delta
# meaning (the launch's current sample).
INTERP_MODE_EXPLICIT = 0x10       # point carried in staging regs


def enc_interp(attr, mode, fdst):
    if not 0 <= attr <= 255:
        raise ValueError("interp attr out of range: %r" % (attr,))
    if not 0 <= mode <= 0x1F:
        raise ValueError("interp mode out of range: %r" % (mode,))
    if not 0 <= fdst <= 31:
        raise ValueError("interp fdst out of range: %r" % (fdst,))
    return ((INTERP_FUNCT7 << 25) | (mode << 20) | ((attr & 0x1F) << 15)
            | (((attr >> 5) & 0x7) << 12) | (fdst << 7) | OP_CUSTOM1)



# sync group (custom-0): synchronization and ordering (spec section
# 5.5). Pinned at Mesa-sim milestone S4 (2026-11-28); see the erratum
# E-S4-1 in docs/plans/Shader_ISA_Bringup_Plan.md. Spec section 8 reserves
# custom-0 funct7=0x01 for syncwarp / bar.wg (funct3 distinguishes)
# and funct7=0x10-0x12 for fence.acq / fence.rel / fence.acqrel
# (funct3 = scope); the funct3 assignments below are the pinning.
#
# syncwarp / bar.wg (funct7 = 0x01), R-type layout:
#   [24:20]  rs2 = 0
#   [19:15]  rs1 = x-register holding the member mask (syncwarp only;
#                  bar.wg takes no operands: rs1/rs2/rd = 0)
#   [14:12]  funct3: 0 = syncwarp, 1 = bar.wg
#   [11:7]   rd = 0
SYNC_FUNCT7 = 0x01
SYNCWARP_FUNCT3 = 0
BARWG_FUNCT3 = 1

# fence.<kind>.<scope>: funct7 selects the kind (0x10 acq, 0x11 rel,
# 0x12 acqrel), funct3 selects the scope (0 = .wg, 1 = .gpu,
# 2 = .sys); all register fields are 0.
FENCE_ACQ_FUNCT7 = 0x10
FENCE_REL_FUNCT7 = 0x11
FENCE_ACQREL_FUNCT7 = 0x12
FENCE_KIND_FUNCT7 = {
    "acq": FENCE_ACQ_FUNCT7,
    "rel": FENCE_REL_FUNCT7,
    "acqrel": FENCE_ACQREL_FUNCT7,
}
FENCE_SCOPE_WG = 0
FENCE_SCOPE_GPU = 1
FENCE_SCOPE_SYS = 2
FENCE_SCOPES = {"wg": FENCE_SCOPE_WG, "gpu": FENCE_SCOPE_GPU,
                "sys": FENCE_SCOPE_SYS}


def enc_syncwarp(rs1):
    if not 0 <= rs1 <= 31:
        raise ValueError("syncwarp rs1 out of range: %r" % (rs1,))
    return ((SYNC_FUNCT7 << 25) | (rs1 << 15) | (SYNCWARP_FUNCT3 << 12)
            | OP_CUSTOM0)


def enc_barwg():
    return (SYNC_FUNCT7 << 25) | (BARWG_FUNCT3 << 12) | OP_CUSTOM0


def enc_fence(kind, scope):
    if kind not in FENCE_KIND_FUNCT7:
        raise ValueError("fence kind out of range: %r" % (kind,))
    if scope not in FENCE_SCOPES:
        raise ValueError("fence scope out of range: %r" % (scope,))
    return ((FENCE_KIND_FUNCT7[kind] << 25)
            | (FENCE_SCOPES[scope] << 12) | OP_CUSTOM0)


def _r(opcode, funct7, funct3, rd, rs1, rs2):
    """Generic R-type word builder used by the pinned encoders below."""
    return ((funct7 << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12)
            | (rd << 7) | opcode)


# mask group (custom-0, funct7 = 0x02): activemask / ballot / vote.*
# / groupmask (spec section 5.1). Pinned at block milestone M5
# (2026-11-30); see the erratum E-M5-3 in
# docs/plans/Shader_ISA_Bringup_Plan.md. R-type layout: rs2 = 0; funct3
# selects the op. Ballot/vote participants are the groupmask lanes
# (below), not the raw execution mask: a compiler-created divergent
# branch (a select the backend expanded, with no setrecon naming
# it) defers lanes that are still participants of the enclosing
# converged region, and dead/helper lanes execute data flow without
# being subgroup participants (except in full-quads launch mode,
# where helper lanes are participants). The XW member-mask operand
# of the
# section 5 signature is not carried by the pinned form -- compilers
# lower subgroup ops over the groupmask lanes, which is exactly
# this. groupmask pinned 2026-12-25 (subgroups fix landing).
#
#   funct3: 0 = activemask rd        (rd = current execution mask)
#           1 = ballot rd, rs1       (rd = mask of participants with
#                                     rs1 != 0; bit i = lane i)
#           2 = vote.all rd, rs1     (rd = 1 iff every participant
#                                     has rs1 != 0)
#           3 = vote.any rd, rs1     (rd = 1 iff some participant
#                                     has rs1 != 0)
#           4 = vote.uni rd, rs1     (rd = 1 iff all participants
#                                     agree on rs1 != 0)
#           5 = groupmask rd         (rd = subgroup participant
#                                     mask: the execution mask of
#                                     the innermost setrecon region,
#                                     minus exited lanes and, outside
#                                     full-quads mode, dead/helper
#                                     lanes)
MASK_FUNCT7 = 0x02
MASK_F3_ACTIVEMASK = 0
MASK_F3_BALLOT = 1
MASK_F3_VOTE_ALL = 2
MASK_F3_VOTE_ANY = 3
MASK_F3_VOTE_UNI = 4
MASK_F3_GROUPMASK = 5


def enc_activemask(rd):
    return _r(OP_CUSTOM0, MASK_FUNCT7, MASK_F3_ACTIVEMASK, rd, 0, 0)


def enc_ballot(rd, rs1):
    return _r(OP_CUSTOM0, MASK_FUNCT7, MASK_F3_BALLOT, rd, rs1, 0)


def enc_groupmask(rd):
    return _r(OP_CUSTOM0, MASK_FUNCT7, MASK_F3_GROUPMASK, rd, 0, 0)


def enc_vote(funct3, rd, rs1):
    if funct3 not in (MASK_F3_VOTE_ALL, MASK_F3_VOTE_ANY, MASK_F3_VOTE_UNI):
        raise ValueError("vote funct3 out of range: %r" % (funct3,))
    return _r(OP_CUSTOM0, MASK_FUNCT7, funct3, rd, rs1, 0)


# shfl group (custom-0): lane data exchange (spec section 5.2).
# Pinned at block milestone M5 (2026-11-30); see the erratum E-M5-3.
# funct7 selects the mode (the section 8 reservation f7=0x05-0x07):
# 0x05 = shfl.idx, 0x06 = shfl.up (funct3 bit 0 = 0) / shfl.down
# (bit 0 = 1), 0x07 = shfl.bfly. funct3 bit 1 (value 2) selects the
# f class (shfl.f.*: the moved value is an f32 bit pattern); bit 1 = 0
# is the plain x class. Under Zfinx both classes move 32-bit
# x-register values — the bit is retained in the encoding and the
# two forms are the same move. R-type layout:
#   [19:15] rs1 = value register (x)
#   [24:20] rs2 = x-register holding the source selector: for idx,
#           the ABSOLUTE source lane id; for up/down, the delta; for
#           bfly, the xor mask.
#   [11:7]  rd  = destination register (same class as rs1)
# Participants are the lanes of the current execution mask; a lane
# reads the source lane's register value whether or not the source
# participates (deferred-kill data flow, spec section 5.1). For
# up/down the segment width is the full warp (32): an out-of-range
# source yields the lane's own value.
SHFL_IDX_FUNCT7 = 0x05
SHFL_UPDOWN_FUNCT7 = 0x06
SHFL_BFLY_FUNCT7 = 0x07
SHFL_F3_X = 0
SHFL_F3_F = 2
SHFL_F3_DOWN_BIT = 1


def enc_shfl_idx(rd, rs1, rs2, fclass=False):
    return _r(OP_CUSTOM0, SHFL_IDX_FUNCT7,
              SHFL_F3_F if fclass else SHFL_F3_X, rd, rs1, rs2)


def enc_shfl_updown(rd, rs1, rs2, down=False, fclass=False):
    f3 = (SHFL_F3_F if fclass else SHFL_F3_X) | (SHFL_F3_DOWN_BIT if down else 0)
    return _r(OP_CUSTOM0, SHFL_UPDOWN_FUNCT7, f3, rd, rs1, rs2)


def enc_shfl_bfly(rd, rs1, rs2, fclass=False):
    return _r(OP_CUSTOM0, SHFL_BFLY_FUNCT7,
              SHFL_F3_F if fclass else SHFL_F3_X, rd, rs1, rs2)


# tex group (custom-1, send class): texture and image access (spec
# section 5.3). Pinned at Mesa-sim milestone S3 (2026-11-28); see the
# erratum E-S3-1 in docs/plans/Shader_ISA_Bringup_Plan.md. The pre-pinning
# spec sketch named separate fd/fs1/fs2 registers; the pinned form
# below supersedes it.
#
# funct7 = (aux << 5) | 0x03, aux is 2 bits. Decoder rule:
# (funct7 & 0x1F) == 0x03 identifies the tex group; the low 5 bits
# cannot alias interp (0x01), gfxio (0x02), or trace (funct7 0x7F,
# low5 = 0x1F).
#
# Landing 2 (SPR redesign, docs/spec/top/LGPU_SPR_RV32_Design.md section
# 2.1): the operand model is SPR banks, not the x-register group.
# The R-format shape is unchanged; the fields are reinterpreted:
#
#   [24:20]  rs2 = SOURCE BANK number (0..31); the source spans
#                  this bank and, when the aux source-second-bank
#                  flag is set, the next consecutive bank too.
#   [19:15]  rs1 = x-register holding the image handle (unchanged).
#                  The sampler handle keeps riding the translator's
#                  fixed staging register t2 (x7) by convention --
#                  a staging convention, not an encoding field --
#                  for the sample-class forms that consume one.
#   [14:12]  funct3 = op (TEX_F3_* below); funct3 7 is FREE since
#                  Landing 2 (the size/levels/samples query moved
#                  to the dquery group, tag 0x08) and is illegal.
#   [11:7]   rd  = DESTINATION BANK number (0..31); the result
#                  spans this bank only: a tex result is at
#                  most 5 slots (4 texel + the stex residency
#                  code) and never crosses into the next bank,
#                  so no destination-second-bank flag exists
#                  (aux bit 1 is scoped per form; see below).
#                  tex.store names no destination: rd is 0 and the
#                  op creates no outstanding state.
#
# Slot layouts inside the banks are the ruled conventions of
# docs/spec/top/LGPU_SPR_Slot_Table.md (packed by presence, canonical
# order), not encoding properties.
#
# aux: for the forms whose aux is otherwise free (sample,
# sample.lod, sample.bias, fetch, load, store), aux bit 0 is the
# source-second-bank flag. Aux bit 1 is scoped per form class
# (user ruling, 2026-12-14): for the sampled forms (sample,
# sample.lod, sample.bias, and their stex mirrors) it is the
# min-lod-staged flag -- the shader's min-lod operand is staged
# in the source layout at the slot-table position after the
# comparator, before the texel offsets. The bit's original
# meaning, destination-second-bank, is unreachable for tex:
# every form's result is at most 5 slots inside the one
# destination bank, so a destination never spans a second
# bank; for fetch/load/store the bit keeps that (vacuous)
# meaning and is never set. tex.gather keeps aux as the
# component selector 0..3
# (slot table section 3): gather's bank counts are fixed at one
# source bank (implemented subset) and one destination bank by
# the slot table's bank-usage summary, so its flags are
# identically 0 and the payload stands.
TEX_FUNCT5 = 0x03


def TEX_FUNCT7(aux):
    if not 0 <= aux <= 3:
        raise ValueError("tex aux out of range: %r" % (aux,))
    return (aux << 5) | TEX_FUNCT5


TEX_F3_SAMPLE = 0       # filtered sample, implicit LOD
TEX_F3_SAMPLE_LOD = 1   # filtered sample, explicit LOD (slot table)
TEX_F3_SAMPLE_BIAS = 2  # filtered sample, LOD bias (slot table)
TEX_F3_GATHER = 3       # gather one component (aux = component 0..3)
TEX_F3_FETCH = 4        # integer texel fetch, no filtering/sampler
TEX_F3_LOAD = 5         # storage-image load
TEX_F3_STORE = 6        # storage-image store (data anchored slots 4..7)
# funct3 7: FREE since Landing 2 (descriptor query -> dquery group).

# aux flags (forms with a free aux; see header comment).
TEX_AUX_SRC2 = 1        # source spans a second consecutive bank
# Aux bit 1, scoped per form class (user ruling, 2026-12-14):
# for the sampled forms it is the min-lod-staged flag. It was
# pinned as TEX_AUX_DST2, "destination spans a second
# consecutive bank", until this ruling: that case cannot occur
# for tex (every result is <= 5 slots inside the one
# destination bank) and the bit had no consumer anywhere.
TEX_AUX_MINLOD = 2      # sampled forms: min-lod operand staged

TEX_MNEMONICS = {
    TEX_F3_SAMPLE: "tex.sample",
    TEX_F3_SAMPLE_LOD: "tex.sample.lod",
    TEX_F3_SAMPLE_BIAS: "tex.sample.bias",
    TEX_F3_GATHER: "tex.gather",
    TEX_F3_FETCH: "tex.fetch",
    TEX_F3_LOAD: "tex.load",
    TEX_F3_STORE: "tex.store",
}


def enc_tex(funct3, dst_bank, rs1, src_bank, aux=0):
    """Encode one tex-group instruction (see the layout comment above).

    funct3 is a TEX_F3_* op; dst_bank is the destination SPR bank
    (0 for tex.store), rs1 the x-register holding the image
    handle, src_bank the source SPR bank. aux is the gather
    component for tex.gather and the TEX_AUX_* flags (SRC2,
    plus MINLOD for the sampled forms) for the other forms.
    """
    if funct3 not in TEX_MNEMONICS:
        raise ValueError("tex funct3 out of range: %r" % (funct3,))
    if not 0 <= aux <= 3:
        raise ValueError("tex aux out of range: %r" % (aux,))
    for v in (dst_bank, rs1, src_bank):
        if not 0 <= v <= 31:
            raise ValueError("tex register field out of range: %r" % (v,))
    return _r(OP_CUSTOM1, TEX_FUNCT7(aux), funct3, dst_bank,
              rs1, src_bank)


def decode(word):
    """Decode one 32-bit word. Returns a dict of fields for the tex
    group, or None if the word is not a tex-group instruction.

    Tex-group identification: opcode == custom-1 and
    (funct7 & 0x1F) == TEX_FUNCT5.
    """
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    funct7 = (word >> 25) & 0x7F
    if (funct7 & 0x1F) != TEX_FUNCT5:
        return None
    funct3 = (word >> 12) & 0x7
    aux = (funct7 >> 5) & 0x3
    return {
        "mnemonic": TEX_MNEMONICS.get(funct3),
        "opcode": OP_CUSTOM1,
        "funct7": funct7,
        "funct3": funct3,
        "aux": aux,
        "dst_bank": (word >> 7) & 0x1F,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "src_bank": (word >> 20) & 0x1F,
        "rs2": (word >> 20) & 0x1F,
    }


# iatom group (custom-1, send class): image atomic read-modify-write
# (spec section 5.3). Pinned 2026-12-07 by the user's (a') ruling:
# image atomics get their own funct7 low-5 group tag beside tex
# (0x03), a fresh funct3 space for the atomic ops, and tex's operand
# format shared unchanged. The tag 0x04 is free on custom-1: the
# pinned funct7 allocations there are interp (0x01), gfxio (0x02),
# tex ((funct7 & 0x1F) == 0x03) and trace (0x7F, low5 = 0x1F); no
# decoder matches low5 0x04. (setrecon.far's funct7 0x04 is on
# custom-0, a different opcode.)
#
# funct7 = (aux << 5) | 0x04, aux is 2 bits. Decoder rule:
# (funct7 & 0x1F) == 0x04 identifies the iatom group.
#
#   [24:20]  rs2 = SOURCE BANK number (Landing 2 bank model, as
#                  for tex). The iatom source is always exactly
#                  one bank (slot table section 8), so no
#                  second-bank flag exists in this group: aux
#                  keeps its form-selector meaning below.
#   [19:15]  rs1 = x-register holding the image handle
#   [14:12]  funct3 = op family (IATOM_F3_* below)
#   [11:7]   rd  = DESTINATION BANK number: the OLD texel value
#                  lands at destination slot 0 (pair at slots
#                  0..1 for 64-bit forms). Source layout (slot
#                  table section 8): axis coordinates at slots
#                  0..2, value at slot 4 (pair 4..5 for 64-bit),
#                  compare at slot 5 (pair 6..7 for 64-bit).
#
# The atomic applies to the FIRST component of the addressed texel
# (the GLSL / SPIR-V rule for image atomics), at the level the
# handle names: storage handles name one level, so there is no lod
# operand. funct3 names the op family, aux the form within it:
#   ADD:  0 = iadd, 1 = fadd, 2 = inc_wrap, 3 = dec_wrap
#   SUB:  0 = isub (1..3 reserved)
#   MIN:  0 = imin (signed), 1 = umin, 2 = fmin (3 reserved)
#   MAX:  0 = imax (signed), 1 = umax, 2 = fmax (3 reserved)
#   AND / OR / XOR: 0 (1..3 reserved)
#   XCHG: 0 = exchange, 1 = cmpxchg, 2 = fcmpxchg (3 reserved)
# inc_wrap: new = (old == operand) ? 0 : old + 1;
# dec_wrap: new = (old == 0) ? operand : old - 1; the operand rides
# in f[base+4] for both, as for every other form.
IATOM_FUNCT5 = 0x04


def IATOM_FUNCT7(aux):
    if not 0 <= aux <= 3:
        raise ValueError("iatom aux out of range: %r" % (aux,))
    return (aux << 5) | IATOM_FUNCT5


IATOM_F3_ADD = 0
IATOM_F3_SUB = 1
IATOM_F3_MIN = 2
IATOM_F3_MAX = 3
IATOM_F3_AND = 4
IATOM_F3_OR = 5
IATOM_F3_XOR = 6
IATOM_F3_XCHG = 7

IATOM_AUX_ADD_IADD = 0
IATOM_AUX_ADD_FADD = 1
IATOM_AUX_ADD_INC_WRAP = 2
IATOM_AUX_ADD_DEC_WRAP = 3
IATOM_AUX_SUB_ISUB = 0
IATOM_AUX_MIN_IMIN = 0
IATOM_AUX_MIN_UMIN = 1
IATOM_AUX_MIN_FMIN = 2
IATOM_AUX_MAX_IMAX = 0
IATOM_AUX_MAX_UMAX = 1
IATOM_AUX_MAX_FMAX = 2
IATOM_AUX_BITOP = 0        # AND / OR / XOR: the only form
IATOM_AUX_XCHG_XCHG = 0
IATOM_AUX_XCHG_CMPXCHG = 1
IATOM_AUX_XCHG_FCMPXCHG = 2

IATOM_MNEMONICS = {
    (IATOM_F3_ADD, IATOM_AUX_ADD_IADD): "iatom.add",
    (IATOM_F3_ADD, IATOM_AUX_ADD_FADD): "iatom.fadd",
    (IATOM_F3_ADD, IATOM_AUX_ADD_INC_WRAP): "iatom.inc_wrap",
    (IATOM_F3_ADD, IATOM_AUX_ADD_DEC_WRAP): "iatom.dec_wrap",
    (IATOM_F3_SUB, IATOM_AUX_SUB_ISUB): "iatom.sub",
    (IATOM_F3_MIN, IATOM_AUX_MIN_IMIN): "iatom.imin",
    (IATOM_F3_MIN, IATOM_AUX_MIN_UMIN): "iatom.umin",
    (IATOM_F3_MIN, IATOM_AUX_MIN_FMIN): "iatom.fmin",
    (IATOM_F3_MAX, IATOM_AUX_MAX_IMAX): "iatom.imax",
    (IATOM_F3_MAX, IATOM_AUX_MAX_UMAX): "iatom.umax",
    (IATOM_F3_MAX, IATOM_AUX_MAX_FMAX): "iatom.fmax",
    (IATOM_F3_AND, IATOM_AUX_BITOP): "iatom.and",
    (IATOM_F3_OR, IATOM_AUX_BITOP): "iatom.or",
    (IATOM_F3_XOR, IATOM_AUX_BITOP): "iatom.xor",
    (IATOM_F3_XCHG, IATOM_AUX_XCHG_XCHG): "iatom.xchg",
    (IATOM_F3_XCHG, IATOM_AUX_XCHG_CMPXCHG): "iatom.cmpxchg",
    (IATOM_F3_XCHG, IATOM_AUX_XCHG_FCMPXCHG): "iatom.fcmpxchg",
}


def enc_iatom(funct3, aux, dst_bank, rs1, src_bank=0):
    """Encode one iatom-group instruction (see the layout comment
    above). dst_bank is the destination SPR bank; rs1 is the
    x-register holding the image handle; src_bank is the source
    SPR bank."""
    if (funct3, aux) not in IATOM_MNEMONICS:
        raise ValueError("iatom form out of range: funct3 %r aux %r"
                         % (funct3, aux))
    for v in (dst_bank, rs1, src_bank):
        if not 0 <= v <= 31:
            raise ValueError("iatom register field out of range: %r" % (v,))
    return _r(OP_CUSTOM1, IATOM_FUNCT7(aux), funct3, dst_bank,
              rs1, src_bank)


def decode_iatom(word):
    """Decode one 32-bit word. Returns a dict of fields for the
    iatom group, or None if the word is not an iatom-group
    instruction. The mnemonic is None for a reserved
    (funct3, aux) combination.

    Iatom-group identification: opcode == custom-1 and
    (funct7 & 0x1F) == IATOM_FUNCT5.
    """
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    funct7 = (word >> 25) & 0x7F
    if (funct7 & 0x1F) != IATOM_FUNCT5:
        return None
    funct3 = (word >> 12) & 0x7
    aux = (funct7 >> 5) & 0x3
    return {
        "mnemonic": IATOM_MNEMONICS.get((funct3, aux)),
        "opcode": OP_CUSTOM1,
        "funct7": funct7,
        "funct3": funct3,
        "aux": aux,
        "dst_bank": (word >> 7) & 0x1F,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "src_bank": (word >> 20) & 0x1F,
        "rs2": (word >> 20) & 0x1F,
    }


# stex group (custom-1, send class): sparse texture and image
# access (spec section 5.3). Pinned 2026-12-07 by the user's two
# rulings: the residency code returns at f[base+4] on the sparse
# forms only, and the sparse forms get a sibling group tag rather
# than a flag bit in tex -- tex.gather's aux is the component
# selector (both bits), so no tex-side bit can mark sparseness.
# funct7 = (aux << 5) | 0x05; decoder rule: (funct7 & 0x1F) ==
# 0x05 identifies the stex group. The tag is free on custom-1:
# interp (0x01), gfxio (0x02), tex ((funct7 & 0x1F) == 0x03),
# iatom (0x04) and trace (0x7F, low5 = 0x1F) are the pinned
# allocations there.
#
# Operands are tex's, under the Landing 2 bank model:
#   [24:20]  rs2 = SOURCE BANK number, as for tex
#   [19:15]  rs1 = x-register holding the image handle; the
#                  sampler handle rides the fixed staging
#                  register t2 (x7) by convention, as for tex
#   [14:12]  funct3 = op (STEX_F3_* below), mirroring tex for the
#                  forms that have sparse variants; there is no
#                  sparse store or size query, so funct3 6/7 are
#                  reserved
#   [11:7]   rd  = DESTINATION BANK number, as for tex. Source
#                  and destination slot layouts are tex's, slot
#                  for slot (slot table section 7).
#
# aux mirrors tex per funct3: stex.gather -> component selector
# 0..3; the other forms carry the second-bank flags.
#
# The residency result: EVERY stex form writes the per-lane
# residency code to DESTINATION SLOT 4 on completion -- the code
# the sparse result carries beside the texel (nonzero = resident;
# codes from several ops combine by AND, the lavapipe NIR
# convention the lvp lowering pins); for stex.gather slot 4
# carries the per-texel residency bitmask. Plain tex ops never
# write slot 4; the fifth destination exists only in this group.
STEX_FUNCT5 = 0x05


def STEX_FUNCT7(aux):
    if not 0 <= aux <= 3:
        raise ValueError("stex aux out of range: %r" % (aux,))
    return (aux << 5) | STEX_FUNCT5


STEX_F3_SAMPLE = 0       # filtered sparse sample, implicit LOD
STEX_F3_SAMPLE_LOD = 1   # sparse sample, explicit LOD (slot table)
STEX_F3_SAMPLE_BIAS = 2  # sparse sample, LOD bias (slot table)
STEX_F3_GATHER = 3       # sparse gather (aux = component 0..3)
STEX_F3_FETCH = 4        # sparse texel fetch, no filtering/sampler
STEX_F3_LOAD = 5         # sparse storage-image load


STEX_MNEMONICS = {
    STEX_F3_SAMPLE: "stex.sample",
    STEX_F3_SAMPLE_LOD: "stex.sample.lod",
    STEX_F3_SAMPLE_BIAS: "stex.sample.bias",
    STEX_F3_GATHER: "stex.gather",
    STEX_F3_FETCH: "stex.fetch",
    STEX_F3_LOAD: "stex.load",
}


def enc_stex(funct3, dst_bank, rs1, src_bank, aux=0):
    """Encode one stex-group instruction (see the layout comment
    above). dst_bank is the destination SPR bank; rs1 is the
    x-register holding the image handle; src_bank is the source
    SPR bank. aux is the gather component for stex.gather and
    the second-bank flags for the other forms."""
    if funct3 not in STEX_MNEMONICS:
        raise ValueError("stex funct3 out of range: %r" % (funct3,))
    if not 0 <= aux <= 3:
        raise ValueError("stex aux out of range: %r" % (aux,))
    for v in (dst_bank, rs1, src_bank):
        if not 0 <= v <= 31:
            raise ValueError("stex register field out of range: %r" % (v,))
    return _r(OP_CUSTOM1, STEX_FUNCT7(aux), funct3, dst_bank,
              rs1, src_bank)


def decode_stex(word):
    """Decode one 32-bit word. Returns a dict of fields for the
    stex group, or None if the word is not a stex-group
    instruction. The mnemonic is None for a reserved funct3.

    Stex-group identification: opcode == custom-1 and
    (funct7 & 0x1F) == STEX_FUNCT5.
    """
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    funct7 = (word >> 25) & 0x7F
    if (funct7 & 0x1F) != STEX_FUNCT5:
        return None
    funct3 = (word >> 12) & 0x7
    aux = (funct7 >> 5) & 0x3
    return {
        "mnemonic": STEX_MNEMONICS.get(funct3),
        "opcode": OP_CUSTOM1,
        "funct7": funct7,
        "funct3": funct3,
        "aux": aux,
        "dst_bank": (word >> 7) & 0x1F,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "src_bank": (word >> 20) & 0x1F,
        "rs2": (word >> 20) & 0x1F,
    }


# spr window switch group (custom-1): spr.map / spr.map.sync --
# the SPR bank-mapping switch of Landing 3 (user ruling
# 2026-12-14, grill item 1 option A as refined; design record
# section 1.2 as amended). This group REPLACES the spr transfer
# group pinned 2026-12-08 and executed in Landing 2: the
# GPR<->SPR transfer forms (spr.st / spr.ld [.sync]) are
# RETIRED. Tag 0x06 is reused by the switch; a Landing-2
# transfer word now decodes as a switch whose base is the old
# word's bank field. The Python encoder refuses to emit the
# retired forms (enc_sprx no longer exists).
#
# The mapping design: all 256 SPR words carry absolute names
# (spr0..spr255); spr0..spr23 alias x8..x31 -- banks 0-2 are
# the GPR window's home banks by construction. A window of 3
# consecutive banks backs x8..x31; which banks are mapped is
# per-lane architectural state in CSR lgpu.sprmap (0x8DA,
# reset base 0), changed only by this instruction. Ordinary
# instructions carry no SPR names: code switches before using
# names outside the current mapping (the switch-before-use
# contract is the translator's; the executors trap only on
# the illegal forms below).
#
# funct7 = (aux << 5) | 0x06; decoder rule: (funct7 & 0x1F) ==
# 0x06 identifies the group. The tag's other custom-1
# allocations: interp (0x01), gfxio (0x02), tex (0x03), iatom
# (0x04), stex (0x05), spr push/pop (0x07), dquery (0x08) and
# trace (0x7F, low5 0x1F).
#
#   [31:25]  funct7 = (aux << 5) | 0x06; aux:
#                  bit 0 = wait (0 = spr.map, plain form: the
#                          remap is immediate; 1 = spr.map.sync:
#                          the switch stalls until every bank
#                          in the target triple is idle, then
#                          remaps -- the successor of the sync
#                          transfer form, and a pure wait when
#                          the target equals the current mapping;
#                          grill item 2, ruled 2026-12-14)
#                  bit 1 = divergent-context marker: set by
#                          the translator when the switch is
#                          emitted where execution may not be
#                          warp-convergent. Executors ignore
#                          it; the translator's switch-
#                          elimination pass treats a marked
#                          switch as poisoning its mapping
#                          state to unknown.
#   [24:20]  rs2 = 0 (reserved)
#   [19:15]  rs1 = target base bank (0..29; the triple is
#                  base, base+1, base+2, so 30/31 are illegal
#                  encodings and trap in every executor)
#   [14:12]  funct3 = 0 (reserved)
#   [11:7]   rd  = 0 (reserved)
SPRS_FUNCT5 = 0x06

# SPR geometry (design record section 1).
SPR_BANKS = 32
SPR_BANK_SLOTS = 8
SPR_REGS = SPR_BANKS * SPR_BANK_SLOTS  # 256

# Window geometry (Landing 3): 3 consecutive banks back
# x8..x31; the largest legal base is 32 - 3 = 29.
SPR_WINDOW_BANKS = 3
SPR_MAP_BASE_MAX = SPR_BANKS - SPR_WINDOW_BANKS  # 29

# The mapping CSR (see CSR_STATE): bits [4:0] hold the base.
LGPU_CSR_SPRMAP = 0x8DA


def SPRS_FUNCT7(aux):
    if not 0 <= aux <= 3:
        raise ValueError("sprs aux out of range: %r" % (aux,))
    return (aux << 5) | SPRS_FUNCT5


SPRS_AUX_PLAIN = 0       # spr.map
SPRS_AUX_WAIT = 1        # spr.map.sync (aux bit 0)
SPRS_AUX_DIVERGENT = 2   # aux bit 1: divergent-context marker

SPRS_MNEMONICS = {
    0: "spr.map",
    1: "spr.map.sync",
}


def enc_sprmap(base, wait=False, divergent=False):
    """Encode one spr window switch (see the layout comment
    above). base is the target base bank (0..29); wait selects
    the .sync form; divergent sets the elimination-pass marker
    (translator-internal; not a source-level form)."""
    if not 0 <= base <= SPR_MAP_BASE_MAX:
        raise ValueError("spr.map base out of range: %r" % (base,))
    aux = (SPRS_AUX_WAIT if wait else 0) | \
          (SPRS_AUX_DIVERGENT if divergent else 0)
    return _r(OP_CUSTOM1, SPRS_FUNCT7(aux), 0, 0, base, 0)


def decode_sprmap(word):
    """Decode one 32-bit word. Returns a dict of fields for the
    spr window switch group, or None if the word is not one.
    The mnemonic is None for an illegal base (> 29).

    Switch identification: opcode == custom-1 and
    (funct7 & 0x1F) == SPRS_FUNCT5.
    """
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    funct7 = (word >> 25) & 0x7F
    if (funct7 & 0x1F) != SPRS_FUNCT5:
        return None
    aux = (funct7 >> 5) & 0x3
    base = (word >> 15) & 0x1F
    legal = base <= SPR_MAP_BASE_MAX
    return {
        "mnemonic": SPRS_MNEMONICS[aux & 1] if legal else None,
        "opcode": OP_CUSTOM1,
        "funct7": funct7,
        "funct3": (word >> 12) & 0x7,
        "aux": aux,
        "wait": bool(aux & SPRS_AUX_WAIT),
        "sync": bool(aux & SPRS_AUX_WAIT),
        "divergent": bool(aux & SPRS_AUX_DIVERGENT),
        "base": base,
        "rd": (word >> 7) & 0x1F,
        "rs1": base,
        "rs2": (word >> 20) & 0x1F,
    }


# spr push/pop group (custom-1): bulk save/restore of SPR banks
# to/from the per-lane stack in memory (design record section
# 1.1). Pinned 2026-12-08 with the transfer group above;
# execution arrives with Landing 2, with the transfer group.
#
# funct7 = (aux << 5) | 0x07; decoder rule: (funct7 & 0x1F) ==
# 0x07 identifies the group (the next free custom-1 low-5 tag
# after the transfer group's 0x06).
#
#   [31:25]  funct7 = (aux << 5) | 0x07; aux = banks - 1
#                  (0 = one bank, 1 = two consecutive banks;
#                  aux 2/3 are reserved)
#   [24:20]  rs2 = 0
#   [19:15]  rs1 = first bank (0..31; the two-bank form
#                  requires bank <= 30)
#   [14:12]  funct3: 0 = spr.push, 1 = spr.pop (2..7 reserved)
#   [11:7]   rd  = 0
SPRPP_FUNCT5 = 0x07


def SPRPP_FUNCT7(aux):
    if not 0 <= aux <= 3:
        raise ValueError("sprpp aux out of range: %r" % (aux,))
    return (aux << 5) | SPRPP_FUNCT5


SPRPP_F3_PUSH = 0
SPRPP_F3_POP = 1

SPRPP_AUX_ONE_BANK = 0
SPRPP_AUX_TWO_BANKS = 1

SPRPP_MNEMONICS = {
    SPRPP_F3_PUSH: "spr.push",
    SPRPP_F3_POP: "spr.pop",
}


def enc_sprpp(funct3, bank, banks):
    """Encode one spr push/pop (see the layout comment above).

    funct3 is SPRPP_F3_PUSH or SPRPP_F3_POP; banks is 1 or 2
    (consecutive banks starting at bank)."""
    if funct3 not in SPRPP_MNEMONICS:
        raise ValueError("sprpp funct3 out of range: %r" % (funct3,))
    if banks not in (1, 2):
        raise ValueError("sprpp bank count out of range: %r" % (banks,))
    if not 0 <= bank <= 31 or bank + banks - 1 > 31:
        raise ValueError("sprpp bank range out of range: %r + %r"
                         % (bank, banks))
    return _r(OP_CUSTOM1, SPRPP_FUNCT7(banks - 1), funct3, 0,
              bank, 0)


def decode_sprpp(word):
    """Decode one 32-bit word. Returns a dict of fields for the
    spr push/pop group, or None if the word is not one. The
    mnemonic is None for a reserved funct3 or aux.

    Spr-push/pop identification: opcode == custom-1 and
    (funct7 & 0x1F) == SPRPP_FUNCT5.
    """
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    funct7 = (word >> 25) & 0x7F
    if (funct7 & 0x1F) != SPRPP_FUNCT5:
        return None
    funct3 = (word >> 12) & 0x7
    aux = (funct7 >> 5) & 0x3
    mnemonic = SPRPP_MNEMONICS.get(funct3)
    if aux not in (SPRPP_AUX_ONE_BANK, SPRPP_AUX_TWO_BANKS):
        mnemonic = None
    return {
        "mnemonic": mnemonic,
        "opcode": OP_CUSTOM1,
        "funct7": funct7,
        "funct3": funct3,
        "aux": aux,
        "bank": (word >> 15) & 0x1F,
        "banks": aux + 1,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "rs2": (word >> 20) & 0x1F,
    }


# dquery group (custom-1): the descriptor-query instruction of
# design record section 2.4. The size/levels/samples query left
# the tex group (ruling 7(c), 2026-12-08: a separate instruction
# with a register result, touching no texels and no SPR banks);
# its encoding is pinned here as part of Landing 2 preparation,
# in the same encoding-only style as the SPR groups.
#
# funct7 = (aux << 5) | 0x08; decoder rule: (funct7 & 0x1F) ==
# 0x08 identifies the group. The tag is the next free custom-1
# low-5 tag after sprpp (0x07); trace's full funct7 0x7F has
# low5 0x1F and cannot alias it. aux = 0 (reserved), except
# dquery.size32 (entrants L3, 2026-12-25), whose aux selects
# the dimension component: 0 = width, 1 = height, 2 = depth,
# 3 = levels.
#
#   [24:20]  rs2 = x-register holding the integer lod
#                  (dquery.size / dquery.size32 only; ignored
#                  otherwise).
#                  dquery.lodq (B-LODQ, 2026-12-22): rs2 is the
#                  source SPR bank holding the staged
#                  coordinates in slot-table order (spatial
#                  coords, array layer, shadow comparator when
#                  present), the sampler handle rides the fixed
#                  staging register x7 (t2) as for tex.sample,
#                  and the result pair is (clamped lod,
#                  computed lod) as f32 bit patterns -- the
#                  gallivm lod-selector is_lodq result
#                  (lp_build_lod_selector + the mip-filter
#                  clamp in lp_build_sample_common), serviced
#                  from the full static sampler/view state.
#   [19:15]  rs1 = x-register holding the image handle
#   [14:12]  funct3 = query (DQUERY_F3_* below; 5..7 reserved)
#   [11:7]   rd  = result x-register. dquery.size writes the
#                  packed pair at rd (low word: width |
#                  height << 16) and rd + 1 (depth |
#                  levels << 16) -- the packing the retired tex
#                  SIZE form produced, whose 16-bit fields
#                  truncate a dimension past 65535 (a 1 MiB
#                  texel buffer has 262144 texels);
#                  dquery.size32 writes the single aux-selected
#                  dimension at full 32-bit width at rd (0 when
#                  the lod is past the last level, as the
#                  packed form reads there); dquery.levels and
#                  dquery.samples write the single count at rd.
DQUERY_FUNCT5 = 0x08


def DQUERY_FUNCT7(aux):
    if not 0 <= aux <= 3:
        raise ValueError("dquery aux out of range: %r" % (aux,))
    return (aux << 5) | DQUERY_FUNCT5


DQUERY_F3_SIZE = 0
DQUERY_F3_LEVELS = 1
DQUERY_F3_SAMPLES = 2
DQUERY_F3_LODQ = 3
DQUERY_F3_SIZE32 = 4

DQUERY_MNEMONICS = {
    DQUERY_F3_SIZE: "dquery.size",
    DQUERY_F3_LEVELS: "dquery.levels",
    DQUERY_F3_SAMPLES: "dquery.samples",
    DQUERY_F3_LODQ: "dquery.lodq",
    DQUERY_F3_SIZE32: "dquery.size32",
}


def enc_dquery(funct3, rd, rs1, rs2=0, aux=0):
    """Encode one dquery-group instruction (see the layout
    comment above). rd is the result x-register (the pair base
    for dquery.size / dquery.lodq); rs1 holds the image handle;
    rs2 holds the integer lod for dquery.size / dquery.size32
    and the source SPR bank for dquery.lodq; aux is the
    dimension component for dquery.size32 and must be 0 for
    every other form."""
    if funct3 not in DQUERY_MNEMONICS:
        raise ValueError("dquery funct3 out of range: %r" % (funct3,))
    if funct3 != DQUERY_F3_SIZE32 and aux != 0:
        raise ValueError("dquery aux nonzero outside size32: %r" % (aux,))
    for v in (rd, rs1, rs2):
        if not 0 <= v <= 31:
            raise ValueError("dquery register field out of range: %r" % (v,))
    return _r(OP_CUSTOM1, DQUERY_FUNCT7(aux), funct3, rd, rs1, rs2)


def decode_dquery(word):
    """Decode one 32-bit word. Returns a dict of fields for the
    dquery group, or None if the word is not one. The mnemonic
    is None for a reserved funct3 or a nonzero aux.

    Dquery-group identification: opcode == custom-1 and
    (funct7 & 0x1F) == DQUERY_FUNCT5.
    """
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    funct7 = (word >> 25) & 0x7F
    if (funct7 & 0x1F) != DQUERY_FUNCT5:
        return None
    funct3 = (word >> 12) & 0x7
    aux = (funct7 >> 5) & 0x3
    mnemonic = DQUERY_MNEMONICS.get(funct3)
    if aux != 0 and funct3 != DQUERY_F3_SIZE32:
        mnemonic = None
    return {
        "mnemonic": mnemonic,
        "opcode": OP_CUSTOM1,
        "funct7": funct7,
        "funct3": funct3,
        "aux": aux,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "rs2": (word >> 20) & 0x1F,
    }


# trace group (custom-1, send class): ray queries against the RTU
# (spec section 5.3; section 8 reserved custom-1 funct7 = 0x7F for
# it). Pinned at block-validation milestone M5 (2026-11-29); see
# erratum E-M5-1 in docs/plans/Shader_ISA_Bringup_Plan.md. The form
# mirrors the tex group: an in-place x-register group, a handle in
# an x-register operand, asynchronous completion under the
# hardware scoreboard interlock (spec section 1.6 / 5.3).
#
#   [31:25]  funct7 = 0x7F
#   [24:20]  rs2 = x-register holding the packed query word:
#                  bits [15:0]  = ray flags (the SPIR-V RayFlags
#                                 mask values, TRACE_RAY_FLAG_*)
#                  bits [23:16] = cull mask (8 bits)
#                  bits [31:24] = 0
#   [19:15]  rs1 = x-register holding the TLAS handle (the
#                  acceleration structure's device address, under
#                  the ADR-0013 handle discipline)
#   [14:12]  funct3 = 0 (trace.query; other funct3 reserved)
#   [11:7]   rd  = the x-register GROUP BASE B (B <= 24). At issue
#                  the group carries the ray, per lane:
#                    f[B+0..2] = origin (x, y, z)
#                    f[B+3..5] = direction (x, y, z)
#                    f[B+6]    = tmin
#                    f[B+7]    = tmax
#                  On completion the group carries the committed
#                  hit record, per lane (raw 32-bit patterns in the
#                  f registers, the tex convention):
#                    f[B+0] = hit word: bits [1:0] = committed
#                             intersection type (0 = none,
#                             1 = triangle, 2 = AABB); bit [8] =
#                             front-face (1 = front); other bits 0
#                    f[B+1] = hit t (f32); on a miss, the input tmax
#                    f[B+2] = barycentrics.x (f32)
#                    f[B+3] = barycentrics.y (f32)
#                    f[B+4] = primitive id (u32)
#                    f[B+5] = geometry id (u32: the low 24 bits of
#                             the node's geometry_id_and_flags)
#                    f[B+6] = instance custom index (u32: the low
#                             24 bits of the instance node's
#                             custom_instance_and_mask)
#                    f[B+7] = instance node offset (u32): the hit
#                             instance node's byte offset within
#                             the TLAS buffer. The remaining
#                             committed getters (instance id,
#                             ObjectToWorld / WorldToObject,
#                             object-space ray) are ordinary loads
#                             from TLAS handle + this offset + the
#                             node's field offsets -- the reference
#                             lowering's own mechanism.
#                  On a miss, f[B+2..B+7] are 0.
#
# One trace.query runs one ray query to completion in the RTU:
# full traversal, committed-closest-hit under the query's flags,
# TerminateOnFirstHit as the any-hit early-out. The emitted subset
# is the opaque path: a compiler emits trace.query only for a
# query whose flags carry Opaque, so every accepted hit commits
# inside the RTU. Candidate (non-committed) flows -- non-opaque
# candidates the shader must confirm or skip, procedural (AABB)
# candidates it must generate an intersection for -- have no
# one-shot send form and decline at translation (E-M5-1).
TRACE_FUNCT7 = 0x7F
TRACE_F3_QUERY = 0

# Ray flag bits (the SPIR-V RayFlags mask values, carried in the
# packed query word's bits [15:0]).
TRACE_RAY_FLAG_OPAQUE = 0x001
TRACE_RAY_FLAG_NO_OPAQUE = 0x002
TRACE_RAY_FLAG_TERMINATE_ON_FIRST_HIT = 0x004
TRACE_RAY_FLAG_SKIP_CLOSEST_HIT = 0x008
TRACE_RAY_FLAG_CULL_BACK_FACING = 0x010
TRACE_RAY_FLAG_CULL_FRONT_FACING = 0x020
TRACE_RAY_FLAG_CULL_OPAQUE = 0x040
TRACE_RAY_FLAG_CULL_NO_OPAQUE = 0x080
TRACE_RAY_FLAG_SKIP_TRIANGLES = 0x100
TRACE_RAY_FLAG_SKIP_AABBS = 0x200

# Committed intersection types in the hit word (the ray-query
# enum: none / triangle / AABB).
TRACE_HIT_NONE = 0
TRACE_HIT_TRIANGLE = 1
TRACE_HIT_AABB = 2
TRACE_HIT_FRONT_FACE_BIT = 0x100


def enc_trace(group_base, rs1, rs2):
    """Encode one trace.query (see the layout comment above)."""
    if not 0 <= group_base <= 24:
        raise ValueError("trace group base out of range: %r" % (group_base,))
    for v in (rs1, rs2):
        if not 0 <= v <= 31:
            raise ValueError("trace register field out of range: %r" % (v,))
    return _r(OP_CUSTOM1, TRACE_FUNCT7, TRACE_F3_QUERY, group_base,
              rs1, rs2)


def decode_trace(word):
    """Decode one 32-bit word as a trace-group instruction, or
    None if the word is not one."""
    if (word & 0x7F) != OP_CUSTOM1:
        return None
    if ((word >> 25) & 0x7F) != TRACE_FUNCT7:
        return None
    if ((word >> 12) & 0x7) != TRACE_F3_QUERY:
        return None
    return {
        "mnemonic": "trace.query",
        "opcode": OP_CUSTOM1,
        "funct7": TRACE_FUNCT7,
        "funct3": TRACE_F3_QUERY,
        "group_base": (word >> 7) & 0x1F,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "rs2": (word >> 20) & 0x1F,
    }


# SFU group (custom-0): special-function approximations (spec section
# 5 / section 8). Pinned at Mesa-sim milestone S5 (2026-11-29); see
# the erratum E-S5-2 in docs/plans/Shader_ISA_Bringup_Plan.md. Spec section
# 8 reserves custom-0 funct7 0x20-0x26 for the SFU ops in the order
# listed there ("f-reg R-type"); the pinning fixes the remaining
# fields: funct3 = 0, rs2 = 0.
#
#   [31:25]  funct7 = SFU_FUNCT7[mnemonic] (0x20-0x26)
#   [24:20]  rs2 = 0
#   [19:15]  rs1 = source x-register
#   [14:12]  funct3 = 0
#   [11:7]   rd  = destination x-register
#   [6:0]    opcode = custom-0 (0x0B)
#
# Precision is contractual per ADR-0012; the one algorithm per op
# that CL/RTL must reproduce bit-for-bit is docs/spec/top/SFU_Algorithms.md,
# implemented in tools/sfu_ref.py.
SFU_RCP_FUNCT7 = 0x20
SFU_RSQRT_FUNCT7 = 0x21
SFU_SQRT_APPROX_FUNCT7 = 0x22
SFU_SIN_FUNCT7 = 0x23
SFU_COS_FUNCT7 = 0x24
SFU_EXP2_FUNCT7 = 0x25
SFU_LOG2_FUNCT7 = 0x26
SFU_FUNCT7 = {
    "sfu.rcp": SFU_RCP_FUNCT7,
    "sfu.rsqrt": SFU_RSQRT_FUNCT7,
    "sfu.sqrt.approx": SFU_SQRT_APPROX_FUNCT7,
    "sfu.sin": SFU_SIN_FUNCT7,
    "sfu.cos": SFU_COS_FUNCT7,
    "sfu.exp2": SFU_EXP2_FUNCT7,
    "sfu.log2": SFU_LOG2_FUNCT7,
}
SFU_FUNCT3 = 0
_SFU_BY_FUNCT7 = {v: k for k, v in SFU_FUNCT7.items()}


def enc_sfu(mnemonic_or_funct7, rd, rs1):
    """Encode one SFU instruction (see the layout comment above).

    mnemonic_or_funct7 is an SFU_FUNCT7 key (e.g. "sfu.rcp") or a
    funct7 value 0x20-0x26; rd is the destination x-register and rs1
    the source x-register.
    """
    if isinstance(mnemonic_or_funct7, str):
        if mnemonic_or_funct7 not in SFU_FUNCT7:
            raise ValueError("sfu mnemonic out of range: %r"
                             % (mnemonic_or_funct7,))
        funct7 = SFU_FUNCT7[mnemonic_or_funct7]
    else:
        funct7 = mnemonic_or_funct7
        if funct7 not in _SFU_BY_FUNCT7:
            raise ValueError("sfu funct7 out of range: %r" % (funct7,))
    for v in (rd, rs1):
        if not 0 <= v <= 31:
            raise ValueError("sfu register field out of range: %r" % (v,))
    return _r(OP_CUSTOM0, funct7, SFU_FUNCT3, rd, rs1, 0)


def decode_sfu(word):
    """Decode one 32-bit word as an SFU instruction. Returns a dict
    of fields, or None if the word is not an SFU instruction.

    SFU identification: opcode == custom-0, funct7 in 0x20-0x26,
    funct3 == 0 and rs2 == 0.
    """
    if (word & 0x7F) != OP_CUSTOM0:
        return None
    funct7 = (word >> 25) & 0x7F
    if funct7 not in _SFU_BY_FUNCT7:
        return None
    if ((word >> 12) & 0x7) != SFU_FUNCT3 or ((word >> 20) & 0x1F) != 0:
        return None
    return {
        "mnemonic": _SFU_BY_FUNCT7[funct7],
        "opcode": OP_CUSTOM0,
        "funct7": funct7,
        "funct3": SFU_FUNCT3,
        "rd": (word >> 7) & 0x1F,
        "rs1": (word >> 15) & 0x1F,
        "rs2": 0,
    }


# Decoder table: one entry per pinned custom-1 group identifiable by
# opcode + a funct7 mask/value pair. Tex is the first entry whose
# funct7 is not a single fixed value (aux occupies the top 2 bits),
# hence the mask form.
DECODERS = [
    {
        "name": "tex",
        "opcode": OP_CUSTOM1,
        "funct7_mask": 0x1F,
        "funct7_value": TEX_FUNCT5,
        "decode": decode,
    },
    {
        "name": "iatom",
        "opcode": OP_CUSTOM1,
        "funct7_mask": 0x1F,
        "funct7_value": IATOM_FUNCT5,
        "decode": decode_iatom,
    },
    {
        "name": "sprmap",
        "opcode": OP_CUSTOM1,
        "funct7_mask": 0x1F,
        "funct7_value": SPRS_FUNCT5,
        "decode": decode_sprmap,
    },
    {
        "name": "sprpp",
        "opcode": OP_CUSTOM1,
        "funct7_mask": 0x1F,
        "funct7_value": SPRPP_FUNCT5,
        "decode": decode_sprpp,
    },
]

# SFU entries: one per op, each an exact funct7 match on custom-0
# (the tex entry above is the mask form because aux shares funct7).
DECODERS += [
    {
        "name": _mn,
        "opcode": OP_CUSTOM0,
        "funct7_mask": 0x7F,
        "funct7_value": _f7,
        "decode": decode_sfu,
    }
    for _mn, _f7 in SFU_FUNCT7.items()
]

# ---------------------------------------------------------------------------
# Descriptor formats (ADR-0013; HW doc section 6.2 contents, byte layout
# pinned at Mesa-sim S3, 2026-11-28)
#
# Handles are opaque 64-bit byte offsets into the resident descriptor
# tables. There is ONE descriptor per mip level: the descriptor for
# level l of an image lives at handle + l * IMG_DESC_SIZE.
# ---------------------------------------------------------------------------

IMG_DESC_SIZE = 32
# (name, byte offset, size in bytes, type)
IMG_DESC_FIELDS = [
    ("base_va",    0, 8, "u64"),  # this level's data pointer
    ("row_stride", 8, 4, "u32"),  # bytes per row (this level)
    ("img_stride", 12, 4, "u32"),  # bytes per slice/layer (this level)
    ("width",      16, 4, "u32"),
    ("height",     20, 4, "u32"),
    ("depth",      24, 4, "u32"),  # depth, or array layers
    ("format",     28, 1, "u8"),   # DESC_FMT_*
    ("target",     29, 1, "u8"),   # DESC_TARGET_*
    ("tiling",     30, 1, "u8"),   # DESC_TILING_*
    ("levels",     31, 1, "u8"),   # total mip level count of the image
]
assert IMG_DESC_SIZE == IMAGE_DESC_BYTES

SAMP_DESC_SIZE = 16
# (name, byte offset, size in bytes, type); all 1-byte fields are u8.
SAMP_DESC_FIELDS = [
    ("wrap_s",           0, 1, "u8"),   # DESC_WRAP_*
    ("wrap_t",           1, 1, "u8"),   # DESC_WRAP_*
    ("wrap_r",           2, 1, "u8"),   # DESC_WRAP_*
    ("min_filter",       3, 1, "u8"),   # DESC_FILTER_*
    ("mag_filter",       4, 1, "u8"),   # DESC_FILTER_*
    ("mip_filter",       5, 1, "u8"),   # DESC_MIPFILTER_*
    ("compare_func",     6, 1, "u8"),   # 0 = compare off
    ("max_aniso",        7, 1, "u8"),
    ("lod_bias",         8, 4, "f32"),
    ("min_lod_x16",     12, 1, "u8"),   # min_lod * 16, fixed point
    ("max_lod_x16",     13, 1, "u8"),   # max_lod * 16, fixed point
    ("border_color_idx", 14, 1, "u8"),
    ("reserved",        15, 1, "u8"),
]
assert SAMP_DESC_SIZE == SAMPLER_DESC_BYTES

# Image formats carried in the descriptor format byte.
DESC_FMT_NONE = 0
DESC_FMT_R8G8B8A8_UNORM = 1
DESC_FMT_R8G8B8A8_SRGB = 2
DESC_FMT_B8G8R8A8_UNORM = 3
DESC_FMT_B8G8R8A8_SRGB = 4
DESC_FMT_R8_UNORM = 5
DESC_FMT_R8G8_UNORM = 6
DESC_FMT_R16G16B16A16_FLOAT = 7
DESC_FMT_R32_FLOAT = 8
DESC_FMT_R32G32_FLOAT = 9
DESC_FMT_R32G32B32A32_FLOAT = 10
DESC_FMT_R8G8B8A8_SNORM = 11
DESC_FMT_D32_SFLOAT = 12
# The 64-bit formats the sim actually implements for storage/atomic
# use (gates item 8, ruling 12A, 2026-12-14): enumerated from the
# sim's own format handling -- llvmpipe's storage-image list
# (lp_storage_image_format_supported, lp_screen.c), gated by
# lp_storage_render_image_format_supported on the shader-image
# binding and surfaced as VK STORAGE_IMAGE_BIT by lvp_formats.c.
# NOT the whole Vulkan 64-bit family: R64_SFLOAT is absent from
# that list, and the R16G16B16A16 USCALED/SSCALED forms are absent
# and separately rejected as scaled formats for image bindings.
DESC_FMT_R32G32_UINT = 13
DESC_FMT_R32G32_SINT = 14
DESC_FMT_R64_UINT = 15
DESC_FMT_R64_SINT = 16
DESC_FMT_R16G16B16A16_UINT = 17
DESC_FMT_R16G16B16A16_SINT = 18
DESC_FMT_R16G16B16A16_UNORM = 19
DESC_FMT_R16G16B16A16_SNORM = 20

# Texel size in bytes for every DESC_FMT code -- the single source
# (gates item 8, ruling 12A): the block TEX load/store/iatom arms
# take their texel size from this column, never a hardcoded width.
# A code's size is the format's full texel footprint (channels
# packed, no padding), matching util_format_get_blocksize() of the
# corresponding pipe format.
DESC_FMT_TEXEL_BYTES = {
    DESC_FMT_NONE: 0,
    DESC_FMT_R8G8B8A8_UNORM: 4,
    DESC_FMT_R8G8B8A8_SRGB: 4,
    DESC_FMT_B8G8R8A8_UNORM: 4,
    DESC_FMT_B8G8R8A8_SRGB: 4,
    DESC_FMT_R8_UNORM: 1,
    DESC_FMT_R8G8_UNORM: 2,
    DESC_FMT_R16G16B16A16_FLOAT: 8,
    DESC_FMT_R32_FLOAT: 4,
    DESC_FMT_R32G32_FLOAT: 8,
    DESC_FMT_R32G32B32A32_FLOAT: 16,
    DESC_FMT_R8G8B8A8_SNORM: 4,
    DESC_FMT_D32_SFLOAT: 4,
    DESC_FMT_R32G32_UINT: 8,
    DESC_FMT_R32G32_SINT: 8,
    DESC_FMT_R64_UINT: 8,
    DESC_FMT_R64_SINT: 8,
    DESC_FMT_R16G16B16A16_UINT: 8,
    DESC_FMT_R16G16B16A16_SINT: 8,
    DESC_FMT_R16G16B16A16_UNORM: 8,
    DESC_FMT_R16G16B16A16_SNORM: 8,
}
assert sorted(DESC_FMT_TEXEL_BYTES) == list(range(21))

# Texture targets: the gallium pipe_texture_target values verbatim
# (src/gallium/include/pipe/p_defines.h, verified 2026-11-28). This
# gallium has no 2D_MS / 2D_MS_ARRAY targets: the enum ends at
# CUBE_ARRAY = 8 and PIPE_MAX_TEXTURE_TYPES = 9 (multisample is a
# separate resource property, not a target).
DESC_TARGET_BUFFER = 0      # PIPE_BUFFER
DESC_TARGET_1D = 1          # PIPE_TEXTURE_1D
DESC_TARGET_2D = 2          # PIPE_TEXTURE_2D
DESC_TARGET_3D = 3          # PIPE_TEXTURE_3D
DESC_TARGET_CUBE = 4        # PIPE_TEXTURE_CUBE
DESC_TARGET_RECT = 5        # PIPE_TEXTURE_RECT
DESC_TARGET_1D_ARRAY = 6    # PIPE_TEXTURE_1D_ARRAY
DESC_TARGET_2D_ARRAY = 7    # PIPE_TEXTURE_2D_ARRAY
DESC_TARGET_CUBE_ARRAY = 8  # PIPE_TEXTURE_CUBE_ARRAY

# Wrap modes: the gallium pipe_tex_wrap values verbatim (verified
# 2026-11-28; note CLAMP = 1 precedes CLAMP_TO_EDGE = 2 in gallium).
DESC_WRAP_REPEAT = 0                 # PIPE_TEX_WRAP_REPEAT
DESC_WRAP_CLAMP = 1                  # PIPE_TEX_WRAP_CLAMP
DESC_WRAP_CLAMP_TO_EDGE = 2          # PIPE_TEX_WRAP_CLAMP_TO_EDGE
DESC_WRAP_CLAMP_TO_BORDER = 3        # PIPE_TEX_WRAP_CLAMP_TO_BORDER
DESC_WRAP_MIRROR_REPEAT = 4          # PIPE_TEX_WRAP_MIRROR_REPEAT
DESC_WRAP_MIRROR_CLAMP = 5           # PIPE_TEX_WRAP_MIRROR_CLAMP
DESC_WRAP_MIRROR_CLAMP_TO_EDGE = 6   # PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE
DESC_WRAP_MIRROR_CLAMP_TO_BORDER = 7  # PIPE_TEX_WRAP_MIRROR_CLAMP_TO_BORDER

# Filters: the gallium pipe_tex_filter values verbatim.
DESC_FILTER_NEAREST = 0  # PIPE_TEX_FILTER_NEAREST
DESC_FILTER_LINEAR = 1   # PIPE_TEX_FILTER_LINEAR

# Mip filters: the gallium pipe_tex_mipfilter values verbatim
# (verified 2026-11-28; gallium orders NEAREST/LINEAR/NONE).
DESC_MIPFILTER_NEAREST = 0  # PIPE_TEX_MIPFILTER_NEAREST
DESC_MIPFILTER_LINEAR = 1   # PIPE_TEX_MIPFILTER_LINEAR
DESC_MIPFILTER_NONE = 2     # PIPE_TEX_MIPFILTER_NONE

DESC_TILING_LINEAR = 0

# ---------------------------------------------------------------------------
# Param-block handle area (FS; spec section 9: the param block layout
# is a software contract, pinned here at Mesa-sim S3, 2026-11-28;
# re-packed from 64-bit qwords to 32-bit words at Landing 1,
# 2026-12-12, per the SPR/RV32 design record section 4: every value
# in the block -- buffer bases, table bases, handles -- is a 32-bit
# GPU address or a 32-bit id, so the word indices below are
# numerically the old qword indices and the block halves in bytes)
#
# Words 0..3 publish the resident descriptor tables. The handle
# area proper is ONE word per tex slot, starting at word 4: a tex
# slot is one deduplicated descriptor reference (constant-buffer
# index, byte offset, image-vs-sampler kind) traced by the
# translator, and its word carries that slot's handle (an opaque
# 32-bit byte offset into the image or sampler table above,
# according to the slot's kind). A tex instruction names two slots
# (image and sampler) and reads both handles from their words.
# The translator caps a program at PARAM_MAX_TEX_SLOTS slots and
# declines the variant beyond that. Slots 0..31 (the base area)
# occupy handle words 4..35 -- exactly the space ahead of the FS
# constant-buffer bases at word 36 (see the FS map at
# PARAM_FS_CONST_BASE_W). Section 9 amendment (2026-12-25,
# entrants L4): slots 32..PARAM_MAX_TEX_SLOTS-1 (the extended
# area) append past each stage block's previous end -- FS handle
# words PARAM_FS_EXT_HANDLE_W.. and count words
# PARAM_FS_EXT_COUNT_W.., CS/VS likewise under their constants --
# so every pre-amendment offset is preserved and a program using
# at most 32 slots translates byte-identically. The cap is sized
# from the measured decline population (descriptorset_random +
# descriptor_buffer/mutable + sparse_filling input attachments:
# max slots needed per stage recorded in the L4 landing record);
# the count words follow the same base/extended split.
# ---------------------------------------------------------------------------

PARAM_IMG_TABLE_BASE_W = 0    # u32: image descriptor table base VA
PARAM_IMG_TABLE_BYTES_W = 1   # u32: image descriptor table size, bytes
PARAM_SAMP_TABLE_BASE_W = 2   # u32: sampler descriptor table base VA
PARAM_SAMP_TABLE_BYTES_W = 3  # u32: sampler descriptor table size, bytes
PARAM_FIRST_HANDLE_W = 4
PARAM_BASE_TEX_SLOTS = 32  # base-area slots (handle words 4..35)
PARAM_MAX_TEX_SLOTS = 192  # total slots incl. extended area (L4)


# ---------------------------------------------------------------------------
# Param-block buffer area (CS; spec section 9: the param block layout
# is a software contract, pinned here at Mesa-sim S4, 2026-11-28;
# re-packed to 32-bit words at Landing 1, see the handle-area block
# above)
#
# Words [0, 32) hold shader-storage buffer base VAs by binding index;
# words [32, 48) hold constant-buffer base VAs by binding index. The
# counts mirror gallium's LP_MAX_TGSI_SHADER_BUFFERS (32) and
# LP_MAX_TGSI_CONST_BUFFERS (16): the Mesa sim's CS shim publishes
# the lp_jit_resources bases as GPU addresses (region-table bases,
# Landing 1), and the translator's load_ssbo / load_ubo lowerings
# read the base for their binding from these words and add the
# access offset.
#
# Amendment (user ruling, 2026-12-07): the CS block appends the
# FS-identical handle area after the buffer area -- words 48..51
# publish the resident descriptor tables and words 52..83 carry the
# tex-slot handles, exactly the FS area's shape (see the handle-area
# block above) at a stage-specific base. The translator reads handles
# through the stage-dependent base (FS: PARAM_FIRST_HANDLE_W; CS:
# PARAM_CS_FIRST_HANDLE_W), the CS shim publishes tables/handles via
# the same builder the FS shim uses, and the block model's CS param
# block follows at PARAM_CS_WORDS. Before the amendment the CS
# block ended at word 48 and CS tex/image programs had no handle
# area at all (their handle reads would have aliased SSBO bases).
# ---------------------------------------------------------------------------

PARAM_CS_SSBO_BASE_W = 0     # + binding (0..31): u32 SSBO base VA
PARAM_CS_CONST_BASE_W = 32   # + binding (0..15): u32 const-buffer base VA
PARAM_CS_IMG_TABLE_BASE_W = 48    # u32: image descriptor table base VA
PARAM_CS_IMG_TABLE_BYTES_W = 49   # u32: image descriptor table size, bytes
PARAM_CS_SAMP_TABLE_BASE_W = 50   # u32: sampler descriptor table base VA
PARAM_CS_SAMP_TABLE_BYTES_W = 51  # u32: sampler descriptor table size, bytes
PARAM_CS_FIRST_HANDLE_W = 52      # + slot (0..31): base handle words

# Robust-access size areas (appended 2026-12-18, diverged61 fix):
# the bound a native backend checks an unflagged (robust) buffer
# access against is the descriptor's num_elements.  The descriptor
# address form reads it from the descriptor record; these areas
# publish the same value for the index address form, in the
# record's units (const buffers: 32-bit units; SSBOs: bytes).
# Unbound slots publish 0, so every robust access to them reads 0 /
# is dropped, exactly as natively.  See
# docs/records/diverged61-2026-12-18.md.
PARAM_CS_CONST_SIZE_W = 84   # + binding (0..15): u32 const num_elements
PARAM_CS_SSBO_SIZE_W = 100   # + binding (0..31): u32 SSBO num_elements

# Dynamic-slot count area (section 9 amendment, 2026-12-24,
# handle-chain admission): 32 words appended after the CS block,
# one per tex slot. A dynamically-indexed descriptor-array slot
# whose element count the shader does not declare (runtime-sized
# array, several array bindings, RT dispatcher) resolves its
# exact count at launch from the bound set's noted binding
# extent; the builder publishes the resolved count here and the
# translator's index guard loads it (idx >= count selects the
# all-ones handle). Static slots and declared-count dynamic
# slots publish their count or 0; only the guard reads the word,
# and only for a launch-resolved slot. FS words 106..137 and
# VS words 132..163 are the same area under stage constants.
PARAM_CS_FIRST_COUNT_W = 132  # + slot (0..31): dynamic element count
# Extended tex-slot area (L4, 2026-12-25): slots 32..191 append
# past the previous block end (164): handle words 164..323,
# then count words 324..483.
PARAM_CS_EXT_HANDLE_W = 164  # + (slot - 32): extended handle words
PARAM_CS_EXT_COUNT_W = 324  # + (slot - 32): extended count words
PARAM_CS_WORDS = 484


def param_handle_word(index):
    """FS param word carrying tex slot `index`'s handle."""
    if not 0 <= index < PARAM_MAX_TEX_SLOTS:
        raise ValueError("tex slot index out of range: %r" % (index,))
    if index < PARAM_BASE_TEX_SLOTS:
        return PARAM_FIRST_HANDLE_W + index
    return PARAM_FS_EXT_HANDLE_W + (index - PARAM_BASE_TEX_SLOTS)


def param_fs_count_word(index):
    """FS param word carrying tex slot `index`'s dynamic count."""
    if not 0 <= index < PARAM_MAX_TEX_SLOTS:
        raise ValueError("tex slot index out of range: %r" % (index,))
    if index < PARAM_BASE_TEX_SLOTS:
        return PARAM_FS_FIRST_COUNT_W + index
    return PARAM_FS_EXT_COUNT_W + (index - PARAM_BASE_TEX_SLOTS)


def param_cs_handle_word(index):
    """CS param word carrying tex slot `index`'s handle."""
    if not 0 <= index < PARAM_MAX_TEX_SLOTS:
        raise ValueError("tex slot index out of range: %r" % (index,))
    if index < PARAM_BASE_TEX_SLOTS:
        return PARAM_CS_FIRST_HANDLE_W + index
    return PARAM_CS_EXT_HANDLE_W + (index - PARAM_BASE_TEX_SLOTS)


def param_cs_count_word(index):
    """CS param word carrying tex slot `index`'s dynamic count."""
    if not 0 <= index < PARAM_MAX_TEX_SLOTS:
        raise ValueError("tex slot index out of range: %r" % (index,))
    if index < PARAM_BASE_TEX_SLOTS:
        return PARAM_CS_FIRST_COUNT_W + index
    return PARAM_CS_EXT_COUNT_W + (index - PARAM_BASE_TEX_SLOTS)


# ---------------------------------------------------------------------------
# Param-block buffer + handle areas (VS; spec section 9 amendment,
# 2026-12-20, xlate B-VSMEM + B-VSTEX)
#
# Before this amendment the VS launch carried no param-block layout
# at all: a0 pointed at a 16-word zero placeholder and the translator
# declined every VS param-block reader (the compute-intrinsic and
# tex stage gates), so no word was consumed by anything and there is
# no legacy layout to preserve.  The amendment pins a full VS block
# whose buffer and handle areas mirror the CS areas word-for-word --
# SSBO bases [0,32), const bases [32,48), the handle area at
# [48,84), and the robust-access size areas at [84,132) -- under
# VS-specific constants, so the stages can diverge later without
# renumbering either.  The VS shim publishes the launch's
# lp_jit_resources exactly as the CS shim publishes its own
# (descriptor-set shadows and translated copies; an unresolvable
# binding refuses the launch, never a fabricated descriptor), the
# translator admits the buffer/image memory surface at the VS stage
# against these words, and the block model's VS launches hand the
# interpreter a zeroed window of this size (block launch state
# carries no VS bindings yet, so the bases read 0 = unbound, as the
# block CS handle area is zeroed).  The rest of the VS launch ABI --
# a1 = attribute record, a2 = output record, a3 = output stride, the
# stage CSRs -- is unchanged.
# ---------------------------------------------------------------------------

PARAM_VS_SSBO_BASE_W = 0     # + binding (0..31): u32 SSBO base VA
PARAM_VS_CONST_BASE_W = 32   # + binding (0..15): u32 const-buffer base VA
PARAM_VS_IMG_TABLE_BASE_W = 48    # u32: image descriptor table base VA
PARAM_VS_IMG_TABLE_BYTES_W = 49   # u32: image descriptor table size, bytes
PARAM_VS_SAMP_TABLE_BASE_W = 50   # u32: sampler descriptor table base VA
PARAM_VS_SAMP_TABLE_BYTES_W = 51  # u32: sampler descriptor table size, bytes
PARAM_VS_FIRST_HANDLE_W = 52      # + slot (0..31): base handle words
PARAM_VS_CONST_SIZE_W = 84   # + binding (0..15): u32 const num_elements
PARAM_VS_SSBO_SIZE_W = 100   # + binding (0..31): u32 SSBO num_elements
PARAM_VS_FIRST_COUNT_W = 132  # + slot (0..31): dynamic count (2026-12-24)
# Extended tex-slot area (L4, 2026-12-25): as CS, past word 164.
PARAM_VS_EXT_HANDLE_W = 164  # + (slot - 32): extended handle words
PARAM_VS_EXT_COUNT_W = 324  # + (slot - 32): extended count words
PARAM_VS_WORDS = 484


def param_vs_handle_word(index):
    """VS param word carrying tex slot `index`'s handle."""
    if not 0 <= index < PARAM_MAX_TEX_SLOTS:
        raise ValueError("tex slot index out of range: %r" % (index,))
    if index < PARAM_BASE_TEX_SLOTS:
        return PARAM_VS_FIRST_HANDLE_W + index
    return PARAM_VS_EXT_HANDLE_W + (index - PARAM_BASE_TEX_SLOTS)


def param_vs_count_word(index):
    """VS param word carrying tex slot `index`'s dynamic count."""
    if not 0 <= index < PARAM_MAX_TEX_SLOTS:
        raise ValueError("tex slot index out of range: %r" % (index,))
    if index < PARAM_BASE_TEX_SLOTS:
        return PARAM_VS_FIRST_COUNT_W + index
    return PARAM_VS_EXT_COUNT_W + (index - PARAM_BASE_TEX_SLOTS)


# ---------------------------------------------------------------------------
# Param-block areas for the remaining graphics stages (TES/TCS/GS/
# MESH/TASK; spec section 9 amendment, stage execution landing 1,
# 2026-12-26, diag-stages.md section 1.3): each stage's block reuses
# the CS/VS 484-word layout word-for-word under its own constants --
# SSBO bases [0,32), const bases [32,48), handle area [48,84),
# robust-access size areas [84,132), dynamic count area [132,164),
# extended handle area [164,324), extended count area [324,484) --
# so buffer/tex publication and the translator's buffer helpers
# reuse the CS/VS code unchanged, and established offsets never
# shift. The one param-tail exception is TES: the patch's tessellation
# levels append past the shared block (outer [484,488), inner
# [488,490), f32 each), the values the host tessellator consumed for
# this patch (TCS-written, or the draw defaults when no TCS wrote
# them); gl_TessLevelOuter/Inner in TES read exactly these words.
# Launch state beyond the param block rides a1/a2/a3 + CSRs + shim
# state records (memory carriage; no new ISA op for emit/launch).
# ---------------------------------------------------------------------------

def _stage_param_aliases():
    out = {}
    for stage in ("TES", "TCS", "GS", "MESH", "TASK"):
        out["PARAM_%s_SSBO_BASE_W" % stage] = PARAM_CS_SSBO_BASE_W
        out["PARAM_%s_CONST_BASE_W" % stage] = PARAM_CS_CONST_BASE_W
        out["PARAM_%s_IMG_TABLE_BASE_W" % stage] = \
            PARAM_CS_IMG_TABLE_BASE_W
        out["PARAM_%s_IMG_TABLE_BYTES_W" % stage] = \
            PARAM_CS_IMG_TABLE_BYTES_W
        out["PARAM_%s_SAMP_TABLE_BASE_W" % stage] = \
            PARAM_CS_SAMP_TABLE_BASE_W
        out["PARAM_%s_SAMP_TABLE_BYTES_W" % stage] = \
            PARAM_CS_SAMP_TABLE_BYTES_W
        out["PARAM_%s_FIRST_HANDLE_W" % stage] = PARAM_CS_FIRST_HANDLE_W
        out["PARAM_%s_CONST_SIZE_W" % stage] = PARAM_CS_CONST_SIZE_W
        out["PARAM_%s_SSBO_SIZE_W" % stage] = PARAM_CS_SSBO_SIZE_W
        out["PARAM_%s_FIRST_COUNT_W" % stage] = PARAM_CS_FIRST_COUNT_W
        out["PARAM_%s_EXT_HANDLE_W" % stage] = PARAM_CS_EXT_HANDLE_W
        out["PARAM_%s_EXT_COUNT_W" % stage] = PARAM_CS_EXT_COUNT_W
        out["PARAM_%s_WORDS" % stage] = PARAM_CS_WORDS
    return out


globals().update(_stage_param_aliases())
del _stage_param_aliases

# TES tessellation-level tail (see the block comment above).
PARAM_TES_TESS_LEVEL_W = 484  # + 0..3 outer, + 4..5 inner: f32 levels
PARAM_TES_WORDS = 490


# ---------------------------------------------------------------------------
# Param-block FS constant-buffer bases (FS; spec section 9). Words
# 36..51 carry the base VAs of the 16 constant buffers
# (LP_MAX_TGSI_CONST_BUFFERS) for FS load_ubo; llvmpipe carries
# Vulkan push constants as UBO 0. The area starts exactly where the
# handle area ends (4 + PARAM_MAX_TEX_SLOTS = 36), so the two areas
# are disjoint by construction, and words 52..67 are the FS SSBO
# bases (pinned at M5, PARAM_FS_SSBO_BASE_W below). The
# Mesa sim's FS shim publishes all 16 bases unconditionally.
# ---------------------------------------------------------------------------

PARAM_FS_CONST_BASE_W = 36   # + binding (0..15): u32 const-buffer base VA
PARAM_FS_NR_CONST_BASES = 16  # words 36..51; 52..67: FS SSBO bases (M5)


# ---------------------------------------------------------------------------
# Param-block FS position area (FS; spec section 9: the param block
# layout is a software contract, pinned here at Mesa-sim S5,
# 2026-11-29; see the erratum E-S5-1 in
# docs/plans/Shader_ISA_Bringup_Plan.md)
#
# The areas above bound the FS param block: words 0..3 are the
# descriptor tables, 4..35 are tex-slot handles (at most 32 slots),
# 36..51 are the constant-buffer bases, and 52..67 are the FS
# SSBO bases (pinned at M5, PARAM_FS_SSBO_BASE_W below).
# Word 68, at byte offset 68*4 =
# 272, publishes the position slot's plane coefficients: six
# consecutive f32 [z_a0, z_dadx, z_dady, w_a0, w_dadx, w_dady] -- the
# z and w (1/w) planes of gl_FragCoord, in the same coefficient
# convention as interp (value = fmaf(dadx, (float)pix_x, a0) then
# fmaf(dady, (float)pix_y, .)). gl_FragCoord.x/.y are not in the
# block: they are (float)pix.x + 0.5f / (float)pix.y + 0.5f from the
# pix CSRs (0x8D0/0x8D1).
# ---------------------------------------------------------------------------

PARAM_FS_POS_W = 68  # six f32 at byte offset 272: see the layout above


# ---------------------------------------------------------------------------
# Param-block FS SSBO bases (FS; spec section 9). Words 52..67
# carry the base VAs of the 16 SSBO bindings for FS load_ssbo /
# store_ssbo -- the FS counterpart of the CS map's words [0,32).
# The area was reserved (published as zero) through S5; pinned at
# block-validation milestone M5 (2026-11-29), when the first
# SSBO-reading FS (rtquery's vertex fetch) reached the pipeline.
# See erratum E-M5-2 in docs/plans/Shader_ISA_Bringup_Plan.md.
# ---------------------------------------------------------------------------

PARAM_FS_SSBO_BASE_W = 52    # + binding (0..15): u32 SSBO base VA
PARAM_FS_NR_SSBO_BASES = 16   # words 52..67

# Robust-access size areas (appended 2026-12-18, diverged61 fix;
# the FS counterpart of the CS areas above): words 74..89 publish
# the const buffers' num_elements (32-bit units) beside their
# bases and words 90..105 the SSBOs' num_elements (bytes).  The FS
# block previously ended at word 73 (the position area's six f32
# occupy 68..73).  Unbound slots publish 0.
PARAM_FS_CONST_SIZE_W = 74   # + binding (0..15): u32 const num_elements
PARAM_FS_SSBO_SIZE_W = 90    # + binding (0..15): u32 SSBO num_elements
PARAM_FS_FIRST_COUNT_W = 106  # + slot (0..31): dynamic count (2026-12-24)
# Extended tex-slot area (L4, 2026-12-25): slots 32..191 append
# past the previous block end (138): handle words 138..297,
# then count words 298..457.
PARAM_FS_EXT_HANDLE_W = 138  # + (slot - 32): extended handle words
PARAM_FS_EXT_COUNT_W = 298  # + (slot - 32): extended count words
PARAM_FS_WORDS = 458
PARAM_FS_POS_COEF_F32S = ["z_a0", "z_dadx", "z_dady",
                          "w_a0", "w_dadx", "w_dady"]
