---
kind: landing
date: 2026-12-01
topic: block-m4-report
queue-id: none
blocks: []
supersedes: []
---

# Block-validation M4 report — compute path + Copy Engine migration

Phase: LGPU block validation (`docs/LGPU_Block_Validation_Plan.md` §6, M4).
Verdict: **gate PASS on all parts** — SAXPY and the workgroup
reduction run bit-exact through the full block pipeline; the
Copy Engine migration is exercised end-to-end with the firmware
as the ordering authority; the mixed D3 run interleaves
graphics and compute in one submission; the Spike differential
agrees with the block path; the full M3 suite regresses green.
Suite: `blocks/harness/run_m4.sh` (cold state; evidence below
from the suite run at `/Local/chenpeng/m4-runs/suite1` plus the
individual gate runs that preceded it).

## Design as implemented

### Formats (`blocks/common/lgpu_m4.h`, new; M0–M3 headers untouched)

- `LGPU_SUBMIT_OP_DISPATCH = 3`: a submission whose command
  stream is the v2 packet set plus `LGPU_PKT4_DISPATCH = 12`
  (`a` = GPU offset of a CS desc record; fixup object
  `LGPU_OBJ_CSDESC = 5`). cmd_off/cmd_len ride in reserved[0..2]
  as before; **reserved[3] carries the DMA watermark** (below).
- `struct lgpu_cs_desc` (512 B, GPU DRAM, built by MEM4, fetched
  in place by EXEC and SH): bundle4 image offset, grid,
  workgroup size, SLM size, up to 8 SSBO bindings
  {GPU offset, num_elements}, and the push constants **in
  place** — SH points CS param qword 32 at the desc record's
  own push bytes; nothing copies them.
- `struct lgpu_bundle4_hdr` (64 B) + translator words, one
  kernel per 32 KiB slot of the BUNDLE4 region (saxpy slot 0,
  reduce slot 1).
- `struct lgpu_sh4_req` (256 B): the Q4_SH ring entry — one
  workgroup per request {desc offset, wgid, linear id}.
- `struct lgpu_cs_stat` (64 B, GPU DRAM): SH's CS counters
  (wg_done — the firmware's drain counter — warps, bar.wg
  generation releases, slices) and the firmware's watermark
  evidence (watermark, DMA status at consume, DMA status at
  first dispatch, wait polls).
- Host-side records: `lgpu_scene4`/`lgpu_dispatch4` (FE4's
  capture of the Vulkan compute state), `lgpu_alloc4` (MEM4's
  placement + watermark publication).
- The DMA job descriptor does **not** grow: the M4 completion
  of the job set, `LGPU_DMA_COPY_PITCH = 5` (buffer↔image with
  pitch/layout conversion), carries its parameters
  {row_bytes, rows, src_pitch, dst_pitch} in the job's ct_msg
  area, reinterpreted as the extended parameter block for
  non-CT ops — the M3 tex.store marshaling precedent.
  `job.len` = rows × row_bytes for audit accounting.

### Host SW (new processes, M3 discipline: host + regfile maps only, self-audited)

