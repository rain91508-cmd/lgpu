---
kind: landing
date: 2026-12-07
topic: cs-image-unit
queue-id: none
blocks: []
supersedes: []
---

# CS/image unit — 2026-12-07

Implements the user's 2026-12-07 §9 ruling: the CS param block gains
the FS-identical handle area, and the CS/image feature family
(tex_handle_outside, image_load, image_store, tex_in_cs) lands on top
of it. Image atomics stay out (separate unruled encoding question —
see Residual).

## The §9 amendment (lgpu)

ISA spec §9 amended as ruled: the CS param block is extended from 48
to 84 qwords by appending the FS-identical handle area after the CS
buffer area — IMG/SAMP table base+bytes at qwords 48–51, handles at
52–83. CS SSBO bases (0–31) and const bases (32–47) are unchanged.

- `isa/lgpu_isa.py`: PARAM_CS_IMG_TABLE_BASE_QW=48,
  PARAM_CS_IMG_TABLE_BYTES_QW=49, PARAM_CS_SAMP_TABLE_BASE_QW=50,
  PARAM_CS_SAMP_TABLE_BYTES_QW=51, PARAM_CS_FIRST_HANDLE_QW=52,
  PARAM_CS_QWORDS 48→84, `param_cs_handle_qword()` helper.
- `tools/gen_enc_h.py` emits the five new defines; `lgpu_enc.h`
  regenerated — all three copies (lgpu tools/, lgpu blocks/sh/, fork
  llvmpipe/) byte-identical; the header diff against the pre-unit
  fork is exactly the CS_QWORDS change plus the five defines.
- `isa/LGPU_Shader_ISA_Spec.md` §9 states the amended layout.
- `blocks/sh/lgpu_sh.c`: CS param block is now
  `params[LGPU_PARAM_CS_QWORDS]`; the block model's CS warps issue no
  tex, so the handle area stays zeroed there — the contract follow is
  the size/layout.
- `docs/LGPU_Block_Function_Lists.md` SH item 2 updated.

## Fork implementation (mesa-lgpu, branch lgpu-sim)

- **One builder, both stages**: `lp_lgpu_tex_build_tables()` in
  `lp_lgpu_tex.c` resolves a program's tex slots against one launch's
  resources and publishes the resident tables + handles at
  caller-supplied (stage-dependent) qwords; the FS shim and the CS
  shim both call it, and both install the shared `lp_lgpu_tex_op()`
  callback. No duplicated handle-publishing logic.
- **Translator** (`lp_lgpu_nir.c`): stage-dependent handle base (FS
  keeps qword 4; CS uses 52); texture ops accepted in CS (the S4
  subset gate is gone); the handle-prepass plumbing fix — bindless
  image intrinsics' handle srcs are plumbing, so handle defs feeding
  non-tex instructions translate (retires tex_handle_outside);
  `bindless_image_load` lowers to tex.load (F3_LOAD) through the
  FETCH path; `bindless_image_store` lowers to tex.store with a
  constant-lod handle offset (storage descriptors carry one level).
- **Storage slots**: a tex slot resolved from an image intrinsic is
  marked `is_storage`; the builder publishes one descriptor entry
  from the descriptor's own `lp_jit_image` (dims/strides/base —
  `llvmpipe_create_image_handle` leaves `dynamic_state` zeroed by
  design, so the sampled-texture path's state source does not exist
  for storage images) and synthesizes a single-level dynamic texture
  so tex.load rides the fetch path.
- **Sparse storage images**: llvmpipe lays sparse resources out
  tile-major (64 KiB tiles), which the 32-byte ISA descriptor cannot
  express. The builder refuses such a slot; the CS shim then falls
  back to the native JIT function for that workgroup and the refusal
  is accounted once per program as a decline of kind **publish** (the
  FS shim, which has no native pointer to fall back to, drops the
  tile and accounts the same way). 4 cases take this path; they Pass
  natively and stay in the decline ledger — not retired, not
  diverged.

## Latent fork bug found and fixed: FS SSBO param-block overflow

The first full verification round showed a mass regression
(3,179/6,407 sample cases failing; triangle/texquad gates wrong)
that bisected to the FS shim — and then to a bug that predates this
unit: `lp_lgpu_frag_func` published SSBO bases with
`for (i = 0; i < LP_MAX_TGSI_SHADER_BUFFERS; i++) params[52 + i]`,
i.e. 32 writes into an 80-qword block whose pinned FS SSBO area is
16 bases (qwords 52..67; bindings 0..15). Qwords 80..83 were written
past the array — 32 bytes of stack corruption per fragment call,
masked at the old tip by a stack layout whose victim was never read,
and exposed when this unit's FS refactor changed the frame layout
(the victim became the interpolated-coefficient `coef_dady` array:
dady read as all-zero, flattening interpolation in y). Fixed at the
source: the loop is bounded by the pinned area (16). The 20 MSAA
cases an intermediate round appeared to expose as divergences
(18 fragdepth, 2 fragcoord) were symptoms of this same corruption —
with the fix they all Pass translated; there is no MSAA-model
divergence from this unit.

## Verification (final build, sim arm; census blocked-case sets)

| feature | set | Pass | Fail | retired (declined→0) |
|---|---|---|---|---|
| tex_in_cs | 4,265 | 4,265 | 0 | 236 |
| image_load | 10,600 | 10,600 | 0 | 10,299 |
| image_store | 5,138 | 5,138 | 0 | 4,294 |
| tex_handle_outside | 15,057 | 15,057 | 0 | 4,108 |
| image_atomic | 4,636 | 4,636 | 0 | 0 (residual, below) |

- **Union retirement: 17,043 cases** (union of the five retire lists
  = 37,707 cases; a case is retired iff its final-build run has
  declined == 0; no cross-set disagreements). The unretired remainder
  declines on successor reasons belonging to other census features
  (dominantly ssbo_atomic in CS, shadow/sparse tex, "tex op outside
  S3 subset") — first-failure observability had hidden them behind
  the unit's reasons.
- **New decline total: 61,817 − 17,043 = 44,774 cases** (61,817 =
  census-derived pre-unit remaining universe; same census-model
  caveat as the fallback batch record — measured per-set, not a
  fresh full-universe run).
- Regression sample (6,407 run-15 diverged cases): **6,407 Pass /
  0 Fail, 0 declines. DIVERGED stays 0.**
- Demo gates (triangle, texquad, fractal, saxpy, reduce): byte-exact
  native vs sim, both modes.
- Block chain (`blocks/harness/run_m5.sh`): **FULL PASS** (M4 + M5;
  rtquery pixel-exact, ray checker 14/14).
- ACCT audit: no retirement-by-substitution — every retired case has
  declined == 0 with its shaders translated; the only
  launch-refusals (sparse storage, above) are accounted as publish
  declines and remain in the ledger.

## Residual: image_atomic — 4,636 cases

All 4,636 census image_atomic cases still decline, every one on the
encoding reason ("image atomic outside subset (no tex encoding for
image atomics)"), and all Pass via native fallback. No case retired
from this feature: the tex group has all 8 funct3 values assigned
and aux is 2 bits, so there is no encoding for image atomics within
the pinned ISA. What carries them (a sibling funct5, an aux
extension, or another mechanism) is a separate question that needs
its own ruling. This is the unit's only planned residual.
