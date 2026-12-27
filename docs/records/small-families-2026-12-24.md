---
kind: landing
date: 2026-12-24
topic: small-families
queue-id: none
blocks: []
supersedes: []
---

# LGPU small-families batch record — BDA .vert, memory_model, descriptor_heap, ubo sub-4, rasterization line-mode/MS

Date: 2026-12-24 EST (work on whss5, 2026-12-25 CST). Mesa
`lgpu-sim` 2739487 -> 922ab36, four local commits: 9d151d9
(zero-element VS + no-position), e78fb39 (descriptor_heap),
58faaf1 (ubo sub-4-byte), 922ab36 (stipple / line-mode MS).
Lgpu 19f0f15 at batch start; this record is the only lgpu
change. Installed build current (build7, prefix
libvulkan_lvp.so 2026-12-25 10:52 +0800); no reconfigure.
Local commits only; no push, no CI dispatched. Full-set
recount deferred; evidence below is local directed +
differential only. Work dir /Local/chenpeng/small-families/
(RESUME.md, diag-bda.md, diag-memory.md, diag-heap.md,
diag-ubo.md, diag-stipple.md).

Headline: five tranche-1 small families retired by exact
census, not extrapolation. Family-exact recount delta:
PASS-ON-LGPU +1,569, fallback -175, diverged -1,394
(arithmetic and caveats at the end). Differentials:
deterministic Pass->nonPass 0 (7 bounded-timeout flips, all
7 Pass on isolated reprobe); one new accounted decline in
the tranche sample from the zero-element VS widening
(Pass via fallback, named below).

## 1. binding_model.buffer_device_address .vert (9d151d9)

Census vs extrapolation: population 4,716 exactly. Supported
iff set in {0,3,7} and count != replay (set15/31 exceed
MAX_SETS 8, replay needs capture-replay): 2,520 supported
regular = 840/stage, plus 2 op_access_chain specials Pass.
Pre-fix classes exact: PASS-ON-LGPU 1,682 (840 frag + 840
comp + 2 specials), DIVERGED 840 (all supported .vert,
Crash), UNSUPPORTED 2,194. Admission extrapolation said
~726 diverged (6 sampled crashes x weight 120.9); it
understates by 114 because supported-vert is 17.8% of the
population vs 15.4% of the sample.

Mechanism: the .vert pipeline has zero vertex elements and
writes no gl_Position (gl_PointSize + imageStore only), so
the VS variant gate never attempted translation, the VS ran
native JIT, and native code dereferenced the GPU-form
buffer device address (defect-8 handout, base 0x40000000)
as a host pointer: segfault at 0x40000100. Translator, VS
shim publish, and BDA carriage were already complete
(CS/FS same body Pass executed). Two gates: (1) zero-element
variant admitted only under LGPU_CAPTURE; (2) prepare()
poisoned on no-position and scatter dereferenced the
position slot.

Fix (lp_lgpu_vs.c, lp_lgpu_nir.c): admit zero-element VS
generally with the one-element guards (!has_gs_or_tes,
!need_edgeflags, !clip_user, !clamp_vertex_color,
num_outputs <= 8), capture-mode removed; prepare poisons
only on position mismatch either way; no-position scatter
mirrors native draw_llvm (pos == -1: clipmask 0, skip
viewport, generic slots copied); VS load_input slot >= 2
declines accounted instead of clip-all.

Directed: directed31 ref/sim 19 Pass / 12 NotSupported, sim
declined 0, publish 0. Whole supported .vert set
bda840.txt 840/840 Pass both arms, sim declined 0, publish
0, unmasking 0, translated 874 events, 840 VS-translated
chunk lines. Tranche differential: 6 sampled BDA .vert
Crash->Pass; frag shapes gain +1 translated event (the
fullscreen VS now translates), verdict unchanged.

Refusal/deferred: diag fix B, the native SOA
global-address resolve floor (gallivm load/store/atomic
global via the BVH resolver, gated on resolver-registered),
is NOT landed. BDA-dereferencing native/declined VS
(3+-element, GS/TES/mesh, xlate-declined) remains
segfault-exposed until it lands; it is a floor under this
fix, not a substitute (alone it would ledger Pass with the
VS native, hiding stage debt).

