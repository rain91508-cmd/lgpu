---
kind: landing
date: 2026-12-14
topic: spr-landing2
queue-id: none
blocks: []
supersedes: []
---

# SPR Landing 2 — SPR execution + tex bank operand model + descriptor query

Date: 2026-12-14. Scope: ruled Q4(c) Landing 2 (design
`docs/LGPU_SPR_RV32_Design.md`, slot table
`docs/LGPU_SPR_Slot_Table.md`). Local commits only; pushes await
the user's word. State/resume: `/Local/chenpeng/landing2/RESUME.md`.

## What landed

- **SPR execution** in Spike and in both interpreter copies (fork
  `lp_lgpu_interp.c`, blocks/sh): transfers (≤4 GPRs in one bank,
  8-bit slot mask split rs2[4:0] + funct3-position[7:5],
  rank-order pairing, popcount >4 illegal, direction/sync in the
  funct7 aux bits), push/pop of 1–2 consecutive banks through x2
  (32 B per bank in slot order, pop the exact inverse, masked-off
  lanes neither participate nor move their pointer).
- **Sync model**: one busy bit per bank. All synchronous executors
  (both sim interpreters, Spike) execute tex synchronously — the
  busy bit is set for the op's duration and clear at every
  instruction boundary, so the sync form always finds completion
  (the "tex result" outcome of the design's defined race; the
  plain racy read is unreachable at instruction boundaries). In
  the async block model the bit is the real scoreboard: set at
  ASYNC enqueue, cleared at response install, and any
  spr.ld/spr.st/push/pop/tex launch touching a busy bank parks
  the warp (wait-for-completion — the other legal race outcome,
  documented in the block interpreter).
- **Tex re-encoding to the bank operand model**: tex/stex/iatom
  keep R-format (rs1 = handle, rd field = destination bank, rs2
  field = source bank); funct7 aux carries the two
  second-consecutive-bank flags where aux is otherwise free
  (sample-class, fetch, load, store: bit0 = source-second-bank,
  bit1 = dest-second-bank). Gather keeps the component selector
  in aux and iatom keeps the form selector in aux (slot table
  §10 fixes those forms at one bank per side, so their flags are
  identically 0 — reconciliation recorded in RESUME.md). Slot
  layouts exactly per the ruled slot table. The translator emits
  the new forms with SPR staging through a window (x24..x31);
  source bank 0 (+1 across slot 7), destination bank 2. The
  sampler handle rides the fixed staging register t2 (x7) by
  translator convention (the design reassigns the rs2 field to
  the source bank and does not pin sampler carriage — flagged
  for the record).
- **Descriptor-query instruction** (ruling 7(c)): SIZE left the
  tex group; tex funct3 7 is freed and illegal in every executor.
  Pinned encoding: custom-1 sibling group, funct5 tag **0x08**,
  name **dquery**; funct7 = (aux<<5)|0x08 with aux = 0 (reserved);
  funct3: 0 = size, 1 = levels, 2 = samples (3–7 reserved);
  rs1 = image-handle register, rs2 = lod register (size only),
  rd = result register; size writes the packed pair at rd
  (width | height<<16) and rd+1 (depth | levels<<16) — the exact
  retired SIZE packing; levels/samples write a single count.
  Implemented end to end: lgpu_enc.h (all three copies
  byte-identical, md5 `b4720eca2ae841910ca5efe7c1f62c35`), Spike
  decode/disasm + execution, translator emission for the NIR
  image-query intrinsics, interpreter execution in both copies,
  block TEX + checker reference. Scope limit of record: Spike's
  32-byte descriptor record carries no sample count, so
  dquery.samples traps in the Spike oracle only.
- **Assembler mnemonics**: `tools/lgpu_asm.py` gained BANK()
  operands (b0..b31), the bank-form tex/stex mnemonics,
  spr.st/spr.ld[.sync], spr.push/spr.pop, and
  dquery.size/.levels/.samples. Spike-side coverage is the
  disassembler (new entries verified by directed disasm checks).
- **Block model**: SH marshals tex operands from SPR banks per
  the slot table; the async scoreboard parks on busy banks;
  dquery executes through the pend mechanism; the M2 record
  layout is unchanged (frozen fabric contract — marshaling moved
  to the SH side).

## Defect found and fixed at source during verification

**Layout derivation must follow the shader-visible
dimensionality.** The interpreter originally re-derived the SPR
slot layout (coordinate count, layer/lod/comparator positions)
from the llvmpipe view target. Lavapipe flattens array views:
the opaque-indexing array-shadow textures publish a non-array
view target (PIPE_TEXTURE_1D/2D, single-layer views) while the
shader still stages a layer coordinate — the interpreter then
read the lod as the comparator and the layer as the lod
(4 deterministic Pass→Fail: the
`glsl.opaque_type_indexing.sampler.*arrayshadow` cases).
Fix: the translator records the NIR sampler dimensionality per
image handle slot (`lp_lgpu_tex_slot.shader_target`); the table
build publishes it as the resident descriptor's target and as a
per-entry record; the interpreter derives the layout from that
record. The JIT sampler continues to key on the llvmpipe static
state (its own business, as in the native path). All 4 cases
Pass after the fix.

