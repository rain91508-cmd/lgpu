---
kind: audit
date: 2026-12-06
topic: coop-matrix-diagnosis
queue-id: none
blocks: []
supersedes: []
---

# Cooperative matrix (census #9 + #11, 30 cases) — diagnosis

Diagnosis session 2026-12-06, on top of the fix-batch record
(item 6b, blocked). All evidence in `/Local/chenpeng/coop-diag/`
on whss5. No code changes were landed; the one scratch build
used as a control was fully reverted and the pristine state
re-verified (below).

## Verdict

**One mechanism covers all 30 cases. The CS shim's fixed
per-lane stack is smaller than the compiled frame of every
program in this family, so adjacent lanes' frames overlap and
each lane's low frame is overwritten by its neighbour's
high-frame array traffic.**

Of the three candidate sides: the translator's address
arithmetic is correct (verified instruction-by-instruction
against the NIR); the interpreter executes no access the
program does not make (the faulting access is the program's
own param-pointer reload, fed a corrupted value); the defect
is on the shim side — the per-lane stack allocation
(`LP_LGPU_CS_STACK_PER_LANE`, 64 KiB, `lp_lgpu_cs.c`) does
not cover the frame the translator legitimately emits
(83,936–84,816 B for these programs). The missing coverage is
per-lane stack bytes, not an SSBO range: the descriptor chain
never gets to run.

Crash vs Fail is decided by which aliased slot is consumed
how: the spilled param-block pointer consumed as a pointer
gives the khr_b sint8/uint8 crash; per-element
predicate/coordinate arrays consumed as data give suppressed
stores and wrong values for the other 28.

## The family

30 cases = 10 distinct shaders × 3 parents
(`compute.pipeline`, `compute.shader_object_binary`,
`compute.shader_object_spirv` — the parents share the shader,
so they share the verdict). khr_a: float16/sint8/uint8 Fail.
khr_b: float16 Fail, sint8/uint8 Crash. khr_r:
float16/float32/sint32/uint32 Fail. All translate with zero
declines. The shaders are VK_NV_cooperative_matrix2
tensor-layout programs (`tensorlayout5d`, dims
{4, 4, 32, 16, 8}, spans {1, 4, 8, 4, 8}, load slice offset
−1 per dim, store slice offset {1, 2, 1, 0, 1}, clamp mode
constant) that lavapipe lowers before the translator: each
arrives as a ~12,000-word fully-unrolled scalar SSBO program
(128 guarded `@store_ssbo` blocks; the guards are the
clamp-mode in-bounds predicates).

## Crash trace (khr_b sint8)

Method: temporary instrumentation in the interpreter's
`translate()` (scratch patch, reverted) that aborts with a
full state dump on any non-SLM access below 16 MiB, run
single-threaded. The trace is deterministic and reproduces
the recorded fault exactly:

- Faulting access: guest address **0x108**, at pc=11284
  (word 2821), instruction `0x10053503` = `ld a0, 0x100(a0)`.
  This is the **first** store block of the program — the
  preceding ~2,800 words are the unrolled coordinate
  computation for all 128 elements.
- Warp state: a tail warp with 8 lanes; only lane 7 active
  (active=0x80, exited=0x7f — lanes 0–6 had already
  endpgm'd). Lane 7's base register held **0x8**, so the load
  read 0x8 + 0x100 = 0x108.
- The instruction sequence is the compiled form of the NIR
  block

  ```
  %1185 = @load_const_buf_base_addr_lvp (1)
  %1187 = %1185 + 48
  @store_ssbo (value, %1187, offset)
  ```

  compiled as: `idx` (=1) loaded from its stack slot;
  `a0 = t4 + idx*8`; `ld a0, 0x100(a0)`; `ld a0, 0x30(a0)`.
  In the translator's model (`lp_lgpu_nir.c`:
  `load_const_buf_base_addr_lvp` → `param_qword_dyn`;
  `store_ssbo` 64-bit form → `cs_ssbo_base` deref) this is:
  read param qword 33 = `constants[1]` (the descriptor-heap
  base VA the CS shim publishes in the param block), then
  deref `*(heap + 48)` = the binding-3 descriptor record's
  base field (the output SSBO), then store at base + offset.
  With the param pointer intact the first load reads
  param+264. **t4 — the reloaded param-block pointer — was
  0**, so the load read guest 0 + 8 + 256 = 0x108 instead.
  The interpreter's `translate()` is identity outside the
  SLM aperture `[0xFFFE00000000, +slmsize)`, so guest 0x108
  is a raw host dereference: SIGSEGV at 0x108, the recorded
  fault address.
