#!/usr/bin/env python3
"""Run one arm (reference or sim) of the LGPU CTS harness over a
caselist and produce per-case results.

  run_arm.py --arm ref|sim --caselist cases.txt --out results.jsonl

How a run works:

  * The caselist is split into chunks (--chunk-size). Chunks run as
    separate deqp-vk processes, up to --jobs concurrently, each with
    its own .qpa log and merged stdout+stderr capture.
  * Verdicts come from the .qpa (the canonical record):
    '#beginTestCaseResult <case>' ... '<Result StatusCode="X">'.
    Result names are canonicalised: Pass/QualityWarning/
    CompatibilityWarning/Waiver -> Pass, InternalError/
    ResourceError -> Crash, the rest keep their name.
  * In the sim arm, LGPU-ACCT lines on stderr are attributed to the
    test case that was executing (the console prints
    "Test case '<case>'.." at case entry; the driver's accounting
    lines are emitted synchronously inside the case), giving exact
    per-case translated/declined counts.
  * If a chunk process dies or times out, its unresolved cases are
    re-run one process per case (--case-timeout each) so a single
    crashing case cannot poison its chunk-mates; a case that still
    produces no verdict is recorded as Crash.
  * Every input case yields exactly one record in the output.

Arm environments (both arms use the same ICD build; LGPU_REF_SFU=1
in both, per the judging-standard ruling — the reference build's
SFU contract math is the common baseline):

  ref   LGPU_REF_SFU=1, LGPU_SIM unset, LGPU_ACCT unset
  sim   LGPU_REF_SFU=1, LGPU_SIM=1, LGPU_ACCT=1

MESA_SHADER_CACHE_DISABLE=true in both arms: a warm disk shader
cache would skip translation on re-runs and make decline counts
depend on run history.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

CASE_START = re.compile(r"^Test case '([^']+)'\.\.$")
ACCT = re.compile(
    r"^LGPU-ACCT (translated|declined) stage=(\w+)"
    r"(?: words=\d+| kind=(\w+))$")
QPA_BEGIN = re.compile(r"^#beginTestCaseResult (\S+)$")
QPA_RESULT = re.compile(r'<Result StatusCode="(\w+)"')

CANON = {
    "Pass": "Pass",
    "QualityWarning": "Pass",
    "CompatibilityWarning": "Pass",
    "Waiver": "Pass",
    "Fail": "Fail",
    "NotSupported": "NotSupported",
    "Crash": "Crash",
    "Timeout": "Timeout",
    "InternalError": "Crash",
    "ResourceError": "Crash",
}


def canon(name):
    return CANON.get(name, name)


def parse_qpa(path):
    """case -> canonical verdict, from a .qpa file."""
    verdicts = {}
    if not os.path.exists(path):
        return verdicts
    current = None
    with open(path, errors="replace") as f:
        for line in f:
            m = QPA_BEGIN.match(line.strip())
            if m:
                current = m.group(1)
                continue
            if current is not None:
                m = QPA_RESULT.search(line)
                if m:
                    verdicts[current] = canon(m.group(1))
                    current = None
    return verdicts


def parse_stream(path):
    """Per-case LGPU-ACCT counts from a merged stdout+stderr log.
    Returns (per_case, unattributed) where per_case maps
    case -> [translated, declined, {kind: n}]."""
    per_case = {}
    unattributed = [0, 0]
    current = None
    if not os.path.exists(path):
        return per_case, unattributed
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = CASE_START.match(line)
            if m:
                current = m.group(1)
                continue
            m = ACCT.match(line)
            if m:
                slot = per_case.setdefault(current, [0, 0, {}]) \
                    if current else unattributed
                if m.group(1) == "translated":
                    slot[0] += 1
                else:
                    slot[1] += 1
                    if current:
                        kinds = slot[2]
                        kinds[m.group(3)] = kinds.get(m.group(3), 0) + 1
    return per_case, unattributed


def run_deqp(deqp, cases, workdir, tag, env, timeout, cwd):
    """Run one deqp-vk process over `cases`. Returns
    (verdicts, acct_per_case, unattributed, died)."""
    casefile = os.path.join(workdir, f"{tag}.cases.txt")
    qpafile = os.path.join(workdir, f"{tag}.qpa")
    logfile = os.path.join(workdir, f"{tag}.log")
    with open(casefile, "w") as f:
        f.write("\n".join(cases) + "\n")
    cmd = [deqp,
           f"--deqp-caselist-file={casefile}",
           f"--deqp-log-filename={qpafile}",
           "--deqp-log-images=disable",
           "--deqp-log-shader-sources=disable"]
    died = False
    with open(logfile, "wb") as log:
        try:
            r = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT,
                               env=env, timeout=timeout, cwd=cwd)
            died = r.returncode != 0
        except subprocess.TimeoutExpired:
            died = True
    verdicts = parse_qpa(qpafile)
    acct, unattributed = parse_stream(logfile)
    return verdicts, acct, unattributed, died


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--arm", choices=["ref", "sim"], required=True)
    ap.add_argument("--caselist", required=True)
    ap.add_argument("--deqp-vk", required=True)
    ap.add_argument("--cts-build-dir", required=True,
                    help="CTS build tree root (informational; deqp-vk "
                         "runs from its own module directory — the "
                         "resource root its ./vulkan/... data paths "
                         "resolve against)")
    ap.add_argument("--icd", required=True,
                    help="VK_ICD_FILENAMES value (lvp ICD json)")
    ap.add_argument("--ld-library-path", default="")
    ap.add_argument("--out", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--chunk-size", type=int, default=250)
    ap.add_argument("--chunk-timeout", type=int, default=3600)
    ap.add_argument("--case-timeout", type=int, default=900)
    args = ap.parse_args()
    # deqp-vk resolves its data files (./vulkan/amber/... and the
    # rest of the module data tree) relative to the process working
    # directory, which must be the module directory containing the
    # binary — NOT the build-tree root.
    args.cts_build_dir = os.path.dirname(os.path.abspath(args.deqp_vk))

    with open(args.caselist) as f:
        cases = [ln.strip() for ln in f if ln.strip()]
    args.workdir = os.path.abspath(args.workdir)
    os.makedirs(args.workdir, exist_ok=True)

    env = dict(os.environ)
    env["VK_ICD_FILENAMES"] = args.icd
    if args.ld_library_path:
        env["LD_LIBRARY_PATH"] = args.ld_library_path + \
            (":" + env["LD_LIBRARY_PATH"] if "LD_LIBRARY_PATH" in env
             else "")
    env["MESA_SHADER_CACHE_DISABLE"] = "true"
    env["LGPU_REF_SFU"] = "1"
    if args.arm == "sim":
        env["LGPU_SIM"] = "1"
        env["LGPU_ACCT"] = "1"
    else:
        env.pop("LGPU_SIM", None)
        env.pop("LGPU_ACCT", None)

    chunks = [cases[i:i + args.chunk_size]
              for i in range(0, len(cases), args.chunk_size)]
    verdicts = {}
    acct = {}
    unattributed = [0, 0]
    started = time.time()
    n_crash = 0

    # Results are written incrementally, chunk by chunk, so a run
    # that is killed (CI job time limit) still leaves the results
    # of every completed chunk on disk for the upload step; cases
    # never reached simply have no record and the ledger counts
    # them as not-run.
    out_f = open(args.out, "w")

    def emit(case):
        verdict = verdicts.get(case)
        if verdict is None:
            verdict = "Crash"
        slot = acct.get(case, [0, 0, {}])
        rec = {"case": case, "arm": args.arm, "verdict": verdict,
               "translated": slot[0], "declined": slot[1],
               "decline_kinds": slot[2]}
        out_f.write(json.dumps(rec, sort_keys=True) + "\n")
        out_f.flush()

    def do_chunk(idx_chunk):
        idx, chunk = idx_chunk
        v, a, u, died = run_deqp(args.deqp_vk, chunk, args.workdir,
                                 f"chunk-{idx:04d}", env,
                                 args.chunk_timeout, args.cts_build_dir)
        return chunk, v, a, u, died

    retry_seq = [0]

    def merge_acct(a):
        for case, slot in a.items():
            cur = acct.setdefault(case, [0, 0, {}])
            cur[0] += slot[0]
            cur[1] += slot[1]
            for k, n in slot[2].items():
                cur[2][k] = cur[2].get(k, 0) + n

    with ThreadPoolExecutor(max_workers=args.jobs) as ex:
        for chunk, v, a, u, died in ex.map(do_chunk,
                                           list(enumerate(chunks))):
            verdicts.update(v)
            merge_acct(a)
            unattributed[0] += u[0]
            unattributed[1] += u[1]
            # Isolate unresolved cases of a died chunk one by one.
            missing = [c for c in chunk if c not in v]
            if missing and died:
                for c in missing:
                    retry_seq[0] += 1
                    v1, a1, u1, _ = run_deqp(
                        args.deqp_vk, [c], args.workdir,
                        f"retry-{retry_seq[0]:06d}", env,
                        args.case_timeout, args.cts_build_dir)
                    verdicts.update(v1)
                    merge_acct(a1)
                    unattributed[0] += u1[0]
                    unattributed[1] += u1[1]
            for c in chunk:
                if c not in verdicts:
                    n_crash += 1
                emit(c)
    out_f.close()

    summary = {
        "arm": args.arm,
        "cases": len(cases),
        "chunks": len(chunks),
        "no_verdict_marked_crash": n_crash,
        "unattributed_acct": {"translated": unattributed[0],
                              "declined": unattributed[1]},
        "wall_seconds": round(time.time() - started, 1),
    }
    with open(os.path.join(args.workdir, "run-summary.json"), "w") as f:
        json.dump(summary, f, indent=2, sort_keys=True)
    print(json.dumps(summary, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
