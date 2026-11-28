#!/usr/bin/env python3
"""Verify (or clone) LGPU's external dependency checkouts.

Reads third_party/PINS.yaml (flat structure, parsed minimally — stdlib
only). For every dep with status "active" and a local path:

  - path exists and is a git checkout: compare `git rev-parse HEAD`
    against the commit embedded in the pin (first hex token of >= 7
    chars) -> OK / MISMATCH.
  - path exists and is not a git checkout (e.g. the prebuilt LLVM tree):
    existence is all that can be checked -> OK.
  - path missing and a clone URL exists (fork preferred, else
    upstream): clone via HTTPS and check out the pin. An existing
    checkout is never deleted or overwritten.

Prints one line per dep plus a summary. Exit 0 iff every active dep is
OK (planned deps are reported and skipped).
"""

import os
import re
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PINS_PATH = os.path.join(REPO_ROOT, "third_party", "PINS.yaml")
_ABSENT = {"", "none", "null", "~", "-"}


def parse_pins(path):
    """Minimal parser for the flat PINS.yaml structure: a top-level
    `deps:` list of flat `key: value` mappings."""
    deps = []
    current = None
    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            stripped = line.strip()
            if not stripped or stripped.startswith("#"):
                continue
            if stripped == "deps:":
                continue
            if stripped.startswith("- "):
                current = {}
                deps.append(current)
                stripped = stripped[2:].strip()
                if not stripped:
                    continue
            if current is None or ":" not in stripped:
                continue
            key, _, value = stripped.partition(":")
            value = value.strip()
            if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
                value = value[1:-1]
            current[key.strip()] = value
    return deps


def pin_commit(pin):
    """First hex token of >= 7 chars in the pin string, else None."""
    for token in re.findall(r"[0-9a-f]+", pin or ""):
        if len(token) >= 7:
            return token
    return None


def git_head(path):
    r = subprocess.run(["git", "-C", path, "rev-parse", "HEAD"],
                       capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def check_dep(dep):
    """Returns (status, detail) with status in OK/MISMATCH/CLONED/SKIP/ERROR."""
    name = dep.get("name", "?")
    if dep.get("status") != "active":
        return "SKIP", f"status={dep.get('status')}"
    local = dep.get("local", "")
    if local.lower() in _ABSENT:
        return "ERROR", "active but no local path pinned"
    local = os.path.expanduser(local)
    expected = pin_commit(dep.get("pin", ""))

    if not os.path.exists(local):
        url = dep.get("fork") or dep.get("upstream") or ""
        if url.lower() in _ABSENT:
            return "ERROR", f"missing at {local} and no clone URL"
        print(f"  cloning {url} -> {local} ...", flush=True)
        r = subprocess.run(["git", "clone", url, local],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return "ERROR", f"clone failed: {r.stderr.strip()[-200:]}"
        if expected:
            r = subprocess.run(["git", "-C", local, "checkout", expected],
                               capture_output=True, text=True)
            if r.returncode != 0:
                return "ERROR", f"checkout {expected} failed"
        head = git_head(local)
        return "CLONED", f"HEAD {head[:12] if head else '?'}"

    head = git_head(local)
    if head is None:
        return "OK", f"exists (not a git checkout): {local}"
    if expected is None:
        return "OK", f"git checkout, pin has no commit: HEAD {head[:12]}"
    if head.startswith(expected):
        return "OK", f"HEAD {head[:12]} matches pin {expected}"
    return "MISMATCH", f"HEAD {head[:12]} != pin {expected}"


def main():
    deps = parse_pins(PINS_PATH)
    print(f"{'dep':<16} {'status':<9} detail")
    print("-" * 78)
    bad = 0
    for dep in deps:
        status, detail = check_dep(dep)
        if status in ("MISMATCH", "ERROR"):
            bad += 1
        print(f"{dep.get('name', '?'):<16} {status:<9} {detail}")
    print("-" * 78)
    if bad:
        print(f"{bad} dep(s) not OK")
        return 1
    print("all active deps OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
