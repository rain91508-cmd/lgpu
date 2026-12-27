---
kind: landing
date: 2026-12-15
topic: gates-msstride
queue-id: none
blocks: []
supersedes: []
---

# Gates stream item 2 -- MS image per-sample stride (314 cases)

Landing record, 2026-12-15. Ruling (user, 2026-12-14, grill
item 6 option A): publish the per-sample stride in a side table
alongside the image entries, mirroring the img_entry_samples[]
precedent; interpreter addressing adds sample_index x stride;
the block table build mirrors the side carriage. No descriptor
format change; the frozen 32-byte S6 contract is untouched.

The defect: llvmpipe lays multisample images out as full
per-sample planes and keeps the plane size in
lp_jit_image.sample_stride; lp_lgpu_tex_build_tables never
published it, so every translated MS image op addressed sample
0's plane for every index (loads, stores, atomics), and the
translator declined MS image ops outright outside the fetch
form. The 314-case set is the 2026-12-14 re-census set
(families-current.json key 'ms'), reconstructed exactly:
84 image.load_store_multisample + 226 pipeline multisample
storage_image + 2 texture.multisample atomic + 2
invalid_sample_index. All MS shapes are 2D / 2D-array.

## Changes

mesa-lgpu (translator + tex service):
- lp_lgpu_tex.h: the tex context gains
  img_entry_sample_stride[] beside img_entry_samples[].
  Convention: the true per-sample byte stride for MS entries,
  0 for single-sample entries, so sample x stride is 0 and
  single-sample addressing is byte-identical in behavior.
- lp_lgpu_tex.c table build: the side array is filled at all
  three publication sites (storage images from
  lp_jit_image.sample_stride when num_samples > 1; sampled MS
  textures from mip_offsets[LP_JIT_TEXTURE_SAMPLE_STRIDE];
  regular per-level entries 0). MS storage entries also get
  the fetch-state encoding a sampled MS texture carries
  (last_level = num_samples, SAMPLE_STRIDE mip slot), so
  tex.load's existing gallivm MS detection and per-sample
  addressing fire for storage images exactly as for txf_ms.
  lp_lgpu_entry_base_va takes an extent floor so an MS entry's
  registered region covers every sample plane.
- tex.store / tex.iatom: the address gains
  sample x img_entry_sample_stride[entry], the sample index
  read from source-bank slot 3 (judgment call 1). An
  out-of-range sample index is discarded exactly like an
  out-of-range coordinate -- the store skips the lane, the
  atomic drops the RMW and reads back 0 -- mirroring the
  out_of_bounds predication gallivm applies to the same
  accesses on the fetch/load path (judgment call 2, with the
  bound rule of judgment call 4).
- lp_lgpu_nir.c: the MS decline in image_op_common is removed.
  Image load stages the sample operand in the level/sample
  slot for MS (slot table S4: the descriptor decides which
  the slot carries); image store and image atomic gain the
  2D-shaped MS dim case and stage the sample at slot 3. An MS
  store with a nonzero constant lod declines: an MS image has
  one level and one published entry, so the handle-offset-by-
  lod convention would name another image's entry.

lgpu (block side, carriage only):
- blocks/host/lgpu_mem2.c and lgpu_mem4.c stage a uint32 side
  array immediately after the S6 image table (all zeros --
  block scenes are single-sample) at GPU offset
  LGPU_GPU_OFF_IMGTAB + img_table_bytes, inside the 64 KiB
  window before the sampler table; blocks/common/lgpu_m2.h
  pins the position convention next to lgpu_img_desc. The S6
  bytes are untouched. Block TEX does not consume the array:
  block TEX addresses MS images nowhere (its subset is the
  sample/gather/fetch forms; load/store/iatom are outside it,
  and dquery.samples faults block-side -- item 11 territory).
  Carried anyway per the ruling, stated plainly.
- blocks/checker/tex_refd.c: caller repair, see judgment
  call 3.

riscv-isa-sim: no change. Spike's tex scope is sample /
sample_lod on 2D non-MS images and its iatom traps as
reserved; it addresses MS images nowhere, so there is no
lockstep surface.

