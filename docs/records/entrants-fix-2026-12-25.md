---
kind: landing
date: 2026-12-25
topic: entrants-fix
queue-id: none
blocks: []
supersedes: []
---

# Entrants fix — LANDED 2026-12-25/26 (L1–L6)

Scope: the 308 diverged entrants and 3,302 decline cases that entered
at the 2026-12-25 CI recount (ci-recount-2026-12-25.md: PASS-ON-LGPU
1,275,110 / fallback 3,216 / diverged 488 / declines 3,302 cases).
Diverged 488 = 180 defect-13 (out of scope, untouched) + 308
entrants. Ruling (user, 2026-12-25): fix diverged entrants +
binding_model declines first, before the capability tranche
(transform_feedback/ycbcr/RT/stages/sparse). Push on commit, no CI
dispatched at any landing; every number below is local directed /
differential evidence, and the headline revision is an expectation
exact only by the next recount. Baselines were NOT rewritten;
re-derive at next recount.

Correction to the recount record: the descriptorset_random diverged
split is sets4 44 / sets8 41; ci-recount-2026-12-25.md states the
pair swapped (sets8 44 / sets4 41). Verified against the diverged
list (diverged308.txt) during diagnosis.

Diagnosis: five parallel family diagnoses against mesa lgpu-sim
b7cd13e / lgpu 4228d20 (diag-dsr, diag-descbuf, diag-heap,
diag-memmodel, diag-misc; scratch /Local/chenpeng/entrants-fix/).
Landing order L1 heap+VS fallback, L2 translator smalls, L3
fence/size32/feedback, L4 tex-slot cap, L5 mutable extents+poison
holes, L6 poison root. Strict-group constraint held at every
landing: no new declines in any of the 27 strict groups (strict 0
in every differential below).

## Landings

| # | mesa lgpu-sim | lgpu master | content |
|---|---|---|---|
| L1 | 7241524 | — (4228d20) | heap stale-note forget + VS native fallback |
| L2 | 3b5dc65 | — | translator smalls (b2b32, mul_high, fround_even sign, width class) |
| L3 | c50f07b | 447a656 | fence ordering, dquery.size32 ISA pin, feedback defer-commit |
| L4 | e8b14c3 | b8ca9a8 | tex-slot cap 32→192, §9 extended handle/count areas |
| L5 | 3927ce5 | — (b8ca9a8) | mutable run extents, poison holes, img-entry capacity |
| L6 | f3e7ee6 | — | RT process-poison root (resolve_bda host-pointer truncation) |

All pushed on commit, remote tips verified after each push. No CI.

## descriptorset_random — diverged 85, declines 1,438

Declines: all 1,438 exactly one xlate decline, "tex handle slots
exhausted or offset out of range" (FS 520 / CS 796 incl. RT stages /
VS 122), verified by full local sim run. Cap was
LP_LGPU_MAX_TEX_SLOTS=32, also the pinned param map; sheer distinct
handle chains (sampledimghigh 789, storageimghigh 544, frag
ialimithigh input attachments the rest), dynamic chains already
collapse to one slot per binding. Fix L4 (below): measured first
with temporary cap-1024 instrumentation (not landed) over
dsr1438+descbuf1698+sparse4 — 2,323 translations >32 slots, max FS
182 / CS 168 / VS 166, median ~46–52, p90 82–106 — so N=192 covers
the whole measured population with margin. §9 amendment: slots
0..31 keep base handle/count words (FS w4..35/w106..137, CS/VS
w52..83/w132..163); slots 32..191 append past the previous block
ends (FS handles w138..297, counts w298..457, words 138→458; CS/VS
handles w164..323, counts w324..483, words 164→484), preserving
every existing offset, so ≤32-slot programs translate
byte-identically. ISA pin + count-word functions, gen_enc_h
BASE/MAX+EXT, lgpu_enc.h byte-identical in all three copies,
translator handle_word_w/count_word_w, tex builder hw/cw, FS/CS/VS
ext bases, block SH FS window 80→FS_WORDS. AS slots stay in the
base area. Block handles[8]/comp recs[32] remain demo-scoped, named.

