---
kind: landing
date: 2026-12-23
topic: frame-codegen
queue-id: none
blocks: []
supersedes: []
---

# VS frame-size codegen landing record (6 declines)

Date: 2026-12-23 EST. Diagnosis:
`/Local/chenpeng/vs-widening-diag/declines/REPORT.md` §1.3/§4.3
(recount 2026-12-23b closed PASS-ON-LGPU 816,800, fallback 6,
diverged 180, declines 6, all kind=codegen). Work dir
`/Local/chenpeng/frame-codegen/`. Local commits only; no pushes,
no CI dispatched. Spike untouched.

## Mechanism as landed (mesa, 2 files)

The 6 cases (exact list = the `lgpu-declines.txt` baseline):
glsl.indexing.uniform_array.{float,vec2,vec3,vec4}_dynamic_loop_
read_vertex and glsl.struct.uniform.dynamic_loop_{struct,nested_
struct}_array_vertex. Their VS translates; codegen then declined
because the measured entry frame (2,064 / 3,216 / 4,240 / 5,264 /
2,208 / 5,808 B) exceeded `LP_LGPU_VS_FRAME_MAX` 2048.

What the 2048 protected: the VS shim provisioned a fixed
thread-local 32-lane x 2 KiB stack array, one slice per lane,
sp at the slice top, interpreter stack window = the slice. A
frame past the slice writes into the neighbouring lane's stack
(cross-block SSA slots) — silent corruption. The bound was that
array's size, not a program property; FS provisions 256 KiB/lane
fixed and CS provisions from the measured frame, VS was the only
stage whose provisioning was a small constant.

Fix at the source, CS precedent (`lp_lgpu_vs.c`):
per-launch per-lane stride = max(2 KiB floor, align16(frame_size))
from `lp_lgpu_program.frame_size`; sp and `stack_stride` take
that stride; the registered stack region is 32 x stride. The
floor keeps the ordinary-program window bit-for-bit. The arena
is thread-local, one warp wide (the jit_func loop is one warp
resident per thread at a time, reusing the arena), retained at
its high-water mark, capacity doubling on growth. A replaced
arena is retired, never freed: its GPU region stays registered
for the life of the process (`lp_lgpu.c`), so freeing would
leave a registered region naming dead host memory. Allocation
failure, or a frame past the cap (unreachable by the translator
contract, checked defensively), drops the batch through the
clip-all fail-safe rather than running undersized.

New bound, derived (`lp_lgpu_nir.h`): with provisioning sized
from the measured frame, the bound is purely an acceptance cap,
so `LP_LGPU_VS_FRAME_MAX` takes the general
`LP_LGPU_FRAME_MAX` (256 KiB) instead of a VS-specific constant
sized to cover the 6. The CS 512 KiB cap was not taken: it was
derived from measured cooperative-matrix frames, no VS
population prices it, and 256 KiB is the FS parity bound. Past
the cap a VS still declines codegen (native fallback); no case
in the recount universe is past it — the declines baseline
would have listed it, and it lists exactly these 6.

Cost, with numbers. Host memory only: the interpreter is
functional, warp width (32) and residency (one warp per thread)
are unchanged, there is no occupancy term in the model to
charge. Retained arena per thread: 64 KiB ordinary (unchanged),
32 x frame for a large-frame program — 185,856 B need /
256 KiB retained capacity at the largest directed frame
(5,808 B) — and at most 32 x 256 KiB = 8 MiB at the cap,
exactly the FS shim's fixed per-thread stack, reached only if
a cap-sized VS actually runs on that thread. Retired arenas
from growth total less than the final capacity (geometric).
The per-launch registered region grows with the stride
(32 x stride), the same GPU-address-space consumption CS
already pays per workgroup.

## Verification (final build = installed prefix containing
exactly the landed source; build-stock.sh rc=0, only the
pre-existing lp_texture_handle.h visibility warning)

Pre-change on a22f01b, LGPU_DEBUG=1, jobs=4: frame6 6/6 Pass
via fallback, declined 6 codegen, chunk-log reasons exactly the
diagnosis frames (2,064-5,808, bound 2,048); neighbors (all 60
mustpass glsl.indexing.uniform_array + glsl.struct.uniform
cases) 60/60 Pass, declined 6 — only the frame6.

Post-change, same conditions:
- Directed frame6: 6/6 Pass EXECUTED (translated 2 each,
  VS+FS), declined 0; chunk-log decline-line parse 0
  (unmasking 0). No stop-rule events.
- Neighbors 60: 60/60 Pass, declined 0, translated 88;
  pre/post compare changed exactly the 6 (declined 1->0,
  translated 1->2 each), nothing else moved.

Sampled differential (local; full-set judgment is the CI
recount's per the user's amendment — the bound's regression
surface is every VS the gate attempts, which locally is the
neighbors + supplement + sample below, not the full universe):
- VS-heavy supplement 4,155 (interface_matching + draw.* +
  multiview, the vs-drawid-f64 list) vs its a22f01b accounting:
  4,155/4,155 Pass, declined 0, translated 5,928, compare
  changed 0 — identical.
- Sample 5,823 (vs-shimfixes list) vs a22f01b: Pass->Pass
  5,772, Pass->Fail 41, Fail->Pass 10, declined 0. The 10 are
  the known graphics_raytracing flips returning to Pass; the
  41 (cooperative-matrix compute + 2 legacy vertex_input +
  3 compute pipeline, translated counts identical, none newly
  translating) reprobed on the final build: 41/41 Pass
  EXECUTED, declined 0. Deterministic Pass->Fail = 0; both
  directions are the load-flip family (sample wall 425 s,
  135 retries, load average 10-12). Two compute cases differ
  only in translated-module count (Pass both), as in the
  vs-drawid-f64 landing.
- directed36 36/36 and gfxlib1 1/1 Pass, declined 0
  (floor-path VS and clip/cull refusal unchanged).

Regress 6,407/6,407 Pass, declined 0, identical accounting to
a22f01b (compare changed 0). Goldens x6 byte-exact, 2 rounds,
md5s identical to vs-drawid-f64 (tri c04b34ff, tex 0904bd97,
fractal e05bda4d, saxpy 9b86fc53, reduce 62778836, rtquery
dd9cc4b6). Block chain run_m5.sh SOLO from cold (m4-runs/
m5-runs moved aside to *.pre-framecodegen, make -B all forced
for the header change): MAKE-RC=0, M5-RC=0, ALL M2/M3/M4/M5
GATE RUNS PASSED.

Local-vs-deferred: directed + neighbors + supplement + sample
+ regress + goldens + block are local; the full-set transition
(6 fallback -> executed, zero new declines/divergences
anywhere) is the CI recount's judgment. The declines baseline
still lists the 6: baseline retirement is recount-time by
precedent, not rewritten here.

## Expected recount consequence

Fallback 6 -> 0, declines 0, PASS-ON-LGPU 816,800 -> 816,806,
diverged 180 unchanged (defect-13 stage remainder; none of the
6 is in that set). Strict-per-group gating is the separate
policy step landed after this record
(runs/strict-groups-2026-12-23.md).
