---
kind: landing
date: 2026-12-16
topic: gates-descfmt
queue-id: none
blocks: []
supersedes: []
---

# Gates item 8 - DESC_FMT 64-bit formats - LANDED 2026-12-16

Ruling: grill item 12, option A (ruled 2026-12-14). Add the
64-bit formats the sim actually implements -- enumerated from the
sim's format handling, NOT the whole Vulkan family -- with a
per-format texel size defined once in the ISA; block
load/store/iatom take texel size from that table (previously
hardcoded 4 B); the sampler path is untouched (64-bit formats
are storage/atomic-only).

## Enumeration (from the sim's format handling)

The sim's storage-image boundary: llvmpipe grants
PIPE_BIND_SHADER_IMAGE only for formats passing BOTH
lp_storage_render_image_format_supported and
lp_storage_image_format_supported (lp_screen.c:673-680);
lvp_formats.c:174 turns that into VK STORAGE_IMAGE_BIT. The
explicit list in lp_storage_image_format_supported
(lp_screen.c:577-631) is the sim's storage vocabulary. Its
8-byte-texel members:

  already in DESC_FMT: R32G32_FLOAT (9), R16G16B16A16_FLOAT (7)
  NEW: R32G32_UINT, R32G32_SINT, R64_UINT, R64_SINT,
       R16G16B16A16_UINT, R16G16B16A16_SINT,
       R16G16B16A16_UNORM, R16G16B16A16_SNORM

Atomic corroboration: lvp_formats.c:179-186 advertises
STORAGE_IMAGE_ATOMIC for exactly {R32_UINT, R32_SINT, R64_UINT,
R64_SINT, R32_FLOAT}; lvp_device.c:837 sets
shaderImageInt64Atomics=true. The fork's storage services
already execute these formats generically (lp_lgpu_tex.c:
util_format_get_blocksize addressing; the iatom RMW takes its
width from channel[0].size 32|64, including the 64-bit pair
form).

New DESC_FMT codes: 13 R32G32_UINT, 14 R32G32_SINT,
15 R64_UINT, 16 R64_SINT, 17 R16G16B16A16_UINT,
18 R16G16B16A16_SINT, 19 R16G16B16A16_UNORM,
20 R16G16B16A16_SNORM.

Excluded 64-bit Vulkan formats (8 B texel; the sim does NOT
implement them for storage -- the boundary was drawn from the
code, not the spec family):

  - R64_SFLOAT (PIPE_FORMAT_R64_FLOAT): absent from
    lp_storage_image_format_supported.
  - R16G16B16A16_USCALED / SSCALED: absent from the list, and
    scaled formats are rejected for non-vertex binds
    (llvmpipe_is_format_supported, lp_screen.c).
  - R32G32_UNORM/SNORM/USCALED/SSCALED/FIXED pipe formats have
    no VkFormat at all (not DESC_FMT material).

The 16 B members of the storage list (R32G32B32A32_*,
R64G64_*) are outside this item (64-bit formats only); DESC_FMT
10 already carries the one 16 B entry.

## ISA change

isa/lgpu_isa.py: DESC_FMT constants 13-20 added, plus
DESC_FMT_TEXEL_BYTES -- a per-format texel-size column for the
whole table (codes 0..20, assert-verified contiguous), the
single source the ruling requires. Sizes: fmt 5 = 1 B,
6 = 2 B, 7 and 9 = 8 B, 10 = 16 B, 12 = 4 B, all new
codes = 8 B. gen_enc_h.py emits only descriptor sizes from the
ISA, not format codes, so lgpu_enc.h does not regenerate:
verified by regen-diff (generator output byte-identical), and
the md5 stands at e268047bf2831059d680f4f702d66b50 in all
three copies (lgpu tools/, lgpu blocks/sh/, fork llvmpipe/).

## Block side

- blocks/common/lgpu_m2.h: lgpu_desc_fmt_texel_bytes() mirrors
  the ISA table (the header cites the ISA as the single
  source); the section-6 descriptor stays frozen at 32 B.
- blocks/tex/lgpu_tex.c, load/store: fmt 1 keeps its
  conversion path unchanged; the raw-move formats {9, 13, 14,
  15, 16} are added -- for these the sim's pack/unpack is a
  verbatim word move (32-bit channels) or the direct pair
  write (64-bit channel), so the raw 8 B move is
  sim-identical. Addressing is x * texel_bytes(fmt) from the
  table for every accepted format. A raw load returns the
  texel words at rgba[0..1] with rgba[2..3] = 0; a raw store
  takes data words 0/1 (record coords[2]/coords[3]).
- blocks/tex/lgpu_tex.c, iatom: acceptance widened from fmt 8
  only to fmt 8 (width 4) + fmt 15/16 R64_UINT/SINT (width
  8), the width taken from the table. The operand pair is the
  record's lod (low) + level (high) slots -- the pinned record
  already carries both, and compare-exchange has no accepted
  block form, so nothing is displaced. The old value returns
  as the rgba[0..1] pair.
- blocks/sh/lgpu_sh.c: sh3_texent computes a per-lane iatom64
  mask at marshal time from the lane's descriptor (fmt 15/16);
  the install writes rp->rgba[l][1] into destination bank
  slot 1 for masked lanes only.
- blocks/common/lgpu_m3.h: documentation updated for both
  widenings.