Diverged 85 (RT ahit 32 / chit 31 / sect 22, all noia; 78 executed
declined-0, 7 also slot-cap declines): nondeterministic process
poison, not 85 case defects — most local chunk-50 runs 85/85 Pass,
poison runs fail the whole tail of one chunk process with output
ptr=0, no fault/refusal, declined native cases failing too, no
recovery within the process. Diagnosis named three candidate holes
(unpublished bias entries, shadow install race, registry reuse);
L5 closed all of them and the poison persisted (below). Root found
at L6: lvp_lgpu_resolve_bda truncated host pointers to uint32 and
resolved the low half in the GPU registry. Only ≤32-bit values can
be GPU addresses this process handed out; a wider value is already
a host pointer. One host-form caller among 34 resolve sites:
lvp_encode_as output (vk_acceleration_structure_get_va); every
other caller passes app-BDA GPU form. Once the bump-packed registry
span (base 0x40000000, ~3–9 MiB registered per RT case, 120–440 MiB
per 50-case chunk, no exhaustion vs SLM 0xFFFE0000) grew over the
low32 of the reused AS mmap cluster, encoded BVHs were written into
unrelated host ranges, the AS buffer stayed empty, and every later
RT case in the process missed everything — output ptr=0, no fault,
no publish refusal, declined native cases Fail too because the AS
itself was never encoded. Permanent per process, nondeterministic
across runs (ASLR/allocation history), interspersed Pass when an AS
allocation lands elsewhere. Ref arm (LGPU_SIM off) union141
chunk50/jobs4 8/8 clean: native llvmpipe RT state was never
poisoned. Capture (temporary instrumentation, not landed): run i5
chunk1 PPP then 47/47 Fail, 94 wrong resolves, e.g. host-form
0x7326483b2000 low32 0x483b2000 → wrong host 0x7325d0cd8ed0. Audit:
all other host_addr_for callers already guard ≤UINT32_MAX. Fix:
guard in lvp_lgpu_resolve_bda + get_bda_internal_resource (fallback
host form), 2 files +10/−3.

Also dsr publish 23 surfaced at L4 (storageimghigh/nosampledimg
shape, Pass via fallback): image-entry capacity 8192 (slot 74 run
42; vert shape past 16384 at slot 143 run 92). L5:
MAX_IMG_ENTRIES 8192→32768 (sampler stays 8192, no measured
population), directed 23/23 decl0.

## descriptor_buffer + mutable_descriptor + descriptor_update — diverged 38, declines 1,356 + 330 + 12

Diverged 33 = mutable_descriptor.graphics_vert_type_mask{11 masks}
× 3 buffer kinds, deterministic: the designed mutable-layout
publish refusal worked, but VS was the only stage with no native
fallback — publish_failed clipped the whole batch and returned
true, a wrong answer instead of an accounted decline (CS returns
false to native, FS invokes the retained native JIT; frag 39 and
comp/RT-comp 231 mutable refusals already Passed via native). Fix
L1: native VS JIT retained in the program at draw_llvm install
(lp_lgpu_vs_set_native_jit); every pre-execution clip-all path
(publish refusal, poison, slot/frame overflow, arena/region
exhaustion) falls back to native, accounted publish once per
program. Gate exact: global_addr_native_unsafe = load/store/
global_atomic address chain with no load_const_buf_base_addr_lvp
leaf (BDA/physbuffer GPU-form value native must not dereference;
heap/descriptor-form bottoms out in the const-buffer base and stays
fallback-eligible) + ray-query programs keep clip-all. Converts 33
diverged → fallback and disarms the class for every future VS
publish refusal. Defect-8 intact: native reads app descriptor
bytes itself; no host pointer reaches a translated shader.

