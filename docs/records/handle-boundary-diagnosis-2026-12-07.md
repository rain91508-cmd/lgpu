---
kind: audit
date: 2026-12-07
topic: handle-boundary-diagnosis
queue-id: none
blocks: []
supersedes: []
---

# Companion-shader handle boundary — diagnosis (2026-12-07)

Diagnosis only; no tree changes. Evidence from a scratch build of
fork a6dba3f with dump/REASON instrumentation
(/Local/chenpeng/handle-diag/, never for landing). All line numbers
are lp_lgpu_nir.c at a6dba3f.

## Verdict

"tex handle def used outside tex" is one mechanism with two
sub-shapes, and the dominant one is a prepass over-reach, not a
missing feature:

- **Shape A (everything measured except the 1,220 shape-B events):** the rejected
  def is the constant-buffer base address itself — the image/texture
  descriptor sits at offset 0 of its cbuf, so the handle def IS the
  `load_const_buf_base_addr_lvp` result — and the same base def also
  roots an ordinary buffer address chain (iadd base+0x40/0x60/0x70
  feeding load_ubo / load_ssbo / store_ssbo) in the same shader.
  The check demands handle defs be used *only* as handles; a base
  def shared with buffer addressing violates it. In a census of
  1,632 dump-classified decline events (528-case r64 residual set +
  415-case view set), the offending def's producer was the base
  intrinsic in 1,632 / 1,632 events, and the non-plumbing user was
  an address-chain iadd in every pure-A event.
- **Shape B (1,220 events, always riding on A):** the read companion
  of `sparse_read` atomic cases also uses its handle through
  `bindless_image_sparse_load`, an intrinsic missing from the
  prepass's plumbing list — so that use counts as "real" too. Shape
  B never occurs alone; fixing A still leaves those shaders to the
  sparse-load feature (which has no lowering at all today).

The fix for A is small, touches one function in one file, changes
no previously-translated program's output by construction, and sits
inside the design space the CS/image unit already ruled — **no new
ruling is needed** (priced in §4).

## 1. The shape

Minimal real example — the fill companion of
`dEQP-VK.image.atomic_operations.xor.2d.notransfer.sparse_read.normal_img.r64i_intermediate_values`
(CS; the case's main atomic shader translates, its two companions
decline):

```
64    %13 = @load_const_buf_base_addr_lvp (%10 (0x1))   ; cbuf 1 base
64    %15 = iadd %13, %14 (0x40)                        ; base + 0x40
64    %16 = @load_ssbo (%15, %12)                       ; fill data
              @bindless_image_store (%13, %18, %0, %17, %9 (0x0))
                                                        ; image handle = %13 itself
```

The image descriptor is at offset 0 of cbuf 1, so the store's
handle src is the raw base def %13 — no iadd chain. The SSBO the
fill data comes from is addressed from the same base (+0x40). %13
is a handle seed (image-intrinsic src[0]) with one non-plumbing
use (the iadd) → decline.

The read companion of the same case adds shape B: the base def
feeds `bindless_image_load` and `bindless_image_sparse_load`
(both src[0]), plus the same +0x40 iadd feeding `store_ssbo`;
the sparse load's src[0] is not classified plumbing, so the def
shows 2 non-plumbing uses (iadd + sparse src[0]).

The shape is not companion-specific. A main fragment shader from
`glsl.texture_functions` (the family's 3,416 cases are the largest
single block in the current population):

```
64    %10 = @load_const_buf_base_addr_lvp (%9 (0x1))    ; cbuf 1 base
32x4  %11 = (int32)txf %10 (texture_handle), %6, %7     ; texture at offset 0
64    %17 = iadd %10, %16 (0x60)
32x4  %18 = @load_ubo (%17, %8 (0x0))                    ; uniform block at +0x60
```

Same anatomy: descriptor at offset 0, other buffers of the same
descriptor set addressed off the same base. The FS specimen from
the view set (multisample sample_id FS) is identical in form:
base def → `bindless_image_load` src[0] (subpass image at offset
0) and → iadd +0x40 → `load_ubo`.

Why this kept surfacing as "the companion boundary": fill/verify
shaders by construction touch an image *and* a data buffer in one
shader, and dEQP's harnesses place the image descriptor first in
the cbuf. Two historical layers:

- The tex form (handle src of a `nir_tex`) has been a prepass seed
  since S3, so the glsl texture families carried this reason
  already at the 2026-12-06 census.
- The CS/image unit (fork e0a947b) added image-intrinsic src[0]
  defs as seeds — necessary, or image-only shaders never trace
  their chains. That is what exposed the image-companion form:
  at census time the atomic companions declined in the main walk
  ("intrinsic outside S2 subset: bindless_image_*") precisely
  because their base defs were *not* seeds and the prepass passed.
  Every landing since (atomics, view-index CSRs, 64-bit store)
  removed a main-walk blocker and left this prepass shape standing
  as the named successor.

