---
kind: landing
date: 2026-12-21
topic: xlate-mseval
queue-id: none
blocks: []
supersedes: []
---

# xlate MS evaluation-point item — landing record (2026-12-21)

Population: 22 cases — the 18 `glsl.derivate.{dfdx,dfdxfine,fwidthfine}.texture.msaa4.*`
(gate-declined in B-DERIV, 2026-12-19, as a stop-rule refusal for this mechanism) and the 4
`glsl.builtin_var.fragcoord_msaa{,_input}.{4,8}_bit` (executed, diverged-by-record since
decline-gates item 6 under judgment call (a)).

## Phase-0 diagnosis — native vs sim evaluation point, per shader class

Native (llvmpipe/gallivm), from source:

- Setup frame: `lp_setup.c:632` — `pixel_offset = !multisample && half_pixel_center ? 0.5 : 0`.
  Vertex positions are snapped in that frame (`lp_setup_tri.c:1066ff`, `lp_setup_line.c:96ff`),
  so the coefficient planes (a0/dadx/dady) yield CENTER values at integer pixel indices at
  coverage 1, and CORNER values at integer indices under multisample.
- JIT evaluation (`lp_bld_interp.c`, attribs_update_simple via update_inputs_dyn /
  update_pos_dyn from generate_fragment): at coverage_samples > 1 it adds a per-mode offset
  on top of the integer pixel offset for every non-position attribute — CENTER (plain) →
  pix_center_offset 0.5 (:437-450, initial xoffset/yoffset = pix_center_offset); CENTROID →
  calc_centroid_offsets; SAMPLE → sample_pos[sample_id]. At coverage 1 it adds nothing
  (the frame is already centered).
- Per-sample loop (key.min_samples > 1, `lp_state_fs.c:1078-1102`), sample_id = iteration
  counter: position chan 0/1 (FragCoord xy) = pixoff + sample_pos[sample_id] (:408-428);
  position chan 2 (z) also takes sample_pos when sample_id is present (:437); chan 3 (w)
  stays at the center offset. Per-pixel MS execution (min_samples == 1): pos updated with
  sample_id NULL → FragCoord = center (:1053-1058); plain inputs at center (above).
- Key: `lp_state_fs.c:4649-4678` — min_samples = coverage iff lp->min_samples > 1
  (lvp sample shading) or uses_fbfetch_output.

Sim (pre-fix) deltas against that table:

| Shader class | Native point | Sim point (pre-fix) | Verdict |
|---|---|---|---|
| Plain (CENTER) input, coverage 1 | center | center | match |
| Plain (CENTER) input, coverage > 1 (both tiers) | center (+0.5 over corner frame) | corner (delta 0) | **MISMATCH — the defect** |
| CENTROID input | absolute position (sample_pos[lowest covered] / 0.5 / none-covered) | same | match |
| AT_SAMPLE input | sample_pos[k] | sample_pos[k] | match |
| FragCoord xy, min_samples == 1 | center | center (PIX CSRs + hint, xlate-smalls) | match |
| FragCoord xy, min_samples > 1 | pixoff + sample_pos[sample_id] | sample_pos[SAMPLEID] | match |
| FragCoord z, per-pixel MS | center | corner (raw plane fma, no offset) | mismatch (same frame class) |
| FragCoord z, per-sample | sample_pos[k] | corner | mismatch (same frame class) |
| FragCoord w, any MS launch | center | corner | mismatch (same frame class) |

Why the 18 failed: the derivate test's texture-coordinate varying is a plain input. Evaluated
at the corner, its s·W fractional parts sit at ~0.97–0.03 (texel boundaries) instead of ~0.50
— exactly the deriv-era DIAGTEX measurement (xlate-derivtxd record) — and the test's 1:1
NEAREST mapping goes rounding-critical. The fbo_msaa4 cases (derivative of the varying
itself) were immune: a linear function's derivative is point-independent. The translated
program was byte-identical to a passing single-sample case, as recorded.

Two prior statements corrected on this evidence:

- The item-6 pinned comment in lp_lgpu_fs.c ("plain inputs carry delta 0 … the base point
  is the native point on the shared planes") is wrong at coverage > 1: it overlooked the
  pixel_offset frame flip in lp_setup.c:632. Corrected in this landing.
- The B-DERIV record's "the FS shim evaluates varyings at the sample position in MS
  launches" was imprecise: the point is the pixel corner (−0.5 from center), not a sample
  position.

FragCoord judgment call (a) — CLOSED, premise refuted: the item-6 record framed closure as
needing a new pinned CSR/param word. The carriage already existed: xlate_load_fragcoord
(xlate-smalls, mesa f5ac8a7) computes xy from the PIX CSRs with the translator's sample-pos
hint + SAMPLEID CSR — center at min_samples == 1, per-sample otherwise, matching native.
The 4 cases already passed executed locally from xlate-smalls on (derivLand 2026-12-19:
Fail; smallsLand, ISA-items universe, and this item's pre-fix base22: Pass). This item adds
the ref-arm confirmation and retires the ledger entry.

## Fix

1. Interp op, BOTH copies (mesa `src/gallium/drivers/llvmpipe/lp_lgpu_interp.c`, lgpu
   `blocks/sh/lp_lgpu_interp.c`; changed regions textually identical): the plain (CENTER)
   path now adds `w->interp_off_cen` — the launch center displacement the FS shim already
   publishes for the EXPLICIT offset form (lp_lgpu_fs.c: nr_samples > 1 ? 0.5 : 0). No new
   state, no ABI/encoding change; lgpu_enc.h untouched. Spike untouched: its do_interp is a
   documented reduced-fidelity model whose launch state carries no mode displacements at
   all (CENTROID/AT_SAMPLE likewise undisplaced there).
2. mesa lp_lgpu_fs.c: item-6 pinned comment corrected on the plain-input point (dated
   correction note); the interp_off_cen publication comment now names the plain CENTER
   consumer too.
3. mesa lp_lgpu_nir.c: the B-DERIV multisample gate removed from xlate_deriv, with its
   sole-purpose machinery (compute_tex_derived + tex_derived field + call; zero remaining
   references). The multisample hint publication stays — now consumed by the fragcoord
   z/w point.
4. mesa lp_lgpu_nir.c, xlate_load_fragcoord: the z/w fma points get their native offsets —
   z: sample_pos[SAMPLEID] per-sample, else the center displacement (0.5 iff multisample
   hint); w: the center displacement in every launch. Judgment call: z/w are unpopulated
   by the 22 (constant-z fullscreen quad) but are the same mechanism and the same frame
   error; included with the full differential as arbiter (it showed no movement
   attributable to them).
5. Ledger: the 4 fragcoord lines removed from tests/cts/baselines/lgpu-sim-diverged.txt;
   its header paragraph replaced with a retirement note. (The "264 cases" count line is
   the Dec-17 recount's own and is left as-is.)

## Verification (final build)

- Directed (runs/fix22): all 22 cases Pass, declined = 0 for every case; the 18 now
  translate (translated ≥ 1) and execute. Pre-fix baseline (runs/base22): the 18 Pass via
  fallback with 1 xlate decline each; the 4 fragcoord Pass executed.
- Ref arm (runs/ref4): the 4 fragcoord cases Pass on the reference arm → (Pass, Pass),
  not diverged. Ledger retirement evidenced.
- Full local differential (runs/msevalLand, universe 146,027) vs the ISA-items accounting
  (xlate-isaitems universe1): declines 22 → 4 cases / 4 events — exactly the 18 converted
  (kind xlate 18 → 0); the remainder is the 4 B10G11R11_UFLOAT_PACK32 variant_cbuf_format
  holdouts, unchanged. Decline increases: 0. No new decline kinds.
- Verdict transitions: Pass→Fail 61 raw — every one in the standing MS-instability families
  (pipeline_library multisample min_sample_shading ×50, multisample_shader_builtin
  sample_id/sample_position ×6, sample_rate_a2c ×2, fast_linked_library MS builtins ×3,
  shader_object_unlinked_binary.multisample ×1); all 61 Pass on solo reprobe (runs/reprobe61)
  on a calm box — the universe run crossed a tenant-load spike (load average 87 on 16
  cores). Fail→Pass 4 (write_sample_mask.1_samples + 3 monolithic MS 128-forms, same
  families flipping the other way); Crash→Pass 3 (cooperative_matrix crash verdicts from
  the loaded ISA-era run). The 5 executed Fails that were also Fail at the ISA baseline
  (multisample_shader_builtin samples_8 forms) all Pass on solo reprobe (runs/reprobe5):
  the standing MS executed-Fail ledger set did not grow; deterministic Pass→Fail = 0;
  executed DIVERGED = 0 outside the standing ledger.
- Regress (runs/regress1): 6,407/6,407 Pass, 0 declining.
- Goldens byte-exact, two rounds: triangle c04b34ff…, texquad 0904bd97…, Mandelbulb
  e05bda4d…, SAXPY 9b86fc53…, reduce 62778836…, rtquery dd9cc4b6….
- Block chain run_m5.sh, solo from cold (stale m4-runs/m5-runs moved aside; full
  rebuild): ALL M5 GATE RUNS PASSED (M0–M4 suites included).

## Disposition

Local decline accounting now stands at 4 cases / 4 events (B10G11R11_UFLOAT_PACK32 only).
The xlate queue and the MS evaluation-point class are closed. Judgment call (a) is closed;
the fragcoord_msaa diverged-by-record entry is retired. Remaining standing items unchanged:
B10 holdouts (unruled), defect-13's 260 (retire opportunistically), the 188 unattributed
crash-verdict cases inside the old variant ceiling, variant_min_samples' strictly-between
remainder.

Commits (local only, no push): mesa lgpu-sim `d7ade0a`; lgpu master `72ac7d0`
(code + ledger) and this record. Spike: no changes.