Diverged 5 = sparse_residency push_template
graphics_{chit,comp,miss,rgen,sect}_sets{3,4}_push_set*_commands_2,
chunk-context: all declined CS xlate (tex slots) at recount, Pass
isolated and in local chunk-50 full run, not reproduced in
diagnosis; matches the descriptor-buffer landing's named
chunk-context leftover. The L6 poison root may explain them:
evidence — four of five are RT stages, all five declined to native
execution in a chunk process, and the poison mechanism makes
declined native RT cases Fail with no fault and no refusal once an
AS encode has been misdirected (the AS buffer itself stays empty),
which is exactly a chunk-context, load/allocation-dependent Fail
that passes isolated. Not proven for these five specifically (no
capture of them inside a poisoned process; L1 directed
descbuf-diverged38 ran 38/38 Pass). Exact by recount.

Declines, by mechanism:
- Tex handle slots ~1,023 (multi-set descbuf shaders >32 distinct
  image/sampler descriptors; mutable multiple_arrays_mixed 192
  likewise). Retired by L4 cap 192.
- b2b32 missing ~226 (sect intersection-shader traversal; sole
  out-of-subset op in that shader). Fix L2: exact sub(0,zext(a!=0))
  (native SExt i1, 0/0xFFFFFFFF). descbuf sect318 declined
  318→111 at L2 (remaining tex-slot 78 + mutable-publish 33 named),
  207 ON; the tex-slot remainder retired at L4.
- Mutable-in-descriptor-buffer publish refusal 336 (303 publish +
  33 sect xlate at diagnosis; 336 after L2/L4 removed the other
  gates): bounded refusal kept deliberately. App writes descriptor
  bytes via vkGetDescriptorEXT + copy; destination type is recorded
  nowhere, so type carriage is not reliably recordable and aliasing
  views of the same bytes make reinterpretation unsafe. After L1
  all 336 are honest accounted fallback, vert leg included.
  Deferred price: 336 fallback-Pass cases; no bounded fix priced.
- Mutable legacy arrays, no noted binding extent 138 (renote noted
  an extent only when every element mapped to one kind; mixed/
  unwritten mutable arrays noted none). Fix L5: renote emits
  maximal same-kind run extents per binding (binding index +
  bind_end; extent_for clusters a binding's runs across other-kind
  gaps, guard spans the whole binding, gap/bias/trailing positions
  publish the null entry — an element written as another kind reads
  as the null descriptor through this slot kind, never
  reinterpreted; >128 runs/binding keeps the previous bounded
  refusal). Declared count past the noted extent (shifted chain)
  publishes the declared run with a null tail. Directed mutable330
  330/330 decl0 (aliasing 108/138 + multiple_arrays_mixed 36);
  legacy+mixed 174 retired exactly.
- Codegen setrecon far 75 (multiple 72 + push_template 3, surfaced
  at L4 once tex slots stopped masking): setrecon fixup offset past
  setrecon.far ±128 KiB (fail_off 135392–227628, both codegen
  attempts). Deferred: widening needs an ISA encoding amendment
  (D-ISA-14 scale/width) across spec/interp/block/goldens for 75
  fallback-Pass cases.
- descriptor_update.acceleration_structure 12: ray_query sect 4
  were b2b32, ON at L2; ray_tracing chit/miss 8 decline xlate
  "multiple function impls" (translator is single-impl, RT pipeline
  CS carries several). Bounded refusal kept; RT-tranche scope.

## descriptor_heap — diverged 63, declines 28

