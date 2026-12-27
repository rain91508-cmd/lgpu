---
kind: landing
date: 2026-12-14
topic: coopmat-landing
queue-id: none
blocks: []
supersedes: []
---

# Cooperative-matrix translation landing — record (2026-12-14)

Status: COMPLETE.
Local commits only; no pushes.
Code: mesa-lgpu (branch lgpu-sim) commit 4d24b0c —
lp_lgpu_nir.c, lp_lgpu_nir.h, lp_lgpu_interp.c.
Working state, run data and per-case artifacts:
 /Local/chenpeng/coopmat/ (RESUME.md is the live log;
 runs/family2, runs/declining3, runs/regress3, runs/pass3;
 retired-bda.txt, retired-271.txt, excluded-bda-after.txt,
 regress271-after.txt).

## Census (closed 2026-12-13)

- Population: 7,038 declining-set cooperative_matrix cases
  (4,950 executed at baseline + 2,088 defect-8-excluded) and 43
  coop-named cases in the pass set.
- Lavapipe pre-lowers cooperative matrix itself
  (flexible-dims + lvp_nir_lower_cooperative_matrix); the LGPU
  translator receives scalarized NIR — no cmat intrinsics.
  Advertised geometry: subgroup scope only, 8x8x8,
  subgroupSize = CMAT_LEN = 8; tuples f16->f16, f16->f32,
  u8->u32, s8->s32; no saturating accumulation.
- Decline causes measured on representative batches (24 reps):
  load_subgroup_id (universal first blocker), @reduce (1,408
  per muladd shader), read_invocation, 16/8-bit ALU forms, two
  capacity limits in the giant tensor-layout programs
  (LGPU_MAX_DEFS 16,384; setrecon 256 labels), the CS frame
  bound (262,144) vs measured tensor-layout frames up to
  345,040, and load_ssbo_address (dequant).
- Capacity classification: both limits are translator-internal
  host tables (def indices never enter the encoding; the
  setrecon placeholder carries a 13-bit label field, labels
  bounded by 2048). Raising them is in scope; done.
- Defect-13 tensorlayout5d (11 pass-set cases): pinned as the
  Landing-1 defect-11 load-associated full-run instability
  class — translate and Pass deterministically in isolation
  and in chunk context; failed once in the Landing-1 full
  verdict run. Retirement rule set at census: they retire
  only on a Pass in this landing's full pass-set re-run.
  Outcome: all 11 Pass in the family run AND in the full
  pass-set re-run (pass3) — retired. The same instability
  flipped 10 sibling 5d cases Pass -> Fail inside pass3;
  all 10 Pass translated in isolation on the final build
  (see Verification).

## Implementation (mesa-lgpu, lp_lgpu_nir.c / lp_lgpu_nir.h)

No new ISA surface. One interpreter bug fix (round 5,
lp_lgpu_interp.c) — see its section; no interpreter model
or semantics changes.

1. load_subgroup_id: local_invocation_index / 8 from the CS
   TID/WGSIZE CSRs (subgroup = 8 lanes of the 32-lane warp).
2. nir_intrinsic_reduce (xlate_reduce): gallivm emit_reduce
   semantics read from source — identity masking of inactive
   lanes (nir_alu_binop_identity), strict ascending lane-order
   fold, fadd fold starts at -0.0 (identity +0.0), f16 folds
   promote through f32 and round back once, bit_size 1 treated
   as 8-bit unsigned. Two modes (see Bug B): ACTIVEMASK-masked
   fold under genuine NIR divergence; unconditional
   full-cluster fold in convergent code.
3. read_invocation: folded into the shuffle arm (subgroup-
   relative lane select, same as shuffle).
4. 16/8-bit ALU: gate admits bit_size 8/16; f16 arithmetic
   computes at f32 on widened sources and rounds back once
   (extend-compute-truncate is identical to direct half
   rounding for +,-,*,/ by the Figueroa bound; gallivm
   promotes identically); f2f16/i2f16/u2f16/f2i16/f2u16;
   shift-amount width normalization.
5. Capacity: LGPU_MAX_DEFS 16384 -> 131072; setrecon host
   arrays 256 -> 2048.
6. CS frame bound: LP_LGPU_CS_FRAME_MAX 512 KiB (CS shim
   provisions by measured frame; FS keeps 256 KiB fixed
   per-lane bound, VS keeps its own).
7. load_ssbo_address: buffer base VA (cs_ssbo_base, either
   address form; fs_ssbo_base for FS) zero-extended to 64
   bits — gallivm's ptrtoint-of-base semantics.
