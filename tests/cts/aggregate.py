#!/usr/bin/env python3
"""Aggregate a full CTS Phase-1 CI run from its shard results.

  aggregate.py --shard-results <dir> --mustpass vk-main.txt \
               --groups groups.txt --baselines <dir> \
               --outdir <dir> --gate ref|all [--meta k=v ...]

The shard-results directory holds one subdirectory per shard
artifact (results-shard-<i>/), each with results-ref.jsonl,
results-sim.jsonl and diff.json as uploaded by the shard jobs.
A shard also uploads an early results-shard-<i>-ref/ artifact
(reference arm only) as soon as its reference arm finishes, so a
shard job that dies later cannot take the completed reference
results with it; the merge deduplicates by case, last copy wins.

Produces in --outdir:
  all-ref.jsonl / all-sim.jsonl   merged arm results
  full-diff.json                  diff_arms.py over the merged set
  coverage-ledger.md              the coverage ledger (what was
                                  not run, and why) — see
                                  make_ledger.py for the classes
  coverage-ledger-cases.txt       per-case classifications
  lgpu-sim-diverged.proposed.txt  proposed baseline updates from
  lgpu-declines.proposed.txt      this run's actuals, for review —
  lgpu-ref-fails.proposed.txt     nothing is recorded into
                                  baselines/ automatically

Exit status: 1 if the ledger accounting has NOT-RUN-MISSING cases
(a harness/CI error), or if the gate is violated — gate=ref: any
shard reported a reference-arm result Mesa's curation did not
predict; gate=all: additionally any unrecorded sim divergence,
decline drift, or strict-group violation in the full diff.
"""

