# tests/cts — LGPU↔Lavapipe alignment suite (Phase 1)

Phase 1 of the alignment program (see `docs/LGPU_CTS_Phase1.md`
for the design and `docs/studies/LGPU_Test_Suite_Research.md` for
the research it stands on). In one paragraph: VK-GL-CTS's
`deqp-vk` runs against the Mesa fork's Lavapipe ICD in two arms —
**reference** (`LGPU_REF_SFU=1`, `LGPU_SIM` off: stock Lavapipe
behaviour with the LGPU contract SFU math) and **sim**
(`LGPU_REF_SFU=1`, `LGPU_SIM=1`: shaders routed through the Xlgpu
translator and the C warp interpreter). Sim verdicts must match
the reference arm case by case; translator declines are counted
per case and recorded, so a pass that secretly ran on the native
fallback is visible as what it is.

Governing rulings (user, 2026-12-04):

- **Decline policy**: declines are counted per group and recorded
  in the baselines from the first run; a group goes strict (any
  new decline fails the run) when it reaches zero declines.
- **Judging standard**: the local A/B verdict-differential above,
  with deqp-runner semantics — an unexpected result in either
  direction (against the baselines) fails.
- **Scope**: the tranche in `groups.txt` (subset-relevant groups
  first). The terminal goal is *pass all tests Lavapipe can
  pass*: the target set is exactly the cases the reference arm
  passes, and baseline fail/decline entries are a debt ledger,
  not permanent state.
- **Documentation**: what's not run is documented, with reasons,
  in the coverage ledger (`make_ledger.py`): every mustpass case
  is classified exactly once (PASS-ON-LGPU, PASS-VIA-FALLBACK,
  DIVERGED, REFERENCE-FAILS, UNSUPPORTED-FEATURE,
  SKIPPED-BY-CURATION, NOT-IN-SCOPE-YET, NOT-RUN-MISSING) and the
  classes sum to the mustpass total.

## Layout

| File | Role |
|---|---|
| `groups.txt` | The tranche: dEQP-VK group prefixes in scope |
| `gen_caselists.py` | mustpass + groups + skips → tranche list and per-shard lists |
| `run_arm.py` | Run one arm over a caselist → `results.jsonl` (verdicts from the .qpa; per-case LGPU-ACCT translated/declined counts in the sim arm) |
| `diff_arms.py` | Ref-vs-baselines and sim-vs-ref differentials with either-direction-fails semantics (`--gate ref|all|none`) |
| `make_ledger.py` | Full-run results → the coverage ledger (markdown + per-case companion file) |
| `aggregate.py` | CI aggregation: merge shard results, full diff, ledger, proposed baselines |
| `baselines/` | Mesa's lvp curation (priors, verbatim) + LGPU-owned baselines — see `baselines/README.md` |
| `ci/fetch_cts.sh` | Fetch VK-GL-CTS at the `third_party/PINS.yaml` pin (CI form of `tools/fetch_deps.py`) |
| `ci/build_cts.sh` | Build `deqp-vk` from a CTS checkout + assemble `mustpass/vk-main.txt` |
| `ci/build_mesa.sh` | Build the fork's Lavapipe ICD for CI (the LLVM tarball's clang + official LLVM 20.1.8 tarball) |
| `runs/` | Recorded run notes (smoke runs, first CI run) |

## Why not deqp-runner itself

The research recommended adopting Mesa's harness, deqp-runner.
It is a Rust binary and whss5 has no Rust toolchain; rather than
add a toolchain (and a second pin) for a tool whose core value is
its *semantics*, those semantics are implemented here in Python:
baseline comparison in both directions (`diff_arms.py`), skip and
flake lists in Mesa's formats, per-case verdicts from the .qpa.
Two deliberate differences: deqp-runner retries unexpected
failures in-run to detect flakes, while this harness consults
Mesa's recorded flakes list instead; and deqp-runner's
process-level crash isolation is replaced by chunk re-runs —
when a chunk process dies, its unresolved cases are re-run one
per process so the crasher is identified exactly (`run_arm.py`).

## Running locally (whss5)

Prerequisites: the fork built and installed (the LGPU-ACCT
accounting is in `lp_lgpu_nir.c`; any build with `LGPU_ACCT`
support works), and a CTS build:

```sh
python3 tools/fetch_deps.py            # VK-GL-CTS sibling checkout
tests/cts/ci/build_cts.sh /Local/chenpeng/VK-GL-CTS \
    /Local/chenpeng/VK-GL-CTS-build    # deqp-vk + mustpass

python3 tests/cts/gen_caselists.py \
  --mustpass /Local/chenpeng/VK-GL-CTS-build/mustpass/vk-main.txt \
  --groups tests/cts/groups.txt \
  --skips tests/cts/baselines/mesa-lvp-skips.txt \
          tests/cts/baselines/lgpu-skips.txt \
  --outdir /tmp/caselists

DEQP=/Local/chenpeng/VK-GL-CTS-build/external/vulkancts/modules/vulkan/deqp-vk
ICD=/Local/chenpeng/mesa-lgpu-build/prefix/share/vulkan/icd.d/lvp_icd.x86_64.json
LIB=/Local/chenpeng/mesa-lgpu-build/prefix/lib/x86_64-linux-gnu

python3 tests/cts/run_arm.py --arm ref --caselist /tmp/caselists/tranche.txt \
  --deqp-vk $DEQP --cts-build-dir /Local/chenpeng/VK-GL-CTS-build \
  --icd $ICD --ld-library-path $LIB \
  --out /tmp/ref.jsonl --workdir /tmp/run-ref
python3 tests/cts/run_arm.py --arm sim --caselist /tmp/caselists/tranche.txt \
  --deqp-vk $DEQP --cts-build-dir /Local/chenpeng/VK-GL-CTS-build \
  --icd $ICD --ld-library-path $LIB \
  --out /tmp/sim.jsonl --workdir /tmp/run-sim

python3 tests/cts/diff_arms.py --ref /tmp/ref.jsonl --sim /tmp/sim.jsonl \
  --baselines tests/cts/baselines --out-prefix /tmp/diff --gate ref
```

The full tranche is *not* run on whss5 — that is what the GitHub
CI workflow (`.github/workflows/cts-phase1.yml`, 20 shards) is
for. Local runs are smoke-scale.

## Reading results

- `results.jsonl`: one record per case — canonical verdict
  (Pass/Fail/Crash/Timeout/NotSupported; dEQP's QualityWarning,
  CompatibilityWarning and Waiver canonicalise to Pass), plus
  translated/declined counts (sim arm).
- `diff.json`: `ref_unexpected` (reference results Mesa's
  curation did not predict — the shard-gating signal),
  `ref_flaky`, `sim_diverged_unrecorded`, `decline_drift`,
  `strict_violations`, and per-group decline totals.
- The **coverage ledger** is the run's headline document: it
  classifies every mustpass case, enumerates the DIVERGED and
  PASS-VIA-FALLBACK (declined) cases in full, and accounts for
  everything not run by reason. A full run's ledger is checked
  into `docs/` (see `docs/LGPU_CTS_Phase1.md`).
