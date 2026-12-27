---
kind: landing
date: 2026-12-24
topic: descset-random
queue-id: none
blocks: []
supersedes: []
---

# descriptorset_random: RT crash floor + handle-chain admission (2026-12-24)

Two landings, local commits only (no push, no CI; full-set
judgment is the CI recount's). Mesa Landing 1 `ebc5004`;
Mesa Landing 2 and this record committed locally with it.
Work dir `descset-random/` (diagnoses `diag-rtcrash.md`,
`diag-handlechain.md`, directed lists, run/compare/verify
harness, snapshots `snap1/`/`snap2/`).

## Landing 1 — RT crash correctness floor

Premise correction: there is no ray query in these cases.
The test shader declares the acceleration structure and
skips it in descriptor checks; the common raygen does
`traceRayEXT`; the merged RT-pipeline NIR contains zero
`rq_*` intrinsics, traversal already inlined as
`load_global` code. The admission record's attribution to
`@rq_initialize` aborts was wrong for this family.

Mechanism: address-space mismatch in native traversal.
The encoded TLAS instance node carries the BLAS address
(`bvh_ptr`) in GPU space (app instance data carries
`vkGetAccelerationStructureDeviceAddressKHR`, which
returns the registry GPU address while sim is enabled;
`lvp_encode_as` stores it unchanged). When the merged RT
compute shader declines translation (handle-chain
decline), native gallivm executes it and dereferences
the GPU-form `bvh_ptr` (fault addresses `0x40000328`,
`0x4000cb28` = GPU base `0x40000000` + `0x28` root-node
offset) as a host pointer. The descriptor-form root is
dual (shadow GPU form / original host form), so the TLAS
walk starts correctly natively; only the embedded
instance pointer is GPU-form. Miss/call/rgen declined
cases passed because the ray never descends into a BLAS.
This is a different seam from the mutable-descriptor
ray-query refusal, which cannot cover it.

Fix: new NIR intrinsic `resolve_bvh_addr_lvp` applied to
the instance pointer only in `lvp_build_ray_traversal`
(root resolve deliberately not done, leftover below).
Gallivm SOA converts GPU->host through a registered
callback (`lp_build_set_bvh_addr_resolver`, identity
when unregistered; llvmpipe registers
`lp_lgpu_host_addr_for`-based resolver on first sim
enable; >32-bit or unregistered values stay identity).
AOS lowering is an explicit unreachable (traversal node
fetches unimplemented there). The LGPU translator case
is identity: GPU form is already correct in GPU space.

Verification (2026-12-24): directed RT 30/30 Pass
(28 Crash->Pass via fallback, declines named xlate;
declined-miss and translated-sect controls Pass).
Tranche-1 sample 6,980: Crash 85->50 (35 Crash->Pass),
Pass 4,136->4,164, declined 222 unchanged, Pass->Fail
12 all reprobed Pass isolated (deterministic 0),
Fail->Pass 5. Established sample 5,823/5,823 Pass,
regress 6,407/6,407 Pass, declined 0 both. Goldens x6
byte-exact two rounds; block chain SOLO cold ALL
M2/M3/M4/M5 GATE RUNS PASSED.

## Landing 2 — handle-chain admission

Bounded shape A from the diagnosis, with four premise
corrections found in implementation:

1. Shifted chains. The index expression carries a
   constant C, so the chain base K = binding_base -
   C*stride sits before the binding (measured K offsets
   -64/-128/-48 relative to set) or interior. K alone
   cannot distinguish an exact match on one binding from
   a shifted match on the next same-kind binding; both
   exact-preferred and unique-candidate resolutions
   proved wrong/too strict on directed evidence (2
   executed Fail; then 47/65 declined). Landed form is
   the union cluster: the address arithmetic is the
   truth. Extent lookup collects kind/stride/planes-
   compatible noted extents whose element starts align
   with K, clusters from the first reachable extent
   while the next base is within one stride of the
   cluster end, guard = cluster span in elements,
   bias = dummy positions before the first extent, and
   a valid map marks positions inside a compatible
   extent. The builder publishes every position
   K+idx*stride across the cluster (bias dummies
   reserved, gap positions null entry / matrix sampler
   0), so idx maps to the descriptor at its arithmetic
   address regardless of binding. An out-of-binding
   index inside the cluster therefore reads the
   neighboring binding's descriptor (Vulkan OOB indexing
   is UB/robustness territory); named semantics choice.
2. descriptor_indexing runtime arrays are 4096 entries,
   not 16 (the 16 is the UBO figure), prime-indexed
   across the whole array. Exact-count publication
   needs 4096 entries/slot: `LP_LGPU_MAX_IMG_ENTRIES`
   and `LP_LGPU_MAX_SAMP_ENTRIES` 512/32 -> 8192 (two
   frame-sized runs), tex ctx/tables heap-allocated,
   then thread-local reusable in FS/CS/VS shims (a
   missed CS/VS ctx free leaked ~3 MB per dispatch and
   flipped memory_model cases to Crash; builder resets
   counts and the per-entry fields publish sites do not
   unconditionally write). Registry host-page hash +
   launch dedupe hash remove the quadratic scans
   whole-array publication exposed (alloc failure falls
   back to linear scans permanently; grow-tail indexes
   new pages, old pages already hashed or on the big
   list — verified).
3. Partially-bound null elements: unwritten elements
   have NULL functions and must publish a dummy 1x1x1
   zero entry (shared zero page; zero reads, stores
   land in the page — robustness null-descriptor
   outcome), not refuse. Static-slot NULL still refuses.