## Verification

- **Spike suites, all green**: spr directed 12/12 (mask
  rank-order pairing ×2, pure-wait + idle-sync no-ops, push/pop
  roundtrips over 1 and 2 banks, sp restoration, dquery
  levels/size vs a programmed 2-level descriptor) + 3 trap cases
  (popcount-5 mask, tex funct3 7, sprpp aux=2) + 2 disassembly
  spot-checks (spr.st, dquery.size); tex harness 38/38 bit-exact
  vs the Python oracle + 3 illegals; stex 2 positive + 3
  illegals; cs/sfu/differential suites 22 PASS / 0 FAIL.
- **Block chain** `run_m5.sh` from cold: ALL M2–M5 PASSED,
  rtquery md5 `dd9cc4b6…` pixel-exact 480000/480000 (run on the
  final build; log `landing2/m5-final.log`).
- **Demo gates, byte-exact on the final build**: triangle
  `c04b34ff…`, texquad `0904bd97…`, Mandelbulb `e05bda4d…`
  (800×600), SAXPY `9b86fc53…`, reduce `62778836…`, rtquery
  `dd9cc4b6…` (via the chain).
- **CTS three-set local differential** vs the cooperative-matrix
  landing's verdict of record (runs `landing2/runs/l2*` vs
  `coopmat/runs/{pass3,declining3,regress3}`):
  - regress6407: 6,407/6,407 Pass, zero verdict changes, zero
    declines.
  - pass (670,959 executed): the only changes are 10 Fail→Pass,
    all in the tensorlayout5d{,clip} instability family (the
    same 10 that flipped Pass→Fail in the coop verdict run —
    defect-11 accounting, both directions observed across runs).
    Zero Pass→Fail, zero new crashes; the 260 Crash are the
    ledgered defect-13 exclusion set, unchanged. Declines
    unchanged (214 cases / 214 events). LGPU_ACCT clean
    (unattributed 0/0).
  - declining (146,027 in the caselist; 143,939 common with the
    coop executed subset + the 2,088 formerly defect-8-excluded
    coop cases, which now execute: 2,087 Pass + 1 Fail, the Fail
    passing on isolated re-probe): on the common set, 15 verdict
    changes, fully reconciled — 8 `image.non_uniform_offset_sample.*`
    Pass→Fail in the full run, all Pass on isolated re-probe
    (instability class); 4 array-shadow Pass→Fail, deterministic,
    fixed at source (above) and Pass after the fix; 1
    `verify_interpolation.samples_1_invariable` Pass→Fail,
    proven build-independent (fails identically standalone on
    the pre-landing code; Pass in the coop verdict-run context —
    context/instability class); 2 cooperative-matrix
    tensorlayout Crash↔Pass flips (instability class).
    Executed DIVERGED = 0 outside the ledgered exclusions and
    the instability accounting. Declines 18,673 → 18,670 cases
    and events (−3, no growth); the per-case movement is ~150
    single-event `xlate` flips in both directions, all inside
    the multisample family (context-sensitive translation
    declines, the same family as the verify_interpolation case);
    no movement in any other decline kind. The query
    instruction's movement is decline-neutral by construction
    (the forms translated via tex.size before and translate via
    dquery now) and no query-attributable decline change is
    separable from the multisample flip family. LGPU_ACCT clean
    (unattributed 0/0).
  - Note on method: the declining and pass runs straddled the
    diagnostic builds for the array-shadow fix; every changed
    case was reconciled by isolated re-probe on the final build
    (reprobe16, reprobe5) plus the pre-landing bisect for the
    multisample case, so no verdict above rests on a mid-run
    build.

## Judgment calls (fixer, on the record)

1. Descriptor-query encoding pinned as above (tag 0x08, aux
   reserved 0, old TEX_AUX values promoted to funct3) — the
   design left the pin to Landing-2 preparation.
2. Second-bank flags occupy aux only where aux is otherwise
   free; gather/iatom keep their aux selectors (their ruled
   forms never cross banks).
3. Sampler handle rides t2 (x7) by translator convention (see
   above).
4. Race outcome choices: synchronous executors always produce
   the "tex result" outcome; the block model parks
   (wait-for-completion). Both are the design's legal outcomes.
5. Translator bank assignment is a convention: source bank 0
   (+1), destination bank 2, for every tex/stex/iatom op.
6. During bring-up, an argument-order slip in directed-test
   encoder call sites (old positional order) was caught and
   fixed in tex_gen.py, stex_directed.c, tex_illegal.c and
   blocks/checker/m3_async_diff.py; the encoder signatures were
   always as pinned.

Out of scope and untouched: compiler-scratchpad use of SPR
(TODO after all lavapipe tests clear, per the user's
2026-12-14 instruction), txd encoding, the parked subgroup
exchange-path defect, the parked-questions queue.
