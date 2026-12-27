---
kind: landing
date: 2026-12-16
topic: gates-fsms
queue-id: none
blocks: []
supersedes: []
---

# Gates item 6 -- FS multisample variant gate (account -> census -> open)

Ruling: user, 2026-12-14, grill item 10 option A -- first add
variant-kind accounting to the FS gate, census the true population,
then extend the FS shim contract to accept MS variants, threading
the sample state. The count lands in this record, before and after.

## The gate before this item

lp_lgpu_fs_variant_supported (lp_lgpu_fs.c) refused every variant
outside a single-sample, single-RGBA8, no-depth, no-blend envelope,
and emitted NO accounting: the decline census's one blind spot. A
second silent refusal at the install site attempted translation
only when key->coverage_samples == 1.

## Phase 1 -- accounting (no behaviour change)

The gate is refactored into lp_lgpu_fs_variant_reasons(): one bit
per tested condition, named after the key field;
supported() == (reasons == 0), capture-mode relaxations included,
so the accounting mirrors the gate exactly.
lp_lgpu_fs_variant_acct_declined() emits one LGPU-ACCT line per
failing condition (kind=variant_<field>) from the single emission
point at the main install site in lp_state_fs.c; the coverage==1
refusal was accounted in place as variant_coverage_samples.

## Census (Phase-1 build; the before population)

Universe A -- the 146,027-case declining universe, sim arm:
8,156 cases carry variant declines, 328,262 variant events.
Non-variant decline events total 14,194 -- exactly the fbfetch-era
baseline, confirming Phase 1 changed no behaviour; 6,941 universe
cases had ONLY variant declines (invisible in the baseline's
13,938 declining cases: 13,938 + 6,941 = 20,879 = census cases
with any decline event).

  kind (A): events / cases
  variant_cbuf_samples        54,877 / 5,824
  variant_multisample         53,786 / 5,818
  variant_nr_cbufs            51,111 / 4,291
  variant_cbuf_format         48,063 / 5,812
  variant_colormask           39,111 / 4,660
  variant_zsbuf               38,474 / 3,781
  variant_depth               29,032 / 2,912
  variant_blend_enable        13,598 / 1,678
  variant_blend_alpha_to_coverage 171 / 166
  variant_blend_logicop           16 / 16
  variant_occlusion               23 / 19

Universe B -- the masked population: 57,899 tranche cases outside
universe A whose names mark MS involvement, sim arm on the Phase-1
build: 6,334 cases carry variant declines (variant_cbuf_samples
6,062 cases; variant_multisample 6,042). These cases sat in the
pass set, counted translated while their fragment stages ran
natively -- the tex.samples population among them (the documented
24 texturesamples + 6 fragdepth floor) is the visible tip.

Phase-2 target set = cases whose ONLY refusals are the MS-envelope
kinds (cbuf_samples / multisample / coverage_samples): 1,004 from
A + 1,858 from B = 2,862 cases.

Verdict stability, census A vs the fbfetch verdict of record: 52
diffs, all but one inside the MS families (sample_id,
sample_position, min_sample_shading, sample_rate, write_sample_
mask) and bidirectional (33 Fail->Pass, 18 Pass->Fail) -- the
known MS instability family, not a Phase-1 effect (Phase 1 is
accounting-only; the bridge above is exact). The one outsider is
a texture.shadow Crash->Pass flip (the crash did not reproduce).

## Phase 2 recon -- and its correction

The recon established that llvmpipe's JIT, at min_samples == 1,
executes the FS body once per pixel under the recombined (OR)
coverage mask, with SampleID 0, SAMPLE inputs at sample_pos[0],
CENTROID inputs per calc_centroid_offsets over the full mask, and
stores replicated to every covered sample plane -- so no
per-sample execution loop was needed for that tier, and the work
was threading. The recon's premise about WHO raises min_samples
was then found WRONG while preparing the build: lvp DOES raise
it -- the lavapipe frontend (lvp_execute.c update_min_samples)
sets state->min_samples to the full rasterization sample count
whenever sample shading is on, from the pipeline's
sampleShadingEnable/minSampleShading (any fraction quantized UP
to the full count) or from the shader's own uses_sample_shading.
key->min_samples is therefore in {1, coverage_samples}, never
strictly between. Phase 2 grew a second tier (below); the stop
condition still did not trigger -- re-running the warp per sample
is threading the executor already supports.

## Phase 2 -- implementation (in the working trees; NOT yet landed)

