---
kind: landing
date: 2026-12-07
topic: successor-gates
queue-id: none
blocks: []
supersedes: []
---

# Successor-gates batch — 2026-12-07

Standing state entering the batch: fork `2c2968b`, lgpu `aa80753`,
DIVERGED 0, declines ≈41,538 cases (census-model estimate from the
handle-boundary batch). This batch works the gates the handle fix
exposed, in the task's order. Four gates landed (fork `1ea1c9e`,
`594eb49`, `16e3881`, `0be9469`, plus the verification correction
`220e343`); three are diagnosed and parked with ruling questions
(gates 5–7), as is the image half of gate 3. No pushes, no CI.

Method: a REASON-instrumented scratch build of the pre-batch tip
(2c2968b + LGPU-REASON lines + tex-op tags) ran an 18,164-case
surgical universe — the decline-universe cases in the offset / gather
/ filtering / image-size / multisample / shadow / sparse families,
where these gates live — giving per-gate blocked sets (13,260 cases
with events, 123,991 events, 0 unattributed). Each landed gate was
verified on its blocked set with a REASON-instrumented build of the
post-batch tip, and the two corrections were re-verified on the final
stock build: blocked set all-Pass on the SIM arm, the gate's reason
→ 0, successors named and counted, ACCT audit clean (no
retirement-by-substitution; every "fully retired" count below is a
case with zero decline events on the final build), the 6,407-case
regression sample clean on the final build (6,407 Pass, 0 declined),
and the five demo gates byte-exact in both modes after every gate.
A full 146,027-case recount was started but abandoned (the shared
host slowed it past usefulness); the running total below is estimate
arithmetic over measured retirements, and the next CI run replaces
it with a measured baseline, as with previous batches.

## Gate 1 — tex_offset: LANDED (fork `1ea1c9e`)

Mechanism as found: not a coordinate fold-in. `xlate_tex` declined
any tex op carrying a `nir_tex_src_offset` src at the src switch
("tex src outside S3 subset"); the tex service had no offset carriage
at all. The offset fits the existing encoding without a pin change
under the extension-slot convention this batch establishes:
`emit_tex` stages f29..f31 (ft9..ft11) unconditionally — zeros when
unused — and declares them as clobbers, so the callback can always
read them. Slot assignment, mirrored on both sides: f[base+4] is the
lod/bias input when the funct3 consumes one, else the shadow
comparator when shadow, else unused; the comparator sits at
f[base+5] when an op is both shadow and lod-carrying; texel offsets
follow, up to 3 components. The callback decides per group:
LP_SAMPLER_OFFSETS joins the group's sample key iff some lane's
offset slots are nonzero, and the offsets go to
`lp_build_sample_soa_code`, which applies them exactly as the native
path does.

Measured: blocked set 1,793 cases / 3,175 events → all Pass, the
offset form of the reason → 0, **1,593 cases fully retired**. The
residual 200 cases carry the same reason string for a different src:
`nir_tex_src_min_lod` — all of them `textureoffsetclamp{,_pcoffset}`
(textureClamp-with-offset). The min-LOD clamp is a further scalar
operand with no slot in the group convention (for these txb forms
the lod slot carries the bias and the extension slots carry the
offsets), and the wrapper does not thread a min-lod value to the
service today (the native path uses the LP_SAMPLER_MIN_LOD key plus
a threaded value). Named here as gate 1's successor; not landed.

## Gate 2 — tex_query_size / image_size_query: LANDED (fork `594eb49`, correction `220e343`); texture_samples PARKED

Mechanism as found: the SIZE execution already existed in the tex
service (F3_SIZE: packed qword width|height<<16|depth<<32|levels<<48,
or the levels count for aux=LEVELS); only the translator emit form
was missing. `emit_tex_size` stages the image handle in x29, the
integer LOD in x28 (zero-extended), the SIZE word (funct3 7), and
moves the x31 result out; the translator unpacks the 16-bit fields
per component (cube-array layer count = depth/6). txs is hooked at
the top of xlate_tex; query_levels produced no events in the surgical
universe. bindless_image_size and bindless_image_levels share
`image_size_common` (subpass images keep their own decline).
Companion fix in the same commit: build_tables published MS textures
as nr_samples+1 shrinking "levels" (the level loop ran over the JIT
state's last_level, which llvmpipe overloads as nr_samples for MS
resources); MS textures now publish a single level-0 entry while the
dynamic-state copy keeps the MS encoding the fetch path reads. No
translated program could bind an MS texture before this batch, so
the bug was latent.

