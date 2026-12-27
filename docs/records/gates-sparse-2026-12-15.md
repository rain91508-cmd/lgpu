---
kind: landing
date: 2026-12-15
topic: gates-sparse
queue-id: none
blocks: []
supersedes: []
---

# Gates stream item 3 -- sparse storage images (260 cases)

Landing record, 2026-12-15. Ruling (user, 2026-12-14, grill
item 7 option A -- the descriptor-format route): extend the
published image description with sparse tile geometry +
residency carriage; teach the interpreter's storage addressing
the tile model; unbound-tile semantics stated in our model:
READS RETURN ZERO, WRITES ARE DROPPED. Explicitly NOT the
JIT-image-service route.

The defect: lp_lgpu_tex_build_tables refused to publish any
storage slot whose lp_jit_image carried a residency pointer
("sparse storage image not representable", kind=publish), so
every launch touching a sparse storage image declined and ran
natively. The 260-case set is the 2026-12-14 re-census set
(families-current.json key 'sparse_publish'), reconstructed
exactly: image.atomic_operations.{add,sub,min,max,and,or,xor,
exchange,compare_exchange,inc,dec} x {2d,2d_array,3d,cube,
cube_array} x notransfer.sparse_read.sparse_img.{r32f,r32i,
r32ui}_{end_result,intermediate_values} -- 52 per dimension
class, all single-sample. notransfer fills the image with a
shader, so tex.store is exercised as well as iatom and both
load forms. Baseline of record: all 260 Pass WITH publish
declines (3 per case, native fallback).

## The data path (recon, traced end to end)

vkQueueBindSparse -> llvmpipe resource_bind_backing: the
sparse resource's texel allocation is a full-size anonymous
mmap; binding mmaps real memory over a tile's byte range and
sets bits in llvmpipe_resource::residency -- one bit per
4096-byte page of the allocation. lp_jit_image_from_pipe
publishes base (level/layer-adjusted), the level's strides,
and for sparse resources residency = the LIVE pointer to
that bitmap plus base_offset (the view base's byte offset
within the allocation). Both reach lp_lgpu_tex_build_tables
in the launch's constant buffer; the residency premise of
the ruled design holds.

The tile model is llvmpipe's own (llvmpipe_get_texel_offset,
mirrored by gallivm's lp_build_tiled_sample_offset): 64 KiB
tiles; tile dims in blocks from util_format_get_tilesize;
offset = tile_index * 65536 + within-tile * blocksize +
layer * img_stride[level] (z tiles only for 3D resources;
otherwise z is the layer). Layout rounds level dims up to
tile multiples, so a level's per-layer tile space is exactly
img_stride. Residency of a texel is the bitmap page bit of
(base_offset + offset) -- gallivm's lp_build_gather_resident
test; page and tile tests coincide because binds are
tile-granular. dEQP's SparseImage binds every block, so the
260 exercise publish + tile addressing on fully-bound
images; partial binding is exercised by the directed test.

## Changes

mesa-lgpu (tex service only; no translator change -- the
programs already translated; the decline was publish-only):
- lp_lgpu_tex.h: the tex context gains, beside
  img_entry_samples[]: img_entry_sparse_residency[] (the
  resource's live bitmap pointer; NULL = dense entry -- the
  one residency source for every path), img_entry_sparse_
  base_page[] (base_offset / page size), img_entry_sparse_
  tile[][3] (tile dims in texels), img_entry_sparse_3d[].
  The 32-byte descriptor carries none of this.
- lp_lgpu_tex.c table build, storage branch: the refusal is
  replaced by publication. The descriptor publishes exactly
  as for a dense entry (img_stride is the tile layer
  stride); the region extent floor covers the view's whole
  tile space. The synthesized fetch dyn becomes a TILED
  texture in the texture branch's own convention for sparse
  textures: base = resource base (ji->base - base_offset),
  mip_offsets[0] = base_offset, img_stride[0] = ji->img_
  stride, residency pointer in the union slot over the
  stride arrays.
- tex.store / tex.iatom: a shared helper (lp_lgpu_sparse_
  texel) resolves a sparse entry's texel to (offset,
  resident) through the tile model. Unbound: the store
  skips the lane; the atomic drops the RMW and reads back
  0 (the existing out-of-range outcome). Bound: texel at
  descriptor base + offset. Dense entries unchanged.
- Fetch path (tex.load / stex.load on a sparse storage
  entry): the group takes LP_SAMPLER_RESIDENCY -- the
  gallivm gather reads the same bitmap through the dyn --
  and the writeback zeroes texel rows for non-resident
  lanes (reads return zero). stex still writes the
  residency code at slot 4. Sampled sparse textures keep
  the stex landing's behavior (raw texel + code); the
  zeroing is scoped to sparse STORAGE entries.

lgpu (block side, carriage only):
- blocks/common/lgpu_m2.h: pin the sparse side carriage
  beside the sample-stride note -- one lgpu_sparse_side
  record per image entry (tile dims in texels, base page,
  GPU offset + word count of the residency bitmap, is_3d;
  all zero = dense entry), located in GPU space immediately
  after the sample-stride side table. The S6 descriptor
  bytes are untouched and no tiling code is assigned.
