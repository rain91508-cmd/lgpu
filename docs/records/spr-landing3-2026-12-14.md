---
kind: landing
date: 2026-12-14
topic: spr-landing3
queue-id: none
blocks: []
supersedes: []
---

# SPR Landing 3 — bank mapping (2026-12-14)

Grill item 1 ruled (user, 2026-12-14): the SPR bank-mapping design is
adopted as the SPR access mechanism, replacing the GPR<->SPR transfer
instructions. This record is the landing's close-out: per-stage
outcomes, the pins, the staging census, the storage-invariant
argument and its directed tests, the elimination-pass tests, the
Stage 6 defect and its fix, all verdicts, and every judgment call.

## The design as landed

- All 256 SPR words carry absolute names spr0..spr255. spr0..spr23
  alias x8..x31: a window of 3 consecutive banks backs the GPR
  window; banks 0-2 are the home banks; the reset mapping is base 0.
- The mapping is per-lane architectural state in CSR **0x8DA**
  (`lgpu.sprmap`): bits [4:0] = current window base (0..29), rest 0.
  csrr-readable; remap only via the switch (Zicsr writes are illegal
  in both Mesa interpreters' SYSTEM arms; in Spike the write is
  dropped by the CSR machinery — see judgment call 6).
- Switch: **spr.map / spr.map.sync**, tag **0x06** on custom-1 (the
  tag freed by the transfer retirement). funct7 = (aux<<5)|0x06;
  aux bit 0 = wait, aux bit 1 = divergent-context marker
  (translator-set, executors ignore it, exists for the elimination
  pass); rs1 field [19:15] = target base (0..29 legal; 30/31 trap
  in every executor; the Python encoder raises); funct3 = 0,
  rs2 = 0, rd = 0 (encoder emits 0; executors ignore rs2/rd).
- Transfers (spr.ld/spr.st, Landing 2 tag 0x06 forms) are RETIRED:
  the encoder refuses to emit them, the assembler rejects the
  mnemonics, and the tag-0x06 space is now the switch group, so old
  transfer words decode as switches. Push/pop (tag 0x07) is
  unchanged and names banks absolutely.
- Tex bank convention renumbered out of the home banks:
  **LGPU_SPR_SRC_BANK 0 -> 3** (second bank 4), **LGPU_SPR_DST_BANK
  2 -> 5** (second bank 6). One spr.map to base 3 maps src 3,
  src+1 4 and dst 5 simultaneously (x8..x15 = bank 3, x16..x23 =
  bank 4, x24..x31 = bank 5).
- `lgpu_enc.h` regenerated and byte-identical in all three homes
  (md5 **5fb0c7e01ba28ba01d8d92a5dbe3d182**): lgpu tools/,
  lgpu blocks/sh/, fork llvmpipe/.

## Grill rulings folded into this landing

- **Grill item 2 (busy-bank / switch-wait semantics), ruled
  2026-12-14:** (1) the switch's wait form stalls until its target
  banks are idle (block model: the warp parks via the scoreboard;
  fork: synchronous tex, a no-op by construction). (2) A wait=1
  switch is a synchronization point even when the mapping does not
  change (pure-wait form) and is NEVER eliminated; only a wait=0
  switch whose target equals the provably-current mapping is
  redundant. (3) RESIDUAL, parent-derived, flagged for possible
  override and kept at a single marked point in the code: a tex op
  launched into an already-mapped bank followed by a window write
  before completion — the tex completion write lands last and
  overwrites the racing write (the op owns its destination bank
  until it completes); a racing READ keeps the existing defined
  race (old value or tex result). Marked point:
  `spr_park_needed()`'s window arm in blocks/sh/lp_lgpu_interp.c
  (window writes exempt from the busy park) + the install-time
  per-bank window sync in blocks/sh/lgpu_sh.c. Override = flip the
  write arm.
- **Grill item 3 (folded-in ruling), ruled 2026-12-14 option A:**
  sampler carriage is pinned architecturally — at any tex-class
  instruction the sampler handle is in t2 (x7). Supersedes Landing
  2's judgment-call-3 convention. No implementation change (the
  translator and executors already behaved this way); recorded in
  the design amendment §2.1.
- **Grill item 4 (delineated Spike item, own ruling), ruled
  2026-12-14 option A:** Spike's descriptor record gains a sample
  count so dquery.samples executes in Spike like size and levels,
  with a directed test (SPR case 14). The pinned D-ISA-13 byte
  format has no free byte for samples and the block model's §6
  descriptor was NOT widened under this ruling; Spike's
  `img_desc_t.samples` is populated with the model invariant 1
  (every image this model can sample is single-sample; precedent:
  the block checker reference hardcodes nr_samples = 1). Block-side
  samples carriage is a separate later pose.

