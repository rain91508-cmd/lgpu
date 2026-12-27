---
kind: landing
date: 2026-12-06
topic: fallback-batch
queue-id: none
blocks: []
supersedes: []
---

# Fallback-retirement batch — 2026-12-06

Working the decline census's greedy curve
(`decline-census-2026-12-06.md`) in the Mesa fork's LGPU
translator/tex stack: convert fallback passes into on-LGPU
passes, one feature at a time, under the divergence-batch
discipline (diagnose the real gate first, fix at the source,
verify on the census blocked-case set, gates + regression after
each landed item, local commits only — no pushes, no CI).

Start state: run-15 standing — DIVERGED 0, declines 146,027
cases / 306,860 events. Fork at `95fce84`, lgpu at `7955a0b`.

## Landed

### 1. tex_non2d — retired in full (fork `5feb3b9`)

Census: 74,524 cases. Mechanism as found: the translator's
`xlate_tex` dim gate was the only 2D-only piece in the stack —
the tex op encoding is dimension-agnostic (4 coords + lod in the
f-group) and the gallivm sampler service keys on the static
texture state's target. Fix: accept dims {1D, 2D, 3D, CUBE, BUF}
+ array forms; apply the native path's 1D-array layer remap
(NIR coord slot 1 → gallivm slot 2, slot 1 zeroed). Shadow /
sparse / MS / subpass / external stay gated.

Verified: smoke 441/441; blocked set **74,524/74,524 Pass, zero
divergences; 74,470 retired in full**. Residual 54 cases with
named successors: 44 cases / 445 events `tex src: offset` (the
tex_offset feature layered behind the dim gate, mostly
`glsl.texture_gather`), 10 cases / 12 events untraced image
handle slot (blit_image shaders; tex_handle_tracing territory).
The 29 push_descriptor uniform_texel_buffer cases were retired
by the BUF addition. Gates byte-exact both modes; regression
sample 6,407/6,407 Pass, 0 declines.

### 4. io_input_nonfloat — retired in full (fork `94e65de`)

Census: 6,806 cases. Two mechanisms under one reason string:

1. Flat integer FS inputs. `xlate_load_input`'s FS path rejected
   every non-float input. Integer varyings are only ever flat,
   and the interpreter's FLAT interp returns the a0 coefficient's
   bits untouched, so integer inputs ride the same path
   unconverted: the gate now requires FLAT for non-float inputs
   instead of rejecting them, and the def is recorded with the
   input's real float-ness.
2. Struct / array-of-struct FS inputs (448 interface_matching +
   14 glsl.linkage.varying.struct + a few). `collect_io_info`
   recorded only the variable's base slot, with the struct's own
   non-float base type, so every member load looked unknown.
   IO info is now collected per leaf slot by walking the
   variable's type (structs/interfaces, arrays, matrices), and
   `xlate_load_input` looks mode and float-ness up at the member
   slot (`base + io_offset/4`).

Verified: blocked set **6,806/6,806 Pass; 6,803 retired in
full**; the 3 residuals decline on `load_sample_id` (fs_state).
Gates byte-exact; regression 6,407/6,407 Pass, 0 declines.

### Stage-state intrinsics + demote (fork `f965a87`)

One commit covering three census features whose mechanisms were
all "no case in the intrinsic switch; the stage shim already
serves (or can serve) the value":

- **fs_state** (103 cases): `load_front_face` and
  `load_helper_invocation` read the FACING / HELPER CSRs;
  `load_sample_id` reads SAMPLEID (the FS shim serves 0 — the
  sim rasterizes single-sample per stamp invocation). HELPER
  was hard-wired to 0 in the FS shim; the shim now publishes
  each stamp lane's born-dead flag in its CSR block.
  **96/103 retire in full.** Residuals: 5 `glsl.demote.*_deriv`
  cases whose shaders also use demote_if, and 2
  `fragcoord_msaa` cases gated behind bindless_image_store.
- **instance_id** (14 cases): `load_instance_id` reads the
  INSTANCEID CSR the VS shim already serves. The feature's own
  reason is retired in all 14 cases; each still declines once
  on the layered successor **load_base_instance**, which has no
  channel yet (see Blocked).
- **demote** (112 cases): NIR demote is exactly the
  interpreter's kill word (side effects stop, data flow
  continues, the lane counts as helper for derivatives) — an
  `emit_kill` beside `emit_endpgm` plus the case. Retires where
  demote is the only demote form; most of the set's shaders
  also use **demote_if**, which stays declined (successor).

All sets Pass on the sim arm; gates byte-exact; regression
6,407/6,407 Pass, 0 declines.

## Not landed — diagnosed

### 5. subgroup_id — patch reverted; successor defects named

