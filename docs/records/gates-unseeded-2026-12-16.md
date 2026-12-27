---
kind: landing
date: 2026-12-16
topic: gates-unseeded
queue-id: none
blocks: []
supersedes: []
---

# Gates item 9 — unseeded size handles / index-form textures: LANDED 2026-12-16 (ruling A)

Ruling: user, 2026-12-16 — **A: index-form support:
texture_index-keyed slots + launch publication of bound views.**
The item first stopped at the design question (the stop account
below is preserved verbatim from the stop pass); ruling A ordered
the mechanism built, generally: any index-form tex / dquery in a
TGSI-origin program takes the new path — there is no whitelist of
the four measured program IDs.

## The stop account (preserved from the stop pass, 2026-12-16)

Verdict at the stop: the family is real and measured exactly, but
it is NOT a prepass seeding gap. Every member declines on a shader
that contains no handle def at all, so there is nothing for the
prepass to seed. Fixing it requires a new slot identity and a new
shim publication path — a design question, not a work item.

### The family, as measured (290 cases)

Method: LGPU_DEBUG reason census over all 14,512 xlate-declining
cases of the item-6 declining universe (batched, chunk 250, 4
jobs), then small-chunk (6) and single-case isolation probes of
the candidate union (the re-census floor list, the fbfetch
name-visible list, and the 178 batched cases whose reasons the
chunk logs did not capture). A case is a member iff a run under
one of these conditions attributes the decline reason "tex size
without a traced image handle slot" (kind=xlate, stage=FS) to it,
observed first-hand.

- 290 cases, listed in /Local/chenpeng/gates-unseeded/
  family-final.txt. Every member's declining shader is one of
  four llvmpipe-internal TGSI fragment programs (NIR names
  TTN140, TTN142, TTN155, TTN157). One decline event per case
  per observation (one case observed with 2).
- Reconciliation: the re-census floor of 112 is a strict subset
  — all 112 confirmed members (floor+58 name-visible = 153
  distinct cases; the family extends 137 cases beyond both
  lists: image.mutable 31, api.image_clearing 14,
  api.copy_and_blit 18, shader_object forms, more multisample
  forms). The fbfetch sighting reconciles as the 6
  min_sample_shading cases inside its 405 set (its "8 events"
  are the same population under its probe conditions).
- Why the floor was a floor: batched attribution UNDERCOUNTS
  this family. The declining shader is a shared internal
  program; whether a given case's run attempts its translation
  depends on chunk composition (42 of the floor-112 show no such
  event in the 250-chunk census and all 42 show it in small
  probes). Case count under isolation probing is the stable
  measure; batched event counts for this family are
  run-condition-dependent.
- The re-census's "two consumer shapes (tex size and image
  size)" do not exist as separate shapes: the image-size members
  are image-size TESTS whose declining shader is the same
  resolve FS. All events are the FS txs (the txf_ms ops behind
  it would fail next, at the sibling site). Sibling population,
  same shape: the reason "tex without a traced image handle
  slot" accounts for a further 110 cases / 158 events in the
  batched census, also 100% TTN programs (TTN17, TTN25, TTN41,
  TTN33, TTN1, TTN9, TTN97, TTN105 — non-MS internal programs).
  Shape-wide population: >= 400 cases.

### The seeding rule, as found (mesa lp_lgpu_nir.c, tip 8784d1a)

collect_tex_handles (lp_lgpu_nir.c:2479) seeds the
handle/plumbing sets from exactly two sources:
nir_tex_src_texture_handle / nir_tex_src_sampler_handle srcs of
nir_tex_instrs, and src[0] of the bindless image intrinsics
(is_bindless_image_intrinsic, :2046). Slot resolution visits
only those same srcs and slots a def iff trace_handle_def
(:2145) walks it: constant-iadd chains (depth <= 8, exactly one
constant side) bottoming out at load_const_buf_base_addr_lvp
with a constant cbuf index. The shim publishes each slot's
handle by resolving (cbuf_idx, offset) into the descriptor
constant buffers (lp_lgpu_tex.c:1776+). xlate_tex_size (:1696)
declines when the txs has no texture_handle src (img_def NULL)
or its def was never slotted.

### The def shape that reaches the consumer

There is no def. The declining shaders are llvmpipe's own TGSI
fragment programs, converted by tgsi_to_nir at FS creation
(lp_state_fs.c:4165) — the multisample-resolve family
(util_blitter-style: txs to size the source, clamp the coord,
txf_ms per sample, average). Their tex instrs reference the
texture BY INDEX, e.g.
`%12 = (uint32)txs %11 (lod), 0 (texture), 2D-MSAA` — the
pre-bindless NIR dialect. No handle src, no cbuf-base intrinsic,
no descriptor: the texture is llvmpipe's bound sampler view, an
object the LGPU descriptor/handle model never sees. The
translator never references texture_index anywhere (zero hits
in lp_lgpu_nir.c at the stop), and the FS launch publishes
handles only for descriptor-keyed slots. The brief's premise —
defs exist but go unseeded, and dquery works wherever a slot
exists — holds for SPIR-V shaders (lvp's descriptor lowering
materialises the handle chains this prepass traces) and fails
here: these programs bypass that lowering entirely because they
were never SPIR-V.

