---
kind: landing
date: 2026-12-26
topic: as-build-fault
queue-id: none
blocks: []
supersedes: []
---

# Large-AS build CS interpreter faults — root cause and fix (2026-12-26)

Mesa `lgpu-sim` `0a55617` (from `3882d8e`), pushed. LGPU block mirror +
this record in the LGPU commit carrying this file, pushed. No CI triggered
(user rule 2026-12-24: push on commit, CI/recount only on explicit word).
Work dir `/Local/chenpeng/as-build-fault/` (lists, run dirs, logs).
Sibling of `rt-devaddr-2026-12-26.md`: distinct root, as suspected there.

## Exact census

Population (executed sets): ray_query stress 26 + ray_tracing_pipeline
watertightness 117 + ray_tracing_pipeline instanceid 35 = 178
(`population178.txt`).

- Fresh reference arm (2026-12-27 CST, `runs/census/ref.jsonl`):
  Pass 176, NotSupported 2 (stress compute_shader aabbs/triangles),
  declined 0. By family: stress 24 Pass + 2 NS; watertightness 117 Pass;
  instanceid 35 Pass.
- Pre-fix sim (capability sample, which covered all 178 both arms):
  Pass 121, Crash 55, NotSupported 2, declined cases 1.
  By family: stress Crash 7 / Pass 17 / NS 2; watertightness Crash 46 /
  Pass 71 / declined 1; instanceid Crash 2 / Pass 33.
  Exact crash set `crash55.txt` (same set as rt-devaddr
  `crash-sample55.txt`). Sole fallback: watertightness.closedFan2.1024.
- A fresh pre-fix sim census at the starting tips was started and stopped:
  after 20 instanceid Pass, each of the next 4 stress chunks produced 16 CS
  interpreter faults and no verdict in >2 min (faulted workgroups return
  handled, partial writes persist, later encode/traversal runs on partial
  state for minutes). Not tractable pre-fix; partial evidence preserved in
  `runs/census/`.

Threshold: leaf count in (4096, 16384]. Watertightness crashes exactly at
16384 and 65536 squares (groups 0-9); instanceid 256x256=65536 crashes,
64x64 passes; stress is 20000 levels x 3 = 60000 primitives. At 16384
leaves the morton/PLOC grids are exactly 16 workgroups (dispatch =
ceil(leaves/1024), workgroup 1024).

## Root mechanism

Not a memory/stack/arena bound. The interpreter hang guard
`MAX_WARP_STEPS 32000000` (`lp_lgpu_interp.c`, both copies) counted
cumulative warp steps across the whole dispatch. Lavapipe's BVH build
kernels are persistent global-sync kernels: morton phase-2 workgroups spin
until `counts.done >= gl_NumWorkGroups.x`; PLOC `fetch_task` lane 0 spins
while `global_task_index >= current_phase_end_counter`, phase switch only
when `task_done_counter == current_phase_end_counter`. One dispatch runs
~100+ phases; idle workgroups legitimately execute far more than 32M
cumulative warp steps, most of them waiting, and fault.

Proof, isolated `dEQP-VK.ray_tracing_pipeline.watertightness.0.16384`:

- Pre-fix: exactly 16 CS interpreter faults, no verdict after ~2 min at
  ~1094% CPU.
- With fault-reason reporting + slice yield only (no step reset): still
  exactly 16 faults in ~14 s, all reason=step-cap, steps=32000001,
  prog_words=2702, every workgroup (0..15,0,0) warp 0. Yield/sibling
  scheduling alone was not the fix.
- Temporary diagnostic at first fault (removed): bx=1024, grid=(16,1,1),
  n_warps=32 — program 2702 is PLOC. AS header decode:
  active_leaf_count=16384, ir_internal_node_count=16266,
  task_started_counter=392, task_done_counter=376,
  current_phase_start=376, current_phase_end=377, phase_index=108.
  PLOC had progressed ~108 phases; the current phase had 1 task, 15
  workgroups spinning in fetch_task. Cumulative waiting steps crossed 32M
  before completion.
- Bounds checked and excluded: translate() bounds-checked (clean memory
  fault, only 2 of 224 fault lines in prior evidence, below GPU base);
  region table 65536 entries (overflow = publish refusal, not fault);
  GPU space ~3 GiB bump; per-workgroup stack arena 64 KiB/lane floor
  (PLOC ~64 MiB); SLM 64 KiB vs PLOC ~30.5 KiB / morton ~12 KiB shared;
  atomics lock-free CAS, no global lock in spin path.

## Fix

Mesa `0a55617`: `lp_lgpu_interp.{c,h}`, `lp_lgpu_cs.c`. LGPU mirror:
`blocks/sh/lp_lgpu_interp.{c,h}`, `blocks/sh/lgpu_sh.c` (VS/FS slot and CS
schedulers resume on yield; no host sched_yield in the block model).

- Step counter resets at `bar.wg` arrival: the 32M cap now counts steps
  since the warp's last barrier. Barrier arrival is the progress witness
  the interpreter can see. A warp stuck between barriers — including one
  spinning on a device-scope counter whose producer never arrives — still
  faults at 32M. Honest residual: a warp that reaches barriers forever
  evades the cap; CTS chunk/case timeouts remain the outer bound.
- 65536-step slice quantum (`LP_LGPU_RUN_YIELD 3`): spinning warps return
  to the scheduler, siblings rotate, CS shim `sched_yield()`s the host
  thread to peer workgroups. Scheduling bound only.
- Fault print gains reason/steps/prog_words/wg/warp; fault_reason recorded
  (instruction/step-cap/mask-stack).
