---
kind: landing
date: 2026-12-25
topic: denormal-ftz
queue-id: none
blocks: []
supersedes: []
---

# FP32 denormal flush in interpreter OP-FP — LANDED 2026-12-25

Ruling (user, 2026-12-25): FP32 FTZ in interpreter OP-FP, option
(i) of the 453-case robustness denormal deferral in
admit-mechanism-2026-12-25.md. Native lavapipe executes FTZ+DAZ;
the interpreter cleared both and computed strict IEEE, so the
unroll vec2/vec4 fabs-sums-compared-to-0 form diverged on
denormal buffer data. lavapipe reports denorm neither
flush-required nor preserve-required for FP32
(shaderDenormFlushToZeroFloat32 = false,
shaderDenormPreserveFloat32 = false): this is a semantics choice
matching the reference arm and hardware GPUs, not a spec repair.
No env-var gate. No CI dispatched (push-on-commit rule).

## Change (mesa b7cd13e)

`ftz_s()` in both interpreter copies (fork
src/gallium/drivers/llvmpipe/lp_lgpu_interp.c and lgpu
blocks/sh/lp_lgpu_interp.c; OP-FP region and helper region
verified textually identical after the edit, two-copies rule G5):
a denormal FP32 value reads/writes as signed zero. Applied
explicitly at each .s op site, not through host MXCSR — warp
slices still clear FTZ+DAZ so the only flushing is this explicit
contract one and the strict paths stay strict.

Op set flushed (DAZ inputs, FTZ result unless noted):
- fadd.s / fsub.s / fmul.s / fdiv.s / fsqrt.s
- fmadd family .s (fmadd/fnmsub/fnmadd/fnmsub): all three inputs
  DAZ, final result FTZ; the intermediate product is not flushed
  (single rounding, as native FMA under FTZ)
- fmin.s / fmax.s: inputs DAZ (result is an input or canonical
  NaN, so already flushed; wrapped anyway)
- feq.s / flt.s / fle.s: inputs DAZ (native comiss/ucomiss under
  DAZ treats denormals as zero)
- fcvt.s.d: FTZ result (native cvtsd2ss); the f64 input is not
  flushed — FP32 only
- fcvt.d.s: DAZ input (native cvtss2sd under DAZ)
- fcvt.h.s: DAZ input (no observable difference — an FP32
  denormal is far below the smallest half denormal and converts
  to signed zero either way; included so the FP32-source
  conversion set is uniform)
- fcvt.{w,wu}.s: DAZ input (observable only under ceil/floor
  rounding of a denormal: native roundss under FTZ+DAZ yields 0)

Not flushed, deliberately:
- SFU helpers (rcp/rsqrt/sqrt-approx/exp2/log2/sin/cos): the
  D-ISA-12 contract algorithms depend on strict denormals
  (prescaling, denormal-result two-step scaling) and are
  unchanged; sqrt-approx is SFU, not OP-FP fsqrt.s
- f64 and f16 arithmetic (FP32 only per ruling; f16 computed in
  f32 internally, where half denormals are normal f32 values and
  subnormal half results are preserved by box_f16 — no FP16/FP64
  denormal shape appeared in the directed population)
- fsgnj.s: a bit op, as native andps/orps; fabs of a denormal
  stays denormal until an arithmetic op flushes it (the directed
  shape relies on exactly this)
- fclass.s: classifies the actual bits
- fcvt.s.h / fcvt.s.{w,wu}: results can never be FP32 denormals
  (half denormal is a normal f32; smallest nonzero integer
  conversion is 1), so flushing would be a no-op
- interp/tex/other custom ops: outside OP-FP scope

Spike is unchanged (scope was the interpreter OP-FP path); its
RISC-V FP remains strict, named here so the divergence of
contract is on record rather than silent.

## Block-checker consequence

The M5 async checker programs moved the trace hit_word
(0x101, an integer word) into the color register with
fadd_s(x, hit_word, 0.0). As float bits 0x101 is a denormal, so
under the new contract the move flushed it to 0 and the P2 check
failed deterministically (baseline without the change passed,
isolating the cause). The move is now addi in
blocks/checker/m5_async_diff.py (both query programs) — an
integer move for an integer word; fadd is no longer a
bit-preserving move for denormal-pattern words, which is the
contract working as ruled, not a defect.

## Verification (local, final binary; no CI)

- Directed 453 (the exact Fail set of robust-fix
  directed-vert-final): 453/453 Pass EXECUTED, declined 0,
  translated events 463. The deferred diverged shape is retired.
- Mechanism sample 11,192 vs recon-fix sample1 (pre-change
  binary 4142225): Pass 6,972 -> 6,985, Fail 13 -> 0,
  NotSupported 4,207 unchanged, declined 0; transitions
  Pass->Pass 6,972, Fail->Pass 13 (all 13 the denormal shape),
  deterministic Pass->Fail 0.
- Tranche-1 sample 6,980 vs small-families final-tranche-merged
  (binary 922ab36, pre-mechanism — the named baseline; a fresh
  pre-change baseline run was abandoned under host load):
  Pass 4,228 -> 4,235, Crash 8 -> 0, Fail 3 -> 4,
  NotSupported 2,741 unchanged, declined 72 cases both.
  Transitions: Pass->Pass 4,227, Crash->Pass 8 (mechanism
  landings / chunk context since the baseline), Fail->Fail 3,
  one Pass->Fail (descriptor_heap combined_image_samplers
  heap_with_push_index indexed_combined) reprobed isolated
  3/3 Pass — the known heap chunk-context flake.
  Deterministic Pass->Fail 0. The last 100 cases (descriptor_
  indexing + memory_model chunks that timed out under load)
  were recovered in 10 parallel shards and merged.
- Established sample 5,823 vs recon-fix established1:
  5,823/5,823 Pass, declined 0, transitions all Pass->Pass.
  No established case depended on strict-IEEE denormals.
- Regress 6,407 vs recon-fix regress1: 6,407/6,407 Pass,
  declined 0, changed 0.
- Goldens x6, two rounds, byte-exact against the standing
  hashes (triangle c04b34ff, texquad 0904bd97, Mandelbulb
  e05bda4d, SAXPY 9b86fc53, reduce 62778836, rtquery dd9cc4b6).
  No re-base.
- Block chain solo cold: make -B all, then run_m5.sh. First
  chain failed M5 P2 (hit_word move, above); after the checker
  fix the full chain re-ran green: ALL M2/M3/M4/M5 GATE RUNS
  PASSED, M5 ASYNC DIRECTED PASS.

Deferred to the CI recount on the user's word: full-set
headlines and baseline re-derivation, as before.

## Recount consequence

Robustness diverged 453 -> 0; the mechanism tranche's admitted
estimate is now PASS-ON ~151,275, FALLBACK ~0, DIVERGED ~0.
Revised expected recount headlines, against the mechanism
record's ~1,266,421 / ~2,373 / ~4,681: PASS-ON-LGPU
~1,266,874, fallback ~2,373, diverged ~4,228.