Correction (in `220e343`, from blocked-set verification): the first
landing read a 1D array's layer count from the packed word's height
field; both JIT fills store the layer count in the depth field for
every array target, and a 1D array size def is (width, layers) — so
component 1 now reads field 2 in both size translators. The first
landing failed `image.image_size.1d_array.*` (6 cases) on the
translated path; after the correction the whole set is clean.

Measured: image-size set 182 cases → all Pass, **182 fully
retired**. txs set 165 cases → all Pass, the op reason → 0, **12
fully retired**; the rest stand on successors measured in the same
shaders: the unhandled-intrinsic bucket 110 cases (image_samples
among them — see the park below), size ops with unseeded handle defs
107 (the never-seeded shape of the "also found" note, now measured
for SIZE consumers too), MS image ops 28, subpass image ops 4.

PARKED — texture_samples / bindless_image_samples: the pinned SIZE
aux space assigns only 0 = size and 1 = levels (`enc_tex` rejects
any other aux on SIZE, and the §6 SIZE precedent documents the same
two). A samples select is a pin amendment (aux = 2), outside this
batch's authority. The service side could answer it today (for MS
targets the dynamic state's last_level IS nr_samples; anything else
is 1). Population: op=12 events are 0 in the surgical universe
pre-fix (the op hides behind earlier gates in its shaders); post-fix
it surfaces inside the 110-case intrinsic successor bucket of the
txs set, not separately countable without an intrinsic-level probe.
Ruling question 1 below.

## Gate 3 — MS image ops: txf_ms LANDED (fork `16e3881`); MS image ops and the subpass half PARKED

Mechanism as found: one combined gate in `image_op_common` ("image
op on MS/subpass image outside subset") plus the tex dim switch
refusing the MS dim. This Mesa has no MS pipe targets: an MS texture
is a 2D resource with nr_samples > 1, the JIT dynamic state encodes
last_level = nr_samples, and the sample stride rides
mip_offsets[15]. The sound MS test, used on both sides, is
`level_zero_only view && dynamic last_level >= 2`.

Landed: nir_texop_txf_ms translates as tex.fetch with the sample
index staged in coord slot 3 (past every MS coord form); the
callback adds LP_SAMPLER_FETCH_MS per group whose texture passes
the MS test and feeds the index back from f[base+3]. Measured: the
20 pre-fix txf_ms cases (pipeline.*.multisample sample_rate_a2c /
samples_mapping_order) → all Pass, **20 fully retired**.

Reverted (in `220e343`): the first landing also let
bindless_image_load translate on MS images, staging the sample
index in coord slot 3. Image loads do not execute through the fetch
path — the tex service addresses texels from the 32-byte descriptor
(base + z·img_stride + y·row_stride + x·blocksize), which carries
no sample stride: llvmpipe keeps it in `lp_jit_image.sample_stride`,
which the table builder does not publish. Every sample therefore
read sample 0's plane, and the blocked-set verification caught it:
`image.load_store_multisample.*` (84 cases) plus two
`multisample_shader_builtin.image_write_sample` cases failed on the
translated path. The allowance is reverted; MS image loads decline
again with the MS reason, and the final build passes the whole
593-case gate set. Per-sample image ops (load/store) need a
carriage decision for the sample stride — publish it with the image
entry's dynamic state under the same MS encoding the texture side
uses, and mirror it in the block model's launch state — which is a
design item, parked as ruling question 2. MS atomics do not exist
in the API surface these tests exercise.

PARKED — subpass / input-attachment image ops: the combined gate is
now split, so this half carries its own reason ("image op on
subpass image outside subset"; 279 cases in the gate set carry it,
314 carry the MS reason, a case may carry both). It is not a
multisample problem: a subpass image op reads the current
fragment's own framebuffer tile — the framebuffer-fetch family
(load_output, 3,462 cases at the decline census), whose home is the
FS framebuffer path, not the image-op path. Position: first blocker
of that family inside image ops; landing it belongs to the
framebuffer-fetch design, not this batch.

## Gate 4 — shadow sampling: LANDED (fork `0be9469`)

Mechanism as found: both conditions the task posed hold. The compare
operand rides the existing tex operand format under the gate-1 slot
convention (the lod slot when the op has no lod/bias operand — the
common shadow forms — else f29 with offsets shifted up), and the
calculating sampler performs the comparison: gallivm's sample code
consumes the comparator from coords row 4 whenever the sample key
carries LP_SAMPLER_SHADOW, which the callback now sets per group
from the group sampler's static compare_mode (the same
NIR/sampler-state agreement the native path relies on; bindless
sampler state is runtime-only, so the translator stages the
comparator unconditionally). The translator's lumped
"shadow/sparse" decline is split: shadow translates, sparse keeps
its own reason. Old-style shadow (comparator packed into the coord)
declines by name; the SPIR-V/GLSL builders do not produce it.