## Index semantics (what the two indices denote; native evidence)

A NIR tex instruction in index form carries two independent
unit indices, texture_index and sampler_index (nir_print.c
prints both for sampled ops; fetch / size ops need no sampler
and print only the texture index). The native JIT consumes
them exactly as array subscripts into the draw's bound state:

- gallivm's NIR builder passes them through untouched:
  lp_bld_nir_soa.c:5623 `tex_base_index = instr->texture_index`
  and :5617 `samp_base_index = instr->sampler_index` in
  visit_tex (the fallback when the instr has no deref/handle
  srcs); visit_txs sets `params.texture_unit =
  instr->texture_index` (:5349).
- The JIT sample entry indexes both arrays by them:
  lp_bld_jit_sample.c:337-338 builds the sample function from
  `static_state[texture_index].texture_state` and
  `static_state[sampler_index].sampler_state` — the per-unit
  paired lp_sampler_static_state array — and the dynamic state
  from lp_jit_resources, whose textures[] / samplers[] unit
  arrays (lp_bld_jit_types.h:138) lp_setup fills from the
  draw's bound views / sampler states
  (lp_setup.c:964 textures, :999 samplers).
- The static-state array the JIT compiles against is the
  fragment variant key's: generate_fragment creates the sampler
  SOA from lp_fs_variant_key_samplers(key) (lp_state_fs.c:3348;
  the key counts the array's extent as nr_sampler_views /
  nr_samplers, lp_state_fs.h:82-83).

So texture_index denotes the sampler-VIEW unit (which texture
object, with its dynamic state in resources.textures[i]) and
sampler_index the SAMPLER unit (resources.samplers[j]); the two
are indexed independently. In the TGSI programs that produce
this form they are always equal: ttn builds the tex instr from
one TGSI register index for both — "the SVIEW index is same as
SAMP index" (tgsi_to_nir.c:1194) — and both indices arrive on
the instr after llvmpipe's deref lowering. The mechanism
honours each field separately anyway, as the native code does;
nothing in it assumes the equality.

## The design (ruling A, as landed)

Slot identity. struct lp_lgpu_tex_slot gains is_index,
tex_index, samp_index. An index slot's identity is (unit, kind)
inside the index space; a descriptor slot's identity is (cbuf,
offset, kind[, dynamic element]) inside the descriptor space.
The spaces are partitioned by construction: the descriptor
allocator tex_slot_for() matches only slots with !is_index, and
the new tex_slot_for_index() matches only slots with is_index,
so no lookup in either space can return a slot of the other
kind — the collision the stop condition worried about cannot
arise inside the existing slot discipline. Handles need no new
encoding: a handle is the slot number's param word
(first_handle_w + slot), unique per program because slot
numbers are, and the executor consumes index slots through the
same param words and resident entries as descriptor slots (no
executor change; lgpu_enc.h untouched, md5 verified below).

Translator (lp_lgpu_nir.c). tex_slot_for_index(x, index,
is_image) allocates / reuses the index slot for a unit,
declining an index at or past PIPE_MAX_SHADER_SAMPLER_VIEWS
(image) / PIPE_MAX_SAMPLERS (sampler) — such an index names no
unit of any launch. In xlate_tex_size and xlate_tex, the
no-handle-def case (img_def == NULL) now takes the index
branch: an image slot from t->texture_index (with the usual
shader_target recording; index slots are never dynamic, so the
dynamic-size refusal is unreachable for them). In xlate_tex, a
missing sampler def on a non-fetch op takes an index sampler
slot from t->sampler_index, its handle read from the slot's
param word exactly as a static descriptor slot's is; fetch ops
keep the standing handle-0 convention (they consume no
sampler). When handle srcs exist, every path is byte-identical
to before — the descriptor branch is the same code, and the
regress below is its guard.

Shim publication (lp_lgpu_tex.c). lp_lgpu_tex_build_tables
gains a const lp_lgpu_index_units *: the variant key's
lp_sampler_static_state array plus its counted extents
(nr_views, nr_samplers). The FS shim passes the fragment
variant key's array, stashed by lp_lgpu_fs_prepare in
thread-locals on the rasterizer thread immediately before the
frag func runs (the same lifetime discipline as the program
pointer); the CS shim passes NULL — no key reaches the CS
launch function, so a CS index slot refuses publication and
the workgroup falls back to the native JIT with the standing
publish accounting (the measured family is FS-only; no CS
TGSI program with tex appears in the declining universe).
Inside the slot loop the index branch runs before any
descriptor resolution:

