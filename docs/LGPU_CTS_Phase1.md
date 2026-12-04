# LGPU CTS Phase 1 — the Lavapipe alignment suite

*Phase-1 design and record, 2026-12-04. Research:
`docs/studies/LGPU_Test_Suite_Research.md`. Harness:
`tests/cts/` (start with `tests/cts/README.md`). This document
records what was built, the decisions it embodies, and how the
first run is seeded.*

## 1. What Phase 1 is

A comprehensive alignment suite for the one LGPU layer an
off-the-shelf suite can drive: **L1, the Mesa fork's Lavapipe
ICD with the LGPU sim path** (`LGPU_SIM=1` routes fragment /
vertex / compute shading through the Xlgpu translator and the C
warp interpreter inside llvmpipe). The suite is VK-GL-CTS's
`deqp-vk`, run in two arms against the *same* ICD build:

| Arm | Environment | Meaning |
|---|---|---|
| reference | `LGPU_REF_SFU=1`, `LGPU_SIM` off | Stock Lavapipe behaviour, with shader math on the LGPU contract SFU (D-ISA-12) |
| sim | `LGPU_REF_SFU=1`, `LGPU_SIM=1`, `LGPU_ACCT=1` | The LGPU shader path |

Both arms set `MESA_SHADER_CACHE_DISABLE=true` (a warm disk
cache would skip translations and make decline counts depend on
run history). L2 (the block model) cannot be driven by any
Vulkan suite — it has no ICD frontend — and keeps growing
workload-by-workload as before; L3's directed checkers are
unchanged.

## 2. The rulings it implements

All user rulings, 2026-12-04:

1. **Decline policy (a) — count now, strict per group later.**
   The fork's translator previously logged declines only as
   `LGPU_DEBUG` stderr text. It now emits machine-readable
   accounting under `LGPU_ACCT` (§3), the harness attributes
   every event to the test case that was executing, and
   per-case decline counts are checked against
   `tests/cts/baselines/lgpu-declines.txt`. A group enters
   `strict-groups.txt` when its declines reach zero; any later
   decline there fails the run.
2. **Judging standard (a) — local A/B verdict-differential.**
   Sim verdicts must equal reference verdicts case by case,
   modulo the LGPU-owned baselines; an unexpected result in
   *either* direction fails (deqp-runner semantics, implemented
   in `tests/cts/diff_arms.py` — see the README there for why
   deqp-runner itself is not built). The reference arm runs the
   `LGPU_REF_SFU=1` build so both arms share the pinned SFU
   math: the differential measures the translator/interpreter,
   not the sanctioned SFU distance.
3. **Scope (a) + terminal goal.** The first tranche
   (`tests/cts/groups.txt`) is the subset-relevant groups:
   `api`, `image`, `texture`, `pipeline` (incl. the blend and
   derivative groups), `fragment_operations`, `glsl`,
   `compute`, `draw`, `query_pool`. The terminal goal is
   **pass all tests Lavapipe can pass**: the target set is
   exactly the cases the reference arm passes. Baseline
   fail/decline entries are a debt ledger to be retired as the
   subset grows — groups enter the tranche, declines are driven
   to zero and made strict, divergences are fixed — not a
   permanent acceptable state.
