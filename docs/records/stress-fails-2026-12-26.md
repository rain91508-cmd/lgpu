---
kind: landing
date: 2026-12-26
topic: stress-fails
queue-id: none
blocks: []
supersedes: []
---

# ray_query.stress 3 Fail divergences — root causes and fixes (2026-12-26)

Mesa `lgpu-sim` `4a16ae8` (from `0a55617`), pushed. This record in the
LGPU commit carrying this file, pushed. No CI triggered (user rule
2026-12-24: push on commit, CI/recount only on explicit word).
Work dir `/Local/chenpeng/stress-fails/` (standalone reproducer, lists,
run dirs, logs). Remainder of `as-build-fault-2026-12-26.md`: the three
executed Fail divergences, all declined 0, no faults. Two distinct
roots, neither in ray-query candidate handling itself; no refusal
implemented or needed.

## Mismatch evidence (standalone reproducer, CTS-exact shaders/setup)

60,000 prims (20,000 levels x 3), storage image 256x256 cleared to
uint32 `0xFF,0,0,0`, expected x = index, y ~ 0 (aabbs) / 0.1
(triangles). Reference arm 0 mismatches in all four modes.

- FS aabbs sim: exactly 1/60,000 mismatched, deterministic across
  runs: `idx=14535 x=3.57331e-43 y=0 z=0 w=0` — x bits `0xFF`, the
  clear value; that texel's imageStore never landed. FS triangles
  0/60,000. At 10,000 levels: 16/30,000 (two whole stamps) plus
  `FS memory fault at pc=3732: load at GPU 0x40334578`, the fault
  address exactly the end of the BLAS storage region
  (base `0x400afd00`, size `0x284878` = asSize).
- TES aabbs and TES triangles sim: 60,000/60,000 mismatched, every
  texel still the clear value. Not ray-query-specific: a constant
  imageStore TES and an SSBO+imageStore TES (no ray query) lose every
  store at every scale. TES shim entry diagnostic: never called.
  TCS scatter diagnostic: outer tess level at row 0 was `(1,0,0,0)`
  instead of `(1,1,1,1)`; the host tessellator culls every patch on
  a zero outer level, so TES never runs.

## Root 1 (both TES cases): dynamic compact-array index stride

The CTS TCS writes `gl_TessLevelOuter[gl_InvocationID] = 1`.
Tessellation levels are compact scalar arrays: element k is channel
k of its slot. The translator's `nir_lower_io` clone pass scales a
dynamic array index by `lgpu_type_size_vec4(element)` = 4 channels
(the vec4-slot stride every non-compact element carries); the
constant-index compact form is folded into component + slot offset
inside `nir_lower_io` itself, but the dynamic form is not, and the
compact flag does not survive into the intrinsic. So
`patch_io_chan` addressed outer[inv] at channel `4 + inv*4` instead
of `4 + inv`: invocation 0 wrote outer[0], invocations 1-3 wrote
into the inner-level slot and the next vertex rows. Native gallivm
never lowers the deref, so its compact swizzle-index path is exact.

Fix (`lp_lgpu_nir.c`): `collect_io_info` records each compact
scalar-array var's element channel stride (1, or 2 for double) at
its base slot (`in/out_compact_chans`); `patch_io_chan` rescales a
dynamic offset for a compact base slot (`index*4` -> `index*chans`,
arithmetic shift so a negative index stays negative and faults).
Covers patch load_input, record store/load_output (TCS/TES/GS/mesh
compact clip/cull/tess levels), not only this shader.

## Root 2 (FS case): BVH node prefetch reads past the AS allocation

Inline traversal (`lvp_build_ray_traversal`,
`lvp_nir_ray_tracing.c`) prefetches 56 bytes of node data
unconditionally. An AABB leaf is 32 bytes, a triangle leaf 48; when
such a leaf is the last node in memory the prefetch reads past the
end of the acceleration-structure allocation (the size query aligns
the node area to 56, which does not leave 56 bytes after a 32/48-byte
leaf). Native gallivm dereferences the overrun into adjacent host
memory and discards the words. The LGPU interpreter region-checks
every load: at 10,000 levels the overrun address is exactly the BLAS
region end and the warp faults, losing the stamp; at 20,000 levels
it lands in the adjacent scratch region and the garbage words lose
the single texel. TES traversal shares the same builder; the TES
cases were masked by root 1 (TES never ran).

