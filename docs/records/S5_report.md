---
kind: landing
date: 2026-12-01
topic: s5-report
queue-id: none
blocks: []
supersedes: []
---

# S5 Report — Mandelbulb through the sim, SFU coverage, phase close-out

Date: 2026-11-29. Milestone S5 of `docs/Mesa_LGPU_Sim_Plan.md` (the final
milestone of the Mesa LGPU sim phase).

Repos and commits:

- Mesa fork `/Local/chenpeng/mesa-lgpu`, branch `lgpu-sim`:
  `265094e` (ISA header: SFU funct7s, FS position param + fork-local pins),
  `8978e94` (translator: gl_FragCoord, SFU lowering, ALU widening),
  `962faf2` (interpreter: SFU block, reconvergence and denormal fixes),
  `53e2f1e` (FS shim: position coefficients, const bases, bigger stacks).
  On top of S4's `a342a06`. Not pushed (push is a local-VM step).
- riscv-isa-sim `/Local/chenpeng/riscv-isa-sim`, branch `lgpu-dev`:
  `2316c74` (xlgpu extlib SFU ops + directed differential). On top of S4's
  `1b983b1`. Not pushed.
- lgpu repo: `f5daba3` (SFU encoding pins + FS position param pin),
  `6788865` (D-ISA-12 SFU algorithms: spec, Python reference, exhaustive
  validation), `f1cde9b` (errata E-S5-1/E-S5-2 + spec conformance).

## The gate — threshold NOT met, cause attributed

Standard (plan §4): Mandelbulb at 800×600 with `LGPU_SIM=1` through the sim
(fractal FS actually translated and executed; a fallback render does not
count), ≥ 99.9% of pixels exact vs the native golden, max delta reported,
every non-exact pixel attributed.

Result, cold shader cache, `LGPU_SIM=1` + `LGPU_DEBUG=1`:

| Measure | Value |
|---|---|
| Fractal FS declines | **0** (FS translated, 19,594 words; two FS variants exist across runs, 19,475–19,666 words) |
| Exact pixels | **478,476 / 480,000 = 99.6825%** |
| Mismatched pixels | 1,524 (1,044 over the 99.9% allowance of 480) |
| Max per-channel delta | 81 |
| Histogram | delta 1: 1,281 · delta 2: 62 · delta > 2: 181 |
| Sim output md5 | `e05bda4d9a7a777bad0faebfe7f19f98` |
| Native golden md5 | `4ba353e090034ecea91fe9e5d6c15a22` (`tests/goldens/fractal.png`, new this milestone) |
| Sim wall time | 9.1 s multithreaded (55.0 s with `LP_NUM_THREADS=1`); outputs byte-identical between the two — deterministic, not a race |

**The ≥ 99.9% figure is not met.** The shortfall is attributed, with
evidence, to the divergence class the plan itself sanctions — our SFU
follows the D-ISA-12 contract, not llvmpipe's gallivm/libm values — plus
chaotic amplification of those last-ULP differences by the raymarcher's
discrete stepping:

- Ablation at 160×120 (sim vs native, staged shader variants):
  background-only variant **identical**; march-only variant 0.11%
  mismatched; fake-normal variant 0.05%; full shader 0.35% ≈ the gate
  rate (0.3175%). Divergence scales with the number of SFU-class
  evaluations per pixel (fpow/trig chains in the distance estimator and
  shading), not with any single pipeline stage.
- 84% of mismatches are delta 1 (one ULP at 8-bit quantization). The
  51 pixels with delta > 10 cluster at the bulb's right
  filament/silhouette (x≈507–529, y≈219–235): there a 1-ULP difference
  in the distance estimator flips a march step or a hit test, and the
  shading changes discontinuously. Any two conforming implementations
  of this shader differ there; it is not a defect signature.
- Everything that must be bit-exact is bit-exact (regressions below;
  SFU probe bit-exact against the validated reference). No non-SFU
  cause was found, and the SFU algorithms were **not** bent toward
  native's values to chase the number — that would break the
  `docs/SFU_Algorithms.md` contract and the Spike differential.

