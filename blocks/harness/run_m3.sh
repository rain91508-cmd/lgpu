#!/bin/bash
# run_m3.sh -- the full M3 gate suite, from cold state:
#   1. build every block/host/checker binary
#   2. fractal gate (harness_m3.py): Mandelbulb through the full
#      block pipeline, pixel-exact vs the LGPU-contract golden,
#      stock delta reported and checked (1,524 px / max 81)
#   3. directed async test (checker/m3_async_diff.py): G7
#      scoreboard/interleave/drains/bounded queue/killed lanes
#      against the real SH + TEX block binaries
#   4. SFU differential (checker/m3_sfu_diff.py): the S5
#      29,771-case suite against the SH block
#   5. the whole M2 suite as the regression stage (texquad and
#      depthtri pixel-exact under async TEX, TEX checker incl.
#      the M3 LOAD case, M1 + its checker, M0 heartbeat)
# Usage: run_m3.sh [run_root]   (default /Local/chenpeng/m3-runs)
set -u
cd "$(dirname "$0")/.."
BLOCKS="$PWD"
RUN_ROOT="${1:-/Local/chenpeng/m3-runs}"
SPIKE=/Local/chenpeng/riscv-isa-sim/build/spike
export LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}

echo "=== build ==="
make all || exit 1

echo "=== M3 fractal gate ==="
python3 harness/harness_m3.py "$RUN_ROOT/suite-fractal" 0xC3 \
    "$BLOCKS" "$SPIKE" "$BLOCKS/firmware/firmware.elf" || exit 1

echo "=== M3 directed async test ==="
python3 checker/m3_async_diff.py "$RUN_ROOT/async" "$BLOCKS" || exit 1

echo "=== M3 SFU differential (SH block) ==="
python3 checker/m3_sfu_diff.py "$RUN_ROOT/sfu" "$BLOCKS" || exit 1

echo "=== regression: the M2 suite ==="
./harness/run_m2.sh || exit 1

echo "ALL M3 GATE RUNS PASSED"