## Per-stage outcomes

- **Stage 0 (prep):** pins recorded in landing3/RESUME.md (CSR
  census -> 0x8DA; switch encoding; tex bank renumber 3/4/5;
  staging-site census; elimination-pass design; executor
  swap-on-switch discipline).
- **Stage 1 (encodings + design amendment):** isa/lgpu_isa.py SPRS
  group (enc_sprmap/decode_sprmap; enc_sprmap(3) = 0x0C01802B;
  base 30 raises); tools/gen_enc_h.py; tools/lgpu_asm.py
  (spr.map/spr.map.sync with BANK() operand; spr.st/spr.ld
  refused); enc.h x3 byte-identical (above). Docs amended:
  docs/LGPU_SPR_RV32_Design.md (§1.2 rewritten as the bank-mapping
  window; §2.1 sampler pin; §6 Landing 3 bullet),
  isa/LGPU_Shader_ISA_Spec.md (switch group), docs/
  LGPU_SPR_Slot_Table.md (one prose line; layouts unchanged).
- **Stage 2 (Spike):** xlgpu.cc — per-lane g_spr_base, swap-on-
  switch helpers (flush/load/sync), do_sprmap replaces do_sprx
  (base > 29 traps; wait form clears the target triple's busy
  bits), flush before tex source reads + per-bank sync after,
  push/pop flush+load, lgpu.sprmap CSR class, disasm entries,
  reset zeroes the base. spr_directed.c rewritten: 16 cases.
  Tex/stex harnesses restaged to the window form (banks 3/5,
  handles t1/t2). Verdicts: SPR ALL PASS (13 positive, 3 negative,
  3 disasm spot-checks); TEX S3 ALL PASS (38/38 bit-exact); STEX
  ALL PASS; CS HARNESS PASS; SFU 29,771/29,771; run_differential
  PASS. Grill item 4 = SPR case 14 (dquery.samples returns 1).
- **Stage 3 (both interpreter copies, lockstep):** fork
  (mesa-lgpu llvmpipe lp_lgpu_interp.c/.h) and block
  (lgpu blocks/sh lp_lgpu_interp.c/.h + lgpu_sh.c): per-lane
  spr_base (reset 0), swap-on-switch helpers, SYSTEM-arm sprmap
  read, switch arm (base > 29 faults; wait form clears busy
  bits), push/pop flush+reload, tex arm flush before the
  callback + per-bank sync after (dquery excluded — its dst
  field is a register number). Block copy: insn_access SPRS
  branch (write mask = whole window), spr_park_needed switch
  arm (park iff wait bit and any target bank busy) + window
  READ arm (park if a read register's mapped bank is busy;
  window WRITES do not park — the grill-item-2 point-3 marked
  point); lgpu_sh.c install path refreshes the window cache of
  exactly the lanes the install wrote (sh3_sync_window_bank) in
  the iatom/stex/sample branches. Fork copy compiles clean.
- **Stage 4 (translator):** bank renumber (above); staging
  rewritten (final form under "Stage 6 defect" below);
  switch-elimination pass (lp_lgpu_sprmap_elim.h, called from
  codegen() after the setrecon fixup) + directed host test
  (below); staging census re-confirmed (below).
- **Stage 5 (block model):** blocks/checker/m3_async_diff.py
  restaged to the window form (spr.map 3 staging, dst banks 5/6,
  spr.map.sync base 4 readback wait, handles t1/t2). Block chain
  run_m5.sh from cold: ALL GREEN (M0/M1 + ALL M2/M3/M4/M5 GATE
  RUNS PASSED); rtquery pixel-exact (md5 dd9cc4b6... = golden).
- **Stage 6 (verification):** below.

## Storage invariant and directed tests

Implementation: swap-on-switch in all three executors. `spr[]`
stays canonical; x[8..31] is a per-lane cache of the mapped
triple. Flush (x -> spr) before every direct spr consumer (tex
arm, push/pop arm); per-bank sync (spr -> window slots) after
every direct spr write (tex callback return in the fork;
response install in the block shell; pop arm); flush+load
across a switch. Invariant argument: ordinary instructions touch
only x, so between flush points the cache IS the mapped banks'
value and spr is every other bank's; flushing/loading a
non-executing lane is value-preserving (its cache and spr agree
by the same invariant), which makes the warp-wide forms safe.
Busy-bank safety: enqueue flushes first; window accesses to a
busy bank park (reads), so cache == spr for busy banks while
busy; install syncs last (grill item 2 point 3).

