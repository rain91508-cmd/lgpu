---
kind: landing
date: 2026-12-01
topic: block-m0-report
queue-id: none
blocks: []
supersedes: []
---

# Block Validation — M0 Report: Infrastructure + Heartbeat

Status: **gate PASS** (3/3 runs, `blocks/harness/run_m0.sh`).
Plan: `docs/LGPU_Block_Validation_Plan.md` §3, §5, §6-M0.

## What was built

All code under `blocks/` in this repo; the Spike platform changes
are in the `riscv-isa-sim` fork, branch `lgpu-dev` (commit listed
at the end).

- **Process harness + transport** (`blocks/harness/harness.py`):
  a supervisor that creates the two space backing stores and the
  register page, launches the block processes, wires them by file
  mapping, and tears the system down deterministically. Transport
  rule implemented as specified: same-space messages are
  descriptors in the owning space + a doorbell; cross-space
  payloads move only inside Copy Engine jobs. Model replication
  counts fixed here as harness configuration (plan §8):
  `NUM_SLICES=5`, `CORES_PER_SLICE=4` (no slice/core processes
  exist at M0; gates are count-insensitive).
- **The two memory spaces** (`blocks/common/lgpu_block.h`):
  host space 16 MiB, GPU space 64 MiB, one backing file each.
  Per-process maps are exactly per G1: host processes → host
  space; GPU blocks → GPU space; Copy Engine → both; firmware
  Spike → GPU space + register page. The SUBMISSION skeleton
  self-audits at runtime (`/proc/self/maps` must not contain the
  GPU space) — printed in every gate run.
- **Register file** (pinned, `lgpu_block.h`): one 4 KiB page,
  internal to the controller, MMIO to the host. Boot/config
  (`BOOT_GO`/`BOOT_ACK`), CT doorbells (H2G/G2H + status),
  interrupt aggregation (`IRQ_PENDING`/`IRQ_MASK`/`IRQ_STATUS`,
  bits: EXEC, DMA, H2G — aggregation maintained by the firmware,
  G4), DMA doorbell/status, per-block doorbell/status pairs for
  16 blocks, firmware heartbeat + state + counters.
- **DMA copy service** (`blocks/dma/lgpu_dma.c`): the Copy Engine
  as its own process, consuming job descriptors from a ring in
  host space. M0 job set: `COPY`, `FILL`, `CT_POST`, `CT_ACK`
  (plan §5: M0 minimal, full set at M4). Every job is appended to
  an audit log with src/dst space+offset, length, requester, and
  result.
- **Spike firmware platform** (`lgpu-dev` fork): platform code
  only, no core changes. A `shared_mem_t` (mmap-backed
  `abstract_mem_t`) makes the GPU backing store the firmware's
  DRAM at 0x80000000 (`--lgpu-gpu-space`); a
  `shared_page_device_t` maps the register page at MMIO
  0x10100000 (`--lgpu-regfile`); `--lgpu-boot-hold` holds the
  machine in `spike_main` until the host writes `BOOT_GO`, after
  which the ELF loads through the normal HTIF path. The plan's
  stated fallback (a bespoke device model) was **not needed** —
  the stock bus accepted both devices as-is.