Whether 99.68% with this attribution satisfies the plan's intent is a
ruling for the user; the number as written stands unmet.

The only remaining decline anywhere in the demo is the vertex shader's
`gl_VertexIndex` (`load_vertex_id`), which stays native. Gating is
per-stage; the gated FS translates fully.

## Step 1 — position-slot input (gl_FragCoord)

llvmpipe's FS JIT computes FragCoord in `lp_bld_interp.c`: x/y are the
integer pixel coords + 0.5 (`pos_offset`), z and w (1/w) are linear
plane evaluations over the position slot's coefficients with **no
perspective divide**. The translator now lowers a position-slot
`load_input` with existing ISA mechanisms only (erratum E-S5-1):

- x = `fcvt`(pix.x CSR 0x8D0) + 0.5f; y likewise (CSR 0x8D1).
- z = `fmaf(z_dadx, pxf, z_a0)` then `fmaf(z_dady, pyf, ·)`; w the same
  form with the w coefficients — the exact native sequence.
- The FS shim publishes the six coefficients (param-block qword 68,
  `PARAM_FS_POS_QW`; [z_a0, z_dadx, z_dady, w_a0, w_dadx, w_dady]) from
  the same setup state the interp path uses (coefficient indices 2/3).

## Step 2 — SFU + rounding coverage

Encodings pinned (E-S5-2): custom-0, funct7 rcp=0x20, rsqrt=0x21,
sqrt.approx=0x22, sin=0x23, cos=0x24, exp2=0x25, log2=0x26; funct3=0,
rs2=0, R-type f-register operands. Algorithms are defined once in
`docs/SFU_Algorithms.md` (f32 + fmaf + bit ops only, canonical NaN
0x7fc00000) and implemented identically in the Mesa interpreter
(`lp_lgpu_interp.c`, self-contained helper block) and the Spike extlib.

Translator lowering decisions, from gallivm source (`lp_bld_arit.c`):

- `frcp` → exact `FDiv`; `frsqrt` → `fsqrt` + `FDiv`. Native
  `lp_build_rcp` is FDiv (the RCPPS path is compiled out) and
  `lp_build_rsqrt` is `rcp(sqrt(x))` — both exact, so the SFU
  approximations are deliberately **not** used here. (Consequence:
  sfu.rcp/rsqrt/sqrt.approx are implemented and validated but
  unreachable from NIR lowering; they are exercised by the host
  battery and the Spike differential.)
- `fpow` → `sfu.log2(x) * y` → `sfu.exp2` (SFU-class, sanctioned).
- `fsin`/`fcos` → translator-emitted range reduction then `sfu.sin`/
  `sfu.cos`. Hardware domain is [−π, π] per D-ISA-12; the shader feeds
  |args| up to 8π, so the translator emits
  `kf = round(x·(1/2π)); r = fmaf(−kf, C1, x); r = fmaf(−kf, C2, r)`
  with C1 = f32(2π), C2 = f32(2π − C1). For |x| ≤ π, kf = 0 and the
  sequence is an exact identity. Precision degrades for |x| ≳ 2²⁴
  (the `llvm.round` lowering saturates through i64) — documented
  limitation; the reduction itself is the spec's prescribed form.
- `fmin`/`fmax` → LLVM minnum/maxnum → `fmin.s`/`fmax.s`; the
  interpreter's implementation was verified against RISC-V semantics
  (one NaN → other operand; both NaN → canonical NaN;
  min(+0, −0) = −0, max(+0, −0) = +0), which match NIR semantics.
- `ftrunc`/`ffloor`/`fceil` via an i64 round-trip (no libcalls — a
  relocation declines the variant); floor/ceil as trunc ± select.
  This Mesa has no `nir_op_frnd`; `fround_even` is implemented with a
  magic-add sequence instead. `nir_op_copysign` likewise absent;
  `fsign` is built from bit ops.
