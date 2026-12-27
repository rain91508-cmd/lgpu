---
kind: landing
date: 2026-12-01
topic: block-m6-report
queue-id: none
blocks: []
supersedes: []
---

# Block Validation — M6 Report: Phase Closure

Status: **phase COMPLETE — all M6 deliverables landed; closing
regression PASS.** Governing document:
`docs/LGPU_Block_Validation_Plan.md` §0 (deliverables), §6-M6.
Evidence base: `docs/reports/Block_M0_report.md` …
`Block_M5_report.md`. No ruled decision (G1–G8, D1–D5,
D-ISA-12/13/14) was re-opened at M6; no pinned format was
mutated; no block code changed (M6 is documents + one ISA spec
clause).

## Deliverables and per-gate verdicts

M6's gates are the §0 deliverables themselves. Each verdict:

1. **Per-block function lists — DONE.**
   `docs/LGPU_Block_Function_Lists.md` (commit `f717c43`):
   the exact functions each block must implement, written from
   the built blocks and traced to their owners — FE, REC,
   COMP, MEM, SUBMISSION, WSI; EXEC (firmware); Copy Engine;
   GEOM (VF·TG·PA·SETUP); BIN·RAST·INTERP; SH; TEX; BE
   (ZS·ROP·WB); RT. Every entry carries its milestone
   evidence. Functions never exercised are marked
   ***derived, unexercised***, never presented as validated:
   TG's tessellation subdivision and the whole QRY list (the
   plan's named pair), plus MEM's page-table construction and
   dynamic allocation policy, SUBMISSION's reclamation, DMA's
   FILL, RAST's HiZ reject, and BE's blending/logic-op/MSAA
   set — each marked in place with its reason.
2. **Interface format documents — DONE.**
   `docs/LGPU_Interface_Formats.md` (commit `173e7fc`):
   every §5 format consolidated — register file, CT mailbox,
   submission/completion records, DMA job descriptor +
   completion + audit, shader bundles, the command-packet
   stream, dispatch tokens + draw state + fragment records,
   arena/setup/tileinfo, descriptor tables + tex
   request/response, CS dispatch formats, RT request/response
   + the AS layout, host-space records, and the HW-doc-owned
   formats consumed as-is (§6.1–§6.6, ISA §9, SW §3). The
   headers remain normative; the document is the map. The
   M5 interface facts are incorporated as first-class format
   content: **F-M5-WINDOW** (offset form of block-visible
   values; the offset window; §1/§12 of the doc),
   **F-M5-PUSH** (CS descriptor push-extension convention;
   §11), **F-M5-DOORBELL** (doorbell-change submission
   semantics; §3), and **F-M5-UNALIGNED** stated as a
   limitation (§11, §15): `dispatch_unaligned`'s
   remainder-workgroup form has no representation in
   `lgpu_cs_desc`; MEM5 handles counts < 8 exactly and fails
   loudly above. It is recorded as an open decision, not
   papered over.
3. **G7 memory-model clause in the ISA spec — DONE.**
   Commit `e699662`: one bullet added to
   `isa/LGPU_Shader_ISA_Spec.md` §7 (Memory model), +14 lines,
   nothing else touched. The clause, as landed:

   > **Tex store visibility (implicit synchronization only).**
   > There is no tex wait or drain instruction: the §1.6
   > scoreboard interlock is the whole synchronization
   > mechanism for tex *results*. Memory is different. A
   > warp's `tex.store` is not visible to its own later loads
   > until a sync point intervenes: `bar.wg`, a scoped fence
   > (§5.5), or `endpgm` implicitly drains the warp's
   > outstanding tex stores before taking effect, and a load
   > issued after the sync point observes the store. The
   > scoreboard park on a pending result register orders the
   > operation's *value*, not memory — it does not make an
   > outstanding store visible. This is the Vulkan
   > image-coherence rule, adopted deliberately: an
   > invocation's image stores are not coherent with its own
   > later reads without an intervening barrier.

   The behavior it specifies is the M3 implementation,
   directed-pinned at M3 (store → bar.wg → load observes the
   store; no ordering without a sync point).
4. **Phase report — this file** (gate table, findings,
   unvalidated list, open items: below).