- Provenance of t4: `ld t4, 0x6d0(sp)` at pc=11084 reloads
  the entry spill `sd a0, 0x6d0(sp)` at pc=68 (a0 = the
  param block at launch). The spill slot's *physical*
  address is the defect:

  - Prologue frame: `addi sp, sp, -0x7f0` +
    `sub sp, sp, 0x14350` = **84,800 B** of frame on a
    **65,536 B** per-lane stack slice → 19,264 B overrun.
    Lane g's frame `[sp−84800, sp)` reaches 19,264 B into
    lane g−1's slice; lane g's frame offsets
    [0, 19264) alias lane g−1's frame offsets
    [65536, 84800) — the region where the previous lane
    keeps its high demoted-SSA arrays (array bases at
    frame offsets 0x6D0 + k·0x800). (Warp 0 lane 0's low
    frame underflows the stacks arena base by the same
    19,264 B, into the heap.)
  - With the trace's actual addresses: lane 7
    sp = 0x731394081720; its spill slot =
    sp − 84,800 + 0x6D0 = 0x73139406D2B0, which is
    **lane 6's frame offset 0x106D0** — exactly the base
    of demoted array #32 (0x6D0 + 32·0x800). Lane 6's
    array traffic overwrote lane 7's spilled param
    pointer; the cell held 0 when lane 7 reloaded it.
    Every lane's spill slot is aliased the same way; this
    case crashes because the corrupted value is consumed
    as a pointer, and is 0.

## Frame census (all 10 programs)

Measured from each program's prologue (LGPU_DEBUG words
dump, sim arm):

| program | words | frame (B) | over 64 KiB |
|---|---:|---:|---:|
| khr_a float16 | 12,043 | 84,064 | 18,528 |
| khr_a sint8 | 11,864 | 84,064 | 18,528 |
| khr_a uint8 | 11,864 | 84,064 | 18,528 |
| khr_b float16 | 12,245 | 84,816 | 19,280 |
| khr_b sint8 | 12,152 | 84,800 | 19,264 |
| khr_b uint8 | 12,152 | 84,800 | 19,264 |
| khr_r float16 | 12,043 | 84,064 | 18,528 |
| khr_r float32 | 12,040 | 83,936 | 18,400 |
| khr_r sint32 | 12,040 | 83,936 | 18,400 |
| khr_r uint32 | 12,040 | 83,936 | 18,400 |

Every program in the family overflows the 64 KiB slice.
(khr_b float16 has the largest frame yet only fails —
again, crash vs fail is which slot is consumed, not how
big the overflow is.)

## khr_a wrong values (sint8 representative)

