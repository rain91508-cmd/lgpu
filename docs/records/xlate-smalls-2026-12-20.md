---
kind: landing
date: 2026-12-20
topic: xlate-smalls
queue-id: none
blocks: []
supersedes: []
---

# Xlate smalls — B-SIZE + B-FSSMALL + B-IMG64 + B-ALU landing record (2026-12-20)

One item, four bundles, ruled as one item 2026-12-20. Landed on the
B-DERIV+B-TXD stack as mesa lgpu-sim `f5ac8a7`, lgpu master `126517d`,
spike lgpu-dev `80ac052` (all local, unpushed). Phase-0 re-census
reproduced the union exactly: **2,282 cases / 2,462 events** (B-SIZE
560/560, B-FSSMALL 300/300, B-IMG64 1,064/1,064, B-ALU live 358
cases / 538 events; 23 of scoping's 381 ALU cases already translated
by RT-publication/B-F64).

## B-SIZE — mechanism

`nir_intrinsic_get_ssbo_size` (lp_lgpu_nir.c:6114) reads the bound
the diverged-61 publication already publishes (descriptor record
num_elements / param-block size words, via the stage's ssbo_base
bound_out) and applies `robust_limit(bound, 8, true)`, which at
bit_size 8 is the identity — matching native `visit_get_ssbo_size`
(lp_bld_nir_soa.c), which returns num_elements raw. No bound
published → named decline ("get_ssbo_size: no bound published").

## B-FSSMALL — mechanisms

