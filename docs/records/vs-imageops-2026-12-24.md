---
kind: landing
date: 2026-12-24
topic: vs-imageops
queue-id: none
blocks: []
supersedes: []
---

# VS image ops admission (2026-12-24)

Synchronization{,2} fallback family from the tranche-1 record
(item 7, extrapolated fallback ~8,256): read/write_image_vertex
shapes declined the VS with "image op outside FS/CS subset" and
ran native. Mesa local commit 252d81a (1 file, +11/-6) on
lgpu-sim atop b2006db; lgpu record commit follows 2ad4e72.
No pushes, no CI dispatch: push + recount is a separate word.
Work dir `/Local/chenpeng/vs-imageops/` (CENSUS.md is the
phase-1 census + mechanism + priced plan this implements).

## Shapes

Sample: 97 synchronization{,2} declined cases (48 + 49) in the
tranche-1 sample, all Pass-via-fallback, 195 decline events
(79x1, 10x2, 8x12). Vertex named in 69 (write 33, read 36),
no vertex in name 28 (CTS verification scaffolding VS, same
decline); 38 carry a geometry/tess name segment for the other
operation -- that pipeline's VS never reaches translation, the
declining VS is a separate plain VS+FS pipeline, and native
GS/TCS/TES stage debt inside those cases is NOT retired by
this fix (headline PASS-ON-LGPU is not stage coverage).
Dims 2D 66 / 3D 17 / 1D 14; the 7-format sync matrix
(r16g16b16a16_uint, r32_sfloat, r16_uint, r32_uint, r8_unorm,
r8g8b8a8_unorm, r32g32b32a32_sfloat). The declining VS is one
shader family: full-extent nested loops doing
bindless_image_load + bindless_image_store (an image copy
executed redundantly by every vertex lane), 2 descriptor-form
storage images, position passthrough. No atomics, queries,
sparse or sample ops in the population.

## Mechanism + fix (mesa 252d81a)

