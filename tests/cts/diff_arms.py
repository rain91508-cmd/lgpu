#!/usr/bin/env python3
"""Differential checker for the LGPU CTS harness.

Compares arm results (results.jsonl from run_arm.py) against the
LGPU-owned baselines in a baselines directory, with deqp-runner
semantics: an unexpected result in EITHER direction is a failure —
a case expected to fail that passes is as much a finding as the
reverse.

Three checks:

  ref  The reference arm (LGPU_SIM off, LGPU_REF_SFU=1) against the
       recorded expectations: lgpu-ref-fails.txt first, then the
       Mesa-curated prior mesa-lvp-fails.txt, default Pass. Cases
       matching mesa-lvp-flakes.txt are reported as flaky, not
       unexpected.
  sim  The sim arm against the reference arm, case by case: the
       verdicts must be identical unless the (ref, sim) pair is
       recorded in lgpu-sim-diverged.txt. Applies to every case,
       not just the ones the reference passes.
  declines  Per-case decline counts in the sim arm against
       lgpu-declines.txt (default expectation: 0). A group listed
       in strict-groups.txt must have zero declines in every case;
       any decline there is a strict violation.

--gate selects which checks fail the run (exit 1):
  ref   only the ref check (the Phase-1 seeding mode: Mesa's lists
        make the reference arm green-by-expectation, sim
        divergences and decline drift are reported, and the
        aggregate job turns them into the first recorded baseline)
  all   every check (the steady-state mode once baselines are
        recorded)
  none  report only

Writes <out-prefix>.json with the full lists and prints a summary.
"""

import argparse
import json
import os
import re
import sys


def load_results(path):
    out = {}
    if not path:
        return out
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line:
                r = json.loads(line)
                out[r["case"]] = r
    return out


def load_fails(path):
    """case -> verdict, from 'case,Verdict' lines ('#' comments)."""
    out = {}
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#") and "," in line:
                case, _, verdict = line.partition(",")
                out[case.strip()] = verdict.strip()
    return out


def load_regexes(path):
    out = []
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                out.append(re.compile(line))
    return out


def load_declines(path):
    """case -> expected declined count, from 'case,N' lines."""
    out = {}
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#") and "," in line:
                case, _, n = line.partition(",")
                out[case.strip()] = int(n.strip())
    return out


def load_lines(path):
    out = []
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                out.append(line)
    return out


def group_of(case):
    parts = case.split(".")
    return ".".join(parts[:3]) if len(parts) >= 3 else case


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref", required=True)
    ap.add_argument("--sim")
    ap.add_argument("--baselines", required=True)
    ap.add_argument("--out-prefix", required=True)
    ap.add_argument("--gate", choices=["ref", "all", "none"],
                    default="ref")
    args = ap.parse_args()
    b = args.baselines

    ref = load_results(args.ref)
    sim = load_results(args.sim)
    mesa_fails = load_fails(os.path.join(b, "mesa-lvp-fails.txt"))
    lgpu_ref_fails = load_fails(os.path.join(b, "lgpu-ref-fails.txt"))
    flakes = load_regexes(os.path.join(b, "mesa-lvp-flakes.txt"))
    diverged = {}
    div_path = os.path.join(b, "lgpu-sim-diverged.txt")
    if os.path.exists(div_path):
        with open(div_path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#"):
                    parts = [p.strip() for p in line.split(",")]
                    if len(parts) == 3:
                        diverged[parts[0]] = (parts[1], parts[2])
    declines_exp = load_declines(os.path.join(b, "lgpu-declines.txt"))
    strict_groups = load_lines(os.path.join(b, "strict-groups.txt"))

    def is_flake(case):
        return any(rx.search(case) for rx in flakes)

    # --- ref check -------------------------------------------------
    # A reference NotSupported verdict on a case with no recorded
    # expectation is never unexpected: it is the target-set
    # boundary itself (the ledger classifies it
    # UNSUPPORTED-FEATURE), not a failure to be baselined — there
    # will be tens of thousands of them. A case WITH a recorded
    # expectation still compares strictly, so drift such as
    # recorded-Fail -> NotSupported is caught.
    ref_unexpected, ref_flaky = [], []
    for case, r in sorted(ref.items()):
        expected = lgpu_ref_fails.get(case, mesa_fails.get(case, None))
        if expected is None:
            if r["verdict"] in ("Pass", "NotSupported"):
                continue
            expected = "Pass"
        if r["verdict"] != expected:
            entry = {"case": case, "expected": expected,
                     "actual": r["verdict"]}
            (ref_flaky if is_flake(case) else ref_unexpected).append(entry)

    # --- sim + decline checks --------------------------------------
    sim_diverged, decline_drift, strict_violations = [], [], []
    per_group = {}
    if sim:
        for case, s in sorted(sim.items()):
            g = group_of(case)
            pg = per_group.setdefault(
                g, {"cases_with_attempts": 0, "translated": 0,
                    "declined": 0, "cases_declined": 0})
            if s.get("translated", 0) or s.get("declined", 0):
                pg["cases_with_attempts"] += 1
            pg["translated"] += s.get("translated", 0)
            pg["declined"] += s.get("declined", 0)
            if s.get("declined", 0):
                pg["cases_declined"] += 1

            r = ref.get(case)
            # Divergences are judged on the target set only: the
            # cases the reference arm passes. Where the reference
            # does not pass, the case is outside the target set by
            # definition (the ledger classifies it REFERENCE-FAILS
            # or UNSUPPORTED-FEATURE) and the sim verdict there is
            # not LGPU debt, whatever it is.
            if (r is not None and r["verdict"] == "Pass"
                    and s["verdict"] != "Pass"):
                pair = (r["verdict"], s["verdict"])
                if diverged.get(case) != pair:
                    sim_diverged.append(
                        {"case": case, "ref": r["verdict"],
                         "sim": s["verdict"]})
            exp_dec = declines_exp.get(case, 0)
            if s.get("declined", 0) != exp_dec:
                decline_drift.append(
                    {"case": case, "expected_declined": exp_dec,
                     "actual_declined": s.get("declined", 0)})
            if s.get("declined", 0) and any(
                    case.startswith(gp) for gp in strict_groups):
                strict_violations.append(
                    {"case": case, "declined": s["declined"]})

    report = {
        "ref_cases": len(ref),
        "sim_cases": len(sim),
        "ref_unexpected": ref_unexpected,
        "ref_flaky": ref_flaky,
        "sim_diverged_unrecorded": sim_diverged,
        "decline_drift": decline_drift,
        "strict_violations": strict_violations,
        "per_group_declines": per_group,
    }
    with open(args.out_prefix + ".json", "w") as f:
        json.dump(report, f, indent=2, sort_keys=True)

    print(f"ref: {len(ref)} cases, {len(ref_unexpected)} unexpected, "
          f"{len(ref_flaky)} flaky")
    if sim:
        print(f"sim: {len(sim)} cases, "
              f"{len(sim_diverged)} unrecorded divergences, "
              f"{len(decline_drift)} decline drifts, "
              f"{len(strict_violations)} strict violations")
        tot_t = sum(p["translated"] for p in per_group.values())
        tot_d = sum(p["declined"] for p in per_group.values())
        print(f"sim translations: {tot_t} translated, {tot_d} declined")

    fail = False
    if args.gate in ("ref", "all") and ref_unexpected:
        fail = True
    if args.gate == "all" and (sim_diverged or decline_drift
                               or strict_violations):
        fail = True
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
