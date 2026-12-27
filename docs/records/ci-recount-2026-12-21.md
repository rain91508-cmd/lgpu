---
kind: audit
date: 2026-12-21
topic: ci-recount
queue-id: none
blocks: []
supersedes: []
---

# CI recount — 2026-12-21 (run 50878166190)

Fourth full CTS Phase-1 recount, run after the ten landings that followed
the Dec-18 recount (B-OUT, B-F64, RT-publication + B-CALL, B-DERIV + B-TXD,
the smalls, B-VSMEM + B-VSTEX, integer-VS-output, the ISA items,
MS-evaluation-point, B10G11R11). Procedure: the Dec-14 recount
(runs/ci-recount-2026-12-14.md) as reproduced by the Dec-17 recount
(runs/ci-recount-2026-12-17.md) and the Dec-18 recount
(runs/ci-recount-2026-12-18.md), on the new tips. Validation only: no code
changed for this run; new divergences are named, not fixed.

## Run and tips

- Workflow: CTS Phase 1 (cts-phase1.yml), workflow_dispatch, gate=all,
  shards=(all 20).
- Run: 50878166190
  https://github.com/rain91508-cmd/lgpu/actions/runs/50878166190
  (dispatched 2026-12-21T19:14:43Z, completed ~21:05Z, conclusion
  failure = the gate=all drift gate, expected). All 20 shards uploaded
  both artifacts (44 artifacts); NO shard was lost — no recovery
  dispatch needed.
- lgpu master 2fa4aef4b6ba6643b66f4b717bd0592449d64cea (run head)
- mesa lgpu-sim 81cac7d95e8291bf1de7f0cb838a3e1816065dba (mesa_ref input)
- spike lgpu-dev a2d4582058298ebaf841af31cfd0299f286d6001 (record only)
- Pushes (2026-12-21, from whss5): mesa 6871dc5..81cac7d (11 commits),
  lgpu f5973c7..2fa4aef (16), spike 6812514..a2d4582 (2); remote tips
  verified equal to local tips via gh.

## Cross-check

Local re-aggregation (aggregate.py over the staged shard artifacts,
/Local/chenpeng/ci-recount4/) reproduces the CI aggregate byte-for-byte:
md5 match on aggregate-summary.json, full-diff.json and all three
proposed files. The verdict of record is that aggregation
(ci-recount4/out/).

## Verdict

Merged 1,788,404 ref + 1,788,404 sim results; ref arm: 0 unexpected,
0 flaky, ZERO verdict movement vs the Dec-18 run. NOT-RUN-MISSING 0
over mustpass 3,247,552 — the run is CLOSED.

| class | Dec-17 (baseline) | Dec-18 (actuals) | this run |
|---|---|---|---|
| PASS-ON-LGPU | 343,014 | 642,937 | **789,718** |
| PASS-VIA-FALLBACK | 473,708 | 173,724 | **26,784** |
| DIVERGED | 264 | 325 | **484** |
| REFERENCE-FAILS | 2 | 2 | 2 |
| NOT-IN-SCOPE-YET | 1,459,123 | 1,459,123 | 1,459,123 |
| UNSUPPORTED-FEATURE | 971,416 | 971,416 | 971,416 |
| SKIPPED-BY-CURATION | 25 | 25 | 25 |

- Sim translations: 1,492,291 translated / 675,606 declined events
  (Dec-18) → **2,104,097 translated / 63,797 declined events**.
- The ENTIRE ledger-class movement of the run is three transitions,
  reconciled to the case (analyze4.py, ci-recount4/analyze4.out):
  PASS-VIA-FALLBACK → PASS-ON-LGPU 146,716; DIVERGED → PASS-ON-LGPU
  65; PASS-VIA-FALLBACK → DIVERGED 224. Identities close exactly:
  642,937 + 146,716 + 65 = 789,718; 173,724 − 146,716 − 224 = 26,784;
  325 + 224 − 65 = 484. Sim verdict movement is exactly Pass→Fail 224
  and Fail→Pass 65; there is no other movement in either arm.

