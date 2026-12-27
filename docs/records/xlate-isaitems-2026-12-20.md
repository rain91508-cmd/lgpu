---
kind: landing
date: 2026-12-20
topic: xlate-isaitems
queue-id: none
blocks: []
supersedes: []
---

# xlate B-INTERPIDX + B-OUT-tail — landing record (2026-12-20)

One item, two ISA-surface bundles, landed together on the user's
ruling. Both bundles' phase-0 designs stayed inside the established
conventions (documented staging-register carriage for interp;
GFXIO free funct3 space for the outputs), so neither hit the
design-gate stop. No stop-rule shape fired: every newly
translating case executes and Passes.

## Phase-0 re-census (vs the VS-int build, declines 289 / 293)

- B-INTERPIDX: 189 cases / 189 events — interp_deref_at_sample
  159 + interp_deref_at_offset 30 (disjoint at case level; at
  least one shader carries both intrinsics and declines on the
  first).
- B-OUT tail: 78 cases / 82 events — store_output with
  non-constant offset 42 ev / 38 cases (all
  FRAG_RESULT_SAMPLE_MASK) + store_output to non-DATA0 FS output
  40 ev / 40 cases (all FRAG_RESULT_STENCIL); 0 mixed at first
  failure.
- Bundle overlap: 0 cases. Remainder of the 289: 18 msaa4
  derivative cases + 4 B10G11R11_UFLOAT_PACK32 variant holdouts
  (no reason lines; not this item).

## Encoding design as landed

### B-INTERPIDX — interp EXPLICIT mode

The interp word's fields are all committed ([24:20] mode, attr
split [19:15]+[14:12], rd [11:7]), so the evaluation point rides
staging registers by translator convention — the fbfetch
precedent, documented in the ISA spec beside INTERP_MODE_EXPLICIT
(isa/lgpu_isa.py:466 and the interp-group spec prose).

- INTERP_MODE_EXPLICIT = 0x10 (mode bit 4; previously
  reserved/must-be-0 — both interpreters faulted on it).
  enc_interp's mode range widens 0x0F -> 0x1F.
- EXPLICIT | AT_SAMPLE (interpolateAtSample): the sample index
  rides t2 (x7) — the fbfetch sample-index register. The
  executor evaluates at the launch-published sample position
  table entry k; k >= published count faults.
- EXPLICIT alone (interpolateAtOffset): the f32 offset pair
  rides t4/t5 (x29/x30) — the shfl.idx-style staging registers
  under the t6 result. The executor displaces the base point by
  the launch's center displacement first, then the staged
  offset — the native builder's add order (lp_bld_interp.c
  lp_build_interp_soa, CENTER with offsets: pix, then the
  coverage-gated 0.5 pix_center_offset, then the raw offset, as
  separate fadds feeding the same fmaf chain and perspective
  divide).
- EXPLICIT | CENTROID is an undefined combination and faults
  in both interpreters and in spike.
- Declared-qualifier AT_SAMPLE (no EXPLICIT) is unchanged (the
  launch-delta interp_samp_d* path).
- FLAT ignores the point: the translator emits the member's
  mode with the intrinsic's bits applied, and the interp's FLAT
  branch returns a0 without touching the staged operands.

New warp state (lp_lgpu_interp.h, both copies): beside
interp_samp_d* / interp_cent_d* — interp_samp_pos
[LP_LGPU_MAX_SAMPLES][2] (:341), interp_samp_count,
interp_off_cen; LP_LGPU_MAX_SAMPLES = 8 (:38, mirrors
LP_MAX_SAMPLES, lp_limits.h:67).

FS shim publication (lp_lgpu_fs.c:3076-3085), at warp setup next
to the interp_samp_d* assignment: entries are
lp_lgpu_fs_sample_pos[s] for s < nr_samples (the same table the
AT_SAMPLE delta and fbfetch draw from), count = nr_samples;
at coverage 1 the single entry is published as (0,0) and
interp_off_cen = 0 (native applies no sample/center
displacement at coverage 1 — every offset in lp_bld_interp.c is
gated on coverage_samples > 1); at coverage > 1
interp_off_cen = 0.5f.