- Also widened: `ffma` (fmadd.s), `fsqrt` (fsqrt.s), imin/imax/
  umin/umax via ICmp+Select, fcvt RMM (rm=4) for the round lowering.

### Defects found and fixed en route (all in the fork commits above)

1. **Translator `inot` width bug — the gate blocker.** NIR bools live
   in i32 lanes as 0/1; `LLVMBuildNot` produced 0xFFFFFFFE/0xFFFFFFFF,
   both ≠ 0, so every `inot`-guarded branch took the same side. The
   NIR-unrolled Mandelbulb DE loop's break never fired; state
   compounded speculatively to inf → NaN in the DE return. Fix: mask
   `inot`/`ineg` results to the def bit size.
2. **Constant pool relocations.** The RISC-V backend pooled FP
   constants as unresolved relocations in raw `.text` (loads from
   address 0). Fixed with `--riscv-lower-fpimm-cost=16` +
   `--riscv-disable-using-constant-pool-for-large-ints`, plus a
   hardened decline on any non-empty `.rela.text` (the pre-existing
   relocation iterator check demonstrably failed to fire).
3. **Helper-lane stale spill slots.** Stores gated on `dead`
   (including born-dead helper lanes) left stale arena values that
   live lanes later read. Split into a discard-only `killed` mask
   gating plain stores.
4. **Reconvergence.** Backend-created branches the NIR prepass never
   armed consumed RECON_NONE, and `arrive()` ended the warp,
   discarding frames below. Fixed: nearest-enclosing-recon
   inheritance on push; RECON_NONE pop folds and continues unwinding;
   only divergent branches consume the armed setrecon.
5. **`emit_sfu` inline asm** read its input from the output operand
   ($0 vs $1) — garbage SFU inputs whenever allocation didn't tie the
   registers. (Other staging asm audited correct.)
6. **Host FTZ/DAZ leakage.** The driver thread's MXCSR silently
   flushed denormals inside interpreter helpers (SFU log2 returned the
   x=0 result for every denormal input). Warp slices now run with
   FTZ+DAZ cleared, restored on exit.
7. **setrecon range.** The pinned 13-bit setrecon offset (±4094 B)
   cannot span the ~78 KiB fractal FS, and no trampoline form helps.
   Fork-local proposed pin: `setrecon.far`, custom-0 funct7 0x04,
   18-bit signed offset (±128 KiB), emitted only when the standard
   form can't reach. **Not yet pinned in `isa/lgpu_isa.py` or the
   spec — see open issues in the phase summary.**
8. First-pass SFU exp2 mixed bases (computed 2^(x·ln2)) — caught by
   the host unit test before the gate run; superseded by the
   doc-exact block.

Interpreter limits raised for this shader: `MAX_WARP_STEPS` to 32M;
FS per-lane stack to 256 KiB (heap).

## Step 3 — diff report

Covered by the gate table above. Method: `tools/pngcmp.py` plus a
dedicated analysis pass (per-channel deltas, histogram, spatial
distribution by golden brightness decile and by region). Mismatches
appear in all brightness deciles (ubiquitous ~1-ULP shading
divergence); the high-delta tail concentrates at the silhouette as
described. Attribution experiment: the staged ablation in the gate
section (background / march-only / fake-normal / full), which ties the
divergence rate to SFU-class evaluation count per pixel.

## Step 4 — Spike SFU differential

Extlib (`2316c74`): seven exact-match decode entries on custom-0
funct7 0x20–0x26; semantics ported op-for-op from the interpreter's
verified C block, bits-in/bits-out, with FMA-contraction hazards split
across statements. Spike's process does not set FTZ/DAZ; an RAII
MXCSR guard was added anyway (same discipline as the Mesa side), and
every denormal-sensitive case passed bit-exact.

Directed differential (S3 tex pattern; harness ELF + `sfu_ref.py`
oracle; fixed seed 20261129; specials, the doc's measured worst-case
bit patterns, range boundaries with ULP neighbors, ≥ 4,096 random
in-domain inputs per op):

