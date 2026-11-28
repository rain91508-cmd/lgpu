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

The copies in this directory were uploaded from the original render
outputs and their md5s re-verified on whss5 after upload — they match
the values above.

`texquad.png` was rendered 2026-11-28 on whss5 by two independent
builds — the pinned lavapipe-demo build above and the Mesa LGPU fork
build (`/Local/chenpeng/mesa-lgpu-build/prefix`, LGPU_SIM unset) —
and the two outputs are byte-identical (same md5;
`tools/pngcmp.py` reports 0 mismatched pixels). It is the golden for
the S3 texture work.
