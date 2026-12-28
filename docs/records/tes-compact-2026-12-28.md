---
kind: landing
date: 2026-12-28
topic: tes-compact
queue-id: Q15
blocks: []
supersedes: []
---

# TES compact patch IO admitted (Q15) — 2026-12-28

The last named gate refusal in the census1610 set is
retired: TES compact-io 9 -> 0. Mesa bde78d1
(lp_lgpu_stages.c only), pushed; this record + queue
update pushed with it. No CI. No interpreter, ISA, or
shim change: the carriage already existed, only the
TES install gate refused the shape.

## Census

The 9 instances are 9 cases, one TES variant each
(chunk-size 1 directed, sim arm): the 6 named
`tessellation.shader_input_output.tess_level_{inner_0,inner_1,outer_0,outer_1,outer_2,outer_3}_tes`
plus `tessellation.tess_io.level_io.tes_reads_{inner,outer,both}`.
Before: 9/9 Pass via native TES fallback (translated
3 = FS/VS/TCS, declined 0, one
`LGPU-GATE stage=TES reason=compact-io` per case).
After: 9/9 Pass EXECUTED declined 0, translated 4
(TES on sim), gate instances 0. An 8-case
vert_tess clip/cull sample also Pass declined 0
gate 0 (Q6 admission preserved; see below).

## Mechanism

`gl_TessLevelOuter/Inner` read as a variable in TES
is a compact float[4]/float[2] patch shader_in, not
the `load_tess_level_{outer,inner}` intrinsic (which
already read the levels from the param tail words
484..489). The variable form's data path was already
complete: draw's `llvm_fetch_tes_input` copies the
TCS TESSOUTER/TESSINNER output slot into the TES
input slot by semantic, compact elements as channels
of the vec4 slot; the TES shim repacks
`inputs[32][slots][4]` identity by driver_location;
the translator channel-linear patch addressing
(`patch_io_chan`) reads compact elements as channels
of that slot — constant index folded into the
component by nir_lower_io, dynamic index rescaled
from the vec4-slot stride to the one-channel element
stride via `in_compact_chans` (two channels for
double), an out-of-range dynamic channel faulting
through the region check. Same values as the param
tail, second carriage; no test hack, no env gate,
defect-8 untouched (patch array is a launch region).

Gate change, three sites in lp_lgpu_stages.c:

- `tes_io_var_ok`: compact IO admitted except a
  per-vertex (arrayed) compact input other than
  clip/cull distances. The translator compact-stride
  record keys on the scalar-array var type, which the
  vertex axis wraps, so that shape has no
  dynamic-index carriage and stays refused
  `compact-io` by name. Per-vertex compact clip/cull
  inputs keep the Q6 admission (constant index folds
  into the component); an intermediate form that
  refused them regressed the census to 128 compact-io
  instances and was corrected before landing.
- `tes_deref_ok`: dynamic array indices on input
  derefs admitted (patch load addressing, as at TCS);
  dynamic output indices and dynamic element indices
  into per-vertex compact inputs stay refused
  `dynamic-io-offset`.
- Intrinsic check: `load_input`/`load_per_vertex_input`
  offsets (constant, dynamic, non-slot-aligned)
  admitted on the same terms, with the lowered-form
  mirror of the per-vertex compact dynamic refusal;
  `store_output`/`load_output` keep the constant
  slot-aligned requirement (record immediates).

## Verification

- Directed 9/9 above; clip/cull sample 8/8.
- Census1610 (clipping 308 + geometry 199 +
  tessellation 1103, chunk 50 jobs 8): 1362 Pass /
  248 NotSupported / 0 Fail, declined 0, verdicts
  identical to the fallback311 census, LGPU-GATE
  instances 0 (was TES compact-io 9), translated
  36,535 -> 36,544 (+9 exactly).
- Tessellation family 1103 differential vs the
  census baseline: 863 Pass / 240 NotSupported,
  Pass->Fail 0, new-declined 0, gate instances 0.
- Differentials vs the newest finals (nis-admit
  integration diff runs, post-RFI/NIS), chunk 50
  jobs 8: tranche1 6980 (4237P/2741NS/2F
  pre-existing), mech 11192 (6960P/4207NS/25F
  pre-existing), established 5823P, regress 6407P —
  Pass->Fail 0 and new-declined 0 in all four,
  strict-35 clean, declined_cases 0 throughout.
- Goldens x6 (tri/tex/fractal/saxpy/reduce/rtquery)
  byte-exact vs the recorded md5 set.
- Block chain solo cold (make -B all, fresh
  m2/m3/m4/m5 run roots): M5 render/async/ray, M4
  saxpy/reduce/mixed/DMA, M3 fractal/async, M2
  texquad/depthtri, M1/M0 — PASS, run_m5 rc=0.
- Build: build-stock.sh green (no meson
  reconfigure). Doc gates green (below).

## Remaining

No named TES compact refusal remains for patch IO.
The bounded refusals kept are per-vertex compact
non-clip/cull inputs (`compact-io`) and dynamic
element indices into per-vertex compact inputs /
dynamic output offsets (`dynamic-io-offset`) —
unpopulated in census1610; pricing them needs a
population or a translator compact-stride record
keyed through the vertex axis. Expected recount
effect: none on fallback/diverged counts (the 9
already passed; they now pass on-LGPU instead of
via native TES, exact only by recount).
