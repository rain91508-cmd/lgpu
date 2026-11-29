#!/bin/bash
# run_m1.sh — build everything and run the M1 gate (triangle through
# the full block pipeline), then the Spike checker differential.
set -e
cd "$(dirname "$0")/.."
make -s all
SPIKE=${SPIKE:-/Local/chenpeng/riscv-isa-sim/build/spike}
RUNROOT=${RUNROOT:-/Local/chenpeng/m1-runs}
echo "=== M1 gate run ==="
python3 harness/harness_m1.py "$RUNROOT/run1" 0xB1 \
  "$PWD" "$SPIKE" "$PWD/firmware/firmware.elf"
echo "=== M1 checker differential ==="
checker/run_m1_checker.sh "$RUNROOT/run1"
echo "ALL M1 GATE RUNS PASSED"
