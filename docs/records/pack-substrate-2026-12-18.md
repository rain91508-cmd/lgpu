---
kind: landing
date: 2026-12-18
topic: pack-substrate
queue-id: none
blocks: []
supersedes: []
---

# Pack substrate — plain-store conversion rules (run record)

Item: the plain-store pack substrate difference named as the
separable leftover of gates B-EPI + B-OCC (record
gates-epiocc-2026-12-18.md, judgment call 1), landed on top of
B-EPI + B-OCC (mesa-lgpu e36fb4f / lgpu 49b8a35). User ruling
2026-12-18: fix the pack substrate, then push + recount (the
push and the recount are dispatched separately, after this
landing).

## The defect

For stores to a class of color formats, the sim's
`lp_lgpu_pack_rgba` (which fell back to `util_format_pack_rgba`)
converts the shader's float output with a different rule than
the native JIT store. The native store converts float ->
blend type with `lp_build_conv` (lp_bld_conv.c) and blend ->
memory type with `convert_from_blend_type` (lp_state_fs.c);
the util pack applies the exact per-channel rule
(`util_iround(CLAMP(x, 0, 1) * (2^w - 1))` and its siblings).
B-EPI's isolation probes had already shown both epilogues
self-consistent ((ONE,ZERO) bit-exact, (ZERO,ONE) equal to each
arm's own draw-1 pack model 4096/4096): the conversion rules
themselves differ, value-dependently — the B-RT directed format
sweep passed 44/44 on its spot values, so only dense sweeps
reach the difference.

## The differing rules, stated exactly

Pinned by a candidate-rule fitter against native-arm dumps
over 1,572,864 values per format (see the census): one
candidate scores 0 mismatches in every mode for each class.

- **Arithmetic UNORM formats** (channel widths differ from
  the blend width: A2B10G10R10_UNORM_PACK32,
  A2R10G10B10_UNORM_PACK32, R5G6B5_UNORM_PACK16). Native, per
  channel: clamp to [0,1] by the ordered-compare select of
  lp_build_max/min (NaN lands on 0 — the libm fminf/fmaxf pair
  is NOT this clamp: it turns sNaN into 1.0);
  `lp_build_clamped_float_to_unsigned_norm` at the BLEND
  width B (16 for the 10-bit formats, 8 for R5G6B5) — the
  bias trick `bits(x * (float)((2^B - 1)/2^B) + (float)2^(23-B))
  & (2^B - 1)`, multiply and add uncontracted; then
  `scale_bits` B -> w (the plain `>> delta` branch for the
  10/6/5-bit channels, the accurate branch for the 2-bit
  alpha). Util instead rounds at the channel width directly:
  e.g. R5G6B5 red for x = 6/255 is 1 under util, 0 natively.
  FMA-contracted bias variants lose by 1–8 values per
  262,144; the SSE2-at-8 variant loses the +inf/huge/sNaN
  class (320 values in the edge mode).
- **8-bit SNORM formats** (R8_SNORM, R8G8_SNORM,
  R8G8B8A8_SNORM). Native takes the lp_build_conv width-8
  special case: `lp_build_min` against +1 only (no lower
  clamp; NaN propagates through it — the source comment in
  lp_bld_conv.c itself notes NaNs land on -128), scale by
  127, lp_build_iround (cvtps2dq: round-to-nearest-even,
  invalid -> INT32_MIN), saturating pack to int8. So NaN ->
  -128, -inf -> -128, and x < -1 saturates to -128, where
  the util pack clamps to -127 first. (The 16-bit SNORM
  formats take the generic path and match util everywhere,
  NaN -> -32767 on both arms.)
- **sRGB 8-bit formats** (R8G8B8A8_SRGB in the census).
  The sim's manual class (transcribed in B-RT) clamped with
  the fminf/fmaxf pair, which maps NaN to 1.0 -> 255; the
  native `lp_build_clamp_zero_one_nanzero` maps NaN to 0
  (RGB and alpha alike, lp_bld_format_srgb.c:348). Only the
  three NaN bit patterns differ: 3 patterns x 64 pixels x 4
  components = 768 values.

Note on the width-8 UNORM formats: the special case's
unsigned arm discards its min_ext result in-tree
(`tmp[j] = src[j]`), which would give +inf -> 0; the census
shows the plain store giving +inf -> 255, i.e. the generic
clamped bias-trick result, identical to the util pack on
every sampled value. They are untouched.

## The per-format census (before the fix)

Dense sweep harness (pack-substrate/directed): one plain
store draw per format, shader-generated values, 512x512,
six value modes (dyadic grid, random [0,1), extended
[-2,2) with x64 boosts, random dyadic, a 64-entry edge table
incl. +/-inf, three NaN patterns, denormals, +/-2, +/-100,
~1e30, FLT_MAX, rotated per channel over the first 4096
pixels, full-precision [-1,1)); control formats
(R32G32B32A32_SFLOAT/UINT/SINT) prove the shader produces
bit-identical inputs on both arms. 47 formats: the RTZS
phase-0 census 44 + NONE, plus three class siblings
(R5G6B5_UNORM_PACK16 — named in the ruling but not itself in
the 44; A2R10G10B10_UNORM_PACK32 and
A2R10G10B10_UINT_PACK32, the channel-order siblings of the
named A2B10G10R10 pair).

Mismatching channel values, native vs sim, of
1,572,864 texels per format (6,291,456 channel values for
4-channel formats):

| format | mismatches |
|---|---|
| a2b10g10r10_unorm | 911,987 (10-bit channels ~304k each, alpha 79) |
| r10g10b10a2_unorm | 911,987 (same multiset) |
| r5g6b5_unorm | 755,915 (R 262,748 / G 230,370 / B 262,797) |
| r8g8b8a8_snorm | 279,368 (~69,933 per channel) |
| r8g8_snorm | 139,940 |
| r8_snorm | 69,933 |
| r8g8b8a8_srgb | 768 (NaN patterns only) |
| all other 40 formats | 0 |

Zero includes every uniform-width UNORM (8/16-bit), all
16-bit SNORM, all UINT/SINT (incl. the A2B10G10R10_UINT
siblings), all float/half formats, and
B10G11R11_UFLOAT_PACK32 (gate-refused on the sim as the
non-PLAIN cbuf_format holdout; it falls back, so its sweep
trivially matches — verified still refused via LGPU_ACCT).

## The fix (mesa-lgpu, lp_lgpu_fs.c only, +123/-2)

In the shared pack path, so the plain store and the
epilogue's pack_rgba store both inherit it:

- `lp_lgpu_pack_rgba` gains a manual dispatch for the two
  integer classes, keyed on format properties (first
  non-void channel normalized + the arithmetic-format test
  + blend width), never on format names: arithmetic UNORM
  (blend width <= 16) converts per channel as
  `lp_lgpu_scale_bits(B, w, lp_lgpu_pack_bias_norm(
  lp_lgpu_pack_clamp01(v), B))` — new helpers transcribing
  the ordered-compare clamp and
  lp_build_clamped_float_to_unsigned_norm's
  dst_width <= mantissa branch op for op, reusing the
  existing lp_lgpu_scale_bits transcription; 8-bit SNORM
  converts per channel with `lp_lgpu_pack_snorm8`, a
  transcription of the special case above.
- The sRGB manual class's clamp (in
  `lp_lgpu_linear_to_srgb` and in the alpha expression)
  takes the clamp_zero_one_nanzero form (isnan -> 0), the
  same form the epilogue's sRGB source clamp already used.