- Image slot, unit i: the entry set mirrors the descriptor
  texture branch exactly (one entry per level in
  [first_level, last_level], levels clamped as there; a
  level-zero-only view with last_level >= 2 publishes the MS
  single entry with nr_samples in the dyn copy's last_level
  and the sample stride from the SAMPLE_STRIDE mip slot),
  with the state sources replaced: jt = &res->textures[i]
  (lp_setup wrote it from the bound view for this draw) and
  st = &key_samplers[i].texture_state. The dyn copy is *jt
  verbatim — base and, for tiled textures, the residency
  pointer are already the launch's own, exactly what the
  native JIT reads. img_entry_funcs points at a shim-owned
  record, ctx->idx_entry_funcs[slot], whose state fields are
  filled from the same st / jt (matrix stays NULL: index
  publication never consults the sampler matrix, and the
  executor reads an entry's funcs only for its static /
  dynamic state — the size service answers from the published
  entry fields and the sample path compiles its function from
  the static states, so the record's JIT function pointers,
  which are the native bindless machinery's, are never
  called).
- Sampler slot, unit j: the entry mirrors the static sampler
  branch field for field, with ss =
  &key_samplers[j].sampler_state and the dynamic sampler
  &res->samplers[j] (lod_bias / min_lod / max_lod from the
  jit sampler, x16-clamped as there; border_color_idx 0 as
  there).
- Absent views: a unit at or past the key's counted views /
  samplers, or a texture unit whose bound state has no data
  pointer (jt->base == NULL), refuses publication, and no
  texture object is invented. The refusal follows each shim's
  standing publish discipline: FS drops the tile and accounts
  the refusal once per program (kind=publish — the case is not
  counted retired); CS runs the workgroup through the native
  JIT. This is the conservative equivalent of the native
  behaviour: natively an internal program only ever
  references units its own draw binds — the variant key is
  built from that same draw state, so a referenced unit is
  always inside the counted set and freshly written by
  lp_setup for the draw; refusal can only fire for a launch
  the key does not describe, never for a real internal draw.

Files changed (mesa-lgpu only): lp_lgpu_nir.h (slot fields),
lp_lgpu_nir.c (index allocator + the two xlate branches +
debug print), lp_lgpu_tex.h (lp_lgpu_index_units, ctx
idx_entry_funcs, builder signature), lp_lgpu_tex.c (index
publication), lp_lgpu_fs.c (prepare stash + call site),
lp_lgpu_cs.c (NULL call site). No lgpu-repo or Spike change;
no encoding change.

## Directed evidence

The CTS harness admits no synthetic TGSI injection: an
llvmpipe-internal program exists only as the driver's own
blit / resolve draw inside a real case, so no minimal
hand-built case can be constructed for the harness. The
family differential is therefore the directed evidence, and
it covers each op kind through the index path with the sim
arm's verdict (deqp's own comparison of the sim execution
against the reference) as the bit-exactness check:

- txs (dquery.size on the MS source) and txf_ms (per-sample
  fetch): the 290 resolve-family cases — the TTN resolve FS
  is exactly txs + clamp + txf_ms per sample. 290/290 Pass
  under the family's isolation measurement conditions, zero
  occurrences of either family decline reason in the run's
  logs (LGPU_DEBUG on; the decline events those cases do
  carry are their own application draws' variant-gate
  refusals and standing xlate declines, itemised in the
  differential below).
- tex (sampled): the 110 sibling blit cases (TTN17/25/41/…,
  sampled tex through index image + index sampler slots).
  110/110 Pass, 0 declines of any kind.
