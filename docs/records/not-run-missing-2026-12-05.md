---
kind: landing
date: 2026-12-05
topic: not-run-missing
queue-id: none
blocks: []
supersedes: []
---

# NOT-RUN-MISSING in CI run 10 — cause proven, harness fixed

*2026-12-05. Run under investigation: CI run 10,
https://github.com/rain91508-cmd/lgpu/actions/runs/47447177381 —
89,421 of the 1,788,404 tranche cases (5.0%) had no result in
either arm, although all 20 shard jobs ran and 19 of them
uploaded results.*

## The proven cause: one whole shard's results never left its runner

- Regenerating the caselists locally from the same inputs CI
  used (mustpass + `groups.txt` + the same skip files,
  `--shards 20`) and comparing sets: the NOT-RUN-MISSING set is
  **exactly shard 0's caselist** — 89,421 of 89,421 cases, set
  equality, and shards 1–19 lost **zero** cases. Both arms are
  missing the identical set (`ref_results == sim_results ==
  1,698,983 == tranche − shard 0`). Because sharding is
  round-robin over the sorted tranche, one lost shard appears
  as a uniform ~5.0% of every in-scope group (e.g. pipeline:
  58,104 of 1,162,094).
- The ledger's first missing entry, `api.buffer.basic.max_size`,
  is simply tranche line 1 — the first case of the sorted
  tranche, hence shard 0's first case. Run locally for this
  investigation it passes on both arms; there is nothing
  case-specific about it.
- The shard-0 job record (GitHub API) completes the chain: the
  reference arm **completed** (23:33:37–23:51:02Z), the sim arm
  step then failed at 23:53:50Z with **exit code 143 (SIGTERM)**
  after 2m48s and no output, and the Diff, Upload and Post steps
  were all marked skipped at the same second — despite the
  upload step's `if: always()`. That is the signature of the
  **runner being terminated** (GitHub infrastructure): the
  service closed the job server-side, so no step ever ran again.
  No `results-shard-0` artifact exists; shards 1–19 uploaded
  ~1.14 MB each. Shard 0's finished reference results and its
  partial sim results died with the runner's disk.

## The rejected hypothesis: chunk-crash collateral

Two independent reasons. (1) The distribution is one whole
round-robin shard, not runs of ≤250 cases downstream of
crashing cases. (2) `run_arm.py` by construction emits a record
for every case of every chunk it processes (Crash when a chunk
produces no verdict for a case, after single-case isolation) —
chunk crashes cannot create missing records at all. Records can
only go missing when the process or the machine dies before the
results are uploaded.

## The fix

- `run_arm.py`: results are now emitted **as chunks complete**
  (`as_completed`), not in caselist order — a slow early chunk
  no longer holds finished results hostage in memory. A new
  **`--resume`** mode skips cases already recorded in the output
  file and appends exactly the un-run remainder, making recovery
  of a killed run a cheap re-run of the same command. Every
  no-verdict record now carries a **`note`** field with the
  precise reason (isolated re-run died / timed out / exited
  cleanly; chunk exited cleanly), instead of an unexplained
  Crash; the run summary reports `resumed_existing` and
  `no_verdict_noted`.
- Workflow: the reference results are uploaded **immediately
  after the reference arm** (`results-shard-<i>-ref`,
  `if: always()`), so a shard that dies during the sim arm no
  longer loses its completed reference arm; both arm steps now
  pass `--resume`. `aggregate.py`'s merge deduplicates by case
  (last copy wins) so the early and final artifacts coexist.
- What this does not claim: a terminated runner still loses
  whatever was never uploaded. The defences are that results
  now leave the runner as early as possible, that `--resume`
  makes a re-dispatched shard recover exactly its remainder,
  and that the ledger keeps failing loudly on any
  NOT-RUN-MISSING — which is how this loss was seen at all.

## Validation (whss5, 2026-12-05, local prefix ICD)

- **Chunk-crash isolation**: a 17-case list interleaving the
  two known sim crashers (`texture.filtering.2d.…nearest` ×2,
  `…linear`) among known cases, chunk-size 5, jobs 2. Reference
  arm: 17/17 records (16 Pass + 1 NotSupported;
  `api.buffer.basic.max_size` Pass). Sim arm: 17/17 records —
  the 3 crasher records are Crash with note `no verdict in
  isolated re-run (process died)`, every chunk-mate of a
  crasher holds its true verdict, decline attribution matches
  the 2026-12-04 smoke run exactly (atomic_barrier 1,
  copy_image_to_ssbo 1, subgroups.ballot 7, mesh draw 1), zero
  unattributed accounting lines.
- **Kill/resume**: 40 `texture.filtering.2d.formats` cases,
  sim arm, chunk-size 1, jobs 1. The runner was SIGSTOPped at
  24/40 records (count stable), then SIGTERM/SIGKILL. A second
  invocation with `--resume` reported `resumed_existing: 24`,
  ran only the remaining 16 cases, and the final file holds
  exactly 40 records — 40 unique cases, set-equal to the
  caselist, no duplicates.
- Environment note for local runs: the whss5 ICD is built
  against libc++; local `run_arm.py` invocations need the
  prebuilt LLVM's runtime dir
  (`/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu`)
  on `--ld-library-path` next to the prefix lib dir, or the ICD
  fails to load (`VK_ERROR_INCOMPATIBLE_DRIVER`). CI builds use
  libstdc++ and are unaffected.