5. **Closing regression — PASS.** `blocks/harness/run_m5.sh`
   re-run from clean state (fresh run directories, cold
   caches) on the closing tree: `ALL M5 GATE RUNS PASSED`,
   `SUITE_RC=0`, with the full chain inside — rtquery md5
   `dd9cc4b6…` == golden, M5 async directed PASS, M4 SAXPY /
   reduction / mixed / COPY_PITCH / Spike differential, M3
   fractal gate PASS vs the contract golden, SFU
   differential 29,771/29,771, M2 texquad + depthtri + TEX
   checker, M1, M0 (`ALL M2/M3/M4 GATE RUNS PASSED` in the
   same log; log at `/Local/chenpeng/m6-runs/
   suite_m5_clean.log`). One process note: the first M6
   attempt at this run failed in the M4 Spike-differential
   stage on a **stale run directory** left by the M5 suite
   (`m4-runs/cs-diff/stub_include` already existed; the
   checker copies a tree without exist-ok). That is leftover
   state, not a tree defect — the run directories were wiped
   and the suite re-run from clean state, per the phase's
   gate discipline. The M5/M4/M3/M2 stages before the failure
   point had passed in the stale run as well.

## Gate table M0–M5 (from the milestone reports)

| Milestone | Gate | Headline evidence |
|---|---|---|
| M0 | Heartbeat + transport audit | 3/3 runs; the whole cross-space traffic was 3 DMA jobs (CT_POST in, COPY out, CT_ACK); firmware is a RISC-V ELF on the lgpu-dev Spike |
| M1 | Triangle through the full block pipeline | pixel-exact vs contract golden `c04b34ff…`, 0/480,000; every block on the path showed traffic; Spike checker bit-exact |
| M2 | Texquad + depth + TEX checker | texquad exact (`0904bd97…`); traffic audit exact (18,765 tex sends = requests = samples); depthtri exact with a discriminating ZS (201,580 tested / 174,473 passed); TEX checker 40/40 |
| M3 | Mandelbulb + G7 async | contract-exact (`e05bda4d…`, 0/480,000; stock delta exactly the sanctioned 1,524 px / max 81); directed async 27/27 (peak 4 in flight, out-of-order completion, drains, queue depth 8); SFU differential 29,771/29,771 |
| M4 | Compute + migration | SAXPY bit-exact 1,048,576/1,048,576; reduction bit-exact 4096/4096 with exactly 36,864 bar.wg releases; DMA audit clean, watermark evidence in every flow; mixed D3 run exact; Spike differential 8/8 |
| M5 | RT traversal | rtquery pixel-exact vs golden `dd9cc4b6…`, 0/480,000, no divergence class; 12 build DISPATCHes as SH-C compute, BLAS encodes byte-identical to the reference build's; RT checker 14/14 vs an independent oracle; full M4 chain green |

## Grouping findings — the phase summary

**Headline: no block boundary moved during the phase.** Every
block was built as its own process at the diagram's cut lines
(G6 (a)), and no llvmpipe fusion proved load-bearing. The
findings that bear on grouping, with dispositions:

- **F1 (M1, grouping, positive).** The sim's warp interpreter
  extracted cleanly into the SH block — verbatim copy, no
  llvmpipe include, every coupling re-homed through the
  pinned formats. The S-phase seam design carried the block
  cut exactly as G5 intended.
- **F2 (M1) + F-CLIP-COEF (M2) — SETUP's contract, absorbed.**
  llvmpipe's orientation normalization (negative-area v0/v1
  swap with attributes + front-facing flip) is part of SETUP's
  output contract, and interp coefficients anchor at the
  original v0: PA/SETUP cannot be split from front-facing
  determination, and re-anchoring is a ulp-level error
  decisive at texel boundaries. Both facts live *inside* the
  GEOM block as drawn (VF·TG·PA·SETUP is one block), so the
  boundary did not move; the contract is recorded in the
  function lists (SETUP (6–8)) and the format doc (§9). The
  v1 GEOM path retains the swap in its coefficient path — a
  known ulp-level deviation, gated only on its own
  rounding-insensitive workload.
- **F-M4-1 (M4, grouping, negative).** bar.wg + SLM forced no
  fusion: the generation scheduler is small state inside SH,
  SLM is a GPU-space region behind the ISA aperture, EXEC's
  involvement stops at workgroup tokens. Nothing outside SH
  knows a barrier exists.
- **M5 (grouping, negative).** Traversal extracted cleanly as
  the RT block; the LBVH build ran as ordinary SH-C compute;
  encode stayed host SW. Nothing fused, nothing worked
  around.
- **F4 (M1) — not a grouping statement.** BE's single resident
  tile + sequential D2 drain is a harness configuration
  (replication counts are harness config, plan §8); parallel
  slice drain changes no interface.

## Partition findings

- **AS build is not RT hardware (pre-phase, incorporated by
  reference).** From `docs/RT_Demo_Selection.md`: on Lavapipe,
  AS build is LBVH compute shaders + host encode/flatten. The
  phase executed that partition as ruled (G8): build = SW
  (REC/COMP/MEM) + SH-C compute; the RT block is
  traversal-only. M5 validated it end-to-end (gate (b)).
