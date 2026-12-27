---
kind: landing
date: 2026-12-21
topic: texelview-fix
queue-id: none
blocks: []
supersedes: []
---

# texel_view_compatible 224 divergence fix — landing record (2026-12-21)

Population: the STOP family from CI recount run 50878166190
(ci-recount-2026-12-21.md): 224 cases
image.texel_view_compatible.graphic.{basic,extended}.*.texture_read.*,
all (Pass, Fail) executed divergences.  Diagnosis:
/Local/chenpeng/texelview-diag/DIAGNOSIS.md.  The family was admitted by
B-OUT (mesa f1aee24), which removed the translator guard refusing an FS
with no color output; both fragment shaders in these cases write only via
imageStore.  The defect below was latent behind that guard.

## Mechanism

The graphic read FS computes normalized coordinates from
textureSize(u_imageIn, 0).  For a texel-compatible view of a compressed
image, that size is in view texels (one view texel per compressed block),
not resource pixels.  Native gallivm therefore converts the dynamic
resource dimensions in its size and image paths with
lp_build_scale_view_dims(): ceil(dim / resource block) * view block,
independently per axis (lp_bld_sample_soa.c size query and image-op bounds).

The sim descriptor publication copied lp_jit_texture / lp_jit_image
resource-pixel dimensions verbatim, and the dquery SIZE service returned
them verbatim.  For the basic 64x64 BC cases, textureSize consequently
reported 64x64 instead of 16x16; sampling itself was correct, but the
shader sampled only the [0, 0.25]^2 corner of the view.  The diagnosis
proved this bit-exactly as a 4x4 mosaic on basic and extended cases.

## Fix (mesa lp_lgpu_tex.c only, +58/-14; mesa f2beab1)

Added lp_lgpu_scale_view_dim() (lp_lgpu_tex.c:455-482), a scalar mirror
of gallivm scaling using the static state already in scope at publication:
st->res_format supplies the resource block dimensions and st->format the
view block dimensions.  Width and height are scaled independently; depth
is unchanged, matching native.

The helper is applied to every width/height publication pair enumerated
by the diagnosis:

- index form: MS single entry (:2181/:2183) and per-level entries
  (:2215/:2217);
- storage-image form (:2417/:2418);
- bindless dynamic element: MS single entry (:2577/:2579) and
  first-level entry (:2604/:2607);
- descriptor form: MS single entry (:2682/:2684) and per-level entries
  (:2723/:2725).

The framebuffer-output fetch entry (:2079) is deliberately untouched: it
is a surface plane, not a view of a texture resource.  No descriptor
format, ISA, interpreter, or spike change was needed.

Identity argument: lp_lgpu_scale_view_dim() returns dim unchanged before
consulting format descriptions whenever st->res_format == st->format.
It also returns dim unchanged whenever the relevant resource and view
block dimensions agree.  Thus every ordinary same-format publication is
byte-identical to the pre-fix descriptor; only texel-reinterpretation
views whose block geometry differs change.  Per-level entries retain the
existing minify-then-scale order, matching native size-query order.
Descriptor dimensions now also give the direct load/store/iatom/sparse
host bounds checks view-texel bounds, as native image bounds do; byte
addressing continues to use strides and never descriptor dimensions.

## Verification (final build)

- Build/install: rc=0.  One pre-existing lp_texture_handle.h visibility
  warning; no new warning from lp_lgpu_tex.c.
- Directed family (runs/fix224): 224/224 Pass EXECUTED, declined=0 and
  decline_kinds={} for every case.  Translated counts are unchanged from
  the pre-fix reproduction: 2 x 112 cases, 4 x 56, 10 x 56.
- Multi-layer bonus: all 720 texel_view_compatible.multi_layer_views
  cases from the recount CI sim shards were rerun locally
  (runs/fix-multi-layer).  Result exactly matches the CI baseline for
  every case in verdict, declined, translated, and decline_kinds:
  224 Pass / 496 NotSupported, declined 0, translated total 448.  This
  exercises the image load/store, texel-fetch, and texture forms through
  the changed bounds-check consumer.
- Universe differential vs b10Land (146,027 cases, wall 12,217.3 s;
  runs/texelviewLand, compare.out): key sets equal; declines remain
  0 cases / 0 events; decline-increased 0; no decline kinds.  Raw verdict
  transitions are Fail->Pass 3 and Pass->Fail 60, all in the standing
  multisample-instability families; translated total is unchanged
  (370,171) and no case changed translated count.  All 63 verdict-changed
  cases Pass with declined=0 on reprobe (runs/reprobe63), so deterministic
  Pass->Fail is 0 and there is no deterministic movement outside the
  directed family (which is not in the local universe).
- Regress: 6,407/6,407 Pass, 0 declined (runs/regress1).
- Goldens: byte-exact x6, two rounds (goldens.log; triangle c04b34ff...,
  texquad 0904bd97..., Mandelbulb e05bda4d..., SAXPY 9b86fc53...,
  reduce 62778836..., rtquery dd9cc4b6...).
- Block chain run_m5.sh SOLO from cold (stale m4/m5 run roots moved
  aside): ALL M2/M3/M4/M5 GATE RUNS PASSED (run_m5.log).

## Disposition

No bounded fallback was needed and no sub-shape remains.  The 224 recount
divergences are expected to retire at the next CI recount; that recount
and any baseline rewrite remain separate dispatches.  The recount record
commit and baselines were not modified by this landing.

Commits (LOCAL ONLY, no pushes): mesa f2beab1 (lp_lgpu_tex.c only); this
record in lgpu.  Spike untouched.
