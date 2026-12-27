---
kind: landing
date: 2026-12-07
topic: sparse-residency
queue-id: none
blocks: []
supersedes: []
---

# Sparse residency (stex group) -- 2026-12-07

Standing state entering the landing: fork `220e343`, lgpu `8c84810`,
spike `ef4ab22`, DIVERGED 0, declines ~37,352 cases (census-model
estimate from the successor-gates batch).

Rulings (user): (a) the residency code returns at f[base+4], written
after the op consumes its inputs, scoped to the operations that need
it (the sparse forms only; plain tex ops untouched). When the
aux-flag encoding proved to have no room for sparse gather (both aux
bits are its component selector), the user ruled the encoding form:
(a) a sibling group tag for ALL sparse tex forms -- fresh funct3
space mirroring tex, residency at f[base+4] group-wide.

## Encoding as landed

- Pin: stex group on custom-1, funct7 = (aux<<5)|0x05; funct3 0-5
  mirror tex (sample, sample_lod, sample_bias, gather, fetch, load);
  store and size have no sparse forms. Gather keeps its component
  selector as plain aux -- sparseness is carried by the tag. Every
  stex form writes the per-lane residency code to f[base+4] after
  input consumption; for plain tex ops f[base+4] remains a pure
  input slot. `lgpu_enc.h` regenerated, byte-identical in all three
  copies (md5 f32e938d...).
- S6 record contract: `lgpu_tex_resp` claims `residency[32]` from
  its reserved words (blocks/common/lgpu_m2.h); the record stays
  1,024 B.
- Translator (fork): the sparse tex intrinsics emit stex.*;
  `bindless_image_sparse_load` emits stex.load; the NIR sparse def's
  residency component materializes from f[base+4].
- Service / interpreter: the tex wrapper returns the residency as
  row 4 of the sample output (i32 0/1 per lane); the interpreter's
  stex decode installs it at f[base+4] (both interp copies; block
  SH does the same from the S6 response field).

## The stex.load crash and its fix

First verification: the 915-case sparse-tex set passed 915/915, but
the 780-case sparse-load run crashed every translated case (168
crashes recorded before the run was abandoned, all
`image.atomic_operations.*.sparse_read.normal_img.*`; the 82 passes
were the publish-refusal declines running natively).

Root cause, verified by reproduction (single case, fault captured):
SIGSEGV at address 0x100 inside the JIT-compiled fetch function.
`lp_lgpu_tex_op` set LP_SAMPLER_RESIDENCY in the sample key for
every stex op unconditionally, and gallivm's residency gather
(`lp_build_gather_resident`) dereferences the dynamic state's
residency bitmap pointer with no validity check. In
`lp_jit_texture` the residency field is a UNION over the row/img
stride arrays: it holds a pointer only when the resource is sparse.
A sparse load on a NORMAL image publishes a synthesized dyn state
whose union holds row_stride[0] -- 0x100 for a 64-wide r32ui face --
and the gather dereferenced 0x100 as an address. Sparse-resource
images either publish a real bitmap (the tex set) or are refused at
publish (sparse storage images), which is why exactly the
normal_img family crashed.

A first fix attempt keyed the decision on `dyn.residency != NULL`;
the same repro showed the field reading 0x100 -- the union makes a
NULL test meaningless. The landed fix (fork `lp_lgpu_tex.c` only;
no interpreter change, no encoding change) decides the residency
key per group on the entry's static state,
`funcs->state.static_state.tiled` -- the same predicate gallivm's
own image path tests before gathering (tiled <=>
PIPE_RESOURCE_FLAG_SPARSE). Groups on non-sparse entries are
fetched without LP_SAMPLER_RESIDENCY and the wrapper writes the
resident constant (i32 1) at f[base+4] in the writeback -- the
native convention (lp_texture_handle.c substitutes all-resident
when no residency value is produced). Sparse entries keep the
bitmap gather.

## Measured results (final build, fork 6190cb2)

- Sparse tex set (915): 915 Pass. 779 fully retired; 136 still
  declined (xlate), every one a *clamp* case -- the
  `nir_tex_src_min_lod` successor named in the successor-gates
  record, unchanged by this landing.
- Sparse load set (780): 780 Pass, 0 crashes. 520 cases translate
  and pass (the previously crashing family included); the 260
  sparse-storage publish-refusal cases still decline (kind=publish)
  and pass natively -- the declined set is exactly the parked
  publish set, case for case.
