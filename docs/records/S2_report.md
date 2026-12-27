---
kind: landing
date: 2026-12-01
topic: s2-report
queue-id: none
blocks: []
supersedes: []
---

# Mesa LGPU Sim — Milestone S2 Report

Date: 2026-11-28. Executors: two Muse subagent sessions on whss5
(Part 1: Mesa translator; Part 2: Spike oracle), per
`docs/Mesa_LGPU_Sim_Plan.md` milestone S2 and
`docs/Shader_ISA_Bringup_Plan.md` workstream B. All work under
`/Local/chenpeng/` on whss5; the pinned reference tree
`/Local/chenpeng/lavapipe-demo` was not modified.

**Verdict: S2 complete — both gates passed.**

- Part 1 (the S2 gate): with `LGPU_SIM` unset the fork build is
  pixel-identical to the golden; with `LGPU_SIM=1` the triangle
  demo's REAL shaders (translated from NIR to RISC-V/Xlgpu and
  executed by the S1 interpreter) are pixel-identical to the
  golden: **0 / 480,000 mismatched pixels, max delta 0** in both
  modes, with debug confirmation that the sim path genuinely ran
  (0 declines, 0 faults).
- Part 2 (Spike oracle): Spike @ 6e188877 builds; the base string
  rv64imafd_zicsr_zba_zbb_zbs_zca_zfh validates (riscv-tests
  159/160 — the one failure is a target-config mismatch, not an
  ISA defect — plus 10/10 directed extension groups); the Xlgpu
  extlib runs both S1 shader binaries and the first Spike↔sim
  differential PASSES exactly (FS rtwrite = magenta (1,0,1,1);
  VS output bit-identical to the input record).

Commits: LGPU repo `26e21e1` (interp encoding pinned) and
`a7c5b83` (lgpu_asm.py fmv fix); Mesa fork branch `lgpu-sim`
`86adc23` (local only, push pending from the local VM);
riscv-isa-sim branch `lgpu-dev` `2c2397c` (local only).

---

# S2 Part 1 — Mesa LGPU sim: real triangle shaders through the Xlgpu sim, pixel-exact

Worker: Part 1 (Mesa). Host: whss5, all work under /Local/chenpeng/.
Result: **S2 gate passed.** (a) `LGPU_SIM` unset → pngcmp vs golden
0/480,000 IDENTICAL. (b) `LGPU_SIM=1` → pngcmp vs golden 0/480,000
mismatched, max per-channel delta 0, IDENTICAL — with both demo
shaders genuinely translated to RISC-V/Xlgpu and executed by the
interpreter (debug log: FS translated 16 words / 3 interp channels,
VS translated 16 words, both shims running, zero declines, zero
faults, zero unprepared invocations).

Commits:
- LGPU repo (master): `26e21e1` Step 1 interp pinning; `a7c5b83`
  lgpu_asm.py fmv fix. Report section left uncommitted, as are the
  other worker's files.
- Mesa fork (branch `lgpu-sim`, local only, no push): `86adc23`
  (18 files, +1735/−151) on top of S1's `5462011`.

## Step 0 — IR ground truth (hook finding + deviations)

Both shaders reach llvmpipe as **NIR in deref form**
(load_deref/store_deref), not as load_input/store_output
intrinsics — observed via env-guarded `nir_print_shader` dumps
(`LGPU_DUMP_NIR`, kept permanently in lp_state_fs.c
`generate_variant` and draw_llvm.c; the dump run rendered IDENTICAL,
so the native path is unharmed).

- FS (lp_state_fs.c, `shader->base.ir.nir`): 1 input fragColor vec3
  (VARYING_SLOT_VAR0, driver_location 0, INTERP_MODE_NONE), 1 output
  outColor vec4 (FRAG_RESULT_DATA0, dl 0). Body: load_deref,
  load_const 1.0, vec4, store_deref.
- VS (draw module, `draw->vs.vertex_shader->state.ir.nir` at variant
  creation in draw_llvm.c): inputs inPos vec2 (GENERIC0, dl 0),
  inColor vec3 (GENERIC1, dl 1); outputs gl_Position (POS, dl 0),
  fragColor vec3 (VAR0, dl 1).

