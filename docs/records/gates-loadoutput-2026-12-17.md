---
kind: landing
date: 2026-12-17
topic: gates-loadoutput
queue-id: none
blocks: []
supersedes: []
---

# Gates load_output landing record — 2026-12-17

**Ruling (user, 2026-12-17): A — the documented fbfetch extension:
the same gfxio op, selector = output index, entry published from
the live tile pointer.** Local commits only; no pushes.

Repos at landing: lgpu b59a039 + this record; mesa-lgpu 474eb63 +
the change below; spike 6812514 (untouched). lgpu_enc.h md5
e268047bf2831059d680f4f702d66b50 in all three copies — no
encoding change; the fbfetch op (GFXIO funct3 2) already existed.

## The family, re-measured

The Dec-6 decline census carried the token
('FS','xlate','intrinsic_outside_S2_subset:_load_output') at
3,536 events / 3,462 cases. Reconstruction against the current
ledger: a fresh LGPU_DEBUG census over the 14,061 cases the
item-9 landing run (decliningLand) records as xlate-declining,
attributed per case from the first unhandled-intrinsic line of
each decline's NIR dump (the translator stops at the first
failure, so the first line is the cause). The reconstruction is
set-identical to the Dec-6 family: **3,462 cases / 3,536
events** (3,150 blend_operation_advanced + 312
extended_dynamic_state by name).

**Stop-condition check:** the io_semantics fb_fetch_output flag
was read off the first @load_output line of every member's NIR
dump: {True: 3536} — every load_output in the family is on the
fb_fetch_output var. No member carries the own-value-readback
form; the stop condition did not trigger, and nothing was
absorbed. (The translator still declines that form, under its
own reason — see below.)

## Mechanism

lvp lowers advanced blending into the fragment shader with
nir_lower_blend — from lvp_pipeline.c for static pipelines and
from lvp_execute.c's draw-time clone for dynamic blend state —
and sets the blend unit to passthrough. The lowered shader reads
the framebuffer DESTINATION color at its own position via
nir_load_output (4 components, offset 0, io_semantics.location =
FRAG_RESULT_DATA0 + rt, fb_fetch_output set) and computes the
blend itself; when the destination is read the lowering marks
the shader sample-shading, so multisample variants execute in
the per-sample tier. Natively, gallivm routes only
fb_fetch_output loads to fs_iface->fb_fetch (lp_state_fs.c),
which reads the LIVE tile pointer (color_ptr_ptr[cbuf]) at the
invocation's own sample — no snapshot, no bounds check.

## The lowering (translator, lp_lgpu_nir.c)

New case nir_intrinsic_load_output -> xlate_load_output, beside
store_output. FS only. Guards, each declining under its own
reason: not fb_fetch_output ("load_output outside the
fb_fetch_output form" — the own-value readback, a different
semantics the native JIT serves from its output registers;
never given fetch semantics); rt = location - FRAG_RESULT_DATA0
outside [0, PIPE_MAX_COLOR_BUFS); non-zero constant offset
required to be 0; dest not 32-bit or component window past 4.
The selector names a new slot kind, tex_slot_for_fb_output(rt):
slot identity is partitioned by the is_fb_output flag, as for
the item-9 index form, so an output slot can never alias a
descriptor, image or index slot for the same numeric key. The
sample index is staged as a SAMPLEID CSR read — the executing
sample in the per-sample tier, 0 in the single tier, matching
the native fetch in both — and the value is extracted/bitcast
exactly as the subpass form's. The executor service
(lp_lgpu_tex_fb_fetch) and the interpreter are unchanged; the
two-copies rule is not triggered.

## Publication (shim: lp_lgpu_fs.c, lp_lgpu_tex.c)

lp_lgpu_fs_prepare gains the draw's pipe_framebuffer_state
(all four rasterizer call sites pass &scene->fb). It stashes
the framebuffer cbuf count and dimensions plus the variant
key's per-output formats and sample counts in thread-locals.
The frag func assembles, per launch, a lp_lgpu_fb_outputs
record: for each bound output, the surface ORIGIN behind the
stamp's live color pointer — color[rt] addresses the stamp's
top-left texel of the surface's selected layer/view, so the
origin is that pointer walked back by the stamp anchor
(y * stride + x * blocksize) — with the launch's row stride,
sample stride and view_index.