8. Shuffle index confinement (Bug A) and bcsel bit blend
   (Bug B layer 2): see below.
9. Round 2 (found by the first full family run): the blend
   treatment extended to every select-shaped lowering that
   feeds cross-lane code — reduce's integer min/max fold
   steps and identity select, and the ALU imin/imax/umin/umax
   cases — via one helper (emit_blend_int). Plus two
   completeness items the family exposed: f2i8/f2u8
   conversions, and nir_op_irem as plain SRem.
10. imod correction (round 2): nir_op_imod was lowered as
    plain SRem — a pre-existing translator semantics bug
    (NIR imod is the floored modulus, sign of divisor).
    Now mirrors gallivm's do_int_mod (srem, then add the
    divisor back where the remainder is non-zero and the
    operand signs differ), branchless via emit_blend_int.
11. Giant-block codegen gate (round 3): see below.

## Bug A — shuffle index escape

Lavapipe's lowering emits nir_shuffle(val, lane_id + j),
j in {1,2,4}, unmasked (indices to 11). The translator formed
abs_lane = subgroup_base + sel and the interpreter masks shfl
indices only to the 32-lane warp, so out-of-subgroup ids read
the next subgroup's lane. subgroupShuffle with id >=
SubgroupSize is undefined-value per GLSL, but the lowering's
butterfly requires the wrapped lane. Fix, translator only:
abs_lane = base + (sel & 7); in-range ids bit-identical.
reduce_sum_row Fail -> Pass.

## Bug B — reduce sums corrupted after bcsel chains

The three @reduce representatives failed with wrong sums
while the emitted IR and machine code verified correct.
Isolated with hand-built micro-workloads (coopmat/redtest*):
one reduce is correct; eight sequential fmul+reduce groups
feeding acc = (inv == j) ? r_j : acc fail from group 2.
Root cause is the interpreter's pinned deferred-execution
model for backend-created branches (lp_lgpu_interp.c): a
divergent branch with no armed setrecon defers its
fall-through side to region/program end while the main flow
continues under the taken side's mask.

- Layer 1, mask erosion: group j's ACTIVEMASK read back as
  all-but-{1..j-1}. Fix: the hybrid fold of item 2
  (divergence tracked via nir_divergence_analysis and a
  depth counter in emit_if/emit_loop).
- Layer 2, cross-lane coherence: the main flow's fold
  shfl-reads product registers of lanes deferred by earlier
  bcsels, which never executed that group's fmul (stale
  products); no shfl-based fold can be coherent across a
  deferred branch in straight-line code. Fix: scalar
  nir_op_bcsel is lowered as a branchless bit blend
  ((a & m) | (b & ~m), m = -(cond & 1) over def_comp_bits)
  instead of an LLVM select, which the RISC-V backend turns
  into exactly such a divergent branch. Per-lane identical
  to the select (chosen operand's bits verbatim, NaN
  payloads included); creates no branch.

The interpreter was not changed: its deferred model is
pinned M5 behavior. The translator stops emitting a
construct whose compiled form depends on lockstep
reconvergence the model does not provide in straight-line
regions.

## Round 3 — tensorlayout4d codegen pathology

With rounds 1–2 landed, the six tensorlayout4d type tuples
(buffer.rowmajor) still produced no verdict: the case sat at
its first config indefinitely. Ptrace RIP sampling of the
stuck process (no gdb on the host; perf blocked by
perf_event_paranoid) put the one busy thread inside LLVM —
DAGCombiner::combine, SelectionDAGBuilder::visitSelect,
DAGCombiner::AddToWorklistWithUsers. The Default-level
RISC-V compile of the scalarized shader never finishes
(41+ minutes of CPU); the interpreter was never the problem.

Module census (instructions / blocks / largest block):
tensorlayout4d 194,163 / 2,562 / 123,112 (does not finish);
tensorlayout3d 126,456 / 1,922 / 68,576 (compiles);
tensorlayout2d 150,364 / 3,202 / 54,946 (compiles);
tensorlayout4dclip 397,349 / 6,322 / 41,355 (compiles).
Total size does not predict the pathology; the largest
basic block does (SelectionDAG selects one block at a time).

Fix (codegen(), translator only): census instructions,
blocks and largest block at codegen entry; a module whose
largest block exceeds 100,000 instructions (inside the
measured 68,576–123,112 gap) swaps the existing two-attempt
order to {CodeGenLevelNone (FastISel), CodeGenLevelDefault}.
All other modules keep {Default, None} bit-identically, and
Default remains the second attempt for giant-block modules,
so a shader whose None object is rejected by the object /
setrecon checks still receives exactly the previous Default
treatment; the swap only gives FastISel first chance where
the Default compile may never return. All 16
tensorlayout4d buffer.rowmajor rows (largest blocks
121,061–123,112) then Pass translated, each compiling in
seconds.

