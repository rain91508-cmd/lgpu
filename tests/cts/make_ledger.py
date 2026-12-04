#!/usr/bin/env python3
"""Generate the coverage ledger for a full CTS Phase-1 run.

The ledger is the program's documentation of what was NOT run, and
why (user requirement, 2026-12-04). Every case in the CTS mustpass
list receives exactly one primary classification, so the classes
sum to the mustpass total — the script asserts this and fails if
the accounting does not close.

Classifications, in the order they are decided:

  NOT-IN-SCOPE-YET     the case's group is not in the tranche
                       (groups.txt). Sequencing, not a failure.
  SKIPPED-BY-CURATION  the case matches a skip regex (Mesa's
                       lvp-skips.txt or the LGPU-owned lgpu-skips.txt)
                       and was therefore never executed.
  NOT-RUN-MISSING      in the tranche, not skipped, but no result
                       was recorded. A harness/CI error — a full
                       run must have zero of these.
  UNSUPPORTED-FEATURE  the reference arm reported NotSupported:
                       Lavapipe itself does not support what the
                       case needs, so the case is outside the
                       target set by definition.
  REFERENCE-FAILS      the reference arm reported Fail/Crash/
                       Timeout: Lavapipe cannot pass it, so it is
                       outside the target set ("pass all tests
                       Lavapipe can pass") — documented, not debt.
  DIVERGED             reference Pass, sim verdict != Pass. Debt:
                       the model disagrees with Lavapipe on a case
                       Lavapipe passes.
  PASS-VIA-FALLBACK    reference Pass, sim Pass, but >= 1 shader
                       translation declined and the case executed on
                       the native fallback. Debt of the DECLINED
                       class: the case did not run on LGPU.
  PASS-ON-LGPU         reference Pass, sim Pass, zero declines:
                       the case ran on the LGPU path and agrees
                       with Lavapipe.

Outputs:
  --out          the ledger (markdown): metadata, summary table,
                 per-group table, and the full enumerated DIVERGED
                 and PASS-VIA-FALLBACK lists (the actionable debt).
  --cases-out    every mustpass case with its classification
                 (tab-separated), the complete enumeration for the
                 remaining classes.

--meta is a JSON file with run metadata (date, mesa commit, CTS
commit, workflow run URL) printed into the ledger header.
"""

import argparse
import json
import os
import re
import sys

CLASSES = [
    "PASS-ON-LGPU",
    "PASS-VIA-FALLBACK",
    "DIVERGED",
    "REFERENCE-FAILS",
    "UNSUPPORTED-FEATURE",
    "SKIPPED-BY-CURATION",
    "NOT-IN-SCOPE-YET",
    "NOT-RUN-MISSING",
]


def load_groups(path):
    groups = []
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                groups.append(line)
    return groups


def load_skips(paths):
    """[(source_name, combined_regex)] — each file's patterns in
    one alternation, so per-file attribution survives but matching
    millions of cases stays fast."""
    out = []
    for path in paths:
        if not os.path.exists(path):
            continue
        name = os.path.basename(path)
        patterns = []
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#"):
                    patterns.append(line)
        if patterns:
            out.append((name, re.compile(
                "|".join(f"(?:{p})" for p in patterns))))
    return out


def load_results(paths):
    ref, sim = {}, {}
    for path in paths:
        with open(path) as f:
            for line in f:
                line = line.strip()
                if not line:
                    continue
                r = json.loads(line)
                (ref if r["arm"] == "ref" else sim)[r["case"]] = r
    return ref, sim


def ledger_group(case, groups):
    """The tranche prefix the case belongs to, else its top-level
    dEQP-VK.<group> component."""
    for g in groups:
        if case.startswith(g):
            return g.rstrip(".")
    parts = case.split(".")
    return ".".join(parts[:2]) if len(parts) >= 2 else case


