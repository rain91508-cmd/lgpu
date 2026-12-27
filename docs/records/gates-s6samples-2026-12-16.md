---
kind: landing
date: 2026-12-16
topic: gates-s6samples
queue-id: none
blocks: []
supersedes: []
---

# Gates item 7 - section-6 samples side table - LANDED 2026-12-16

Ruling: grill item 11, option A (ruled 2026-12-14). The block side
gains a samples side table mirroring the sim's img_entry_samples[];
the section-6 descriptor stays frozen at 32 B. Side carriage is the
standing pattern for post-freeze image metadata (item 2's
sample-stride table, item 3's lgpu_sparse_side).

## What the item retires

SPR Landing 3's grill item 4 (its judgment call 7) put a sample
count in Spike as the model invariant 1 because the pinned
descriptor byte format has no samples field, and closed with:
"Block-side samples carriage is a separate later pose." On the
block side the gap showed as a fault: block TEX's dquery arm
answered size and levels but faulted the samples form (funct3 2),
and the block checker reference (tex_refd.c) both faulted it the
same way and hardcoded nr_samples = 1 when building the
sampling-service resource -- the precedent the Landing 3 record
cited for the invariant. This item is that later pose: the count
now rides a published per-entry side table, block TEX answers
dquery.samples from it, and the checker takes every
sample-count-shaped expectation from the same published values.
Spike is untouched; its invariant-1 fill is Spike-side carriage
under its own pinned format and was not part of this ruling.

## Design

Position convention (pinned as prose in blocks/common/lgpu_m2.h,
beside the two earlier side tables): one uint32_t per image entry
in GPU space immediately after the sparse side table, at
img_table_off + img_table_bytes + n_entries * 4 + n_entries *
sizeof(struct lgpu_sparse_side). The stored value is the entry's
sample count itself (1 = single-sample), mirroring the sim's
img_entry_samples[], whose dquery.samples answer is the array
value verbatim (mesa lp_lgpu_tex.c). The 32-byte lgpu_img_desc is
untouched; its _Static_assert still holds.

Publication sites -- every site that constructs section-6 image
entries for block execution (repo-wide enumeration):
- blocks/host/lgpu_mem2.c and blocks/host/lgpu_mem4.c
  (stage_graphics): the builders stage the samples table after
  the sparse table and place() it at the pinned GPU offset,
  beside the descriptor table, exactly as they already did for
  the stride and sparse tables. The value is 1 for every entry,
  sourced from the same scene fact the stride table's 0 rests
  on: the block scene model (lgpu_scene2) describes a
  single-sample texture -- there is no multisample image in the
  model to publish a larger count from.
- blocks/checker/tex_block_diff.py: the checker fixture builds
  its GPU image directly; it now publishes the directed mixed
  table below.
lgpu_mem3.c publishes no image entries (img_table_bytes = 0);
there is nothing to publish there. lgpu_sh.c only forwards
handles; the TEX request record already carries img_table_off
and img_table_bytes, which is all a consumer needs to locate the
table.

Consumers:
- blocks/tex/lgpu_tex.c: the dquery arm gains a SAMPLES branch
  that bus-reads the addressed entry's count from the side table
  into size_result[l], beside the existing size/levels branches.
- blocks/checker/tex_refd.c: the mirrored dquery arm answers
  SAMPLES from the same table (entry_samples helper), and the
  sampling-service resource's nr_samples now comes from the
  addressed entry's published value instead of the hardcoded 1.

## Directed coverage

tex_block_diff.py publishes ENTRY_SAMPLES = [1, 2, 4, 8, 1, ...]
over the 9-entry table and adds five dquery.samples cases: one
per entry for entries 0..3 (handles 0/32/64/96) and a mixed-lane
case whose 32 lanes address entries (lane % 4) -- an entry
mix-up in either consumer cannot pass silently. Each case is
gated twice: bit-exact block-vs-reference over the whole
response record (the harness's standing gate), and a driver-side
assertion of status 0 plus the exact per-lane values this driver
published, so a position-convention misread shared by block and
reference would still fail. Standalone checker run: all five
samples expectations OK, 45/45 cases bit-exact, all negatives
fault, CHECKER PASS.

## CTS-decline impact

None. The sim tree (mesa-lgpu) is untouched by this item --
`git status` clean at 8784d1a throughout -- so no CTS case's
translation or execution changed, and the decline baseline of
record stands at 263,528 events / 20,386 cases (non-variant
15,154 / 14,512). The regress and demo-gate runs below are the
sim-untouched guard, not a re-measurement.

## Verification

- Block chain: run_m5.sh SOLO from cold (stale m4-runs /
  m5-runs moved aside), ALL M2/M3/M4/M5 GATE RUNS PASSED on the
  first attempt. The in-chain M2 TEX checker run shows all five
  samples expectations OK, 45/45 cases bit-exact, CHECKER PASS.
- Standalone TEX checker (same build, before the chain):
  dquery.samples E0..E3 return exactly the published 1/2/4/8,
  the mixed-lane case routes per entry, 45/45 bit-exact vs the
  sim service, every negative faults, tex.load positive OK.
- Regress (sim arm, the 6,407-case set): 6,407/6,407 Pass, 0
  verdict diffs against the item 6 landing regress, LGPU_ACCT
  unattributed 0 -- the sim-untouched guard holds.
- Six demo gates byte-exact: triangle c04b34ff919861e468cd9fe3f76f9df9,
  texquad 0904bd97202d8cf4efd65d78a6eb52ac, Mandelbulb 800x600
  e05bda4d9a7a777bad0faebfe7f19f98, SAXPY
  9b86fc537969567a8d61a55fa7b00633, reduce
  62778836f7f40cf0cc601b0327130c1c, rtquery
  dd9cc4b60f89f4252fea3680d620ca70.
- lgpu_enc.h md5 e268047bf2831059d680f4f702d66b50 in all three
  copies, unchanged; mesa-lgpu (8784d1a) and riscv-isa-sim
  (6812514) trees untouched and clean throughout.

## Commits (local only, NO pushes)

- lgpu -- this record + the six files (blocks/common/lgpu_m2.h,
  blocks/host/lgpu_mem2.c, blocks/host/lgpu_mem4.c,
  blocks/tex/lgpu_tex.c, blocks/checker/tex_refd.c,
  blocks/checker/tex_block_diff.py).
