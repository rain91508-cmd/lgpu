# third_party/

Pins manifest only. External projects are never vendored into this repo;
each lives as its own checkout, sibling to this repo under
`/Local/chenpeng/`, pinned in `PINS.yaml` (upstream, fork, pin, local
path, role, status). `tools/fetch_deps.py` verifies the checkouts are at
their pins (and clones the missing ones from the fork, else upstream).

berkeley-softfloat-3 is used unmodified and read-only: the blocks
build compiles the needed f32 subset straight from its checkout
(see blocks/Makefile); none of its source is copied into this repo.

vk-gl-cts is likewise used unmodified (read-only apart from the
Mesa-CI backport commits its pin records, applied by
tools/fetch_deps.py at fetch time): the alignment suite
(tests/cts/) builds deqp-vk from its checkout and reads its
mustpass lists; none of its source is copied into this repo.

## Branch policy

Development on an external repo is done on a dedicated branch created
from that repo's stable base -- the latest stable release where a usable
release train exists, otherwise the pinned commit in `PINS.yaml` --
never directly on a tracked upstream branch or a moving tip (user rule,
2026-11-28). Current dev branches: Mesa `lgpu-sim` (from `lgpu-base`,
the 26.3.1 release-tree import); riscv-isa-sim `lgpu-dev` (based on
latest upstream riscv-isa-sim master, pinned at 6e188877 (2026-11-25);
the LGPU Spike line is independent of the gem5 cosim pin (473e57d8),
which it no longer tracks). gem5 is the user's own repo and follows its
own branch discipline (pycpu).
