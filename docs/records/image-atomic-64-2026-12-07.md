---
kind: landing
date: 2026-12-07
topic: image-atomic-64
queue-id: none
blocks: []
supersedes: []
---

# 64-bit image atomics -- width from the descriptor format -- 2026-12-07

Implements the user's 2026-12-07 ruling (a): the atomic width is
implied by the image descriptor's format -- no encoding change.
The tex path performs a 32- or 64-bit read-modify-write according
to the image's format, the way it already sizes loads and stores.
Retires the "image atomic 64-bit outside subset" decline, the
32-bit landing's named residual (1,760 r64i/r64ui cases).

## Marshaling audit (done first, per the task)

- **Fork path**: the value and compare operands travel as full
  64-bit f-register values through the interpreter's tex op -- no
  width loss there. Exactly two slots on the path carried only
  32 bits, both implementation, both widened by this landing:
  the translator's emit staging (`fmv.w.x` in / `fmv.x.w` out)
  and the tex service's RMW/writeback. The old value's return
  path got the same audit: at width 64 it is written to f[B]
  raw (a 64-bit value has no NaN box); at 32 bits the landed
  NaN-boxed write is unchanged.
- **Block path**: no widening is possible within the ruling,
  and none is needed. (1) The ISA descriptor format table
  (DESC_FMT_* in `isa/lgpu_isa.py`, values 0-12) carries no
  64-bit scalar format -- the widest scalar is R32_FLOAT (8) --
  so no block-model image can be a 64-bit image. (2) The pinned
  TEX request record (`lgpu_tex_req`, 1,408 B, section 6)
  offers 192 bits of per-lane payload (coords[4] + lod + level)
  against the 224 bits a 64-bit iatom needs (coords 96 + value
  64 + compare 64); its value slot `lod` is a 32-bit float, the
  compare slot `level` a uint32_t, the response `rgba` a
  uint32_t. Widening either would need a pin amendment plus a
  section 6 record change -- both outside ruling (a)'s "no
  encoding change" scope. `lgpu_bus_atomic` itself already
  takes a width and supports 8 bytes. **No block-model code
  change**; the block chain below is the gate, run against
  untouched block code.
- No pin change, no `lgpu_enc.h` change, no interpreter change,
  no Spike change.

## Fork implementation (mesa-lgpu 18232dd, branch lgpu-sim)

- **Translator** (`lp_lgpu_nir.c`): the width gate accepts
  value width 32 or 64 with matching operand widths; the format
  gate requires the descriptor format's first channel to be
  exactly the value width, the same consultation the load/store
  paths make. `emit_tex_atomic` stages at the value's width:
  `fmv.d.x` for value/compare and `fmv.x.d` for the result at
  64 bits (i64 asm operands), `fmv.w.x`/`fmv.x.w` at 32. The
  iatom instruction word is unchanged -- no width in the
  encoding. The "image atomic 64-bit outside subset" decline
  is deleted. One named survivor: a 64-bit **float** atomic
  declines as "image atomic 64-bit float outside subset" --
  no such form exists in the source language (the 64-bit
  atomic ops are integer-only), so the decline names a form
  that cannot arrive from a valid shader.
- **Service** (`lp_lgpu_tex.c`): `lp_lgpu_tex_iatom` takes the
  width from the descriptor format's first channel (32 or 64).
  The 64-bit RMW mirrors the 32-bit discipline exactly: one
  indivisible host-atomic step on the 64-bit texel word --
  fetch-ops where they exist, a compare-exchange loop for
  min/max (signed and unsigned int64 forms), inc/dec wrap and
  compare-exchange -- never an unsynchronized
  load/compute/store. Float aux forms at width 64 fault, as
  they have no bus or language existence. One behavior shift,
  recorded: format validation now runs ahead of the per-lane
  bounds check, so a writer lane on an unsupported-format
  image faults regardless of its coordinates -- consistent
  with the handle validation above it, and unreachable from
  translated shaders, which the translator's format gate has
  already cleared.

## Verification (all on whss5, local only)

- The 1,760-case r64 set, SIM arm (runset iatom64): **1,760
  Pass / 0 Fail**. The "image atomic 64-bit outside subset"
  reason: 1,760 events -> **0**. Atomic shaders translated:
  +880; decline events in the set 3,872 -> 2,992; **fully
  retired: 352 cases**.
- Per-form coverage: the set is 11 ops (exchange,
  compare_exchange, add, sub, min, max, and, or, xor,
  increment, decrement) x {r64i, r64ui} x 80 cases, split
  evenly between `end_result` and `intermediate_values`
  variants. All 880 `end_result` cases translate and pass
  with the test's own value verification -- the atomic
  shaders run under cross-invocation contention and the
  accumulated results are checked, so the evidence is
  verdicts, not just translation (the 32-bit landing's
  standard; no separate directed test was needed). The 880
  `intermediate_values` cases still decline, for the
  successor reason below.
- Successor census (LGPU_DEBUG re-run over the 1,408
  still-declining cases; ACCT closes exactly at 2,992 events,
  all kind=xlate):
  - 880 events: "image store value outside subset" -- the
    `intermediate_values` variants read the atomic's old
    values back with a 64-bit image **store**, gated by
    `bindless_image_store`'s 32-bit value gate. Same
    width-from-format shape as this landing; the named
    successor, not part of it.
  - 2,112 events: "tex handle def used outside tex" -- the
    companion-shader boundary, unchanged in count and kind
    from the 32-bit landing.
  - 0 events name any image-atomic reason.
- 32-bit spot regression (the full 4,636-case set re-run):
  **4,636 Pass / 0 Fail**; per-case diff against the 32-bit
  landing's run shows **0 verdict changes** and **0
  (translated, declined) changes among the 2,876 r32
  cases** -- width-from-format moved no 32-bit verdict. The
  dedicated r64 run and the full-set run agree per-case on
  every r64 case. Cumulative fully retired in the
  image_atomic family: 848 + 352 = **1,200 cases**.
  Declining-case total by census-model arithmetic:
  ~43,910 -> **~43,558** (not a fresh universe run).
- Demo gates (batch/gates.sh): all five byte-exact in both
  modes (triangle c04b34ff, texquad 0904bd97, fractal scene
  e05bda4d, saxpy 9b86fc53, reduce 62778836 -- the standing
  goldens, native vs sim identical).
- Regression sample (the 6,407-case list): **6,407 Pass,
  0 declines** -- DIVERGED stays 0.
- Block chain: `blocks/harness/run_m5.sh` **FULL PASS**
  (M5-RC=0; rtquery pixel-exact, async directed, ray checker
  14/14, whole M4/M3 regression; block code untouched by
  this landing, per the audit). The first attempt aborted
  on a stale m4-runs directory (FileExistsError in the M4
  cs-diff setup) -- the same environment artifact as the
  32-bit landing; cleared by removing the stale run-output
  trees, and the cold-state re-run is the verdict of record.

## Commits (local only, no pushes, no CI)

- mesa-lgpu lgpu-sim: 18232dd (translator, tex service).
- lgpu master: this record.