## 2. The check and the invariant it protects

`collect_tex_handles` (:1383) runs as a pre-pass inside the
translation entry (:4942), before the main walk:

1. Seed `handle[]`/`plumbing[]` with the defs used directly as
   tex texture/sampler handle srcs, and — since the CS unit —
   with src[0] defs of the bindless image intrinsics in
   `is_bindless_image_intrinsic` (:1231: load, store, atomic,
   atomic_swap, size, levels, samples, texel_address).
2. Fixed point (≤16 iterations): a def joins `plumbing[]` when
   every counted use is a plumbing use — uses inside plumbing
   instructions, tex handle srcs, and image-intrinsic src[0]
   (`lgpu_handle_use_cb`, :1445 region) do not count against it.
3. The rejection (:1466): any *seed* with
   `uses_nonplumbing[d] > 0` fails the variant with
   "tex handle def used outside tex".
4. Surviving handle srcs are resolved statically:
   `trace_handle_def` (:1309) walks a constant-iadd chain to the
   base intrinsic and yields (cbuf, offset); the resolution pass
   (:1489 tex, :1515 image intrinsics) turns each src into a
   param-area slot index (`handle_slot_img/samp`).

The invariant is **erasure**. Plumbing defs are never emitted:
`emit_instr` skips alu/intrinsic/load_const instructions whose
def is in `tex_handle_defs` (:4215, :4223, :4248), so an erased
def has no value — `def_set` is never called for it. That is
sound for handle consumers because they never read the value:
tex and image instructions take the *slot index* and load the
real 64-bit handle from the param area at run time
(`param_handle` in the tex emit path). Handles are param-area
slots, not memory and not values; the NIR "handle" (a descriptor
address, `constants[cbuf].base + offset`) exists only as a
compile-time trace. If an erased def fed a real instruction,
that instruction would read a def slot nothing ever wrote —
the check at :1466 is the guard that keeps the skip sound.

Where the check over-reaches: it applies to the seed def itself,
even when that def is independently materializable and its
materialization is already designed-in. The base intrinsic has
a full lowering (the `load_const_buf_base_addr_lvp` case in
`xlate_intrinsic`: the cbuf base VA, loaded from the param
area's const-base qwords), and the buffer-address path
(`cs_buffer_addr`) already materializes — and dereferences —
exactly these base+offset values for UBO/SSBO accesses in
handle-free shaders. The handle machinery needs the seed's
*trace*, which is static; it never needs the seed's *erasure*.
The check conflates the two.

## 3. Population (measured at fork a6dba3f)

Method: scratch build of a6dba3f carrying the census's
LGPU-REASON instrumentation (reason token beside every ACCT
declined line; the stock ACCT lines unchanged). Three pairwise
disjoint sets (zero case overlap, verified), argued complete
below; per-case attribution by
the census's parse_reasons.py (case markers in chunk logs).
"Sole-blocker" = every decline event in the case carries this
reason and the reason lines account for all ACCT declines in
the case (the census convention; first-failure-per-shader
applies, so a sole-blocked case's shaders may still hide
later gates behind this one).

| set | cases run | incidence cases | events | sole-blocker cases |
|---|---|---|---|---|
| census-incidence set (2026-12-06) re-run | 15,063 | 3,735 | 5,675 (FS 5,632 / CS 43) | 3,735 |
| image.atomic_operations (full 4,636 set) | 4,636 | 2,824 | 5,648 (CS) | 2,304 |
| view-index set (baseview 415) | 415 | 96 | 576 (FS) | 90 |
| image load/store successor probe | 1,015 | 850 | 850 (CS) | 850 |
| pipeline suspect probe | 858 | 4 | 4 (FS) | 4 |
| **total** | **21,987** | **7,509** | **12,753** | **6,983** |

Completeness: a case can carry this reason today only if it
(a) carried it at the census — the census-incidence set,
re-measured above; (b) was exposed by the CS unit's
image-intrinsic seeding — its image shaders sit in the atomic
set, or in the image load/store families: every
census-declining image.* case outside (a)/(b) was either
covered by the unit's own post-landing runs (13,135 cases, of
which the 834 still declining were re-probed) or in the
181-case remainder (image_size & friends), also re-probed —
the successor probe rows above; or (c) belongs to the view
family or the pipeline input-attachment / descriptor
families with image companions — the view set plus an
858-case suspect probe over every census-declining
input_attachment / storage_image / descriptor_indexing /
binding_model case outside the other sets (yield: 4 cases).
No other landing changed any shader's prepass exposure:
every other post-census change is downstream of the prepass
in the main walk or in the shims. (A full 146,027-case
universe re-run was started and abandoned — the box was at
load ~55; the six-set construction replaces it.)