Design consequence: the translator clones the NIR
(`nir_shader_clone`; the original is never mutated, so the native
fallback keeps it) and runs `nir_lower_io(clone,
nir_var_shader_in|nir_var_shader_out, type_size_vec4, 0)` on the
clone only — the same recipe as `lvp_nir_lower_blend`
(lvp_pipeline.c:187). After lowering, intrinsic base =
driver_location in vec4-slot units (verified in nir_lower_io.c);
leftover deref_var instructions are dead and skipped by the walker.

Deviations from the plan's letter, both recorded:
1. Plan §2 placed the translator in `src/gallium/drivers/lgpusim/`;
   per task instruction the code lives alongside the S1 files in
   `src/gallium/drivers/llvmpipe/` (lp_lgpu_nir.c/.h, lgpu_enc.h).
2. The plan assumed load_input/store_output intrinsics at the hook;
   the actual IR is deref form, hence the clone+lower_io step above.
   The translator itself is intrinsic-driven after lowering, as
   planned.

## Step 1 — interp encoding pinned (LGPU repo `26e21e1`)

isa/lgpu_isa.py:296-314. Layout (custom-1 opcode 0x2B):
[31:25] funct7=0x01 (INTERP_FUNCT7), [24:20] mode, [19:15]
attr[4:0], [14:12] attr[7:5] (the funct3 field is immediate payload;
interp is the only funct7=0x01 op), [11:7] rd = destination
f-register. `enc_interp(attr, mode, fdst)`; spot values:
enc_interp(5,0,10)=0x0202852B, enc_interp(0,1,0)=0x0210002B.
Mode bits: NOPERSPECTIVE=0x01, FLAT=0x02, CENTROID=0x04,
AT_SAMPLE=0x08; bit 0x10 reserved (must be 0; interpreter faults).
tools/lgpu_asm.py gained `interp fdst, attr, mode`.

**Attr semantics (decision, recorded as erratum E-S2-1 in
docs/Shader_ISA_Bringup_Plan.md:154, per D4):** attr is the flat
scalar channel index into the FS input coefficient arrays exactly
as llvmpipe's NIR builder indexes its input array (position slot
excluded): `attr = input_slot*4 + component`, input_slot = NIR
driver_location, range 0–255. The perspective w plane is launch
state, not a channel. This supersedes spec §5.4's pre-pinning
"attribute index (imm, 0–31)". tools/gen_enc_h.py (new) generates
tools/lgpu_enc.h (opcode/funct7/mode/CSR constants), copied into the
fork at src/gallium/drivers/llvmpipe/lgpu_enc.h and consumed by both
the translator's asm templates and the interpreter.

## Step 2 — translator (lp_lgpu_nir.c, 896 lines; entry lp_lgpu_nir.c:774)

- Form: single LLVM function `lgpu_entry(i64,i64,i64,i64)->void`;
  parameters land in a0..a3 per the RISC-V LP64 convention (VS uses
  a0..a3, FS a0). Execution starts at .text offset 0 (interpreter PC
  is a byte address, prog[pc/4]); the translator FAILS the variant
  (→ native fallback) if .text has any relocation, size%4≠0, or the
  entry symbol address ≠ 0.
- SSA model: each NIR SSA def = one scalar LLVM value per component
  (float or int by natural kind, bitcast on consume); load_const
  stored as i32 bits. Straight-line only: multiple sequential blocks
  OK; any non-return jump, non-entrypoint impl, surviving deref
  load/store, unknown op/intrinsic, bit_size ∉ {32,1} → clean
  decline with reason under LGPU_DEBUG.
- Codegen: LLVM C API; target riscv64-unknown-elf, CPU generic-rv64,
  features "+m,+a,+f,+d,-c" (compressed off — the interpreter
  assumes 4-byte words), CodeGenLevelDefault, RelocStatic,
  CodeModelSmall; object emitted via
  LLVMTargetMachineEmitToMemoryBuffer (lp_lgpu_nir.c:705), .text
  extracted via the Object API. Mesa's meson.build now links the
  RISC-V target into llvmpipe (top-level meson.build: llvm_modules
  += riscvcodegen/riscvdesc/riscvinfo/riscvasmparser under
  draw_with_llvm) — before this, only the native x86 target was
  linked. LLVMInitializeRISCVAsmParser() must be called explicitly
  or inline asm aborts emission ("no asm parser for this target").