Measured: the lumped shadow/sparse blocked set was 3,328 cases /
96,456 events → all Pass, **2,379 cases fully retired**; successors:
sparse tex 915 cases (gate 6), min-LOD tex srcs 34 (gate 1's
successor, shadow+clamp forms).

## Gate 5 — "chain does not bottom out": DIAGNOSED, PARKED

Population: 64 cases universe-wide (the handle record's 12 were the
in-population subset), all `glsl.opaque_type_indexing.sampler.*`;
re-measured on the final stock build, all 64 still decline (46 CS +
18 VS xlate events). Mechanism as found, from the NIR of
`…dynamically_uniform.compute.isampler1d`: the NIR handle operand
is not a handle value but the ADDRESS of the descriptor pair in the
constant buffer, and for an indexed sampler array the address is
`cbuf_base + K + idx*S` with idx a runtime value (here loaded from
an SSBO; K = 0 / 64 for the texture / sampler halves, S = 96).
`trace_handle_def` requires a constant offset at every iadd, so the
trace fails and the case declines. This is not Fix A's shape: Fix A
un-forces a seed whose trace SUCCEEDS; here no static slot exists —
the slot depends on a runtime index, and the runtime handle is a
descriptor-table byte offset (entry × 32), so a landing needs a new
slot kind: the symbolic trace captures (cbuf, K_tex, K_samp, S, the
index def), the table builder publishes the array's entries
consecutively (scanning the cbuf in steps of S, decoding pairs),
two param qwords per dynamic slot carry the entry-base offsets, and
the tex site computes handle = base + idx×32. That changes the
published-table contract (a consecutiveness invariant and a scan
bound the builder does not have today), so it is design-shaped for
this batch. Ruling question 3 below; the open sub-question is the
scan bound — cbuf extent + pair validity, or an array extent
plumbed from the driver?

## Gate 6 — sparse: DIAGNOSED, PARKED

Two distinct walls.

