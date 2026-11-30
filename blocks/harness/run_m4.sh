#!/bin/bash
# run_m4.sh -- the full M4 gate suite, from cold state:
#   1. build every block/host/checker binary + the firmware
#   2. SAXPY gate (harness_m4.py saxpy): compute dispatch through
#      the full block pipeline, output bit-exact vs the S4 golden
#      (md5 9b86fc53..., exact 1048576/1048576); DMA audit +
#      firmware watermark evidence checked in-harness
#   3. reduction gate (harness_m4.py reduce): SLM + bar.wg
#      workgroup reduction bit-exact vs the S4 golden
#      (md5 62778836..., exact 4096/4096, 36,864 barrier releases)
#   4. mixed D3 gate (harness_m4.py mixed): ONE submission
#      interleaving depthtri draws with both dispatches at packet
#      granularity; all three outputs bit-exact
#   5. DMA COPY_PITCH directed check (checker/m4_dma_diff.py):
#      the completed Copy Engine job set against the real DMA
#      block binary
#   6. Spike differential (checker/m4_cs_diff.py): the S4
#      cs_harness (unmodified) on Spike+extlib vs the SH block's
#      execution of the same bundle4 words — checked gids
#      bit-exact, guard case clean, zero collateral writes. (The
#      reduction differential is not supported by the
#      one-invocation-at-a-time harness; see the M4 report.)
#   7. regression: the whole M3 suite (run_m3.sh — fractal,
#      directed async test, SFU differential, and the M2 suite:
#      texquad, depthtri, TEX checker, M1 + checker, M0)
# Usage: run_m4.sh [run_root]   (default /Local/chenpeng/m4-runs)
set -u
cd "$(dirname "$0")/.."
BLOCKS="$PWD"
RUN_ROOT="${1:-/Local/chenpeng/m4-runs}"
SPIKE=/Local/chenpeng/riscv-isa-sim/build/spike
export LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}

echo "=== build ==="
make all || exit 1

echo "=== M4 SAXPY gate ==="
python3 harness/harness_m4.py saxpy "$RUN_ROOT/suite-saxpy" 0x44A1 \
    "$BLOCKS" "$SPIKE" "$BLOCKS/firmware/firmware.elf" || exit 1

echo "=== M4 reduction gate ==="
python3 harness/harness_m4.py reduce "$RUN_ROOT/suite-reduce" 0x44A2 \
    "$BLOCKS" "$SPIKE" "$BLOCKS/firmware/firmware.elf" || exit 1

echo "=== M4 mixed D3 gate ==="
python3 harness/harness_m4.py mixed "$RUN_ROOT/suite-mixed" 0x44A3 \
    "$BLOCKS" "$SPIKE" "$BLOCKS/firmware/firmware.elf" || exit 1

echo "=== M4 DMA COPY_PITCH directed check ==="
python3 checker/m4_dma_diff.py "$RUN_ROOT/dma-pitch" "$BLOCKS" || exit 1

echo "=== M4 Spike differential (SAXPY, block path) ==="
python3 checker/m4_cs_diff.py "$RUN_ROOT/suite-saxpy" \
    "$RUN_ROOT/cs-diff" || exit 1

echo "=== regression: the M3 suite ==="
./harness/run_m3.sh || exit 1

echo "ALL M4 GATE RUNS PASSED"