| Op | Result |
|---|---|
| sfu.rcp | 4137/4137 bit-exact |
| sfu.rsqrt | 4137/4137 bit-exact |
| sfu.sqrt.approx | 4137/4137 bit-exact |
| sfu.exp2 | 4216/4216 bit-exact |
| sfu.log2 | 4339/4339 bit-exact |
| sfu.sin | 4135/4135 in-domain; 267/267 out-of-domain |
| sfu.cos | 4136/4136 in-domain; 267/267 out-of-domain |
| **Total** | **29,771/29,771 bit-exact** |

Out-of-domain sin/cos match because the reference's fold steps are
defined there too and the extlib mirrors them. The only undefined
point is sin/cos of ±FLT_MAX, where `sfu_ref.py` itself has no value
(its exact emulation overflows); the extlib returns −∞ by the C steps.
Tallied separately as REF-UNDEFINED (4 cases), not a deviation.

Algorithm validation against the high-precision reference (Worker 1,
exhaustive over all finite f32 inputs for rcp/rsqrt/sqrt.approx/log2,
finite-result range for exp2, all of [−π, π] for sin/cos; mpmath):

| Op | Worst measured | D-ISA-12 bound | Verdict |
|---|---|---|---|
| rcp | 1 ULP | 2 ULP | PASS |
| rsqrt | 2 ULP | 2 ULP | PASS |
| sqrt.approx | 2 ULP | 2 ULP | PASS |
| exp2 | 1 ULP | 2 ULP | PASS |
| log2 | 2 ULP | 2 ULP | PASS |
| sin | 1.385e-7 abs | 4.241e-7 abs (2^-21.25) | PASS |
| cos | 1.668e-7 abs | 4.241e-7 abs | PASS |

Getting there took: rcp 3 Newton iterations (2 left ~110 ULP) +
high-side scaling for x ≥ 2^126; rsqrt 4 iterations + high-side
scaling (one 3-ULP case at 0x7F7FFFFE); log2's s division needed an
exact hi+lo split of m+1 with a residual-corrected step (plain fdiv
stuck at 3 ULP at every degree); exp2 thresholds corrected to
x ≥ 128 → +∞ and x ≤ −150 → +0.

SAXPY differential re-run on the rebuilt extlib: PASS (all 8 gid
cases bit-exact, guard clean).

## Regressions (cold cache, both modes)

| Test | LGPU_SIM unset | LGPU_SIM=1 |
|---|---|---|
| Triangle | identical to golden | identical to golden |
| Texquad | identical to golden | identical to golden |
| SAXPY | md5 `9b86fc537969567a8d61a55fa7b00633` (= S4 golden) | same |
| SLM reduction | md5 `62778836f7f40cf0cc601b0327130c1c` (= S4 golden) | same |

In-sim SFU probe (CS workload, 64 directed inputs/op): exp2, log2,
pow-chain 64/64 bit-exact vs `sfu_ref.py`; sin/cos 53/53 in-domain.
Host battery for all seven helpers: 245/245 bit-exact.

## Fork-local pins introduced this milestone (reconciliation owed)

- `setrecon.far` (above, item 7) — exists only in the fork's
  `lgpu_enc.h` and translator.
- FS const-base pin: FS param qwords 36..51 hold constant-buffer
  bases for `load_ubo`. This sits inside the handle area's upper
  range under E-S5-1's paired-handle reading (qwords 4..67); there
  is no live collision because the Mesa implementation allocates one
  qword per tex slot (≤ 32 slots → qwords 4..35), but the two
  contracts should be reconciled in `isa/lgpu_isa.py`.

## Deliverables

Fork commits listed at the top (local on whss5; push from the local
VM is the remaining step). lgpu repo: pins, SFU algorithms doc +
tools, errata, the new golden `tests/goldens/fractal.png` with
provenance, this report, and `docs/Mesa_LGPU_Sim_Phase_Summary.md`.