The only refusal was the stage predicate in
`image_op_common()` (lp_lgpu_nir.c:5362) and
`image_size_common()` (:5392), admitting only FRAGMENT/COMPUTE.
Everything downstream was already stage-generic: prepass handle
tracing (descriptor-form cbuf+offset, storage slot),
`handle_base_w()` VS handle words 52..83 in the 132-word
PARAM_VS block (since B-VSTEX), `uses_textures`, builder storage
publication (lp_lgpu_tex.c), tex_op service (store/iatom/load/
dquery, no stage predicate), and the VS shim already publishes
(NULL/NULL, like CS) and wires tex_op on uses_textures. VS has
no helper lanes (initial_mask is exactly the batch's vertices),
so image stores/atomics execute once per vertex, matching
native; the copy shader's redundant per-lane stores write
identical values to identical texels.

Fix: admit MESA_SHADER_VERTEX in both commons -- the whole
bindless image family (load/sparse-load/store/atomic/swap/
size/levels/samples via the shared helpers, cs_fs_vs_stage
precedent), not load/store only. Decline reason string kept
byte-identical for other stages; stale gate comment ("the VS
param block has no handle area") corrected. No shim, param
block, ISA, spike or block-model change. No variant-gate
change: the declining pipelines already pass
lp_lgpu_vs_variant_supported (plain VS+FS); has_gs_or_tes
untouched.

Bounded refusals that remain, verified by code inspection
(each still refuses exactly as before): subpass store/atomic/
sparse in both commons and subpass load FS-only
(xlate_subpass_load); dynamic-index image handle chains
("image handle chain does not bottom out at a constant-buffer
base", shared handle-chain family); bindless_image_texel_address
(prepass set, no dispatch case, "intrinsic outside S2 subset"
at every stage); non-constant-lod store, MS store nonzero lod,
64-bit float atomic, atomic/store format-width and dest-width
named declines in the xlate_bindless_image_* bodies; index-form
tex publication refusal at VS (builder refuses without launch
unit states; image intrinsics have no index form); GS/TES-variant
VS (variant gate, silent native); block-model VS tex (tex_op
NULL in block SH VS launches, faults -- recorded leftover
already true for B-VSTEX sampled tex, shape set widened to
load/store/atomic/size, no new failure mode, wiring block TEX
for VS stays separate work). Image arrays/cube/BUF/MS/sparse
dims and VS atomic/size/sparse forms are admitted on FS/CS
evidence, not sample evidence (see widening below).

## Verification (local; full-set judgment is the recount's)

Directed 97 (directed97.txt), both arms, jobs 6:
ref 97/97 Pass, wall 8.2 s; sim (LGPU_DEBUG=1, chunk 10)
97/97 Pass EXECUTED, declined 0 cases / 0 events, publish
declines 0 (no publish-failure clip-all), chunk-log decline
lines 0 (unmasking 0), wall 136.9 s, user 356.7 s. VS image
translations 195 events (words 136/160/186 by dim) -- exactly
the 195 decline events the family carried before. Timing:
~3.7 CPU-s/case sim vs ~0.22 CPU-s/case ref (~17x CPU; the
copy loop is 16,384 load+store pairs per vertex lane at
128x128, warp-serviced on the interpreter). Worst sampled
shape isolated (12-recreation signal_order 128x128
r32g32b32a32_sfloat): 3.2 s wall, Pass -- case timeout 900
not threatened. Extrapolated recount cost for ~8,256 cases:
~8.5 CPU-hours total, i.e. ~28 CPU-minutes per shard at 18
shards if evenly spread -- named shard-time cost for the
recount (descriptor_indexing precedent); no optimization
inside this landing.

Widening beyond the 97, both arms:
- 48 systematic-stride synchronization{,2}
  read/write_image_vertex mustpass cases outside the directed
  set (win32 excluded): ref 19 Pass / 29 NotSupported, sim
  identical verdicts, 19/19 Pass executed, declined 0,
  publish 0, unmasking 0 (LGPU_DEBUG chunk logs). Sim wall
  70.2 s at jobs 6.
- 14 other-shape probes: 6 binding_model
  shader_access storage_image.vertex (1d/2d/3d/cube/2d_array/
  single_descriptor), 6 glsl.atomic_operations *_vertex,
  2 memory_model message_passing image.guard*.vert. All
  14 Pass both arms, declined 0. Exactly stated: the
  storage_image.vertex and memory_model VS stayed variant-gate
  silent-native (FS-only translation in chunk logs, stage
  debt, no decline accounted) and the glsl atomic vertex VS
  is ssbo_atomic (NIR dump), so no CTS shape probed executes
  a VS image atomic/size/sparse op; those forms are admitted
  on FS/CS evidence as named above. No stop-rule events.

Sampled differentials (sim arm vs mutable-desc accounting,
jobs 12 total, chunk 50, bounded chunk/case timeouts 300/240
as in admission; tranche run as 6 contiguous shards at the
same chunk boundaries to parallelize retry serialization
under heavy host load, load average 50-140 during the run):
- Tranche-1 sample 6,980: declined 318 -> 222 cases,
  443 -> 248 events. The synchronization 97 cleared exactly
  (195 events); the +1 case is binding_model RT Crash
  decline-count wobble (one case 0->1, one 2->1, events net
  0, Crash in both runs). Verdicts Pass 4,136 / NS 2,741 /
  Crash 85 / Fail 18; Pass->Fail 4, Pass->Crash 9 (all 9
  bounded-timeout notes: 6 descriptor_indexing in-loop,
  descriptor_update random, spirv float16, pipeline_cache),
  Fail->Pass 2, Crash->Fail 1. Two of the Pass->Fail are
  directed-97 cases that Pass in the directed run.
- Established sample 5,823: Pass 5,819, Pass->Fail 3
  (coopmat composite, 2 MS-resolve), Pass->Crash 1
  (zero_initialize, bounded timeout), declined 0.
- Reprobe: all 17 Pass->nonPass flips from both samples
  re-run isolated (chunk 1, jobs 6, timeouts 900): 17/17
  Pass, declined 0. Deterministic Pass->Fail/Crash 0;
  flips are the load-flip / bounded-timeout family.
- Regress 6,407: 6,407/6,407 Pass, declined 0, identical
  to mutable-desc accounting (changed 0).
- Goldens x6 byte-exact, 2 rounds (tri c04b34ff, tex
  0904bd97, fractal e05bda4d 800x600, saxpy 9b86fc53,
  reduce 62778836, rtquery dd9cc4b6).
- Block chain run_m5.sh SOLO from cold (m4-runs/m5-runs
  moved aside, make -B all): MAKE-RC=0, M5-RC=0, ALL M2/M3/M4/M5 GATE RUNS PASSED.

Local-vs-deferred: directed 97 + widening 62 + differentials
+ regress + goldens + block are local. The full ~8,256-case
family judgment and recount headlines are the CI recount's.

## Revised expected recount headlines

Prior estimate (mutable-desc record): PASS-ON-LGPU
~1,093,786, fallback ~17,611, diverged ~10,804. This family
~8,256 fallback -> PASS-ON-LGPU if all execute as the
directed + widening evidence shows (97/97 and 19/19 Pass
executed, 0 declines, 0 publish): PASS-ON-LGPU ~1,102,042,
fallback ~9,355, diverged unchanged ~10,804. The 38/97
native GS/tess stage debt inside the sample means the
headline gain is not stage coverage. Recount shard-time
cost +~8.5 CPU-hours for this family is the named price.
