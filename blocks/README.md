# blocks/ — LGPU block-validation phase

Every block of the HW diagram as its own C/C++ program, wired
only through the interfaces of `docs/plans/LGPU_Block_Validation_Plan.md`.
Layout:

- `common/` — pinned inter-block formats (spaces, register file,
  CT mailbox, DMA jobs; M1 adds `lgpu_m1.h`: bundles, command
  packets, dispatch rings, arena/tileinfo formats). Headers are
  included by native code and firmware alike.
- `harness/` — the supervisor: launches block processes, creates
  the two space backing stores and the register page, tears the
  system down deterministically. `harness/run_m0.sh` runs the M0
  gate; `harness/run_m1.sh` runs the M1 gate.
- `dma/` — the Copy Engine block: the only process mapping both
  spaces; every cross-space byte moves inside one of its jobs and
  lands in its audit log.
- `submission/` — SUBMISSION (host SW): the M0 skeleton plus the
  M1 draw submitter.
- `host/` — the rest of the host SW stack as native processes:
  FE/REC, COMP, MEM, WSI.
- `geom/`, `rast/`, `be/`, `sh/` — the M1 hardware blocks
  (Geometry FE; Binning + Rasterizer; Render Backends; the SH
  warp-interpreter block), each its own process on the pinned
  formats. `geom/` also carries TG, the dedicated scalar
  tessellation generator (ADR-0016, `lgpu_tg.c` + the shared
  `lgpu_tg_core.h`).
- `firmware/` — the EXEC firmware (RISC-V, runs on the `lgpu-dev`
  Spike) and its HAL.
- `checker/` — the Spike differential-checker harness (plan §3.6);
  M1 adds the directed VS/FS differential (`run_m1_checker.sh`).

Build: `make` at this level. Run the M0 gate: `harness/run_m0.sh`.
Run the M1 gate (triangle through the full block pipeline plus
the Spike checker): `harness/run_m1.sh` — see
`docs/records/Block_M1_report.md`.