4. **Documentation of the not-run.** Every full run produces a
   coverage ledger (`tests/cts/make_ledger.py`) classifying
   *every* mustpass case exactly once: PASS-ON-LGPU,
   PASS-VIA-FALLBACK (ran, but on the native fallback after a
   decline), DIVERGED, REFERENCE-FAILS and UNSUPPORTED-FEATURE
   (both outside the target set by definition), SKIPPED-BY-
   CURATION (Mesa's or our skip lists, reason carried),
   NOT-IN-SCOPE-YET, and NOT-RUN-MISSING (a harness error; a
   full run must have zero). The classes sum to the mustpass
   total — the ledger asserts it. DIVERGED and
   PASS-VIA-FALLBACK cases are enumerated in full in the
   ledger; all classes are enumerated in its per-case companion
   file. Full-run ledgers are checked into `docs/` next to
   this file.

## 3. Decline accounting in the fork

`lp_lgpu_translate_nir()` is the translator's single entry
point (callers: fragment, vertex-via-FS-variant, and compute
variant creation). Under `LGPU_ACCT` it emits exactly one line
per attempt to stderr:

```
LGPU-ACCT translated stage=<FS|CS|VS> words=<n>
LGPU-ACCT declined stage=<FS|CS|VS> kind=<xlate|codegen|internal>
```

`kind=xlate` is the ordinary decline (the NIR translator set a
fail reason — the reason text stays in the human `LGPU_DEBUG`
line); `kind=codegen` covers the previously *silent* path where
translation succeeded but RISC-V code generation returned no
program; `kind=internal` covers attempts that never reached
translation (NULL shader, failed NIR clone). When `LGPU_ACCT`
is unset there is no output and no behaviour change — the patch
adds emissions on existing outcome paths only, and changes no
translation result. The harness merges deqp-vk's stdout and
stderr into one stream; dEQP prints `Test case '<case>'..` at
case entry, and translation happens synchronously inside the
case, so each accounting line attributes to exactly one case
(the smoke runs in `tests/cts/runs/` demonstrate this,
including a declining case).

## 4. The CTS pin

VK-GL-CTS is a sibling checkout (`/Local/chenpeng/VK-GL-CTS`),
never vendored, pinned in `third_party/PINS.yaml` and fetched
by `tools/fetch_deps.py` (CI: `tests/cts/ci/fetch_cts.sh`).
The version is **Mesa 26.3.1's own CI pin for Lavapipe**, from
the fork's `.gitlab-ci/container/build-deqp.sh`:
`DEQP_VK_VERSION=1.4.6.2` — the `vulkan-cts-1.4.6.2` release
tag, commit `f6a29701220f34dd1407513bfe80d74ca7b392ce` — with
the four `vk_cts_commits_to_backport` commits applied on top
by `git am`, in Mesa's order, with Mesa CI's committer identity
and epoch date, exactly as Mesa's test-vk container builds it.
Post-backport HEAD: `30a800ba789f…` (reproducible). The checkout
is shallow (depth 1 at the tag); the CTS's own
`external/fetch_sources.py` fetches its external sources at
build time. `DEQP_TARGET=vulkan_headless` in both the whss5
and CI builds: with the default target, the CTS Linux
platform only gains its Vulkan platform when X11/Wayland
development packages are present, and silently falls back to
a platform with no Vulkan support otherwise (found in the
smoke runs; see `tests/cts/runs/smoke-2026-12-04.md`). WSI
cases are not in the tranche, and both arms share the one
deqp-vk build, so the choice does not affect the Phase-1
differential.

## 5. CI shape

`.github/workflows/cts-phase1.yml`, `workflow_dispatch` only:

- **build-mesa** — checks out the fork (`lgpu-sim`), downloads
  the official **LLVM 20.1.8** Linux-X64 release tarball
  (cached; it is the same LLVM version the whss5 build uses,
  and the official release carries the RISC-V target the
  translator's code generation requires), installs stock
  Ubuntu build deps, and builds the ICD with the tarball's
  own clang via `tests/cts/ci/build_mesa.sh` — the meson
  option set of the whss5 reference build (llvmpipe + swrast
  only, static LLVM, release). ccache is cached across runs.
  The compiler matches whss5 (the same clang 20.1.8; the
  standard library differs — libc++ there, libstdc++ in CI),
  and both arms in CI come from the CI build either way, so
  the differential is unaffected. Clang is also load-bearing
  for the link: its linker reads the LLVM release archives
  that GNU ld rejects (see the workflow's build-mesa step).
- **build-cts** — fetches the CTS at the pin, builds `deqp-vk`
  (ccache-cached), generates the tranche caselists and the 20
  shard lists.
- **shard ×20** — each shard downloads both artifacts, runs its
  cases on both arms, diffs against the committed baselines,
  and uploads its results (always, even on failure).
- **aggregate** — merges all shards, runs the full diff, builds
  the coverage ledger and the *proposed* baselines from the
  run's actuals, and uploads them. Proposed baselines are
  review input; nothing is recorded into `baselines/`
  automatically.

## 6. First-run seeding semantics

The committed baselines at Phase-1 landing are *expected-state*
files: Mesa's `lvp-fails/skips/flakes` (copied verbatim into
`tests/cts/baselines/mesa-lvp-*.txt`) are the prior for the
reference arm; the LGPU-owned files start empty. Consequently,
with the workflow's default `gate=ref`:

- a shard **fails** iff the reference arm produces a result
  Mesa's curation did not predict (in either direction) — the
  reference arm is green-by-expectation, so a red shard means
  our build or environment genuinely differs from Mesa's
  recorded Lavapipe;
- sim divergences and decline counts **do not** fail the first
  run — with empty LGPU baselines they would make it
  red-by-construction and bury the signal. They surface in the
  aggregate ledger as the first true differential, and the
  aggregate job additionally emits them as proposed baselines
  for review and recording.

Once the first run's actuals are recorded into
`lgpu-sim-diverged.txt` / `lgpu-declines.txt` (and any
reference-arm surprises into `lgpu-ref-fails.txt`), the gate
flips to `all` and every unrecorded difference fails — the
steady state the rulings describe. Groups then ratchet into
`strict-groups.txt` as their declines reach zero.

## 7. Known limitations of Phase 1

- SIM-on execution goes through a scalar C warp interpreter;
  shader-heavy cases are far slower than native. The tranche is
  sized for 20 CI shards; whss5 runs are smoke-scale only.
- dEQP judges with spec tolerances, so verdict equality is a
  coarser alignment claim than the repo's md5 gates — it is
  the right granularity for a ~10⁵-case suite, and the L2/L3
  bit-exact gates remain the sharp instrument underneath it.
- Flake handling consults Mesa's recorded flakes list; the
  harness does not re-run unexpected failures in-run the way
  deqp-runner does.
- The reference priors are Mesa's CI results on Mesa's
  container build. Environment differences (compiler, WSI
  detection, CPU features) can legitimately move individual
  cases; the first run's reference-arm surprises are exactly
  what `lgpu-ref-fails.txt` exists to record with reasons.
