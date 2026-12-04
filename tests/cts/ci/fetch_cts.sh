#!/usr/bin/env bash
# Fetch VK-GL-CTS at the pin recorded in the lgpu repo's
# third_party/PINS.yaml (entry: vk-gl-cts) into $1 (default:
# ./VK-GL-CTS), applying Mesa CI's backports exactly as
# tools/fetch_deps.py does for the whss5 sibling checkout.
#
# CI cannot use tools/fetch_deps.py itself (it manages whss5-local
# paths for every dep), so this script re-implements the same
# fetch for this one dep — PINS.yaml stays the single source of the
# pin values (upstream URL, ref, pin commit, backport list).
#
# Usage: fetch_cts.sh [destdir]
set -euo pipefail

DEST="${1:-VK-GL-CTS}"
REPO_ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
PINS="$REPO_ROOT/third_party/PINS.yaml"

# Extract the vk-gl-cts block (from "- name: vk-gl-cts" to the next
# "- name:") and pull the flat fields out of it.
BLOCK="$(awk '/^- name: vk-gl-cts/{f=1} f{print} /^- name:/{if(f && $0 !~ /vk-gl-cts/) exit}' \
         <(sed 's/^  - name:/- name:/' "$PINS"))"
field() { printf '%s\n' "$BLOCK" | sed -n "s/^[[:space:]]*$1:[[:space:]]*//p" | head -1; }

UPSTREAM="$(field upstream)"
REF="$(field ref)"
BACKPORTS="$(field backports)"
PIN_COMMIT="$(printf '%s' "$(field pin)" | grep -oE '[0-9a-f]{40}' | head -1)"
[ -n "$UPSTREAM" ] && [ -n "$REF" ] && [ -n "$PIN_COMMIT" ] || {
    echo "could not parse vk-gl-cts pin from $PINS" >&2; exit 1; }

echo "VK-GL-CTS: upstream=$UPSTREAM ref=$REF pin=$PIN_COMMIT"
echo "backports: $BACKPORTS"

mkdir -p "$DEST"
cd "$DEST"
git init -q
git remote add origin "$UPSTREAM" 2>/dev/null || git remote set-url origin "$UPSTREAM"
git fetch --depth 1 origin "$REF"
git checkout -q FETCH_HEAD

HEAD="$(git rev-parse HEAD)"
[ "$HEAD" = "$PIN_COMMIT" ] || {
    echo "pin mismatch: HEAD $HEAD != pin $PIN_COMMIT" >&2; exit 1; }

if [ -n "$BACKPORTS" ]; then
    # Same identity/date as Mesa's container build (and fetch_deps.py)
    # so the resulting HEAD is reproducible.
    git config user.name "Mesa CI"
    git config user.email "mesa@example.com"
    BASE="${UPSTREAM%.git}"
    for sha in $BACKPORTS; do
        echo "applying backport $sha"
        curl -fsSL --retry 3 --retry-delay 2 "$BASE/commit/$sha.patch" | \
            GIT_COMMITTER_DATE="Thu, 1 Jan 1970 00:00:00 +0000" git am -q
    done
    N=$(printf '%s' "$BACKPORTS" | wc -w)
    GOT=$(git rev-list --count "$PIN_COMMIT"..HEAD)
    [ "$GOT" = "$N" ] || {
        echo "backport count mismatch: $GOT != $N" >&2; exit 1; }
fi

echo "VK-GL-CTS ready at $(git rev-parse HEAD)"
