# blocks/ — LGPU block-validation phase

Every block of the HW diagram as its own C/C++ program, wired
only through the interfaces of `docs/LGPU_Block_Validation_Plan.md`.
Layout:

- `common/` — pinned inter-block formats (spaces, register file,
  CT mailbox, DMA jobs). One header, included by native code and
  firmware alike.
- `harness/` — the supervisor: launches block processes, creates
  the two space backing stores and the register page, tears the
  system down deterministically. `harness/run_m0.sh` runs the M0
  gate.
- `dma/` — the Copy Engine block: the only process mapping both
  spaces; every cross-space byte moves inside one of its jobs and
  lands in its audit log.
- `submission/` — SUBMISSION (host SW) skeleton.
- `firmware/` — the EXEC firmware (RISC-V, runs on the `lgpu-dev`
  Spike) and its HAL.
- `checker/` — the Spike differential-checker harness (plan §3.6).

Build: `make` at this level. Run the M0 gate: `harness/run_m0.sh`.
