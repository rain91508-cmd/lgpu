#!/bin/bash
# run_m2.sh — build everything and run the M2 gates: texquad
# through the v2 block pipeline (the M2 gate), the F3 depth
# workload through the same pipeline, the TEX checker differential
# (sampling executed by the TEX block), then the M1 and M0
# regressions.
set -e
cd "$(dirname "$0")/.."
make -s all
SPIKE=${SPIKE:-/Local/chenpeng/riscv-isa-sim/build/spike}
RUNROOT=${RUNROOT:-/Local/chenpeng/m2-runs}
export LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu
echo "=== M2 texquad gate ==="
python3 harness/harness_m2.py "$RUNROOT/texquad" 0xB2 \
  "$PWD" "$SPIKE" "$PWD/firmware/firmware.elf" texquad
echo "=== M2 depth (F3) gate ==="
python3 harness/harness_m2.py "$RUNROOT/depthtri" 0xB3 \
  "$PWD" "$SPIKE" "$PWD/firmware/firmware.elf" depthtri
echo "=== M2 TEX checker differential ==="
python3 checker/tex_block_diff.py "$PWD" "$RUNROOT/checker"
echo "=== M1 regression ==="
python3 harness/harness_m1.py "$RUNROOT/m1-regress" 0xB1 \
  "$PWD" "$SPIKE" "$PWD/firmware/firmware.elf"
checker/run_m1_checker.sh "$RUNROOT/m1-regress"
echo "=== M0 regression ==="
python3 harness/harness.py "$RUNROOT/m0-regress" 0xA0 \
  "$PWD/bin" "$SPIKE" "$PWD/firmware/firmware.elf"
echo "ALL M2 GATE RUNS PASSED"