In lp_lgpu_tex_build_tables (new fb_outputs parameter; the CS
call site passes NULL), an fb-output slot publishes ONE fetch
entry in exactly the item-5 subpass form: is_fetch set, a
texture-functions record carrying the key's per-output format,
img_entry_samples / img_entry_sample_stride from the key. Two
form points: the rasterizer's color pointer already selects
the launch's layer/view, so desc.img_stride is 0 (the service's
layer term vanishes) and desc.depth is view_index + 1 (its
layer bound admits exactly this launch's layer); the entry is
rebuilt at every stamp launch, so the description is always
the launch's own. The registered extent covers the whole
surface including the MS sample planes.

Refusal discipline (the standing publish rule — bound state is
never invented): an fb-output slot with no launch outputs (CS),
an output past the launch's nr_cbufs, or an output with no
surface bound refuses publication and the launch falls back. A
selector naming such an output therefore never reaches the
service; a hand-forged selector at run time meets the service's
established discipline from item 5 — an entry without the fetch
flag faults the warp.

## Directed evidence (same-draw ordering)

directed/lo_check.c: VK_EXT_blend_operation_advanced, blend op
MULTIPLY, plain pass-through fragment shader (all behaviour
under test is lvp's lowered destination read); ONE draw of two
overlapping quads over a cleared surface. The overlap region's
result provably differs between reading the LIVE tile
(S2 * (S1 * C0)) and a draw-start snapshot (S2 * C0); the
checker asserts the two differ by construction and verifies
every pixel against the analytic model with intermediate UNORM
quantization. Two cases: single-sample and 4xMSAA with resolve
(the MS case exercises the per-sample tier's fetch staging).
Result on the final build: native control arm PASS both cases;
sim arm PASS both cases — 0 bad pixels, 0 overlap pixels at
the snapshot value, 0 declined lines, 0 unhandled load_output;
ss and ms readbacks bit-exact sim vs native.


## Verification (final build; installed .so verified by the
landing-unique string 'fb-output slot without launch outputs')

- Smoke (12 family cases): 12/12 Pass, declined = 0 each.
- Family differential: **3,462/3,462 Pass.** Family xlate
  events 3,536 -> 0. Residual declines: 84 events in 68 cases,
  all variant kinds of companion draws (variant_colormask 56,
  variant_blend_logicop 16, variant_blend_enable 12), verified
  kind-for-kind identical to the baseline for those cases —
  pre-existing refusals, not this family.
- Regress: 6,407/6,407 Pass, 0 diffs vs regressLand2
  (verdicts, decline counts, kinds, translated flags).
- Declining-universe differential vs the 263,002 events /
  20,060 cases baseline: declines fell by exactly the family: 263,002 -> **259,466 events**, 20,060 -> **16,666 cases**; non-variant 14,628/14,061 -> **11,092/10,599** (exactly -3,536 events / -3,462 cases; the 68 family cases with companion variant declines account for the case-total delta of 3,394). Decline growth: 0 cases. The new totals are the baseline of record. Executed DIVERGED
  0 outside the ledger + documented MS instability + the 4 fragcoord (a) cases. Fail churn vs the baseline run is confined to the documented instability families: 73 baseline Fails flipped to Pass (min_sample_shading and siblings), 3 batch Fails are new (verify_location, sample_position, write_sample_mask members) and all 3 Pass on isolated re-probe; the 4 fragcoord_msaa cases remain Fail under judgment call (a), unchanged. LGPU_ACCT unattributed 0 in every
  runset summary.
- Six demo gates byte-exact: triangle c04b34ff, texquad
  0904bd97, Mandelbulb e05bda4d, SAXPY 9b86fc53, reduce
  62778836, rtquery dd9cc4b6.
- Block chain: run_m5.sh SOLO from cold (make clean, stale run
  roots moved aside): M5RC=0, ALL M2/M3/M4/M5 GATE RUNS
  PASSED; the M5 rtquery gate pixel-exact 0/480,000. Run with
  MESA_SHADER_CACHE_DISABLE=1 — see Incidents.

## Block + Spike dispositions (unchanged from item 5)

No block-side file changes; the translator change is fork-only.
Block capture uses the same translator, so a captured advanced-
blend program now translates and emits fbfetch — and block FS
launches install no fb_fetch callback, so the block SH faults
it as out-of-subset, exactly the item-5 disposition for the
subpass form; no block gate exercises advanced blending and the
chain is green. Spike is untouched: it decodes/disassembles
fbfetch and execution traps (no RT state in its harness), as
landed at item 5. No new block-side obligation arises.

## Judgment calls

- Surface dimensions come from pipe_framebuffer_state: this
  Mesa's pipe_surface carries no width/height members (the
  first build error). Bound-ness is read from the frag func's
  color[rt] pointer itself, the live tile pointer.
- The fb texture-functions records live in a thread-local pool
  in lp_lgpu_tex.c, not in the launch context: publication and
  execution are synchronous on the launching thread, and the
  context — a stack local in both shims — keeps exactly its
  HEAD size. (An early form embedded them in the context; see
  Incidents for why it was changed, and why the change is kept
  even though it was not the crash's cause.)
- desc.depth = view_index + 1 with img_stride 0 (above): the
  entry describes the launch's selected plane, rebuilt per
  launch, rather than the whole array.

## Incidents

- Two early readings were taken against the pre-change library
  during a window of timed-out install jobs (a 12-case smoke
  and a directed run) and are discarded in full; every number
  above is from the string-verified final install. The first
  universe run was likewise discarded when a rebuild installed
  mid-run, and re-run fresh.
- The first block-chain run failed at the M5 rtquery gate:
  the capture rtquery run segfaulted after its CS translations.
  Investigation, in order: the crash reproduced standalone
  (rc 139) under LGPU_SIM=1 alone; the native arm was clean;
  an embedded-funcs-array growth of the stack-local tex_ctx was
  suspected and reverted (pool form) with no change in crash
  rate; the working tree was then restored to exact HEAD
  (474eb63, zero diff) and rebuilt — **HEAD segfaulted at the
  same rate (1 pass / 4 crashes in 5 runs)**. The defect is
  pre-existing and cache-mediated: with
  MESA_SHADER_CACHE_DISABLE=1 the run is stable (3/3, and the
  full chain green); with a fresh cache, run 1 passes and
  populates it and runs 2-3 crash reading it back. A sim
  rtquery run writes shader-cache entries a later sim rtquery
  run segfaults on. Root-causing that cache defect is outside
  this item; it is recorded here as a standing hazard for any
  gate that runs rtquery (or similar JIT-heavy demos) twice
  against the shared ~/.cache/mesa_shader_cache.