- Regression sample: 6,407 Pass, 0 declined. Five demo gates
  byte-exact in both modes (triangle c04b34ff..., texquad
  0904bd97..., fractal e05bda4d..., saxpy 9b86fc53..., reduce
  62778836...). Block chain `run_m5.sh` green from cold state
  (see the tex_refd note below; the stale m4-runs directory was
  moved aside per the standing wart).
- DIVERGED stays 0. Fully retired by this landing: 779 + 520 =
  1,299 cases. Running decline total: ~37,352 - 1,299 = ~36,053
  (estimate arithmetic over measured retirements; the next CI
  recount replaces it with a measured baseline).

## Block-model boundary

The block TEX produces no residency values: block SH's stex
dispatch installs residency 0 from the S6 response field. The field
is claimed and plumbed end to end (pin, S6 record, SH, both
interpreters) but never populated block-side; block-side sparse
execution remains out of coverage, as diagnosed before the landing.
No block test exercises stex today.

## tex_refd caller fix (pre-existing, exposed here)

`blocks/checker/tex_refd.c` called `lp_lgpu_sample_fn` with 4
arguments; the typedef has taken 6 (offsets, ms_index) since the
fork's tex_offset unit (1ea1c9e). The stale call survived because
the blocks Makefile rule for `bin/lgpu_tex_refd` does not depend on
the fork header; this landing's lgpu_m2.h change forced the rebuild
that exposed it. Fixed to the 6-argument form with NULL
offsets/ms_index (both are read only under sample keys this daemon
never sets). The block chain is green with the fix.

## Spike -- DEVIATION, open for ruling

The brief asked for a decode/disasm extension for the sparse
sample/sample.lod forms (inside Spike's modeled tex scope), by
analogy with its tex handling. The code as written instead
reserves the WHOLE stex group in Spike: a `do_stex` handler traps
illegal-instruction for every stex funct3, with disasm names
registered for all six forms -- the iatom precedent, not the tex
precedent. Verified on the rebuilt extlib: stex.sample, stex.load
and stex.gather encodings disassemble to their names in the
execution log and trap (exit 238) via directed tests
(xlgpu/stex_illegal.c, cases 1-3). This record does not settle the
scope question: whether Spike should MODEL stex.sample/sample.lod
(it would need a residency source; its descriptor model carries no
residency bitmap) or keep the whole group reserved is an open item
for the user's ruling.

Commits (all local, no pushes, no CI): lgpu f4e9e46 (pin, spec,
docs, blocks) + this record; fork 6190cb2; spike 8a35e60.

## Addendum (2026-12-07): Spike stex scope -- RULED and landed

The open item above is settled. The user ruled that Spike be
updated and asked whether the group could be un-reserved; it
could, and is. Spike 2b7697a replaces the group-wide trap with
per-form dispatch mirroring Spike's tex scope exactly:

- stex.sample and stex.sample.lod EXECUTE in Spike, through the
  same sampling path as tex.sample / tex.sample.lod (the only
  tex forms Spike executes), plus the residency writeback at
  f[base+4] after input consumption -- for sample.lod the write
  overwrites the lod input slot, as in the sim.
- stex.sample.bias, stex.gather, stex.fetch and stex.load trap
  per-form, exactly as their tex counterparts trap in Spike;
  funct3 6/7 remain reserved in the pin and trap likewise. The
  group tag is no longer reserved; disasm names are unchanged.

Residency source: Spike's descriptor model carries no residency
bitmap, so no resource it can describe is sparse and the
writeback is the resident constant 1 -- the same all-resident
convention the sim applies to entries with no bitmap (the native
lp_texture_handle.c substitutes all-resident when no residency
value is produced). BOUNDARY, stated not built: truthful
residency for a genuinely sparse resource in Spike would need a
residency bitmap in its descriptor model; none exists, and none
was invented for this landing.

Verification: the rebuilt extlib passes the new directed tests
(xlgpu/stex_directed.c, replacing stex_illegal.c; run_stex.sh):
cases 1-2 execute and self-check the texel bits and f[base+4]
== 1 (case 1 preloads the slot with garbage, case 2 with the lod
input); cases 3-5 (gather / load / sample.bias) trap with exit
238. Disasm names verified in the execution log (stex.sample
executes, stex.gather names and traps). The existing suite is
regression-free: differential harness + all 10 directed base-ISA
groups, tex S3 (38/38 + 3/3 illegal), CS harness, SFU S5, and
the setrecon.far harness.

Commits (all local, no pushes, no CI): spike 2b7697a; this
addendum in lgpu.