- **FE4/REC4** (`lgpu_fe4`): captures the compute state as
  scene4 (grid 4096×1×1, wg 256×1×1, SLM 0 / 1024 B, bindings,
  push constants — from `tests/workloads/saxpy.comp` /
  `reduce.comp` and the demos' dispatch arguments), emits the
  DISPATCH packet templates, and fills the 4 MiB bulk staging
  area with the workloads' input pattern streams
  (compute_pattern.h streams 1/2 — the app-side fill is FE's
  role in block form; MEM migrates the staging area).
- **COMP4** (`lgpu_comp4`): COMP3's capture discipline verbatim
  — runs each demo under the fork ICD with `LGPU_SIM=1` and a
  caller-provided **fresh** `MESA_SHADER_CACHE_DIR` (refuses to
  run without one), parses the translator's CS dump, requires
  the word count to match the translator's own report, hard
  fails on any decline. SAXPY 46 words, reduction 234 words —
  exactly the S4 counts. (One format note: the CS dump prints
  bare hex words, unlike the VS/FS dumps' `0x` form; the parser
  accepts both.)
- **MEM4** (`lgpu_mem4`): placement + the migration protocol
  (below). `stage mixed` additionally performs MEM2's graphics
  placements verbatim and builds the interleaved stream.
- **SUBMISSION4** (`lgpu_submit4`): the M3 submitter with the
  DISPATCH opcode and the watermark in reserved[3].
- **readback4** (`lgpu_readback4`): WSI's pattern — result
  buffers return through Copy Engine jobs (requester MEM).

### Firmware EXEC (`firmware.c`, M4 section)

`exec_submission4` interprets the v2 packet set plus DISPATCH
in one stream (draws and dispatches interleave at packet
boundaries). A DISPATCH reads its desc record in place and
issues the dispatch's workgroups to SH over Q4_SH in **batches
of 256 workgroups — the D3 quantum** — draining each batch on
`lgpu_cs_stat.wg_done` before issuing the next. Completion
counts draws + dispatches and is verified against the
submission's item count.

**Ordering (the plan's M4 sentence — "migrations ordered by
the firmware" — made concrete).** The bulk buffers start in
host space. SUBMISSION posts first; MEM4's migrations are
posted *after* the submission (the DMA ring stays
single-producer-at-a-time: MEM4's migrate step waits for the
H2G doorbell, which SUBMISSION sets only after its CT_POST job
completes). MEM4 publishes a **DMA watermark** in the
submission: (DMA status at end of staging) + 1 (the CT_POST) +
(the migration jobs to come). EXEC, at the first DISPATCH,
waits until `LGPU_REG_DMA_STATUS` reaches the watermark and
records the observed counts in `lgpu_cs_stat`. The firmware —
not host-side timing — is what orders execution after
migration. One staging region serves both SAXPY inputs:
migrate1 moves stream 1 to CS_IN, FE4 refills the region with
stream 2, migrate2 moves it to CS_Y (host space is 16 MiB; the
economy is deliberate and it is what makes the two-step
migration observable in the audit log).

### SH block (`lgpu_sh.c`, `sh4_service`)

A third service beside the v1 and v2/M3 paths, consuming Q4_SH
one workgroup per request (the workgroup is the unit because
bar.wg's scope is the workgroup). Per workgroup SH builds the
§9 CS param block (SSBO bases at qwords [0,32); qword 32 = the
desc's push bytes in place; qword 33 = a descriptor heap SH
builds in GPU space from the desc's bindings, in the
lp_jit_buffer shape the kernels dereference), zeroes the
workgroup's SLM region (GPU space, read by the interpreter
through the ISA aperture `0xFFFE_0000_0000 + [0, slmsize)`),
installs a CS CSR provider (tid/wgid/wgsize/gridsize/warpid/
stage=2/slmsize, per the S4 launch contract), and runs the
workgroup's warps under the **cooperative generation
scheduler** — the sim CS shim's protocol, verbatim in
structure: a warp runs only when its bar.wg arrival count
equals the current generation; the generation releases when
every live warp has arrived or finished; per-(warp, lane)
stacks. A no-progress pass is a barrier mismatch (bar.wg under
non-uniform control flow) and a warp fault is a hard error —
both stop the block loudly rather than abandon the workgroup.
Workgroup→core placement is harness configuration, as
replication was at M0: the harness wires one SH block (one
Xe-core equivalent); EXEC issues workgroups in linear order in
D3 batches. tex sends in CS warps fault (no TEX in the CS path
at M4; the translator's exercised CS set issues none).

### Copy Engine (`lgpu_dma.c`)

`LGPU_DMA_COPY_PITCH` completes the pinned job set (plan §5:
buffer↔buffer, buffer↔image with pitch/layout conversion,
fills, CT post/ack). Exercised by a directed checker against
the real DMA binary (below).

## Gate evidence

### (a) SAXPY — PASS
Block output md5 `9b86fc537969567a8d61a55fa7b00633` = S4
golden; **exact 1,048,576/1,048,576, max ULP 0**.
cs_stat: wg_done=4096, warps=32,768, slices=32,768.
Audit (9 jobs): CT_POST at index 3; migrations at [4, 5]
(requester MEM, host→GPU, 4 MiB each, to CS_IN and CS_Y);
watermark evidence: firmware consumed at DMA status **4** <
watermark **6** ≤ first dispatch at **6** (wait polls 88,430).

### (b) Workgroup reduction — PASS
Block output md5 `62778836f7f40cf0cc601b0327130c1c` = S4
golden; **exact 4096/4096**. cs_stat: wg_done=4096,
warps=32,768, **bar.wg generation releases = 36,864** (9 per
workgroup × 4096 — one standalone barrier + 8 in the stride
loop, as the .comp source reads), slices=327,680 (10 per warp:
9 barrier suspensions + the final run). Audit (8 jobs): one
migration (the input; OUT is GPU-resident), watermark
consume 4 < 5 ≤ dispatch 5.

### (c) DMA audit — PASS (checked in-harness for every flow)
Every job in every M4 run: result done; requesters ⊆
{SUBMISSION, MEM}; the bulk migrations appear as Copy Engine
COPY jobs with the expected spaces/offsets/lengths, ordered
after the submission's CT_POST; the readbacks are Copy Engine
jobs too. No unlogged cross-space traffic exists by
construction (host processes never map GPU space — MEM4 and
SUBMISSION4 self-audit via /proc/self/maps and print the audit
line in every run) and the audit is the positive evidence.

### Mixed D3 run (plan M4: interleave with graphics quanta) — PASS
One DISPATCH submission, 4 items executed (2 draws + 2
dispatches): stream = depthtri's v2 packets with
DISPATCH(saxpy) inserted after the first CLEAR and
DISPATCH(reduce) before END. All three outputs bit-exact:
depthtri FB md5 `54487caa4c26eb1a28d2b3f70169a158`, SAXPY and
reduction goldens as above; wg_done=8192, barriers=36,864,
graphics traffic present (SH REQ > 0). Watermark: consume 9 <
11 ≤ dispatch 11 (16 audit jobs).

### (d) Checker — PASS, with the reduction limitation stated plainly
`checker/m4_cs_diff.py`: the S4 `cs_harness.c`, **unmodified**,
rebuilt against a generated `cs_cases.h` whose words are
extracted from the M4 run's own bundle4 GPU image (the words
SH executed) and whose expected bits come from the M4 run's
own block readback. On Spike+extlib: **8/8 checked gids
bit-exact** (0, 1, 31, 32, 255, 256, 4095, 1048575), the
gid==n guard case clean, **zero collateral writes** (full-array
hashes), fails=0.
**The reduction differential is not supported** by this
harness: it executes one invocation at a time, and bar.wg
requires all 256 invocations of a workgroup co-resident. The
reduction's evidence is gate (b) itself — as at S4, a
barrier/SLM error cannot reproduce the golden's tree order —
plus the exact 36,864-release count.
`checker/m4_dma_diff.py`: COPY_PITCH host→GPU (pitch 96→128)
and GPU→host (128→80) against the real DMA binary: all rows
byte-exact, pitch gaps untouched, audit lines op=5/done.

### (e) Regressions — PASS
`run_m4.sh` ends with the full M3 suite (`run_m3.sh`):
Mandelbulb pixel-exact vs the contract golden, the directed
async test 27/27, the SFU differential 29,771/29,771, and the
M2 suite (texquad + depthtri pixel-exact under async TEX, TEX
checker 40/40, M1 gate + checker, M0) — all green on the M4
tree. The suite run's tail: `ALL M2 GATE RUNS PASSED`,
`ALL M3 GATE RUNS PASSED`, `ALL M4 GATE RUNS PASSED`
(SUITE_RC=0), with the M4 stages in order: SAXPY gate,
reduction gate, mixed gate, COPY_PITCH check, CS differential,
then the regression chain (fractal, async, SFU, texquad,
depthtri, TEX checker, M1, M0 — each PASS).

## Untracked-artifact verdict (per the milestone brief)

`git status` showed untracked `tests/workloads/{saxpy, reduce}`
demo binaries, `.spv` files, and `*_out*.bin` outputs. They are
the **genuine S4 artifacts**: every `saxpy_out*.bin` hashes to
the S4 golden md5 `9b86fc53…` and every `reduce_out*.bin` to
`62778836…`; the binaries are dated 2026-11-29 08:04 (the S4
session). They were used as the gate goldens (the harness
compares against `saxpy_out.bin` / `reduce_out.bin`). The two
golden outputs are now tracked (committed with this milestone)
so the M4 gate is reproducible from a clean checkout; the demo
binaries, SPVs, and duplicate outputs remain untracked build
products.

## Findings

- **F-M4-1 — No grouping finding: bar.wg + SLM did not force a
  fusion.** The workgroup is the largest unit SH's CS service
  handles, and it fits the block boundary as drawn: the
  generation scheduler is small state inside SH (arrival counts
  per resident warp), SLM is a plain GPU-space region per
  workgroup behind the existing ISA aperture, and EXEC's
  involvement stops at issuing workgroup tokens in batches.
  Nothing outside SH needed to know a barrier exists.
- **F-M4-2 — The migration ordering needed one mechanism the
  M0 formats did not have: a firmware-visible completion
  watermark.** "Copy Engine jobs ordered by the firmware" (the
  plan's M4 sentence) cannot mean the firmware posts the jobs
  (it has no host-space access) nor that the host times them
  (racy by construction). The working form: MEM publishes the
  expected completed-job count in the submission; EXEC waits
  for it. It cost one reserved word of the existing submission
  record — no pinned format changed.
- **F-M4-3 — In-place fetch covers control structures exactly
  as G2 says.** The command stream, desc records, bundle images,
  and even the push constants are consumed where MEM placed
  them; the only data that *moves* after staging is the bulk
  buffers (migration) and the results (readback). The CS
  descriptor heap is built by SH per workgroup in GPU space —
  launch state, not a copied structure.
- **F-M4-4 — COMP's CS word dump differs in form from VS/FS**
  (bare hex, no `0x` prefix). COMP4's parser accepts both; a
  fork-side unification of the dump format would remove the
  special case (fork polish, not milestone work — F5's
  capture-seam finding stands).
- Simplifications on record: SH's CS service runs one workgroup
  at a time on the single harnessed SH block (workgroups do not
  overlap each other, and CS warps do not interleave with the
  resident graphics warps inside the scheduler — the interleave
  quantum is the workgroup batch at EXEC and the packet
  boundary in the stream, which is D3 as ruled; finer
  interleaving is a scheduling-policy refinement, not a
  grouping question). The desc-record count is capped at 16
  and kernel slots at 2 by the BUNDLE4 region size (64 KiB) —
  harness-scale constants, not format limits.

## M5 carry-ins

- The RT block's traversal requests will ride a tex-class async
  path out of SH (per the RT demo selection record); the CS
  service's hard fault on tex sends in compute warps should be
  revisited if an M5 compute workload issues tex/ray sends.
- TEX's newest-first serve policy (M3 carry-in) is unchanged;
  M4's compute traffic does not starve it (the mixed run's
  graphics path is texture-free by workload construction —
  depthtri binds no textures).
- The DMA watermark mechanism generalizes: any future
  post-submission placement (e.g. M5 AS builds landing in GPU
  space after submission) can order EXEC the same way, via
  reserved[3] of a later submission or a fence message.

## Commits

lgpu repo (this milestone): lgpu_m4.h + DMA COPY_PITCH; SH CS
executor; firmware DISPATCH path; host FE4/COMP4/MEM4/
SUBMISSION4/readback4; harness_m4 + run_m4 + the two checkers;
the S4 golden outputs tracked; this report. **No Mesa or Spike
fork changes were needed** — the translator's CS path and the
S4 differential harness carried over unmodified.