- **Firmware skeleton + HAL** (`blocks/firmware/`): RISC-V C
  (clang, `rv64imafd_zicsr`, the sim phase's toolchain pattern).
  The HAL (`hal.h`) is the only firmware code touching the
  register page's wait mechanics; this phase's implementation
  polls (G4). The EXEC loop consumes the CT H2G mailbox, runs
  the D1 sequencer over the submission's draws (zero at M0 —
  the loop shape is M1's), writes the completion record in
  memory, posts the CT G2H message, and rings the host doorbell.
- **Host skeleton** (`blocks/submission/lgpu_submit.c`):
  SUBMISSION at heartbeat scope — builds the null submission in
  host space, places it via a `CT_POST` job, rings the H2G
  doorbell, waits for completion via an OS event (eventfd raised
  by a watcher on the shared page flag, G4), reads the
  completion record back via a `COPY` job, acknowledges the G2H
  ring via `CT_ACK`, and verifies magic/status/token/draws.
- **Checker harness** (`blocks/checker/`): the §3.6 differential
  pattern as a reusable wrapper over the sim phase's runner;
  first consumer is M1's gate.

## Formats pinned at M0

All in `blocks/common/lgpu_block.h`, version `0x00010000`:

- **CT mailbox**: header (magic `CTLG`, version, 64 entries ×
  128 B, head/tail) + message {type, seq, payload_off,
  payload_len, flags, fence_off, token, status}; types SUBMIT,
  BOOT_CONFIG, COMPLETION, FENCE. H2G ring at GPU offset
  0x1000000, G2H at 0x1010000.
- **Register file map**: as listed above; offsets in
  `enum lgpu_reg`.
- **DMA job descriptor + completion**: job {op, seq, src/dst
  space+off, len, requester, status, fill_byte, embedded CT
  message for CT_POST}; ring of 64 in host space; completion is
  the job's status field + `DMA_STATUS`/`DMA_SEQ_ACK` registers
  + the audit line.
- **Submission payload / completion record**: 64 B each
  (`SUBM`/`DONE` magics, opcode, draw count, token, seq).

## Gate evidence

Command: `blocks/harness/run_m0.sh` (builds, then 3 gate runs
with distinct tokens). Every run printed, in order:

```
harness: DMA block ready
harness: BOOT_GO written; firmware released via register path
audit: submit process has no GPU-space mapping
boot: firmware BOOT_ACK observed
dma: submission payload crossed host->GPU inside DMA job 1 (CT_POST)
g2h: completion doorbell observed (G2H_DOORBELL=1, IRQ_PENDING=0x7)
verify: completion record OK (status=0 token=<run token> draws=0)
HEARTBEAT PASS
check ok: BOOT_ACK set by firmware
check ok: firmware consumed exactly 1 H2G message
check ok: firmware wrote exactly 1 completion
check ok: H2G ring head==tail==1
check ok: G2H ring head==tail==1 (posted + acked)
check ok: staging payload is the null submission, token echoed
check ok: completion record in GPU space: DONE/OK/token
check ok: audit log holds exactly the 3 expected DMA jobs
check ok: every cross-space movement is a logged DMA job
M0 GATE PASS
```

**DMA audit** (complete log of a run — the whole cross-space
traffic of the system):

```
job seq=1 op=3 requester=1 src_space=0 src_off=0x100000 dst_space=1 dst_off=0x1100000 len=64 result=done
job seq=2 op=1 requester=1 src_space=1 src_off=0x1110000 dst_space=0 dst_off=0x110000 len=64 result=done
job seq=3 op=4 requester=1 src_space=0 src_off=0x0 dst_space=0 dst_off=0x0 len=0 result=done
```

(op 3 = CT_POST, op 1 = COPY, op 4 = CT_ACK. The two cross-space
jobs are the submission payload in and the completion record
out; nothing else crossed.)

**Firmware identity**: `firmware.elf` is an ELF64 RISC-V
executable, entry 0x80000000, executed by the `lgpu-dev` Spike
with the shared-DRAM window (the firmware's heartbeat counter
and BOOT_ACK are written from inside the running ELF).

**Fork regression**: the S2 differential suite on the patched
Spike — extlib harness PASS, all 10 directed base-ISA groups
PASS (`xlgpu/run_differential.sh`, exit 0). The LGPU options are
inert when not passed.

## Realizations and deviations

No ruled decision was changed. Three M0 realizations of the
plan's mechanisms are recorded because later milestones build
on them:

1. **CT enqueue under G1.** On GuC the CT buffer is host-mapped
   (GGTT); here the host may not map GPU space (the M0 audit
   depends on that separation being real), so posting to the
   GPU-DRAM mailbox is itself a Copy Engine job: `CT_POST`
   copies the payload to GPU staging and writes the message
   into the H2G ring (the Copy Engine is the ring head's single
   producer), and `CT_ACK` advances the G2H tail. This is the
   plan §3.1 transport rule applied to the mailbox itself:
   a payload that must change spaces goes through the DMA
   block, full stop — the ring update is part of that payload's
   crossing. All crossed bytes remain inside logged DMA jobs.
2. **Boot hold placement.** The hold lives in `spike_main`
   (platform code): Spike polls `BOOT_GO` on its own mapping of
   the register page before `sim_t::run()`; the ELF then loads
   via HTIF into the shared DRAM window. No sim/core changes.
3. **Host wake mechanics.** SUBMISSION's OS event is an eventfd
   raised by a watcher thread observing the register-page flag
   (plan §8: the wake path is an engineering detail with no
   semantic content). One real bug was caught by the first gate
   run here: the watcher originally snapshotted the doorbell at
   thread start, racing a fast firmware completion; it now
   compares against the pre-submit value.

## What M1 needs to know

- The firmware loop, CT format, and register map are the
  substrate for EXEC's packet decode: M1 messages ride the same
  rings; `BOOT_CONFIG` and `FENCE` types are defined but only
  acked at M0.
- The DMA job set is M0-minimal: buffer↔image jobs with
  pitch/layout conversion land at M4 per plan §5; `FILL` exists
  but is unexercised by the gate.
- The interpreter extraction (plan §8's main scoping unknown)
  starts from `blocks/checker/` for differentials; nothing in
  M0's infrastructure assumes llvmpipe state.
- Run directories live outside the repo
  (`/Local/chenpeng/m0-runs/`); build outputs (`blocks/bin/`,
  `firmware/firmware.elf`) are git-ignored.

## Commits

- lgpu repo: `blocks/` (M0 infrastructure + heartbeat) and this
  report.
- riscv-isa-sim fork, `lgpu-dev`: `riscv/devices.h`,
  `riscv/devices.cc`, `spike_main/spike.cc` — shared-memory DRAM
  window, register-page device, `--lgpu-*` options, boot hold.
  (Not pushed; fork pushes happen from the local VM per the
  standing procedure.)
