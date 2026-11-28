# third_party/

Pins manifest only. External projects are never vendored into this repo;
each lives as its own checkout, sibling to this repo under
`/Local/chenpeng/`, pinned in `PINS.yaml` (upstream, fork, pin, local
path, role, status). `tools/fetch_deps.py` verifies the checkouts are at
their pins (and clones the missing ones from the fork, else upstream).