The interpreter copies (blocks/sh/lp_lgpu_interp.c and the
fork's) need no change: neither computes texel addresses;
all MS addressing lives in the tex service and gallivm.

## Directed verification

The dEQP load_store_multisample cases write distinct values
per sample and read them back per sample, so a zero or wrong
stride aliases the planes and fails: 10/10 directed forms
Pass (2D and 2D-array, samples_4/8, uint/unorm/sfloat), both
texture.multisample atomic storage_image cases Pass, and
both invalid_sample_index cases Pass (writes to an invalid
sample index discarded, per the test's own contract). A
sample-0 control and single-sample controls are covered by
the regress set (0 changes) and the buffer/single-sample
families in the declining run.

## Gates (final build)

- 314 set: 314/314 Pass -> Pass, every case translated,
  executed DIVERGED 0. 298 cases fully cleared. The
  remaining 16 (monolithic + shader_object_unlinked_spirv
  flavors, r8g8b8a8_unorm) keep exactly one decline each:
  the FS variant gate (lp_lgpu_fs_variant_supported rejects
  multisample variants) -- gates item 10's population,
  pre-existing and out of this item's scope; their CS (MS
  image) decline is gone.
- Regress 6,407 vs the min-lod baseline: 0 verdict changes,
  0 declines.
- Declining 146,027 vs min-lod: declines 18,272 -> 17,873
  events (cases 15,449 -> 15,177). Verdict changes 3, all
  Fail -> Pass (multisample.sample_rate_a2c, the documented
  instability family; the first declining run flipped three
  the other way). Executed DIVERGED 0; LGPU_ACCT clean
  (unattributed 0/0). Decomposition: inside the 314 set,
  events 442 -> 42; outside the set, exactly one case's
  count changed (+1 'publish' event on a sparse atomic
  case), and that case reads at its baseline count (3) in
  isolation. The in-set residual reads 42 in the full run
  vs 16 in the set run: the other 30 attributions are the
  remaining pipeline flavors of the same r8g8b8a8_unorm
  family -- the FS-gate decline is logged once per process
  at first variant creation and attributed to the case in
  whose window creation happens, so chunk composition
  moves it between flavors. One mechanism (item 10), 46
  case-attributions across both runs.
- Demo gates byte-exact: triangle c04b34ff, texquad
  0904bd97, Mandelbulb 800x600 e05bda4d, SAXPY 9b86fc53,
  reduce 62778836, rtquery dd9cc4b6.
- Block chain run_m5.sh from cold: ALL GREEN (M0/M1 gates,
  ALL M2/M3/M4/M5 GATE RUNS PASSED, rtquery pixel-exact).
  Attempt note: one run under concurrent declining-run
  load (load average ~21) failed at the M5 comp5_gfx step
  with an rtquery segfault after a CS translation; the
  solo cold re-run on the same build is fully green, as
  was the earlier solo run, and the demo rtquery gate is
  byte-exact on this build. The solo cold run is the
  verdict of record.

## Judgment calls

1. Store/atomic sample index rides source-bank slot 3. The
   slot table names no sample slot for these forms, but the
   code pins it: both translators already staged 0 there,
   neither service read it, MS shapes are 2D/2D-array only
   so coordinates plus the folded layer occupy slots 0..2,
   the data/value anchor at slots 4..7 is untouched, and
   slot 3 is the post-coordinate scalar position -- the
   role S4 gives the sample index for fetch/load. Non-MS
   ops stage 0 there as before and the published stride is
   0, so pre-existing behavior is byte-identical.
2. Out-of-range sample discard in tex.store / tex.iatom
   (found by the directed set: the first build segfaulted
   on texture.multisample.invalid_sample_index, whose
   contract is 'writes to invalid sample indices should be
   discarded'). Gallivm predicates the same accesses on
   the fetch/load path; the manual paths now mirror it.
3. tex_refd caller repair (min-lod residue, found en
   route): tex_refd.c called lp_lgpu_sample_fn with 6
   arguments; the typedef has taken 7 since the min-lod
   landing added min_lod. The blocks Makefile rule for
   refd does not depend on the fork header, so the stale
   binary survived the min-lod chain run; this landing's
   lgpu_m2.h edit (a listed dependency) forced the
   rebuild that exposed it. The call now passes NULL
   min_lod -- the daemon never sets the min-lod sample
   key, so the parameter is inert there.
4. The discard bound treats a published sample count of
   0 as 1 (found by declining run 1: 1,822 Pass -> Fail
   across the buffer image load/store and atomic
   families). lp_jit_image_from_pipe sets num_samples =
   res->nr_samples, which is 0 for buffer resources, so
   img_entry_samples is 0 for buffer entries and a naive
   bound discarded every buffer store lane and dropped
   every buffer atomic. A non-MS resource has exactly one
   sample plane; the bound now reads max(count, 1) in
   both manual paths. The publication itself is NOT
   normalized -- dquery.samples on storage images keeps
   its pre-existing answers; that is outside this
   landing's scope. Declining run 1's verdicts stand in
   the working state as the regression catch; the gate
   of record is run 2 on the fixed build, and the 1,822
   cases plus the directed set were verified Pass -> Pass
   with baseline decline counts before the re-run.

## State

Local commits only, one per changed repo on the min-lod
tips (mesa-lgpu and lgpu; Spike unchanged); no pushes.
Working state and run data:
/Local/chenpeng/gates-msstride/ (RESUME.md, set314.txt,
runs/: directed2, set314b, regressb, verify1, declining2).
