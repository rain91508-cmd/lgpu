---
kind: landing
date: 2026-12-21
topic: xlate-outarray
queue-id: none
blocks: []
supersedes: []
---

# xlate B-OUTARRAY (FS output arrays) — landing record (2026-12-21)

Population: reason 1 of xlate census 2 (xlate-census2/CENSUS.md section 2.1):
26,370 cases / 63,330 events, "store_output with non-constant offset", all FS.
Bundle 1 of 4 ruled 2026-12-21 (B-OUTARRAY -> B-F64IN -> B-FSGLOBAL -> B-LODQ).
Starting tips: mesa lgpu-sim f2beab1, lgpu master 1d2545d, spike a2d4582 (untouched).

## Mechanism (mesa lp_lgpu_nir.c only, +54/-2)

xlate_store_output accepted only a bare load_const 0 io offset; nir_lower_io
builds output-array element offsets as index arithmetic (0 + (0 << 2) for
element 0 of a vec4 array), so every FS output-array store declined even
though the carriage below the gate (B-OUT per-slot collection DATA0..7,
dual-source split) was complete. The gate now folds the offset with
const_eval_u64, exactly as xlate_load_input already did, and the FS
collection slot is (location - FRAG_RESULT_DATA0) + offset/4.

Refusal boundary kept exact:
- dynamic offset (runtime-indexed output array): still declines,
  "store_output with non-constant offset" (unchanged reason);
- offset not a multiple of 4 channels: declines,
  "store_output offset not slot-aligned" (component field carries the
  within-slot part);
- FS slot beyond DATA7: declines, "store_output FS slot beyond DATA7";
- dual-source blend index 1 on a nonzero slot (array element included):
  declines via the existing split, "store_output dual-source blend index > 1";
- depth/stencil store with nonzero offset: declines,
  "store_output depth/stencil with offset";
- sample-mask store: unchanged (emitted at store site before the gate).

## VS-branch decision (named, inside the bundle)

The shared gate also serves the VS branch. Decision: VS does NOT admit a
nonzero io offset; it keeps declining ("store_output VS array offset out
of subset"). Reasoning: no VS store_output declines anywhere in the census
population or the full CI decline set, and no local-universe case carries
the shape, so admitting slot = base + offset/4 in the VS record (with
nr_output_slots extended) would be an unexercised widening with no
directed population to prove it against. The mechanism is presumably
correct by symmetry with VS load_input, but it is priced when a
population appears, not landed silent. A folded offset of 0 at VS is the
identical store the old bare-load_const-0 gate admitted. FS yield below
is proven independently of this decision (directed population is all FS).

## Verification (final build)

- Build/install build-stock.sh rc=0, no warnings.
- Pilot (45 stratified): 45/45 Pass, 0 declined.
- Directed (26,370 cases, jobs=8, LGPU_DEBUG=1, wall 352.6 s): 26,370/26,370
  Pass EXECUTED, declined 0 cases / 0 events, decline_kinds {} on every
  case. Translated total 63,582, exactly CI translated + CI xlate declines
  per case on all 26,370. Unmasking: 0 cases declining on a new (or any)
  reason after admission — reason-line parse over all 106 chunk logs found
  0 decline lines. STOP rule not triggered; no leftovers.
- Regress: 6,407/6,407 Pass, 0 declined.
- Goldens: byte-exact x6, two rounds (triangle c04b34ff..., texquad
  0904bd97..., Mandelbulb e05bda4d..., SAXPY 9b86fc53..., reduce
  62778836..., rtquery dd9cc4b6...).
- Block chain run_m5.sh SOLO from cold: ALL M2/M3/M4/M5 GATE RUNS PASSED.
- Universe differential vs texelviewLand (146,027 cases, jobs=4,
  wall 13,788.3 s; runs/outarrayLand, compare.out): key sets equal;
  declines stay 0 cases / 0 events, decline-increased 0, no decline kinds.
  Raw verdict transitions Fail->Pass 61 and Pass->Fail 8, all in the
  standing multisample-instability families; all 69 verdict-changed cases
  Pass with declined=0 on reprobe (runs/reprobe69), so deterministic
  Pass->Fail is 0. Translated total 370,271 vs 370,171: the +100 is
  retry double-counting under tenant load (242 isolated retries vs 23 in
  the baseline run; all 97 translated-changed cases are in the retry set,
  none outside it, delta exactly +100). No deterministic movement.
  (A first universe attempt at jobs=8 was contaminated by tenant load
  ~60 on 16 cores -- coopmat chunk timeouts, ~779 missing cases, serial
  retry backlog -- and was discarded in full, never salvaged.)

Commits (LOCAL ONLY, no pushes, no CI dispatch): mesa da009f5 (lp_lgpu_nir.c only, +54/-2); this record
in lgpu. Spike untouched a2d4582. Work dir /Local/chenpeng/xlate-outarray/.
