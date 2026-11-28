"""Shared Xlgpu shader ISA definition for LGPU (LAVA-GPU).

This module is the machine-readable companion to LGPU_Shader_ISA_Spec.md
(in this directory) and the ONE source of truth shared by the FL model,
the compiler retarget, and the RTL decoder: CSR addresses, instruction
group membership, and descriptor constants live here and nowhere else.
If this file and the spec disagree, that is a bug in one of them — fix
both together.

Base ISA: rv64imafd_zicsr_zba_zbb_zbs_zca_zfh_xlgpu
(RV64IMAFD + Zfh + Zicsr + Zba/Zbb/Zbs + Zca + the Xlgpu custom
extension; D-ISA-11: FP16/FP64 via the standard extensions, no packed
forms. Explicitly not RVV — SIMT lanes are the vector model.)

Skeleton only: definitions, no execution logic.
"""

# ---------------------------------------------------------------------------
# Architectural constants
# ---------------------------------------------------------------------------

MARCH = "rv64imafd_zicsr_zba_zbb_zbs_zca_zfh_xlgpu"

# D-ISA-10: the architectural warp is 32 threads. The physical SIMD width
# is an implementation choice (model/common/params.py: PHYS_SIMD_WIDTH);
# a warp may execute over multiple cycles.
WARP_WIDTH = 32

# Mask-stack depth equals the warp width; overflow is provably
# unreachable for two-way divergence (D-ISA-9) and faults the warp
# defensively.
MASK_STACK_DEPTH = WARP_WIDTH

# Descriptor formats (HW doc section 6). Descriptors are referenced by
# handle into the resident descriptor tables (D-ISA-13), never by raw
# address from shader code.
IMAGE_DESC_BYTES = 32
SAMPLER_DESC_BYTES = 16

# SLM aperture (spec section 6): core-local shared memory is mapped at
# SLM_APERTURE_BASE + [0, lgpu.slmsize). Accesses never leave the core.
SLM_APERTURE_BASE = 0xFFFE_0000_0000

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
}

# Configuration — uniform, read-only.
CSR_CONFIG = {
    0x8E0: "lgpu.warpwidth",  # 32; exposed, not hidden (PTX WARP_SZ precedent)
    0x8E1: "lgpu.stage",      # stage enum: 0 VS, 1 FS, 2 CS (others reserved)
    0x8E2: "lgpu.slmsize",    # SLM bytes available to this workgroup
}

# All Xlgpu CSRs, address -> name.
CSRS = {}
for _group in (CSR_IDENTITY_PER_LANE, CSR_IDENTITY_UNIFORM,
               CSR_GRAPHICS, CSR_CONFIG):
    CSRS.update(_group)
del _group

# Shader stage enum (lgpu.stage).
STAGE_VS = 0
STAGE_FS = 1
STAGE_CS = 2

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
# and invisible from a single thread (D-ISA-7/8/9 rulings).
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

# 5.2 Lane data exchange (collectives). shfl forms exist on x-registers
# (64-bit) and f-registers (32-bit, "shfl.f.*"). redux.op: op in
# {add, min, max} x {f32, s32, u32} and {and, or, xor} x {s32}; FP add
# reduction order is implementation-defined (documented, as in PTX).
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
# handles (D-ISA-13); coordinates/results occupy consecutive f-registers
# from the named base register. Sends issue to the sampler unit and
# complete asynchronously under the hardware scoreboard interlock.
TEX_SENDS = [
    "tex.sample",      # filtered sample, implicit LOD from quad derivatives
    "tex.sample.lod",  # filtered sample, explicit per-lane LOD
    "tex.sample.bias", # filtered sample, LOD bias added
    "tex.fetch",       # integer texel fetch, no filtering, no sampler
    "tex.gather",      # gather one component from the 2x2 footprint
    "tex.load",        # storage-image load (no sampler, no filtering)
    "tex.store",       # storage-image store
    "tex.size",        # image dimensions query
    "tex.levels",      # mip level count query
]

# 5.4 Graphics I/O. No VS export instruction in v1 (D-ISA-4): VS outputs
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
# per D-ISA-12: PTX .approx error ceilings, one FL-defined algorithm per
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

# Reserved for the Stage 4 RTU: the `trace` opcode (custom-1 space).
RESERVED_OPCODES = ["trace"]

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
# potentially divergent branch (D-ISA-7). The 13-bit signed byte offset
# in bits [24:12] gives the reconvergence point relative to the
# setrecon's own PC; the branch that follows decides divergence.
# funct7 = 0x00, funct3 = 0, rd field = 0.
SETRECON_FUNCT7 = 0x00

# kill / endpgm (custom-0): R-type layout, rs1/rs2/rd = 0.
# funct7 = 0x03, funct3 selects: 0 = kill, 1 = endpgm.
MASKCTL_FUNCT7 = 0x03
KILL_FUNCT3 = 0
ENDPGM_FUNCT3 = 1

# rtwrite / zwrite (custom-1, send class): funct7 = 0x02, funct3 selects:
# 0 = rtwrite, 1 = zwrite. For rtwrite, rs1 names the x-register holding
# the render-target index and the rd-position field [11:7] names the
# first of four consecutive f-registers (r, g, b, a). For zwrite the
# rd-position field names the single f-register holding depth; rs1 = 0.
GFXIO_FUNCT7 = 0x02
RTWRITE_FUNCT3 = 0
ZWRITE_FUNCT3 = 1


def enc_setrecon(offset):
    """setrecon offset: offset is a signed byte offset, -4096..4094, even."""
    if offset % 2 or not -4096 <= offset <= 4094:
        raise ValueError("setrecon offset out of range: %r" % (offset,))
    imm13 = offset & 0x1FFF
    return ((SETRECON_FUNCT7 << 25) | (imm13 << 12) | (0 << 7) | OP_CUSTOM0)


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


# interp (custom-1, send class): funct7 = 0x01 (spec section 8 reserves
# custom-1 funct7=0x01 for interp, "mode in imm"). Pinned at Mesa-sim
# milestone S2 (2026-11-28). XS-style layout, all non-opcode fields are
# immediates except the destination:
#   [11:7]   rd   = destination f-register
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
# docs/Shader_ISA_Bringup_Plan.md.
INTERP_FUNCT7 = 0x01

# interp mode bits (spec section 5.4). mode = 0 is the default:
# perspective-correct (smooth) interpolation at the pixel center.
INTERP_MODE_NOPERSPECTIVE = 0x01  # linear (no perspective divide)
INTERP_MODE_FLAT = 0x02           # provoking-vertex value (a0) broadcast
INTERP_MODE_CENTROID = 0x04       # evaluate at the centroid
INTERP_MODE_AT_SAMPLE = 0x08      # evaluate at the named sample
# mode bit 4 (0x10) is reserved, must be 0.


def enc_interp(attr, mode, fdst):
    if not 0 <= attr <= 255:
        raise ValueError("interp attr out of range: %r" % (attr,))
    if not 0 <= mode <= 0x0F:
        raise ValueError("interp mode out of range: %r" % (mode,))
    if not 0 <= fdst <= 31:
        raise ValueError("interp fdst out of range: %r" % (fdst,))
    return ((INTERP_FUNCT7 << 25) | (mode << 20) | ((attr & 0x1F) << 15)
            | (((attr >> 5) & 0x7) << 12) | (fdst << 7) | OP_CUSTOM1)

