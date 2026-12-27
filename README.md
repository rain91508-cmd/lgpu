# LGPU (LAVA-GPU)

A hardware GPU model based on Lavapipe functionality: the Lavapipe/llvmpipe
software pipeline (Mesa 26.3.1) is the golden reference, and the model is
built in stages behind frozen interfaces (HW doc §6 formats + the Xlgpu
shader ISA):

1. **Stage 1** — Python functional model (FL) in `model/fl/`, driven by the
   Lavapipe fork in `sw/` through recorded packet traces.
2. **Stage 2** — PyMTL3 cycle-level model (CL) in `model/cl/`, bit-identical
   to FL on the Stage 1 traces.
3. **Stage 3** — PyMTL3 RTL in `model/rtl/`, converted to Verilog.
4. **Stage 4** (deferred) — RTU in CL/RTL, multi-context, TSU/POSH, mesh/task.

Start with `docs/plans/LGPU_Implementation_Plan.md` (the staged plan), then
`docs/spec/top/Base_Model_Spec_LAVA-GPU.md`, `docs/spec/top/LAVA-GPU_HW_Architecture.md`,
`docs/spec/top/LAVA-GPU_SW_Architecture_and_Mapping.md`, and `docs/spec/isa/LGPU_Shader_ISA_Spec.md`.

External dependencies (Mesa, Spike, gem5, LLVM, …) are **not** in this repo:
they live as pinned sibling checkouts under `/Local/chenpeng/`; see
`third_party/PINS.yaml` and `tools/fetch_deps.py`.
