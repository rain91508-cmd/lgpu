# tools/

- `fetch_deps.py` — verify (or clone) the external checkouts pinned in
  `third_party/PINS.yaml`.
- `trace/` — the trace-replay harness (plan S0-4): `lgpu_trace.py` is the
  .lgpu container library + inspector; `record_triangle.py` is the v0
  app-boundary shakedown recorder.
- `pngcmp.py` — pixel-exact PNG comparison, also able to compare a PNG
  against a raw RGBA region inside a trace.