## Judgment calls (recorded at landing)

1. The R16G16B16A16 family (7, 17-20) enters DESC_FMT but is
   NOT block load/store-accepted. The sim's semantics for it
   is per-channel conversion (f16<->f32, unorm16/snorm16,
   channel unpack), not a texel move, so a raw move would
   silently diverge; it stays faulted in the block direct
   path, exactly as fmt 7 does today. format_known in
   lgpu_tex.c stays 1..12 -- the sampler path is literally
   untouched.
2. R32G32_* iatom is NOT widened. The block iatom arm's
   acceptance is the scalar formats (32-bit fmt 8, now 64-bit
   fmt 15/16); that the sim admits a 32-bit channel-0 form
   there is a separate widening, not this item.

## Sim side / CTS-decline impact

None. Census first: the DESC_FMT byte is written at five
publication sites in lp_lgpu_tex.c (1911/2070/2098/2169/2210)
and read nowhere in the fork; the translator's only format
gates consult the pipe format via nir_intrinsic_format
(lp_lgpu_nir.c:3604-3608 store, 3729-3733 atomic) and already
admit channel-64 formats; the decline ledger has no format
kind (kinds are variant_* + xlate only). A byte that is never
read cannot cause a decline, so the sim needs no mapping
change for cases to translate. mesa-lgpu stays untouched --
git status clean at 8784d1a throughout -- so no differential
is owed and the decline baseline of record stands at 263,528
events / 20,386 cases (non-variant 15,154 / 14,512). The
regress and demo-gate runs below are the sim-untouched guard,
not a re-measurement.

## Directed coverage

blocks/checker/tex_block_diff.py gains a storage section
(TEX-level direct requests; the reference driver faults
LOAD/STORE by design, so expectations are computed by the
driver from the pattern it published). A second descriptor
table carries one 4x2 entry per format in {9, 13, 14, 15, 16,
17, 7, 8}; every texel has distinct low/high halves and
adjacent texels differ in both halves, so a 4 B texel
assumption -- in addressing or in the move -- cannot pass
silently. 43 checks:

- Per raw format {9, 13, 14, 15, 16}: load at (3,1) and (0,0)
  returning the full texel pair with rgba[2..3] = 0; store at
  (1,0) with poison in data words 2/3 (neither is written),
  verified by memory readback of the stored texel and both
  neighbours, plus a load-back; out-of-range store dropped
  with the image byte-identical; out-of-range load returns
  zeros.
- iatom (single active lane -- the RMW is per-lane in the
  record model): ADD on fmt 15 with a cross-half carry
  (0x2_FFFFFFFF + 2), XCHG on fmt 15, signed MIN on fmt 16
  (keep and take), SUB on fmt 15 borrowing across the halves
  (5 - 7), each with the old-value pair checked; a width-4
  ADD control on fmt 8 proving the existing form intact; an
  out-of-range iatom dropped with memory unchanged.
- Negatives, all FAULT: iatom on fmt 9, fmt 13 and fmt 17;
  load/store on fmt 17; store on fmt 7; load on fmt 8.

The coverage caught one real defect in the new code before
landing: tex_exec_iatom built its 64-bit operand by memcpy of
the low word into an uninitialized uint64_t, leaving the high
word as stack residue under the OR of the level slot. Found
from the bus log (LGPU_DEBUG=BUS) after the first directed
run failed the four non-idempotent iatom cases; fixed by
zero-initializing the operand. The width-4 path was immune
(the bus truncates) and both sim copies build the operand by
full assignment (immune). Final standalone run: 45/45
pre-existing cases bit-exact vs the sim service, all 43 item-8
checks OK, CHECKER PASS.

## Verification

- Block chain: run_m5.sh SOLO from cold (make clean, stale
  m4-runs / m5-runs moved aside): M5RC=0, ALL M2 / M3 / M4 /
  M5 GATE RUNS PASSED, first attempt. The in-chain M2 TEX
  checker run shows 45/45 bit-exact, all item-8 checks OK,
  CHECKER PASS.
- Regress (sim arm, the 6,407-case set): 6,407/6,407 Pass, 0
  verdict diffs against the item 6 landing regress, LGPU_ACCT
  unattributed 0 (declined 0, translated 0) -- the
  sim-untouched guard holds.
- Six demo gates byte-exact: triangle
  c04b34ff919861e468cd9fe3f76f9df9, texquad
  0904bd97202d8cf4efd65d78a6eb52ac, Mandelbulb 800x600
  e05bda4d9a7a777bad0faebfe7f19f98, SAXPY
  9b86fc537969567a8d61a55fa7b00633, reduce
  62778836f7f40cf0cc601b0327130c1c, rtquery
  dd9cc4b60f89f4252fea3680d620ca70.
- lgpu_enc.h md5 e268047bf2831059d680f4f702d66b50 in all
  three copies, unchanged (regen-diff byte-identical);
  mesa-lgpu (8784d1a) and riscv-isa-sim (6812514) trees
  untouched and clean throughout.

## Commits (local only, NO pushes)

- lgpu -- this record + the six files (isa/lgpu_isa.py,
  blocks/common/lgpu_m2.h, blocks/common/lgpu_m3.h,
  blocks/tex/lgpu_tex.c, blocks/sh/lgpu_sh.c,
  blocks/checker/tex_block_diff.py).