(a) Residency carriage. Sparse tex ops and sparse image loads
return a fifth result component (the residency code) after the
texel. The service side can produce it today: gallivm returns it as
texel_out[4] under LP_SAMPLER_RESIDENCY, and the dynamic texture
state the callback copies already carries the residency pointer.
What does not exist is a carriage: the pinned tex group's result is
f[base..base+3] and f[base+4] is pinned as the lod/bias INPUT slot.
Writing the residency to f[base+4] is mechanically coherent in the
sim (the synchronous callback consumes inputs before writing
results, and the translator's readback loop already iterates the
def's components), and the block side has room — lgpu_tex_resp
carries 60 reserved words, 32 of which would hold a per-lane
residency word without changing the record's size — but as a
convention it is not in the pin: the pin's group definition needs
the sentence, and §6 needs the resp field claimed. That is a
pin/record amendment, outside this batch's authority.

(b) Sparse storage publish refusal. A sparse STORAGE image refuses
the whole launch at publish: build_tables synthesizes the 32-byte
descriptor from lp_jit_image, whose addressing fields (base + row /
image strides) cannot express llvmpipe's tile-major sparse layout
or its residency bitmap. The refusal is honest — the load/store /
atomic paths compute texel addresses from the descriptor — and
lifting it needs either a descriptor-format decision or a different
execution route for sparse storage (the JIT image service), not a
translator change.

Populations in the surgical universe, post-batch attribution:
sparse tex ops 915 cases; sparse image loads (the
bindless_image_sparse_load intrinsic, inside the unhandled-intrinsic
bucket) 780 sparse-named cases; sparse publish refusals 260 cases
(all publish declines in the universe are sparse-named). Ruling
questions 4–5 below.

## Gate 7 — explicit derivatives (txd): DIAGNOSED, PARKED

Carriage arithmetic: a txd op needs coords (4 slots) + ddx (3) +
ddy (3) = 10 values; the tex f-group has 8 (f[base..base+7]). For
≤2D forms it fits exactly (4 + 2 + 2), but there is no word to send:
the tex funct3 space is exhausted (SAMPLE, SAMPLE_LOD, SAMPLE_BIAS,
GATHER, FETCH, LOAD, STORE, SIZE = 0..7) and the pin holds aux = 0
for SAMPLE (`enc_tex` rejects otherwise), so even the ≤2D form
needs a pin amendment (aux = 1 on tex.sample as the derivatives
form, with gradient staging in the extension slots). 3D/cube txd
does not fit the group at all and would need a second word or a
wider group. The service side is ready in principle: gallivm takes
an lp_derivatives set + LOD_DERIVATIVES key (PER_QUAD in FS,
PER_ELEMENT elsewhere). The no-pin-change alternative — lowering
txd in the translator to tex.size + a shader-computed lambda +
tex.sample.lod — must reproduce gallivm's lambda exactly, including
PER_QUAD semantics (one lane's gradients serve the quad) from
per-lane values; judged a verdict risk and not attempted.
Population: 984 cases carry ≥1 txd event in the surgical universe
(all still decline; all Pass via fallback). Ruling question 6 below.

## Also found

- Size ops with unseeded handle defs: 107 cases in the txs set
  carry "tex size without a traced image handle slot" post-batch —
  the prepass never seeds those handle defs, the same shape as the
  4 `api.copy_and_blit…blit_image…scaling_and_offset{,_3d}` cases
  ("tex without a traced image handle slot") noted in the handle
  batch's tail. Together they are the handle-tracing tail's next
  item: one collect-pass gap, two consumer shapes.
- txf_ms_fb (op 6, framebuffer-fetch tex): 0 events in the surgical
  universe; it lives with the subpass family parked under gate 3.

## Ruling questions

1. (Gate 2) texture_samples: amend the pin's SIZE aux space with
   aux = 2 = samples? The service can answer from existing state;
   the translator emit is the gate-2 form with a different aux.
2. (Gate 3) MS image ops: publish the sample stride with the image
   entry (dynamic-state MS encoding, mirroring the texture side)
   so descriptor-addressed loads/stores can add idx·stride — and
   what carries it on the block side's launch state? Sub-question:
   stores too, or loads only?
3. (Gate 5) dynamic handle arrays: adopt the dynamic-slot design —
   symbolic trace of base + K + idx·S, consecutive publication of
   the array's entries, entry-base qwords in the param block? The
   open sub-question is the builder's scan bound: cbuf extent +
   pair validity, or an array extent plumbed from the driver?
   64 cases.
4. (Gate 6a) sparse residency: amend the pin's tex group with the
   residency result at f[base+4] (and claim residency[32] from
   lgpu_tex_resp's reserved words in §6)? The sim-side landing then
   follows the gate-1/4 pattern. 915 + 780 cases stand behind it
   (with their own successors).
5. (Gate 6b) sparse storage images: descriptor-format work, a JIT
   image-service route, or leave refused? 260 cases in the surgical
   universe.
6. (Gate 7) txd: amend the pin (aux = 1 derivatives form on
   tex.sample, ≤2D only, 3D/cube still declined), or a wider
   two-word form, or leave declined? 984 cases carry the op.

## Running decline total

41,538 (entering, estimate) − 4,186 measured full retirements
(union across the landed gates' sets: offsets 1,593, shadow 2,379,
image size 182, txs 12, txf_ms 20) = **≈37,352 cases**. Fork tip
`220e343` (five commits over `2c2968b`), lgpu tip is this record's
commit. DIVERGED remains 0 on the final build: every landed gate's
blocked set passes on the SIM arm, the two verification-caught
divergences (1D-array image sizes, MS image loads) are corrected /
reverted and re-verified clean, the 6,407-case regression sample is
clean, and the demo gates are byte-exact in both modes.