Method: a verification-only Vulkan layer (scratch, modelled
on the statistics investigation's query-dump layer) dumping
every host mapping ≥ 4 KiB on both arms; the output SSBO is
the 256 KiB mapping the CTS pre-fills with the sentinel
**123** ("store didn't touch this position"). Inputs are
byte-identical across arms.

- Output diff: **448 of 65,536 elements differ, all of
  them (ref 0 → sim 123)** — the sim kept the sentinel:
  those stores never landed. No wrong value is written
  anywhere in the output; every other output byte matches
  the reference arm exactly.
- First divergent element: output linear index **24,705**
  = 5D tensor coords **(1, 2, 1, 0, 1)** under dims
  (4, 4, 32, 16, 8), strides (16384, 4096, 128, 8, 1).
  The reference stored a loaded element (value 0); the
  sim stored nothing.
- The full divergent set is one band: i0 = 1,
  i1 ∈ {2, 3}, i2 ∈ [1, 8], i3 ∈ [0, 3], i4 ∈ [1, 7] —
  the elements of two adjacent matrix slices, i.e. one
  subgroup pass's store band. That is the signature of
  the store path's per-element predicate/coordinate
  arrays (which live in the aliased frame region) being
  overwritten for that band — the stores were suppressed
  as if out of bounds — not of a layout-arithmetic error,
  which would remap every slice systematically and write
  wrong *values*, not retain sentinels in one band.

## Decisive control

A scratch build changing **only**
`LP_LGPU_CS_STACK_PER_LANE` (64 KiB → 256 KiB) in
`lp_lgpu_cs.c`: **all 30 cases Pass on the sim arm, zero
declines** (`coop30_bigstack.jsonl`). A translator
address-arithmetic defect cannot be affected by the
interpreter's stack size; stack placement is the only
variable the experiment moves. The scratch changes (this
constant, the `translate()` trace, an NIR dump hook) were
then fully reverted, the pristine build reinstalled, and
the recorded state re-verified: khr_b sint8 Crash,
khr_a sint8 Fail, fork tree clean at `db706b0`.

## Fix shape (described, NOT landed)

1. **Size the stack to the program.** Add a frame-size
   field to `lp_lgpu_program`, measured at codegen (the
   translator already post-processes the emitted `.text`;
   the entry prologue's total sp adjustment is the frame
   size), and have `lp_lgpu_cs_func` allocate per-lane
   stacks of `max(LP_LGPU_CS_STACK_PER_LANE, frame)`.
2. **Fail loudly, never corrupt.** If a program's frame
   exceeds what the shim will allocate, decline at
   translation time (native fallback) rather than running
   it into a neighbour's frame. Silent cross-lane
   corruption is the worst failure mode this model can
   produce: it manufactures wrong answers in unrelated
   lanes.
3. **Audit the same contract** in the FS shim
   (`lp_lgpu_fs.c`) and the VS shim — same fixed-stack
   pattern, smaller frames today — and in the lgpu block
   model's SH, whose 64 KiB CS stack the fork's constant
   was matched to (see the comment in `lp_lgpu_cs.c`).
4. Stopgap, if ever needed ahead of (1): raise the
   constant to 128 KiB. It covers the observed maximum
   (84,816 B) with headroom, but any fixed constant
   remains a latent bound on unbounded unrolled
   programs; (1) + (2) are the real fix.

Size estimate: small — one struct field plus a prologue
measurement in codegen, one allocation expression in the
CS shim, the two audits. The coop30 caselist is the
regression gate.

## Environment caveat for future runs

`run_arm.py` invocations need the LLVM lib dir
(`/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu`,
for libc++) in `--ld-library-path` in addition to the Mesa
prefix; without it the ICD fails to load and every case
records as a no-verdict "Crash" — a different signature
from this family's in-shader crash, which attributes its
translations before dying. This session's first harness
run hit the loader variant; every result above is from
runs with the complete library path.

## Evidence

`/Local/chenpeng/coop-diag/` on whss5: `khrb_trace.log`
(interpreter trace), `khrb_full.log` (NIR + words dumps +
trace), `words_*.log` (per-program words dumps),
`layer/bdump.c` + `dump-ref/` / `dump-sim/` (output-buffer
dumps), `coop30_bigstack.jsonl` (control run),
`restore2.jsonl` (pristine-state re-verification).

## Landing (2026-12-06)

Landed in the Mesa fork as commit `3108963` (branch lgpu-sim,
local only, on top of `db706b0`). No lgpu-repo code change: the
SH audit cleared with evidence (below). All verification on
whss5; evidence in `/Local/chenpeng/coop-fix/`.

### The frame-size mechanism as implemented

- **Measured at codegen**: `lp_lgpu_measure_frame()` in
  `lp_lgpu_nir.c`, run by `codegen()` on the accepted attempt's
  `.text`. It decodes the entry prologue's sp adjustments — the
  immediate `addi sp, sp, imm` plus the materialised-constant
  form (`lui`/`addi`/`addiw`/`slli` into the register a
  `sub sp, sp, reg` subtracts), interleaved only with
  callee-save stores — and stops at the first word outside that
  vocabulary, and 64 words past the last adjustment regardless,
  so body code is never mistaken for prologue. A prologue that
  writes sp in a form the scan cannot evaluate declines the
  program rather than running it unmeasured. Validation: the
  scan reproduces this note's frame census exactly for all 10
  family programs (83,936 / 84,064 / 84,800 / 84,816 B), both as
  a prototype over the diagnosis's words dumps and as the
  landed build's own debug line over the 30 cases.
- **Carried on the program**: `lp_lgpu_program.frame_size`
  (`lp_lgpu_nir.h`), set for every translated program.
- **Consumed by the CS shim**: `lp_lgpu_cs_func` provisions
  per-lane stacks of `max(LP_LGPU_CS_STACK_PER_LANE,
  frame_size)`, the frame 16 B-aligned; the 64 KiB constant is
  now the floor, not the size. For this family the provision is
  84,816 B per lane where the frame previously overran a
  65,536 B slice.

### The cap and its derivation

`LP_LGPU_FRAME_MAX` = 256 KiB per lane, enforced at translation
time: a program whose measured frame exceeds the bound declines
(LGPU_ACCT kind `codegen`; the caller keeps the native JIT)
instead of running. Derivation: the CS launch path provisions
one stack arena per workgroup, and a workgroup has at most
1,024 lanes (llvmpipe's `max_threads_per_block`), so the
worst-case arena at the cap is 1,024 × 256 KiB = 256 MiB per
workgroup — the most the launch path will provision. The FS
shim's fixed per-lane allocation is also 256 KiB, so the same
cap bounds FS frames by that allocation by construction. The
VS shim's fixed stack is smaller, so VS programs decline past
`LP_LGPU_VS_FRAME_MAX` = 2,048 B (the shim's own constant, now
shared). Net invariant: every translated program's frame fits
the per-lane stack its shim provisions, and anything larger
never runs on the sim path — silent cross-lane corruption is
impossible by construction in all three shims.

### Audit outcomes (same fixed-stack contract)

- **FS shim** (`lp_lgpu_fs.c`, fixed 256 KiB per lane):
  **cleared, no code change.** The translation cap equals the
  allocation, so no translated program can overrun it.
  Measured FS frames are far below: peak 2,032 B (the fractal
  gate shader, 19,559 words), texquad 32 B, triangle 0;
  CTS samples (statistics / vertex-input / texture / GLSL
  heads) peak at 32 B.
- **VS shim** (`lp_lgpu_vs.c`, fixed 2,048 B per lane):
  **risk closed at translation, no allocation change.** The
  fixed slice previously had no check; its size is now the
  shared `LP_LGPU_VS_FRAME_MAX` constant and VS programs past
  it decline. The shim engages only through draw's LLVM
  pipeline (gate apps, block capture); measured VS frames
  there are 0 B, and no VS translation occurs at all in the
  sampled CTS sets (the Vulkan path does not route VS through
  draw there).
- **Block-model SH** (`blocks/sh/lgpu_sh.c`: CS dispatch at
  `LGPU_M4_CS_STACK_PER_LANE` = 64 KiB per lane, v1/slot paths
  at 256 KiB per lane): **cleared with evidence, no code
  change.** The SH runs a fixed program set, measured
  exhaustively from the chain's own comp dumps (70 logs, 15
  distinct streams): the CS kernels are leaf 2,032 B,
  lbvh_main 5,136 B, lbvh_generate_ir 5,584 B, morton_sort
  38,880 B — the maximum is 59% of the 64 KiB slice (26,656 B
  of headroom; morton_sort is the binding case if the kernel
  set ever grows), and every graphics-path program is
  ≤ 2,032 B against 256 KiB.

### Verification

- coop30 caselist, sim arm: **30/30 Pass, 30 translated,
  0 declined** — the new decline path does not fire for the
  family (frames 83,936–84,816 B ≤ the cap, provisioned in
  full); ACCT otherwise unchanged. Pre-fix state: khr_b
  sint8/uint8 Crash, the other 28 Fail.
- Cross-checks on the closing build: SLM explicit-layout set
  **1,176/1,176 Pass, 0 declined**; statistics set **333/333
  Pass, 0 declined** — identical to the fix batch's closing
  build; no new declines anywhere from the frame bounds.
- Gates: triangle `c04b34ff…`, texquad `0904bd97…`, SAXPY
  `9b86fc53…`, reduce `62778836…` byte-exact in both modes.
  Mandelbulb: native `e05bda4d…` (the golden); the sim render
  was again off-golden, with a third distinct md5
  (`2b2ace2a…`, after `ce1136e7…` in the batch record and
  `b7e2f45c…` earlier in this session) — the pre-existing
  nondeterminism under separate diagnosis, not chased here.
- Block chain: `run_m5.sh` currently stops at the comp5
  graphics step — the rtquery capture run segfaults (rc 139)
  after many FS executions. **Control: the identical segfault
  reproduces 3/3 on the pristine `db706b0` build with this
  change stashed**, so it is not a regression of this landing;
  it belongs to the same FS-path fragility family as the
  Mandelbulb phenomenon under separate diagnosis. The chain's
  kernel-compile steps (all four BVH kernels) pass on the
  fixed build, and the SH audit evidence above is taken from
  this run's comp logs. The chain was last fully green at the
  bus-atomic landing; which later change or machine-state
  shift made the rtquery capture run segfault deterministically
  is a question for the FS-path diagnosis, not this landing.
