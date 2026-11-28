# Sources read 2026-11-28 (index + live text fetch)

- CUDA Programming Guide 13.1, §3.2.2 Hardware Implementation / SIMT / ITS / Hardware Multithreading — https://docs.nvidia.com/cuda/archive/13.1.0/cuda-programming-guide/03-advanced/advanced-kernel-programming.html — verified via browser_open
- Same in PTX ISA 8.3 Ch.3 PTX Machine Model §3.1-3.2 — https://docs.nvidia.com/cuda/archive/12.3.1/parallel-thread-execution/index.html — verified via browser_open lines 350-500
- PTX ISA 8.3 Ch.1-2, 4-5, 8, 9-10 ibid — programming model, warps, clusters, state spaces Table 6/7, types, morally strong §8.7, instruction list
- CUDA Programming Guide Compute Capabilities Table 30/33 — max resident warps 32 (7.5), 64 (8.0/9.0), 48 (8.6/12.x), warp size 32, max threads/block 1024 — https://docs.nvidia.com/cuda/archive/13.1.0/cuda-programming-guide/05-appendices/compute-capabilities.html — index
- Volta Tuning Guide §1.4.1.1-1.4.1.2 — 4 warp schedulers, ITS, __syncwarp / *_sync intrinsics — https://docs.nvidia.com/cuda/volta-tuning-guide/index.html — index
- PTX Writers Guide Atomics ABI — fence.sc mappings — index
- Secondary for SASS-only details (NVIDIA does not document SASS): uniform registers/datapath visible only in SASS, 128-bit Volta+ encoding, control codes stall/yield/barriers/reuse — forums + reverse-engineering summaries via search index. Flagged as non-official in report.
- Pre-Volta SIMT stack / SSY / IPDOM: classic microarchitecture description; PTX doc itself only says code generator automatically determines reconvergence points for divergent flow and .uni marking. Flagged distinction.
