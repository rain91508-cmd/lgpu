---
kind: landing
date: 2026-12-18
topic: gates-epiocc
queue-id: none
blocks: []
supersedes: []
---

# Gates B-EPI + B-OCC — run record

Item: the output-epilogue variant dimensions (colormask,
blend_enable, blend_logicop, blend_alpha_to_coverage) plus the
occlusion rider, landed as one item on top of B-RT+B-ZS
(mesa-lgpu 88c4990 / lgpu 5a7b79e).

## The widened envelope, exactly

lp_lgpu_fs_variant_reasons() no longer refuses:
- key->blend.rt[*].colormask != PIPE_MASK_RGBA (was rt[0] only in
  the gate; execution is per output through each output's own
  pipe_rt_blend_state — the population always carries
  independent_blend_enable with per-RT state, and the commit
  applies each bound output's own state);
- key->blend.rt[*].blend_enable (same per-output note);
- key->blend.logicop_enable;
- key->blend.alpha_to_coverage (incl. alpha_to_coverage_dither);
- key->occlusion_count.
Bits (1<<7), (1<<8), (1<<9), (1<<10), (1<<11) retired with
comments, in the style of the earlier (1<<4) retirement. The
acct kinds variant_colormask / variant_blend_enable /
variant_blend_logicop / variant_blend_alpha_to_coverage /
variant_occlusion are gone from the kinds table.

Still refused after this item: variant_cbuf_format's non-PLAIN
holdout class (B10G11R11_UFLOAT_PACK32 — the non-PLAIN packing
class, unchanged), variant_alpha (key->alpha.enabled — the alpha
test was not in this item's scope), variant_min_samples'
strictly-between remainder (unreachable from lvp), and every
non-variant kind (xlate etc.), unchanged.

## What was built (mesa-lgpu, lp_lgpu_fs.c)

- Prepare stashes the variant key's pipe_blend_state and
  occlusion_count in thread-locals.
- A scalar transcription of the native AOS blend epilogue
  (lp_build_blend_aos and its callers in generate_unswizzled_blend):
  per-output descriptors resolved once per launch (blend type
  from lp_blend_type_from_format_desc; the local channel swizzle
  with the dst_channels==3 fixups and the arithmetic pad_inline
  rule; alpha_swizzle derived as blend_aos derives it — the
  channel carrying W when the format carries alpha, else NONE;
  the blend constant converted once per output).
- The commit runs, for outputs whose state is non-trivial
  (logicop on, blend on, or a non-full colormask), a destination
  read-modify-write per (output, sample, lane): dst texel decoded
  in the attachment's arithmetic space (arith formats: per-channel
  extraction + scale_bits; sRGB: the lp_build_unpack_rgba_soa
  decode with the polynomial srgb_to_linear; floats: raw/half
  bit-exact), the transcribed factor machinery
  (lp_build_blend_factor's AAAA broadcast + alpha splice,
  lp_build_blend's complementary-lerp / float shortcuts / snorm
  wide path, lp_build_mul_norm transcribed literally including
  the updated-a comparison), logic ops at element width, the
  colormask select, and the store (arith: scale_bits back +
  unsigned clamp, direct texel insert; everything else through
  the existing lp_lgpu_pack_rgba classes).
- Alpha-to-coverage: survival computed per (lane, sample) from
  the raw shader alpha of output 0, the native dither applied
  first (threshold table {0.125, 0.625, 0.875, 0.375} over the
  2x2 pixel quad, divided by coverage_samples), tier-1 step*s
  test, tier-2 step * bitcast_float(sample_index) test
  transcribed literally, plain 0.5/0.0 test at one sample; the
  survival mask is ANDed into the final masks the late depth
  test and the stores consume, as native folds it into its mask.
- Occlusion: thread_data->vis_counter mirrored at the native
  placements — (a) genuine-early (EARLY_TEST without INFERRED):
  after the early-Z block, sum of the post-early-test per-sample
  mask popcounts; (b) every other placement: after the body and
  the late depth test, tier 1 summing the final per-sample
  masks, tier 2 counting the current iteration's final mask
  inside the sample loop, plain counting the pixel mask;
  discarded lanes excluded through the warp kill mask.

## Directed evidence (gates-epiocc/directed/, epi_check)

141 dumped images + 10 occlusion counts, native arm vs sim arm:
- Blend matrix: 34 table entries (equations x factor pairs incl.
  constant color/alpha, saturate, separate alpha func/factors,
  snorm inverse + split shapes, MS, 13 formats) + 4 edge-value
  probes (+inf / 2.0 / -1.0 / NaN sources): all bit-exact except
  the two arithmetic formats below.
- Colormask: 5 formats x mask sweep (all 16 masks on RGBA8;
  {0,3,5,10,15} on the rest) x {plain, blend (ONE,ZERO)}:
  bit-exact.
- Logic ops: all 16 ops on RGBA8_UNORM, spot ops on RGBA16F /
  SRGB / R8G8_SNORM, two partial-mask variants: bit-exact.
- A2C: gradient at 1x/4x/8x, tier-1 constants 0.35/0.9 at 4x,
  tier-2 constants 0.1/0.0: bit-exact (dither pattern matched).
- Occlusion: full/half coverage, depth behind/front, tier-1 and
  tier-2 half coverage, tier-1 A2C (count 144 = the dithered-
  alpha model, not the plain 160), early-fragment-tests A2C
  (256 = genuine-early placement, count ignores A2C), tier-1
  depth behind/front: all counts equal on both arms.
- Dual-source: the two-output SRC1-factor case declines on the
  sim arm as kind=xlate (the translator's DATA1 store refusal,
  lp_lgpu_nir.c) and falls back; outputs match. Phase-0 census
  of the local declining population (52,866 key dumps): zero
  SRC1_* factors — dual-source blending does not arrive under
  this item's kinds; it is translator-declined before the gate.
- The two arithmetic-format residuals (A2B10G10R10_UNORM_PACK32,
  R5G6B5_UNORM_PACK16, (SRC_ALPHA, INV_SRC_ALPHA) entries) are
  NOT blend defects: isolation entries (ONE,ZERO) are bit-exact
  (src conversion + blend + store), (ZERO,ONE) outputs equal
  each arm's own draw-1 pack model 4096/4096 — both epilogue
  round trips are identity, and the delta is the pre-existing
  plain-store pack difference for sub-8-bit arithmetic formats
  (the native JIT store conversion, lp_build_conv +
  scale_bits, vs lp_lgpu_pack_rgba's util_format pack) in the
  B-RT substrate, affecting any store to those formats with or
  without blending. Named here as a substrate difference, not
  fixed in this item (see judgment calls).

## Judgment calls

1. The arithmetic-format plain-store pack difference (directed
   evidence above) is a pre-existing substrate property of
   lp_lgpu_pack_rgba, not of this epilogue: the full differential
   shows no converted case harmed by it (every baseline case
   carrying a target kind Passes; the only Pass->Fail
   transitions are the instability-classified 13 below). It is
   named here and NOT fixed in this item: changing the plain
   store's pack class is a substrate decision of its own (it
   would move every store to those formats, blended or not),
   and this item's scope is the epilogue. The epilogue's own
   conversions are the native ones throughout.
2. The tier-2 A2C reference step * bitcast_float(sample_index)
   is transcribed literally (a denormal ~0), as probed on the
   native arm; same for the native depth-bounds-style quirks
   policy of B-RT+B-ZS: transcribe the source, let the A/B
   differential judge.
3. RGB (3-channel) destinations: the blend vector's pad element
   carries the shader alpha as src and domain one as dst (the
   native value is undef); only observable through alpha-
   referencing RGB factors on an RGB destination, which do not
   occur in the population (census) — the directed R8/R8G8 cases
   cover the reachable shapes.
4. Blend-state scope: the gate previously read rt[0] only; the
   execution applies each output's own rt state, which is what
   the native loop does per output. Population keys always
   carry independent_blend_enable (census: 52,866/52,866 dumps),
   so per-RT state is the key's real state, not a replication
   assumption.

## Differential (succgates, sim arm, epiLand vs rtzsLand3)

Full local declining universe, 146,027 cases (runset epiLand,
wall 10,817 s, no unattributed accounting):

- Target kinds -> 0 cases / 0 events everywhere: colormask
  4,660/39,111 -> 0, blend_enable 1,678/13,598 -> 0,
  blend_alpha_to_coverage 166/171 -> 0, blend_logicop
  16/16 -> 0, occlusion 19/23 -> 0. variant_cbuf_format
  unchanged at 4/4 (the ledgered B10G11R11_UFLOAT_PACK32
  holdouts). Every baseline case carrying a target kind now
  Passes (4,660/4,660; 1,678/1,678; 166/166; 16/16; 19/19).
- Bundle-convertible set (baseline kinds a subset of the
  target kinds, no xlate): 4,495 cases, 4,495 Pass. 3,348 of
  them still decline by xlate alone (the expected unmasking,
  the same shape as B-RT+B-ZS): xlate totals rose
  11,523 cases / 12,774 events -> 14,871 / 61,209.
- Verdict transitions: Pass->Pass 145,930; Fail->Pass 63;
  Fail->Fail 21; Pass->Fail 13. The 13 Pass->Fail are
  instability-classified: 11 of them decline identically
  (xlate) in both runs and never execute on the sim, and all
  13 Pass on the standalone re-run (runset epiPf13, 13/13) --
  the documented MS instability families
  (multisample_shader_builtin sample_id/sample_mask/
  sample_position, min_sample_shading_disabled), the same
  classification B-RT+B-ZS applied to its 75. Deterministic
  Pass->Fail: 0.
- Fail->Fail 21 = the standing ledger: the 4 fragcoord_msaa
  diverged-by-record cases (item-6 judgment call (a)), 15
  min_sample_shading-family baseline fails (xlate-declined in
  both runs), 2 sample_id.137_191_1.samples_8 baseline fails.
  Executed DIVERGED 0 outside the ledger + instability + the
  4 fragcoord.
- The targeted subset run (epiAny, the 5,258 cases carrying
  any epilogue kind) agrees: target kinds -> 0, Pass->Fail 0,
  Fail->Pass 8 (all fallback-in-both-runs instability flips
  in multisampled_render_to_single_sampled).
- Conversion accounting vs the scoping report: the scoping
  computed B-EPI's marginal yield over the landed state at
  96,208 CI cases with B-OCC closing the ceiling (462,809).
  The local instrument's share reconciles exactly: all 4,495
  locally-declining bundle-convertible cases convert and
  Pass, and no target kind remains anywhere in the local
  universe. After this item the only variant refusals left
  standing are the ledgered ones named above.

## Regress / goldens / block chain

- Regress set (set-regress6407.txt, runset epiReg):
  6,407/6,407 Pass, 0 diffs.
- Demo goldens (gates-epiocc/gates.sh, two rounds on one
  shared shader cache, no MESA_SHADER_CACHE_DISABLE): all
  six byte-exact both rounds -- triangle c04b34ff, texquad
  0904bd97, Mandelbulb e05bda4d (800x600), SAXPY 9b86fc53,
  reduce 62778836, rtquery dd9cc4b6.
- Block chain (gates-epiocc/m5.sh: run_m5.sh solo from cold,
  stale m4-runs/m5-runs moved aside, no cache-disable):
  M5RC=0 -- M0 GATE PASS, ALL M2/M3/M4/M5 GATE RUNS PASSED.
