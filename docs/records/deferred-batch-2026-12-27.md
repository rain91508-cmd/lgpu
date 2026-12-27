---
kind: landing
date: 2026-12-27
topic: deferred-batch
queue-id: Q1, Q2, Q3, Q4
blocks: []
supersedes: []
---

# Deferred batch — 2026-12-27

Base mesa `4a16ae8` / lgpu `8ec8f19`. Landings pushed, no CI:
mesa `556a99c` (setrecon.xfar), `de93adc` (mutable noting),
`e7ca4eb` (frame/label/lodq); lgpu `27e703e` (ISA xfar) + this
record. Work dir `/Local/chenpeng/deferred-batch/`. Directed
populations are the exact prior decline lists (mutable336 and
setrecon75 extracted from the entrants L5 descbuf1698 run;
matrix12/lodq6/rfi38 from prior work dirs); baseline at base tip
re-measured: every directed case Pass via fallback, declined as
named (336 publish / 75 codegen / 12 matrix / 6 lodq / 38 RFI).

## Mutable-in-descriptor-buffer publish 336

Mechanism: descriptor-buffer sets have no set object and no
per-element type record; app writes descriptor bytes via
vkGetDescriptorEXT + copy (or memcpy / GPU copy / address reuse),
so the current type of a mutable element is recorded nowhere and
renote refused every layout with a mutable binding
(`lvp_lgpu_renote_descriptor_buffer`). That refusal is correct
in general, but too broad for this population: the layout's
allowed-type set determines the carriage for most masks.

Fix (`de93adc`): layout creation records the allowed-type mask
per mutable binding (type list looked up by binding number —
the previous stride computation indexed it by sorted order, a
pre-existing bug for unsorted bindings). Renote admits:
- singleton allowed sets (213 cases): effective type is the
  singleton, noting identical to the non-mutable layout;
- uniform+storage buffer pair (30): same slot layout, note size
  = registered range remaining at the data pointer,
  num_elements kept verbatim in the shadow so the
  shader-declared robust bound stays correct.
Combined/dynamic/AS/inline singletons keep refusing.

Kept bounded refusal (93): image kind pairs
(sampled+storage 30, utexel+stexel 30, sampled+input 3) — a
dynamic run would reinterpret other-kind elements at publish
time; sound only with builder kind validation (functions-field
registry check), priced M, not landed. Mixed texel+buffer mask
240 (30): dual-noting would let the tex builder read
buffer-written bytes as an image descriptor (wild deref) or leak
the host pointer to a buffer shader (defect-8); no bounded
sound form without recorded types.

Directed 336: 336 Pass, publish declines 336 -> 93, exactly the
priced remainder.

## Setrecon-far codegen 75 — D-ISA-14 amendment landed

Design: `setrecon.xfar` trio (funct7 0x0D/0x0E/0x0F), .far
split layout with the 18-bit field a signed word offset (byte
offset >> 2), range -524288..524284 step 4. Encoding-clean and
backward-compatible: the .far family already requires
4-byte-aligned targets, narrowest-tier encoding leaves every
previously encodable program bit-identical (goldens unchanged),
old decoders fault cleanly on the new funct7 values. Spec
§5.1/§8 + D-ISA-14 amendment note, `lgpu_isa.py` encoder/decoder
(boundary roundtrip checked), `gen_enc_h.py` + enc.h regenerated
byte-identical x3 (md5 953b70d3), both interpreter copies,
translator fixup third tier (fail debug now names the kind).
Residual bound: a >512 KiB .text shader declines again; the
scale-16 extension is priced in the diagnosis if ever measured.

Directed 75 after xfar: 75 Pass, codegen declines 75 -> 18.
The 18 unmasked a second gate, not setrecon: FS/VS entry frame
309008/374832 > 262144 bound (frag/vert buffers2_sets4 +
buffers8_sets1). Retired by the frame landing below; final
directed 75 Pass declined 0.

## Spirv matrix-frag 12 + lod-query 6 (+ frame caps)

