---
kind: landing
date: 2026-12-17
topic: gates-rtzs
queue-id: none
blocks: []
supersedes: []
---

# Gates B-RT + B-ZS — combined variant-envelope item (2026-12-17/18)

Ruling (user, 2026-12-17): B-RT + B-ZS as ONE item — the render-target
surface dimensions (cbuf_format, nr_cbufs, cbuf_samples rider) and the
depth/stencil dimensions (zsbuf, depth) of the FS variant envelope,
landed together. Scoping evidence: /Local/chenpeng/variant-scope/
SCOPING.md (computed convertible ceiling 366,074 CI cases). Local
commits only; no pushes. Trees at start: lgpu f9a97b5, mesa lgpu-sim
adfaefa, spike lgpu-dev 6812514 (spike untouched by this item).

All code is in the Mesa fork: lp_lgpu_fs.c (gate, prepare, ZS
machinery, generalized commit, sRGB pack), lp_lgpu_nir.h /
lp_lgpu_nir.c (three FS program properties). No interpreter change
(two-copies rule not triggered), no lgpu_enc.h change.

## The widened envelope, stated exactly

Gate `lp_lgpu_fs_variant_reasons()` now accepts:

- **nr_cbufs**: any count ≤ PIPE_MAX_COLOR_BUFS (0 allowed). Gate-only
  for this population, as scoped: rtwrite already takes a runtime RT
  index, and the translator declines DATA1+-writing shaders as xlate,
  so no true-MRT execution is implied or built.
- **cbuf_format**, per RT, via `lp_lgpu_fs_cbuf_format_supported()`:
  PIPE_FORMAT_NONE always (nothing is packed; the commit skips a NULL
  color pointer); otherwise the format description must be PLAIN
  layout, block 1×1, block.bits in 1..128, colorspace RGB or SRGB,
  every non-void channel of type UNSIGNED, SIGNED or FLOAT (FIXED
  stays refused). SRGB is accepted only inside the 4×8 manual pack
  class (below). Per-RT sample counts: coverage_samples in
  [1, LP_MAX_SAMPLES] and each non-NONE RT's cbuf_nr_samples in
  [1, coverage_samples] (the cbuf_samples rider).
- **zsbuf**, via `lp_lgpu_fs_zs_format_supported()`: NONE ok;
  otherwise colorspace ZS, block 1×1, block.bits in {8,16,24,32,64},
  depth channel (swizzle[0]) FLOAT size 32 or UNSIGNED normalized
  16/24/32, stencil channel (swizzle[1]) if present UNSIGNED size 8,
  at least one of the two present, and zsbuf_nr_samples ==
  coverage_samples (a mismatch stays refused). The DEPTH reason fires
  only when depth.enabled and the zsbuf is not supported. Capture
  mode keeps its pre-existing zsbuf/depth bypass.

Still refused, out of scope and unchanged: colormask, blend_enable,
blend_logicop, blend_alpha_to_coverage, occlusion, min_samples, and
everything xlate.

## ZS machinery (shim)

Placement mirrors native `generate_fs_loop` (lp_state_fs.c):
early_fragment_tests (or post_depth_coverage) → EARLY_TEST|EARLY_WRITE;
otherwise, unless late-Z is forced (shader writes FragDepth/
FragStencil, uses fbfetch_output, or writes memory), alpha-to-coverage
/ alpha-test / deferred-Z-write select LATE_TEST|LATE_WRITE or
EARLY_TEST|LATE_WRITE; the plain case is EARLY_TEST|EARLY_WRITE
(INFERRED); late-forced is LATE_TEST|LATE_WRITE. Write bits are kept
only where the key actually writes (depth writemask, or a stencil
writemask on an enabled face). Program properties carrying the
placement inputs are computed in lp_lgpu_translate_nir() from the
original NIR info: fs_early_fragment_tests, fs_late_z_forced,
fs_deferred_z_write (discard or sample-mask output).

The test itself (`lp_lgpu_zs_test`) is a scalar transcription of
lp_build_depth_stencil_test: stencil test first (face selected by
facing; back-face state only when enabled; compare under valuemask;
fail op applied under the writemask select), then depth bounds
(framebuffer z vs the bounds, float and unorm forms as native,
NaN-passing ordered compares), then the depth test, with the stencil
zfail/zpass ops applied under the same conjunctions native uses. The
merged ZS word is stored for every tested lane whenever the
placement's write bit is set (stencil fail/zfail results live in it);
untouched fields are preserved through the format's channel
shift/mask. The source z is the interpolated-z plane evaluated exactly
as the interp op evaluates it, plus the polygon-offset add (below),
then native's clamp order (restrict_depth_values, then the viewport
depth clamp). Float→unorm conversion transcribes
lp_build_clamped_float_to_unsigned_norm (magic form for width ≤ 23;
the width-24 path replicates native's rintf(z * 16777215.0f), whose
f32 constant rounds to 16777216.0f — z == 1.0 yields 0x1000000, as
native).

