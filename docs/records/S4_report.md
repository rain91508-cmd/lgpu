---
kind: landing
date: 2026-12-01
topic: s4-report
queue-id: none
blocks: []
supersedes: []
---

# S4 Report — Compute: CS seam, workgroup execution, SLM + bar.wg

Mesa fork `rain91508-cmd/mesa` branch `lgpu-sim` (whss5
`/Local/chenpeng/mesa-lgpu`), on top of S3 (`26a474c`). All work on
whss5 under `/Local/chenpeng/`; lavapipe-demo untouched.

**Gate: PASS.** With `LGPU_SIM=1`, both compute workloads execute in
the sim and are bit-exact vs native llvmpipe, verified from a cold
Mesa shader cache with 0 translation declines and 0 interpreter
faults. Triangle and texquad stay pixel-exact in both modes; the
native path is unregressed.

## The compute seam (Step 0)

- CS JIT function type: `lp_jit_cs_func` at
  `src/gallium/drivers/llvmpipe/lp_jit.h:395` —
  `(context, resources, x, y, z, grid_x, grid_y, grid_z, grid_size_x,
  grid_size_y, grid_size_z, work_dim, draw_id, io, thread_data)`,
  where x/y/z are the workgroup (block) size and grid_x/y/z this
  workgroup's ID. `lp_jit_cs_thread_data` (lp_jit.h:351) carries the
  per-workgroup `shared` local-memory pointer;
  `lp_jit_cs_context` (lp_jit.h:377) is just `{ uint32_t shared_size }`.
- Buffers: `lp_jit_resources`
  (`src/gallium/auxiliary/gallivm/lp_bld_jit_types.h:138`) —
  `constants[16]`, `ssbos[32]`, each an `lp_jit_buffer { const
  uint32_t *u; uint32_t num_elements }`.
- Invocation: `cs_exec_fn` (lp_state_cs.c:1694), called once per
  workgroup by the CS thread pool; the JIT call sits at its end.
  `context.shared_size` is set from `job_info.req_local_mem`
  (lp_state_cs.c:1819), which accumulates `nir->info.shared_size`
  (lp_state_cs.c:1020).
- Interception, same shape as VS/FS: `lp_compute_shader_variant`
  gained `void *lgpu_prog` (lp_state_cs.h). `generate_variant`
  (lp_state_cs.c:~1409) translates the variant's NIR when
  `lp_lgpu_sim_enabled() && stage == MESA_SHADER_COMPUTE` and stores
  the program on the variant; `cs_destroy_cb` (lp_state_cs.c:1085)
  destroys it; `cs_exec_fn` (lp_state_cs.c:1738) calls
  `lp_lgpu_cs_func` instead of the JIT function when `lgpu_prog` is
  set. Native path untouched when `LGPU_SIM` is unset or translation
  declines.

## Workgroup execution and bar.wg (Step 1)

New file `lp_lgpu_cs.c`. Per workgroup the shim builds the §9 CS
param block on its stack (SSBO base VAs at qwords [0,32), constant
buffer base VAs at qwords [32,48) — pins in isa/lgpu_isa.py
PARAM_CS_*, erratum E-S4-1), then runs ceil(bx*by*bz / 32) warps.

The interpreter was made resumable (lp_lgpu_interp.c):
`lp_lgpu_warp_run_slice()` (line 242) runs a warp until endpgm,
fault, or bar.wg, saving the full control state (PC, exec masks,
mask/PC stack, step count) in the warp state; `lp_lgpu_warp_run()`
is now a wrapper that loops slices (line 989). bar.wg at
lp_lgpu_interp.c:862 saves state just past the barrier and returns
`LP_LGPU_RUN_BARRIER`; syncwarp is a no-op (lockstep warp);
fence.* are no-ops at the functional level (single-threaded
execution over host memory makes writes visible in program order —
the .wg acqrel semantics of bar.wg are honored by construction).

The shim's scheduler is a cooperative generation loop: a warp runs
only when its barrier-arrival count equals the current generation;
when every live warp has arrived or finished, the generation is
released and all resume. A pass with no runnable warp and no
release is a barrier mismatch (reported, workgroup abandoned) —
never observed in the gates. Faults are reported once per workgroup
(pc + word) and abandon that workgroup only.

Per-lane identity: CSRs via a provider callback (laneid, tid,
wgid, wgsize, gridsize, warpid, warpwidth=32, stage=2,
slmsize=shared_size, coreid/sliceid=0). Per-lane registers start
with a0 = param block, a1 = workgroup linear ID, sp = per-lane
stack top.

**Stack-state defect found and fixed during bring-up:** the
translator's cross-block SSA slots live on the per-lane stack, so
the stack is part of a suspended warp's live state. The first shim
indexed one thread-local stack by lane only; sibling warps
overwrote a suspended warp's slots at bar.wg (observed: after the
first barrier, warp 0 read warp 7's tid values from its slots and
took every `tid < stride` branch the wrong way). Stacks are now
allocated per (warp, lane) per workgroup in the shim.