Reconciliation with the records:

- Census (2026-12-06): 19,803 events / 15,063 incidence /
  13,833 sole. The same set now measures 5,675 events / 3,735
  cases, all sole: the CS unit and the tex batch retired the
  host_image_copy mass and the CS tex-form cases (CS events in
  this set: 14,123 → 43; the 43 sit in
  image.2d_array_compatible CS shaders). The remainder is the
  glsl texture block: glsl.texture_functions 3,416 cases,
  glsl.texture_gather 276, pipeline.* 31,
  image.2d_array_compatible 12.
- Atomic family: the full-set re-run at this tip measures
  2,824 incidence cases / 5,648 events, all CS — the event
  total reproduces the iatom landing's probe (5,648) exactly,
  split r32 3,536 / r64 2,112, and the r64 case count matches
  the store-64 cross-check exactly (1,056). The iatom record's
  case count (2,028) does not reproduce: measured r32
  incidence is 1,768 cases, not the 972 the record implies.
  Both successor landings verified per-case (translated,
  declined) counts unchanged for r32, so the gap is in the
  iatom-era case attribution, not drift; the measured
  figures supersede it. By name class: normal 1,344 cases
  (728 r32 + 616 r64), sparse_read 1,220 (780 + 440),
  sparse_img 260 (r32 only). Sole-blocker (strict: every
  decline in the case is this reason): 2,304 — all 1,344
  normal cases, 960 of the sparse_read cases, and none of
  the sparse_img cases, which also carry the CS unit's
  sparse-image publish refusal (780 publish declines in the
  set: 260 sparse_img cases with handle events, 260
  sparse_img cases without, 260 sparse_read cases on top of
  their handle declines).
- Image load/store successors: the CS unit's own sets held
  more of this reason than its successor accounting showed.
  Of the 834 cases still declining in the unit's v_image_load
  / v_image_store runs at its tip, 742 are sole-blocked on
  this reason at this tip (mismatched_write_op 423 — its
  entire census-declining population — store 312,
  misaligned_cube 5, general_layout 2; one CS event per case:
  a single store/verify companion trips the shape, and a
  dump specimen confirms the same base-def anatomy), and
  the 181 cases its runs never covered add image_size's
  entire declining population (108, all sole). The other
  probe declines are the MS/subpass gate (185 events) and
  tex S3 / image_load_dest (53 events).
- View family: the re-run reproduces the baseview record to
  the event — 1,813 total decline events in the set (1,229
  MS/subpass gate + 576 this reason + 8 tex S3). 96 cases
  carry the 576 FS events (several pipeline variants each);
  90 are sole-blocked, 6 also carry the MS/subpass gate.
- Shape split: all 576 view events are pure A. In the atomic
  family the fill companions are pure A everywhere; the read
  companions of the 1,220 sparse_read cases are A+B (one
  A+B event per case, dump-verified on the r64 intermediate
  half: 836 pure-A + 220 A+B events over 528 cases, the
  end_result half mirroring the name anatomy exactly). Event
  accounting: 9,793 pure-A events (incl. probe sets) +
  1,220 pure-A fill events
  in sparse_read cases + 520 sparse_img companion events
  (pure-A form; not separately dump-classified) + 1,220 A+B
  events = 12,753. Every producer in 1,632 dump-classified events is
  the base intrinsic.

Against the current declining total (≈43,206 cases after the
store-64 landing), this reason is the sole blocker for
6,983 cases — about one case in six of everything left —
and a contributing blocker in 526 more (520 atomic mixed +
6 view).

## 4. The fix — shape, price, and what it must not break

**Fix A — un-force shared seeds (the boundary itself).** In
`collect_tex_handles`, replace the blanket rejection for a seed
with real uses: when `trace_handle_def(seed)` succeeds, clear
the seed and every def on its trace chain (the constant iadds
down to the base intrinsic) from the plumbing set, so
`emit_instr` materializes them as ordinary values. Slot
resolution is untouched — it re-traces each handle src
independently of the plumbing set, and handle consumers keep
reading param-area slots, never the materialized value. When
the trace fails, keep declining (the resolution pass would
fail the same shader on the trace, with the more accurate
reason). Close with a re-check of the invariant over the final
plumbing set: no remaining erased def may have a non-plumbing
use — it holds by construction (non-seed defs enter the set
only when all their uses are plumbing), and the re-check keeps
it that way if the seeding rules grow.

