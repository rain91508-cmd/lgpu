# Golden reference images — provenance

Rendered by **llvmpipe (Lavapipe) from Mesa 26.3.1** (tag `mesa-26.3.1`,
commit `fec8830e`), built from source on whss5 in
`/Local/chenpeng/lavapipe-demo/` and installed to its `prefix/`
(LLVM 20.1.8). Built and rendered 2026-11-26. These PNGs are the golden
references for the Stage 1 exit check (pixel-exact vs the FL model).

| File | Workload | Size | md5 |
|---|---|---|---|
| `triangle.png` | `tests/workloads/triangle.c` (offscreen Vulkan triangle, `run_demo.sh`) | 800×600 | `c04b34ff919861e468cd9fe3f76f9df9` |
| `mandelbulb_4k.png` | `tests/workloads/fractal/` (raymarched power-8 Mandelbulb, `run_fractal.sh`) | 3840×2160 | `87fb67562b16502f320bc8410d08adca` |
| `texquad.png` | `tests/workloads/texquad.c` (offscreen Vulkan textured quad, 256x256 pattern texture, NEAREST left half / LINEAR right half) | 800x600 | `0904bd97202d8cf4efd65d78a6eb52ac` |
| `rtquery.png` | `tests/workloads/rtquery.c` (offscreen Vulkan ray query: 2 BLAS / 4-instance TLAS, FS primary + shadow queries) | 800x600 | `dd9cc4b60f89f4252fea3680d620ca70` |
| `fractal.png` | `demo-fractal/scene` (raymarched power-8 Mandelbulb, lavapipe-demo) | 800x600 | `4ba353e090034ecea91fe9e5d6c15a22` |
| `fractal_contract.png` | `tests/workloads/fractal/` (same Mandelbulb scene), rendered with the LGPU reference build (`LGPU_REF_SFU=1`, Mesa fork `lgpu-sim`) | 800x600 | `e05bda4d9a7a777bad0faebfe7f19f98` |
| `depthtri.png` | `tests/workloads/depthtri.c` (offscreen Vulkan depth pair: far green z=0.7, near red z=0.3 with left-edge frustum clip, D32_SFLOAT depth, LESS test + write) | 800x600 | `54487caa4c26eb1a28d2b3f70169a158` |

`fractal_contract.png` was rendered 2026-11-29 on whss5 by the Mesa
LGPU fork build (`/Local/chenpeng/mesa-lgpu-build/prefix`) with
`LGPU_REF_SFU=1` and `LGPU_SIM` unset, cold shader cache
(`MESA_SHADER_CACHE_DIR` pointed at a fresh directory — the disk
cache is not keyed by the LGPU mode switches), per
`docs/plans/LGPU_Reference_Build.md`. It is byte-identical to the S5 sim
render (same md5) and differs from the stock `fractal.png` on
exactly the sanctioned SFU delta: 1,524 / 480,000 pixels, max
per-channel delta 81 (verified with `tools/pngcmp.py` at install
time). It is the M3 block-pipeline gate golden for the fractal
workload; the stock golden remains the upstream reference.

The copies in this directory were uploaded from the original render
outputs and their md5s re-verified on whss5 after upload — they match
the values above.

`texquad.png` was rendered 2026-11-28 on whss5 by two independent
builds — the pinned lavapipe-demo build above and the Mesa LGPU fork
build (`/Local/chenpeng/mesa-lgpu-build/prefix`, LGPU_SIM unset) —
and the two outputs are byte-identical (same md5;
`tools/pngcmp.py` reports 0 mismatched pixels). It is the golden for
the S3 texture work.

Compute goldens (S4, 2026-11-29): the native llvmpipe outputs of
`tests/workloads/saxpy.c` and `tests/workloads/reduce.c`, rendered
on whss5 by the Mesa LGPU fork build (LGPU_SIM unset) and verified
deterministic across runs. The output buffers live with the
workloads (`saxpy_out.bin`, `reduce_out.bin`); their hashes are the
reference for the S4 sim gate:

| Workload | Output | Size | md5 | FNV-1a-64 |
|---|---|---|---|---|
| SAXPY (N=1048576, a=1.375, wg 256, grid 4096) | `tests/workloads/saxpy_out.bin` | 4194304 B | `9b86fc537969567a8d61a55fa7b00633` | `0x4098f5e71682011f` |
| Workgroup reduce (SLM tree + barrier, 4096 partials) | `tests/workloads/reduce_out.bin` | 16384 B | `62778836f7f40cf0cc601b0327130c1c` | `0xeb868ffa7cd518df` |


`fractal.png` was rendered 2026-11-29 on whss5 by the Mesa LGPU fork
build (`/Local/chenpeng/mesa-lgpu-build/prefix`, LGPU_SIM unset) and
verified byte-identical from the pinned lavapipe-demo build. It is
the golden for the S5 sim gate: the LGPU_SIM=1 render from a cold
shader cache is compared against it with `tools/pngcmp.py` plus a
delta histogram analysis. SFU-class divergence (fpow/fsin/fcos via
the SFU pipeline vs native) is sanctioned by the S5 plan; the S5 sim
render is deterministic and lands at 99.68% pixel-exact (max
per-channel delta 81, 84% of mismatches at delta 1).

`rtquery.png` was rendered 2026-11-29 on whss5 by the pinned
lavapipe-demo build (the reference build above). It is the golden
for the RT block of the block-validation phase: a fragment-shader
ray query traverses a Lavapipe-built BVH (2 BLAS, 4 TLAS instances)
for a primary closest-hit query and a shadow any-hit query per
pixel. Two consecutive runs are byte-identical (md5 above);
10,925 distinct colors. Selection rationale, build recipe, and
the block mapping are in `docs/plans/RT_Demo_Selection.md`. The compiled
shader binaries (`rtquery_vert.spv`, `rtquery_frag.spv`) are
committed with the workload so the golden is reproducible
bit-for-bit.

`depthtri.png` was rendered 2026-11-29 on whss5 by two independent
builds — the LGPU reference build (Mesa LGPU fork,
`/Local/chenpeng/mesa-lgpu-build/prefix`, `LGPU_REF_SFU=1`,
LGPU_SIM unset) and the pinned lavapipe-demo build above — and the
two outputs are byte-identical (same md5; `tools/pngcmp.py`
reports 0 mismatched pixels). The workload's shaders use no SFU
operations, so the contract golden and the stock golden coincide.
It is the golden for the M2 F3 depth (ZS) validation.
