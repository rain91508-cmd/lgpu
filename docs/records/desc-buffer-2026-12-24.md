---
kind: landing
date: 2026-12-24
topic: desc-buffer
queue-id: none
blocks: []
supersedes: []
---

# descriptor_buffer fix landing (2026-12-24)

Mesa `12969af` local on `lgpu-sim` (parent `fe26c63`), record
only here. No push, no CI dispatch; full-set judgment is the
recount's. Census: `/Local/chenpeng/desc-buffer/CENSUS.md`
(family population 5,432; current-build estimate ~1,660 Crash /
~600 fallback / ~2,210 Pass / ~960 NotSupported; sparse exactly
neutral, no sparse ruling).

## Mechanism

A descriptor-buffer set was bound as a stage constant buffer
with its host base never noted to the sim and extent
`UINT32_MAX`. Three consequences: (1) set 0 lands in CB1, which
the CS/VS shims assume is llvmpipe's descriptor heap, so heap
publication memcpy'd ~4 GiB and segfaulted; (2) the AS
descriptor in descriptor-buffer memory is the verbatim
app-visible GPU address, and native RT/ray-query traversal
dereferenced the root `bvh_base` unresolved (the instance
`bvh_ptr` was already resolved); (3) FS publication refused on
the bogus extent and fell back -- safe only because of that
extent: bounding it without noting would publish raw host
pointers.

Two further shapes surfaced under the stop rule while the
family started executing, both fixed at source:

- Descriptor writers (`lp_jit_image_from_pipe`,
  `lp_jit_bindless_texture_from_pipe`, and the BDA forms) left
  `residency`/`base_offset` unset for non-sparse resources.
  Legacy set memory is zeroed, descriptor-buffer app memory is
  not: poison residency made dense storage/sampled images read
  as sparse in the tex builder and crash in JIT code
  (storage_image at every stage, sect sampled_image). The
  writers now fully initialize their destination.
- AS slots were noted with size 0, resolving by earliest
  containment. A small stale registration inside the AS
  buffer's host range (recycled allocation from an earlier
  case in the chunk) won over the AS buffer's own range,
  publishing a root whose region ended before the traversal's
  first node read (FS load fault at root+0x28, result buffer
  0). AS notes now carry the full registered extent remaining
  at the target, forcing resolution to a containing range.
  This was the deterministic chunk-context Fail class
  (push/multiple/robust shapes, isolated Pass); matrix Fails
  fell 52 -> 39 (writer fix) -> 3 at jobs 4 (this fix).

## Fix / refusal split (census A+B+C+D)

- A. Crash floor: size-sanity predicate in
  `lp_lgpu_launch_add_heap` (`lp_lgpu.c:953`: null, 0, %16,
  oversize vs GPU space) plus a refused-set registry
  (`lp_lgpu_refuse_desc_set`, `lp_lgpu.c:495`; `refused` flag
  in `struct lgpu_desc_set`, `lp_lgpu.c:446`;
  `lp_lgpu_launch_add_desc_set` reports refusal,
  `lp_lgpu.c:1012`). CS/VS/FS shims
  (`lp_lgpu_cs.c:240`, `lp_lgpu_vs.c:542`,
  `lp_lgpu_fs.c:2882`) decline accounted on refusal and never
  heap-copy or raw-publish. A real descriptor-heap CB1 (true
  `heapRange.size`, `lvp_execute.c:5016`) is not refused.
- B. Root BVH resolve exactly as the instance pointer:
  traversal root store (`lvp_nir_ray_tracing.c:517`),
  ray-query initialize storing the resolved value to both
  root and initial traversal base
  (`lvp_nir_lower_ray_queries.c:334`), and trace-ray state
  init (`lvp_ray_tracing_pipeline.c:760`). Identity for
  host-form and unregistered values.
- C. Descriptor-buffer noting + shadow: renote core
  generalized to layout + descriptor bytes with the legacy
  set optional (`lvp_lgpu_renote_layout_base`,
  `lvp_descriptor_set.c:591`; descriptor-buffer entry
  `lvp_lgpu_renote_descriptor_buffer`,
  `lvp_descriptor_set.c:752`). True extent (layout size +
  inline uniform blocks) bound as the stage constant buffer
  (`lvp_execute.c:4974`), noted at offsets execution after
  the embedded-sampler write, and re-noted at emission
  (`emit_state` graphics, `emit_compute_state` compute,
  `lvp_trace_rays`, `handle_dispatch_graph`;
  `renote_descriptor_buffers`, `lvp_execute.c:304`) because
  contents can change between binds -- CTS stages descriptor
  bytes through an in-submission `cmdCopyBuffer` after
  binding offsets, so offsets-time noting alone reads stale
  bytes. Legacy/heap binds clear the recorded descriptor-
  buffer state so emission cannot re-note a stale layout.
  Buffer slots are host->GPU in the shadow only; AS slots are
  noted host-resolved (the shadow value is already
  GPU-correct) with the extent above; image/sampler extents
  are noted for tex. FS AS-slot publication resolves the
  descriptor-buffer GPU form back to its host range and
  refuses a small unregistered value (`lp_lgpu_fs.c:2923`).
  FS/CS/VS and RT shapes now translate instead of falling
  back (RT execution was not the fallback the census priced:
  directed RT shapes translate and execute).
- D. Mutable-in-descriptor-buffer (636 pop) refused: a layout
  carrying a `VK_DESCRIPTOR_TYPE_MUTABLE_EXT` binding declines
  publication, since the current element type is recorded
  nowhere for app-written bytes. Unbacked extent (no
  registered range contains the set, or offset+layout runs
  past it; `lp_lgpu_registered_range_remaining`,
  `lp_lgpu.c:391`) likewise refuses. AS values naming no
  registered range are left unnoted, as legacy renote does.
  All refusals are accounted publish declines to native
  fallback: never a crash, never a raw publish.