Gate (lp_lgpu_fs.c): the cbuf_samples / multisample conditions
stop being blanket refusals. Accepted envelope: cbuf
nr_samples == coverage_samples, 1 <= coverage_samples <= 8,
min_samples in {1, coverage_samples}. variant_min_samples
counts only the strictly-between remainder (unreachable from
lvp). The install site attempts translation for every accepted
variant; the ray-query early site is relaxed identically.

Threading: the prepare channel (lp_lgpu_fs_prepare gains the
variant key) records nr_samples, min_samples, the multisample
flag, and the resolved sample-position table (standard 4x/8x
tables, key->sample_locations when enabled, {0.5,0.5}
otherwise) in thread-local state. The frag func permutes the
per-sample coverage groups out of mask0/mask1 exactly as
sample 0 was handled before. Tier 1 (min_samples == 1):
single execution under the OR-recombined mask, SAMPLEID 0,
stores replicated to every covered sample plane via
color_sample_stride. Tier 2 (min_samples ==
coverage_samples): the warp re-runs once per sample k with
sample k's coverage group as the execution mask, SAMPLEID
CSR = k, stores to plane k only, ps_invocations accumulated
per iteration; side effects re-execute per sample, as
natively. gl_FragCoord keeps the center form in both tiers
(judgment call (a), a bounded gap: closing it needs a new
pinned CSR or param word).

Interp deltas (both interpreter copies, G5): warp state gains
interp_samp_d* (uniform) and interp_cent_d*[lane]; the op
adds the mode's delta to the integer pixel coordinate before
the fma. Sample-mask OUT needs no refusal: the translator
already declines store_output to any non-DATA0 FS output
(kind=xlate, counted).

## Fix pass -- Q2 and Q3 (the target differential's fixable classes)

The first full target differential (2,862 cases) diverged on
116: 84 verify_interpolation runtime faults (Q1), 26
centroid_qualifier value failures (Q2), 2 mesh
extended-dynamic-state cases (Q3), 4 fragcoord_msaa (the
recorded (a) gap). Diagnosis classified Q1 as a PRE-EXISTING
defect merely exposed by the opening (born-dead helper lanes
load one record past a 152-byte SSBO; the native JIT performs
the same load unchecked and discards it; the interpreter
region-checks and aborts the warp) -- its fix is a
memory-model ruling, not a patch, and it is still awaited;
the Q1 load path is untouched. Q2 and Q3 were item-6 defects
and are fixed:

- Q2: the shim computed the CENTROID / AT_SAMPLE deltas
  relative to the pixel center, but the interp op's base
  point is the pixel index, so every delta-carrying
  evaluation landed exactly (-0.5,-0.5) from the native
  point. The shim now emits ABSOLUTE in-pixel positions
  (centroid partial -> sample_pos[lowest covered];
  all-covered -> 0.5; none-covered -> the absolute
  nonecovered position; AT_SAMPLE -> sample_pos[k]; both
  channels zero at coverage 1). Pinned op-level convention:
  the op evaluates the coefficient planes at interp_pix plus
  the mode's delta, add-then-fma; plain inputs take delta 0
  (the base point itself); FLAT ignores position. This is
  the native builder's own arithmetic -- lp_bld_interp.c
  adds exactly these absolute positions to its integer pixel
  offset (:449-450; calc_centroid_offsets :205-257) and adds
  no mode offset at all at coverage_samples == 1 (:431) --
  so single-sample behaviour is bit-identical, guarded by
  the regress set. (A/B-validated during diagnosis.)
- Q3: the shim never applied the state sample mask.
  lp_lgpu_frag_func now zeroes each sample's group mask when
  the state sample-mask bit for that sample is clear, gated
  on the recorded key->multisample -- mirroring
  generate_fragment, which loads and ANDs the state sample
  mask only for multisample-keyed variants (lp_state_fs.c
  :3440-3442, :3451-3477) -- placed immediately after the
  mask permute, before invocation counting and the
  stamp_mask early-out. The centroid rule reads the group
  masks after this AND, so its "covered" set includes the
  state sample mask, as native's does.

## Verification of the fixed build

- Target differential: 2,804 Pass / 58 single-run diverged
  (54 Q1 + 4 fragcoord). All 26 Q2 and both Q3 cases move
  Fail->Pass and are stable in isolated re-probes. 30 of the
  84 Q1 cases also flipped Fail->Pass in the batch run;
  isolated re-probes of 7 of them on the same build ALL Fail
  -- the documented MS instability family (51 bidirectional
  flips were recorded between two census runs), not a fix
  effect. Stable residual: the classified 88 (84 Q1 + 4
  fragcoord). No Pass->Fail movement anywhere; variant_*
  decline events 0; LGPU_ACCT clean (unattributed 0).