Mechanism: stale descriptor-buffer note at a reused heap base. The
noted-descriptor-set registry is keyed by host base pointer only;
descriptor-buffer sets are noted from app-buffer bytes and never
forgotten (app buffer lifetime not hooked), while handle_heap bound
CB1/CB2/CB3 without forgetting any noted set at that base. Heap
buffers reuse bases freed by preceding descriptor_buffer cases in
the same chunk process (CI chunk 67: ~147 descriptor_buffer cases
precede the heap cases), so launch published the stale shadow —
heap bytes with only the stale slots rewritten to stale targets —
instead of the add_heap scanned copy. Buffer/AS/sampler/static
shapes executed wrong and Failed (materialised record bases were
truncated host pointers — a defect-8 widening); dynamic
image/texel/combined shapes hit the tex builder's noted-check and
publish-declined to fallback. Hence 63 diverged + 28 declines, one
mechanism, allocation-history dependent (union90 all Pass isolated;
exact CI chunk-67 shard-15 replay reproduced the CI heap rows
exactly; minimised to 10 descbuf cases + 2 heap cases). Fix L1:
handle_heap + CB3 embedded bind (bind_embedded_samplers, 3 sites)
forget the noted set at the heap base and record heap_bases[3] in
rendering_state; renote_descriptor_buffers (compute/graphics/
exec-graph/ray emission) forgets heap bases then re-notes
descriptor buffers. Last-model-wins per base; a descriptor-buffer
rebind re-notes authoritatively. No ISA/param/translator change.
Bounded-refusal alternative (size-mismatch guard) rejected: converts
Fails to fallback not PASS-ON, misses equal-size collisions, leaves
the tex noted-check wrong.

## memory_model + memory — diverged 64 + 2, declines 72

Transitive 72 declines / 40 diverged: decline-then-native-crash.
The CS shader's sole out-of-subset op was b2b32; declined to native,
the 5 physbuffer-involving combos (40) dereferenced the GPU-form
BDA address natively and crashed, the 4 no-physbuffer combos (32)
Passed via fallback. Fix L2 b2b32 (above): directed mm-trans72
72/72 Pass decl0; 40 diverged → ON, 32 fallback → ON, declines
72→0. A bounded refusal would have kept the native-crash shape.

message_passing.ext .frag 24 diverged, executed declined-0,
deterministic multi-thread Fail, Pass at LP_NUM_THREADS=1: FS
atomic-access visibility. Payload plain store/load via BDA + guard
atomicStore/atomicLoad via SSBO, cross-invocation across FS stamps
on llvmpipe threads; ordering semantics were dropped end to end
(translator never checked ACCESS_ATOMIC, barrier intrinsic CS-only,
interpreter fence.* a no-op assuming single-threaded execution —
false for FS stamps). atomicRMW passed because the AMO service
serializes. Fix L3: fence.rel before an ACCESS_ATOMIC SSBO/global
store, fence.acq after an atomic-access load, system scope, FS/VS/CS
all stages admitting them (shared/scratch excluded, scheduler
program order; atomicRMW already AMO-serialized); barrier intrinsic
fence half admitted at FS/VS (bar.wg stays CS workgroup-only);
interpreter fence.* is a real host seq-cst fence
(__atomic_thread_fence), both copies textually identical. Bounded
refusal was wrong here: declining FS physbuffer shapes re-creates
decline-then-native-crash.

memory.pipeline_barrier uniform_texel_buffer.1048576 ×2 diverged:
textureSize 16-bit truncation — dquery.size packed each dimension
in 16 bits, 262144 texels & 0xFFFF = 0, index chain garbage.
memory is a strict group: no refusal acceptable. Fix L3:
dquery.size32 pinned (funct3 4, aux = component 0 width/1 height/
2 depth/3 levels, one full-32-bit dimension at rd, 0 past the last
level); ISA pin + enc.h three copies byte-identical + asm form;
translator txs/bindless/txd per-component, packed size no longer
emitted; mesa tex service + block TEX + tex_refd + SH aux/install.
Audit: levels/samples single full-width, lodq f32 pair full,
packed levels<<48 unreachable.

## spirv_assembly — diverged 40, declines 24

