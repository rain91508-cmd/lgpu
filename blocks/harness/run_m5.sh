#!/bin/bash
# run_m5.sh -- the full M5 gate suite, from cold state:
#   1. build every block/host/checker binary + the firmware
#   2. rtquery gate (harness_m5.py): the full block pipeline —
#      AS build through the partition (LBVH kernels as SH-C
#      DISPATCHes, host encode/flatten in MEM5), FS ray queries
#      as async SH->RT sends, RT block traversal — renders
#      rtquery pixel-exact vs the golden (md5 dd9cc4b6...,
#      0/480,000; no sanctioned divergence). DMA audit, AS
#      residence, firmware/SH/RT counters checked in-harness
#      (gates a + b).
#   3. directed async test (checker/m5_async_diff.py): RT burst
#      co-residency + out-of-order completion at the rings, two
#      trace.querys outstanding from one warp with a sibling
#      executing during the park, third query on a busy group
#      base parking at issue (gate c).
#   4. directed RT checker (checker/m5_ray_diff.py): the RT
#      block's traversal bit-exact vs the stock lavapipe
#      reference build's own ray queries over 14 directed rays
#      (miss, both BLAS orderings, all 4 instance transforms,
#      terminate-on-first-hit, the quad's two triangles +
#      diagonal, back-face, range and mask misses) (gate d).
#   5. directed TG checker (checker/tg_diff.py): the TG block
#      (ADR-0016 Q8.1, ADR-0017 Q8.2 L2 index arena append,
#      ADR-0018 Q8.4 width 1/2/4) vs the host CHWTessellator
#      oracle, bit-exact over 672 jobs at each width
#      (3 domains x 4 spacings x 4 output primitives x
#      directed factor sets incl. quad L=64 4225 points +
#      24576 indices and culled patches), through the Q_TG
#      ring / doorbell / status-poll form, plus multi-patch
#      monotonic arena append + arena_next chain, staging-FIFO
#      boundaries, PA sequential read-back, and BAD_REQ /
#      OVERFLOW protocol checks (gate f).
#   6. regression: the whole M4 suite (run_m4.sh — SAXPY,
#      reduction, mixed D3, COPY_PITCH, Spike differential, and
#      the M3 suite: Mandelbulb, async test, SFU differential,
#      texquad, depthtri, TEX checker, M1, M0) (gate e).
# Usage: run_m5.sh [run_root]   (default /Local/chenpeng/m5-runs)
set -u
cd "$(dirname "$0")/.."
BLOCKS="$PWD"
RUN_ROOT="${1:-/Local/chenpeng/m5-runs}"
SPIKE=/Local/chenpeng/riscv-isa-sim/build/spike
export LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}

echo "=== build ==="
make all || exit 1

echo "=== M5 rtquery gate (pixel-exact + AS build evidence) ==="
python3 harness/harness_m5.py "$RUN_ROOT/suite-render" 0x5501 \
    "$BLOCKS" "$SPIKE" "$BLOCKS/firmware/firmware.elf" || exit 1

echo "=== M5 directed async test (SH->RT sends) ==="
python3 checker/m5_async_diff.py "$RUN_ROOT/async" "$BLOCKS" || exit 1

echo "=== M5 directed RT checker (vs stock reference build) ==="
python3 checker/m5_ray_diff.py "$RUN_ROOT/rays" "$BLOCKS" || exit 1

echo "=== TG directed checker (vs host generator) ==="
python3 checker/tg_diff.py "$RUN_ROOT/tg" "$BLOCKS" || exit 1

echo "=== regression: the M4 suite ==="
./harness/run_m4.sh || exit 1

echo "ALL M5 GATE RUNS PASSED"