- **demote_if (139)** — a NIR pass `lgpu_lower_demote_if`
  (lp_lgpu_nir.c:9353) rewrites demote_if on the lowered clone to
  `if (cond) { demote; }`, so the discard flows through the
  translator's nir_if setrecon machinery. The intrinsic case in the
  emitter is now a defensive decline ("demote_if survived
  lowering"). See judgment call 1 for why the first construction
  (a raw LLVM CondBr diamond) was wrong.
- **interp_deref_at_centroid (69)** — emitter case at
  lp_lgpu_nir.c:3640, evaluating the deref at the centroid offsets
  the FS launch already publishes.
- **load_sample_mask_in (64)** — translator reads the new stage CSR
  `lgpu.samplemaskin` (lp_lgpu_nir.c:6550-6554). The FS shim serves
  it (lp_lgpu_fs.c:255) from `csr.sample_mask_in[lane]`, filled at
  lp_lgpu_fs.c:3002 from `covered_in`, whose source is
  `prog->fs_post_depth_coverage ? group_mask : cov_mask`
  (lp_lgpu_fs.c:2942): layout(post_depth_coverage) variants get
  post-ZS coverage; the per-sample tier serves only the iteration's
  own sample bit (masked to `1<<iter_sample`), which the bit_count
  population enforces (popcount == 1 at minSampleShading 1.0).
  `fs_post_depth_coverage` is a new prog field (lp_lgpu_nir.h:211)
  set from `nir->info.fs.post_depth_coverage`. Centroid offsets
  still use the pre-depth cov_mask.
- **load_sample_pos (24)** — translator select-chain over a
  translate-time table of ≤16×2 f32 immediates indexed by the
  SAMPLEID CSR (lp_lgpu_nir.c:6561). The table is published from
  lp_state_fs.c (install sites :4011/:4118, cleared :4020/:4127)
  via `lp_lgpu_translate_set_fs_sample_pos()` (lp_lgpu_nir.c:94);
  the resolver is shared with `lp_lgpu_fs_prepare`, so sim == native
  by construction.
- **shader_clock (4)** — see the CSR amendment below.

## CSR amendment — an ISA-surface judgment call made inside this item

Three stage CSRs were added: `lgpu.samplemaskin` 0x8DB,
`lgpu.clock.lo` 0x8DC, `lgpu.clock.hi` 0x8DD.

- shader_clock's truthful source: native returns
  `os_time_get_nano()` — host CLOCK_MONOTONIC nanoseconds
  (lp_bld_init.c:471 maps the gallivm time hook to it). The sim
  serves the same call live via csr_read; no fabricated or frozen
  value. The translator reads lo then hi (lp_lgpu_nir.c:6579-6585),
  an order that is provably monotonic. Spike's
  `xlgpu_clock_csr_t` (xlgpu.cc:108-114) reads
  `clock_gettime(CLOCK_MONOTONIC)`; registrations at
  xlgpu.cc:1255-1260, `g_samplemaskin` at :325.
- Consistency, verified post-change: `lgpu_enc.h` md5
  `7099d7910e95c72508fd54f6d79b0651` identical in all three copies
  (mesa llvmpipe, lgpu/tools, lgpu/blocks/sh; pre-item
  `cd163142dfb98a9d869f15bffcc10aae`). `tools/gen_enc_h.py`
  regenerates `tools/lgpu_enc.h` byte-identically (diff clean).
  isa/lgpu_isa.py:95/120/121, gen_enc_h.py:215-216 and
  lgpu_enc.h:229-231 carry the same 0x8DB/0x8DC/0x8DD mapping.

## B-IMG64 — two layers; the second was the real defect

All 1,064 cases are CS, reason "image load dest outside subset".
Pre-item, 1,056 cases recorded translated=2 (a companion shader
translated) and 8 recorded translated=0 (extend_operands_spirv1p4
r64 read/write ×6, nontemporal_operand r64 ×2). The companion
decline on the 1,056 was the image shader itself — one decline
event per case, this bundle's own reason; no other bundle's reason
is involved.

- **Layer 1 — translator gate.** NIR models every image load's
  result as a vec4, so R64 loads consumed whole arrive as a 64x4
  def (64x5 sparse) while the gate in
  `xlate_bindless_image_load` (lp_lgpu_nir.c:4815) admitted only
  `bit_size==64 && ntexel==1`. Native semantics: `visit_load_image`
  (lp_bld_nir_soa.c:4336) — the R64G64B64A64 override at :4369-4373
  changes only the value type; `lp_build_fetch_rgba_soa` fills per
  the R64 descriptor swizzle {0, SWIZZLE_0, SWIZZLE_0, SWIZZLE_1},
  so the native 64-bit vec4 result is **(texel, 0, 0, 1)**, sparse
  residency to component 4. Fix: gate widened to
  `bit_size==64 && ntexel<=4`; comps[0] keeps the bank-pair
  packing, comps[1..ntexel-1] are i64 constants (0, and 1 for
  c==3), bitcast to f64 when is_float; sparse residency unchanged.
- **Stop-rule episode.** The layer-1 fix alone was run before
  landing: declines went to 0 everywhere but **916 cases executed
  and Failed** (912 with translated=3, 4 with translated=1; 148
  Pass). The shape was stopped and diagnosed, not landed.
- **Layer 2 — the tex service truncated 64-bit channels.**
  `lp_lgpu_tex_build` calls `lp_build_sample_soa_code` with i32
  out rows; at the end of that function (lp_bld_sample_soa.c
  ~:3965) every non-float texel channel with
  `texel_type.width == 64` is LLVMBuildTrunc'd to 32 bits.
  Channel 1 of an R64 fetch is the descriptor-swizzle duplicate
  of channel 0, so the translator's (lo, hi) pair assembly
  received (lo, lo) — the high word of every R64 texel fetched
  through the service was lost. Latent until now: no 64-bit image
  load had ever executed through the service (all declined at the
  gate; R64 cannot be sampled; iatom/store use direct addressing
  and were already correct). Fix, at the source in the LGPU-owned
  file only (gallivm untouched): a direct service path
  `lp_lgpu_tex_load64` (lp_lgpu_tex.c:1239, dispatch :1406)
  mirroring the store/iatom addressing — handle names the view's
  first level entry; the staged lod selects the level entry
  (clamped to the view's range; entries published per level
  consecutively); cube_array folds cz = face + 6·layer (the
  store's convention); MS entries take the sample index from the
  lod slot; sparse entries resolve via `lp_lgpu_sparse_texel`
  (unbound → texel 0, residency 0 at slot 4 for stex; plain form
  on a sparse entry reads zero; stex on a plain entry reports
  all-resident 1); out-of-range reads the (0,0,0,1) fill; the
  dest bank gets (lo, hi, 0, 1) at slots 0..3. Pre-scan: if any
  participating lane's entry is not a 64-bit-channel format, the
  op falls through to the existing gallivm sample path unchanged;
  malformed handles fault as in the other paths.

## B-ALU — mechanisms (all lp_lgpu_nir.c)

ffract (:7145, :7518 — the f64 form rides the B-F64 path),
f2i64 (:7340), b2f16 (:7044/7053),
unpack_64_2x32_split_y (:7818), bitfield_reverse (:7720),
umul_high/imul_high (:7772-7773), find_lsb (:7735).

### Residual 1 — find_lsb: root-caused and fixed

The 16 `findlsb.*_compute` rows declined with kind=codegen,
translated=0. A single-case LGPU_DEBUG=1 run printed
"lp_lgpu: .rela.text present (relocations)" on both codegen
attempts. Measured with the deps LLVM `llc` at the translator's
exact config (riscv32-unknown-elf, generic-rv32,
+m,+a,+zfinx,+zdinx,+zhinx,+zhinxmin,+zacas,-c, static, small;
-O2 and -O0): `llvm.cttz.i32` lowers to a de Bruijn table lookup —
an `lbu` from `.LCPI0_0` via R_RISCV_HI20/R_RISCV_LO12_I
relocations in .rela.text → codegen rightly rejects it
(relocation-free text contract). `llvm.ctpop`/`ctlz`/`bitreverse`
expand to pure shift/mask networks with no undefined symbols,
which is why find_msb/bit_count/bitfield_reverse never hit this.
Fix: find_lsb constructs the count as `ctpop((a & -a) - 1)` via
llvm.ctpop (:7751; the comment at :7743-7746 records the de
Bruijn/.rela.text reason), keeping the is_zero→−1 blend. For
a==0 the expression yields the width and the blend replaces it
with −1.

## Judgment calls (diagnosis fixes landed inside this item)

1. **demote_if lowering.** The first construction emitted a raw
   LLVM CondBr diamond around emit_kill; it bypassed the
   translator's nir_if setrecon machinery, so the warp ran under
   an eroded mask with deferred lanes' registers frozen, and the
   post-demote quad shuffle (xlate_deriv) read stale values —
   the 5 `*_deriv` demote cases Failed executed. Replaced by the
   NIR pass above; the directed demote population then passed
   139/139.
2. **Warp-splitting select defect** (emit_ftrunc32 :1525,
   emit_ffloor32 :1655). LLVMBuildSelect on these paths lowered
   to divergent branches without setrecon and corrupted later
   quad shuffles. Both now use emit_blend_int bit blends.
3. **Killed-lane AMO fault** (both interp copies). A killed
   lane's suppressed AMO read faulted at mem_check on
   out-of-range addresses. It now takes the ruling-A miss rule
   (in-range reads the current value; out-of-range reads 0 — the
   robust-atomic result for an access that is never performed).
   Soundness, from the fork interp (lp_lgpu_interp.c, case 0x2F;
   the blocks/sh copy is structurally identical): the header
   comment (~:1225) states "Killed lanes lose the side effect,
   like stores: they read the current value and issue no
   request." The killed-lane branch (:1266) contains only
   `load_mem(..., lane_dead=true)` reads (:1276, :1281) forming
   `old` — no store, no atomic_op. The only memory-modifying
   calls, `w->atomic_op(...)` at :1295 (CAS) and :1298 (plain),
   sit in the non-killed else-branches, each gated by the
   preceding `else if (!mem_check(...)) FAULT();` (~:1290).
   After the branch, only the lane's own rd register(s) are
   written. A killed lane therefore still cannot modify memory;
   only its suppressed read changed. The interp also gained a
   `LGPU_CSR_HELPER` read (:1627; helper state = born-dead ∪
   killed-so-far) serving IsHelperInvocation after demote.

## Yields — realized vs the phase-0 re-census

Full yield: 2,282/2,282 cases, 2,462/2,462 events. Directed runs
on the final build, all Pass executed with 0 declines: B-SIZE
560/560, B-FSSMALL 300/300, B-ALU list 381/381 (the live 358 plus
the 23 already translated by RT-pub/B-F64), B-IMG64 1,064/1,064.
No named leftovers inside the item: both residuals the brief
carried (findlsb codegen; the IMG64 companion decline) are closed
above.

## Verification (final build)

- Full local differential vs derivLand (succgates universe,
  146,027 cases; runs/smallsLand vs runs/derivLand, wall 8,029 s,
  no_verdict_marked_crash 1 in both): declines 3,673 → 1,391
  cases / 3,881 → 1,419 events — the delta is exactly the union
  (2,282 cases / 2,462 events). Decline-increased cases 0; no new
  decline kinds (xlate 3,669 → 1,387 cases / 3,877 → 1,415
  events; variant_cbuf_format 4 → 4 untouched). The remaining
  1,391 declining cases are the standing other-bundle populations
  (B-VSMEM and below).
- Deterministic Pass→Fail 0. The 21 Pass→Fail transitions are
  all multisample-family (18 multisample_shader_builtin
  sample_id/sample_position/sample_mask, sample_locations_ext
  verify_location.samples_4_packed_invariable, sample_rate_a2c
  dynamic/static) and **all 21 Pass on solo reprobe**
  (xlate-smalls/runs/reprobe21) — the standing MS-instability
  class. Fail→Pass 7: the 4 fragcoord_msaa ledger cases plus 3
  MS-family flips (std_sample_locations
  verify_location.samples_1_invariable, fll sample_id
  128_128_1.samples_4, linked_spirv multisample.3d samples_4).
  Fail→Fail 4 (fll sample_id 128_128_1.samples_4, fll
  write_sample_mask.1_samples, monolithic sample_id
  137_191_1.samples_4 and .samples_8) and Crash→Crash 1
  (cooperative_matrix khr_a subgroupscope spacetodepth) are
  pre-existing and unchanged. Post-run executed-Fail set = 25,
  all multisample-family: executed DIVERGED 0 outside the
  standing ledger + MS-instability + the 4 fragcoord (which
  Passed this run). No verdict movement in atomic-using
  populations beyond the accounted MS flips — the AMO fix's
  differential half of the soundness check.
- Regress suite (6,407): all Pass, 0 declining.
- Goldens byte-exact (two rounds): tri/triangle.png
  c04b34ff919861e468cd9fe3f76f9df9, tex/texquad.png
  0904bd97202d8cf4efd65d78a6eb52ac, fractal/out.png
  e05bda4d9a7a777bad0faebfe7f19f98, saxpy/saxpy_out.bin
  9b86fc537969567a8d61a55fa7b00633, reduce/reduce_out.bin
  62778836f7f40cf0cc601b0327130c1c, rtquery/rtquery.png
  dd9cc4b60f89f4252fea3680d620ca70.
- Block chain run_m5.sh SOLO from cold (stale m4-runs/m5-runs
  moved aside): ALL M5 GATE RUNS PASSED, rc=0.
