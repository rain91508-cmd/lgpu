---
kind: landing
date: 2026-12-20
topic: xlate-vsint
queue-id: none
blocks: []
supersedes: []
---

# xlate-vsint — integer (non-float) VS outputs (2026-12-20)

One file changed: mesa lp_lgpu_nir.c (+15/-5). No shim, interp,
ISA, enc.h or spike change. Work dir /Local/chenpeng/xlate-vsint/
(RESUME.md closed there). Local commits only; no push, no CI.

## The gate and its true population (phase-0 census)

The B-VSMEM landing unmasked this population: VS programs whose
tex/UBO work translates after the VS launch ABI extension, but
which write an integer (or unsigned) output and so hit the
pre-existing translator refusal "store_output of non-float VS
output" (xlate_store_output's VS branch, lp_lgpu_nir.c) — the VS
output collection path admitted only float outputs.

Phase-0 (runs/phase0: the 319 post-B-VSMEM declining cases
re-run on the pre-fix build with LGPU_DEBUG=1; decline reasons
attributed per case from the chunk logs, acct-vs-jsonl
cross-check 0 mismatches) censused the gate's TRUE population:

- "store_output of non-float VS output": 30 events / 30 cases —
  exactly the expected family,
  glsl.opaque_type_indexing.sampler.{const_expression,
  const_literal, uniform}.vertex.{i,u}sampler{1darray, 2d,
  2darray, 3d, cube}, each with decline count 1 and no other
  decline reason in its case.
- The gate exists only in the VS branch of xlate_store_output;
  the census confirms no other stage or family is bounded by
  it. The remaining declining landscape is unchanged: intrinsic
  outside S2 subset 189 (B-INTERPIDX), store_output with
  non-constant offset 42 ev / 38 cases + store_output to
  non-DATA0 FS output 40 (B-OUT tail), derivative-of-texture-
  sample MS 18 (msaa4 leftover), variant_cbuf_format 4.
- FS sibling gates ("load_input of unknown/non-float FS input",
  "interp_deref_at_centroid of unknown/non-float FS input"):
  0 cases in the declining set.

## Mechanism (both ends checked)

The path was already bit-preserving everywhere except the one
gate; the fix is confined to the translator's VS store:

- VS store (lp_lgpu_nir.c, xlate_store_output VS branch, the
  former gate at :3749, the fix at :3748-3768): the refusal is
  removed and the stored component is now requested from
  def_comp_as in the output's own recorded kind
  (x->out_is_float[base], populated per leaf slot by
  collect_io_info for every output regardless of type) instead
  of always as float. Float outputs take the identical call as
  before; integer outputs now store their i32 value directly
  into the same raw 32-bit record slot (record_ptr addressing
  unchanged). No float conversion of an integer varying occurs
  anywhere: the value is never requested as float, and the
  store is a plain 32-bit record store.
- Layout agreement: the record slots are the native layout —
  a2/a3 marshaling (one vec4 slot per output, 16-byte stride)
  is the ISA section 9 contract the native draw codegen also
  targets when it lays VS outputs into the vertex_header
  data[] slots, integer varyings riding as bit patterns there.
  The LGPU VS shim (lp_lgpu_vs.c) copies each non-position
  slot from the output record into vh->data[draw_slot] with a
  verbatim 16-byte memcpy; only the position slot receives
  float math (clipmask / viewport), and position is float.
- FS load end (checked, no change needed): xlate_load_input's
  FS branch already admits a non-float input whose recorded
  mode is FLAT (collect_io_leaf records integer inputs'
  float-ness and maps integer INTERP_MODE_NONE to FLAT as
  well), and the FLAT interp path returns the a0 coefficient's
  bits untouched (lp_lgpu_interp.c OP_CUSTOM1/INTERP: FLAT
  takes v = interp_a0[attr] with no arithmetic, stored via
  bits_f32). The FS shim's coefficients are verbatim copies of
  the native JIT a0/dadx/dady arrays (lp_lgpu_fs.c), and for a
  flat channel the native a0 is the provoking vertex's value
  with zero derivatives — the same bits the native VS wrote.
  The population's FS programs already translated pre-fix
  (each case showed translated=1, the FS, with the VS
  declined); post-fix both stages translate and execute.