The commit is generalized per RT: NULL color pointers skipped,
per-RT sample bound from the key, per-RT written mask, destination
from the per-RT pointer/stride/format, packing through the generic
format machinery (with the sRGB exception below).

## Formats

Phase-0 census (temporary LGPU_VARIANT_DUMP over the bundle caselist,
removed after use): 44 cbuf formats + NONE occur, all PLAIN RGB/SRGB
classes — FLOAT (incl. R11G11B10_FLOAT in inactive slots,
R32G32B32A32_FLOAT), UINT/SINT (incl. 128-bit), UNORM/SNORM/SRGB
(incl. R10G10B10A2_*, A8_UNORM, B8G8R8A8_*). No FIXED, compressed or
planar formats occur. ZS formats occurring (6): Z32_FLOAT_S8X24_UINT,
Z24_UNORM_S8_UINT, S8_UINT, Z16_UNORM, Z32_FLOAT, Z24X8_UNORM — all
inside the implemented classes. ZS sample mismatch vs coverage:
0 of 9,188 fragments. Depth bounds never enabled locally (0
fragments); the local zsbuf-without-depth population is stencil-only.

Refused with reasons:
- **B10G11R11_UFLOAT_PACK32**: table layout is not PLAIN (hand-packed
  in u_format_other.c); no bit-exact pack evidence was built for it.
  Its 4 local cases also carry variant_colormask, so the refusal
  costs no case locally.
- sRGB shapes outside the 4×8 class: refused (none occur).
- FIXED / compressed / planar classes: refused (none occur).

### The sRGB pack