Diverged: float_controls2 round/round_ev −0 sign 16 (f32/f16
magic-add in f64 loses zero sign; f64 construction already
sign-exact, not in population) + width-normalization class 24
(bit_count 12: ctpop returned at source width vs 32-bit def, upper
bytes garbage / i64 mangled; isign 12: computed at i32 for def<32,
conversion consumer read the lane verbatim, i8 store clobbered
neighbour elements). Fix L2: fround_even copysign blend on zero
result; bit_count trunc/zext to def width, isign at def width,
find_msb/find_lsb sext/trunc to def (audit: trunc-to-32 was invalid
IR at i8/i16 source; ineg/inot i32-lane masked results also
covered), xlate_alu epilogue int normalize-to-def guard (1-bit
lanes excluded), cs_store/cs_store_checked element-width trunc/zext
so no producer mismatch reaches memory. Directed spirv div40 40/40
decl0.

Declines 24: mul_extended non-32 6 fixed L2 (mul_high 8/16
extend-to-32, 64-bit 32-bit-half decomposition + sign correction,
operands normalized to operand width; 6 ON decl0). Remaining 18
kept as bounded refusals, deferred:
- Matrix 16bit_storage frag 12: rte/unspecified 8 codegen
  frame-exceeds (frame 346,592 / 377,312 > 262,144 bound), rtz 4
  xlate recon-label count >2048. Fixing needs both FS stack
  provisioning from measured frame + cap raise and a wider
  recon-label encoding, after which the rtz frame likely still
  exceeds. Rare-case: keep refusal.
- Lod query in compute 6: dquery.lodq assumes FS quad derivatives;
  CS derivative-group lod needs explicit gradient carriage or
  translator-side lod computation. M for 6 fallback: keep refusal.

## renderpasses — diverged 16, declines 4

m10_feedback_loop sample_2 16 diverged, executed declined-0:
per-sample FS commit inside the sample loop — iteration 2 commits
sample 2, iteration 3's feedback fetch reads back the permuted
value; native buffers all samples' outputs and blends after the
loop. Fix L3: defer-commit chosen over snapshot (snapshot fixes
fbfetch only; deferral mirrors native and fixes every same-surface
read): per-sample phase 0 execute + save commit-consumed outputs,
phase 1 replay commit (late ZS, deferred early ZS, occlusion,
blend); early-write ZS placement unchanged (fbfetch depth forces
late unless early-tests forced). Directed feedback sample_2 16 +
sample_3 16 all Pass decl0. (sample_0/1 ref-arm failures are the
separate ledgered native bug, REFERENCE-FAILS, not diverged.)

Declines 4 = sparse_filling input_attachment_{63,127}: 64/128
subpass inputs, tex-slot cap. Retired by L4; directed sparse4 4/4
decl0.

## descriptor_indexing — declines 38, diverged 0

All 38 FS xlate "read_first_invocation in nested loop outside
subset": deliberate step-cost bound, not missing dynamic indexing —
non-uniform access lowering wraps the access in its own RFI loop,
and a user loop around it (depth ≥2) would run a frame-sized trip
count per stamp in the interpreter (minutes/case vs native Pass).
Non-loop controls translate and pass on LGPU. Kept deliberately;
fix would be a cost-model/hoisting change (M–L, risk of
minutes-long cases) for 38 fallback-Pass cases.

## Poison holes closed at L5 (root was L6)