### NIR coverage (op/intrinsic → lowering)

| NIR | Lowering |
|---|---|
| load_const | i32 bit pattern in SSA map |
| deref_var (post-lower_io) | skipped (dead) |
| load_input (VS) | float load from a1 + slot*16 + comp*4 |
| load_input (FS) | interp inline asm per component (emit_interp, lp_lgpu_nir.c:157), attr = base*4 + component + comp0, mode from the input var (see below) |
| store_output (VS) | store to a2 + slot*a3 + comp*4 (a3 = slot stride param) |
| store_output (FS, FRAG_RESULT_DATA0 only) | collected into color[4]; epilogue emits rtwrite asm + endpgm asm |
| mov, vec2/vec3/vec4 | SSA copy / component gather |
| fadd fsub fmul fdiv fneg | LLVM FAdd/FSub/FMul/FDiv/FNeg (no fast-math, no contraction) |
| fabs | bit-and 0x7FFFFFFF on the i32 view |
| iadd isub imul ineg iand ior ixor inot ishl ishr ushr | integer LLVM ops |
| flt fge feq fneo fneu; ilt ult ieq ine | LLVM FCmp/ICmp + ZExt to i32 0/1 |
| i2f32 u2f32 f2i32 f2u32 f2f32(identity) i2i32 b2i32 | SIToFP/UIToFP/FPToSI/FPToUI/bitcast/trunc-zext |
| bcsel | LLVM select |
| jump (return only) / end of impl | FS: rtwrite+endpgm epilogue; VS: endpgm; ret |

Outside the subset → decline: fmin/fmax/ftrunc/ffloor/fceil (no
C-API intrinsic builders used), textures/samplers, system values,
FS load_input of the position slot or of integer inputs, FS
store_output to non-DATA0, VS non-float outputs, control flow.
Interp mode mapping mirrors the native lp_create_fs_state mapping:
INTERP_MODE_NONE on a non-integer non-COL input → perspective
(mode 0); SMOOTH → perspective; NOPERSPECTIVE → LINEAR bit; FLAT →
CONSTANT bit; var->data.centroid/sample set the CENTROID/AT_SAMPLE
bits. The demo's fragColor is perspective, mode 0.

### Xlgpu lowering mechanics (chosen approach (1): inline asm)

A quick experiment on the prebuilt LLVM 20.1.8 confirmed approach
(1) works and stub functions (approach (2)) are unnecessary:
- interp: asm template `.word <enc>` + `fmv.x.w $0, ft11` with
  constraints "=r,~{f31}" — the interp encoding's rd is baked in as
  ft11 (f31); the result is moved to an integer register and
  bitcast to float in IR. Emitted .text carried zero relocations.
- rtwrite: stage the four color components with fmv.w.x into the
  consecutive window ft8–ft11 (f28–f31), `mv t6, $index`, then
  `.word <enc with rs1=t6, fbase=28>`; clobbers ~{f28..f31},~{x31}.
- endpgm: `.word <enc>` alone.
Encodings in the asm text are computed in C from lgpu_enc.h, which
is generated from isa/lgpu_isa.py — the pinned encodings remain the
single source. "=f" constraints cannot name the baked-in rd, hence
the ft11 staging; this is the documented reason for the shape.

### Interpreter extensions (lp_lgpu_interp.c, 905 lines)