- *Price:* one function in one file (lp_lgpu_nir.c,
  `collect_tex_handles` plus a ~15-line chain-clearing walk
  beside `trace_handle_def`); ≈40–60 lines. No encoding, no
  param layout, no interpreter, no shim, no block-model
  change — the translator exists only in the fork, and the
  block model consumes its output.
- *Zero-regression by construction:* the un-forcing triggers
  exactly on the condition that declines today
  (`handle[d] && uses_nonplumbing[d] > 0`). Every shader that
  translates today keeps the identical plumbing set and
  therefore identical emission.
- *Must not break:* (i) the erasure invariant above;
  (ii) the handle model — handles stay param-area slots
  resolved by static trace, never materialized *as handles*;
  what gets materialized is the cbuf base address, an ordinary
  value the ISA already exposes to buffer addressing
  (`cs_buffer_addr` dereferences the same values today);
  (iii) def-slot accounting — slots are indexed by NIR def;
  emitting a formerly-erased def only fills its own slot.
  The cost inside newly-translated shaders is a few extra
  emitted instructions (the chain values), in shaders that
  previously did not translate at all.
- *Expected retirement* (first-failure caveat applies): the
  pure-A sole-blockers — 3,735 (census set) + 90 (view) +
  1,344 (atomic normal class) + 854 (probe sets) =
  **6,023 cases in full**.
  The reason disappears from all 12,753 events: the 1,220
  A+B read companions pass the prepass and decline in the
  main walk on the sparse intrinsic instead, moving their
  1,220 cases to the sparse wall (which then stands at
  1,740 atomic cases: 1,220 sparse_read + 520 sparse_img,
  the latter already publish-blocked). The narrower variant — always emit the base
  intrinsic, un-force nothing else — covers every observed
  event (all 1,632 classified producers are the base def) but
  leaves the general iadd-seed form (descriptor at offset ≠ 0
  whose chain def also feeds real code) declined; the general
  form costs ~15 more lines and closes the class, so it is
  the recommended shape.

**Fix B — complete the plumbing classification (separable).**
Add `nir_intrinsic_bindless_image_sparse_load` to
`is_bindless_image_intrinsic` (:1231) — one line. By itself it
retires nothing: the intrinsic then declines in the main walk
("intrinsic outside S2 subset", :3285), optionally with a
sparse-specific reason in the same breath. What it buys is
honest attribution (the 1,220 A+B events stop masquerading
as a handle problem) and a prerequisite for the sparse-load
feature (tex_sparse / sparse residency), which owns those
shaders' retirement: after fixes A+B, the 1,220 sparse_read
cases (780 r32 + 440 r64) decline on the sparse reason
alone. Same class, unobserved in this population:
`bindless_image_samples_identical`, `_format`, `_order` are
also absent from the list — same treatment when a consumer
appears.

**Ruling: none needed.** Fix A changes only which defs are
erased; the handle model it protects — param-area slots,
static (cbuf, offset) trace, handles never materialized as
values — is exactly the model the CS/image unit landed under
the §9 ruling, and fix B completes that unit's own plumbing
list. Neither touches the ISA pin, the param layout, the §6
records, or any shim contract. If a reviewer instead reads
"materialize a handle-chain def" as a change to the handle
model itself, that is the question to rule on — but the value
materialized is the buffer base address, not a handle, and
the distinction is already load-bearing in `cs_buffer_addr`.

## Evidence index

Scratch tree /Local/chenpeng/handle-diag/ (fork a6dba3f +
dump/REASON instrumentation in lp_lgpu_nir.c only):

- runs/cs2 — the xor r64i sparse_read case in isolation:
  fill (shape A) + read (A+B) NIR dumps with producer/user
  attribution; main atomic shader translated.
- runs/glsl1 — texelfetch isampler1d_fragment FS specimen.
- runs/view415 (dump) + runs/viewacct (ACCT parse) — the
  415-case view set: 576 events classified, sole split.
- runs/res528 — the 528-case r64 residual set reproduced
  (1,056 events, all this reason) and dump-classified.
- runs/imggap + runs/imggap2 + runs/suspects — the
  successor and suspect probes (1,015 + 858 cases).
- runs/atom4636 — the full 4,636-case atomic set re-run
  (5,648 events, reproducing the iatom probe exactly).
- runs/bounded — the 15,063-case census-incidence set
  re-run; runs/bounded/reasons.json; population.json.
- classify.py / classify_cases.py / classify_prod.py —
  the dump classifiers (producer census: 1,632 / 1,632 base
  intrinsic; user census: iadd-only for pure A).

Method note: with LGPU_DEBUG on, shader dumps glue ACCT lines
mid-line and run_arm's per-case counts under-report; all
counts above come from ACCT/REASON lines in non-DEBUG runs,
and DEBUG runs were used only for NIR specimens and shape
classification.