- Regress 6,407: 6,407/6,407 Pass, 0 diffs, 0 declines.
- Six demo gates byte-exact; block chain run_m5.sh solo from
  cold (forced rebuild) ALL GREEN.

## Q1 -- ruling A and its implementation (landing pass, 2026-12-16)

The user ruled A on the helper-lane load semantics (2026-12-16):
**an inactive-lane region miss returns zero and the warp
continues; a live-lane miss keeps the clean recorded fault,
unchanged.**

Implementation -- the load path of lp_lgpu_interp.c, BOTH copies
(G5), keyed on the interpreter's own `dead` mask (born-dead at
launch via initial_dead, or dead by the kill op -- one mask, one
code path):

- load_mem() gains a lane_dead parameter. When translate() finds
  no registered region and the issuing lane is dead, the load
  returns 0 and execution continues; a live lane's miss records
  the clean fault exactly as before. The forgiveness is scoped
  to the region check: a dead lane's load to a valid address
  reads real memory, byte-identical to a live lane's.
- The load instruction cases (integer loads; FLH/FLW/FLD) pass
  the lane's dead bit. The two non-load-instruction call sites
  pass false, deliberately: the AMO path's killed-lane emulation
  reads (atomics are outside the ruling; in the fork copy the
  preceding mem_check already validated the full access size,
  so those loads cannot miss) and the SPR push/pop path (its
  participating set already excludes dead lanes).
- Stores are untouched: store_mem() and the killed-gate are
  exactly as before. No encoding change: lgpu_enc.h md5
  e268047bf2831059d680f4f702d66b50 in all three copies.
- Block copy form: the block interpreter's load path delegates
  range validation to the bus, so the same ruling is expressed
  against the bus range query -- load_mem() consults a new seam
  query lp_lgpu_bus_range_ok() (declared in the block interp
  header, implemented in lgpu_sh.c over lgpu_bus_range_ok) and
  returns 0 for a dead lane whose address is in no mapped space
  instead of issuing a bus load that hard-faults. A live lane
  takes the bus load, whose out-of-range hard fault is the
  block model's fault form, unchanged. The block FS runners
  seed initial_dead from the stamp mask exactly as the fork
  shim does, so the block form is live code in the chain, not
  dead code.

Directed coverage -- gates-fsms/directed/q1_check.c (+ q1_a /
q1_b fragment shaders, dyn_check pattern, sim arm):
- IA (born-dead, the Q1 shape): 2x2 render; the 4x4 stamp's 12
  helper lanes load data[100000000] (an address in no region);
  the warp completes and all 4 live pixels hold exactly the
  table values. A/B: on the pre-ruling build IA FAILS (the warp
  faults; the image stays at the clear color); on the final
  build it PASSES. (Development note: the first directed run
  used index 1000000 and phase II wrote black -- the +4 MB
  address landed inside a valid zeroed region of that launch,
  so live lanes read real zeros. The index was raised to
  100000000, whose address is in no registered region; the
  recorded fault line confirms it: "FS memory fault at pc=148:
  load at GPU 0x57d78400".)
- IB (discard-dead consistency guard): passes on both builds.
  In translated programs a post-kill load does not issue a
  region miss for killed lanes (zero fault lines from that
  shader on the pre-ruling build), so IB guards the kill path's
  consistency; it is not the ruling's proof. (The shader's phi
  form is load-bearing: the if-only discard form lowers to
  demote_if, which the translator declines, kind=xlate.)
- II (live-lane fault): a push-constant mode makes every lane
  load the missing address; the live lanes' miss faults
  cleanly -- nothing is committed (the image stays at the
  clear color, NOT black, which a wrongly-forgiven live load
  returning 0 would have written) -- and a repeat of IA
  afterwards still produces the table values (the fault is
  contained). The final build's directed run logs exactly two
  fault lines, both from this phase.
- LGPU_ACCT on the directed run: both fragment shaders
  translated (48 + 45 words), zero declines.

## Verification of the final build (landing pass)

- Target differential (2,862 cases, sim vs the targetF ref
  arm): 2,858 Pass / 4 Fail. DIVERGED vs ref = exactly the 4
  fragcoord_msaa cases (judgment call (a), below). Verdict
  changes vs the pre-item targetF sim run: 112, ALL Fail->Pass
  -- 84 Q1 + 26 Q2 + 2 Q3; nothing moved in the other
  direction. Decline kinds in the target set: xlate only
  (1,041 events, the counted pre-existing kind); variant_*
  events 0; unattributed 0 (LGPU_ACCT clean).
