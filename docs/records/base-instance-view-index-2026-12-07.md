---
kind: landing
date: 2026-12-07
topic: base-instance-view-index
queue-id: none
blocks: []
supersedes: []
---

# Base instance / view index — the stage-CSR channel — 2026-12-07

Implements the user's 2026-12-07 ruling (a): `load_base_instance`
and `load_view_index` get two stage CSRs beside INSTANCEID, written
by the same shims at the same point, read through the path the
translator already uses for `load_instance_id`. Retires the
`load_base_instance` successor that capped the fallback batch's
instance_id item (14 cases) and the census's `view_index` feature
(411 sole-blocker cases).

## The pin

- INSTANCEID is 0x8D7 in the pin (the ruling's "beside INSTANCEID
  (0x8D8)" named the first free address): the new CSRs are
  **0x8D8 `lgpu.baseinstance`** (VS: first instance of the draw —
  its start-instance parameter) and **0x8D9 `lgpu.viewindex`**
  (VS/FS: multiview view index of the draw). Both sit in the
  graphics CSR block (0x8D0–0x8DF), ahead of the config block at
  0x8E0; both addresses verified free.
- `isa/lgpu_isa.py` (CSR_GRAPHICS), spec section 4 table,
  `tools/gen_enc_h.py`; `lgpu_enc.h` regenerated — all three
  copies byte-identical (md5 66ea3d98e998fbf58f310924365186a1).

## Fork implementation

- **Translator** (`lp_lgpu_nir.c`): `load_base_instance` and
  `load_view_index` lower to CSR reads of the new CSRs, in the
  same form as `load_instance_id` — no new mechanism.
- **VS shim** (`lp_lgpu_vs.c`): the CSR provider block gains
  `base_instance` and `view_index`, seeded at the same point as
  `instance_id` from the draw JIT function's existing
  `start_instance` and `view_id` arguments — both were already
  delivered to the shim and discarded.
- **FS shim** (`lp_lgpu_fs.c`): the CSR provider block gains
  `view_index`, seeded from
  `thread_data->raster_state.view_index`, which the rasterizer
  already publishes per primitive (the same value the native
  path's system_values read). Base instance has no FS meaning and
  is not served there.
- **CS** serves neither (graphics CSRs, as before).

## Block model and Spike

- SH (`blocks/sh/lgpu_sh.c`): the graphics CSR file serves both
  new addresses as 0, exactly as it serves INSTANCEID (the block
  carries no per-draw instance/view state).
- Spike (riscv-isa-sim): the Xlgpu model does service the
  stage-CSR block — as constant lane-0 values (INSTANCEID reads
  0) — so both new CSRs are added in the same form; the extlib
  rebuilds clean.

## Verification (all on whss5, local only)

- **base_instance set** (the 14 instance_id cases): **14 Pass /
  0 Fail, 28 translated, 0 declined** — every case retires in
  full; the successor is gone.
- **view_index set** (415 incidence cases): **415 Pass / 0 Fail**.
  The `load_view_index` decline reason is **0 events** — the
  channel works (the two `view_mask` cases retire in full and
  pass translated, which exercises the FS value end-to-end).
  Fully retired: **2 cases**. The other 413 cases decline on
  successors that first-failure accounting had hidden under
  view_index, measured by a full LGPU_DEBUG re-run (1,813
  events, all FS):
  - 1,229 events: "image op on MS/subpass image outside subset"
    (the input-attachment / multisampled image-op gate);
  - 576 events: "tex handle def used outside tex" (the known
    handle-prepass boundary);
  - 8 events: "tex op outside S3 subset" (the four
    tex_query_size-companion cases land here).
- Demo gates (batch/gates.sh): all five byte-exact in both
  modes (triangle, texquad, fractal scene, saxpy, reduce md5s
  identical native vs sim).
- Regression sample (the 6,407-case list): **6,407 Pass,
  0 declines** — DIVERGED stays 0.
- Block chain: `blocks/harness/run_m5.sh` **FULL PASS**
  (M5-RC=0; all M2–M5 gate runs passed). The first attempt
  aborted on a stale `/Local/chenpeng/m4-runs` tree
  (FileExistsError in the M4 Spike-differential setup) — an
  environment artifact, cleared by moving the stale tree
  aside; the re-run is the verdict of record.
- Declining-case total by census-model arithmetic:
  ~43,926 -> ~43,910 (16 full retirements: 14 base_instance +
  2 view_index; not a fresh universe run).

## Commits (local only, no pushes, no CI)

- lgpu master: pin commit (isa + spec + generator + enc.h
  copies), block commit (SH CSR file), this record.
- mesa-lgpu lgpu-sim: translator + VS/FS shims + enc.h copy.
- riscv-isa-sim lgpu-dev: Spike CSR additions.