- E. capture_replay/max: NotSupported in reference, no work.

Defect-8 invariant: a translated shader must never see host
pointers. The shadow is the only sanctioned carrier of
descriptor contents to a translated shader, and app
descriptor-buffer memory is never rewritten except the
existing embedded-sampler write in `bind_db_samplers`.

`VkDescriptorBufferBindingInfoEXT` carries address + usage
but no size, so the backing check is the registered range
remaining at the set base (buffer allocations are noted at
bind-memory time with total size, sparse included), not a
binding extent.

## Directed results (final build)

- sample45 sim: Pass 33 / NotSupported 12 / Crash 0 /
  Fail 0 (census Pass 3 / Crash 28 / NS 12; all 28 Crash ->
  Pass). Declined 19 cases/events (xlate 16, publish 3).
- matrix sim (jobs 4): Pass 286 / Fail 3 / NotSupported 82 /
  Crash 0 (census sim Pass 125 / Crash 144 / Fail 20 / NS 82;
  Crash->Pass 141, Crash->Fail 3, Fail->Pass 20, Pass->Pass
  125). Declined 45/45 (xlate 24, publish 21). Ref unchanged:
  Pass 289 / NS 82, changed 0. The 3 Fails are
  sparse_residency embedded_imm_samplers ahit/chit/sect,
  each reprobed Pass isolated executed; at jobs 12 the same
  matrix shows 27 Fails with zero overlap with the jobs-4 set
  (chunk-context/load class, deterministic Pass->Fail 0 by
  isolated reprobe of every shape: push, multiple, robust,
  ycbcr, mutable, embedded).
- single-types sim: Pass 120/120, Crash 0 (census Pass 41 /
  Crash 79; all 79 Crash -> Pass). Declined 9/9, all xlate
  (sect shapes). Ref unchanged Pass 120.

## Differentials / regress / goldens / block

- Tranche-1 sample 6,980 (6 shards x jobs 2) vs
  descset-random l2b baseline: Pass 4,157 -> 4,215, Crash
  46 -> 16, Fail 36 -> 8, NotSupported 2,741; transitions
  Pass->Pass 4,157 (Pass->Fail 0), Crash->Pass 29,
  Fail->Pass 29, Crash->Fail 1, Crash->Crash 16, Fail->Fail
  7. Declined 84 cases / 98 events (xlate 79, publish 10,
  variant_cbuf_samples 6, codegen 3; l2b 81/96). The 47
  descriptor_buffer cases in the sample: Crash->Pass 27,
  Pass->Pass 5, NS 13, Crash->Crash 1, Crash->Fail 1; both
  non-Pass reprobed Pass isolated (sect xlate decline).
  Remaining tranche Crash/Fail are pre-existing non-family
  shapes (memory_model, buffer_device_address, ubo i8, ...).
- Established sample 5,823/5,823 Pass, declined 0, changed 0
  vs l2b. Regress 6,407/6,407 Pass, declined 0, changed 0.
- Goldens x6 byte-exact two rounds (tri c04b34ff, tex
  0904bd97, fractal e05bda4d, saxpy 9b86fc53, reduce
  62778836, rtquery dd9cc4b6).
- Block chain SOLO cold (make -B, m4/m5-runs moved aside):
  ALL M2/M3/M4/M5 GATE RUNS PASSED. No debug residue in tree
  (diagnostic edits restored from snapshots before commit).

Local-vs-deferred: directed + sample differentials are local
evidence; full-set judgment is the recount's.

## Revised expected recount headlines

Prior expectation: PASS-ON-LGPU ~1,111,922, fallback ~2,942,
diverged ~7,337. Family accounting from measurements: NS
~960 unchanged; Crash ~1,660 -> ~0 (directed Crash 0 in all
three sets; tranche descriptor_buffer Crash->Pass 27/29
non-NS). Fallback is now mutable-layout + sect-decline
shapes, not RT-stage: mutable 636 pop declined 8/12 matrix
stages (~424), sect 408 pop mostly xlate-declined (~350),
total family fallback ~775 vs census ~600 (+~175). The rest
of the crash population executes on LGPU: family PASS-ON
~2,210 -> ~3,690 (+~1,480). Combined: PASS-ON-LGPU
~1,113,400, fallback ~3,120, diverged ~5,680. The fallback
split is a matrix-cell estimate; the recount judges.

## Leftovers / named bounds

- Mutable descriptor-buffer sets stay fallback until type
  carriage exists (636 pop, ~424 declined by stage share).
- Sect-stage xlate decline remains the other fallback class
  (single-types 9/9 declines are sect).
- Registered-range-remaining is best-effort backing: a stale
  larger registration at a recycled host address can overstate
  it. Renote reads only the layout extent, which native would
  dereference identically; recorded, not guarded further.
- Emission re-note vs deferred FS rasterization follows the
  native descriptor-read timing hazard already present in
  llvmpipe (contents changed between draws in one submission
  are read at raster time by both paths).
- Chunk-context Fail class under load (matrix jobs 12: 27
  Fails, zero overlap with jobs 4, all shapes isolated Pass)
  is not diagnosed to a mechanism; deterministic Pass->Fail
  is 0 by isolated reprobe. Recount chunking may surface it
  as diverged noise in sparse_residency shapes.
- Capture-replay/unregistered AS values stay unnoted; native
  root resolve is identity for them.
