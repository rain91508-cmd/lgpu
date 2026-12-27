---
kind: landing
date: 2026-12-07
topic: texture-samples
queue-id: none
blocks: []
supersedes: []
---

# Texture / image samples query — SIZE aux = 2 (2026-12-07)

Ruling (user, 2026-12-07, option (a)): aux = 2 on the tex SIZE form
returns the sample count, written to the same x-register destination
as the other SIZE answers. Execution proceeded on the user's
plain-words go-ahead after the diagnosis run stopped on an
execution-risk flag; the diagnosis of record (successor-gates gate 2
park + the stopped run's code-verified landing spec) was executed
mechanically.

## Encoding as landed

Pin (`isa/lgpu_isa.py`): `TEX_AUX_SAMPLES = 2` beside SIZE/LEVELS;
the SIZE aux enumeration is now 0 = size, 1 = levels, 2 = samples in
the pin comment, `enc_tex`'s SIZE validation tuple, and the spec
(`isa/LGPU_Shader_ISA_Spec.md`: the tex.size table row gains
`tex.samples rd, rs1` — sample count, rs2 unused — and the encoding
table's aux enumeration gains 2 = samples). `decode` reports the
mnemonic `tex.samples`. `tools/gen_enc_h.py` emits
`LGPU_TEX_AUX_SAMPLES`; `lgpu_enc.h` regenerated and byte-identical
in all three copies (md5 a50be145…).

Translator (fork): `nir_texop_texture_samples` routes into
`xlate_tex_size` with a samples mode (no lod src required;
`emit_tex_size(x, LGPU_TEX_AUX_SAMPLES, 0, handle)`; result = trunc
of the returned word, 1 component). `nir_intrinsic_bindless_image_samples`
joins the intrinsic dispatch and gets a samples mode in
`xlate_bindless_image_size` via `image_size_common` (which already
admits MS images and rejects only subpass dims); the samples mode
does not read src[1] — the intrinsic carries only the handle src.

Service (fork): the count is captured at publish time into a new
per-entry field `img_entry_samples[]` on the tex ctx, because the
pinned 32-byte descriptor carries no samples field and the two
sources differ by entry kind — both verified in the code:

- storage entries: `lp_jit_image.num_samples` verbatim
  (= `res->nr_samples`, the field the LGPU publish path previously
  dropped);
- MS texture entries (the single level-0 entry): the dynamic
  state's `last_level`, which llvmpipe overloads as nr_samples for
  MS resources under a level-zero-only view — the same encoding the
  txf_ms fetch test reads;
- per-level texture entries: 1.

The SIZE arm of `lp_lgpu_tex_op` answers aux = SAMPLES by validating
the entry index the way the iatom arm does (`img_entry <
nr_img_entries`) and writing `img_entry_samples[img_entry]` to
`w->x[l][op->rd]` — the same destination as LEVELS. No interpreter
change in either copy: both forward aux/rs1/rs2/rd to the callback
opaquely, as SIZE/LEVELS already proved.

## Verification

An intrinsic-level probe was needed and built: a scratch build at
fork 6190cb2 (the pre-landing tip) with the census REASON
instrumentation plus a probe line naming each unhandled intrinsic
and the texture_samples texop at their decline sites. Findings:

- **txs set (165): the samples ops are never a first failure.**
  Every unhandled-intrinsic event (568) names `ssbo_atomic`; no
  `bindless_image_samples` or `texop_texture_samples` event occurs.
  Production decline events are identical pre/post landing
  (632 = 632 events, 148 cases, all Pass) — the samples reason is
  fully masked behind ssbo_atomic in these shaders, exactly the
  first-failure-masking shape the census warned about. Successors
  unchanged: ssbo_atomic (108 cases), MS image ops, subpass image
  ops, unseeded size handles.
- **The dedicated population never reaches the translator.**
  `dEQP-VK.glsl.texture_functions.query.texturesamples.*` (24 cases:
  8 sampler specs × vertex/fragment/compute) produces zero
  LGPU-ACCT lines on BOTH the probe and landed builds: the fragment
  variants are stopped by the pre-translate variant gate
  (`lp_lgpu_fs_variant_supported` — no multisample, single-sample
  color buffer — plus the coverage_samples == 1 condition at the
  call site), and the compute variants are NotSupported on this
  harness (no exclusive compute queue). Verdicts identical pre/post:
  16 Pass, 8 NotSupported. These cases were never in the decline
  universe — the variant-gate blind spot the decline census
  documented. No end-to-end positive control for tex.samples exists
  in the tranche today; the landing's correctness rests on the exact
  reuse of the SIZE emit/writeback machinery and the two in-code
  sample-count sources above.
- **image-size set (182):** all Pass, 186 translations, 0 declines —
  clean re-run on the landed build.
- **Regression sample (6,407):** all Pass, 0 declines, 0 verdict
  changes against the sparse-fix baseline.
- **Demo gates:** byte-exact in both modes (triangle c04b34ff…,
  texquad 0904bd97…, fractal e05bda4d…, saxpy 9b86fc53…,
  reduce 62778836…).
- **Block chain:** `run_m5.sh` RC=0 from cold state (the stale
  m4-runs directory moved aside per standing practice); M0/M2/M3/
  M4/M5 gate runs all pass.
- **DIVERGED stays 0.** Measured retirements attributable to this
  landing: **0 cases** — the samples decline has no sole-blocker
  population in the tranche as measured; the capability removes the
  reason wherever it would be a first failure, and its effect
  becomes measurable when the masking gates (ssbo_atomic, the FS
  variant gate) lift. Running decline total unchanged at ≈36,053
  (estimate arithmetic; the next CI recount replaces it).

Process note: an early edit attempt executed a stale scratch script
left in /tmp by an earlier batch, which duplicated a setrecon.far
block in the pin; the diff review caught it and the file was
restored to HEAD before any landing edit. The landed pin diff
contains only the samples changes.

## Boundaries (stated, not built)

- **Block model:** block TEX answers SIZE from the pinned 32-byte
  `lgpu_img_desc`, which has no samples field; aux = 2 faults
  block-side via the existing else-branch in both the block TEX and
  its checker. Block parity needs a §6 descriptor carriage decision
  beyond this ruling.
- **Spike:** SIZE (funct3 7) already traps there — outside Spike's
  executed tex scope (sample/sample.lod) — so aux = 2 changes
  nothing. No Spike change.

## Commits (local only)

- lgpu: this record + the pin/spec/generator/header changes.
- fork: translator + service + header.