- Q1 stability: the 84 pass in the batch run AND in an
  isolated 84-case re-probe (84/84). Pre-ruling the family was
  54 stable-fail + 30 batch-unstable (the documented MS
  instability); post-ruling both readings agree.
- Regress 6,407: 6,407/6,407 Pass, 0 verdict diffs vs the
  fix-pass regress run, 0 decline events -- the ruling is a
  no-op for every previously passing execution.
- Six demo gates byte-exact: triangle c04b34ff, texquad
  0904bd97, Mandelbulb 800x600 e05bda4d, SAXPY 9b86fc53,
  reduce 62778836, rtquery dd9cc4b6.
- Block chain: run_m5.sh SOLO from cold after make clean
  (forced full rebuild): M5-RC=0, ALL M2 / M3 / M4 / M5 GATE
  RUNS PASSED, first attempt.
- Declining-universe final differential (146,027 cases,
  set-identical to the fbfetch-era declining2 run; final
  build): declines total 263,528 events / 20,386 cases,
  down from the census-era 342,456 events / 20,879 cases
  (gate closed, accounting on). The variant kinds
  variant_multisample, variant_coverage_samples and
  variant_min_samples record 0 events -- fully retired.
  The remaining variant events are the refusals outside
  this item's envelope (variant_cbuf_samples 28,775 ev /
  2,800 cases -- the nr_samples != coverage_samples and >8
  halves; variant_cbuf_format 48,063; variant_nr_cbufs
  51,111; variant_colormask 39,111; variant_zsbuf 38,474;
  variant_depth 29,032; variant_blend_enable 13,598;
  variant_blend_alpha_to_coverage 171; variant_occlusion
  23; variant_blend_logicop 16). Non-variant declines read
  15,154 events / 14,512 cases against the fbfetch baseline
  14,194 / 13,938, and the decomposition is exact: on the
  137,871 cases with no census variant record, non-variant
  events are unchanged at 12,967 with zero per-kind deltas;
  the entire +960 sits on the 8,156 census-variant cases
  and is 100% kind=xlate -- variants the closed gate never
  let reach the translator now attempt translation and
  decline there. No previously visible decline population
  grew; the increase is unmasking inside the opened
  population, and total declines fell by 78,928 events.
  Verdict movement vs the fbfetch run: 11 Pass->Fail = the
  4 fragcoord_msaa cases (judgment call (a)) + 7 cases that
  all Pass in isolated re-probes on the final build (4 of
  them also Pass in this landing's target batch on the same
  build; the families -- sample_position distribution,
  sample_id, sample_rate_a2c, std_sample_locations -- are
  the census-documented bidirectional flip families; the 2
  a2c cases still decline on
  variant_blend_alpha_to_coverage and never executed the
  refused shader). 45 Fail->Pass (35 are target-set members
  the gate opening fixed; the other 10 show identical
  decline/translation state in both runs -- verdict flips
  on unchanged execution). 1 Crash->Pass: the
  texture.shadow case whose crash the census already
  recorded as non-reproducing. Executed DIVERGED outside
  the ledger + documented instability + the 4 fragcoord
  (a) cases: 0. NEW DECLINE BASELINE OF RECORD (local
  instrument): 263,528 events / 20,386 cases total;
  non-variant 15,154 events / 14,512 cases (12,967 events
  on the never-variant population, unchanged).

## Dispositions and judgment calls carried into this record

- (a) fragcoord_msaa x4: the standing disposition is
  diverged-by-record. The 4 cases fail on the single
  non-unique-sample-locations line; closing the gap needs the
  per-sample gl_FragCoord evaluation (a new pinned CSR or
  param word -- an ISA-surface change outside a gates item).
  They are the ONLY divergences in the target set.
- (b) in its corrected form (see the recon correction above):
  Tier 2 executes the sample-shading-raised configuration
  per-sample; variant_min_samples counts only the
  strictly-between remainder, unreachable from lvp.
- The pinned interp convention (Q2 fix section above) stands
  as the op-level contract for the delta channels.
- Q1's pre-existing status: the opening exposed, but did not
  introduce, the helper-lane fault; ruling A changes the
  memory model at the one point the diagnosis named, and the
  declining differential (below) confirms no other family
  was hiding behind the same shape.
