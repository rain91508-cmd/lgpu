---
kind: landing
date: 2026-12-15
topic: gates-dynhandles
queue-id: none
blocks: []
supersedes: []
---

# Gates item 4 — dynamic handle arrays (2026-12-15)

Ruled 2026-12-14 (grill item 8, option A — the dynamic-slot
design): the handle prepass traces handles symbolically; on a
dynamically-indexed access into a declared descriptor array
binding, publish the array's entries consecutively, record the
run's entry base in a param word, and compute the runtime
handle as base + idx·entry_size. The scan bound is the
binding's declared array size. An out-of-run index faults like
any bad handle through the existing fault path.

Scope: the 64 re-census cases (41 uniform + 23
dynamically-uniform of
`texture.tex_image.opaque_type_indexing.sampler.*`; the other
36 opaque declines are the VS tex stage-gate family, untouched).

## What landed (mesa-lgpu only; lgpu and riscv-isa-sim unchanged)

- `lp_lgpu_nir.h`: `lp_lgpu_tex_slot` gains `is_dynamic`,
  `dyn_stride` (the descriptor-array element stride S of the
  idx·S term), `dyn_count` (the declared array size N).
- `lp_lgpu_nir.c`:
  - Dynamic trace (`trace_handle_def_dyn`): the static chain
    grammar plus exactly one dynamic term — `imul(idx, S)` /
    `ishl(idx, k)` with a non-ALU index def (load / intrinsic /
    phi result) — over a `load_const_buf_base_addr_lvp` base.
    The slot key is (cbuf, element-0 offset, kind, S); the
    index is per-use, recorded per handle def (`dyn_idx_of`).
  - Declared-size link (`lgpu_dyn_array_size`): the dynamic
    trace is armed only when the shader has exactly ONE
    array-typed sampler/image uniform variable; its GLSL aoa
    size is N. Zero or ≥2 such variables → the chain declines
    with the pre-existing message.
  - Resolution: TEX handle srcs try the static trace first
    (byte-identical behavior for constant indices), then the
    dynamic trace; failure messages preserved verbatim. Image
    (bindless) resolution is static-only, unchanged.
  - The recorded index defs are un-forced from the plumbing
    set after resolution and the erasure invariant is restored
    by the same fixed point as the static un-force pass, so
    their producer closures materialize as ordinary values.
  - Emission (`tex_handle_value`, tex sites only): static slot
    → the param word, unchanged. Dynamic slot → base +
    idx·entry_size computed at the use, with idx ≥ N (unsigned)
    selecting the all-ones handle 0xFFFFFFFF.
  - `xlate_tex_size` declines dynamic slots (see judgment
    calls).
- `lp_lgpu_tex.c` (`lp_lgpu_tex_build_tables`): a dynamic
  image slot publishes ONE entry per element (the element's
  level-0 entry form; MS elements via the MS single-entry
  body), consecutively over the declared size; a dynamic
  sampler slot publishes one entry per element likewise. The
  slot's existing param word carries the run's first entry
  (entry·entry_size) — the "two param qwords per dynamic slot"
  of the design record are the img/samp slot pair's ordinary
  words; no new param space. Per-element capacity checks
  refuse the launch (publish decline → native fallback) past
  LP_LGPU_MAX_IMG_ENTRIES / LP_LGPU_MAX_SAMP_ENTRIES; an
  element whose level range is empty refuses the launch (a
  hole would break the run's consecutiveness).

## Judgment calls (fixer's, on the record)

1. **Sampler stride is ·16, not ·32.** The ruling's "base +
   idx·32" is the image-table instance of base + idx·(entry
   size): `LGPU_IMG_DESC_SIZE` = 32, `LGPU_SAMP_DESC_SIZE` =
   16, and the static path already writes sampler handles as
   entry·16. The dynamic sampler handle is base + idx·16 —
   the same design with the sampler table's own entry size.
2. **Out-of-range guard in the translator.** The bare
   range check in the tex consumers would let an out-of-run
   index alias the NEXT table entry when other entries follow
   the run. The emitted handle computation therefore selects
   0xFFFFFFFF for idx ≥ N (unsigned), which fails the
   alignment check of every consumer (31 mod 32 / 15 mod 16)
   and faults through the existing recorded-fault path. This
   makes the ruling's "out-of-run index faults like any bad
   handle" literally true for every index, with no new fault
   path.
