---
kind: landing
date: 2026-12-05
topic: atomic-instability
queue-id: none
blocks: []
supersedes: []
---

# atomic_operations instability — verdict: a real defect in the sim's AMO execution

Follow-up to `ci-run-12-2026-12-05.md`, which recorded four new
run-13 divergences it could not explain and flagged them unstable.
The user directed an investigation of the three
`glsl.atomic_operations` cases before the baseline commit
(`60a87ac`) is pushed. This note is that investigation. Analysis
only: no code was changed. Repetition evidence is staged at
`/Local/chenpeng/atomic-instab/` on whss5 (62 harness runs: raw
jsonl verdicts, per-run workdirs with the dEQP `.qpa` logs).

Cases:

- `dEQP-VK.glsl.atomic_operations.or_signed64bit_compute_reference`
- `dEQP-VK.glsl.atomic_operations.or_signed_compute_reference`
- `dEQP-VK.glsl.atomic_operations.xor_unsigned64bit_compute_reference`

## Verdict

**(a) — a real defect in the sim path.** The warp interpreter
executes a global-memory AMO as a separate host load, compute, and
store with no synchronization. That is atomic only while one host
thread runs the whole dispatch. llvmpipe does not: it queues the
32 workgroups of a dispatch as tasks on its CS thread pool, so
workgroups execute concurrently on different host threads, and two
AMOs on the same word interleave their loads and stores. Increments
are lost and old values are duplicated or post-dated — exactly the
result shapes the checker rejects. Forcing the pool to one thread
(`LP_NUM_THREADS=1`) makes all three cases pass 14/14 on the same
build on the same machine; the reference arm passes 14/14 at any
thread count because gallivm's `atomicrmw` becomes a real host
atomic instruction.

The defect is not in the translator's lowering and not in the
interpreter's within-warp semantics; it is the mismatch between
the atomicity domain the ISA specifies for global atomics
(device scope) and the domain the implementation actually
serializes (one workgroup on one host thread). The CS shim's
header states the assumption it rests on — "execution here is
single-threaded over host memory" (`lp_lgpu_cs.c`, header
comment) — which is true inside a workgroup and false across a
dispatch.

## The test's contract (why no legal implementation may fail it)

Source: `external/vulkancts/modules/vulkan/shaderexecutor/vktAtomicOperationTests.cpp`
in the pinned VK-GL-CTS tree.

- `NUM_ELEMENTS = 32` (line 222). The result buffer holds
  `inout[16]`, `input[32]`, `output[32]`. The output buffer is
  prefilled with `0xcdcdcdcd` (line 991), so a slot the shader
  never stores to is directly visible in the results.
- The compute shader (body generated at lines ~1383–1390,
  `local_size_x = 32` set at line 1464; the executor dispatches
  32 workgroups, so 1024 invocations run) is:

  ```glsl
  if (atomicAdd(buf.data.invocationHitCount[0], 1) < 32)
  {
      int idx = atomicAdd(buf.data.index, 1);
      buf.data.outputValues[idx] =
          atomicOr(buf.data.inoutValues[idx % 16], buf.data.inputValues[idx]);
  }
  ```

  (op is `atomicOr` / `atomicXor` per case; `*_reference` cases
  address the buffer through a buffer reference.)
- The checker (lines ~548–575) accepts **exactly the two serial
  orders** of the two operations on each element: final `InOut`
  must show both operations applied, one output must be the
  original value, the other the intermediate value. The expected
  set is order-independent by construction — any serialization
  passes, and nothing else does. The test is not the problem:
  the reference arm (below) never flakes, and the values the sim
  produces are outside the legal set.

Three atomics in the shader go through the same path — the gate
counter, the index counter, and the tested op — and all three
race. The dominant checker signature (below) is the index
counter losing increments: two admitted invocations receive the
same `idx`, the highest `idx` values are never handed out, those
output slots keep the `0xcdcdcdcd` prefill, and those `inout`
elements receive only one of their two operations.

## Repetition evidence (whss5, fork e004a93, cold shader cache)

Each entry is an independent `run_arm.py` process per repetition,
the method of the run-12 close-out.

| configuration | or_signed64bit | or_signed (32-bit) | xor_unsigned64bit |
|---|---|---|---|
| sim, default threads (16) | Fail 14/14 | Pass 13, Fail 1 | Fail 14/14 |
| sim, `LP_NUM_THREADS=1` | **Pass 14/14** | **Pass 14/14** | **Pass 14/14** |
| sim, `MALLOC_PERTURB_=165` | Fail 10/10 | Pass 4, Fail 6 | Fail 10/10 |
| sim, `MALLOC_PERTURB_=255` | Fail 10/10 | Pass 8, Fail 2 | Fail 10/10 |
| reference arm, default threads | Pass 14/14 | Pass 14/14 | Pass 14/14 |

- The single-thread control is decisive: same binary, same
  machine, same cases — only the pool width changes, and the
  failures vanish entirely. Concurrency is a necessary condition
  for the failure.
- Heap fill does not rescue or systematically shift the verdicts:
  both fills leave the 64-bit cases at 10/10 Fail and the 32-bit
  case mixed. This is scheduling/order dependence, not
  heap-history dependence — a different mechanism from the
  uninit-74 class, and verdict (d) is excluded.
- The 64-bit cases fail more readily than the 32-bit case, and
  CI (4-core runners, pool of 4) passed all three in run 11 and
  failed them in run 13. Both observations are consistent with a
  contention window that grows with pool width and per-workgroup
  execution time; they are consistency checks, not the proof —
  the proof is the single-thread control.
