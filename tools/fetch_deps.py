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

Two optional fields change the fetch for very large repos:

  - `ref: <tag-or-branch>`: instead of a full clone, init an empty
    repo and `git fetch --depth 1 origin <ref>`, then check out the
    pin commit (the ref's commit). Used for vk-gl-cts, whose full
    history is gigabytes.
  - `backports: <sha> [<sha> ...]`: upstream commits applied in order
    with `git am` after the checkout, from the upstream repo's
    `/commit/<sha>.patch` URLs — the same mechanism Mesa's CI uses
    for its CTS build (.gitlab-ci/container/build-deqp.sh). The
    committer identity and date are fixed to Mesa CI's
    (mesa@example.com / epoch) so the resulting HEAD is reproducible
    across machines. Verification of an existing checkout then
    requires the pin commit to be an ancestor of HEAD with exactly
    len(backports) commits on top.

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

# Mesa CI's CTS build identity (mesa .gitlab-ci/container/build-deqp.sh
# sets user "Mesa CI" <mesa@example.com> and GIT_COMMITTER_DATE to the
# epoch when applying backports). Mirroring it makes the post-backport
# HEAD of a backports dep reproducible byte-for-byte.
_BACKPORT_ENV = {"GIT_COMMITTER_DATE": "Thu, 1 Jan 1970 00:00:00 +0000"}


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


def backport_list(dep):
    raw = dep.get("backports", "")
    if raw.lower() in _ABSENT:
        return []
    return raw.split()


def git_head(path):
    r = subprocess.run(["git", "-C", path, "rev-parse", "HEAD"],
                       capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def _git(path, *args, **kw):
    return subprocess.run(["git", "-C", path, *args],
                          capture_output=True, text=True, **kw)


def apply_backports(local, dep):
    """Apply dep's backport commits (upstream .patch URLs) with git am.
    Returns an error string, or None on success."""
    upstream = (dep.get("upstream") or "").rstrip("/")
    if upstream.endswith(".git"):
        upstream = upstream[:-4]
    if upstream.lower() in _ABSENT:
        return "backports listed but no upstream URL"
    _git(local, "config", "user.name", "Mesa CI")
    _git(local, "config", "user.email", "mesa@example.com")
    env = dict(os.environ, **_BACKPORT_ENV)
    for sha in backport_list(dep):
        url = f"{upstream}/commit/{sha}.patch"
        r = subprocess.run(["curl", "-fsSL", "--retry", "3",
                            "--retry-delay", "2", url],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return f"fetching backport {sha[:12]} failed"
        r = subprocess.run(["git", "-C", local, "am"], input=r.stdout,
                           capture_output=True, text=True, env=env)
        if r.returncode != 0:
            _git(local, "am", "--abort")
            return f"git am of backport {sha[:12]} failed: " \
                   f"{r.stderr.strip()[-200:]}"
    return None


def verify_backported(local, base, n_backports):
    """(ok, detail): base is an ancestor of HEAD with exactly
    n_backports commits on top."""
    head = git_head(local)
    if head is None:
        return False, "not a git checkout"
    r = _git(local, "merge-base", "--is-ancestor", base, "HEAD")
    if r.returncode != 0:
        return False, f"pin {base[:12]} is not an ancestor of HEAD {head[:12]}"
    r = _git(local, "rev-list", "--count", f"{base}..HEAD")
    if r.returncode != 0 or int(r.stdout.strip()) != n_backports:
        got = r.stdout.strip() if r.returncode == 0 else "?"
        return False, f"HEAD {head[:12]} has {got} commits over pin, " \
                      f"expected {n_backports} backports"
    return True, f"HEAD {head[:12]} = pin {base[:12]} + {n_backports} backports"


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
    backports = backport_list(dep)

    if not os.path.exists(local):
        url = dep.get("fork") or ""
        if url.lower() in _ABSENT:
            url = dep.get("upstream") or ""
        if url.lower() in _ABSENT:
            return "ERROR", f"missing at {local} and no clone URL"
        ref = dep.get("ref", "")
        if ref and ref.lower() not in _ABSENT:
            print(f"  shallow-fetching {url} ref {ref} -> {local} ...",
                  flush=True)
            os.makedirs(local, exist_ok=True)
            _git(local, "init", "-q")
            _git(local, "remote", "add", "origin", url)
            r = _git(local, "fetch", "--depth", "1", "origin", ref)
            if r.returncode != 0:
                return "ERROR", f"fetch of ref {ref} failed: " \
                                f"{r.stderr.strip()[-200:]}"
            r = _git(local, "checkout", "-q", "FETCH_HEAD")
            if r.returncode != 0:
                return "ERROR", f"checkout of ref {ref} failed"
        else:
            print(f"  cloning {url} -> {local} ...", flush=True)
            r = subprocess.run(["git", "clone", url, local],
                               capture_output=True, text=True)
            if r.returncode != 0:
                return "ERROR", f"clone failed: {r.stderr.strip()[-200:]}"
            if expected:
                r = _git(local, "checkout", expected)
                if r.returncode != 0:
                    return "ERROR", f"checkout {expected} failed"
        if backports:
            err = apply_backports(local, dep)
            if err:
                return "ERROR", err
            ok, detail = verify_backported(local, expected, len(backports))
            if not ok:
                return "ERROR", f"after backports: {detail}"
            return "CLONED", detail
        head = git_head(local)
        return "CLONED", f"HEAD {head[:12] if head else '?'}"

    head = git_head(local)
    if head is None:
        return "OK", f"exists (not a git checkout): {local}"
    if expected is None:
        return "OK", f"git checkout, pin has no commit: HEAD {head[:12]}"
    if backports:
        ok, detail = verify_backported(local, expected, len(backports))
        return ("OK", detail) if ok else ("MISMATCH", detail)
    if head.startswith(expected):
        return "OK", f"HEAD {head[:12]} matches pin {expected}"
    return "MISMATCH", f"HEAD {head[:12]} != pin {expected}"


def main():
    deps = parse_pins(PINS_PATH)
    print(f"{'dep':<22} {'status':<9} detail")
    print("-" * 78)
    bad = 0
    for dep in deps:
        status, detail = check_dep(dep)
        if status in ("MISMATCH", "ERROR"):
            bad += 1
        print(f"{dep.get('name', '?'):<22} {status:<9} {detail}")
    print("-" * 78)
    if bad:
        print(f"{bad} dep(s) not OK")
        return 1
    print("all active deps OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
