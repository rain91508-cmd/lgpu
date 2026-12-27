---
kind: landing
date: 2026-12-14
topic: gates-minlod
queue-id: none
blocks: []
supersedes: []
---

# Gates stream item 1 -- tex min-lod operand (370 firm cases)

Landing record, 2026-12-14. Ruling (user, 2026-12-14, option A):
the min-lod presence channel is the tex aux bit 1, repurposed.
The bit was pinned as TEX_AUX_DST2 ("destination spans a second
bank"), a case that cannot occur for tex -- every result is at
most 5 slots inside the one destination bank -- and it had zero
consumers in any executor. It is now TEX_AUX_MINLOD: for the
sampled forms (sample / sample_lod / sample_bias and the stex
mirrors), aux bit 1 set means a min-lod operand is staged in the
canonical slot order (after the comparator, before the offsets,
per the slot table). Gather's aux is the component selector and
is untouched; shaders without a min-lod source stage exactly as
before with the bit clear.

## Changes

lgpu:
- isa/lgpu_isa.py: TEX_AUX_DST2 renamed TEX_AUX_MINLOD (= 2) with
  the history recorded at the pin; the header aux paragraph, the
  rd-field comment and the enc_tex docstring amended to the
  per-form scoping. docs/LGPU_SPR_RV32_Design.md S2.1 amended to
  match (the ISA spec never named the bit; no change there).
- tools/gen_enc_h.py emits LGPU_TEX_AUX_MINLOD; lgpu_enc.h
  regenerated -- md5 0eab6172e230627987bfa4d4aefc0dcd, identical
  in all three live copies (tools/, blocks/sh/, fork llvmpipe/);
  the header diff vs Landing 3 is the aux comment + the define.
- blocks/sh/lgpu_sh.c: the SPR JIT-rows comment records that
  min-lod joins the comparator and the texel offsets as operands
  the S6 fabric record does not carry (see judgment call 1).
- blocks/checker/tex_block_diff.py: the checker shares the S3
  case table; it now reads the optional 7th case field and skips
  min-lod cases with a printed SKIP (judgment call 1).

mesa-lgpu (translator + tex service):
- lp_lgpu_nir.c xlate_tex: the nir_tex_src_min_lod case stages
  the operand in its ruled slot and sets LGPU_TEX_AUX_MINLOD,
  only when the source is present; a min-lod source on a
  non-sampled form (gather/fetch/load) declines ("tex min-lod
  src on non-sampled op") instead of being dropped.
- lp_lgpu_tex.h/.c: the sample entry point takes the staged
  min-lod end to end -- the lp_lgpu_sample_fn typedef and the
  JIT wrapper gain the min_lod vector parameter, the sampler
  key sets LP_SAMPLER_MIN_LOD, and lp_build_sample_soa_code
  receives the per-lane values instead of NULL (the native
  mirror is lp_texture_handle.c). The op impl derives the flag
  from the aux bit for the sampled forms; the offsets slot
  derivation shifts by one when it is set -- the offsets +
  min-lod layout ambiguity that stopped the first attempt is
  resolved by the bit, not by value probing.
- lp_lgpu_nir.c tex_stage alloca: created lazily at the first
  tex-class op, positioned before the entry block's terminator
  (Landing 3 residue repair; see judgment call 4).

riscv-isa-sim (Spike):
- xlgpu.cc tex_sample_exec: the old DST2 rejection is removed
  (it was the bit's only consumer anywhere). When the flag is
  set, the operand at slot 2 (sample) or slot 3 (sample.lod)
  floors the lod AFTER the sampler-state clamp -- the order
  gallivm's lod selector applies. This model's scope is the two
  non-shadow forms; it stages no comparator, so its slots are
  the canonical ones for that scope.
- Directed suite extended: the case tuple gains an optional
  min-lod field (oracle floors after the clamp; harness stages
  the operand under MINLOD-flagged words). Five new cases: the
  clamp live on sample, on sample.lod, and on a NEAREST-mip
  sampler; a fractional trilinear floor; and a below-lod floor
  that must change nothing. TEX S3: ALL PASS, 43/43 bit-exact
  (38 prior + 5 new); STEX ALL PASS; SPR ALL PASS. The stex
  path shares tex_sample_exec, so the bit is covered there by
  construction. (Pre-existing wart, untouched sources: forcing
  a rebuild of tex_illegal_*.elf fails in clang register
  allocation; the prebuilt elfs were used and pass.)

## Gates (final build)

- Firm set: 370/370 Pass, 0 declines, every case translated.
  The set is 234 tex_src_outside + 136 sparse_tex_outside; the
  sparse subset carries the realized offsets + min-lod shape,
  so the slot derivation is exercised on exactly the layout
  that was ambiguous without the bit.
- Regress 6,407 vs the Landing 3 baseline: 0 verdict changes,
  0 declines.
- Declining 146,027 vs Landing 3: declines 18,670 -> 18,272
  events (cases 15,847 -> 15,449); the -398 is the 370 firm
  cases plus 28 relatives whose only remaining decline was the
  same source in a shared shader. No case gained a decline.
  Verdict changes 4, all instability class: three
  multisample.sample_rate_a2c Pass->Fail and
  zero_initialize_workgroup_memory.max_workgroup_memory.128
  Fail->Pass; all four pass 3/3 in isolated re-probes.
  Executed DIVERGED 0; LGPU_ACCT clean (unattributed 0/0 in
  every run).
- Demo gates byte-exact: triangle c04b34ff, texquad 0904bd97,
  Mandelbulb 800x600 e05bda4d, SAXPY 9b86fc53, reduce 62778836,
  rtquery dd9cc4b6.
- Block chain run_m5.sh from cold: ALL GREEN (M0/M1 gates, M1
  checker, ALL M2/M3/M4/M5 GATE RUNS PASSED, rtquery
  pixel-exact); the TEX checker prints its 5 min-lod SKIPs.

## Judgment calls

1. Block-side min-lod EXECUTION is not implemented. The S6
   fabric tex record (1,408 B) has no min-lod field; carrying
   the operand block-side means amending that pinned record --
   the same documented deferral class as the comparator and
   the texel offsets, which the record likewise does not carry.
   The block TEX sample path passes the aux word through, so
   the bit is harmless there; the block checker skips the five
   directed min-lod cases with a printed SKIP line each.
2. Spike's operand application order (after the sampler-state
   clamp) mirrors gallivm, whose lod selector applies the
   operand max() last; the fork service delegates to that same
   selector, so all three executors agree by construction.
3. A min-lod source on a non-sampled NIR tex op declines in
   the translator rather than being silently dropped: NIR only
   produces the source on sampled ops, so a decline is a
   canary, not a behavior change.
4. Landing 3 residue repaired en route: begin_block created
   the tex_stage alloca unconditionally, putting a 96-byte
   frame on every shader since the Stage-6 staging fix; the
   M1 Spike checker (whose endpgm returns via ra, skipping any
   epilogue) has failed on framed bundles ever since -- L3's
   ALL GREEN block-chain verdict predates the fix (Stage 5)
   and the chain was not re-run after it. Proven by bisect: a
   pristine Landing-3-tip build emits the same 18-word /
   frame-96 bundle. The alloca is now created lazily at the
   first tex-class op; tex-free shaders are back to frame 0.
   FIRST PLACEMENT WAS WRONG and is corrected here, not
   hidden: positioning with LLVMPositionBuilderAtEnd appends
   after a completed entry block's terminator, so a tex op
   first reached under control flow produced invalid IR and
   the LLVM backend segfaulted in codegen. The small sets did
   not catch it (their tex ops sit in block 0); the full
   declining re-run did (4,286 process deaths, first
   misattributed to box load and a reboot). Final placement:
   before the entry block's terminator when it has one. The
   contaminated declining run was discarded in full and
   re-run clean (no verdicts lost: summary no_verdict 0).

## State

Local commits only, one per repo on the Landing 3 tips; no
pushes. Working state and run data:
/Local/chenpeng/gates-minlod/ (RESUME.md, firm370.txt, runs/).