Directed tests: Spike spr_directed cases 1 (home aliasing +
push/pop of bank 0), 2 (switch roundtrip), 3 (CSR readback +
pure-wait forms), 4 (base 29), 8 (window-staged push/pop
roundtrip bank 3), 9 (banks 17/18 at base 17, POS0+POS1), 15
(cross-mapping push/pop), 16 (tex interleave: operands staged
into bank 3 through the window, tex.sample 3 -> 5, results read
from x24..x27 with no further switch); block m3_async_diff
restage exercises the same invariant under the async model
(two outstanding samples into banks 5/6, sync-wait readback).

## Elimination pass and its tests

lgpu_sprmap_eliminate(words, n): leaders from B/JAL targets +
post-transfer words; worklist fixpoint over states {base 0..29,
unknown, unreachable}, entry state 0 at word 0; meet =
equal-or-unknown; a marked (divergent) switch poisons its
successors to unknown; jal with rd != x0 and jalr poison
successors; base > 29 poisons and is never eliminated; wait=1
never eliminated; elimination replaces the word with
addi x0,x0,0 (0x00000013) — nop, never relocation.
Host test lgpu_sprmap_elim_test.c: ALL PASS (straight-line
redundancy, disagreeing join 0 / agreeing join 1, marked
poisoning x2, wait=1 never eliminated but establishes state,
call poisoning, loop back-edge, CSR observability — original
vs eliminated streams give identical csrr sequences [3,3,3,0],
out-of-range base 30 never eliminated).

## Staging census (final)

Every literal-register staging site executes at mapping 0 under
the translator invariant (switches exist only inside tex
staging sequences, which switch out and back within the block)
and is fully inside a clobber-declared asm block whose clobbers
cover the window registers it touches: interp result via t6;
rtwrite color x28..x31 + index t1; dquery lod t3 + result pair
x30/x31 + handle t1; csrr via t6; register-named ops (x29/x30,
x30, x29/x30/x31, rs1=rd=t6 sites); memory atomics AMOCAS pair
x28/x29 + x30/x31 + t1 (GPR staging, identity at base 0, no SPR
hazard). No site escapes its block; no fixes were needed. The
tex staging sites themselves are emit_tex_bank (sample, sparse,
store, atomic call sites) — rewritten in Stage 6, below.

## Stage 6 defect and fix (translator staging)

First L3 build: demo gates 5/6 byte-exact, block chain green,
but the CTS regress set showed 8 Pass->Fail changes, all
dEQP-VK.texture.mipmap.2d.image_view_min_lod.*_integer_texel_coord
(deterministic; entire image wrong). Bisect: elimination pass
disabled -> still Fail; base-0 staging -> still Fail; L2-file
bisect build -> Pass. Executor traces (fork tex callback +
interp arms): the lod SSA value was alive in t1 at the switch
but bank 3 slot 2 read 0 at the tex callback.

Root cause, in two layers, both in the translator's staging
form (the executors, encodings and elimination pass were
exonerated):

1. The Stage 4 form staged through a SEQUENCE of clobber-
   declared asm blocks (solo switch, per-chunk moves, tex
   block, sync, readback, home switch). Between two blocks,
   LLVM may materialize the next block's inputs into any
   register it considers free — including window registers,
   whose staged contents are dead clobbers from the
   allocator's point of view. In these shaders the tex
   block's image-handle reload landed in a0 between the
   staging block and the tex block, overwriting the staged
   lod in bank 3 slot 2; every fetch read lod 0.
2. Fix 1 rewrote staging as ONE asm block carrying the values
   through the per-function tex_stage alloca (ordinary LLVM
   stores before the block, loads after; the block loads
   slots/handles from the alloca, stores the readback into
   it). The lod then arrived (histogram correct) but the
   case still failed: the block's constraint string omitted
   ~{x6}/~{x7}, so the allocator placed the alloca base in
   t2 — which the block's sampler load overwrites before
   the readback stores use it as their base — and kept a
   live coefficient pointer in t1 across the block, which
   the handle load destroyed.

Fix 2 (landed): the single block's constraints are
"r,~{x6},~{x7}," + the full-window clobber set. The final form
is the ruled form literally — switch and use inside the same
clobber-declared asm block — with the values crossing the
block through memory, which also removes the operand-count
objection that had motivated the multi-block split (verified
earlier: an 18-register-operand block does not compile,
"inline assembly requires more registers than available").
All 8 cases Pass; the full differential below is clean.
Judgment call: the memory-staged single block replaces the
brief's register-operand single block and Stage 4's
multi-block form; the barrier property the ruling requires
(switch+use in one clobber-declared block, mapping state
never observable mid-sequence) is preserved and strengthened.

## Stage 6 verdicts

