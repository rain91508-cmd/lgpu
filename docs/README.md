# docs/

Structure follows the hw-dev spec-flow folder structure
(structure-only restructure, 2026-12-27; content conformance queued
in `queue.md`).

- `spec/top/` — top-level spec set: base model, HW/SW architecture,
  fabric, bus, interface formats, SFU/SPR/SoftFP design specs.
- `spec/block/` — block spec set: block deep dive, block function lists.
- `spec/isa/` — ISA spec set (own set; see `spec/REQUIREMENTS.md`).
- `spec/PROJECT_DICTIONARY.md`, `spec/REQUIREMENTS.md` — dictionary
  and spec-set registry.
- `adr/` — architecture decision records (extraction queued).
- `records/` — landing/audit records of every kind, one folder;
  `records/INDEX.md` is generated from frontmatter by
  `tools/record_index.py`. Former homes: `tests/cts/runs/`,
  `docs/reports/`, `docs/studies/`. Record bodies are append-only
  history: paths inside old bodies name the homes of their time.
- `plans/` — implementation/validation/bringup plans.
- `queue.md` — todo queue (Category A decision / B judgment).
- `diagrams/` — block diagrams and generator (assets, kept in place).

Gates: `tools/run_gates.sh` (record index gate + moved-path
reference check).