## 2. memory_model physbuffer .vert (same commit 9d151d9)

Census vs extrapolation: exact crashing population 280, not
the ~329 stratified extrapolation (8 sampled crashes).
Shape: message_passing/write_after_read 140 each, .vert,
payload and/or guard physbuffer (guard 168, payload 168,
both 56; payload-only shapes crash identically — the
record's "physbuffer-guard" understated it),
payload_local + guard_local, type f32/u32, scope
device/queuefamily. Analogues .comp/.frag 280 each already
Pass executed; .vert non-physbuffer 232 Pass native.

Mechanism: identical to section 1 — zero-element VS stayed
native and dereferenced the GPU-form physbuffer BDA pushed
in push constants. Not a physbuffer-guard mechanism, not
an interpreter fault (no fault line; host segfault in
native JIT, only the 2-word dummy FS translated). The
zero-element admission is the shared fix; VS image ops
admission from the earlier landing is what makes the image
payload/guard shapes translate instead of decline.

Directed: memory280.txt (exact physbuffer .vert set)
280/280 Pass both arms, sim declined 0, publish 0,
translated 292 events. Non-physbuffer probe 24/24 Pass
both arms, declined 0. Tranche differential: 8 sampled
memory physbuffer .vert Crash->Pass.

Cost bound: memory .vert cases now execute in the
interpreter (point-cloud draws, ~61k vertices x 50
iterations per case); directed 280 took ~10 min at jobs 8,
and the memory shards were the long pole of the tranche
differential. This is sim wall-clock cost, not a verdict
risk, but recount shard timeouts must budget for it (see
verification: bounded-timeout flips below).

## 3. binding_model.descriptor_heap (e78fb39)

Census vs extrapolation: population 431, whole-population
census on the pre-fix build both arms: PASS-ON-LGPU 163,
PASS-VIA-FALLBACK 128, DIVERGED Crash 95 + Fail 23,
UNSUPPORTED 22; ref 409 Pass / 22 NotSupported; declined
223 cases / 242 events. Admission extrapolation from n=4
(~216 diverged / ~216 fallback / ~0 PASS-ON) was wrong in
both halves: the sample was stride-aliased and pre-landing
(desc-buffer 12969af had already retired both sampled
crashes), and the dominant Crash class (indirect
index/address, 85/85 Crash) was not sampled at all. Exact:
diverged 118, fallback 128, already executing 163.

Mechanisms (exact partition of 223 declined + 23 Fail):
(1) RFI-wrapped handle, 148 cases: heap lowering wraps the
whole 64-bit handle in read_first_invocation + ieq;
collect_tex_handles seeded the RFI result and trace failed
("tex handle def used outside tex"). (2)
load_global_constant unhandled, 56 cases (buffer/AS half
of indirect/push-address/shader-record families). Crash
seam: 95 = declines whose native fallback then dereferenced
a GPU-form push BDA (shader-record family declines
identically but its record address is host-form, so it
falls back Pass — the control case). (3) FS heap
publication missing, 18 deterministic Fail: FS shim
published raw heap bytes, host pointers verbatim in GPU
memory, translated FS faulted on the truncated host
pointer. (4) Publish refusals, 19 fallback: NULL static
slots refused instead of publishing the null entry;
dynamic heap slots had no noted extent. Latent behind (1):
non_packed strides 64..512 vs the exact stride set, and
heap index bound is heap capacity, not the shader array
size.

Fix A-E (8 files: lp_lgpu_fs.c, lp_lgpu_nir.c,
lp_lgpu_tex.c, lp_lgpu.c/h, lp_texture_handle.c,
lp_lgpu_cs.c, lp_lgpu_vs.c): A FS add_heap mirror of
CS/VS, copy freed on all exits. B RFI handle trace for tex
and image seeds, two same-stride scaled terms, one
unscaled byte-offset term for unaligned. C heap stride
admission (stride >= descriptor size, multiple of 8, heap
CBs only) + guard reads publish the count word; count
from heap extent for un-noted heap CB1-3, mixed-kind
registry validation (descriptor functions pointer checked
against the known lp_texture_functions registry), run
trimmed to the last plausible position. D
load_global_constant = load_global. E null static slots
publish the null entry, null dims/levels 0. Supporting:
texture-functions registry, desc_set_noted, gpu_addr_of
largest-remaining-extent (stale-registry chunk context),
add_heap minimum 128 B copy (8 B heapRange vs stride 16).

Directed: whole 431 both arms. Ref 409 Pass / 22
NotSupported (unchanged). Sim PASS-ON 407, fallback 0,
Crash 0, Fail 2, NotSupported 22; declined cases/events 0,
publish declines 0, translated 631 events. Baseline was
ON 163 / FB 128 / Crash 95 / Fail 23 / NS 22. The 2 Fail
(non_packed.heap_with_push_index.
acceleration_structure_stride_384/512) Pass isolated
(heap-bad2 2/2) — chunk-context flake, mechanism not
isolated beyond the stale-state class; reprobe12 12/12
declined 0. Tranche differential: 4 sampled heap cases —
3 decline-retired Pass->Pass (2 xlate, 1 null publish),
1 Pass->Crash bounded timeout
(basic.compute.acceleration_structure, process died in
chunk) that Passes isolated reprobe, declined 0,
translated 5. No new heap declines anywhere in the
differentials; the guard count-word publish produced no
adverse transition (the one slow reprobe,
descriptor_update.random.uniform_buffer_compute, is not a
heap case and Passes isolated in ~3 min).

Deferred/named bounds: heap run trim — an index past the
last plausible descriptor faults on the guard instead of
reading null; CB2 sampler-heap / CB3 embedded raw publish
parity with CS/VS (no scanned copy; shader does not
normally read sampler record bytes); defect-8 scan limit
pre-existing and not widened — the add_heap scan rewrites
only 16 B-aligned qwords naming registered ranges,
unregistered host pointers (e.g. descriptor functions)
remain verbatim in the heap copy and raw heap-byte reads
can observe them, while materialised handles are GPU-form;
AS chunk-context flake 2 (above).

## 4. ubo sub-4-byte descriptor range (58faaf1)

Census vs extrapolation: predicted exact diverged 156, not
the extrapolated ~109. The sample hit only the i8vec slice
(30 of the 156); u8vec / int8 / uint8 / int16 / uint16 /
float16 sub-4 shapes were unsampled or sampled only in
NS/comp_access form. Shape: block size (descriptor range)
1-3 bytes, single_basic_type + instance_array_basic_type
25 shapes per subfamily x 2 x 3 stages = 150, plus
single_basic_array std430 {int8_t,uint8_t} array[3] = 6.
Count correction vs diag/task: directed lists are 57 rows
/ 56 unique (1 dup), baseline sim unique 22 Pass / 30 Fail
/ 4 NotSupported; the diag "49 directed / 26 fails"
miscounts. The superset was run.

Mechanism: not 8-bit addressing. Upstream
lp_jit_buffer_from_pipe_const replaced any constant buffer
smaller than sizeof(float) with a static zero buffer
(fake_const_buf, num_elements 0); LGPU noting noted
data=fake_const_buf size 0, shadow publication resolved
that to GPU address 0, and the translated shader loaded
through base 0 (+ member offset), faulting at GPU 0x0/0x1.
Native lavapipe read the same fake zeros and passed only
because CTS expected values for these blocks are all zero
— masked breakage, not correct data delivery.

Fix (lp_jit.c, one line + comment): guard
current_size >= sizeof(float) -> current_size > 0;
null/zero-size still fake_const_buf + 0. Callers checked:
4 lvp_descriptor_set.c descriptor-write sites, lp_setup.c
FS constants, lp_state_cs.c CS constants — all gain real
sub-4 data, num_elements = DIV_ROUND_UP(size,4) = 1.
Rejected: renote-side fix (real pointer already destroyed
by the guard), shadow-publish zero page (mimics fake
zeros, masks real nonzero sub-4 data), translator decline
(range is runtime state).

Directed both arms: union182 (directed56 + predicted156,
overlap 30) ref 178 Pass / 4 NotSupported, sim 178 Pass /
4 NotSupported, PASS-ON 178, declined 0, publish 0,
translated 356, unattributed 0. Directed56 subset sim
52 Pass / 4 NS (30 Fail->Pass, Pass/NS unchanged).
Predicted156 subset 156/156 Pass ON, declined 0, publish
0, translated 312 — the full predicted family, not a
sample. Tranche differential: 3 sampled i8vec Fail->Pass.

Bound: spillover sub-4 UBO outside the ubo group is fixed
generically (any group with a UBO descriptor range < 4 hit
the same path) but not separately enumerated or run; not
counted in the headline delta.

## 5. rasterization line-mode / MS (922ab36, "stipple")

Census vs extrapolation: exact affected 48, executed 47,
not the extrapolated ~54. The family is misnamed: the
decline is line rasterization mode (bresenham /
rectangular-smooth) into a multisample framebuffer, for
every stipple class (dynamic / static / no stipple);
stipple state is carried natively in both arms and 1x
stipple already translated and passed. Affected shape:
primitives_multisample_{4,8}_bit.{dynamic,no,static}_
stipple.{bresenham,smooth}_* = 48, all Pass via fallback
pre-fix; one (..._4_bit.static_stipple.
bresenham_line_strip_wide) is in mesa lvp-skips.txt, so
the executed recount contribution is 47 fallback. Same
shape at 2/16/32/64-bit is NotSupported both arms. The
sample stride confounded stipple class with line mode
(weight 27 per declined case -> 54).

Mechanism: bresenham/smooth lines are single-coverage:
lavapipe sets disable_multisample, so the FS variant key
presents coverage 1 with cbuf_nr_samples 4/8. The LGPU
gate variant_cbuf_samples refused cbuf outside
[1, coverage]; simply relaxing it would read uninitialized
color_mask[s] for planes s >= coverage in the commit loop.
Native blend mirrors mask_idx = multisample ? s : 0,
replicating the single mask to every sample plane.

Fix (lp_lgpu_fs.c): gate cbuf_nr_samples <= LP_MAX_SAMPLES
when !key->multisample, <= coverage when multisample;
commit plane_mask = color_mask[multisample ? s : 0],
per-plane epi dst read-modify-write unchanged; envelope
comments updated. Audit, no guard added: MS zsbuf under
coverage 1 still refused variant_zsbuf (zsbuf_nr_samples
== coverage unchanged); occlusion counts the single
coverage mask once, as native; load_output fb-fetch
SAMPLEID=0 single tier reads plane 0, as native.

Directed both arms: stipple126 (48 affected + 108 MS
regression + 16 1x controls + 2 2-bit NS) ref 120 Pass /
6 NotSupported, sim 120 Pass / 6 NotSupported, PASS-ON
120, declined 0, publish 0, translated 477, unattributed
0. Stipple48 subset 48/48 Pass ON, declined 0 (baseline 48
declined cases / 216 events variant_cbuf_samples),
translated 219. Stipple108 subset 104 Pass / 4 NS, ON 104,
declined 0. Tranche differential: 2 sampled
dynamic_stipple.bresenham cases decline-retired
Pass->Pass (variant_cbuf_samples events 3 each -> 0,
translated 0 -> 3).

Deferred: MS zsbuf + bresenham/smooth line mode —
variant_zsbuf refusal kept; ZS plane replication is a
separate larger item. This family has no depth attachment
and is unaffected.

## Verification (final, this record)

Differentials sim-only vs spirv-asm baselines
(/Local/chenpeng/spirv-asm/runs/), compare.py, bounded
timeouts 300/240, host load 50-77 during the tranche run:

- Tranche 6,980 (6 shards x jobs 2, chunk 50): baseline
  Pass 4,218 / Crash 15 / Fail 6 / NS 2,741, declined
  77 cases / 91 events, translated 11,360 events. New Pass
  4,228 / Crash 8 / Fail 3 / NS 2,741, declined 72 cases /
  82 events, translated 14,930 events (+3,570). Transitions:
  Pass->Pass 4,211, NS->NS 2,741, Crash->Pass 14,
  Fail->Pass 3, Pass->Crash 7, Crash->Crash 1,
  Fail->Fail 3. Changed 663.
  Case-class explanation: Crash->Pass 14 = BDA .vert 6 +
  memory physbuffer .vert 8 (sections 1-2). Fail->Pass 3 =
  ubo i8vec (section 4). Declined cases 77 -> 72: retired
  6 (heap xlate 2 + heap null publish 1, section 3;
  stipple variant_cbuf_samples 2, section 5;
  descriptor_buffer sparse null publish 1 — null-slot
  spillover from heap fix E), new 1 (below). Decline kinds
  (cases): xlate 69 -> 68, publish 5 -> 3,
  variant_cbuf_samples 2 -> 0, codegen 1 -> 1. Translated
  delta distribution: +1 in 575 cases, +2 in 49 (the
  zero-element fullscreen VS now translating across frag
  families; binding_model.shader_access 388 changed,
  descriptorset_random 53, mutable_descriptor 38,
  dynamic_rendering 38, memory write_after_read 37 +
  message_passing 16), one case +2,785 in chunk
  (synchronization pipeline_cache_graphics, many pipeline
  creations; 3,202 isolated vs 1,601 baseline). Remaining
  non-Pass: Crash->Crash 1
  (descriptor_indexing.storage_buffer_after_bind_in_loop,
  bounded timeout both runs), Fail->Fail 3 pre-existing
  (info.device_extension_dependencies, dynamic_rendering
  m10 feedback loop, spirv_assembly vec3 i8 sign_comp).
- Established sample 5,823 (jobs 6, chunk 50): 5,823/5,823
  Pass, declined 0 cases/events, transitions Pass->Pass
  5,823, changed 78 — all translated-count only (+1 x75,
  +4 x2, +8 x1; events 10,279 -> 10,370), pipeline-library
  and image device-scope zero-element VS shapes.
- Regress 6,407 (jobs 6, chunk 50): 6,407/6,407 Pass,
  declined 0, changed 0, translated events 6,930 both.

Reprobes: every Pass->nonPass flip (7, all tranche, all
Pass->Crash with bounded-timeout / process-died notes, no
Pass->Fail) reprobed isolated chunk 1, timeouts 900/900:
7/7 Pass, declined 0. Classes: descriptor_heap AS
chunk-context (1), descriptor_indexing storage-buffer
in-loop (3), descriptor_update random (1, ~3 min isolated;
an LGPU_DEBUG=1 attempt flooded 154M debug lines and was
killed and rerun clean — debug-print volume, not a batch
effect), spirv float16 logical_nan frag (1),
pipeline_cache_graphics (1). Deterministic Pass->nonPass
= 0. No named stop.

Zero-element VS blast radius, measured: new declines 1 in
tranche 6,980, 0 in sample 5,823, 0 in regress 6,407. The
one: binding_model.descriptorset_random.sets8...uab.vert.
noia.0, Pass->Pass, declined 0 -> 1 xlate, deterministic
on isolated reprobe — "VS translation declined: tex
handle slots exhausted or offset out of range", FS
translated, native VS fallback Passes. This is the
accounted-decline class the widening was expected to
create (silent-native becomes PASS-VIA-FALLBACK, verdict
unchanged); the full-set decline surface is unmeasured
until the recount (caveat below). No prepare-poison
clip-all Fail appeared in any differential.

Heap guard count-word: no adverse transition attributable
in any differential (heap sampled cases above; no new heap
declines; sample/regress declined 0 throughout).

Goldens x6, two rounds, byte-exact both rounds, all rc=0:
tri c04b34ff919861e468cd9fe3f76f9df9, tex
0904bd97202d8cf4efd65d78a6eb52ac, fractal
e05bda4d9a7a777bad0faebfe7f19f98, saxpy
9b86fc537969567a8d61a55fa7b00633, reduce
62778836f7f40cf0cc601b0327130c1c, rtquery
dd9cc4b60f89f4252fea3680d620ca70.

Block chain SOLO cold: m4-runs/m5-runs moved aside
(pre-small-families), make -B all MAKE-RC=0, run_m5.sh
M5-RC=0, tail ALL M2/M3/M4/M5 GATE RUNS PASSED. Nothing
heavy concurrent.

## Deferred / named bounds (consolidated)

- Native BDA resolve floor (diag-bda fix B) not landed:
  BDA deref in native/declined VS variants beyond
  zero-element, and in GS/TES/mesh, remains segfault-
  exposed. Gallivm-wide codegen + registration-timing
  question open.
- Heap: trimmed-run guard fault past last plausible
  descriptor (not null read); CB2/CB3 raw publish parity;
  defect-8 scan limit (16 B-aligned registered qwords
  only, unregistered host pointers verbatim in heap copy,
  raw heap-byte reads can observe them); AS chunk-context
  flake 2 in directed 431, isolated-pass.
- MS zsbuf + bresenham/smooth line mode: variant_zsbuf
  refusal kept, ZS plane replication separate.
- Memory sim cost: physbuffer .vert (and zero-element VS
  generally) now interpreter-executed; directed memory280
  ~10 min jobs 8, tranche memory shards long pole,
  pipeline_cache translated events roughly doubled.
  Recount timeouts/sharding must budget for it; bounded-
  timeout Crash notes under load are the failure shape,
  reprobe-proven non-deterministic here.
- Ubo sub-4 spillover outside ubo group fixed generically,
  unenumerated; descriptor_buffer null-publish spillover
  observed once in sample. Neither counted below.

## Expected recount headlines (local evidence only)

Prior expected (spirv-asm record): PASS-ON-LGPU ~1,114,030,
fallback ~2,548, diverged ~5,622. Family-exact deltas:

| family | PASS-ON | fallback | diverged |
|---|---|---|---|
| BDA .vert 840 Crash->Pass | +840 | 0 | -840 |
| memory physbuffer .vert 280 Crash->Pass | +280 | 0 | -280 |
| descriptor_heap ON163/FB128/Crash95/Fail23 -> ON409* | +246 | -128 | -118 |
| ubo sub-4 156 Fail->Pass | +156 | 0 | -156 |
| rasterization line-mode 47 executed FB->ON | +47 | -47 | 0 |
| total | +1,569 | -175 | -1,394 |

*Heap ON409 counts the 2 chunk-context Fail as Pass
(isolated-proven); directed chunked run showed ON407 +
Fail2.

Revised expected recount: PASS-ON-LGPU ~1,115,599
(1,114,030 + 1,569), fallback ~2,373 (2,548 - 175),
diverged ~4,228 (5,622 - 1,394).

Caveats, in order of size uncertainty: (1) zero-element VS
full-set decline surface unmeasured — every fullscreen VS
in the admitted set is now attempted; declines ledger
PASS-VIA-FALLBACK instead of silent PASS-ON (1 such case
in the 6,980 tranche sample, 0 in sample/regress), so the
recount could move PASS-ON -> fallback by an unmeasured
amount with no verdict change; prepare-poison Fail risk
showed 0 in differentials but is likewise only
sample-bounded. (2) Heap flake 2: if the AS chunk-context
Fail repeats at recount chunking, PASS-ON ~1,115,597 and
diverged ~4,230. (3) Uncounted spillover gains (ubo sub-4
outside ubo, null-slot publish) move fallback/diverged ->
PASS-ON by small unenumerated amounts. (4) Sim wall-clock
cost (memory .vert, pipeline_cache) can surface as
bounded-timeout Crash notes under recount load; all such
flips here reprobed Pass isolated. Full-set judgment is
the recount's; nothing above is CI evidence.
