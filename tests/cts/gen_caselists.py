#!/usr/bin/env python3
"""Generate the LGPU CTS tranche caselists from the CTS mustpass list.

Inputs:
  --mustpass   vk-main.txt (the full Vulkan mustpass list, generated
               from the CTS checkout by ci/build_cts.sh the same way
               Mesa's container build does: the concatenation of the
               files named in external/vulkancts/mustpass/main/
               vk-default.txt).
  --groups     groups.txt (tranche group prefixes; see that file).
  --skips      zero or more skip files (Mesa deqp-runner format: one
               regex per line, '#' comments). Matching cases are
               curated out of the run lists; the ledger re-derives
               their SKIPPED-BY-CURATION classification from the same
               files, so generation and accounting cannot drift.

Outputs (into --outdir):
  tranche.txt        every in-tranche case (skips removed), sorted
  shard-<i>.txt      the tranche split into --shards round-robin
                     shards over the sorted list (deterministic;
                     round-robin mixes groups across shards so shard
                     runtimes stay balanced)
  summary.json       counts: mustpass total, per-group totals,
                     in-tranche, skipped-by-curation, per-shard sizes

The full mustpass list itself is an input to make_ledger.py, not an
output here: the ledger accounts for mustpass cases that are not in
the tranche as NOT-IN-SCOPE-YET.
"""

import argparse
import json
import os
import re
import sys


def load_groups(path):
    groups = []
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                groups.append(line)
    return groups


def load_skips(paths):
    """Returns [(source_name, compiled_regex)] with each file's
    patterns combined into one alternation (per-file attribution
    is preserved; matching stays fast over millions of cases)."""
    out = []
    for path in paths:
        name = os.path.basename(path)
        patterns = []
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#"):
                    patterns.append(line)
        if patterns:
            combined = re.compile(
                "|".join(f"(?:{p})" for p in patterns))
            out.append((name, combined))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mustpass", required=True)
    ap.add_argument("--groups", required=True)
    ap.add_argument("--skips", nargs="*", default=[])
    ap.add_argument("--shards", type=int, default=20)
    ap.add_argument("--outdir", required=True)
    args = ap.parse_args()

    groups = load_groups(args.groups)
    skips = load_skips(args.skips)

    with open(args.mustpass) as f:
        mustpass = [ln.strip() for ln in f if ln.strip()]

    per_group = {g: 0 for g in groups}
    tranche = []
    skipped = 0
    for case in mustpass:
        for g in groups:
            if case.startswith(g):
                per_group[g] += 1
                if any(rx.search(case) for _, rx in skips):
                    skipped += 1
                else:
                    tranche.append(case)
                break

    tranche.sort()
    os.makedirs(args.outdir, exist_ok=True)
    with open(os.path.join(args.outdir, "tranche.txt"), "w") as f:
        f.write("\n".join(tranche) + "\n")

    shard_sizes = []
    for i in range(args.shards):
        shard = tranche[i::args.shards]
        shard_sizes.append(len(shard))
        with open(os.path.join(args.outdir, f"shard-{i}.txt"), "w") as f:
            f.write("\n".join(shard) + "\n")

    summary = {
        "mustpass_total": len(mustpass),
        "per_group_total": per_group,
        "in_tranche_before_skips": len(tranche) + skipped,
        "skipped_by_curation": skipped,
        "tranche_cases": len(tranche),
        "shards": args.shards,
        "shard_sizes": shard_sizes,
    }
    with open(os.path.join(args.outdir, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2, sort_keys=True)
    print(json.dumps(summary, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