- No Crash verdict occurred in any of the 62 repetitions.

## Which values differ on Fail

Census of all 384 failing element checks across the
multithreaded sim repetitions (from the `.qpa` error texts):

| shape | count | meaning |
|---|---|---|
| output slot still `0xcdcdcdcd…`, final `InOut` missing one op | 348 | an `idx` was never handed out (index counter lost increments): that invocation's op and output store never happened |
| an output equals the final `InOut` | 16 | duplicate `idx`: a third op on one element returned the post-both value, and its output store landed last |
| final `InOut` missing one op, both outputs written | 12 | the tested op itself lost an update (both ops loaded the same old value; one store overwrote the other) |
| both outputs equal (duplicated old value) | 6 | the tested op's loads interleaved before either store |
| mixed (unwritten + output = final) | 2 | both of the above in one element |

Failures concentrate at the top checker indices — index 13: 67,
14: 85, 15: 83, against 0: 4, 2: 2, 4: 1 — i.e. at `idx` 29–31
(and 13–15), the last values a lagging counter hands out.
Every observed shape is producible by load/store interleaving of
the shader's three AMOs; none is producible by an implementation
whose AMOs are atomic.

## The code path

- **Lowering (correct).** `lp_lgpu_nir.c:2043`
  (`nir_intrinsic_global_atomic`, CS only) emits an LLVM
  `atomicrmw` with `SequentiallyConsistent` ordering
  (`lp_lgpu_nir.c:2074`); the RISC-V backend lowers it to the
  A-extension AMO (`amoadd`/`amoor`/`amoxor`, `.w`/`.d`).
- **Execution (the defect).**
  `lp_lgpu_interp.c:969–1025`, opcode `0x2F`: for each active
  lane in lane order, `old = load_mem(...)`, compute,
  `store_mem(...)`. `load_mem` (`lp_lgpu_interp.c:87`) and
  `store_mem` (`lp_lgpu_interp.c:104`) are plain `memcpy` on the
  host pointer — no lock, no host atomic, nothing that makes the
  load/store pair indivisible against another interpreter
  instance running on another host thread. Within one warp the
  per-lane loop never yields mid-AMO, so within-warp and
  within-workgroup atomicity hold by construction.
- **Where the concurrency comes from.** The CS shim
  (`lp_lgpu_cs.c`, `lp_lgpu_cs_func`) executes one workgroup per
  call, single-threaded internally. But its caller,
  `cs_exec_fn` (`lp_state_cs.c:1694`), is the task body of
  llvmpipe's CS thread pool: `llvmpipe_launch_grid` queues the
  whole grid as `num_tasks` tasks (`lp_state_cs.c:1821–1828`),
  and the pool width is `screen->num_threads`
  (`lp_screen.c:995`, set from `LP_NUM_THREADS` / CPU count at
  `lp_screen.c:1087–1091`) — 16 on whss5, 4 on the CI runners.
  The 32 workgroups of these dispatches therefore run
  concurrently, each in its own interpreter instance, over one
  shared SSBO. SLM atomics are not exposed (SLM is per-workgroup
  and single-threaded); the exposure is exactly the
  global-memory, device-scope path.

## The Crash in the history is a different, already-fixed defect

In run 10 all three cases — in fact the entire
`*_compute_reference` atomic family, every op and width —
recorded Crash, among 5,788 sim-arm crashes suite-wide. Run 10
ran fork `eb11c30`, before the WS4 fix: buffer-reference cases
take their pointer from the `References` UBO, and the pre-WS4
translator mishandled the 64-bit `load_ubo` address form,
emitting a wild load that segfaulted the interpreter before any
atomic executed. WS4 (fork `69d5e73`) fixed the address form;
run 11 shows the whole family passing with zero crashes, and
the crash has not been reachable since — not in run 13 and not
in any of the 62 repetitions above. It does not share the
atomicity mechanism and needs no further work.

## Fix shape (described, not landed)

Give the interpreter's AMO the serialization domain the ISA
specifies. The minimal form: one process-wide mutex in
`lp_lgpu_interp.c` held around the AMO case's per-lane
load/compute/store loop. The model's AMOs already serialize
semantically ("lanes serialize in lane order", per the AMO
case's own comment); extending that serialization from the warp
to the device changes no modeled behavior, only removes the
host-level race. A lock-free alternative is host `__atomic_*`
RMW builtins on the 4/8-byte word for the global-memory path
(the SLM aperture is per-workgroup and needs no atomicity), but
the mutex is the smaller and obviously-correct change. Either
form is a fork change of a few lines, gated by the usual
regression set plus these three cases run multithreaded.

## Disposition for the held baseline commit `60a87ac`

**Push, with amended flag wording.** The three atomic entries
belong in `lgpu-sim-diverged.txt` — the divergence is real and
recorded as-run — but they are no longer "unstable": they are a
diagnosed defect with a named site and a known fix. Amend the
baseline header paragraph (and the run-12 note's framing, by
reference to this note) for the three atomic cases to read as
diagnosed debt — cross-workgroup AMO atomicity in the warp
interpreter, fix owed at `lp_lgpu_interp.c`'s AMO case — as a
small follow-up commit on top of `60a87ac`, then push both. Do
not hold the push for the fix itself: the ledger's job is to
record diagnosed debt, and the fix is separate fork work with
its own landing decision. The fourth entry (the query_pool
statistics case) was not part of this investigation; its
unstable flag stands as recorded.