- blocks/host/lgpu_mem2.c / lgpu_mem4.c: stage the array
  (all zeros -- block scenes have no sparse images) and
  place it in GPU space after the sample-stride array.
- Block TEX does NOT consume it: its storage arms gate on
  tiling == 0 (iatom ~line 229, load/store ~line 273 of
  blocks/tex/lgpu_tex.c) and fault any non-linear entry, as
  every out-of-subset form faults; no block producer can
  create a sparse entry. Carried for shape parity with the
  sim's published table (the MS-stride precedent), stated
  plainly.

riscv-isa-sim: no change. Spike has no publish/table-build
surface and no sparse model; storage atomics on sparse
images are a sim/CTS surface, not a Spike directed-suite
surface.

## Directed verification

gates-sparse/directed/sparse_check.c + sparse_ops.comp
(kept in the working dir): a 256x256 r32ui sparse storage
image (128x128-texel tiles, 2x2 grid, mip tail 0) bound in
a checkerboard. Sim arm: PHASE A PASS -- bound tiles read
val+1 after store + atomicAdd, unbound tiles read 0;
PHASE B PASS -- after binding the remaining tiles, the
previously unbound tiles still read 0 (their stores and
atomics were dropped) and the originally bound tiles are
uncorrupted; PHASE C PASS -- fully bound behaves as a dense
image; DENSE CONTROL PASS. Native arm control: PHASE C and
DENSE CONTROL PASS; PHASE A differs exactly in the unbound
tiles (32,768 texels) -- native llvmpipe lands writes to
unbound tiles in its anonymous backing. The model's drop
semantics are the ruling's, deliberately not llvmpipe's.

## Gates (final build)

- The 260: 260/260 Pass, 0 declines, 780 shaders translated
  and executed on the sim (baseline: 260 Pass with publish
  declines). Executed DIVERGED 0.
- Regress 6,407: identical to both MS-stride regress runs
  (verdicts, decline counts, decline kinds) -- 0 diffs.
- Declining set (146,027): declines 17,873 events / 15,177
  cases -> 16,048 events / 14,393 cases. No case gained a
  decline. All 784 shedding cases are sparse-storage cases:
  the 260 in-set (780 events), 520 further atomic_operations
  sparse_read variants outside the notransfer firm set, and
  4 pipeline.monolithic.image_2d_view_3d_image.*_sparse
  cases -- every shed decline is the retired publish
  refusal. LGPU_ACCT clean throughout.
- The declining differential's only verdict changes are
  two Pass->Fail flips (pipeline.monolithic.multisample.
  std_sample_locations.verify_interpolation / verify_
  location, samples_1_invariable; both declined=0,
  translated=1, no sparse involvement). Isolated re-runs:
  verify_location passes 3/3; verify_interpolation fails
  3/3 -- and fails identically on the PRE-CHANGE build
  (snapshot files rebuilt and re-run), so the failure
  pre-exists this landing and its declining2 Pass was the
  lucky draw. Recorded as an instability-class flip, not a
  divergence of this change.
- Six demo gates byte-exact: triangle c04b34ff, texquad
  0904bd97, Mandelbulb 800x600 e05bda4d, SAXPY 9b86fc53,
  reduce 62778836, rtquery dd9cc4b6.
- Block chain run_m5.sh from cold, SOLO: ALL M5 GATE RUNS
  PASSED (M0-M5). (First attempt hit the known stale
  /Local/chenpeng/m4-runs FileExistsError; the stale dir
  was moved aside and the cold re-run is the verdict.)

## Judgment calls

1. Sparse + multisample storage keeps the publish refusal
   (the debug line now names the shape). Sparse MS storage
   has no population in the 260 (all single-sample; no
   'samples' names in the set) and the MS dyn encoding
   (last_level = num_samples) conflicts with the tiled dyn
   synthesis.
2. Zero-on-unbound is applied in the interpreter writeback
   for sparse storage entries only; sampled sparse textures
   keep the stex landing's raw-texel + residency-code
   behavior. One residency source (the live llvmpipe
   bitmap) feeds the manual paths, the gallivm gather, and
   the writeback decision.
3. Sparse views with first_layer != 0 inherit llvmpipe's
   own construction (view-relative tile addressing from
   the adjusted base, as lp_jit_image_from_pipe +
   lp_build_img_op_soa do) -- the reference arm shares it,
   so the differential bar is unaffected. In the 260 the
   views cover whole images (3D views are full-volume),
   where the construction is exact.
4. The block-side carriage assigns no S6 tiling code for
   sparse: the descriptor stays frozen and no block
   producer can create a sparse entry; the side record is
   published so the block table keeps the sim's shape.

Decline baseline of record (local instrument) after this
landing: 16,048 events / 14,393 cases.

Commits (local, unpushed): mesa-lgpu (lp_lgpu_tex.c/.h),
lgpu (blocks/common/lgpu_m2.h, blocks/host/lgpu_mem2.c,
blocks/host/lgpu_mem4.c, this record). Working state:
gates-sparse/RESUME.md.
