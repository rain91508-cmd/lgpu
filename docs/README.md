# docs/

The normative design documents for LGPU. The base model spec is the
architecture contract; the HW/SW architecture docs split it at the
hardware/software boundary; the block deep dive carries per-block detail.

- `Base_Model_Spec_LAVA-GPU.md` — the LAVA-GPU base model (organization,
  data structures, data management, ruled decisions D1–D5).
- `LAVA-GPU_HW_Architecture.md` — silicon only, plus the HW-visible formats (§6).
- `LAVA-GPU_SW_Architecture_and_Mapping.md` — the host stack and the 22-block seam.
- `LAVA-GPU_Block_Deep_Dive.md` — per-block deep dive, data-path taxonomy P0–P4.
- `LGPU_Implementation_Plan.md` — the staged FL → CL → RTL → Verilog plan.
- `studies/` — the studies and research reports behind these documents
  (evidence and provenance; the specs govern). `diagrams/` — the block
  diagrams (SVG/PNG) and their generator, `make_diagrams.py`.