3. **One entry per element.** The sample/fetch service groups
   lanes by entry and samples through the entry's dyn state
   (mip_offsets addressing inside the JIT sample function), so
   a single level-0 entry per element serves all levels — the
   same single-entry form the MS (item 2) and storage (item 3)
   publications already use. Per-level entry walking exists
   only in dquery and the descriptor-addressed store/iatom
   paths, which dynamic handles never reach (calls 4–5).
4. **dquery on a dynamic handle declines** ("tex size on a
   dynamically-indexed handle outside subset"): the run has
   no per-level entries for the query's level walk. These
   shapes decline today; no case in the 64 uses them (all 64
   are sample/fetch ops).
5. **Bindless image intrinsics keep the static trace only** —
   a dynamic chain there declines with today's exact reason;
   the image resolution loop is untouched. Storage slots
   refuse a dynamic slot defensively in the builder
   (unreachable by construction).
6. **A dynamic handle def with non-plumbing (value) uses
   declines** at the existing un-force gate, as today — the
   dynamic fallback is attempted only on the plumbing path.
7. **The index term's idx side must be a non-ALU def.** An
   ALU-computed index (e.g. an imin-clamped index) declines
   rather than risk misreading a scaled subexpression —
   `imul(imul(i,2),48)` is (2i)·48, not i·96 — as (index,
   stride). All 64 cases index with raw load results.
8. **The 18 uniform.vertex cases stay declined — at the VS
   stage gate.** `xlate_tex` gates all tex out of VS; with
   their handles now resolved, the 18 move from the
   bottoming-out reason to the vertex-stage gate (probed:
   "VS translation declined: compute intrinsic in non-CS
   stage"). They belong to the ruled separate VS family (with
   the other 36 opaque declines); their decline event count
   is unchanged (1 per case), so the declining totals do not
   grow from the reattribution.

## Directed verification (gates-dynhandles/directed/)

`dyn_check.c` + `dyn_ubo.comp` / `dyn_ssbo.comp`: a
`sampler2D tex[4]` binding with four distinct solid-color
textures; index from a UBO member (uniform class) and from an
SSBO load (dynamically-uniform class).

- Sim arm: idx 0..3 select exactly entry idx's color in both
  phases — the selection is live (LGPU-ACCT: CS translated,
  93 words).
- Out-of-range idx=7 (sim): the existing recorded fault fires
  ("CS interpreter fault"), the output word keeps its
  sentinel — no silent wrong-entry read — and the process
  completes normally.
- Native arm control (phases U/D): identical selections —
  harness sound. (Phase X is sim-only: descriptor-array OOB
  is undefined in native Vulkan.)

## Gates (final build)

- 64-set: 64/64 verdict Pass. 46 compute cases decline→
  Pass-on-LGPU (declines 1+ → 0); 18 uniform.vertex cases
  Pass with the VS stage-gate decline (call 8), each
  explained. Executed DIVERGED 0.
- Regress 6,407: identical to the gates-sparse run (verdicts,
  decline counts, decline kinds, translated flags — 0 diffs).
- Declining differential vs the post-sparse baseline:
  16,048 → 16,002 events / 14,393 → 14,347 cases. Cases
  grew: 0. Cases shed: exactly 46, all opaque_type_indexing
  (the 64-set's compute cases). Verdict flips: 2, both
  Fail→Pass at 0 declines on both sides
  (verify_interpolation / verify_location
  samples_1_invariable) — the documented pre-existing
  instability pair; no Pass→Fail flips. Run summary:
  146,027/146,027 cases, no-verdict 0/0.
- Demo gates: all six byte-exact (triangle c04b34ff, texquad
  0904bd97, Mandelbulb e05bda4d, SAXPY 9b86fc53, reduce
  62778836, rtquery dd9cc4b6).
- Block chain run_m5.sh solo from cold: ALL GREEN
  (M0–M5 gate runs passed; a stale /Local/chenpeng/m4-runs
  was moved aside first, per the standing note).
- LGPU_ACCT clean (unattributed 0/0 in every run summary).

## Commits (local, NO pushes)

- mesa-lgpu: the three files above (hash in the landing
  RESUME, /Local/chenpeng/gates-dynhandles/RESUME.md).
- lgpu: this record.
- riscv-isa-sim: no change (fb2fb1b). Spike has no
  publish/table-build surface; the dynamic-handle computation
  is translator-side and its tex execution consumes ordinary
  handles, so no Spike change is needed.