- Full opcode 0x53 block: fadd/fsub/fmul/fdiv .s/.d, fsqrt,
  fsgnj(.n/.x), fmin/fmax (RISC-V NaN and ±0 semantics, not host
  fminf), fcvt.s.d/d.s, feq/flt/fle .s/.d, fcvt.{w,wu,l,lu}.{s,d}
  (rm ∈ {RNE,RTZ,RDN=RMM handled per spec set; others fault),
  fcvt.{s,d}.{w,wu,l,lu} (direct int→float conversion to avoid
  double rounding), fclass; NaN-boxing throughout, canonical-NaN
  results (RISC-V returns 0x7FC00000/0x7FF8… where x86 propagates
  payloads). fmv.x.w/fclass.s at funct7 0x70, fmv.x.d/fclass.d
  0x71, fmv.w.x 0x78, fmv.d.x 0x79 (see Defects — S1 had 0x70/0x78
  swapped).
- fmadd family (opcodes 0x43/0x47/0x4B/0x4F) via host fmaf/fma with
  canonicalization. (The translator does not enable contraction, so
  the demo binaries contain none; implemented for S3 headroom.)
- interp (lp_lgpu_interp.c:822, OP_CUSTOM1 dispatch, funct7 ==
  INTERP_FUNCT7): replicates the native gallivm float sequence
  exactly — per lp_bld_interp.c, value = fmaf(dadx, pix_x, a0) then
  fmaf(dady, pix_y, value), pix = absolute integer pixel coords as
  floats; perspective (mode without NOPERSPECTIVE) then multiplies
  by (1.0f / w) where w is the same linear form over the w plane
  and the divide is an exact IEEE divide (lp_build_rcp falls
  through to LLVMBuildFDiv in this build — verified in
  lp_bld_arit.c; the SSE rcp path is `if (false && ...)`).
  FLAT → a0. CENTROID/AT_SAMPLE are accepted and evaluated at the
  pixel center — exact at the gated single-sample configuration.
  Reserved mode bit or attr ≥ interp_channels → fault. Dead/killed
  lanes still evaluate (data flow only, no side effects).

### Opcode census of the two translated binaries (16 words each)

FS: li a0,0 · **interp ft11, attr0** · fmv.x.w · **interp attr1** ·
fmv.x.w · **interp attr2** · fmv.x.w · lui a4 · fmv.w.x ft8 ·
fmv.w.x ft9 · fmv.w.x ft10 · fmv.w.x ft11 · mv t6,a0 · **rtwrite**
· **endpgm** · ret. Base-RV: addi×2, lui×1, fmv.x.w×3, fmv.w.x×4,
jalr(ret)×1. Xlgpu: interp×3, rtwrite×1, endpgm×1.

VS: flw×5 (a1 record loads) · add a3,a2,a3 (slot-1 base) · lui ·
fsw×5 · sw×2 (constant bit patterns for pos.z=0.0, pos.w=1.0
stored as integers — the SSA map keeps load_const as i32 bits and
LLVM folds bitcast+store into sw) · **endpgm** · ret.
Base-RV: flw×5, add×1, lui×1, fsw×5, sw×2, jalr×1. Xlgpu: endpgm×1.

Every base-RV word was cross-checked with llvm-mc --disassemble
(riscv64, +m+a+f+d): all decode as the instructions above; the only
"invalid encoding" warnings are the three custom Xlgpu words, as
expected.

## Step 3 — marshaling vs ISA §9

- VS (lp_lgpu_vs.c): per-vertex record of one vec4 slot per input
  location, missing components filled (0,0,0,1), format components
  copied verbatim; per-lane a0 = zeroed param block, a1 = lane's
  record, a2 = lane's output record base, **a3 = 16 (bytes, one
  vec4 slot stride)**. Translator slots are NIR driver_locations;
  the bridge to draw data[] slots is built in prepare() from the
  NIR output variables (position → draw->vs.position_output; other
  outputs pair in driver_location order against info order) and
  poisons the layout on any mismatch — no private shader ABI.
  Scatter/clipmask/viewport logic is S1's, with the viewport
  transform in fmaf form matching draw_llvm.c's generate_viewport.
- FS (lp_lgpu_fs.c): warp state extended with the interp channel
  (lp_lgpu_interp.h): coefficient triples per flat channel +
  the w triple + per-lane pixel coords. The shim fills tables from
  the jit a0/dadx/dady arguments with **coefficient index =
  attr + 4** (the JIT arrays are [attrib][chan] with attrib 0 =
  position; the w plane is coefficient index 3). Per-lane sp into a
  thread-local 32×2048-byte stack; S1 mask permute (raster→lane
  swizzle) and CSR provider unchanged; RT commit via
  util_format_pack_rgba as S1.
