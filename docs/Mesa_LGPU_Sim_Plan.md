# LGPU Simulation in Mesa — Quick Functional Support Plan

Status: proposed 2026-11-28. This plan slots in BEFORE the FL
model work (implementation plan Stage 1) and reorders the
executor half of Shader_ISA_Bringup_Plan.md: the first working
warp executor is a C++ interpreter inside our Mesa fork, driven
by the real Lavapipe pipeline. Spike is modified in this same
phase (our fork, Xlgpu extension) as the single-thread executor
and scalar oracle, per the bring-up plan's workstream B. What
is deferred is only the FL *model* implementation (Python FL /
PyMTL3) — no PyMTL3 model work happens in this phase. The
bring-up plan's compilation workstream (intrinsics, .insn
lowering, ELF format, lgpu_isa.py as the one source of truth)
is shared unchanged.

## 0. Goal and non-goals

Goal: with an environment switch, Lavapipe compiles shaders to
Xlgpu binaries and *simulates* them in-process, producing the
same image as the native llvmpipe backend — A/B comparable in a
single build of our fork (rain91508-cmd/mesa, branch lgpu-base).

Non-goals: performance (a functional interpreter is fine),
packets/traces (the Stage 1 REC path), the rasterizer or any
fixed-function block (llvmpipe's are reused as-is), Vulkan
features beyond what the demos + test set already exercise.

## 1. The seam: replace shader execution only

llvmpipe's pipeline — frontend, tiling, rasterizer
(lp_rast.c), blending, framebuffer — stays untouched. Only the
two JIT seams are intercepted:

- **Fragment:** the rasterizer invokes the fragment shader per
  4x4 stamp through a JIT function pointer with a C ABI
  (interpolated inputs in, color/depth/mask out). Our backend
  supplies a shim with the same ABI: it marshals the stamp into
  an Xlgpu warp and runs the interpreter.
- **Vertex:** the vertex JIT seam processes vertex batches; the
  shim runs the Xlgpu VS per vertex (a warp = up to 32 vertices)
  and scatters position/attributes back in llvmpipe's format.
- **Compute:** the compute JIT seam, same pattern (no rasterizer
  coupling; the easiest of the three).

Selection is per-pipeline at compile time via env `LGPU_SIM=1`;
native and simulated pipelines coexist in one build so the same
demo binary renders both ways for comparison.

## 2. Compilation inside Mesa (NIR -> Xlgpu)

- gallivm's NIR->LLVM translation is NOT reused: it emits
  stamp-wide SOA vectors shaped for the x86 JIT, the wrong shape
  for a scalar-per-lane target. A new scalar translator
  (src/gallium/drivers/lgpusim/) lowers NIR SSA values to
  per-lane scalars in LLVM IR, targeting the ISA spec's ABI
  (param block, §9 entry registers).
- NIR op mapping for the v1 subset: ALU/FMA/conversions direct;
  structured control flow -> branches + setrecon placement from
  NIR's structure; load_input -> interp (FS) / attribute loads
  (VS); store_output -> the rtwrite epilogue pattern; nir_tex ->
  tex.* sends; discard -> kill (deferred semantics mapped onto
  llvmpipe's stamp mask at the shim — the one known friction
  point, §5); buffer/image loads and stores -> global accesses.
- Xlgpu intrinsics (llvm.lgpu.*) lower to .insn encodings via an
  in-process LLVM module pass, exactly as in the bring-up plan;
  the RISC-V backend of the LLVM Mesa already links emits the
  object; the result is wrapped in the shader ELF format v0.
- Encodings come from isa/lgpu_isa.py: a build step generates a
  C header (lgpu_enc.h) consumed by both the lowering pass and
  the interpreter. One source of truth, three consumers.

## 3. The simulator (C++ interpreter in the fork)

- A warp executor in src/gallium/drivers/lgpusim/: 32 lanes,
  hardware mask/PC stack, setrecon, explicit-mask collectives,
  deferred kill, per ISA spec §1. Single-warp workgroups first;
  bar.wg across warps of a workgroup for compute.
- **Identity memory map:** in-process, the device VA *is* the
  host pointer. Global loads/stores/AMOs dereference real
  llvmpipe buffers directly; the param block is built per draw
  from llvmpipe state. This collapses the whole VA/MM U problem
  for the quick version — the FL model later reintroduces the
  real map behind the same ISA semantics.
- **Descriptors the D-ISA-13 way:** at draw/dispatch time the
  backend builds the resident image/sampler descriptor tables
  from llvmpipe's texture/sampler state (the lp_jit texture
  structs) in the HW doc §6 formats, and publishes handles in
  the param block. tex.* fetches descriptors by handle with
  bounds checks, then calls llvmpipe's own sampling/filtering
  helpers for the texel math — filtering arithmetic identical
  to native by construction.
