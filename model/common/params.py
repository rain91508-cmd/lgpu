"""LGPU model parameters — parameters, never constants.

Every model level (FL, CL, RTL) and the trace harness read this single
parameter set. Values are the Base Model Spec defaults (B580-class
configuration); scaling a design point means overriding fields here,
never editing a model. Per-slice quantities must scale with SLICES
(base spec scaling rules: DRAM bandwidth and L2 grow per slice).

Source: docs/spec/top/Base_Model_Spec_LAVA-GPU.md.
"""

from dataclasses import asdict, dataclass


@dataclass
class LGPUParams:
    # Organization (base spec section 2: 5 slices x 4 Xe-cores).
    SLICES: int = 5
    CORES_PER_SLICE: int = 4
    XVES_PER_CORE: int = 8        # XVE vector engines per Xe-core
    SAMPLERS_PER_CORE: int = 8    # texture/sampler units per Xe-core

    # Warp execution (ISA spec ADR-0010): the architectural warp is 32
    # threads; the physical datapath is 16 lanes, so one warp
    # instruction executes in two passes. Physical width is an
    # implementation choice and may differ per model level.
    WARP_WIDTH: int = 32
    PHYS_SIMD_WIDTH: int = 16

    # Per-core storage.
    SLM_PER_CORE_KB: int = 256        # unified L1/SLM per Xe-core
    TEX_CACHE_PER_CORE_KB: int = 32   # texture cache per Xe-core

    # Tile rendering (D5: 4x MSAA guaranteed at the worst case).
    TILE_SIZE: int = 64                       # 64x64 pixel tiles
    TILE_SRAM_COLOR_KB: int = 512             # per slice
    TILE_SRAM_DEPTH_KB: int = 128             # per slice
    MSAA_MAX: int = 4

    # Shared memory system.
    L2_MB: int = 18                   # chip-wide L2, point of coherence
    DRAM_BW_GBS_TOTAL: int = 456      # 192-bit GDDR6; ~90 GB/s per slice

    def as_dict(self):
        return asdict(self)

    @property
    def dram_bw_gbs_per_slice(self):
        return self.DRAM_BW_GBS_TOTAL / self.SLICES


# The default design point.
DEFAULT = LGPUParams()
