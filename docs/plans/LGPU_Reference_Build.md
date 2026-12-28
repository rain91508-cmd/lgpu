# LGPU Reference Build (LGPU_REF_SFU)

Lavapipe is LGPU's golden reference, but stock llvmpipe computes its
shader arithmetic with gallivm's own approximations, which are *not*
the ADR-0012 algorithms (S5: the Mandelbulb sim render differs from
the stock golden on exactly that class, 99.6825% exact). The
reference build closes that gap from the reference side: it makes
gallivm compute with the ADR-0012 algorithms, so the reference render
and the sim agree bit-for-bit.

## The mode

Mesa fork (`mesa-lgpu`, branch `lgpu-sim`, commit `e93f6ac`), one
file: `src/gallium/auxiliary/gallivm/lp_bld_arit.c`.

Enable it with the environment variable:

```
LGPU_REF_SFU=1
```

in the environment of the Vulkan application (read once, via
`debug_get_bool_option`). Unset or `0` is stock behavior: the switch
defaults off and is a no-op when unset.

When set, the f32 shader-arithmetic builders `lp_build_exp2`,
`lp_build_log2`, `lp_build_log2_safe`, `lp_build_sin_or_cos` and
`lp_build_pow` emit the ADR-0012 operation graphs of
`docs/spec/top/SFU_Algorithms.md` (executable reference `tools/sfu_ref.py`) —
the same graphs the LGPU sim executes (translator `lp_lgpu_nir.c` +
the interpreter SFU block in `lp_lgpu_interp.c`):

- **exp2**: RNE integer split, degree-6 Horner, bit-built scale,
  two-step scale in the denormal-result range; thresholds
  `x >= 128 -> +inf`, `x <= -150 -> +0`.
- **log2**: sqrt(2)-centred atanh form; the division for `s` is the
  residual-corrected one (exact hi+lo split of `m + 1`); degree-5 in
  `s^2`; denormal inputs prescaled by `2^32`.
- **sin/cos**: the sim translator's range reduction first
  (`kf = round(x * f32(1/(2pi)))`, ties away from zero, then
  `r = fmaf(-kf, C1, x)`, `r = fmaf(-kf, C2, r)` with
  `C1 = f32(2pi)`, `C2 = f32(2pi - C1)`; an exact identity for
  `|x| <= pi`), then the [-pi, pi] Sterbenz fold at pi/2 and the
  degree-6 polynomials in `y^2`.
- **pow**: composed exactly as the sim composes it,
  `exp2(y * log2(x))` over the ADR-0012 pair — with **no** `x == 0`
  select (native `lp_build_pow` has one; the sim's composition does
  not).
- **rcp/rsqrt/sqrt**: unchanged. Gallivm's are an IEEE FDiv and the
  exact sqrt, which is precisely what the sim translator emits, so
  the two paths already agree bit-for-bit; the SFU Newton forms are
  deliberately not used for these NIR ops on either side.

FMA steps emit `llvm.fma` (guaranteed fused, matching the sim's
`fmadd.s`/`fmaf`); all other steps are emitted uncontracted, as in
`sfu_ref.py`. Scope notes: f32 only (the f16 builders keep their
native intrinsics); compositions that route through these builders
(`lp_build_exp`, `lp_build_log`, `lp_build_log_safe`, the TGSI
actions) follow the switch; texture sampling does not — the
implicit-LOD path uses `lp_build_fast_log2`, which is not switched,
matching the sim, whose sampler is gallivm's native code.

## What it means

- Goldens generated with `LGPU_REF_SFU=1` (and `LGPU_SIM` unset) are
  the **LGPU-contract reference**: the bit-exact target for the sim
  and for the future FL/CL/RTL stages, whose SFU behavior is defined
  by ADR-0012, not by gallivm.
- The stock golden (switch off) remains the **upstream reference**.
  The distance between the two references on a given shader is
  exactly the sanctioned SFU divergence, reproducible from either
  side; neither replaces the other.

## Gate numbers (2026-11-29, fork commit `e93f6ac`)

All renders cold shader cache, 800x600, fractal demo unless noted:

| Run | Result |
|---|---|
| `LGPU_REF_SFU=1` native vs `LGPU_SIM=1` sim | **480,000 / 480,000 exact — byte-identical** (md5 `e05bda4d9a7a777bad0faebfe7f19f98` on both) |
| Switch off vs stock golden | byte-identical (md5 `4ba353e090034ecea91fe9e5d6c15a22`) — the unmodified path does not regress |
| `LGPU_REF_SFU=1` vs stock golden | 478,476 / 480,000 exact (99.6825%), 1,524 mismatched, max delta 81, histogram 1281/62/181 — the S5 difference, mirrored |
| Triangle, `LGPU_REF_SFU=1` | byte-identical to golden (= sim output, md5 `c04b34ff919861e468cd9fe3f76f9df9`) |
| Texquad, `LGPU_REF_SFU=1` | byte-identical to golden (= sim output, md5 `0904bd97202d8cf4efd65d78a6eb52ac`) |

Nothing had to be left approximate: every mirrored op matched
bit-exactly on the first gated run, including the trig range
reduction and the pow composition.

## Limitations

- The trig range reduction is the translator's prescribed form; its
  precision degrades for `|x| >~ 2^24` (documented in the S5 report).
  The fractal shader feeds `|x| <= 8pi`.
- f16 shader arithmetic is not switched (no f16 SFU contract yet).
