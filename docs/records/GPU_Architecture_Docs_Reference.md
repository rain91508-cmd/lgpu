---
kind: landing
date: 2026-12-01
topic: gpu-architecture-docs-reference
queue-id: none
blocks: []
supersedes: []
---

# Open GPU Architecture & Programming Documentation — NVIDIA / AMD / Intel

Collected 2026-11-27 for the Lavapipe-based hardware GPU modeling project.
All documents below are publicly accessible from the vendor (no NDA);
"openness" notes flag where a vendor's public set stops.

## NVIDIA

| Document | Type | What it covers |
|---|---|---|
| **Architecture whitepapers** (per generation: Volta, Turing, Ampere, Hopper, Blackwell; consumer and datacenter editions) | Architecture | Full-chip block diagram, GPC/TPC/SM hierarchy, SM internals (issue, register file, tensor cores), memory subsystem (L2, HBM/GDDR), RT cores, raster engine / ROP counts. Marketing-filtered but quantitatively specific. |
| **CUDA Programming Guide** | Programming + architecture model | The CUDA programming model, SIMT execution, memory hierarchy as exposed to software, compute-capability tables (per-SM limits: warps, registers, shared memory). The canonical "how the machine is programmed" document. |
| **Per-architecture Tuning Guides** (Volta/Ampere/Hopper/Blackwell Tuning Guide) | Programming / microarchitecture | Occupancy limits, SM resource numbers, memory-system behavior, new-feature usage (TMA, thread-block clusters). The most numbers-dense public NVIDIA docs after the whitepapers. |
| **PTX ISA** (Parallel Thread Execution) | ISA (virtual) | The full virtual ISA: programming model, memory consistency model, state spaces, every instruction. This is the lowest level NVIDIA documents publicly. |
| CUDA C++ Best Practices Guide; Runtime/Driver API references | Programming | API semantics and optimization practice. |

**Openness gaps:** no public native machine ISA (SASS) documentation, no
register-level/MMIO documentation, and graphics fixed-function detail
(rasterizer, ROP internals) appears only as block diagrams and throughput
numbers in whitepapers. NVIDIA documents the *compute* machine deeply and
the *graphics* machine shallowly.

Links:
- RTX Blackwell GPU Architecture whitepaper: https://images.nvidia.com/aem-dam/Solutions/geforce/blackwell/nvidia-rtx-blackwell-gpu-architecture.pdf
- NVIDIA RTX PRO Blackwell GPU Architecture: https://www.nvidia.com/content/dam/en-zz/Solutions/design-visualization/quadro-product-literature/pdf/NVIDIA-RTX-Blackwell-PRO-GPU-Architecture-v1_1.pdf
- NVIDIA H100 (Hopper) whitepaper: https://resources.nvidia.com/en-us-hopper-architecture/nvidia-h100-tensor-c
- CUDA Programming Guide: https://docs.nvidia.com/cuda/cuda-c-programming-guide/index.html
- Blackwell Tuning Guide: https://docs.nvidia.com/cuda/archive/13.4.2/pdf/Blackwell_Tuning_Guide.pdf
- Hopper Tuning Guide: https://docs.nvidia.com/cuda/hopper-tuning-guide/index.html
- PTX ISA: https://docs.nvidia.com/cuda/archive/12.6.0/parallel-thread-execution/index.html

## AMD

| Document | Type | What it covers |
|---|---|---|
| **ISA Reference Guides** (per generation: RDNA 1–4, RDNA 3.5, CDNA 1–4, plus GCN/Vega lineage back to R600) | ISA + shader-core microarchitecture | Complete shader-core execution model: wavefront (wave32/wave64) scheduling, program state, register files, memory-hierarchy interaction, **every instruction with encodings** (RDNA 3 guide: 606 pages). The deepest shader-core docs any vendor publishes. Scope note: shader core only — not the other IP blocks. |
| **Machine-readable ISA specifications** (XML + IsaDecoder API, GPUOpen/GitHub) | ISA (machine-readable) | The same ISA content as XML: instructions, encodings, operands, formats — usable directly by tools/models. Covers CDNA 1–5 and RDNA 1–4/3.5. |
| **Architecture whitepapers** (RDNA series; CDNA series — e.g. "Introducing AMD CDNA 3 Architecture") | Architecture | Chip/block organization: compute units, ACE schedulers, hardware queues, Infinity Cache/Fabric, HBM subsystem, chiplet construction (MI300: XCD + IOD). |
| **ROCm / HIP Programming Guide** (incl. "Hardware implementation" chapter) | Programming + architecture | HIP programming model and a per-generation CU microarchitecture description (sequencer, warp pools, SIMD pipelines, matrix cores, LDS). |
| **RDNA 3 MES firmware document** (GPUOpen) | Architecture (control plane) | The Micro Engine Scheduler firmware + Queue Manager hardware that schedule graphics/compute work — a rare public look at a GPU's control/scheduling block. |
| GPUOpen performance guides & presentations (e.g. "Get the best out of RDNA 3") | Programming | Draw/dispatch submission costs, context rolls, occupancy and bandwidth practice. |

