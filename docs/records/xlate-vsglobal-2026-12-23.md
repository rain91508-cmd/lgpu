---
kind: landing
date: 2026-12-23
topic: xlate-vsglobal
queue-id: none
blocks: []
supersedes: []
---

# xlate B-VSGLOBAL landing record — vertex slice of defect-13

Date: 2026-12-23 EST. The 36 vertex members of the defect-13
remainder (diagnosis: /Local/chenpeng/defect13-diag/DIAGNOSIS.md
§4a; recount record ci-recount-2026-12-22.md). Local commits
only; no pushes, no CI dispatched.

## Mechanism (from the diagnosis, confirmed at landing)

The atomic *_reference tests reach their buffer through
`layout(buffer_reference)`, so the shader dereferences a buffer
device address that under the defect-8 ruling is a GPU-space
registry address. Compute and fragment resolve it in sim
execution; vertex had two gates excluding it — the VS variant
gate never attempted translation for the one-element pipeline,
and the translator admitted the global-address forms only at
CS/FS — so the VS ran native JIT and dereferenced 0x400001c0
as a host pointer. Admission to sim execution is the cure, as
B-FSGLOBAL proved for fragment.

Correction of the recount record's wording (per the diagnosis):
"their shaders translate and the crash is in executed code" was
imprecise. Only the FS translated; the atomic stage's shader
was never attempted — no translated line, no declined line —
and the crash was in native JIT code. Zero declines meant
"never gated, never accounted", not "admitted then crashed".

## Changes (mesa fork only; spike and lgpu model untouched)

1. Translator (`lp_lgpu_nir.c`): `cs_or_fs_stage` →
   `cs_fs_vs_stage`, admitting `load_global` / `store_global` /
   `global_atomic(_swap)` at VS exactly as at FS. The VS param
   block already mirrors the CS buffer areas (B-VSMEM) and the
   address chain (`load_const_buf_base_addr_lvp` + `load_ubo`)
   is the FS one. No helper lanes exist at VS: the shim's
   initial mask covers exactly the batch's vertices, so atomics
   execute once per vertex, matching native. Named boundary
   kept: the compute-only surface (workgroup/shared/scratch
   sysvals and memory, barrier, subgroup id) still declines at
   VS (and FS) via `cs_stage`.
2. VS variant gate (`lp_lgpu_vs.c`,
   `lp_lgpu_vs_variant_supported`): new one-element branch —
   exactly one non-instanced float32 element
   (R32/R32G32/R32G32B32/R32G32B32A32_FLOAT; the directed
   pipelines carry one R32G32_FLOAT GENERIC0 element feeding a
   vec4 shader input), no GS/TES, no edgeflags, no user clip
   planes, no vertex-color clamping (the shim has no
   `do_clamp_vertex_color` counterpart), at most 8 outputs
   (the shim slot table). The two-element branch is unchanged.
   Every other variant — one-element non-float/instanced/
   clamped, 3+-element — keeps the native JIT. Pipelines
   matching the new branch newly translate; that is the
   widening's regression surface, bounded locally below.
   Marshaling: `prepare()` copies only the element entries the
   key carries (`vertex_element[]` is a trailing flexible
   array; the one-element key has no second entry), and the
   fetch loop default-fills (0,0,0,1) input slots no element
   backs.
3. VS array-element output stores (`lp_lgpu_nir.c`
   `xlate_store_output`), revisiting the B-OUTARRAY named
   decision: that decision kept nonzero VS io offsets
   declining for lack of a population. The gate widening
   created the population — interface_matching VSs writing
   struct/array varyings at nonzero offsets now reach the
   translator, and the sampled differential (below) showed 16
   of them declining, which would reintroduce xlate declines
   the census round retired. Admitted with the FS carriage:
   slot = base + io_slot, `nr_output_slots` extended, bound
   at the shim's 8-slot table (beyond it declines honestly,
   native fallback). Dynamic / non-slot-aligned offsets keep
   declining, as at FS.
4. Prepare slot mapping (`lp_lgpu_vs.c`): the
   translator-slot → draw-slot bridge now pairs per slot, not
   per variable — an array/struct output variable occupies
   `nir_variable_count_slots()` consecutive slots on both
   sides. Counting variables poisoned the interface_matching
   variants into clip-all (16/16 Fail in the intermediate
   build; stop-rule diagnosis, fixed at the source).

PSIZ / flat-uint outputs: the directed VS writes POS + PSIZ
(1.0) + flat uint VAR0; the shim copies non-position slots
verbatim from the output record (zero-initialized, so the
unwritten VAR0 reads 0 as native), and all 36 directed cases
pass executed — shown, not assumed.

## Verification (local vs deferred, per the 2026-12-22 amendment)

Full-category judgment is CI's; what ran locally:

- Directed 36/36 Pass EXECUTED, 0 declines, 72 translated
  (VS+FS per case); reference arm 36/36 Pass. Unmasking 0.
- The 16 interface_matching cases the sampled differential
  first showed declining: 16/16 Pass executed, 0 declines on
  the final build.
- Sampled differential, 5,823 cases (all 2,823 vertex-named
  universe cases + 3,000 deterministic stride sample) vs the
  B-FSGLOBAL universe accounting: declined 0; transitions
  Pass→Pass 5,812, Pass→Fail 11 — all 11 reprobe Pass
  executed declined 0 isolated (1 multisample, 10 raytracing
  bind_point; chunk-context/load instability), so
  deterministic Pass→Fail 0. The intermediate build's 16 new
  declines are retired by changes 3–4 above; no other
  accounting movement.
- Regress 6,407/6,407 Pass, 0 declines.
- Goldens byte-exact ×6, two rounds (triangle c04b34ff…,
  texquad 0904bd97…, Mandelbulb e05bda4d…, SAXPY 9b86fc53…,
  reduce 62778836…, rtquery dd9cc4b6…).
- Block chain `run_m5.sh` solo from cold: ALL M5 GATE RUNS
  PASSED (M2/M3/M4/M5).

Deferred to the CI recount: full-set judgment of the widening
(every one-element float32 VS pipeline in the mustpass set
newly translating, incl. any VS array-offset store beyond the
sample), and the defect-13 ledger retirement.

## Ledger consequence

Defect-13: 216 → 180 expected at the next recount (the 36
vertex cases retire; geometry/tessellation 108 + mesh/task 72
remain — no sim stage path, a scope decision, not a bundle).
The ledger file itself is untouched here; retirement is
recount-time. No bounded refusal prevents those 180 crashing
(refusal is the crashing native fallback); status quo remains
ledgered, gate green via baseline.