- **CT posting lives in the Copy Engine (M0 realization 1).**
  Under G1 the host cannot map GPU space, so the mailbox post
  is a DMA job (CT_POST/CT_ACK) and the Copy Engine is the
  H2G ring head's single producer — the plan §3.1 transport
  rule applied to the mailbox itself. No function was left
  homeless; SUBMISSION's list records the form it takes.
- **F-M5-INTERLEAVE (M5), absorbed.** The TLAS leaf kernel
  reads the referenced BLASs' encoded headers, so builds
  sequence build→encode per AS (four submissions). Absorbed
  in MEM5's submission sequencing; no format changed, no
  function moved.
- No other function changed blocks at any milestone.

## All other findings, with dispositions

| Finding | Milestone | Disposition |
|---|---|---|
| F3 — ZS unexercised (no depth workload) | M1 | **Closed at M2**: depthtri built for it; ZS exercised discriminatively |
| F5 — COMP translator-as-library seam | M1 | **Still deferred, carried out of the phase** (below). Down payment at M2 (F-CAPTURE: env-gated `LGPU_CAPTURE` widening); the word-dump capture sufficed for every workload M2–M5 |
| F6 — `lgpu_enc.h` drift (81 vs 83 defines) | M1 | **Fixed at M2**: generator extended; regenerated header byte-identical to the fork's copy |
| F-TEX — checker oracle revision | M2 | Recorded: gallivm's sampler is fixed-point s8, not float; S3's 38/38 was two float models agreeing. The TEX checker reference is the in-process gallivm service (40/40). S3's pixel-exactness stands |
| F-RING — v2 GPU-map overlap + ring discipline | M2 | Fixed: rings moved, sizing rule stated in the header and the format doc (§1); producer throttling on deep rings |
| F-DEPTH-FUNC — depth func encoding ownership | M2 | Fixed: decode owned by the `LGPU_DEPTH_FUNC` macro, encoding stated in the header and format doc (§8) |
| F-NONINDEXED — assembly stream length | M2 | Fixed in GEOM2 (consume `vcount − first_vertex`) |
| F-BE-UNORM — BE pack rounded half-up, gallivm rounds nearest-even | M3 | **Fixed at M3** (substrate defect, latent from M1; exposed by the fractal's 7 exact-.5-tie pixels; both BE copies now `rintf`) |
| F-CLIP-CORNER — fullscreen tri clips to a pentagon + sliver prim | M3 | Informational; harmless for FragCoord-exact shaders. A coverage-exact workload would need a clipper tie-break rule — open item (below) |
| Zero-rt fragment suppression | M3 | Fixed in the SH shell (post only when RT 0 was written); the killed-warp case makes it real |
| Cold-cache discipline | M3 | COMP runs with a fresh shader-cache dir per run (Mesa's cache is not keyed by the LGPU switches); harness-enforced from M3 on |
| F-M4-2 — migration ordering needs a firmware-visible watermark | M4 | Mechanism landed: MEM publishes the expected Copy Engine completion count in the submission's reserved[3]; EXEC waits at first DISPATCH. One reserved word; no pinned format changed. Documented (format doc §11) |
| F-M4-3 — in-place fetch covers control structures | M4 | Confirmation of G2 as built: stream, descs, bundles, push constants consumed where placed; only bulk data moves |
| F-M4-4 — COMP's CS word dump prints bare hex | M4 | Stands with F5 (fork polish, not milestone work); COMP's parser accepts both forms |
| F-M5-FLAGS — RayFlags constants misassigned from SkipTriangles on | M5 | **Fixed at M5**: corrected to the SPIR-V masks at every site; correction note appended to erratum E-M5-1. Only the directed checker's cull-flag ray exposed it; rtquery's flag words were unaffected |
| F-M5-WINDOW — host-written block-visible values are GPU offsets | M5 | Interface fact, documented (format doc §1/§12); SH runs all warps under the offset window |
| F-M5-CODEGEN — neither RISC-V selector level survives every shader | M5 | **Fixed in the fork** (Mesa `1762fd8`, pushed): two-attempt codegen, Default first, FastISel retry, each from a fresh module clone; acceptance only from a fully fixup-checked attempt. Caught by the regression gate (the M3 fractal), not by the M5 capture set |
| F-M5-PUSH — kernel args > 16 B ride a reserved-field convention | M5 | Documented as part of the CS descriptor format (format doc §11); pinned struct unchanged |
| F-M5-DOORBELL — EXEC wakes on doorbell change | M5 | Documented (format doc §3); SUBMISSION carries the per-submission token in CT seq + doorbell |
| F-M5-WAIT — EXEC per-request wait miscalibrated 20× | M5 | Raised to 4×10⁹ in the firmware with the calibration recorded; liveness calibration, 0xDEAD path unchanged |
| F-M5-ORACLE — stock reference build segfaults (CS ray queries; unguarded payload getters on a miss) | M5 | Reference-build defects, not LGPU's; the gate-(d) oracle uses the fragment form with hit-guarded getters, as rtquery itself does |
| M4 watch item — tex-class sends from compute warps | M4→M5 | **Did not trigger**: no LBVH kernel issues one; CS warps still fault on tex sends |

## Determinism: where ordering rules had to be added (plan §8)

The multi-process system is output-deterministic; the rules
that make it so, by milestone: the D2 pull queue's
cost-descending order with tile-id tiebreak (M1); stamp
counts published before stamp emission, and SH fully drained
before FLUSH tokens (M2); producer throttling on the deep
rings (M2); the SH scheduler's ordered commit (M3 — fragments
reach BE in dispatch order); the DMA watermark (M4);
doorbell-change submission semantics (M5). TEX/RT response
order never affects a result: responses are installed by
request_id and the scoreboard, not arrival order, orders
consumption.

## What remains unvalidated (the honest list)

Per the plan's M6 text: **timing** (no cycle claims anywhere
in the phase), the **memory hierarchy** (MMU walker, L2,
tile SRAM — transparent throughout; tile buffers are plain
GPU-space regions), **TG execution** and **QRY execution**
(function lists derived, unexercised), and **recovery**
(error recovery and preemption are out by G3/D4). Beyond the
plan's list, from the milestone records: page tables as
consumed data (produced by no milestone); MSAA, blending,
stencil, and formats beyond R8G8B8A8_UNORM / D32_SFLOAT;
multi-context anything; RT candidate flows (non-opaque /
AABB / nested TLAS / SBT fetch); the full axiomatic memory
model (ISA spec §7 defers it to the FL stage, as litmus
tests); finer D3 interleaving than the workgroup-batch /
packet-boundary quantum; multi-slot varying sourcing and
noperspective clip interpolation (GEOM2 simplifications no
workload exercised).

