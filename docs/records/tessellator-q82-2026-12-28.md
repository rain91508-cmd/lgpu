---
kind: landing
date: 2026-12-28
topic: tessellator-q82
queue-id: Q8
blocks: []
supersedes: []
---

# TG index carriage: L2 index arena append landed (Q8.2) — 2026-12-28

Q8.2 ruled (a) by the user 2026-12-28, after cache/tile/
locality probing: L2 index arena append. Recorded as
ADR-0017 (new ADR referencing ADR-0016; ADR-0016 gaps/
dependents updated, Q8.2 gap closed there), with homes in
HW architecture section 3.1, Base Model Spec TG/PA, Block
Function Lists TG/PA, and Block Deep Dive TG/PA + data-flow
matrix. Queue Q8 updated: Q8.2 closed, Q8.3 marked answered
by the Q8.1 landing (mesa shim replaced, not separately
ruled), Q8.4 live, Q8.5 behind it. Pricing:
tessellator-pricing-2026-12-28.md; Q8.1 landing:
tessellator-2026-12-28.md. Mesa untouched (no comment sync
needed — draw_tess carries no Q8.2 text). No CI (standing
rule); push on commit.

## Design as landed

The agreed form, exactly: TG index output streams out
through a small staging FIFO to L2 arena append,
no-allocate/evict-first, never texture/slice cache; PA
reads sequentially with prefetch (append addresses
computable ahead from tessellation factors: patch offset =
base + sum of prior counts), read-once drop, binning at PA
global as the existing tile flow; arena monotonic per draw,
sized/reserved from factor sums; index stream
write-once/read-once sequential, no reuse.

- Format (`blocks/common/lgpu_tg.h`, sizes kept 128 B
  request / 64 B result, reserved fields only): request
  gains the arena descriptor — `arena_base`,
  `arena_cap_indices`, `arena_flags` (cache-policy format
  constants `LGPU_TG_ARENA_F_NO_ALLOCATE` /
  `EVICT_FIRST` / `READ_ONCE_DROP`); `indices_off` is now
  the append offset within the arena, in indices;
  `indices_cap` is the patch's append window (the
  factor-derived count in the integrated pipeline). Result
  gains `arena_next` (next append offset), `indices_written`,
  and `fifo_flushes`. `LGPU_TG_FIFO_DEPTH` = 64 indices
  (128 B, a few cache lines of burst absorption).
- Block (`blocks/geom/lgpu_tg.c`): index emit collects in
  the staging FIFO; full FIFO flushes sequentially to
  `arena_base + (append_off + written) * 2`, tail flushes at
  job end; sequential arena writes only. Validation:
  append window outside the arena, arena outside GPU
  memory, missing no-allocate/evict-first policy, or unknown
  policy bits → BAD_REQ, nothing written, result
  `arena_next` = unchanged append offset. Overflow
  semantics preserved: generation past the window →
  OVERFLOW, full generation counts reported, `arena_next`
  advances only by `indices_written`.
- Firmware (`blocks/firmware/firmware.c`): `tg_arena`
  per-draw state (reserve from factor sums, monotonic
  `next`), `tg_dispatch_arena` stamps descriptor + window,
  dispatches on Q_TG, advances `next` from the result's
  `arena_next`; `tg_pa_cursor` is the PA sequential-reader
  form (FIFO-sized chunks, prefetch lookahead offset
  computable ahead, read-once).
- Named boundary, honestly: there is no separate PA block —
  PA lives inside the geometry front-end block
  (VF·TG·PA·SETUP) and no tessellating draw packet exists
  yet (SH dispatch is VS/FS). The PA reader therefore lands
  as the firmware-helper form above plus the identical
  consumption contract in the checker (`pa_sequential_read`:
  prefetch-lookahead chunk reads, primitive formation,
  global binning counts). TCS→TG→TES draw integration waits
  on TCS/TES SH dispatch forms, as before.
- Functional CTS path unchanged: mesa `draw_tess` TG
  carriage untouched; verdicts below confirm.

## Verification

- TG gate (`blocks/checker/tg_diff.py`, in the run_m5
  chain): existing 672-job differential bit-exact vs the
  host CHWTessellator oracle (max 4,225 points / 24,576
  indices), now also asserting `arena_next`/`written`/
  `fifo_flushes` per job. New Q8.2 checks, all green:
  multi-patch draw (6 patches incl. culled, arena sized
  exactly from the count sum, 702 indices) appending
  monotonically with the `arena_next` chain verified and
  indices bit-exact at arena offsets, sentinel past the
  arena untouched; PA sequential read-back equals the
  oracle stream with per-patch primitive (binning) counts
  and sequential prefetch-computable chunk addresses;
  FIFO boundaries — tail-only 54 (1 flush), exact depth
  64 (1), crossing 96 (2), exact multiple 384 (6), culled
  0 (0), overflow tail cap 65 of 96 (written 65, 2 flushes,
  sentinel intact); arena protocol — window past arena
  end, append offset past arena, missing evict-first,
  unknown policy bit, all BAD_REQ with nothing written and
  append point unchanged; small-capacity OVERFLOW and
  bad-domain BAD_REQ as before; stats counter exact
  (685 consumed).
- Directed tess cases: 17/17 Pass, executed, declined 0.
- Tessellation CTS 1,103: 863 Pass / 240 NotSupported,
  declined 0; vs Q8.1 baseline Pass→Fail 0, new-declined 0,
  verdict-changes 0.
- Differentials vs the Q8.1 baselines: tranche1 6,980 /
  established 5,823 / regress 6,407 verdict-changes 0;
  mech 11,192 Pass→Fail 0, new-declined 0, with 18
  Fail→Pass, all in the robustness `oob_uniform_read`
  family. Mesa is untouched by this landing, and the family
  is nondeterministic on the unchanged binary: directed
  re-runs of the 25 baseline-Fail cases gave 24 Pass / 1
  Fail twice (the full mech run gave 7 Fail). Recorded as
  flake, not a Q8.2 effect; strict-35 clean in all four
  (zero declined in strict groups).
- Goldens x6 byte-exact (md5 match: tri c04b34ff, tex
  0904bd97, fractal e05bda4d, saxpy 9b86fc53, reduce
  62778836, rtquery dd9cc4b6).
- Block chain solo cold: stale m2–m5 runs moved aside,
  `make -B all`, run_m5.sh PASS including the TG gate
  (M2–M5 + M1/M0 regressions).
- Doc gates green; INDEX regenerated (127 records /
  118 topics).

## Next grill: Q8.4 rate provisioning (posed, not decided)

Key issue: TG generates at scalar rate (1 point/cycle
class) and SETUP caps primitive consumption at
1 primitive/cycle, so scalar TG is at/above the downstream
ceiling except one corner — a trivial TES at level 64,
where 4,225 points/patch generate slower than TES could
consume them. Widening TG buys only that corner. Background:
Q8.1/Q8.2 landed (ADR-0016/0017); points stream on-slice to
TES, indices append to the L2 arena; the stitch sequencer
is inherently serial along rings, so wider generation means
datapath + stitch parallelism, not just a wider emit port.
Options, as priced: "**Q8.4 — Rate provisioning** (if A):
scalar 1 point/cycle [recommended; ≥ SETUP ceiling,
trivial-TES L=64 corner accepted under rare-case rule] vs
wider point generation (2–4/cycle, datapath + stitch
parallelism for the rare corner)." Recommendation: scalar
1 point/cycle, corner accepted. Q8.5 (exactness contract)
queues behind Q8.4.