- Smoke (first landing build): 2 MS-resolve + 2 blit cases,
  4/4 Pass; the LGPU_DEBUG slot dump shows the index slots
  allocated ("tex slot 0: image index tex 0 samp 0", "tex
  slot 1: sampler index tex 0 samp 0"); repeated identically
  on the final build (smoke2).

## Verification

- Build: ninja + ninja install in mesa-lgpu-build, clean
  (the only warning is the pre-existing pipe_fence_handle
  visibility warning in lp_texture_handle.h). A comment-only
  wording fix in lp_lgpu_tex.c landed after the first build;
  the tree was rebuilt + reinstalled and the smoke re-run
  identical (4/4) before commit, so the committed source is
  the verified build.
- Family differential: 290/290 Pass and 110/110 Pass (above).
  Any family case still declining: none — no case of the 400
  carries the family reasons, and the sibling set carries no
  decline of any kind in either run.
- Declining-universe differential (succgates/universe.txt,
  146,027 cases, sim arm; baseline = the item-6 decliningLand
  run): declines 263,528 -> 263,002 events and 20,386 ->
  20,060 cases. The whole delta is kind=xlate: 15,154 ->
  14,628 events, 14,512 -> 14,061 cases (the retired family
  as batched attribution captures it; the sibling set's
  universe rows carry 0 declines). Every variant kind is
  identical to the event and to the case against the
  baseline (nr_cbufs 51,111; cbuf_format 48,063; colormask
  39,111; zsbuf 38,474; depth 29,032; cbuf_samples 28,775;
  blend_enable 13,598; blend_alpha_to_coverage 171;
  occlusion 23; blend_logicop 16). No kind grew; no new kind
  appeared. 13 family members still carry small xlate counts
  in this run; every one carried the same count or one more
  in the baseline (2->1, 3->2, 5->4, 2->2 across the 13):
  the removed event is the family program's, and what
  remains is those cases' own application shaders' standing
  xlate declines, unchanged — the family reasons occur zero
  times in the instrumented family run. NEW DECLINE
  BASELINE OF RECORD (local instrument): 263,002 events /
  20,060 cases total; non-variant (xlate) 14,628 events /
  14,061 cases.
- Executed DIVERGED: verdict movement vs the baseline run is
  75 Pass->Fail and 5 Fail->Pass, every one inside the
  census-documented MS instability families (min_sample_
  shading, sample_id, sample_position distribution /
  correctness, sample_mask, sample_locations, sample_rate_
  a2c, std_sample_locations). All 75 Pass->Fail cases Pass
  on isolated re-probe (6-case chunks, 75/75) — attributed
  to the documented load-sensitive instability, not to the
  change (the run below was heavily contended). Fail in
  both runs: 18 = the 4 fragcoord_msaa cases under judgment
  call (a) of item 6 + 14 of the same instability families.
  Executed DIVERGED outside the ledger + documented
  instability + the 4 fragcoord (a) cases: 0.
- Regress (sim arm, the 6,407-case set): 6,407/6,407 Pass,
  0 verdict diffs against the item-6 landing regress, 0
  declines — the descriptor path is byte-identical in
  behaviour, as designed. LGPU_ACCT clean (unattributed 0)
  in the regress and in the universe run's summary.
- Six demo gates byte-exact: triangle
  c04b34ff919861e468cd9fe3f76f9df9, texquad
  0904bd97202d8cf4efd65d78a6eb52ac, Mandelbulb 800x600
  e05bda4d9a7a777bad0faebfe7f19f98, SAXPY
  9b86fc537969567a8d61a55fa7b00633, reduce
  62778836f7f40cf0cc601b0327130c1c, rtquery
  dd9cc4b60f89f4252fea3680d620ca70.
- Block chain: run_m5.sh SOLO from cold (make clean, stale
  m4-runs / m5-runs moved aside): M5RC=0, ALL M2 / M3 / M4 /
  M5 GATE RUNS PASSED, first attempt.
- lgpu_enc.h md5 e268047bf2831059d680f4f702d66b50 in all
  three copies, unchanged. Spike untouched.

Run-conditions note (universe run): the box was heavily
contended throughout this session (38-41 users; the baseline
run took 10,843 s wall overnight at jobs=4). The run was
executed in resumed segments at jobs=12 (chunk size 250
throughout, the run_arm default): jobs=4 banked 3,500 cases
before the rate collapsed in the compute-heavy region; a
brief LP_NUM_THREADS=2 segment was slower (native thread
pools starved) and was reverted unbanked; at the default
3,600 s chunk timeout, slow chunks in the cooperative-matrix
region died and run_arm's serial per-case retries backed up
emission (800+ retries, all sampled retries completing, no
crash markers in any chunk log; one cooperative_matrix retry
hit the 900 s case timeout in that segment — the case itself
Passes in the final set). The final segment raised the chunk
timeout to 7,200 s (a harness parameter; verdicts are
unaffected — slow chunks complete with real verdicts instead
of dying into retries) and finished with no_verdict 0 and
unattributed accounting 0. The differential above is per-case
verdicts + decline totals against the baseline, with flips
attributed by isolated re-probe, per the standing method.

## Commits (local only, NO pushes)

- mesa-lgpu — one commit: the six files above (lp_lgpu_nir.h,
  lp_lgpu_nir.c, lp_lgpu_tex.h, lp_lgpu_tex.c, lp_lgpu_fs.c,
  lp_lgpu_cs.c) over 8784d1a.
- lgpu — one commit: this record, over a3f6626.
- Spike untouched at 6812514. No pushes anywhere; the landing
  stack's pushes await the user's word, as with items 7/8.
