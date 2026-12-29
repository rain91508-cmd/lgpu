# Spec set registry

One dictionary and this registry serve all sets. A new spec set is a
new subfolder under `docs/spec/` plus a row here, never a new
top-level folder.

| Set | Level | Folder | Reference prefix |
|---|---|---|---|
| Top | top | `docs/spec/top/` | `Top` |
| Block | block | `docs/spec/block/` | `Block` |
| ISA | top, own set. Block and Top reference it. It references neither. | `docs/spec/isa/` | `ISA` |

A lower set references an upper set by set name plus section.
A lower set can also reference an upper set by identifier.
An upper set references a lower set only as a decomposition pointer.
Each file has independent numbering.

Structure follows the hw-dev spec-flow folder structure.
Content follows STE100. Each fact stands once.
Provenance stands outside spec text, in records and ADRs.
