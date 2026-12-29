---
kind: record
date: 2026-12-04
topic: softfp-adoption
queue-id: Q12
blocks: []
supersedes: []
---

# LGPU Soft-FP Adoption — Berkeley SoftFloat in the fixed-function blocks

Record of the 2026-12-04 landing (user-ruled): the fixed-function
blocks no longer execute native host floating-point. Every binary32
operation in GEOM, GEOM2, TEX (shell + calculating sampler), RT
(traveller), and BE/BE2 is computed by Berkeley SoftFloat through
the seam in `blocks/common/lgpu_sfp.h`. SH (a processor — its
interpreter keeps native FP), the firmware, host SW, submission,
checkers, and harnesses are out of scope by the ruling and are
unchanged.

## What was adopted

- **Berkeley SoftFloat, Release 3e** (John Hauser), used
  **unmodified** as a pinned third-party checkout — never vendored
  into this repo, per the external-projects policy:
  - upstream: https://github.com/ucb-bar/berkeley-softfloat-3.git
  - pin: `afdc157e71f0d97508301ac0965defead49c679b`
  - checkout: `/Local/chenpeng/berkeley-softfloat-3`
  - manifest: `third_party/PINS.yaml` (name `berkeley-softfloat-3`);
    `tools/fetch_deps.py` reproduces the checkout unchanged.
- **Subset built** (27 sources, `blocks/Makefile` →
  `build/liblgpu_softfloat.a`): the f32 entry points the censused
  op set needs — `f32_add/sub/mul/div/mulAdd/eq/le/lt`,
  `f32_roundToInt`, `f32_to_i32_r_minMag`, `i32_to_f32`,
  `ui32_to_f32` — plus their internal dependency closure
  (`s_addMagsF32`, `s_subMagsF32`, `s_mulAddF32`,
  `s_roundPackToF32`, `s_normRoundPackToF32`,
  `s_normSubnormalF32Sig`, `s_propagateNaNF32UI`,
  `s_approxRecip32_1`, `s_approxRecip_1Ks`, `s_roundToI32`,
  `s_shiftRightJam32/64`, `s_shortShiftRightJam64`,
  `softfloat_state`, `softfloat_raiseFlags`). Only the converted
  blocks link the archive (GEOM, GEOM2, BE, BE2, RT, and TEX via
  `tex/build_tex.py`); SH/firmware/host builds do not.
- **Platform configuration**: SoftFloat's own host build settings
  (`build/Linux-x86_64-GCC` headers, `-DSOFTFLOAT_FAST_INT64`),
  with the **8086 specialization** (generic C) rather than the
  x86_64-GCC default 8086-SSE — so the library itself, like the
  blocks, contains no host FP instructions. Source resolution in
  the Makefile takes the specialization directory first, matching
  the validated build.
- **The seam** (`blocks/common/lgpu_sfp.h`): static-inline helpers
  on raw `uint32_t` bit patterns. Float values stay data (format
  fields, bus records); every arithmetic op, comparison, and
  conversion routes through the seam. Mapping discipline:
  `fmaf` → `f32_mulAdd` (never mul+add); `/` → `f32_div`;
  comparisons → `f32_eq/le/lt` (`!=` is `!eq`, `>=`/`>` the
  negated/swapped forms — result booleans only, exception flags
  unread by design); `rintf`/`lrintf` → `f32_roundToInt`
  nearest-even; C casts → `f32_to_i32_r_minMag` (truncation);
  `isnan`/`isinf`/`isfinite`/`fabsf`/negation are bit operations;
  `fminf`/`fmaxf` have no SoftFloat entry point and are composed
  in the seam from `f32_lt` + classification with C Annex F
  semantics (NaN operand yields the other operand; −0 orders
  below +0). Each block process pins
  `softfloat_roundingMode = softfloat_round_near_even` at startup
  via `lgpu_sfp_init()` (it is SoftFloat's default; the pin makes
  it explicit). Every source expression's operation order is
  preserved op-by-op — the blocks build with `-ffp-contract=off`,
  and no expression was re-associated or fused across a source
  operator (the only fused form is where the source itself wrote
  `fmaf`).

## Exactness position