Census: 6,750 cases (all cooperative-matrix subgroupscope).
The lowering itself is one case in the switch —
`local_invocation_index >> 3` over the same CSR expression as
`load_local_invocation_index` (subgroup size 8) — and it is
correct: with it, thousands of subgroupscope cases (negate,
add, mul, matrixmuladd, load/store, convert, composite…) pass,
all using subgroup_id for fragment addressing. But the blocked
set does not retire:

- 2,958 cases retire in full; 3,792 keep declining on layered
  successors (10,362 events remain over the set);
- **564 cases become new divergences**: 444 Fail — every
  32-bit cross-lane row reduction (reduce_sum/min row, rowcol,
  2x2; column reductions, which are register-local, all pass;
  float16 row reductions pass) — and 120 Crash
  (clamprepeat / clampmirrorrepeat matrix loads, 24/24 each,
  plus 72 crashes in other families in the set).

Per the batch rule (a retired decline that becomes a Fail is a
new divergence, worse than the fallback), the patch was
reverted and the item is **not landed**. What was established
about the exchange defect: the interpreter's `shfl.idx` is
correct in isolation (standalone unit test, both x- and
f-forms, all 32 lanes); the translator's encoding matches the
interpreter's decode field-for-field; the CS shim's TID /
subgroup decomposition matches the native chunk definition.
The defect is therefore in the interaction — translator staging
around the shfl inline asm under register pressure, codegen, or
warp-state handling of the gather patterns these shaders use
(shuffle with computed indices incl. negative / wrapped
selectors guarded by bcsel) — and was not isolated within this
batch. A trial fix (register-constrained operands in
`emit_shfl_idx`) made the probe set worse (3 crashes of 5) and
was also reverted. The clamp crash (silent segfault after a
fully-translated 802-word CS program) is a second, separate
unisolated mechanism in repeat/mirror matrix-load addressing.
Successor features: subgroup_ops (the exchange path) and the
clamp addressing; subgroup_id lands for free once they are
fixed — the one-case patch is recorded in this batch's working
notes (`/Local/chenpeng/fbatch`, `item5_patch.py`).

### def_capacity — gate lift reverted (execution cost)

Census: 166 cases, reasons `def index out of range` /
`phi def index out of range` — both are the single
`LGPU_MAX_DEFS 16384` bound; every def-indexed array is
heap-allocated per translation, so the raise (to 65536) is a
pure constant change. It was tried and reverted: the blocked
set is giant cooperative-matrix shaders (spacetodepth family),
and with the gate lifted one case consumed 26+ minutes of CPU
without finishing (killed) — whether the time goes to LLVM
codegen on a >16k-def function or to scalar-interpreter
execution of the resulting kernel was not determined, but
either way the set cannot be verified or run at CI scale until
that cost is understood. Not landed.

### f64_alu — not attempted past diagnosis

Census: 1,121 cases. The gate is a single check
(`def->bit_size == 64 && out_float`), but the op bodies behind
it are f32-shaped: fabs masks 32 bits, fmin/fmax/fsqrt/ftrunc
route to f32-only helpers, ffloor/fceil/fround_even/fsign are
built from f32 constants and helpers, frcp/frsq build f32
constants. The width-generic subset (fadd, fsub, fmul, fdiv,
fneg, the fcmp family) could be lifted safely but does not
retire whole cases — the census op list shows cases mix in
fsqrt/fmin/fabs — so no partial lift was landed. Landing this
feature means width-parameterizing the helpers op by op
against the native path's exact semantics.

## Blocked — design questions

### Items 2/3/6/7/8 (tex_handle_outside, image_load, image_store, image_atomic, tex_in_cs) — one work unit, one contract question

Census: 13,833 + 9,839 + 5,134 + 4,636 + 4,265 cases.
Diagnosis (consumer census proven by instrumented sample, 271
cases / 777 uses): every non-plumbing use of a handle def is an
`iadd` — the handle chain feeding the bindless image intrinsics
one link below; the prepass's plumbing fixed-point breaks
because `bindless_image_store`/`atomic` have no def, so their
src uses count as non-plumbing. The prepass fix is designed
(mark image-intrinsic src[0] uses as plumbing; assign image
slots in the resolution pass). The stage split makes CS the
center of gravity (tex_handle_outside CS 14,123 events;
image_load CS 13,393; tex_in_cs 17,927), and CS tex support is
the shared prerequisite.

