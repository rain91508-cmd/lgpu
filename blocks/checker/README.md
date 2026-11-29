# Checker harness

Plan §3.6: the Xlgpu Spike is the differential checker for the
block pipeline (G5) — per-shader directed differentials in the
S2–S5 pattern, run against the same DRAM-resident bundles the
pipeline executed. `run_differential.sh` wraps the sim phase's
runner in `riscv-isa-sim/xlgpu/`; M1's gate is the first consumer
(VS/FS differential on the triangle shaders).