import argparse
import glob
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def merge(pattern, out_path):
    recs = {}
    for path in sorted(glob.glob(pattern)):
        with open(path) as f:
            for line in f:
                if line.strip():
                    recs[json.loads(line)["case"]] = line
    with open(out_path, "w") as out:
        for case in sorted(recs):
            out.write(recs[case])
    return len(recs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shard-results", required=True)
    ap.add_argument("--mustpass", required=True)
    ap.add_argument("--groups", required=True)
    ap.add_argument("--baselines", required=True)
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--gate", choices=["ref", "all"], default="ref")
    ap.add_argument("--meta", nargs="*", default=[])
    args = ap.parse_args()
    os.makedirs(args.outdir, exist_ok=True)

    ref_path = os.path.join(args.outdir, "all-ref.jsonl")
    sim_path = os.path.join(args.outdir, "all-sim.jsonl")
    n_ref = merge(os.path.join(args.shard_results, "*",
                               "results-ref.jsonl"), ref_path)
    n_sim = merge(os.path.join(args.shard_results, "*",
                               "results-sim.jsonl"), sim_path)
    print(f"merged {n_ref} ref results, {n_sim} sim results")

    # Per-shard ref-unexpected findings (the gate=ref signal).
    shard_ref_unexpected = []
    for path in sorted(glob.glob(os.path.join(
            args.shard_results, "*", "diff.json"))):
        with open(path) as f:
            d = json.load(f)
        for entry in d.get("ref_unexpected", []):
            shard_ref_unexpected.append(
                {"shard": os.path.basename(os.path.dirname(path)),
                 **entry})

    # Full diff over the merged results (report mode).
    r = subprocess.run(
        [sys.executable, os.path.join(HERE, "diff_arms.py"),
         "--ref", ref_path, "--sim", sim_path,
         "--baselines", args.baselines,
         "--out-prefix", os.path.join(args.outdir, "full-diff"),
         "--gate", "none"],
        capture_output=True, text=True)
    print(r.stdout, end="")
    if r.returncode != 0:
        print(r.stderr, file=sys.stderr)
        return 2
    with open(os.path.join(args.outdir, "full-diff.json")) as f:
        full_diff = json.load(f)

    # Coverage ledger.
    meta = {"date": subprocess.run(
        ["date", "-u", "+%Y-%m-%dT%H:%M:%SZ"],
        capture_output=True, text=True).stdout.strip()}
    for kv in args.meta:
        k, _, v = kv.partition("=")
        meta[k] = v
    meta_path = os.path.join(args.outdir, "meta.json")
    with open(meta_path, "w") as f:
        json.dump(meta, f, indent=2, sort_keys=True)
    skips = [os.path.join(args.baselines, "mesa-lvp-skips.txt"),
             os.path.join(args.baselines, "lgpu-skips.txt")]
    ledger_out = os.path.join(args.outdir, "coverage-ledger.md")
    cases_out = os.path.join(args.outdir, "coverage-ledger-cases.txt")
    r = subprocess.run(
        [sys.executable, os.path.join(HERE, "make_ledger.py"),
         "--mustpass", args.mustpass,
         "--groups", args.groups,
         "--skips", *skips,
         "--results", ref_path, sim_path,
         "--meta", meta_path,
         "--out", ledger_out,
         "--cases-out", cases_out],
        capture_output=True, text=True)
    print(r.stdout, end="")
    ledger_counts = json.loads(r.stdout) if r.stdout.strip() else {}
    missing = ledger_counts.get("NOT-RUN-MISSING", 0)

    # Proposed baselines from this run's actuals.
    ref, sim = {}, {}
    for path, dst in ((ref_path, ref), (sim_path, sim)):
        with open(path) as f:
            for line in f:
                if line.strip():
                    rec = json.loads(line)
                    dst[rec["case"]] = rec
    with open(os.path.join(args.outdir,
                           "lgpu-sim-diverged.proposed.txt"),
              "w") as f:
        f.write("# Proposed by aggregate.py from this run's actuals. "
                "Review, then record into baselines/.\n")
        for case in sorted(sim):
            if case in ref and ref[case]["verdict"] != sim[case][
                    "verdict"]:
                f.write(f"{case},{ref[case]['verdict']},"
                        f"{sim[case]['verdict']}\n")
    with open(os.path.join(args.outdir,
                           "lgpu-declines.proposed.txt"), "w") as f:
        f.write("# Proposed by aggregate.py from this run's actuals. "
                "Review, then record into baselines/.\n")
        for case in sorted(sim):
            if sim[case].get("declined", 0):
                f.write(f"{case},{sim[case]['declined']}\n")
    with open(os.path.join(args.outdir,
                           "lgpu-ref-fails.proposed.txt"), "w") as f:
        f.write("# Proposed by aggregate.py: reference-arm results "
                "Mesa's curation did not predict. Review, then "
                "record into baselines/.\n")
        for entry in shard_ref_unexpected:
            f.write(f"{entry['case']},{entry['actual']}\n")

    summary = {
        "ref_results": n_ref,
        "sim_results": n_sim,
        "shard_ref_unexpected": len(shard_ref_unexpected),
        "ledger_counts": ledger_counts,
        "gate": args.gate,
    }
    with open(os.path.join(args.outdir, "aggregate-summary.json"),
              "w") as f:
        json.dump(summary, f, indent=2, sort_keys=True)
    print(json.dumps(summary, indent=2, sort_keys=True))

    step_summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if step_summary:
        with open(ledger_out) as f:
            head = "".join(f.readlines()[:60])
        with open(step_summary, "a") as f:
            f.write("## CTS Phase 1 — coverage ledger (head)\n\n")
            f.write(head)

    fail = False
    if missing:
        print(f"FAIL: {missing} cases NOT-RUN-MISSING", file=sys.stderr)
        fail = True
    if shard_ref_unexpected:
        print(f"FAIL (gate={args.gate}): "
              f"{len(shard_ref_unexpected)} reference-arm results "
              f"were not predicted by Mesa's curation",
              file=sys.stderr)
        fail = True
    if args.gate == "all" and (
            full_diff["sim_diverged_unrecorded"]
            or full_diff["decline_drift"]
            or full_diff["strict_violations"]):
        print("FAIL (gate=all): unrecorded sim divergences, decline "
              "drift, or strict violations present", file=sys.stderr)
        fail = True
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
