#!/bin/bash
# run_bus_atomic_test.sh — directed test for lgpu_bus_atomic(),
# the bus's atomic transaction (bus-atomic landing, 2026-12-05):
# sequential semantics for every op x width, multi-process
# indivisibility on the shared backing, live watch snooping of
# an atomic's write (G3), and the GPU-space-only fault (G2).
# See bus_atomic_test.c for the four parts.
set -e
cd "$(dirname "$0")"
WORK=$(mktemp -d /tmp/busatomic.XXXXXX)
trap 'rm -rf "$WORK"' EXIT

cc -O2 -Wall -Wextra -I../common bus_atomic_test.c \
  -o "$WORK/bus_atomic_test"
"$WORK/bus_atomic_test" "$WORK"
echo "BUS-ATOMIC DIRECTED TEST PASS"
