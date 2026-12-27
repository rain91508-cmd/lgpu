---
kind: landing
date: 2026-12-01
topic: mesa-lgpu-sim-phase-summary
queue-id: none
blocks: []
supersedes: []
---

# Mesa LGPU Sim — Phase Summary

Date: 2026-11-29. Close-out document for the Mesa LGPU sim phase
(milestones S1–S5 of `docs/Mesa_LGPU_Sim_Plan.md`). Per the user's
2026-11-28 rulings, this phase was reordered ahead of the PyMTL3
models: the Mesa fork is the first warp executor of the Xlgpu ISA,
and modified Spike is the single-thread scalar oracle. The Python FL
/ PyMTL3 stages of `docs/LGPU_Implementation_Plan.md` remain deferred.

**Phase verdict: functionally complete.** Every stage type llvmpipe
exposes — vertex, fragment, compute — executes real shaders through
the Xlgpu translator and warp interpreter, with texture sampling via
the D-ISA-13 descriptor model and workgroup barriers via a resumable
interpreter. One gate figure stands unmet as written: the S5
Mandelbulb exactness came in at 99.6825% against the plan's ≥ 99.9%
line, with the divergence attributed by experiment to the SFU class
the plan sanctions (see S5 below and `docs/reports/S5_report.md`).
That ruling — accept the sanctioned-divergence floor, or hold the
number — is the user's.

## What the sim is

A fork of Mesa 26.3.1 (branch `lgpu-sim` of rain91508-cmd/mesa, base
`lgpu-base` = the 26.3.1 import) in which llvmpipe's JIT shader entry
points are intercepted when the environment variable `LGPU_SIM=1` is
set. Instead of gallivm JIT-compiling NIR to x86, the shader is
translated to Xlgpu machine code (RISC-V base + the Xlgpu extension,
per `isa/LGPU_Shader_ISA_Spec.md`) and executed on a software warp
interpreter written in C. With `LGPU_SIM` unset the driver is
bit-for-bit the stock lavapipe build — verified against the reference
goldens at every milestone.

Components:

- **Seams.** Three llvmpipe JIT entry points are interposed: the FS
  function (`lp_jit_fs_func` path), the VS function, and the CS
  function (`lp_jit_cs_func`). Each seam has a shim that marshals
  llvmpipe's calling convention into the ISA's §9 ABI (param block,
  per-lane state) and writes results back in llvmpipe's layout. A
  shader that uses anything outside the translator's subset declines
  cleanly, per variant, to the native JIT — declines are counted and
  printed under `LGPU_DEBUG=1`, and every gate run audits them.