The core is **IEEE-exact binary32**: correctly rounded results,
subnormals included, for the whole censused op set. The
conversion is therefore result-neutral — it changes the
provenance of the arithmetic, never its values. **This exactness
is the model's position for now (user's caveat, 2026-12-04): a
real hardware implementation stage may later trim the core for
area; exactness is not a permanent architectural commitment.**

One semantic corner, recorded: NaN *payload* propagation in
arithmetic results follows SoftFloat's rules, which can differ
from x86 SSE payload selection (IEEE 754 makes payload
propagation a "should", not a "shall"). All gated paths consume
NaNs only through classification, guards, and comparisons, which
are payload-insensitive; the gate figures below are unchanged.

## Verification

- **Library differential** (scratch testbench, pre-conversion):
  the built subset vs native SSE/FMA over edge vectors (zeros,
  subnormals, infinities, NaNs, rounding ties) + 2M random bit
  patterns per op — **10,004,776 checks, 0 mismatches** across
  add/sub/mul/div/mulAdd, all comparisons, the three
  roundToInt modes used, and the int conversions.
- **No native FP remains in scope**: each converted TU compiled
  standalone and disassembled — **zero FP arithmetic instructions**
  (no `addss/subss/mulss/divss/sqrtss/ucomiss/roundss/cvt*ss*`,
  no `minss/maxss`, no x87) in `lgpu_geom`, `lgpu_geom2`,
  `lgpu_be`, `lgpu_be2`, `lgpu_tex`, `lgpu_tex_sample`,
  `lgpu_trav`; the only SSE instructions present are `movss`
  (data movement: float field loads/stores and ABI argument
  passing). The 27 SoftFloat objects scan identically clean.
  Grep-level: no float-typed arithmetic expressions, `(float)`
  casts, or libm FP calls remain in the converted sources
  (mentions survive only in comments describing the reference
  algorithms). `-DLGPU_NO_LOG` builds of the converted TUs stay
  clean (`nm -u`: no `fprintf`/`perror`/`getenv`).
- **Gate**: every stage of the full `run_m5.sh` chain passes
  with the converted binaries and unchanged figures — M5
  rtquery pixel-exact, M5 async, M5 ray checker 14/14, SAXPY
  and reduction bit-exact, mixed D3 exact, DMA COPY_PITCH,
  the Spike CS differential, and the whole M3 suite (Mandelbulb
  contract golden, texquad traffic 18,765 with TEX checker
  40/40, depthtri, M2/M1/M0). A single-invocation chain PASS
  (342 check-ok) could not be recorded in the landing session:
  the chain's two M4 compute stages kept losing the
  pre-existing migration race described below under sustained
  multi-tenant box load (load 2–5 throughout), although each
  stage passed individually with these binaries — see the
  flake section. The RT block is measurably slower under
  soft-FP, as expected — traversal is the densest FP consumer
  in the model; the M5 stage wall time stayed in its usual
  range in the gate attempts.

## Known flake (not this landing)

The M4 SAXPY and mixed stages' input migration races FE4's
staging refill by design (`lgpu_mem4.c`: migrate1 posts
asynchronously, "FE4 may then refill the staging area with
stream 2") — the DMA can copy post-refill bytes into CS_IN,
failing the saxpy/reduction golden compares with intact
counters and an exact graphics frame. The window is a
photo-finish (measured: the 4 MiB bus copy takes 0.6–3.3 ms;
FE4's refill lands ~1–2 ms after the post), decided by
scheduling jitter. During this landing's gate runs the failure
was proven to sit in the copied data, not in any block's
arithmetic: the failing runs' CS_IN holds pattern stream 1 up
to a tear point (observed at element 0 and at ~104,512 of
1,048,576 in two runs) and stream 2 after it. The same failure
occurs on the pre-conversion binaries (1 of 3 mixed samples;
the SAXPY-stage data path — FE4, MEM4, DMA, SH — contains no
converted code, and the converted blocks are idle in unchanged
wait loops during it), and the converted binaries pass both
stages standalone. It is recorded here so a future red chain
at these two compares is not misread as an FP regression; the
fix, if wanted, belongs to the harness's migration protocol
(e.g. migrate1 waiting for job completion before the refill),
not to the blocks.