## SLM wiring

`thread_data->shared` (llvmpipe's per-workgroup local memory) is
handed to every warp of the workgroup as `w->slm` with
`w->slm_size = context->shared_size`; the interpreter's existing
aperture translation (lp_lgpu_interp.c:55) maps
`0xFFFE_0000_0000 + [0, slmsize)` onto it. The reduce shader
declares 1024 B; the check is the interpreter's aperture bound.

## Translator CS support (Step 2)

`lp_lgpu_nir.c` grew a control-flow walker (line 1594) used by all
stages:

- One LLVM basic block per NIR block (block-index order), one exit
  block carrying the stage epilogue (FS rtwrite / endpgm).
- SSA demotion: defs used outside their defining block, and all phi
  defs, go to entry-block i64 stack slots; phi copies are emitted
  as edge stores on every incoming edge (trampolines for if arms,
  arm-final blocks for their own edges, preheader/latch edges for
  loops). NIR's `impl->end_block` terminates to the exit block.
- Reconvergence: a structural prepass computes each if's
  reconvergence block (its merge block; the enclosing loop's exit
  if an arm escapes by break, its header if by continue) and the
  branch site emits setrecon naming that block. The setrecon is
  emitted with the site's label number as a placeholder in the imm
  field; codegen patches in the true offset from the object's
  `lgpu_recon_*` symbol addresses, checking range (±4094) and
  one-to-one site/label/setrecon counts — any mismatch declines
  the variant. (The assembler's label-difference expression form
  was rejected by LLVM's integrated assembler, hence the fixup.)
- CS intrinsics: workgroup/local-invocation/num-workgroups/
  workgroup-size system values from CSRs; global invocation id and
  local invocation index computed; `load_const_buf_base_addr_lvp`,
  `load_ubo` (param qwords 32+idx); SSBO load/store through the
  native addressing semantics (a 64-bit address is a pointer to an
  lp_jit_buffer-shaped descriptor {base, num_elements} — the
  descriptor heap is bound as constants[1]; a 32-bit index selects
  ssbos[idx]); shared load/store into the SLM aperture (+
  nir_intrinsic_base); global load/store; `barrier` → bar.wg (Mesa
  26.3.1 folds memory barriers into this intrinsic — a nonzero
  memory-semantics index additionally emits fence.acqrel at the
  memory scope). Atomics are not emitted by the gate kernels and
  decline.
- ALU widening: 64-bit integer ops and the full integer/float
  conversion matrix; comparisons completed (NIR has no
  ile/ule/igt/ugt/fle opcodes — those are canonicalized to
  swapped ilt/ige/ult/uge forms by NIR itself).
- Cold-cache register form: with an empty Mesa shader cache,
  shaders can reach generate_variant with decl_reg / load_reg /
  store_reg intrinsics (the cached form is already SSA). The
  translator now runs `nir_lower_reg_intrinsics_to_ssa` on its
  clone (lp_lgpu_nir.c:2406), the same lowering the native path
  applies before JIT. Without it, cold-cache runs declined every
  CS shader (and fell back to native — a false-green trap).

Accepted limitations: an FS shader writing its color output under
divergence produces an SSA value that does not dominate the exit
block and declines at LLVM verification (gated FS shaders are
straight-line; S2/S3 behavior preserved). Robust-buffer-access
zero-fill for out-of-bounds SSBO accesses is not emulated (gate
shaders carry access=in-bounds throughout). Setrecon targets
beyond ±4094 bytes decline via the codegen fixup check.

## Defects found in the existing model

- **E-S4-2 (ISA pin erratum):** lgpu_isa.py's setrecon note said
  "funct3 = 0", inconsistent with the pinned 13-bit offset in bits
  [24:12] (the offset's low bits occupy the funct3 position;
  enc_setrecon allows any even offset). The Mesa interpreter
  matched S1-S3 shaders only because their recon offsets were
  multiples of 8; SAXPY's offset 84 (bits [14:12] = 100) faulted.
  Decoders now match funct7 alone, as the Spike extlib already
  did. Recorded in docs/Shader_ISA_Bringup_Plan.md (E-S4-2) and
  the lgpu_isa.py comment; encoding unchanged.
- **emit_interp asm corruption (S4-introduced, fixed):** the
  interp emitter's result move read `mv $0, t6` (the csrr staging
  pattern) instead of `fmv.x.w $0, ft11` (the interp destination
  register). It broke all FS interp (triangle/texquad sim colors)
  and was caught by the S2/S3 regression gate; the S3 file's
  emitter text was restored. All other asm emitters were diffed
  against S3 and are clean.

## Gate numbers (Step 3)

Workloads in `tests/workloads/` (sources only, per repo
convention): `compute_pattern.h` (splitmix64 inputs in [-2,2)),
`saxpy.c/.comp`, `reduce.c/.comp`. Native outputs are the goldens
(hashes also in tests/goldens/PROVENANCE.md).

| Gate | Result (LGPU_SIM=1, cold cache) |
|---|---|
| SAXPY, N=1,048,576 floats, a=1.375, wg 256, grid 4096 | translated 46 words; exact 1048576/1048576, max ULP 0; output md5 `9b86fc537969567a8d61a55fa7b00633` = native; FNV-1a-64 `0x4098f5e71682011f`; 0 declines, 0 faults |
| Reduce (SLM tree + bar.wg per step), 4096 partials | translated 234 words; exact 4096/4096; output md5 `62778836f7f40cf0cc601b0327130c1c` = native; FNV-1a-64 `0xeb868ffa7cd518df`; 0 declines, 0 faults |
| Triangle (sim / native) | pngcmp vs golden: 0 / 480,000 mismatched, IDENTICAL both modes |
| Texquad (sim / native) | pngcmp vs golden: 0 / 480,000 mismatched, IDENTICAL both modes |
| Native SAXPY / reduce (LGPU_SIM unset) | verify PASS / PASS |

The reduce kernel genuinely depends on SLM + barrier correctness:
with the per-warp-stack defect above it produced all-zero
partials; a barrier-free or SLM-free execution cannot reproduce
the tree order the CPU check replicates.

## Spike differential (Step 4)

**PASS.** The translator's exact 46-word SAXPY binary (parsed
verbatim from the translator's debug word dump) ran on Spike +
the Xlgpu extlib for a spread of invocation indices, with the
buffers, param block, push buffer and descriptor heap built in
guest memory in the Mesa layout (a0 = param block, a1 = workgroup
linear ID, constants published at param qwords 32/33).

Extlib change (riscv-isa-sim `lgpu-dev`, commit `1b983b1`):
tid.x/y/z (0x8C1-0x8C3) and wgid.x/y/z (0x8C4-0x8C6) were
constant-0 CSRs; they are now harness-programmable RW launch-state
slots, so the harness-as-launcher sets the invocation identity per
run. New harness files in `xlgpu/`: `cs_harness.c`, `cs_tramp.S`
(the kernel expects sp as its per-lane stack top and exits via
endpgm before its own epilogue, so the trampoline switches to a
dedicated stack), `cs_gen.py` (case table from the word dump +
golden file), `run_cs.sh`, `make cs`.

Results — guest y[gid] vs golden `saxpy_out.bin`, bit-exact at
every index: gid 0 (0x3fe9c3f1), 1 (0x3fc2fa42), 31 (0xbed20c60),
32 (0x40367dd6), 255 (0x3f90c9a5), 256 (0x3f0e6c7e), 4095
(0x3ff1deba), 1048575 (0x3fffbdb1); the guard case gid == n ==
1048576 (wgid.x 4096) correctly stores nothing. Full-array
position-weighted hashes confirm x[] is unchanged and y[] moved
by exactly the one expected element per run; `CS RESULT fails=0`.
Disassembly confirms the kernel reads only CSRs 0x8C1-0x8C6 and
computes fmul.s then fadd.s (no FMA contraction — matching the
native ULP-0 result). S2/S3 extlib regressions in the same run:
base-ISA directed groups 10/10, tex differential 38/38 bit-exact,
illegal-instruction cases 3/3.

## Mandelbulb stretch (non-gating)

The fractal demo is a fragment-shader workload (scene.frag). At
800x600 with LGPU_SIM=1 the output is identical to the fork's
native run (0 / 480,000 mismatched) — via fallback: the FS
declines once with "load_input of position slot (system value
path)" (the shader reads gl_FragCoord) and 0 FS translations
occur. The expected SFU census (fsin/fcos/fexp2/flog2, fmin/fmax/
ftrunc/ffloor/fceil) is masked behind that first decline. Signal
only, per plan.

## S5 open issues

- gl_FragCoord (position-slot input) support in the translator —
  the first blocker for the Mandelbulb FS gate.
- SFU and rounding/min-max ALU coverage for the fractal shader
  (fsin, fcos, fexp2, flog2, fmin, fmax, ftrunc, ffloor, fceil)
  under the D-ISA-12 contract (excluded vs llvmpipe by design;
  S5's gate is the diff threshold, ≥99.9% pixels exact at 800x600
  with max delta reported).
- Discard/divergence test (plan S5) — kill under divergence
  through the CF walker (the FS-under-divergence decline above is
  the known gap).
- CS atomics (AMO scope by address) if a future kernel needs them;
  subgroup collectives (syncwarp with real member masks,
  ballot/vote/shfl) remain reserved in the ISA and unimplemented
  in the translator.