- interp reads the ABI-provided per-lane interpolated values
  (llvmpipe's rasterizer already evaluated the same plane
  equations); rtwrite/zwrite write the shim's output buffers,
  which the shim copies into the stamp's color/depth/mask.
- SFU implements the D-ISA-12 contract algorithms in C++ (the
  second implementation of the contract; the Python FL will be
  the third, and the contract is what keeps them honest).
- One stamp per warp in v0 (lanes 16-31 inactive) — a documented
  deviation from D-ISA-10's two-stamps-per-warp packing, purely
  a shim convenience; semantics per lane are unchanged.

## 4. Image-equivalence gates

- **Triangle (tests/goldens): pixel-exact** vs native. Achievable
  by construction: same rasterizer, same filtering helpers, IEEE
  FP32 base ops, no SFU in these shaders. This is THE gate.
- **Textured quad** (new small test app): pixel-exact, same
  reasoning; exercises tex.* + handles end to end.
- **Mandelbulb: diff-reported, not exact.** Its shaders are
  SFU-heavy; our D-ISA-12 SFU algorithms legitimately differ
  from gallivm's x86 paths in last ULPs. Gate: >= 99.9% pixels
  exact at 800x600 (full 4K is too slow for an interpreter),
  max per-channel delta reported, diff PNG saved. A worse result
  is a bug to investigate, not a tolerance to widen silently.
- **Discard/divergence test shader:** image-compared vs native;
  this is where the kill<->mask mapping (§5) proves out.

## 5. Known friction points (priced in, not discovered later)

- **kill vs llvmpipe's mask:** llvmpipe's FS ABI thinks in
  stamp masks with its own discard/early-exit conventions; our
  deferred kill must keep lanes feeding quad derivatives while
  suppressing their writes. The shim owns this translation; the
  §4 discard test exists to catch getting it wrong.
- **Derivatives:** implicit LOD needs quad values; with one
  stamp per warp the quads are lanes (0,1,4,5)-style groups of
  the 4x4 stamp — the interpreter derives them from the stamp's
  lanes exactly as the ISA's width-4 shfl lowering prescribes.
- **Vertex batching order:** llvmpipe may process vertices in
  an order/batch size the VS shim must not assume; the shim
  treats each vertex independently (VS has no cross-vertex ops
  in the v1 subset).
- **LLVM target availability:** the Mesa build's LLVM must
  include the RISC-V backend (the official 20.1.8 prebuilt
  does; verified as step 1 of milestone S1, same check as the
  bring-up plan's A1).

## 6. Milestones

- S1 Skeleton + switch: LGPU_SIM plumbing at both JIT seams; a
  compiled Xlgpu FS that ignores inputs and rtwrite's a constant
  color renders a flat triangle in the right place (proves ABI
  marshaling end to end). LLVM RISC-V check recorded.
- S2 Real shaders: scalar NIR translator + .insn lowering cover
  the tri.vert/tri.frag op subset; triangle gate passes
  pixel-exact, A/B in one build.
- S3 Texture: descriptor tables + handles + lp sampling helpers;
  textured-quad gate passes pixel-exact.
- S4 Compute: dispatch seam live; a SAXPY-class CS with buffer
  readback matches native results bit-exact.
- S5 Stress: Mandelbulb at 800x600 through the full path with
  the §4 diff report; discard/divergence test compared. Results
  written up in docs/ (a short report next to this plan) and
  committed.

## 7. Relationship to the other plans

- Reuses from Shader_ISA_Bringup_Plan.md: intrinsics list,
  .insn lowering, ELF v0, lgpu_isa.py, the D-ISA-12 SFU
  contract, the shader ladder (as the §4 test set's skeleton).
- In this phase, alongside S1–S5: Spike modification and
  differential (bring-up plan workstream B and milestones
  M2/M3) — Spike executes single threads of the same shader
  ELFs the Mesa simulator runs warp-wide, and the two executors
  diff on scalar behavior. Deferred, not cancelled: the FL
  model implementation (Python FL of Stage 1, and PyMTL3 CL/RTL
  of Stages 2–3), which later diffs against both executors
  built here.
- Feeds Stage 1: the NIR translator and the descriptor-table
  driver logic are early versions of the real driver's compiler
  and binding code, written against the real pipeline from day
  one instead of against a model of it.