## The Dec-18 STOP set is retired — both fixes CI-proven

All 65 diverged cases of the Dec-18 run outside the standing ledger
leave the diverged set and are PASS-ON-LGPU: the 60
color_blend_dual_index_0 cases + pipeline.monolithic.pipeline_cache.
robustness2.uniform (the diverged-61 landing, mesa 262c0dd / lgpu
8ab28ac) and the 4 fragcoord_msaa cases (the MS-evaluation-point
landing, mesa d7ade0a / lgpu 72ac7d0). The fragcoord retirement the
mseval landing recorded in lgpu-sim-diverged.txt is confirmed at CI
scale: the 4 cases Pass executed with zero declines.

## Diverged ledger — 484 cases: the standing 260, plus 224 NEW (STOP)

The standing defect-13 set is intact, set-verified both directions:
all 260 baseline cases continue with identical (Pass,Crash) verdict
pairs; none left, none changed pair. Their decline profiles moved
with the landings' reach (44 now record xlate declines before the
crash, 216 record none; Dec-18: 116 / 144) — accounting reach only;
verdicts unchanged. No member retires: the evidence for retirement
does not exist (all 260 still Crash identically).

The other **224 cases are new executed divergences, outside the
standing ledger, recorded here as a STOP — not explained, not
ledgered, not absorbed into the baseline (see Baseline
disposition):**

- **224 cases** — `image.texel_view_compatible.graphic.{basic,
  extended}.*.texture_read.*` (112 + 112; full list in the
  Appendix), all (Pass,Fail), all with translated ≥ 2 and ZERO
  declines in this run: they execute on the sim and produce wrong
  results on texture reads of a block-compressed image (BC1/BC7
  forms) through a texel view of an uncompressed format
  (r16g16b16a16_*, r32g32_*, r32g32b32a32_* view formats).
