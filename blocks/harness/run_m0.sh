#!/bin/bash
# run_m0.sh — build everything and run the M0 gate three times.
set -e
cd "$(dirname "$0")/.."
make -s all
SPIKE=${SPIKE:-/Local/chenpeng/riscv-isa-sim/build/spike}
RUNROOT=${RUNROOT:-/Local/chenpeng/m0-runs}
for i in 1 2 3; do
  echo "=== M0 gate run $i ==="
  python3 harness/harness.py "$RUNROOT/run$i" $((0xA0 + i)) \
    "$PWD/bin" "$SPIKE" "$PWD/firmware/firmware.elf"
done
echo "ALL M0 GATE RUNS PASSED"