4. FS publish refusal must fall back, not drop the
   tile. Native JIT pointers are retained in the
   program; refusal accounts a publish decline once and
   calls the retained native function, with publication
   decided before framebuffer side effects.

Plus the tasked components: dynamic image resolution +
storage publication; `tex_handle_value` guard at the 6
direct param-handle sites; exact count from lvp-noted
binding extents (effective-type renote; mutable extent
only when all elements map to one kind; renote at set
creation so never-updated sets have extents; variable
descriptor count uses layout descriptorCount, lvp
tracks no allocated count) resolved at launch, guard
via appended param count area (section-9 amendment:
FS count words 106..137, CS/VS 132..163; ISA spec +
`lgpu_isa.py` + generated headers updated); ALU index
admission (ior/iadd/isub/iand/ixor/bcsel/mov; imul/ishl
producers still refuse) with stride/kind validation
(image stride 64/96, sampler 32/96; planar declines);
`read_first_invocation` via ballot+ctz+existing shfl
(helper lanes excluded, subgroup-relativized);
dynamic dquery levels/samples/lod-0 size exact, lod>0
bounded-refused (also image store lod>0; txd admitted,
its internal size query is lod-0). Capacity/null/
kind-mismatch/missing-extent refuse at publish ->
native fallback in all stages, declines named exactly.

Step-cost bound: FS `read_first_invocation` at loop
depth >= 2 declines exactly ("read_first_invocation in
nested loop outside subset"). The descriptor_indexing
in_loop frag shape measures ~265 s/case executed
(4096 iterations/pixel, ~2B interp steps); those stay
Pass-via-fallback instead of risking CI timeout
conversion. CS/VS nested RFI executes.

Verification (2026-12-24/25): directed handle-chain
160/160 Pass, declined 45, unmasking 0 — dsr 65/65
Pass declined 7 (all xlate 32-slot cap, executed
58/65 as diagnosed), descriptor_indexing 95/95 Pass
declined 38 (all in_loop frag, the RFI bound above;
executed 57/95). Directed RT 30/30 Pass declined 5
(slot cap; merged RT CS now translates 25/30).
Tranche-1 sample 6,980 vs baseline: declined cases
222->81 (events 96; publish 8, xlate 79,
variant_cbuf_samples 6, codegen 3), Pass 4,136->4,157,
Crash 85->46, Fail 18->36; vs Landing 1: Pass->Fail
13, all 13 reprobed Pass isolated executed (chunk
contention; deterministic Pass->Fail 0), Crash->Pass
4, Fail->Pass 2. Established sample 5,823/5,823 Pass
declined 0; regress 6,407/6,407 Pass declined 0.
Goldens x6 byte-exact two rounds (tri c04b34ff, tex
0904bd97, fractal e05bda4d, saxpy 9b86fc53, reduce
62778836, rtquery dd9cc4b6). Block chain SOLO cold
(make -B, m4/m5-runs moved aside): ALL M2/M3/M4/M5
GATE RUNS PASSED. No debug residue in tree.

## Revised expected recount headlines

Prior estimate (vs-imageops record): PASS-ON-LGPU
~1,102,042, fallback ~9,355, diverged ~10,804.
Landing 1: diverged -~3,467 -> fallback. Landing 2:
dsr executed 58/65 sample x119.55 = ~6,934 fallback
-> PASS-ON; descriptor_indexing executed 57 of the
95 declined (38 in_loop frag stay fallback under the
RFI bound, not the diagnosed 95/95); RT crash family
now mostly translates (directed 25/30 executed), so
~2,889 of the ~3,467 go diverged->PASS-ON directly
and ~578 remain fallback at the slot cap. Combined:
PASS-ON-LGPU ~1,111,922, fallback ~2,942, diverged
~7,337. The RT executed fraction is a 30-case directed
sample; the recount judges.

## Leftovers / named bounds

- Root BVH resolve not done: `root_bvh_base` callers
  (rq_initialize, RT pipeline init); BDA/push-constant
  AS root forms in declined lowered-rq shaders can
  still fault the same way. Descriptor-form root dual.
- Unregistered <=32-bit instance pointer stays identity
  in native traversal (never a GPU address handed out).
- >32 tex slots decline at slot allocation; ~837
  extrapolated dsr + ~578 RT remain fallback there.
- Entry capacity 8192 img / 8192 samp; runs past that,
  mixed-kind mutable element, missing extent, planar
  binding, first extent >1024 positions past K, guard
  >9216, >256 extents: publish refusal -> fallback,
  accounted kind=publish. Descriptor-buffer/heap handle
  bases have no noted extent and refuse likewise.
- FS nested-loop RFI bound above (38 di cases).
- Size query lod>0/dynamic lod, image store lod>0 on
  dynamic, scaled index producers, stride/kind
  mismatch: bounded declines named in code.
- Sampler slot before any image slot: publish refusal
  (pre-existing). Block model: count words zero, no
  dynamic-handle support in block launches.
- Per-launch cost: builder memsets full 8192-entry
  tables (384 KiB) per launch/stamp; ctx/tables are
  thread-local reusable. A memory_model comp case
  measures 13.5 s wall / 56.8 s sys single-case;
  recount shard-time cost is the named price.

Local-vs-deferred: directed 160+30, tranche/established/
regress differentials, goldens, block chain are local.
Full-set judgment and recount headlines are the CI
recount's. Nothing pushed.