L5 closed the three diagnosis candidate holes, each a correctness
hole regardless of the poison: bias positions publish null entries
in storage/sampled/sampler dynamic runs (count-bump reservation left
stale TLS ctx funcs/dyn/samples); descriptor-set shadow
generation-tagged snapshot/install with bounded rebuild on
generation change (install checked only shadow_current, a re-note
during the unlocked build could be overwritten stale); registry
assign returns its region by value (entry pointer escaped the lock
into realloc use-after-free); forget_desc_set retires shadows/copies
into a bounded 512-entry graveyard instead of freeing under
possibly-live stamp/workgroup launches; registry earliest-containing
audited and kept with evidence (byte-correct under host reuse,
required for one-object-one-GPU-address equality; stale
embedded-address aliasing named, no registry-local fix without free
hooks); LGPU_DEBUG onset logging. Root was still unproven after L5,
stated plainly in the commit: stress union141 chunk50/jobs4
pre-graveyard 3/8 runs poisoned, after all holes 4/20 (106 Fails +
1 Crash), debug capture 1/6 with generation-change 0 and
registry-overlap/bias counts identical clean vs poisoned — none of
the closed holes was the root. L6 found it (resolve_bda truncation,
descriptorset_random section). Post-fix stress union141
chunk50/jobs4 20/20 runs 141/141 Pass decl11 (pre-fix 4/20
poisoned).

## Verification per landing (all local; CI deferred to next recount)

Common chain each landing: directed exact lists, differentials vs
the previous landing (tranche1 sample 6,980; mech sample 11,192
where run; established 5,823; regress 6,407), goldens ×6 two rounds
byte-exact vs previous landing, block solo cold ALL M2/M3/M4/M5
PASSED (m4/m5-runs moved aside each time). Deterministic
Pass→Fail 0 and new declines 0 (strict 0) at every landing; all
flips observed were the named RT poison nondeterminism, each
verified Pass isolated.

- L1 directed: mini2 12/12 heap decl0; chunk67 shard15 250 replay
  exact-vs-CI, only heap rows move 8F+2decl→Pass decl0; union90
  90/90 decl0; heap431 clean run 409P/0F/22NS decl0 (other runs 1–2
  AS heap Fails varying cases = pre-existing nondet, baseline Fail2
  AS; iso/chunk AS directed Pass on re-run); descbuf diverged38
  38/38 (33 vert publish fallback + 5 xlate); mutable frag/comp
  controls 6/6 publish; renote-after-heap 22/22; switch/concurrent
  31P/2NS decl0; BDA/physbuffer vert 13P/5NS decl0. Differentials
  vs denormal-ftz base: tranche1 Pass4230/Fail9/NS2741 decl72 (6
  dsr sets4 ahit/sect flips Pass iso+chunk, known nondet; 1 heap
  Fail→Pass), established 5823/5823, regress 6407/6407. Goldens ×6
  byte-exact vs base. Block ALL PASSED.
- L2 directed: mm-trans72 72/72 decl0; spirv div40 40/40 decl0;
  spirv declines24 all Pass, declined18 = matrix12 + lodq6 exact,
  mul_extended6 ON; descbuf sect318 318 Pass, declined 318→111,
  207 decl0 ON; AS declines12 sect4 decl0 ON, chit/miss8 remain.
  Differentials: tranche1 Pass4237/Fail2/NS2741 decl64 (was 72),
  mech 11192 Pass6985/NS4207 decl0 flips0, established 5823/5823,
  regress 6407/6407. Goldens ×6 byte-exact vs L1. Block ALL PASSED.
- L3 directed: message_passing 24/24 decl0 ×3 multi-thread runs +
  7 siblings; pipeline_barrier 2 + 65536/storage siblings 4/4 decl0;
  feedback sample_2 16 + sample_3 16 Pass decl0. Differentials vs
  L2: tranche1 flips0 decl64, mech flips0, established 5823/5823,
  regress 6407/6407. Goldens ×6 byte-exact vs L2. Block ALL PASSED
  (make -B).