- **Translator** (`lp_lgpu_nir.c`). Clones the NIR (the native
  fallback's copy is never touched), normalizes it
  (`nir_lower_io`, `nir_lower_reg_intrinsics_to_ssa`), and emits LLVM
  IR targeted at RISC-V, which LLVM's RISC-V backend codegens to
  Xlgpu words. SSA values live in per-lane slots; cross-block values
  go through def slots. Control flow is structured by the ISA's
  hardware mask/PC stack: the translator arms `setrecon` before
  divergent branches and the interpreter reconverges with the
  two-arrival protocol. Shaders arriving in reg-intrinsic form,
  unresolved relocations, and out-of-subset ops all decline rather
  than approximate.
- **Interpreter** (`lp_lgpu_interp.c`). A 32-lane warp (architectural
  warp width; fragment warps are two 4×4 stamps) executing the full
  pinned base ISA (rv64imafd_zicsr_zba_zbb_zbs_zca_zfh subset as
  pinned) plus Xlgpu: mask-stack divergence with deferred kill,
  NaN-boxing, interp, tex via callbacks, SLM through the ISA
  aperture, and the seven SFU ops as a self-contained helper block
  implementing `docs/SFU_Algorithms.md` bit-for-bit. The interpreter
  is resumable: a warp hitting `bar.wg` suspends with full state and
  a cooperative scheduler resumes it when its workgroup's barrier
  generation completes.
- **Descriptor model (D-ISA-13).** Lavapipe lowers textured shaders
  to *bindless*: handles are values in a constant buffer, not classic
  sampler state. The translator traces each tex handle chain to a
  (cbuf, offset) slot; the shim builds the pinned LGPU image/sampler
  descriptor tables from llvmpipe's bindless descriptor memory,
  publishes handles in the param block (qword 4+slot), and the
  interpreter's tex callback bounds-checks handles per D-ISA-13.
  Sampling math is gallivm's own `lp_build_sample_soa_code` behind
  JIT-compiled wrappers — filtering is not reimplemented.
- **Execution models per stage.** FS: one warp per 4×4 stamp, mask
  ABI in raster order, color written at stamp offset within the
  64×64 tile (the linear rasterizer is forced off under LGPU_SIM —
  it bypasses the FS seam). VS: per-element warps under the §9 ABI
  (a3 = slot stride 16). CS: one warp per 32 workgroup threads,
  launch state (gid/wgid/tid) via the pinned CSRs and param block,
  SLM = llvmpipe's `thread_data->shared` through the ISA aperture,
  barriers via the resumable scheduler.

## Gate table S1–S5 (all final numbers from a cold shader cache)

| Milestone | Gate | Result |
|---|---|---|
| S1 | Flat triangle through FS/VS shims; native unregressed | Native 0/480,000 px vs golden. Sim: coverage **exactly** native (0 mismatches; 153,000 covered px, all magenta) |
| S2 | Real tri shaders through the NIR translator, both modes | **Pixel-exact both modes** (0/480,000, max delta 0, 0 declines). Spike base ISA 159/160 (the one fail is a spec-legal misaligned-policy difference); first Spike↔sim differential PASS |
| S3 | Textured quad, both modes | **Pixel-exact both modes** (sim PNG byte-identical to golden, md5 `0904bd97202d8cf4efd65d78a6eb52ac`). Spike tex differential 38/38 bit-exact vs an independent Python oracle |
| S4 | Compute: SAXPY (1M floats, 4096 workgroups) + SLM tree reduction with bar.wg | SAXPY **exact 1,048,576/1,048,576, max ULP 0** (md5 `9b86fc537969567a8d61a55fa7b00633` = native). Reduction **exact 4,096/4,096** (md5 `62778836f7f40cf0cc601b0327130c1c`). Spike differential on the translator's exact SAXPY words bit-exact, zero collateral writes |
| S5 | Mandelbulb 800×600 through the sim, ≥ 99.9% exact vs native golden | FS declines **0**. **99.6825% exact** (478,476/480,000) — **threshold not met**; max delta 81; histogram 1,281 / 62 / 181 (Δ1 / Δ2 / Δ>2). Divergence attributed by ablation to sanctioned SFU-class differences amplified by discrete march stepping (see S5 report). SFU algorithms exhaustively validated vs mpmath (all 7 ops within D-ISA-12 bounds); Spike SFU differential **29,771/29,771 bit-exact**; triangle/texquad/SAXPY/reduction regressions exact in both modes |

## Errata (bring-up plan appendix)

- **E-S2-1** — interp encoding pin (custom-1 funct7 0x01; attr =
  input_slot·4 + component).
- **E-S3-1** — tex encoding pin (custom-1, funct7 = (aux<<5)|0x03);
  descriptor formats pinned with it.
- **E-S4-1** — CS param-block qwords pinned in `isa/lgpu_isa.py`.
- **E-S4-2** — `lgpu_isa.py`'s "setrecon funct3=0" note is
  inconsistent with the pinned 13-bit offset in bits [24:12];
  decoders match funct7 alone.
- **E-S5-1** — FS position (gl_FragCoord) ABI: x/y from pix CSRs +
  0.5; z/w plane coefficients published at FS param qword 68; handle
  area bounded at 32 sampler indices.
- **E-S5-2** — SFU funct3/rs2 pinning (funct3=0, rs2=0) for the
  spec §8 funct7 range 0x20–0x26; algorithms in
  `docs/SFU_Algorithms.md`.

## Defects worth remembering

False-green traps (the gate said pass; the sim hadn't run):

- **S2:** an uninitialized `lgpu_prog` in a MALLOC'd variant struct
  silently rendered native. Fixed by NULL-init + first-call prints;
  lesson baked into every later gate: count translations and
  declines, never trust the picture alone.
- **S4:** cold-cache shaders arrived as reg-intrinsics and silently
  declined to native — a warm-cache green was a fallback render. The
  translator now lowers reg-intrinsics on its clone, and **all final
  numbers in S4/S5 are cold-cache** by rule.

Real defects the gates caught:

- **S1-latent, found S2:** `fmv.w.x`/`fmv.x.w` funct7 swap (0x70↔0x78)
  in the interpreter and `tools/lgpu_asm.py`.
- **S4:** per-(warp,lane) stack indexing let a barrier-suspended
  warp's SSA slots be overwritten by sibling warps — caught by the
  reduction gate, invisible to SAXPY.
- **S5:** translator `inot` on i32 bool lanes made both sides of a
  branch live (the Mandelbulb DE loop's break never fired) — the
  failure was proven backend-invariant across O0/O1/O2 before the IR
  was read. Also in S5: RISC-V constant-pool relocations loading
  from address 0 (the pre-existing relocation check failed to fire;
  now a hardened decline), helper-lane stale spill slots, RECON_NONE
  warps discarded by backend-created branches, an `emit_sfu` asm
  operand mixup, and host FTZ/DAZ bits silently flushing denormals
  inside interpreter helpers (warp slices now clear FTZ/DAZ; the
  Spike extlib carries the same guard).

## Known limitations and open issues

- **The S5 threshold.** 99.6825% vs ≥ 99.9%, attributed to the
  sanctioned SFU class (D-ISA-12 algorithms vs gallivm's own
  approximations — native rcp/rsqrt are exact FDiv in this build and
  are lowered exactly; the divergence enters through pow/trig/exp/
  log chains and is amplified at silhouettes by discrete stepping).
  Awaiting the user's ruling; the SFU algorithms will not be bent
  toward native values, as that would void the D-ISA-12 contract
  and the Spike differential.
- **Fork-local pins not yet in the ISA contract:** `setrecon.far`
  (custom-0 funct7 0x04, 18-bit offset — the pinned 13-bit setrecon
  cannot span a 78 KiB FS) and the FS const-base param area (qwords
  36..51), the latter sitting inside E-S5-1's handle area under the
  paired-handle reading (no live collision: one qword per tex slot
  in the implementation). Both need pinning/reconciliation in
  `isa/lgpu_isa.py` and the spec, or removal.
- **VS coverage:** shaders using `gl_VertexIndex` still decline to
  native (`load_vertex_id` unimplemented). Per-stage gating makes
  this safe, not complete.
- **SFU reachability:** sfu.rcp/rsqrt/sqrt.approx are implemented
  and validated but unreachable from NIR (frcp/frsqrt take the exact
  paths, matching native). They exist for the ISA contract and
  future stages.
- **Trig range reduction** loses precision for |x| ≳ 2²⁴ (i64
  saturation in the round lowering); the hardware domain contract
  [−π, π] is unchanged. No Payne-Hanek in v1.
- **Scale:** gates ran at demo scale (800×600, one draw class per
  stage). The 4K Mandelbulb golden was not attempted through the
  sim. No performance claims: the interpreter is a functional
  oracle, multithreaded wall time for the fractal was 9.1 s vs
  1.1 s native.

## Where this leaves the wider LGPU plan

The Mesa sim phase is complete: the Xlgpu ISA has a working warp
executor with a real driver stack in front of it, the D-ISA-13
descriptor model and D-ISA-12 SFU contract are implemented and
validated to their bounds, and Spike (branch `lgpu-dev`, clean
upstream base + Xlgpu extlib only) stands as the scalar oracle —
base ISA, tex, SAXPY, and now SFU differentials all bit-exact
against the sim or the independent references. The recorded-trace
harness in this repo round-trips pixel-identically, so the packet
stream contract the later stages will consume is exercised, not
just written.

Still deferred, per the user's ruling: the Python functional model
and the PyMTL3 cycle-level and RTL stages (Stages 1–3 of
`docs/LGPU_Implementation_Plan.md`). When they start, the sim
becomes their differential reference: identical traces in, bit-exact
framebuffers out, with the SFU algorithms and descriptor formats
already pinned and the false-green lessons (cold cache, decline
audits, translation counts) carried into their gates.

## Closure note (2026-11-29)

The user accepted the Mandelbulb result — 99.6825% of pixels
exact against the stock upstream golden — with the SFU
attribution: the SFU was proven the sole contributor to the
difference (the gallivm-polynomial swap experiment renders
byte-identically), and the LGPU-contract reference build
(`LGPU_REF_SFU=1`, fork commit `e93f6ac`) renders byte-identical
to the sim, so the sim is exact against the reference that
implements its own contract. **S5 and the Mesa LGPU Sim phase
are closed.**

The same ruling adopted the two S5 fork-local pins into the ISA
contract (spec D-ISA-14): `setrecon.far` (custom-0 funct7 0x04,
18-bit offset) as a spec'd second setrecon form, and the FS
param-block layout as one authoritative map (descriptor tables
at qwords 0..3, one handle qword per tex slot at 4..35 under a
32-slot cap, constant-buffer bases at 36..51, reserved 52..67,
position coefficients at 68). The reconciliation changed no
implementation behavior; the sim's Mandelbulb output md5 is
unchanged (`e05bda4d9a7a777bad0faebfe7f19f98`).