Interpreter decode (lp_lgpu_interp.c fork :1834, blocks :2173):
EXPLICIT selects the staged point before the existing
AT_SAMPLE/CENTROID delta chain; the perspective w uses the same
moved point, as native's does.

Translator (lp_lgpu_nir.c): the deref resolution of
xlate_interp_deref_at_centroid factored into
interp_deref_resolve (:3795), parameterized by the calling
intrinsic's name so every refusal string keeps its per-intrinsic
text (the centroid handler's accounting strings are byte-for-byte
unchanged). New handlers xlate_interp_deref_at_sample (:3906)
and xlate_interp_deref_at_offset (:3936), dispatched beside the
centroid case (:6320). Modes: at_sample =
(mode0 & ~CENTROID) | AT_SAMPLE | EXPLICIT; at_offset =
(mode0 & ~(CENTROID|AT_SAMPLE)) | EXPLICIT — the intrinsic IS
the evaluation point, so the declared CENTROID bit is cleared
(it would also make the mode combination undefined). Emitters
emit_interp_samp (:597; stages the index into x7 per component)
and emit_interp_off (:626; stages the offset bits into x29/x30).

Spike (xlgpu/xlgpu.cc): do_interp accepts EXPLICIT and evaluates
at the base point — its launch state carries no sample table or
center displacement, the same documented fidelity as its
CENTROID / AT_SAMPLE handling; EXPLICIT | CENTROID traps.

### B-OUT tail — stwrite + smaskwrite (GFXIO, funct7 0x02)

GFXIO funct3 free space 3..7; two taken (isa/lgpu_isa.py:334-335,
encoders :406/:413):

- STWRITE_FUNCT3 = 3 (enc_stwrite): zwrite's layout — the rd
  field names the value register, rs1 = 0. The interpreter
  records stencil_value[l] = x[rd] & 0xFF (the S8 max mask the
  native path ANDs the shader value with, lp_state_fs.c) plus a
  stencil_written per-lane bitmask.
- SMASKWRITE_FUNCT3 = 4 (enc_smaskwrite): rtwrite's field
  usage — the rs1 field names the word-index register, the rd
  field names the mask-word register. The interpreter records
  smask_value[l][word] in program order (last store wins per
  word) plus a per-lane word bitmask; word >=
  LP_LGPU_MAX_SMASK_WORDS faults (rtwrite's out-of-range
  precedent). LP_LGPU_MAX_SMASK_WORDS = 1 at 8 samples
  (lp_lgpu_interp.h:39).

New warp state beside rt_color/depth_value (lp_lgpu_interp.h
:284-287): stencil_value[32], stencil_written,
smask_value[32][LP_LGPU_MAX_SMASK_WORDS], smask_written[32];
reset beside rt_written/depth_written at run start (both
interp copies). Execution gating mirrors zwrite (stencil) /
rtwrite (smask): active && !dead lanes only. GFXIO arms:
lp_lgpu_interp.c fork :2056/:2069, blocks :2429/:2442. The
blocks copy's insn_access scoreboard analysis gained the
matching entries (blocks :927 EXPLICIT interp reads — x7, or
x29/x30; :939/:941 stwrite/smaskwrite read masks).

Translator (lp_lgpu_nir.c): FRAG_RESULT_STENCIL collects
exactly like FRAG_RESULT_DEPTH (fs_stencil fields :346;
collection :4086) and the epilogue re-reads the def and emits
stwrite after zwrite (:9152) via emit_stwrite (:715, value
staged x28). FRAG_RESULT_SAMPLE_MASK is intercepted in
xlate_store_output BEFORE the constant-offset refusal (:3987):
the offset is a real operand for this output. smaskwrite is
emitted AT THE STORE SITE in program order via emit_smaskwrite
(:744; value staged x28, index staged x6) — the interpreter's
sequential record gives native's array-store last-wins
semantics; constant offsets materialize as constants, dynamic
offsets come from the offset SSA. (The declared output is
int[1] at <= 8 samples, so the population's indices are the
constant 0; the dynamic form is carried for generality, not
exercised by it.)

