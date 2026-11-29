#!/bin/bash
# Checker harness (plan §3.6): the S2–S5 differential pattern as a
# reusable tool. Runs a shader capture on the Xlgpu Spike (extlib)
# from the same bundle the pipeline used and diffs the scalar
# captures. At M0 this is a thin wrapper over the sim phase's
# differential runner; M1+ gates name the differentials they
# require and call this with their capture sets.
set -e
XLgpu_DIR=${XLgpu_DIR:-/Local/chenpeng/riscv-isa-sim/xlgpu}
exec "$XLgpu_DIR/run_differential.sh" "$@"
