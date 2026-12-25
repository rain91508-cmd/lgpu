#!/usr/bin/env python3
"""Run one arm (reference or sim) of the LGPU CTS harness over a
caselist and produce per-case results.

  run_arm.py --arm ref|sim --caselist cases.txt --out results.jsonl

How a run works:

  * The caselist is split into chunks (--chunk-size). Chunks run as
    separate deqp-vk processes, up to --jobs concurrently, each with
    its own .qpa log and merged stdout+stderr capture.
  * --mem-budget-gb (default 0 = unlimited) gates deqp launches on
    memory: before a new deqp process (chunk or isolated re-run)
    starts, the summed RSS of the deqp processes already running
    must be under the budget, else the launch waits (polling). A
    launch with nothing else running always proceeds, so a single
    case may exceed the budget alone. This bounds aggregate RSS
    when several multi-GB cases land in nearby chunks (recount
    shard 6: three cooperative_matrix spacetodepth cases,
    3.5-5.8 GB RSS each in the sim arm, ballooned concurrently at
    --jobs 4 to ~17 GB and OOM-killed the 16 GB CI runner). It
    changes scheduling only, never verdicts. RSS is read from
    /proc/<pid>/status (VmRSS); where that is unreadable the gate
    never waits (unlimited).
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
    produces no verdict is recorded as Crash, with a `note` field
    stating precisely why no verdict exists (chunk died / timed
    out, isolated re-run died / timed out / exited cleanly).
  * Results are emitted as each chunk completes (not in caselist
    order), so a run that is killed mid-flight leaves the results
    of every finished chunk on disk. --resume re-runs only the
    cases that have no record yet in the output file and appends:
    the recovery path for a killed run is to re-run the same
    command with --resume, which recovers exactly the un-run
    remainder instead of redoing (or losing) the whole list.
  * Every input case yields exactly one record in the output of a
    completed run.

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
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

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


def _rss_bytes(pid):
    """VmRSS of pid in bytes, or None if unreadable (non-Linux,
    process gone, zombie)."""
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1]) * 1024
    except (OSError, ValueError, IndexError):
        pass
    return None


class MemBudget:
    """Gate deqp launches so the aggregate RSS of the running deqp
    children stays under a budget (see module docstring). A budget
    of 0 disables the gate entirely."""

    def __init__(self, budget_gb):
        self.budget_gb = budget_gb
        self.budget = int(budget_gb * 1024 ** 3)
        self._pids = set()
        self._lock = threading.Lock()
        # Serialises launchers across wait+spawn+register so two
        # threads cannot both pass the gate on the same stale RSS
        # reading. Runners unregister under _lock only, so a waiting
        # launcher never blocks a finishing child (no deadlock: the
        # children whose RSS is being waited on run in other threads
        # and finish independently).
        self.launch_lock = threading.Lock()
        self.peak_rss = 0
        self._stop = threading.Event()
        self._sampler = None

    @property
    def enabled(self):
        return self.budget > 0

    def _aggregate(self):
        """(running children, summed RSS bytes). A child whose RSS
        is unreadable counts as running but adds 0, so on a platform
        without /proc the sum stays 0 and the gate never waits."""
        with self._lock:
            pids = list(self._pids)
        running = 0
        total = 0
        for pid in pids:
            rss = _rss_bytes(pid)
            if rss is not None:
                running += 1
                total += rss
            else:
                try:
                    os.kill(pid, 0)
                except OSError:
                    pass
                else:
                    running += 1
        return running, total

    def wait_for_slot(self):
        """Block until a launch is allowed: nothing else running
        (a single case may exceed the budget alone), or aggregate
        RSS under budget. Caller holds launch_lock."""
        waited = False
        while True:
            running, total = self._aggregate()
            if running == 0 or total < self.budget:
                if waited:
                    print(f"mem-budget: launching (aggregate deqp RSS "
                          f"{total / 1024 ** 3:.2f} GiB, {running} "
                          f"running, budget {self.budget_gb:g} GiB)",
                          file=sys.stderr, flush=True)
                return
            if not waited:
                print(f"mem-budget: aggregate deqp RSS "
                      f"{total / 1024 ** 3:.2f} GiB >= budget "
                      f"{self.budget_gb:g} GiB with {running} running; "
                      f"delaying launch", file=sys.stderr, flush=True)
                waited = True
            time.sleep(1.0)

    def register(self, pid):
        with self._lock:
            self._pids.add(pid)

    def unregister(self, pid):
        with self._lock:
            self._pids.discard(pid)

    def start(self):
        """Sample aggregate RSS once a second for the run summary."""
        if not self.enabled:
            return

        def sample():
            while True:
                _, total = self._aggregate()
                if total > self.peak_rss:
                    self.peak_rss = total
                if self._stop.wait(1.0):
                    return

        self._sampler = threading.Thread(target=sample, daemon=True)
        self._sampler.start()

    def stop(self):
        self._stop.set()
        if self._sampler is not None:
            self._sampler.join(timeout=2.0)


def run_deqp(deqp, cases, workdir, tag, env, timeout, cwd, budget=None):
    """Run one deqp-vk process over `cases`. Returns
    (verdicts, acct_per_case, unattributed, status) with status in
    {"ok", "died", "timeout"}. With a MemBudget, the launch first
    waits for aggregate-RSS headroom (chunk and isolated re-run
    processes alike)."""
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
    status = "ok"
    with open(logfile, "wb") as log:
        def spawn():
            return subprocess.Popen(cmd, stdout=log,
                                    stderr=subprocess.STDOUT,
                                    env=env, cwd=cwd)

        if budget is not None and budget.enabled:
            with budget.launch_lock:
                budget.wait_for_slot()
                proc = spawn()
                budget.register(proc.pid)
        else:
            proc = spawn()
        try:
            if proc.wait(timeout=timeout) != 0:
                status = "died"
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            status = "timeout"
        finally:
            if budget is not None and budget.enabled:
                budget.unregister(proc.pid)
    verdicts = parse_qpa(qpafile)
    acct, unattributed = parse_stream(logfile)
    return verdicts, acct, unattributed, status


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
    ap.add_argument("--mem-budget-gb", type=float, default=0.0,
                    help="gate deqp launches so aggregate RSS of "
                         "running deqp children stays under this "
                         "many GiB (0 = unlimited, the default); a "
                         "launch with nothing else running always "
                         "proceeds")
    ap.add_argument("--chunk-size", type=int, default=250)
    ap.add_argument("--chunk-timeout", type=int, default=3600)
    ap.add_argument("--case-timeout", type=int, default=900)
    ap.add_argument("--resume", action="store_true",
                    help="if the output file already exists, skip the "
                         "cases it already records and append the "
                         "remainder (recovery for a killed run)")
    args = ap.parse_args()
    if args.mem_budget_gb < 0:
        ap.error("--mem-budget-gb must be >= 0")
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

    resumed = 0
    if args.resume and os.path.exists(args.out):
        with open(args.out) as f:
            done = set()
            for line in f:
                if line.strip():
                    done.add(json.loads(line)["case"])
        resumed = len([c for c in cases if c in done])
        cases = [c for c in cases if c not in done]

    chunks = [cases[i:i + args.chunk_size]
              for i in range(0, len(cases), args.chunk_size)]
    verdicts = {}
    acct = {}
    unattributed = [0, 0]
    started = time.time()
    n_crash = 0

    # Results are written incrementally, as each chunk completes,
    # so a run that is killed (CI job time limit, dead runner)
    # still leaves the results of every completed chunk on disk
    # for the upload step; cases never reached simply have no
    # record, the ledger counts them as not-run, and a --resume
    # re-run recovers exactly that remainder.
    out_f = open(args.out, "a" if resumed else "w")

    notes = {}

    def emit(case):
        verdict = verdicts.get(case)
        if verdict is None:
            verdict = "Crash"
        slot = acct.get(case, [0, 0, {}])
        rec = {"case": case, "arm": args.arm, "verdict": verdict,
               "translated": slot[0], "declined": slot[1],
               "decline_kinds": slot[2],
               "note": notes.get(case, "")}
        out_f.write(json.dumps(rec, sort_keys=True) + "\n")
        out_f.flush()

    budget = MemBudget(args.mem_budget_gb)

    def do_chunk(idx_chunk):
        idx, chunk = idx_chunk
        v, a, u, status = run_deqp(args.deqp_vk, chunk, args.workdir,
                                   f"chunk-{idx:04d}", env,
                                   args.chunk_timeout,
                                   args.cts_build_dir, budget=budget)
        return chunk, v, a, u, status

    retry_seq = [0]

    def merge_acct(a):
        for case, slot in a.items():
            cur = acct.setdefault(case, [0, 0, {}])
            cur[0] += slot[0]
            cur[1] += slot[1]
            for k, n in slot[2].items():
                cur[2][k] = cur[2].get(k, 0) + n

    def process_chunk(chunk, v, a, u, status):
        nonlocal n_crash
        verdicts.update(v)
        merge_acct(a)
        unattributed[0] += u[0]
        unattributed[1] += u[1]
        # Isolate unresolved cases of a died/timed-out chunk one
        # by one, so the crasher is identified exactly and its
        # chunk-mates are recovered.
        missing = [c for c in chunk if c not in v]
        if missing and status != "ok":
            for c in missing:
                retry_seq[0] += 1
                v1, a1, u1, st1 = run_deqp(
                    args.deqp_vk, [c], args.workdir,
                    f"retry-{retry_seq[0]:06d}", env,
                    args.case_timeout, args.cts_build_dir,
                    budget=budget)
                verdicts.update(v1)
                merge_acct(a1)
                unattributed[0] += u1[0]
                unattributed[1] += u1[1]
                if c not in v1:
                    notes[c] = {
                        "died": "no verdict in isolated re-run "
                                "(process died)",
                        "timeout": "no verdict in isolated re-run "
                                   "(timed out)",
                        "ok": "no verdict in isolated re-run "
                              "(exited cleanly)",
                    }[st1]
        elif missing:
            for c in missing:
                notes[c] = ("no verdict in chunk run "
                            "(chunk exited cleanly)")
        for c in chunk:
            if c not in verdicts:
                n_crash += 1
            emit(c)

    budget.start()
    try:
        with ThreadPoolExecutor(max_workers=args.jobs) as ex:
            futs = [ex.submit(do_chunk, ic)
                    for ic in enumerate(chunks)]
            for fut in as_completed(futs):
                process_chunk(*fut.result())
    finally:
        budget.stop()
    out_f.close()

    summary = {
        "arm": args.arm,
        "cases": len(cases),
        "resumed_existing": resumed,
        "chunks": len(chunks),
        "no_verdict_marked_crash": n_crash,
        "no_verdict_noted": len(notes),
        "unattributed_acct": {"translated": unattributed[0],
                              "declined": unattributed[1]},
        "wall_seconds": round(time.time() - started, 1),
        "mem_budget_gb": args.mem_budget_gb,
        "peak_aggregate_rss_gb": (
            round(budget.peak_rss / 1024 ** 3, 2)
            if budget.enabled else None),
    }
    with open(os.path.join(args.workdir, "run-summary.json"), "w") as f:
        json.dump(summary, f, indent=2, sort_keys=True)
    print(json.dumps(summary, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
