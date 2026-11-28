# tests/

- `goldens/` — reference outputs from the llvmpipe golden build
  (Mesa 26.3.1 on whss5), with provenance and md5s in
  `goldens/PROVENANCE.md`. Golden comparisons are pixel-exact.
- `workloads/` — the demo sources that produced the goldens
  (offscreen triangle; Mandelbulb scene + ablation shaders).
- `traces/` — recorded packet traces (versioned artifacts). A trace +
  its initial memory image + shader binaries fully determine a run at
  every model level.