- Program hand-off: FS prepare (thread-local set) now happens at
  **all four** rasterizer jit call sites: lp_rast_priv.h:279
  (shade_quads_all), lp_rast.c:374 (whole-tile loop),
  lp_rast.c:484 (edge-test), lp_rast_linear_fallback.c:113. The
  whole-tile and fallback sites were found by fault counting during
  bring-up (768 unprepared invocations → black triangle interior
  before the fix).
- Gating unchanged in shape from S1 (FS: single R8G8B8A8_UNORM
  cbuf, no depth/blend/MSAA/occlusion, coverage_samples == 1; VS:
  the demo's two vertex elements), now driven by translation
  success: gate = LGPU_SIM on AND program non-NULL AND key
  constraints, else native.

## Step 4 — exit test numbers

Demo: /Local/chenpeng/lavapipe-demo/demo/triangle against
/Local/chenpeng/mesa-lgpu-build/prefix (VK_ICD_FILENAMES =
prefix lvp_icd.x86_64.json; LD_LIBRARY_PATH = deps llvm lib +
prefix lib). Golden: /Local/chenpeng/lgpu/tests/goldens/
triangle.png (800×600), compared with tools/pngcmp.py.

- (a) LGPU_SIM unset: mismatched pixels 0 / 480,000, max delta 0,
  IDENTICAL.
- (b) LGPU_SIM=1: mismatched pixels 0 / 480,000, max delta 0,
  IDENTICAL. **S2 gate: PASS.**
- LGPU_DEBUG=1 confirmation on the final build: FS translated
  (16 words, 3 interp channels), VS translated (16 words, in 2 /
  out 2 slots), VS prepare out_map [0 1 -1 -1] (pos draw 0 ↔
  xlate 0), both shims running, 0 declines / 0 faults / 0
  unprepared invocations.

## Defects found

1. **S1 latent: fmv.w.x / fmv.x.w funct7 swapped** in both
   lp_lgpu_interp.c's decoder and tools/lgpu_asm.py's encoder
   (0x70 ↔ 0x78; spec/LLVM: FMV.X.W=0x70, FMV.W.X=0x78; llc
   evidence: fmv.x.w a1,ft11 = 0xe00f85d3, fmv.w.x fa3,a1 =
   0xf00586d3). Latent because S1's canned shaders used no fmv
   forms and the S1 llvm-mc cross-check only covered words present.
   Fixed in the S2 interpreter rewrite and in lgpu_asm.py
   (LGPU commit `a7c5b83`).
2. **S2 hook bug (fixed in-commit):** draw_llvm_variant is MALLOC'd
   without zero-init (draw_llvm.c:535), so the new lgpu_prog field
   held heap garbage — prepare() proceeded on a non-NULL garbage
   pointer while the JIT stayed native (a false-green sim run).
   Fixed with an explicit `variant->lgpu_prog = NULL`
   (draw_llvm.c:542) plus first-call shim prints that distinguish
   "sim ran" from "fell back".
3. **S2 marshaling bug (fixed in-commit):** VS a3 was set to
   nr_out_slots*16 (per-vertex record size) instead of the §9 slot
   stride 16; slot-1 (fragColor) stores landed one slot past the
   record and setup read zero coefficients — triangle shape correct,
   interior (0,0,0,255), 153,000 mismatched pixels. Fixed
   (lp_lgpu_vs.c, a3 = 16).
4. **Build environment (whss5, not code):** editing llvmpipe
   meson.build triggers a meson reconfigure that re-resolves the
   static libzstd path from llvm-config to a nonexistent
   /usr/lib/x86_64-linux-gnu/libzstd.a; worked around by pointing
   the generated build.ninja at the lavapipe-demo deps copy
   (/Local/chenpeng/lavapipe-demo/deps/local/lib/libzstd.a) after
   each reconfigure, and -lxml2 (also from llvm-config system libs)
   via a libxml2.so symlink in the work dir on LIBRARY_PATH. The
   lavapipe-demo tree was not modified.

## Open issues for S3

- Translator subset is deliberately narrow (straight-line, float
  IO, no textures/system values/control flow). Widening order
  suggested by the plan: control flow (branches over NIR blocks —
  the interpreter already handles jal/branches and the mask stack),
  then integer IO / flat inputs, then system values via the CSR
  provider.
- CENTROID / AT_SAMPLE interp modes are evaluated at pixel center;
  correct only because the FS gate requires coverage_samples == 1.
  MSAA support needs real centroid/sample positions in the warp
  state.
- fmin/fmax/ftrunc/ffloor/fceil and the rest of the ALU set decline
  to native; adding them needs LLVM intrinsic builders via the C++
  gallivm side or hand-built IR patterns (fmin/fmax must keep
  RISC-V NaN semantics, which LLVM's minnum does not guarantee).
- Variant destroy now frees lgpu_prog on both sides
  (lp_state_fs.c:4249 fs_destroy_cb; draw_llvm.c:2317), but
  translation results are not cached across variant recreations —
  every variant creation re-runs NIR lowering + RISC-V codegen
  (~ms each). A program cache keyed by NIR blake3 is S3 work.
- The FS interp channel caps at 128 coefficient channels in the
  shim's stack arrays (32 input slots); the ISA attr field allows
  256 channels (64 slots). Raise if a shader with more inputs is
  ever admitted by the gate.
- lgpu_enc.h is generated into the LGPU repo and copied into the
  fork by hand; the fork build does not yet regenerate it.

---

# S2 Part 2 — Spike oracle, Xlgpu extlib, first Spike↔Mesa-sim differential

Date: 2026-11-28. Executor: Muse subagent session on whss5.
Scope: workstream B (B1–B4) of `docs/Shader_ISA_Bringup_Plan.md` against
the S1 shader binaries. All work under `/Local/chenpeng/`; the Mesa
tree and build dir (Part 1) were not touched. **Verdict: complete** —
Spike builds, the base ISA string validates, the Xlgpu extlib runs
both S1 binaries, and the captures agree with the Mesa sim's S1
results exactly.

## 1. Spike build (B1)

- Checkout: `/Local/chenpeng/riscv-isa-sim`, branch `lgpu-dev` @
  `6e188877` (upstream master 2026-11-25), clean before this work.
- Configure: `mkdir build && cd build && ../configure` — no extra
  flags. `make -j$(nproc)` → `MAKE_EXIT=0`; `spike` (310 MB with
  symbols) and `spike-dasm` built.
- Missing deps: exactly one. The `berkeley-softfloat-3` submodule was
  un-initialized in the grafted checkout (`make` failed with "No rule
  to make target '../softfloat/../berkeley-softfloat-3/source/
  include/softfloat.h'"); fixed with
  `git submodule update --init berkeley-softfloat-3` (checked out
  `07ebd29d`). `dtc` (`/usr/bin/dtc`) and the host gcc/g++ were
  already installed; boost was not needed by the configure. No ACT4
  environment pieces were required.
- Version banner: `Spike RISC-V ISA Simulator 1.1.1-dev`
  (`spike --help`; there is no `--version`). Default ISA shown by
  `--help`: `rv64imafdc_zicntr_zihpm`; the validated string below is
  passed explicitly with `--isa` everywhere.

## 2. Base-ISA validation (B2)

Base string: `rv64imafd_zicsr_zba_zbb_zbs_zca_zfh` (xlgpu comes from
the extlib, not the ISA string, for the directed/harness runs).

Test machinery found on whss5: a riscv-tests tree with prebuilt
`*-p-*` binaries at
`/Local/chenpeng/rv64e-ws3/pyo3-copy/riscv-tests/isa/` (the gem5
pyo3 copy). No RISC-V gcc is installed, so the prebuilt binaries were
run directly on this Spike, one `timeout 20 spike --isa=<base> <elf>`
per test, exit 0 = pass:

| Suite | Pass | Fail |
|---|---|---|
| rv64ui | 53 | 1 (`rv64ui-p-ma_data`) |
| rv64um | 13 | 0 |
| rv64ua | 19 | 0 |
| rv64uf | 11 | 0 |
| rv64ud | 12 | 0 |
| rv64uzba | 8 | 0 |
| rv64uzbb | 24 | 0 |
| rv64uzbs | 8 | 0 |
| rv64uzfh | 11 | 0 |
| rv64uc (Zca evidence) | 1 | 0 |
| **Total** | **159** | **1** |

Directed bare-metal tests (written for this milestone, `xlgpu/
directed.c`, clang `--target=riscv64 -march=rv64imafd_zicsr_zba_
zbb_zbs_zca_zfh`, tohost exit, one ELF per group, exit
`group*100+subcase` on mismatch): **10/10 groups PASS** — I, M, A,
F, D, Zba, Zbb, Zbs, Zca, Zfh. The Zca group emits real 16-bit
encodings (objdump of `directed_9.elf`: c.sd `0xe004`, c.ld `0x6008`,
c.addi `0x028d`); the Zfh group checks flh/fsh/fadd.h against
hand-checked bit patterns (1.5=0x3E00, 2.25=0x4080, sum 3.75=0x4380).
Two directed expectations were wrong on first run (an XOR constant
and a mulhu case) and were corrected after independent recomputation;
both were test bugs, not Spike bugs — Spike's answers matched the
recomputed values.

Finding (the one riscv-tests failure): `rv64ui-p-ma_data` fails with
tohost = 668. That binary was built for a target whose misaligned
loads/stores trap; Spike emulates misaligned accesses instead. Both
behaviors are spec-legal; this is a target-configuration mismatch of
the prebuilt binary, not a base-ISA correctness defect. Everything
else — including all of F/D/Zfh and the bitmanip suites — is green,
so the base string is validated as an oracle.

## 3. Xlgpu extlib (B3) — `xlgpu/xlgpu.cc`, no core edits

Mechanism found in this tree: `extension_t`
(`riscv/extension.h`) with `get_instructions()` /
`get_disasms()` / `get_csrs()`, registered with
`REGISTER_EXTENSION`, loaded with `--extlib=<lib>.so` — the in-tree
example is `customext/cflush.cc`, which this follows. The extension
lives in new files under `/Local/chenpeng/riscv-isa-sim/xlgpu/` and
builds as `liblgpu.so` against the Spike build tree. **No Spike core
source was modified.**

Two mechanism facts that cost bring-up iterations and are recorded
in the README:

- The extension must be enabled as `_xlgpu` in the ISA string.
  Spike's ISA parser strips the `x` prefix and calls
  `find_extension("lgpu")` (`riscv/extensions.cc:19-46`), so the
  library is `liblgpu.so` and the registry name is `lgpu`.
  `--extension=` does not instantiate a plain extension (it is the
  RoCC path).
- Bare-metal code must set `mstatus.FS` before FP instructions
  (Spike resets FS=Off; the first `flw` trapped). `xlgpu/start.S`
  sets FS=Dirty and installs an mtvec handler exiting via tohost
  with code 0xEE, so any trap fails fast instead of hanging on
  mtvec=0.

Implemented, with encodings/CSR addresses transcribed once from
`isa/lgpu_isa.py` (cited in the source header):

- Instructions: setrecon (custom-0 f7=0x00, offset bits [24:12]) =
  no-op; kill (custom-0 f7=0x03 f3=0) = sets a dead flag suppressing
  later rtwrite/zwrite side effects; endpgm (f7=0x03 f3=1) = returns
  control to the address in `ra`; rtwrite (custom-1 f7=0x02 f3=0) =
  captures {rt index from the rs1 x-register, r/g/b/a f32 bits from
  the 4 consecutive f-registers at the rd field}; zwrite (f3=1) =
  captures the depth f32 bits.
- CSRs: every §4 CSR in `lgpu_isa.py` (0x8C0–0x8E2) as read-only
  constant CSRs with lane-0 values (laneid 0x8C0 = 0, pix.x 0x8D0 =
  0, pix.y 0x8D1 = 0, wgsize.x = 32, warpwidth 0x8E0 = 32, facing =
  1, rest 0). The FS binary's csrr instructions do not trap.
- Capture: primary mechanism is a guest-memory record at an address
  the harness programs through a harness-only writable CSR
  `lgpu.capture` (0x8F0, **not** an ISA CSR); layout in
  `xlgpu/README.md`. The extlib also prints one structured
  `XLgpu ...` stdout line per event.

Semantic gaps vs the warp ISA (documented in the README): endpgm
returns via `ra` rather than halting the hart (difference confined
to the harness boundary; the capture stays intact and the harness
exits via tohost with a verdict); kill is state-only (single thread
keeps executing with side effects suppressed — the S1 binaries never
kill); warp collectives are not decoded and trap, per the plan's
§0 scoping (Spike never models a warp).

## 4. Runner harness + the first differential (B4)

`xlgpu/harness.c` sets up the §9 entry state and runs one lane-0
thread of each S1 binary (words generated by `tools/lgpu_asm.py`
from `tools/shaders/lgpu_s1_{fs,vs}.asm`):

- FS: a0 → param block {1.0, 0.0, 1.0, 1.0}, valid stack; checks one
  rtwrite with rt=0 and (r,g,b,a) bits (0x3F800000, 0x00000000,
  0x3F800000, 0x3F800000), plus pix.x/pix.y/laneid re-reads == 0.
- VS: a1 → record {pos (0.25, -0.5, 0.0, 1.0), color (0.125, 0.5,
  0.875, 1.0)}, a2 → output buffer, a3 = 32 (the asm's record size);
  checks the 32 output bytes equal the input bit-for-bit.
- Plus zwrite (depth bits 0x3F000000 = 0.5f) and kill-suppression
  checks. Runner: `xlgpu/run_differential.sh`.

Verbatim final run:

```
== harness (FS + VS + zwrite + kill, extlib) ==
XLgpu rtwrite rt=0 r=0x3f800000 g=0x00000000 b=0x3f800000 a=0x3f800000
XLgpu endpgm
XLgpu endpgm
XLgpu zwrite depth=0x3f000000
XLgpu endpgm
XLgpu kill
XLgpu rtwrite rt=0 r=0x3f800000 g=0x3f800000 b=0x3f800000 a=0x3f800000 (dead, suppressed)
XLgpu endpgm
HARNESS: PASS (exit 0)
== directed base-ISA groups (no extlib) ==
directed I: PASS
directed M: PASS
directed A: PASS
directed F: PASS
directed D: PASS
directed Zba: PASS
directed Zbb: PASS
directed Zbs: PASS
directed Zca: PASS
directed Zfh: PASS
```

This is the Spike↔Mesa-sim agreement on the S1 binaries: the FS
rtwrite capture (rt=0, magenta 1.0/0.0/1.0/1.0) is exactly the
constant color the Mesa sim committed for every covered pixel in
S1, and the VS output is the same 32-byte passthrough the Mesa sim
produced. **Differential: PASS.**

## 5. Commits

- riscv-isa-sim, branch `lgpu-dev`, local only (not pushed):
  **`2c2397c`** "xlgpu: Spike extlib (setrecon/kill/endpgm/rtwrite/
  zwrite + identity CSRs), shader-runner harness, directed base-ISA
  tests (LGPU S2 part 2)" — 9 new files under `xlgpu/`
  (xlgpu.cc, harness.c, directed.c, start.S, link.ld, Makefile,
  run_differential.sh, README.md, .gitignore). Build artifacts and
  generated word headers are gitignored; the submodule init is the
  only other working-tree change and matches the recorded gitlink.

## 6. Open issues

- `rv64ui-p-ma_data` vs Spike misaligned-access emulation (above):
  if a trapping-misaligned oracle is ever required, the test must be
  rebuilt for a trapping target config; no Spike option selects it.
- The extlib is built with `-std=c++17` (Spike's mmu.h uses C++20
  bit-field initializers — warnings only under C++17; a strict
  C++20 build of the extlib TU hits a glibc `SYS_futex` header
  conflict on this host). Harmless today; revisit if Spike moves
  its minimum standard.
- Per-lane identity values beyond lane 0, SFU instructions, and
  the tex/graphics sends remain unimplemented in the extlib by
  design (plan §0 / milestone scope); they trap as illegal
  instruction until their milestones.