**Openness:** AMD is the most open at the shader-core level (full ISA with
encodings, machine-readable form) and publishes real whitepapers, but —
like NVIDIA — does not publish register-level programming manuals for the
graphics/compute engines.

Links:
- GPU architecture documentation index (ISA refs + whitepapers + microarchitecture + perf counters, per generation): https://rocm.docs.amd.com/en/latest/reference/gpu-arch/index.html
- GPU architecture programming documentation hub (PDFs incl. MES firmware doc): https://gpuopen.com/amd-gpu-architecture-programming-documentation/
- RDNA 3 ISA guide announcement: https://gpuopen.com/news/rdna3-isa-guide-now-available/
- Machine-readable ISA specs: https://gpuopen.com/machine-readable-isa/
- CDNA 3 whitepaper: amd.com, "Introducing AMD CDNA 3 Architecture" (also linked from the ROCm index above)
- ROCm Programming Guide — Hardware implementation: https://rocm-handbook.amd.com/projects/amd-rocm-programming-guide/en/latest/conceptual/introduction/hw_impl.html

## Intel

| Document | Type | What it covers |
|---|---|---|
| **Open Source Programmer's Reference Manuals (PRMs)** — per platform, Gen9 → Xe (Skylake … Tiger Lake, DG1; full sets end at Gen12) | **Hardware programming (register level)** | The most detailed public GPU docs from any vendor: 14 volumes per platform — command streamer programming, command reference (every instruction/opcode), **register definitions bit-by-bit**, render engine, copy engine, media engine, memory data formats, memory views, cache architecture, configurations. Written for driver writers. |
| **Introduction to the Xe-HPG Architecture** (white paper, Arc A-series/Alchemist) | Architecture | Render slice and Xe-core design, Xe Vector Engines, matrix (XMX) engines, **Xe-core fixed-function units**, L1/L2 cache, compression, memory. Explicitly an architecture companion to the programming guides. |
| **oneAPI GPU Optimization Guide** | Programming + architecture | Xe architecture overview for programmers: execution model, sub-groups/SIMD width choice, occupancy, SLM, register (GRF) behavior, multi-GPU/multi-stack. |
| **Xe-LP API Developer and Optimization Guide** (and the Gen11 architecture guide it links) | Programming + architecture | Xe-LP highlights (up to 96 EUs, tile-based rendering, coarse pixel shading), API optimization practice for DX12/Vulkan/Metal. |
| Level Zero specification; SYCL/oneAPI programming guides (open, on GitHub/oneapi-src) | Programming (API spec) | The low-level driver API Intel programs against; device/module/queue/command-list model in the open. |

**Openness:** Intel's PRMs are in a class of their own for the
fixed-function and control blocks (command streamer = the control CPU's
interface; render/copy engines = the ASIC blocks) — but the public PRM set
tops out at Gen12 Xe: the index page's newest complete sets are Tiger Lake
and DG1 (14 volumes each); Alchemist/DG2 has only partial volumes (e.g.
display) in the newer developer-reference edition, and Xe2 (Battlemage)
has no published PRM at all — its coverage is whitepaper/optimization-guide
and product-spec level. The Gen12 PRM architecture is studied in
`Intel_GPU_Architecture_Overview.md`.

Links:
- PRM index (all platforms/volumes): https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/hardware-specs.html
- DG1 (Iris Xe MAX) PRM volume list: https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/discrete-gpu.html
- Introduction to the Xe-HPG Architecture (white paper): https://cdrdv2.intel.com/v1/dl/getContent/758302
- oneAPI GPU Optimization Guide: https://cdrdv2-public.intel.com/824351/oneapi_optimization-guide-gpu_2024.2-771772-824351.pdf
- Xe-LP API Developer and Optimization Guide: https://www.intel.com/content/www/us/en/developer/articles/guide/lp-api-developer-optimization-guide.html

## Which docs serve which class of the Lavapipe partition

| Model class | Best public sources |
|---|---|
| **S — shader array** | AMD ISA reference guides (execution model + encodings, deepest); NVIDIA CUDA Programming Guide + Tuning Guides + PTX ISA; Intel oneAPI GPU Optimization Guide (sub-groups, GRF, occupancy) and Xe-HPG whitepaper (Xe-core/XVE) |
| **A — ASIC fixed function** | Intel PRMs, Render Engine / Copy Engine volumes (register-level — unmatched); Xe-HPG whitepaper's fixed-function sections; NVIDIA/AMD whitepapers for block diagrams and throughput numbers only |
| **C — control / command processor** | Intel PRMs, Command Stream Programming + Command Reference volumes (the actual command format a control processor consumes); AMD MES firmware document (scheduler architecture); Level Zero spec for the software-side queue model |

*Compiled from vendor sites (docs.nvidia.com, nvidia.com, gpuopen.com,
rocm.docs.amd.com, amd.com, intel.com) on 2026-11-27.*