## Round 5 — the declining-set guard catches an interpreter bug

The first declining-set re-run on the translator-final build
showed 226 Pass -> Fail regressions against the Landing-1
verdict-of-record: 217 precision_fp16_storage{16b,32b} and
fconvert cases (baseline translator declines, newly
translating under this landing) and 9 multisample
r16g16b16a16_sfloat cases (translated at baseline). One root
cause, read off the add.compute.scalar failure log: every
failing sample is an f16 overflow — the true result exceeds
the f16 range and must be +inf; the sim produced NaN.

The defect is in the interpreter's float->half helper
(lp_lgpu_interp.c, f16_of_f32): any input whose half-biased
exponent reaches 31 took the inf/NaN branch and returned a
NaN pattern whenever the f32 fraction was non-zero. That
branch is correct only for genuine inf/NaN inputs (f32
exponent field 0xFF); finite values >= 65536 must convert
to +-inf. The helper's own comment already claims
"overflow-to-inf included". fcvt.h.s, fcvt.h.{w,wu} and the
f16 arithmetic instructions all funnel through this helper;
it was unreachable before this landing because f16
arithmetic declined in the translator.

Fix: split the branch — exponent field 0xFF keeps the
inf/NaN pattern behavior; finite overflow returns
sign | 0x7C00. This is the landing's one interpreter touch:
a spec-conformance fix to the helper's documented behavior,
not a change to the execution model (the deferred-branch
model, the exchange path and every other interpreter
semantic are untouched). The three probed representatives
(precision add, fconvert i32->f16, multisample random_890)
Pass on the corrected build, and the declining / regress /
pass sets were re-run on it (below).

## Verification

- Micro-workloads redtest{,2,3,3a,3b,3c}: all PASS.
- Representatives rep24: 24/24 Pass translated (declined 0)
  on the final build.
- Family run (7,081 cases = 7,038 declining-set + 43
  pass-set, isolated, final build): 7,081/7,081 Pass,
  declined-sum 0, translated-sum 17,697. Per family:
  khr_r 4,051; khr_a 1,493; khr_b 1,497; khr_c 24;
  op_constant_null and remaining coop-named 16.
- Exclusion retirement, reconciled per-case against the
  family run (retirement requires Pass with declined 0):
  defect-8's 2,088 cooperative_matrix cases retired
  2,088/2,088 (coopmat/retired-bda.txt; the post-landing
  exclusion list coopmat/excluded-bda-after.txt is empty);
  defect-13's 11 tensorlayout5d cases retired 11/11 in the
  full family run (coopmat/retired-271.txt; the remaining
  260 regress271 cases are non-coop and untouched,
  coopmat/regress271-after.txt).
- Full re-runs on the final build (lib md5 18f16c0b...)
  vs the Landing-1 verdict-of-record (post10-declining,
  post9-regress6407, post10-pass), cmp via
  coopmat/cmp2.py:
  - declining (143,939): 143,938 Pass + 1 Crash, against
    143,939 Pass at Landing 1. Declines 22,618 cases /
    31,300 events -> 15,849 / 18,673. The 6,769 un-declined
    cases decompose exactly: 4,950 cooperative_matrix +
    1,819 other 16-bit beneficiaries of items 4/9/10. The
    single Crash is the khr_a spacetodepth uint8
    shader_object_binary case dying in its isolated re-run
    under full-run load (the Landing-1 defect-11
    instability class); it Passes translated in the family
    run and in an isolated re-probe on the same build.
    An earlier declining run on the pre-round-5 build
    showed 226 Pass -> Fail regressions, all traced to the
    f16_of_f32 overflow defect (round 5); on the corrected
    build none remain.
  - regress6407 (6,407): 6,407/6,407 Pass, declines 0,
    no changes.
  - pass (670,959): 670,689 Pass / 10 Fail / 260 Crash
    against Landing 1's 670,688 / 11 / 260; declines
    identical at 208 cases / 214 events. Every verdict
    delta sits inside the tensorlayout5d{,clip} family —
    the defect-13 instability class: 11 Fail -> Pass
    (including all 11 defect-13 cases, which therefore
    retire on the full pass-set re-run as well) and 10
    Pass -> Fail, all 10 of which Pass translated in the
    family run and again in an isolated re-probe of
    exactly those 10 on the final build. The 260 Crash
    are the non-coop regress271 remainder, bit-identical.
    Outside the 5d family: zero verdict changes in
    670,959 cases.
  - Executed-set decline totals: 22,826 cases / 31,514
    events (Landing 1) -> 16,057 / 18,887: -6,769 cases,
    -12,627 events, with the defect-8 ledger retired in
    full on top (its 2,088 cases were excluded, not
    executed, at Landing 1).
