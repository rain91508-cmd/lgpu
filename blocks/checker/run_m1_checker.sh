#!/bin/bash
# run_m1_checker.sh — M1 Spike differential (plan S3.6): the gate
# run's own VS/FS bundle words on the Xlgpu Spike vs the SH block's
# outputs. Usage: run_m1_checker.sh <m1-run-dir>
set -e
cd "$(dirname "$0")"
RUN_DIR=$1
XL=/Local/chenpeng/riscv-isa-sim/xlgpu
SPIKE=${SPIKE:-/Local/chenpeng/riscv-isa-sim/build/spike}
LLVM_BIN=/Local/chenpeng/lavapipe-demo/deps/llvm/bin
WORK=$(mktemp -d /tmp/m1checker.XXXXXX)
trap 'rm -rf "$WORK"' EXIT

python3 gen_m1_checker.py "$RUN_DIR" "$WORK/m1_words.h"
cp m1_harness.c "$WORK/"
make -s -C "$XL" liblgpu.so
"$LLVM_BIN/clang" --target=riscv64 \
  -march=rv64imafd_zicsr_zba_zbb_zbs_zca_zfh -mabi=lp64d \
  -mcmodel=medany -nostdlib -static -T "$XL/link.ld" -I"$WORK" -O2 -Wall \
  "$WORK/m1_harness.c" "$XL/start.S" -o "$WORK/m1_harness.elf"

set +e
out=$("$SPIKE" --extlib="$XL/liblgpu.so" \
  --isa=rv64imafd_zicsr_zba_zbb_zbs_zca_zfh_xlgpu \
  "$WORK/m1_harness.elf" 2>&1)
rc=$?
set -e
echo "$out"
if [ $rc -eq 0 ]; then
  echo "M1 CHECKER PASS (VS + FS differentials bit-exact)"
else
  echo "M1 CHECKER FAIL (exit $rc = fail bitmask: 1 VS, 2 FS count/mask, 4 FS rgba)"
  exit 1
fi