**The blocker is the CS param block.** The FS handle area
(qwords 0..3 table bases, 4..35 handles) is pinned in ISA
spec §9 (`isa/lgpu_isa.py`, generated into `lgpu_enc.h`). The
CS param block is 48 qwords — SSBO bases 0..31, const bases
32..47 — with no handle area, and the translator reads handles
stage-independently at `LGPU_PARAM_FIRST_HANDLE_QW + slot`,
which in CS would alias SSBO bases 4+. Supporting CS tex (and
with it the CS-majority image family) needs a §9 amendment:
the natural shape is appending the FS-identical handle area
after the CS buffer area (table bases 48..51, handles 52..83,
CS_QWORDS 48 → 84) with a stage-dependent handle base in the
translator, the CS shim publishing tables/handles via the FS
shim's builder (shared through `lp_lgpu_tex.c`), and the block
model's CS contract following. That is an ISA-contract ruling,
not a batch-worker improvisation, so the unit is stopped here
with the diagnosis complete and the implementation designed
(prepass fix, F3_LOAD via the FETCH path for image_load,
image_store's texel write path in the callback).

**image_atomic additionally** has no encoding room: all 8
tex funct3 values are used and aux is 2 bits. It needs its own
encoding decision (a sibling funct5 or another extension)
independent of the param question.

### Remaining tail (not landed, in greedy order)

- **multi_function** (3,464): `multiple_function_impls` — the
  translator compiles only the entrypoint impl; supporting
  multi-function NIR (helper functions in linked/library
  shaders) needs an inlining / multi-impl design.
- **load_output** (3,462): FS framebuffer fetch — needs the
  interpreter to read the tile color buffer mid-shader (an RT
  readback path in the FS shim/interp contract).
- **tex_shadow_sparse** (2,454 cases; 94,398 events): sparse
  feedback needs a residency-code result channel in the tex
  op; shadow-compare sampling is the layered piece behind it.
- **alu_8bit** (1,519) / **alu_16bit** (668): width gates in
  the ALU emitter; narrow-int semantics at def boundaries need
  the same op-by-op audit as f64_alu.
- **ubo_in_vs** (1,048): the VS shim's param block is a zeroed
  static block — publishing UBO bases for VS is the same
  contract class as the CS handle area.
- **derivatives** (1,044): quad derivatives of arbitrary
  values in the FS interpreter — a subsystem piece, not an
  emitter case.
- **view_index** (411): no CSR/param channel for the view
  index (multiview) — contract question of the same class as
  load_base_instance (14 cases, above: recommend a stage CSR
  beside INSTANCEID, 0x8D8, in the ISA pin).
- **ssbo_size** (560): buffer sizes are not published
  alongside the bases in any stage's param block — contract.
- **atomics_breadth** (324): not diagnosed in this batch.
- **tex_query_size** (310): the F3_SIZE service exists in the
  FS callback; the missing piece is a translator emit form
  that returns the packed qword in an x register (the existing
  `emit_tex` f-group form cannot read it back). Bounded
  translator work; CS side waits on the param question.
  image_size (186) is the same form over bindless handles and
  waits on the image prepass.
- **tex_offset** (53 census + 44 layered behind tex_non2d):
  bounded — stage the constant offsets in f-group slots
  base+5..7 and pass an offsets array through the tex-service
  wrapper; no ISA word change.
- **demote_if** (successor to demote): needs a per-lane
  predicated kill; the mask machinery expresses kills only for
  the current active set.
- **codegen_setrecon** (30): codegen-kind declines, not
  diagnosed. **interp_sample_offset** (26), **fs_no_color**
  (11), **shader_clock** (4 — needs a clock source decision),
  **store_output_nonconst** (3): not attempted.

## Sequencing note

Items 4 and 5 were taken before 2/3 (against strict greedy
order) because both were pre-diagnosed one-case lowerings
sharing one build; items 2/3/6/7/8 form one subsystem unit
whose diagnosis had to precede implementation — and whose
blocker turned out to be contractual, above.

## Totals

Measured per-set retirements (aggregate-over-set deltas; the
census's chunk-composition caveat applies):

- tex_non2d: 74,470 of 74,524 retired in full.
- io_input_nonfloat: 6,803 of 6,806.
- fs_state: 96 of 103. instance_id: reason retired 14/14,
  0 in full (load_base_instance successor). demote: retires
  only where unconditional (most of the 112 remain on
  demote_if).
- subgroup_id: NOT landed (2,958 would-be retirements held
  with the patch).

Decline cases: 146,027 → **≈64,650** (81,373 measured
retirements). Events were not re-measured globally; a full
recount is the CI run the push decision gates. DIVERGED stays
0: every landed item verified all-Pass on its blocked set with
gates byte-exact and the 6,407-case regression sample clean.

Fork local tip: `f965a87` (commits `5feb3b9`, `94e65de`,
`f965a87` over origin `95fce84`). Nothing pushed.