def classify(case, groups, skips, ref, sim):
    in_scope = any(case.startswith(g) for g in groups)
    if not in_scope:
        return "NOT-IN-SCOPE-YET", ""
    for name, rx in skips:
        if rx.search(case):
            return "SKIPPED-BY-CURATION", name
    r = ref.get(case)
    if r is None:
        return "NOT-RUN-MISSING", "no reference result"
    if r["verdict"] == "NotSupported":
        return "UNSUPPORTED-FEATURE", ""
    if r["verdict"] != "Pass":
        return "REFERENCE-FAILS", r["verdict"]
    s = sim.get(case)
    if s is None:
        return "NOT-RUN-MISSING", "no sim result"
    if s["verdict"] != "Pass":
        return "DIVERGED", f"sim={s['verdict']}"
    if s.get("declined", 0):
        return "PASS-VIA-FALLBACK", f"declined={s['declined']}"
    return "PASS-ON-LGPU", ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mustpass", required=True)
    ap.add_argument("--groups", required=True)
    ap.add_argument("--skips", nargs="*", default=[])
    ap.add_argument("--results", nargs="+", required=True)
    ap.add_argument("--meta")
    ap.add_argument("--out", required=True)
    ap.add_argument("--cases-out", required=True)
    args = ap.parse_args()

    groups = load_groups(args.groups)
    skips = load_skips(args.skips)
    ref, sim = load_results(args.results)
    meta = {}
    if args.meta:
        with open(args.meta) as f:
            meta = json.load(f)

    with open(args.mustpass) as f:
        mustpass = [ln.strip() for ln in f if ln.strip()]

    counts = {c: 0 for c in CLASSES}
    per_group = {}
    detail = {}
    rows = []
    for case in mustpass:
        cls, note = classify(case, groups, skips, ref, sim)
        counts[cls] += 1
        g = ledger_group(case, groups)
        pg = per_group.setdefault(g, {c: 0 for c in CLASSES})
        pg[cls] += 1
        pg["total"] = pg.get("total", 0) + 1
        rows.append((case, cls, note))
        if cls in ("DIVERGED", "PASS-VIA-FALLBACK"):
            detail.setdefault(cls, []).append((case, note))

    total = sum(counts.values())
    assert total == len(mustpass), \
        f"accounting does not close: {total} != {len(mustpass)}"

    with open(args.cases_out, "w") as f:
        for case, cls, note in rows:
            f.write(f"{case}\t{cls}\t{note}\n")

    with open(args.out, "w") as f:
        w = f.write
        w("# LGPU CTS coverage ledger\n\n")
        for k in sorted(meta):
            w(f"- {k}: {meta[k]}\n")
        w("\nEvery mustpass case has exactly one classification; "
          "the classes sum to the mustpass total "
          f"({total}). PASS-ON-LGPU is the only class that counts "
          "as aligned coverage: the case ran on the LGPU path and "
          "agrees with Lavapipe. PASS-VIA-FALLBACK and DIVERGED are "
          "the debt ledger; REFERENCE-FAILS and UNSUPPORTED-FEATURE "
          "are outside the target set by definition (Lavapipe "
          "cannot pass them); SKIPPED-BY-CURATION and "
          "NOT-IN-SCOPE-YET document what was not run, and why.\n\n")
        w("## Summary\n\n| class | cases | share |\n|---|---:|---:|\n")
        for c in CLASSES:
            w(f"| {c} | {counts[c]} | "
              f"{100.0 * counts[c] / total:.2f}% |\n")
        w(f"| **total** | **{total}** | 100% |\n\n")
        w("## Per group\n\n| group | total | " +
          " | ".join(CLASSES) + " |\n|---|---:|" +
          "---:|" * len(CLASSES) + "\n")
        for g in sorted(per_group):
            pg = per_group[g]
            w(f"| {g} | {pg['total']} | " +
              " | ".join(str(pg[c]) for c in CLASSES) + " |\n")
        for cls in ("DIVERGED", "PASS-VIA-FALLBACK"):
            entries = detail.get(cls, [])
            w(f"\n## {cls} — enumerated ({len(entries)})\n\n")
            for case, note in entries:
                w(f"- `{case}` ({note})\n")
        w("\nThe full per-case enumeration for all classes is in "
          "the companion cases file produced with this ledger.\n")

    print(json.dumps(counts, indent=2, sort_keys=True))
    return 1 if counts["NOT-RUN-MISSING"] else 0


if __name__ == "__main__":
    sys.exit(main())
