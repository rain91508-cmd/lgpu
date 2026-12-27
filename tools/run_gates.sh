#!/bin/sh
# Doc-structure gates: record index (frontmatter gate + generated
# INDEX.md freshness) and moved-path reference check outside record
# bodies (records are append-only history; old paths inside them
# name the homes of their time).
set -eu
cd "$(dirname "$0")/.."
python3 tools/record_index.py --check
stale=$(git grep -l -E 'tests/cts/runs/|docs/reports/|docs/studies/|[^/]isa/LGPU_Shader_ISA_Spec' -- . ':!docs/records' ':!tools/run_gates.sh' ':!docs/README.md' || true)
if [ -n "$stale" ]; then
  echo "stale moved-path references:" >&2
  echo "$stale" >&2
  exit 1
fi
echo "doc gates ok"