- No env-var gate, no test-specific logic, no address-form change;
  defect-8 (shader never sees host pointers) unaffected. No memory bound
  raised, so no memory cost to price.

## Directed results (post-fix, jobs 4, chunk-size 1, timeouts 900, mem 24 GiB)

- Isolated watertightness.0.16384: Pass EXECUTED, declined 0,
  translated 6, faults 0 (`runs/one-fix1/`).
- crash55 (`runs/crash55-fix1/`, wall 1407.3 s): 54 Pass, 1 Fail,
  declined 0 all 55, interpreter/memory faults 0.
- rest123 (`runs/rest123-fix1/`, wall 858.4 s): 119 Pass, 2 NotSupported
  (matching ref), 2 Fail, declined cases 1 (closedFan2.1024 Pass via
  fallback, codegen decline, pre-existing sole population fallback),
  faults 0.
- Whole population178 sim: Pass 173, Fail 3, NotSupported 2, declined
  cases 1, faults 0. Ref: Pass 176, NS 2. The large-AS CS fault shape is
  retired as a crash/fault shape; 54 of 55 sampled crashes now Pass
  EXECUTED declined 0.

### Remainder: 3 executed Fail divergences (named, not landed broken silently)

All declined 0, no faults; the build now completes and exposes downstream
ray-query execution divergences previously masked by the build fault /
native stage execution. Not fixed in this landing; next root-cause item.

1. `dEQP-VK.ray_query.stress.fragment_shader.aabbs` (translated 7).
   Deterministic Fail isolated jobs 1; still Fail with slice yield
   effectively disabled, so yield is not the cause. FS candidate ray
   queries are not kept as intrinsics (gate in `lvp_pipeline.c`), so FS
   executes inline traversal (words=2413). FS triangles stress passes;
   ahit aabbs passes. Mismatch indices/values not yet obtained (QPA image
   slice all-red 1x4096; CTS rebuild unavailable — build tree lacks
   CMakeCache/rules.ninja; CTS source restored clean).
2. `dEQP-VK.ray_query.stress.tess_evaluation_shader.aabbs` (translated 9).
3. `dEQP-VK.ray_query.stress.tess_evaluation_shader.triangles`
   (translated 9). Both Pass in the capability sample when TES ran
   native (translated 5); now TES+VS execute on sim. Yield handling
   audited: all stage schedulers loop/resume on RUN_YIELD, none treats
   it as done/fault.

No bounded refusal implemented: for FS candidate ray query, declining in
the translator would leave unlowered rq intrinsics for gallivm and abort
(`lvp_pipeline.c` comment); any refusal design must avoid that and price
lost executed FS candidate coverage.

## Verification (2026-12-27 CST, whss5 load up to ~75; `verify.log`)

Sim arm `LGPU_REF_SFU=1 LGPU_SIM=1 LGPU_ACCT=1
MESA_SHADER_CACHE_DISABLE=true`; samples jobs 8 chunk 25, timeouts
900/300, mem budget 32 GiB; differentials vs rt-devaddr sample baselines
and stage-exec ref arms.

- Regress 6407: 6407/6407 Pass, declined 0 (58.8 s).
- Tranche1 sample 1000: Pass 623, NS 377, declined cases 8; flips vs
  rt-devaddr 0; refPass-simNonPass 0.
- Mechanism sample 1000: Pass 642, NS 355, Fail 3, declined cases 0;
  flips 0 (3 Fail pre-existing robustness buffer_access oob_uniform_read);
  deterministic Pass->Fail 0. Strict groups: no new declines.
- Capability sample 1000: Pass 667, NS 332, Fail 1, declined cases 1;
  flips vs rt-devaddr: Crash->Pass 6, Pass->Fail 0. Sole Fail
  rayqueryterminate.tesc.aabbs pre-existing (Fail before, no flip).
- Goldens (`succgates/gates.sh`): triangle c04b34ff, texquad 0904bd97,
  Mandelbulb e05bda4d, SAXPY 9b86fc53, reduce 62778836 — native=sim
  byte-exact. (rtquery golden not in gates.sh; not re-run here.)
- Block chain solo cold (`run_m5.sh`, stale m4/m5-runs moved aside,
  make clean): rc=0, ALL M2/M3/M4/M5 GATE RUNS PASSED (`run_m5b.log`).
  First attempt rc=1 on stale `/Local/chenpeng/m4-runs` stub_include;
  rerun clean.

Local vs deferred: directed population exact (178 both arms as above);
samples/regress/goldens/block local; full recount deferred to CI on user
word. Baselines not rewritten.

## Revised expected headlines

Vs vs-widening expectation PASS-ON ~1,463,566 / fallback ~11,600 /
diverged ~1,334:

- 54 sampled Crash -> Pass EXECUTED: PASS-ON +54, diverged -54.
- FS stress aabbs Crash -> Fail: still diverged, no headline change.
- TES stress aabbs/triangles: counted Pass-on in the prior expectation
  (native Pass in capability sample; stage execution assumed
  verdict-preserving), now Fail EXECUTED: PASS-ON -2, diverged +2.
- Fallback unchanged (sole population fallback pre-existing).

Revised expectation: PASS-ON ~1,463,618 / fallback ~11,600 /
diverged ~1,282. Exact only by recount; not a measured headline.

## State

Landed + committed + pushed: Mesa `0a55617` (ls-remote verified
0a556178624230de457e33cdc59e6ac0a1771603), LGPU block mirror + record in
the commit carrying this file. Not CI-validated; no CI triggered.