## Judgment calls (named)

1. The store requests the component in the output's recorded
   kind rather than merely deleting the gate and keeping the
   always-float request. The always-float form would have
   stored identical bits for 32-bit defs (def_comp_as bitcasts
   same-width), but requesting the value as float for an
   integer output makes bit-preservation incidental to a
   bitcast; the recorded-kind form makes it structural and
   keeps def_comp_as's float-only conversions (f16 widening)
   unreachable for integer outputs by construction.
2. No FS-side change was made: the census showed the FS
   sibling gates bound zero live cases and the FLAT path
   already carries integer inputs bit-exactly, so the item
   lands VS-store-only rather than widening the FS subset
   speculatively.

## Yields (final build)

- Directed (gate_population.txt, runs/directed1): 30/30 Pass,
  all executed on LGPU (translated 60 = VS+FS per case;
  pre-fix 30 translated / 30 declined), the VS-output decline
  reason at 0, zero decline lines in the logs. No stop-rule
  episode: nothing newly executing failed.
- Universe differential vs the B-VSMEM accounting (146,027
  cases, runs/universe1, wall 7,882 s; compare_univ.py vs
  xlate-vsmem/runs/universe2): declines 319 -> 289 cases /
  323 -> 293 events — the delta is exactly the 30 gate
  cases/events. Decline-increased cases: 0. No new decline
  reasons or kinds (xlate 315 -> 285 cases / 319 -> 289
  events; variant_cbuf_format unchanged 4/4). The remaining
  289 = B-INTERPIDX 189 + B-OUT tail 78 + texture.msaa4 18 +
  variant holdouts 4.
- Verdict transitions: Pass->Pass 145,986; Fail->Pass 16;
  Pass->Fail 23; Crash->Pass 1; Crash->Crash 1 (the standing
  no-verdict case, unchanged). Every Pass->Fail is the
  multisample-instability family (18 min_sample_shading +
  4 sample_rate_a2c, all samples_4) or one sparse
  texture_gather case whose universe chunk lost programs
  mid-case (translated 30 -> 20). Suspects reprobe
  (runs/suspects1: all 23 plus the 3 translated-count-changed
  cases): 26/26 Pass, the gather case back at translated=30.
  Deterministic Pass->Fail: 0. The post-run executed-Fail set
  (23) is exactly those reproven cases, so executed DIVERGED
  is 0 outside the standing ledger + MS-instability + the 4
  fragcoord. Fail->Pass 16 = 15 MS family + the gather
  sibling (translated 22 -> 30).
- Regress (set-regress6407.txt, runs/regress1): 6,407/6,407
  Pass, 0 declining.
- Goldens byte-exact: tri/triangle.png
  c04b34ff919861e468cd9fe3f76f9df9, tex/texquad.png
  0904bd97202d8cf4efd65d78a6eb52ac, fractal/out.png (800x600)
  e05bda4d9a7a777bad0faebfe7f19f98, saxpy/saxpy_out.bin
  9b86fc537969567a8d61a55fa7b00633, reduce/reduce_out.bin
  62778836f7f40cf0cc601b0327130c1c, rtquery/rtquery.png
  dd9cc4b60f89f4252fea3680d620ca70.
- Block chain: run_m5.sh solo from cold (stale m4-runs/
  m5-runs moved aside) — ALL M5 GATE RUNS PASSED (M0-M5).
  The interp is untouched, so the two-copies rule is not
  engaged; lgpu_enc.h is untouched (md5
  4b626417d84f396195486845cae56e8a in all three copies).

## Leftovers

None for this item: the gate's whole censused population
converted, and no shape was re-refused. Local decline
accounting now stands at 289 cases / 293 events.