The generic util pack encodes sRGB with the exact curve; the native
compiler encodes with lp_build_linear_to_srgb's rational-polynomial
approximation (documented max error ±0.17/255), which differs by 1 ulp
on some inputs (0.5 → 187 native vs 188 exact). Rather than refuse
the family, the shim commit transcribes the native packed path
(lp_build_float_to_srgb_packed) op for op for the 4×8 class: raw SSE
rsqrt (no Newton step — lp_build_fast_rsqrt_available holds for the
epilogue's vector widths), FMA for lp_build_mad, round-to-nearest-even
for iround, alpha = iround(clamp01(a)·255) unconverted, texel
assembled from the channel shifts. Dense validation against the
native arm (directed/srgb_validate.sh): 0 mismatches over 3,536 runs
(all k/255 per channel, the 0.0031308 threshold neighborhood, 1,500
random tuples, formats R8G8B8A8_SRGB and B8G8R8A8_SRGB — the latter
falls back via colormask in the harness, so the executed witness is
R8G8B8A8_SRGB; a standalone C check confirmed native == rsqrt-variant
on every sampled byte and exact-sqrt != native). A first attempt
failed 47/3,536: the intrinsic guard used a macro this tree does not
define (PIPE_ARCH_X86_64), silently compiling the 1/sqrtf fallback;
corrected to the codebase's established guard
(defined(__x86_64__) && defined(__SSE__), as in lp_lgpu_interp.c).

## Directed evidence (/Local/chenpeng/gates-rtzs/directed/)

rtzs_check + run.sh (run7.log): 9/9 cases PASS on both arms, FAIL
lines on the sim arm: 0 — depth basic (LESS/writemask/store), depth
unorm16, depth unorm24 (readback repack noted in the case), stencil
(incl. two-sided draws reading back (7, 3), proving front/back face
selection both ways), bounds, msdepth (4×MS + depth +
KHR_depth_stencil_resolve), mrt (RT0-only shader leaves att1
byte-identical), latez (SSBO side effect proves LATE placement:
counter 512 after a fully depth-failing draw, no color/depth write),
bias (polygon offset). Format sweep: 44/44 bit-exact vs native.

audit.sh (per-case/per-format LGPU_ACCT): all 9 cases translate on
the sim arm; 15 sweep formats execute on-sim (the 4-channel classes +
A2B10G10R10 UNORM/UINT); 28 sweep formats fall back on
variant_colormask (lvp's effective key colormask = pipeline write
mask ∩ format channels — an out-of-scope kind; their pack classes are
covered at scale by the CTS differential); B10G11R11 refused as
above; 'depth discard' declines xlate (next section).

## Judgment calls and findings, named

1. **Deferred-Z is unreachable by translated shaders today.** Every
   discard-bearing FS and every gl_SampleMask-writing FS declines
   xlate (probed directly: uniform-if and varying-if discards decline;
   the same shaders without the kill translate). Both deferred-Z
   triggers (uses_discard, sample-mask output) therefore cannot be
   exercised — or diverged — by the current population; the
   EARLY_TEST|LATE_WRITE machinery is implemented from the native
   selection rules and its selecting shaders fall back natively. The
   directed 'depth discard' case was removed from the suite (native
   parity only) with the reason recorded in run.sh. This corrects the
   scoping assumption that the discard interaction was directly
   testable.
2. **Depth-bounds coverage deviation.** Native's bounds step replaces
   the current mask with the bounds mask, dropping the incoming
   coverage restriction from derived write masks; the transcription
   is invoked only for covered lanes and keeps the restriction in its
   verdict — identical for every covered lane.
3. **Native depth-bounds defect (not followed).** Native llvmpipe JIT
   drops COLOR at 24 of 256 texels (sub-diagonal lanes) when depth
   bounds + depth writemask + passing bounds combine (isolated with
   the harness's boundsprobe stages; depth itself is written
   correctly; the anomaly vanishes with depthWriteEnable=FALSE). The
   shim keeps the spec-faithful conjunction semantics derived from
   lp_bld_depth.c. Depth bounds never occurs in the local population
   (0 fragments); dEQP judges against its own spec model, so native's
   deviation cannot make a sim-pass case a divergence of record. The
   directed bounds case asserts depth + no-red on both arms and full
   green on the sim arm, with the defect named in a comment.
4. **Polygon-offset fold.** Native adds the setup's polygon offset
   (carried in the X component of the position a0 coefficient) to the
   interpolated z used by the depth test and visible to the shader.
   The shim adds za0[0] in the ZS evaluation after the plane
   evaluation (native's order for the test) and folds it into the
   published position plane (pos[0] = src_a0[2] + src_a0[0]); with no
   bias a0[0] is exactly 0.0f, so the fold is a no-op. Found by two
   deterministic depth_bias Pass→Fail cases in the first differential;
   both Pass after the fix, plus the directed bias case.
5. **alpha_to_one representation.** The generalized commit's
   fs_alpha_to_one originally supplied 1u for every non-FLOAT alpha;
   for normalized formats the pack consumes a float source, so alpha
   became ~0 (26 single_sample_alpha_to_one_enable cases in the first
   regress). The commit now supplies 1.0f's bits iff the alpha
   channel is FLOAT or normalized, else 1u.
6. **Unmasking.** xlate cases rose 10,599 → 11,523 (events 11,092 →
   12,774): cases whose variant decline retired now reach later
   stages/shaders that decline xlate. Verdicts stay Pass via fallback.
   Of the 1,440 bundle-convertible cases, 796 still decline — by
   newly-visible xlate only.
7. **Instability classification.** The final differential shows 75
   Pass→Fail and 5 further MS sample-builtin cases flip-flopping
   between full-universe runs. All 75 Pass standalone (rtzsPF75,
   75/75); the 5 Pass standalone (rtzsFF9); 59 of the 75 execute no
   sim FS at all (xlate fallback), so this item's code cannot be
   their cause. Same class as the standing Dec-14 instability case
   and rtzsLand's two shader_object 3D cases. Deterministic
   Pass→Fail: 0.

## Family differential (rtzsLand3 vs scLand, 146,027 cases)

Decline kinds, cases/events, baseline → final:

- variant_cbuf_format 5,812/48,063 → 4/4 (the B10G11R11 holdouts)
- variant_cbuf_samples 2,800/28,775 → 0/0
- variant_depth 2,912/29,032 → 0/0
- variant_nr_cbufs 4,291/51,111 → 0/0
- variant_zsbuf 3,781/38,474 → 0/0
- Epilogue kinds unchanged (blend_enable 1,678/13,598; colormask
  4,660/39,111; logicop 16/16; alpha_to_coverage 166/171; occlusion
  19/23).
- xlate 10,599/11,092 → 11,523/12,774 (unmasking, item 6 above).

Verdict transitions: Pass→Pass 145,930; Fail→Pass 13 (the MS
sample_id/sample_position family — standing local executed
divergences retired by the per-sample restructure — plus
sample_rate_a2c); Fail→Fail 9 (the 4 fragcoord_msaa, standing
diverged-by-record under judgment call (a) of the FS MS gate item,
plus 5 instability-family cases whose baseline verdict is Fail);
Pass→Fail 75, all instability-classified (item 7). Bundle-convertible
1,440: 1,440 Pass. Executed DIVERGED outside the standing ledger +
instability + the 4 fragcoord: 0.

## Gates on the final tree

- Regress (set-regress6407.txt, rtzsRegress4): 6,407/6,407 Pass,
  0 diffs vs scRegress.
- Demo goldens (gates-rtzs/gates.sh, two rounds on one shared cache,
  no MESA_SHADER_CACHE_DISABLE): all six byte-exact, both rounds —
  triangle c04b34ff…, texquad 0904bd97…, Mandelbulb e05bda4d…,
  SAXPY 9b86fc53…, reduce 62778836…, rtquery dd9cc4b6….
- Block chain run_m5.sh, SOLO from cold, no cache-disable:
  M5RC=0, ALL M2/M3/M4/M5 GATE RUNS PASSED.
- Universe wall 10,891.8 s, 585 chunks, no unattributed accounting.

Work dir /Local/chenpeng/gates-rtzs/ (RESUME.md, snapshots
lp_lgpu_fs.c.orig/.pre3d/.presrgb, directed/, compare.py).