Prior prices were stale: stage landings made measured-frame
provisioning the norm everywhere except FS, and the
derivative-group lane permutation already gives workgroup
stages quad order.

- FS frame provisioning: stack arena from measured frame
  (256 KiB floor, shared stage arena, alloc failure refuses to
  native instead of aborting); FS and VS frame caps 512 KiB
  mirroring CS (VS/TES/TCS/GS arena already grew to need).
  Worst retained 16 MiB/thread, only on threads running such
  programs.
- Recon-label widening (translator-internal, no ISA change):
  labels to 262144 — lui x0 nop past 2048, placeholder split
  imm13 + rd-field bits, heap collection tables. Existing
  programs byte-identical.
- Lod query + derivatives admitted at workgroup stages
  (CS/mesh/task) with derivative group LINEAR/QUADS; VS/TES/
  TCS/GS and derivative_group NONE keep named declines. The
  derivative admission also restores CS derivative execution
  the TES backstop gate had refused.

Directed: matrix12 12/12 Pass declined 0 (rtz frame fits the
512 KiB cap), lodq6 6/6, deriv441 whole family 441 Pass
declined 0 (was 6 lodq; mesh/task lodq 12 also recovered).

## Descriptor-indexing RFI nested-loop 38 — refusal renewed

Re-priced against the current interpreter: the steps-since-
barrier hang guard and slice yield are CS-only in effect (FS
emits no bar.wg; FS yield re-enters immediately), so they do
not change this family's cost. Measured representative
(combined_image_sampler_in_loop, gate experimentally disabled,
snapshot restored, not landed): still executing after 354 s
single-core at load ~5 when stopped, vs ~1-2 s native fallback
for the whole case; the recorded ~265 s/case basis is, if
anything, optimistic. Admission as-is is not a bound: trip
count, stamp count, and distinct-index count are runtime
values, and the gate is the only thing preventing an arbitrary
FS user-loop + non-uniform access from converting a fallback
Pass into a chunk timeout. Retirement path priced M:
clone-side collapse of the non-uniform-access RFI loop to the
existing per-lane service, restricted to read-only forms, then
directed measurement of all 8 type shapes; even collapsed, the
intrinsic 4096-iteration loop leaves tens of seconds per case.
Not landed: 38 fallback-Pass cases do not buy that risk.
Directed baseline: 38 Pass via fallback, declined 38 xlate,
unchanged.

## Verification

Directed populations above, all Pass executed or bounded
refusal named. Differentials vs prior sample baselines
(tranche1/established entrants L6, mech denormal-ftz, regress
stress-fails at base tip): tranche1 6980 Pass->Fail 0,
declines retired 3, new-declined 1 (mutable tesc mask48:
TCS translation now attempted since stage landing, bounded
publish refusal, verdict Pass unchanged; not strict);
mech 11192 Pass->Fail 25, all robustness oob_uniform_read,
pre-existing at base tip (same shape Fail in stress-fails
sample-mechanism), new-declined 0; established 5823 all Pass
declined 0; regress 6407 all Pass declined 0. No new declines
in the 27 strict groups. Goldens x6 byte-exact, two rounds,
no re-base (xfar/label widening leave existing programs
bit-identical). Block chain solo cold: make -B, run_m5
M2-M5 ALL PASSED. Local sampled verification per standing
amendment; exact headlines deferred to recount.

## Revised expected headlines

Vs stress-fails expectation (PASS-ON ~1,463,621 / fallback
~11,600 / diverged ~1,279): conversions mutable 243 +
setrecon/frame 75 + matrix 12 + lodq 18 = 348 fallback ->
PASS-ON. **PASS-ON ~1,463,969 / fallback ~11,252 / diverged
~1,279 unchanged.** Exact only by recount; baselines not
rewritten. Remaining named fallback in this batch: mutable 93
(63 image pairs priced M + 30 mask240 no bounded form), RFI 38
(collapse priced M, minutes-per-case risk).