Fix (`lvp_nir_ray_tracing.c`): node type is in the node pointer's
low bits before any load. Words beyond the node type's size
(AABB 32, triangle 48, internal/instance 56) load from the node
base instead of node+offset — in bounds for every valid node, value
discarded by construction (each case reads only its own node's
fields). Native semantics unchanged except the out-of-bounds read
itself is gone.

No env-var gate, no test-specific logic, no refusal; defect-8
(shader never sees host pointers) unaffected. Strict groups: no new
declines anywhere below.

## Directed results

- Reproducer, sim, full scale: FS aabbs, FS triangles, TES aabbs,
  TES triangles all 0/60,000 mismatched.
- CTS directed 3 (`runs/directed3/`, wall 651.5 s): all Pass
  EXECUTED, declined 0 (translated FS aabbs 2, TES aabbs 3,
  TES triangles 9).
- Population178 sim (`runs/pop178/`, jobs 8 chunk 25, wall
  3298.4 s under load; one chunk timed out on serial stress cases
  and the harness retried them individually): Pass 176,
  NotSupported 2 (matching ref), declined cases 1 — the
  pre-existing `watertightness.closedFan2.1024` codegen-decline
  fallback Pass. Baseline was Pass 173 / Fail 3 / NS 2 / declined 1;
  the 3 Fails are exactly the directed cases, now Pass.

## Verification (2026-12-27 CST, whss5; `verify.log`)

Sim arm `LGPU_REF_SFU=1 LGPU_SIM=1 LGPU_ACCT=1
MESA_SHADER_CACHE_DISABLE=true`; samples jobs 8 chunk 25, timeouts
900/300, mem budget 32 GiB; differentials vs as-build-fault sample
baselines.

- Regress 6407: 6407/6407 Pass, declined 0.
- Tranche1 sample 1000: Pass 623, NS 377, declined cases 8;
  flips vs as-build-fault 0.
- Mechanism sample 1000: Pass 642, NS 355, Fail 3, declined
  cases 0; flips 0 (3 Fail pre-existing robustness
  buffer_access oob_uniform_read).
- Capability sample 1000: Pass 668, NS 332, declined cases 1;
  flips: Fail->Pass 1
  (`ray_query.builtin.rayqueryterminate.tesc.aabbs`, root 1 —
  TCS compact tess-level write), Pass->Fail 0.
- Deterministic Pass->Fail across all differentials: 0.
- Goldens x6 byte-exact: triangle c04b34ff, texquad 0904bd97,
  Mandelbulb e05bda4d, SAXPY 9b86fc53, reduce 62778836
  (`succgates/gates.sh`, native=sim), rtquery dd9cc4b6 (block
  chain M5 gate).
- Block chain solo cold (`run_m5.sh`, stale m4/m5-runs moved
  aside, make clean): rc=0, ALL M2/M3/M4/M5 GATE RUNS PASSED.

Local vs deferred: directed population exact (178 sim; ref arm
unchanged from as-build-fault census); samples/regress/goldens/
block local; full recount deferred to CI on user word. Baselines
not rewritten.

## Revised expected headlines

Vs as-build-fault expectation PASS-ON ~1,463,618 / fallback ~11,600 /
diverged ~1,282:

- 3 stress Fail -> Pass EXECUTED: PASS-ON +3, diverged -3.
- Capability-sample `rayqueryterminate.tesc.aabbs` Fail -> Pass is
  the same root-1 shape; if it was counted diverged in the prior
  expectation it moves one more, but the sample does not prove the
  population count, so it is not booked here.

Revised expectation: PASS-ON ~1,463,621 / fallback ~11,600 /
diverged ~1,279. Exact only by recount; not a measured headline.

## State

Landed + committed + pushed: Mesa `4a16ae8`; this record in the
LGPU commit carrying this file. Not CI-validated; no CI triggered.