Shim consumption (lp_lgpu_fs.c):
- Stencil: stencil-writing programs are already late-forced
  (fs_late_z_forced includes FRAG_RESULT_STENCIL), so the only
  consumption site is the late ZS test loop: a lane with
  stencil_written set tests against a per-lane copy of the ZS
  env with stencil_ref[0] = stencil_ref[1] = stencil_value[lane]
  (:3215-3220) — native replaces BOTH face references with the
  shader value (lp_state_fs.c). No early-path consumption
  exists.
- Sample mask: after the warp run, per-sample lane masks are
  built from the recorded word 0 (:3159) — a lane leaves sample
  s's mask when its written word 0 has bit s clear; unwritten
  lanes keep full coverage. The mask is ANDed into color_mask
  at creation, into the late-test lane selection (so masked
  lanes run no ZS test/store), and into the non-late ZS
  assignment; the late assignment inherits it through pm.
  Native applies the shader mask to the post-body mask the late
  test and the stores consume (lp_state_fs.c); its
  genuine-early-depth exception has no sim counterpart (in
  EARLY_TEST|EARLY_WRITE the ZS word is already stored
  pre-body; in the deferred INFERRED placement native applies
  the mask as the sim does).

### Generated header

tools/gen_enc_h.py:68-79 emits LGPU_INTERP_MODE_EXPLICIT
(lgpu_enc.h:38), LGPU_STWRITE_FUNCT3 3u (:45),
LGPU_SMASKWRITE_FUNCT3 4u (:46). lgpu_enc.h md5
dd40d2eed666f88ee1333bf6e23efed0, byte-identical in all three
copies (mesa llvmpipe/, lgpu blocks/sh/, lgpu tools/); the
generator regenerates it exactly (verified by re-run + diff).

### Block-model side

lgpu_sh.c: NO change. Block launches publish no MS sample
table; the new warp state stays zero/count 0 there, so the
explicit forms fault exactly as interps with no launch state
do, and decode acceptance lives in the blocks interp copy
(above). The block chain exercises the changed interp copy
directly (below).

### Spike capture

do_stwrite (xlgpu.cc:260) / do_smaskwrite (:270): capture
slots stwrite_count +40 / value +44, smaskwrite_count +48 /
index +52 / mask +56 (the layout comment at the file head is
updated); dispatch entries 0x0400302B / 0x0400402B, mask
0xFE00707F, beside rtwrite/zwrite/fbfetch (:1158-1159).

## Judgment calls

1. Sample-index staging register x7 (t2): chosen over a free
   field (none exists) and over the rs1/rs2 fields (they carry
   the attr split). It is the register the ISA already
   documents for "the sample index of an op whose word lacks
   the field" (fbfetch, rs2 field) — same operand, same
   register, first staging use.
2. Offset staging pair x29/x30 (t4/t5): the shfl.idx staging
   neighbourhood under the t6 result; no other interp operand
   uses them, and the interp result register is untouched.
3. at_offset's center displacement is launch state
   (interp_off_cen), not a staged operand: it is a property of
   the launch's coverage, not of the intrinsic invocation —
   the same split the AT_SAMPLE delta already uses.
4. Sample-mask emission at the store site rather than the
   epilogue (depth/stencil's pattern): gl_SampleMask is an
   array; a shader may store it conditionally and repeatedly,
   and only the store-site order reproduces the native
   last-wins-per-word semantics. Stencil is a scalar output
   like depth, so it follows depth's collect-and-epilogue form.
5. The translator resolver refactor keeps the centroid
   handler's failure strings byte-identical by parameterizing
   the helper with the intrinsic name — accounting continuity
   for the cases that still decline through it.
6. Spike's EXPLICIT acceptance is base-point evaluation (its
   documented fidelity), not a sample-table model: spike's
   interp launch state has never carried per-sample positions,
   for the declared modes either.

## Verification (final build)

- Directed (runs/directed1, LGPU_DEBUG=1): 267/267 Pass
  executed; 0 cases with any decline reason; both target
  reasons at 0; acct-vs-jsonl mismatches 0. Realized yield =
  the full re-census: INTERPIDX 189/189, OUTTAIL 78/78, no
  leftovers, no re-refusals.