- History, reconciled case-by-case: in Dec-17 every one was
  variant-blocked (variant_cbuf_format + variant_cbuf_samples +
  variant_nr_cbufs) and Passed on the fallback; in Dec-18 every one
  carried an `xlate` decline (the variant envelope's unmasking) and
  Passed on the fallback; in this run the xlate decline is gone —
  one of the ten landings admitted the shader — and the cases
  execute and Fail.
- Attribution limit, stated plainly: CI arm records carry decline
  KINDS, not reason strings, so which of the ten landings removed
  the Dec-18 xlate decline cannot be read from the CI data; and the
  family has zero representation in the local differential universe
  (no texel_view_compatible.graphic cases locally), so no local
  first-failure attribution exists either. Diagnosis is a separable
  leftover, named here and NOT undertaken in this recount.
- No MS-instability-family case appears in the new diverged set;
  the entrants are exactly this one family.

## Declines — variant class closed; the xlate remainder is all continuing

- variant_cbuf_format: 1,220 cases / 5,133 events (Dec-18) → **0 / 0**.
  Remaining variant carriers of any kind: **0**.
- **B10G11R11 disposition (the headline check): CONVERTED.** All
  1,220 of Dec-18's variant carriers Pass; 822 are PASS-ON-LGPU and
  398 are PASS-VIA-FALLBACK — for those 398 the B10 cbuf refusal is
  gone and the case now declines on an xlate reason in another
  shader of the case (the variant → xlate transition class, exactly
  398). Zero B10 cases are diverged. (Universe-wide, 10,290
  b10g11r11-token cases: 4,851 Pass, 5,439 NotSupported on both arms,
  590 still xlate-declining, 0 diverged.)
- xlate: 172,620 cases / 670,473 events (Dec-18) → **26,828 cases /
  63,797 events**. Declining-set entrants: **0**; true-new decline
  carriers (decline-free in Dec-18): **0**. Every remaining carrier
  was already declining in Dec-18: 26,430 continuing + 398 unmasked
  from variant. 146,190 Dec-18 xlate carriers are decline-free now.
  The remainder by family (case counts): pipeline.*.image 14,016
  (monolithic 9,344 + shader_object_unlinked_spirv 4,672);
  pipeline.*.blend 12,152 (3,038 × 4 pipeline forms);
  glsl.texture_functions.query 190; pipeline.*.interface_matching
  224 (32 × 7 forms); pipeline.*.color_write_enable_maxa 168
  (24 × 7 forms); draw.renderpass.output_location 28;
  glsl.440.linkage 6; and 44 defect-13 members whose declines ride
  their crash cases (the fallback identity closes: 26,828 declining
  cases = 26,784 PASS-VIA-FALLBACK + those 44). Per-reason
  attribution of this remainder is not carried in CI records and
  most of these families have no local-universe representation at
  this scale; reason-level attribution is a named leftover for a
  local census of these families, not undertaken here.

## Baseline disposition — NOT rewritten (STOP precedent)

Following the Dec-18 recount's disposition for a run carrying new
unrecorded divergences: the baselines are NOT rewritten from this
run. lgpu-sim-diverged.txt (260 entries, as pushed with the fragcoord
retirement) and lgpu-declines.txt (473,896 entries, Dec-17
derivation) stand unchanged; lgpu-ref-fails.txt is unchanged
(REFERENCE-FAILS 2, ref arm zero movement). The derived files of
this run — lgpu-sim-diverged.proposed.txt (484 entries),
lgpu-declines.proposed.txt (26,828 entries),
lgpu-ref-fails.proposed.txt (0 new entries) — are preserved at
/Local/chenpeng/ci-recount4/out/ for the user's disposition; the
pre-recount baselines are snapshotted in ci-recount4/snap/. This
commit is the record only.

## Leftovers named

1. **224 texel_view_compatible.graphic texture_read divergences**
   (Appendix) — diagnosis not undertaken; the prime STOP item.
2. **26,828 xlate decline cases at CI scale** (families above) —
   reason-level attribution needs a local census of the
   pipeline.*.image / pipeline.*.blend families.
3. Defect-13's 260 — unchanged, no retirement evidence.
4. Baselines not re-derived (above) — the derived files await the
   user's word, in particular whether the 224 are ledgered or held
   as an open STOP.

## Appendix — the 224 new diverged cases (all (Pass,Fail))

- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgb_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc1_rgba_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc2_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc2_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc2_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc2_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc3_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc3_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc3_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc3_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_snorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_snorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc4_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc5_snorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc5_snorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc5_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc5_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc7_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc7_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc7_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.2d_image.texture_read.bc7_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgb_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc1_rgba_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc2_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc2_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc2_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc2_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc3_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc3_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc3_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc3_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_snorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_snorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc4_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc5_snorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc5_snorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc5_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc5_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc7_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc7_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc7_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.basic.3d_image.texture_read.bc7_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgb_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc1_rgba_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc2_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc2_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc2_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc2_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc3_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc3_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc3_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc3_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_snorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_snorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_snorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc4_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc5_snorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc5_snorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc5_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc5_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc7_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc7_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc7_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.2d_image.texture_read.bc7_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgb_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_srgb_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_srgb_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_srgb_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc1_rgba_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc2_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc2_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc2_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc2_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc3_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc3_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc3_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc3_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_snorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_snorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_snorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_snorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_unorm_block.r16g16b16a16_unorm` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_unorm_block.r32g32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc4_unorm_block.r32g32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc5_snorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc5_snorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc5_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc5_unorm_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc6h_sfloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc6h_ufloat_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc7_srgb_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc7_srgb_block.r32g32b32a32_uint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc7_unorm_block.r32g32b32a32_sint` (Pass,Fail)
- `dEQP-VK.image.texel_view_compatible.graphic.extended.3d_image.texture_read.bc7_unorm_block.r32g32b32a32_uint` (Pass,Fail)