- Every other format keeps `util_format_pack_rgba`
  unchanged — the census shows their sweeps already match,
  and they were not touched.

The construction is general (any arithmetic UNORM format —
e.g. a 4-bit-channel format would take the same path
through scale_bits' dst==4 branch — and any 8-bit SNORM
format), so the class is closed, not the two named
instances. No such further formats occur in the population.

## Verification

- Dense sweep re-run post-fix (same harness, same sizes):
  all 47 formats bit-exact on both arms, controls
  arm-identical. The class is closed at 1,572,864
  texels/format.
- epiocc directed set re-run: every regenerated dump
  bit-exact; the two B-EPI residuals — blend20
  (A2B10G10R10, SRC_ALPHA/INV_SRC_ALPHA) and blend21
  (R5G6B5, SRC_ALPHA/INV_SRC_ALPHA) — now match through
  the epilogue, as do the isolation entries blend34–37
  ((ONE,ZERO)/(ZERO,ONE) for both formats); occlusion
  counts MATCH. The run log's only two MISMATCH lines are
  the stale B-EPI probe files iso35.bin/iso37.bin (saved
  copies of blend35/blend37 from 2026-12-18, not
  regenerated by run.sh): today's native blend35/blend37
  are byte-identical to the stale native copies, and the
  sim now matches native — the sim output moved, the
  native output did not.