- Full local differential vs the VS-int accounting
  (runs/universe1 vs xlate-vsint/runs/universe1, 146,027 cases,
  key sets equal):
  - Declines 289 -> 22 cases, 293 -> 22 events. Declining-case
    set difference: only-old 267 (exactly the bundle yield),
    only-new 0. No new decline kinds (kinds only-in-new: none);
    the single shared kind 'xlate' moves -271 events
    (= 189 interpidx + 82 outtail events).
  - Verdict transitions: Pass->Pass 145,992; Fail->Pass 23;
    Pass->Fail 9; Pass->Crash 2; Crash->Crash 1.
  - Deterministic Pass->Fail: 0. The 9 Pass->Fail are all
    multisample_shader_builtin sample_id / sample_position /
    write_sample_mask (fast_linked_library + monolithic,
    samples_4/8) — the standing MS-instability family; the same
    run flips 22 MS-family cases Fail->Pass (min_sample_shading
    / sample_rate_a2c) plus one texture_gather
    implementation_offset case Fail->Pass. Executed DIVERGED 0
    outside the standing ledger + MS-instability + the 4
    fragcoord (Fail->Fail, unchanged).
  - Crash->Crash 1 is the standing cooperative_matrix khr_a
    spacetodepth case. The 2 Pass->Crash (cooperative_matrix
    khr_a spacetodepth uint8 tensorlayout; khr_b composite
    float16 tensorlayout; "no verdict in isolated re-run
    (process died)") are environmental: their isolated re-runs
    died in the memory-thrash window below. Re-run on the calm
    box (runs/crash2): both Pass. Not divergences.
  - Remaining declines 22 cases / 22 events = the standing
    remainder: 18 msaa4 derivative cases (MS evaluation-point
    class) + 4 B10G11R11_UFLOAT_PACK32 variant holdouts.
- Regress (succgates/set-regress6407.txt): 6,407/6,407 Pass.
- Goldens byte-exact: tri/triangle.png
  c04b34ff919861e468cd9fe3f76f9df9, tex/texquad.png
  0904bd97202d8cf4efd65d78a6eb52ac, fractal/out.png (800x600)
  e05bda4d9a7a777bad0faebfe7f19f98, saxpy/saxpy_out.bin
  9b86fc537969567a8d61a55fa7b00633, reduce/reduce_out.bin
  62778836f7f40cf0cc601b0327130c1c, rtquery/rtquery.png
  dd9cc4b60f89f4252fea3680d620ca70 (rtquery run solo).
- Block chain run_m5.sh SOLO from cold (stale m4-runs/m5-runs
  moved aside): ALL M2/M3/M4/M5 GATE RUNS PASSED, rc=0.
- Spike: liblgpu.so rebuilt; run_differential.sh rc=0, all
  directed groups PASS (the M4 gate inside the block chain
  runs the same differential).

## Environment incident during the universe run (for the record)

The universe run (wall 11,483 s vs the baseline's 7,882 s) ran
under heavy tenant load on whss5 (41 users; load average peaked
~62 on 16 cores). Mid-run, the chunk-0583 (texture.shadow)
deqp process's RSS reached 62.8 GB — 95.8% of the box's RAM —
driving the box into full swap (MemAvailable 56 MB); every
other worker, including run_arm's main-thread retry loop,
crawled in page-wait (folio_wait_bit_common). The chunk process
was killed (operator action, this item's session); freeing it
dropped memory use to 2 GB and the run drained in ~15 minutes.
run_arm's own isolation recovered every one of the chunk's
uncompleted cases as single-case retries (829 retries total vs
the baseline's 641; the summary's no_verdict_marked_crash is 3
vs the baseline's 1, of which 2 are the thrash-window deaths
proven Pass above and 1 is the standing coop crash). The
ballooning itself is a property of the pre-existing sim path on
this chunk (the same chunk completed in the baseline run, on an
idle box); this item adds no allocation to any execution path.
Final jsonl is complete: 146,027 cases, key set equal to the
baseline's.

## Leftovers

None for either bundle. Standing leftovers unchanged: the
22 declined cases above (MS evaluation-point item; B10G11R11
holdouts), both awaiting their own rulings.