- L4 directed chunk50/jobs8: dsr1438 1407P (1385 decl0 + 22
  publish-fallback)/31F RT ahit/chit/sect decl0 clustered chunks
  13/16 (25/31); descbuf1698 1672P/25F/1Crash clustered chunk19
  (23/26), declined593 named gates (mutable publish510 =
  336+138+mixed36of192, multiple codegen72, push codegen3, AS
  xlate8), Pass decl0 1090; sparse4 4/4 decl0. All 57 directed
  Fails Pass isolated = RT poison nondet, variance named.
  Differentials vs L3 under load: tranche1 Pass4235/Fail4/NS2741
  decl64→44, 2 flips both Pass iso+chunk decl0 (poison), mech
  flips0, established 5823/5823, regress 6407/6407. Goldens ×6
  byte-exact vs L3. Block ALL PASSED.
- L5 directed: mutable330 330/330 decl0; descbuf1698 declined
  593→419 = mutable-descbuf publish336 + codegen75 + AS xlate8;
  dsr publish23 23/23 decl0. Poison stress as above (root unproven
  at L5). Differentials vs L4: tranche1 Pass4223/Fail16/NS2741
  decl44→41, 14 flips one poison chunk all Pass iso, mech flips0,
  established 5823/5823, regress 6407/6407. Goldens ×6 byte-exact
  vs L4. Block ALL PASSED.
- L6 directed: stress union141 chunk50/jobs4 20/20 runs 141/141
  decl11 (pre-fix 4/20 poisoned). Differentials vs L5: tranche1
  Pass4236/Fail3/NS2741 decl41, Fail→Pass14 (the L5 poison chunk),
  1 Pass→Fail memory_model transitive Pass iso ×3 nondet,
  established 5823/5823, regress 6407/6407. Goldens ×6 byte-exact
  vs L5. Block ALL PASSED.

Deferred verification: no CI dispatched (push-on-commit rule);
headline numbers exact only by next recount, baselines re-derived
then, not rewritten here.

## Deferred, named with prices

All remaining shapes are accounted bounded refusals passing via
fallback; none diverges deterministically.

| shape | cases | price / disposition |
|---|---:|---|
| mutable-in-descriptor-buffer publish | 336 | bounded refusal kept; type carriage unrecordable (vkGetDescriptorEXT + copy), aliasing-unsafe; no bounded fix priced |
| codegen setrecon far (multiple/push) | 75 | needs D-ISA-14 encoding amendment (scale/width) across spec/interp/block/goldens |
| descriptor_update AS multiple-impls | 8 | RT tranche (multi-impl translator) |
| spirv matrix 16bit_storage frag | 12 | FS stack provisioning + cap raise AND wider recon-label encoding; rtz frame likely still exceeds; rare-case keep |
| spirv lod query in compute | 6 | gradient carriage / translator-side lod, M for 6; keep |
| descriptor_indexing RFI nested loop | 38 | deliberate step-cost bound; cost-model/hoisting M–L, minutes-per-case risk; keep |
| descbuf chunk-context (sparse_residency push_template) | 5 | diverged at recount, not reproduced; L6 poison root may explain (evidence above); exact by recount |

## Revised expected headlines vs recount base

Expectation chain per landing (L1–L6), exact only by recount;
baselines NOT rewritten, re-derive at next recount.

| metric | recount base | expected |
|---|---:|---:|
| PASS-ON-LGPU | 1,275,110 | ~1,278,087 |
| fallback | 3,216 | ~468 |
| diverged | 488 | ~270 (deterministic remainder incl. defect-13 180; poison tail retired at L6) |
| declines | 3,302 | ~471 |

Per-landing expectation steps: L1 ON ~1,275,201 / FB ~3,221 / DIV
~392 / declines ~3,274; L2 ON ~1,275,530 / FB ~2,972 / DIV ~312 /
declines ~2,985; L3 ON ~1,275,572 / FB ~2,972 / DIV ~270 /
declines ~2,985; L4 ON ~1,277,890 / FB ~665 / DIV ~270 + poison
variance / declines ~668; L5 ON ~1,278,087 / FB ~468 / DIV ~270 +
poison variance / declines ~471; L6 DIV ~270 deterministic
remainder only, ON/FB/declines unchanged in expectation.