- Demo gates: all six byte-exact (triangle c04b34ff...,
  texquad 0904bd97..., fractal e05bda4d..., SAXPY
  9b86fc53..., reduce 62778836..., rtquery dd9cc4b6...).
- Block chain run_m5.sh from cold (stale run dirs moved
  aside): ALL M2/M3/M4/M5 GATE RUNS PASSED, including the
  M5 rtquery pixel-exact gate; re-run from cold on the
  final (round-5) build with the same result.

## Judgment calls

1. Shuffle index confinement (Bug A): translator-side
   masking of a subgroup-relative index; behavior unchanged
   for every previously translating shader.
2. CS frame raise: host-side provisioning policy (the CS
   shim provisions by measured frame); the frame size never
   enters the ISA.
3. Hybrid reduce fold: convergent case (the family case)
   folds the full cluster, matching gallivm's lockstep
   exec-mask semantics; the divergent case keeps the
   ACTIVEMASK-masked fold.
4. bcsel bit blend: suite-wide codegen change with
   per-lane-identical semantics; guarded by the full-set
   DIVERGED-0 re-runs and the byte-exact demo gates.
5. f16 extend-compute-truncate for 16-bit float ALU
   (item 4): identical results to direct half arithmetic
   by the Figueroa bound; matches gallivm's promotion.
6. imod floored-modulus correction (item 10): a
   pre-existing semantics bug, not coop-specific; any
   shader using imod with a negative operand was
   mistranslated before this landing. Fixed at source per
   gallivm; the full-set re-runs are its guard.
7. Giant-block attempt-order swap (item 11): a
   codegen-policy change scoped to modules whose largest
   block exceeds 100,000 instructions; FastISel and
   SelectionDAG are both LLVM codegen of the same IR, and
   the accepted object still passes every existing check
   (relocations, setrecon fixup) before use.
8. The interpreter f16_of_f32 fix (round 5) crosses the
   landing's translator-only line in letter. It is kept
   because the alternative — leaving 226 cases as new
   divergences created by un-declining them — violates
   this landing's DIVERGED-0 gate, and the fix restores
   the helper's own documented behavior rather than
   changing any model semantic. Flagged here and in the
   landing report for review.

## Addendum (2026-12-14): f16_of_f32 two-copies port

Judgment call 8's interpreter fix landed in the fork copy
only (mesa-lgpu 4d24b0c). Under the two-copies rule it is
now ported to the lgpu block-model copy,
blocks/sh/lp_lgpu_interp.c:

- Pre-port verification: the lgpu copy's f16_of_f32 helper
  (comment + body) was byte-identical to the fork's pre-fix
  snapshot (coopmat/snap/lp_lgpu_interp.c.orig) -- the same
  defect, with no seam differences inside the helper. The
  lgpu file was snapshotted before editing
  (coopmat/snap/lp_lgpu_interp_lgpu.c.orig).
- Port: the identical branch split -- genuine inf/NaN is
  gated on the f32 exponent field == 0xFF; finite overflow
  returns sign | 0x7C00. Post-port, the helper is
  byte-identical to the fork's fixed version, and the
  full-file diff against the snapshot is exactly the
  3-line change (one guard line replaced, two lines added).
- Directed probe (coopmat/port/f16_probe.py: the
  m3_sfu_diff.py VS_DISPATCH2 pattern driving the real
  lgpu_sh binary with an fcvt.h.s bundle): 11/11 cases
  correct. Finite overflow inputs (70000, -70000, 123456)
  now yield +-inf (0x7C00/0xFC00) where the pre-fix helper
  produced NaN patterns (0x7E45/0xFE45/0x7F89); genuine
  inf/NaN behavior is unchanged (qNaN -> 0x7E09, +-inf ->
  +-inf); controls exact (65504 -> 0x7BFF, 1.5 -> 0x3E00,
  +-0 -> +-0).
- Block chain: run_m5.sh from cold (stale m4-runs/m5-runs
  moved aside) -- ALL M0-M5 GATE RUNS PASSED, exit 0,
  including the M5 rtquery pixel-exact gate (md5
  dd9cc4b6..., 0/480,000 mismatched pixels).
