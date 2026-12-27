# Spec set registry

One dictionary and this registry serve all sets. A new spec set is a
new subfolder under `docs/spec/` plus a row here, never a new
top-level folder.

| Set | Level | Folder | Reference prefix |
|---|---|---|---|
| Top | top | `docs/spec/top/` | `Top` |
| Block | block | `docs/spec/block/` | `Block` |
| ISA | top (own set: block and top reference it; it references neither) | `docs/spec/isa/` | `ISA` |

Reference direction: a lower set references an upper set by set name
plus section/identifier; an upper set references a lower set only as
a decomposition pointer. Numbering is independent per file.

Structure conforms to the hw-dev spec-flow folder structure
(2026-12-27, structure only). Content conformance (STE100, fact-once,
provenance out of spec text) is deferred content work, queued in
`docs/queue.md`.