- Family differential over the local declining universe
  (succgates/universe.txt, 146,027 cases): packLand vs
  the epiLand baseline. Decline accounting identical
  (xlate 14,871 cases / 61,209 events in both runs;
  variant_cbuf_format 4/4 in both). Verdict transitions:
  Pass->Pass 145,977; Fail->Fail 10; Fail->Pass 24;
  Pass->Fail 16. All 40 changed cases are in the
  documented MS instability families (multisample
  sample_id / sample_mask / sample_position /
  min_sample_shading / multiple_interpolation at 4/8
  samples, and sample_rate_a2c.dynamic_a2c); no other
  case moved, and the 4 fragcoord_msaa cases did not
  move. Classification by re-run of all 40 on the
  identical fixed build (packReprobe): the 16 Pass->Fail
  cases all pass again (16/16 flip on an unchanged
  build — instability, not regression), and the 24
  Fail->Pass cases pass again, the same families moving
  in the other direction. No changed case involves a
  pack-census format. Executed DIVERGED 0 outside the
  standing ledger + the MS instability families + the
  4 fragcoord cases. (The packLand run was resumed once
  at 6,750 cases with --jobs raised 4 -> 12 after the
  shared box's load starved the default; the run
  summary records resumed_existing 6,750 and
  no_verdict 0/0.)
- Regress (set-regress6407.txt): 6,407/6,407 Pass, 0
  verdict diffs vs the epiReg baseline.
- Six demo goldens byte-exact, two rounds (triangle
  c04b34ff, texquad 0904bd97, Mandelbulb e05bda4d @800x600,
  SAXPY 9b86fc53, reduce 62778836, rtquery dd9cc4b6).
- Block chain run_m5.sh SOLO from cold: ALL GREEN
  (M0/M2/M3/M4/M5 gates all passed, rc=0).

## Judgment calls

1. The sRGB NaN clamp difference (768 values) was not
   named in the ruling — the named defect was the
   arithmetic-format pack — but it is the same substrate
   (lp_lgpu_pack_rgba's conversion rules vs the native
   store), the census this item was ordered to run found
   it, and the fix is the native clamp's own form. It is
   landed as part of this item and recorded here rather
   than left as a fourth separable leftover.
2. The 8-bit SNORM class likewise came out of the ordered
   census, not the ruling's two named formats; same
   disposition as (1). Its rule is a distinct gallivm
   construction (the width-8 special case), not the
   arithmetic-format composition, so it is transcribed
   separately.
3. Formats whose dense sweeps already matched were left
   on the util pack, per the item's scope — including the
   uniform-width UNORM formats, whose native generic-path
   conversion the census shows agreeing with util on every
   sampled value (6,291,456 channel values per format,
   edge modes included). The fix therefore changes no
   format the census cleared.
4. No arithmetic SNORM or >16-bit-blend arithmetic UNORM
   format exists in the VK format list or the population;
   the manual dispatch covers arithmetic UNORM at blend
   width <= 16 and uniform 8-bit SNORM, and anything
   outside those shapes keeps the util pack (status quo),
   rather than transcribing gallivm branches no format
   can reach.

## Commits

mesa-lgpu lgpu-sim: lp_lgpu_fs.c only (this record's fix).
lgpu master: this record. Local commits only; pushes and
the CI recount are dispatched separately by the parent.