- Spike suites (Stage 2, unchanged since): SPR ALL PASS;
  TEX S3 ALL PASS (38/38); STEX ALL PASS; CS HARNESS PASS;
  SFU 29,771/29,771; run_differential PASS.
- Demo gates on the FINAL build, all byte-exact: triangle
  c04b34ff919861e468cd9fe3f76f9df9; texquad
  0904bd97202d8cf4efd65d78a6eb52ac; Mandelbulb 800x600
  e05bda4d9a7a777bad0faebfe7f19f98; SAXPY
  9b86fc537969567a8d61a55fa7b00633; reduce
  62778836f7f40cf0cc601b0327130c1c; rtquery
  dd9cc4b60f89f4252fea3680d620ca70.
- Block chain from cold: ALL GREEN, rtquery pixel-exact
  (Stage 5; block files unchanged by the Stage 6 fix).
- CTS local differential vs the Landing 2 verdict of record:
  - CTS local differential vs the Landing 2 verdict of record
  (all three sets re-run on the final build; the first
  declining run was discarded — it had been contaminated by
  mid-run live-prefix installs during the Stage 6 diagnosis):
  * regress set (6,407): 6,407/6,407 Pass, verdict changes
    NONE, declines 0/0, LGPU_ACCT clean.
  * declining set (146,027): declines 18,670 cases / 18,670
    events, old and new — NO decline growth vs the Landing 2
    local-instrument baseline of 18,670; LGPU_ACCT clean
    (unattributed 0/0). Verdict changes: 8 — six Fail->Pass
    (four glsl.opaque_type_indexing sampler-shadow compute
    cases, one cooperative-matrix matrixmuladd, one
    multisample interpolation) and one Crash->Pass
    (cooperative-matrix spacetodepth) are improvements; one
    Pass->Fail
    (compute.shader_object_spirv.zero_initialize_workgroup_memory.max_workgroup_memory.128)
    Passes 3/3 in isolated re-probe on the final build and is
    recorded as an instability flip, the same accounting as
    the CI recount's one documented flip.
  * pass set (670,959): verdict changes NONE; the executed
    set is identical to Landing 2 — Pass 670,699, Crash 260,
    and the 260 crashes are exactly the ledgered non-coop
    defect-13 exclusion set, so executed DIVERGED = 0 outside
    the ledgered exclusions; declines within the set 214/214
    old/new; LGPU_ACCT clean (unattributed 0/0).
  * The tensorlayout5d instability accounting is unchanged:
    no new instability appeared outside the one declining-set
    flip above, which was re-probed to Pass.

## Judgment calls (all flagged in RESUME.md as made)

1. Mapping CSR pinned at 0x8DA (`lgpu.sprmap`) from the free
   stage-class space (0x8D7/0x8D8/0x8D9 taken).
2. The wait BIT selects the stall (aux bit 0), per grill item
   2's plain/sync construction; the divergent marker is aux
   bit 1.
3. Marked-switch dataflow transfer = unknown (the conservative
   reading of "poisons at the next join"); sound, loses only
   eliminations downstream of divergent switches.
4. Switch funct3/rs2/rd are reserved-ignore (encoder emits 0).
5. Post-retirement, tag 0x06 IS the switch group; the transfer
   retirement is realized by the encoder/assembler refusing
   the transfers + directed tests, since the words now decode
   as switches by construction.
6. Spike CSR writes to 0x8DA do not trap: this Spike version's
   csr_t::write returns void and ignores unlogged_write
   failure, and 0x8DA is outside the read-only quadrant, so
   writes to ALL Xlgpu CSRs are silently dropped (pre-existing,
   uniform). SPR case 13 asserts the write is ignored. The
   ISA-level write-illegality IS enforced by both Mesa
   interpreters' SYSTEM arms.
7. Grill item 4 fill: Spike img_desc_t.samples = 1 (model
   invariant; the pinned descriptor byte format has no
   samples byte and was not widened).
8. Multi-block staging deviation (Stage 4) and its Stage 6
   replacement by the memory-staged single block (above).
9. dquery excluded from the tex-arm destination-bank sync
   (its dst field carries a register number, not a bank).

## Commits (local only, NO pushes)

- lgpu — encodings, block-model window execution, design
  amendment, this record (the commit carrying this file).
- mesa-lgpu **ef5314e** — fork interpreter window execution,
  translator switch staging + elimination pass.
- riscv-isa-sim **84299f8** — Spike switch execution,
  restaged directed suites, dquery.samples.
All three are local commits on top of the pushed Landing 2 /
recount tips (lgpu 3cff63c, mesa-lgpu e39583e, riscv-isa-sim
ab05b4f). Nothing was pushed.