## Open items carried out of the phase

1. **F-M5-UNALIGNED — the grid-base decision.** Give
   `dispatch_unaligned`'s remainder-workgroup form a
   representation: a grid-base convention for `lgpu_cs_desc`,
   or a desc extension. Until then MEM handles counts < 8
   exactly and fails loudly above.
2. **F5 — COMP translator-as-library.** Close the capture
   seam: link the translator into COMP directly instead of
   capturing the fork demo's `LGPU_DEBUG` word dump (with
   `LGPU_CAPTURE` as the widening). Deferred since M2 with
   its reason: the capture sufficed for every workload in the
   phase; a fork NIR harness is the work item. Carried out
   explicitly — not dropped.
3. **E-M5-3's deferred XW member-mask operand.** ballot /
   vote / shfl are pinned without the collective member-mask
   operand the ISA §5 signatures carry; the LBVH kernels are
   their first consumers and did not need it. Pinning it is
   an ISA-completion item.
4. **RT candidate flows.** Non-constant/non-Opaque ray flags
   decline in COMP; AABB/non-opaque candidates return
   CANDIDATE and fault at SH. Supporting them is a
   translator + RT-format milestone, not a patch.
5. **F-CLIP-CORNER.** A clipper tie-break rule for corner
   intersections, if a coverage-exact workload (MSAA,
   derivative-sensitive FS) ever needs it.
6. **TEX serve policy.** The newest-first burst rotation is
   fairness-naive (M3 carry-in, unchanged through M5);
   revisit with measurements if a future traffic mix starves
   a warp class. Correctness does not depend on it.
7. **GEOM2 simplifications.** Interp channels sourced from
   varying slot 0 only; the clipper interpolates all varyings
   on the perspective path. Both need a workload that
   exercises them before they can be called wrong or right.

## Commits and fork states

lgpu repo (this milestone; canonical on whss5, never pushed):
`f717c43` function lists · `173e7fc` interface format
documents · `e699662` ISA spec §7 clause · this report last.

Forks: **unchanged at M6, as expected.** Mesa fork
`lgpu-sim` remains at `1762fd8` (the M5 tip, pushed and
API-verified at M5), tree clean; Spike `lgpu-dev` remains at
`edc279b`. No gate forced a fork change; M6 made none.
