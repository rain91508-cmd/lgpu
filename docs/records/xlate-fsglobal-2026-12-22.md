---
kind: landing
date: 2026-12-22
topic: xlate-fsglobal
queue-id: none
blocks: []
supersedes: []
---

# xlate B-FSGLOBAL landing — 2026-12-22

Bundle 3 of 4 (B-OUTARRAY → B-F64IN → B-FSGLOBAL → B-LODQ), user ruling
2026-12-21. Census: `xlate-census2/CENSUS.md` §2.4/§5. Starting tips:
mesa-lgpu `lgpu-sim` 07bb817, lgpu `master` c7f4ed7, spike a2d4582
(untouched). Local commits only; no pushes, no CI.

Population: 44 cases / 50 local events (53 CI events) declining on
`compute intrinsic in non-CS stage`: 36
`glsl.atomic_operations.*_fragment_reference`, 7
`pipeline.*.misc.color_write_mask_none`, 1
`glsl.helper_invocations.load_from_address`. Defect-13 crash-riders
(Pass in reference, Crash via native fallback in sim).

## Mechanism

`src/gallium/drivers/llvmpipe/lp_lgpu_nir.c` (+29/−3): new
`cs_or_fs_stage()` at line 4326 admits MESA_SHADER_COMPUTE and
MESA_SHADER_FRAGMENT, replacing the `cs_stage()` gate at exactly three
sites: `nir_intrinsic_load_global` (6732), `nir_intrinsic_store_global`
(6743), `nir_intrinsic_global_atomic`/`_swap` (6946). FS address chains
already bottom out in published FS param areas (load_ubo/load_ssbo/
store_ssbo/load_const_buf_base_addr_lvp already admitted);
`cs_load`/`cs_store`/`emit_atomic_rmw` are stage-agnostic, and FS
`ssbo_atomic` already rides the same atomic machinery.

Named boundary (§5 refusal kept): every other `cs_stage()` site is
unchanged — workgroup/local/global invocation sysvals, shared
load/store/atomics, scratch load/store, barrier, subgroup id still
decline in FS; VS global forms still decline. Only global-address
memory forms open.

## Helper-lane suppression — shown, not assumed

Code path: FS shim (`lp_lgpu_fs.c` ~3196–3217) launches helper lanes
born-dead (`initial_dead = ~iter_mask`, `initial_mask = 0xFFFF`);
interpreter (`lp_lgpu_interp.c` ~829) seeds the killed mask with
`initial_dead`; ordinary/FP stores are gated on not-killed (own-stack
exemption is lane-private data flow only); AMO case 0x2F (~1220) does
only an emulated read on killed lanes (in-range current value,
out-of-range 0 per item-6 ruling A), with memory-modifying
`atomic_op` calls only in non-killed branches. Killed-lane AMOCAS
read returns current value, so the 64-bit CAS loop exits without
writing.

The directed `fragment_reference` tests guard with
`if (!gl_HelperInvocation)`, so they alone do not prove unguarded
suppression. Dedicated probe (`xlate-fsglobal/probe/`): 64×64 diagonal
triangle, buffer_reference push-constant address, NO helper guard,
unguarded `atomicAdd` u32/u64/f32 + `store_global` slot write +
`load_global` magic check. Sim = native exactly: covered 2016,
quad-rounded 2112, stamp-rounded 2176; counters u32/u64/f32 all
exactly 2016 (live-fragment count, not quad/stamp-rounded);
helper_slot_writes 0, slots_bad 0, magic_bad 0. PROBE PASS both arms.

## Directed result / defect-13 disposition

44/44 Pass EXECUTED, declines 0 cases / 0 events, translated 45,
unmasking 0 (no new-reason declines behind the gate). All 44 former
Crash riders now Pass executed: this slice of defect-13's 260 is
retired-in-substance. Diverged ledger not edited; ledger retirement
is recount-time. Stop rule not triggered; no sub-shape re-refused.

## Verification (final build)

- Pilot 4/4 Pass executed, declined 0.
- Directed 44/44 Pass executed, declined 0/0, translated 45.
- Regress 6,407/6,407 Pass, declined 0, translated 6,533.
- Goldens byte-exact ×2 rounds: triangle c04b34ff…, texquad
  0904bd97…, Mandelbulb e05bda4d… 800×600, SAXPY 9b86fc53…, reduce
  62778836…, rtquery dd9cc4b6….
- Block `run_m5.sh` solo cold rc=0 (M2/M3/M4/M5 gates passed).
- Universe differential 146,027 vs B-F64IN (f64inLand): key-equal,
  declines 0/0 both, decline-increased 0, no new kinds, no-verdict 0.
  Transitions: Crash→Pass 1, Pass→Fail 18, Fail→Pass 5. Reprobe of
  all 24 verdict-changed: 24/24 Pass executed declined 0 —
  deterministic Pass→Fail 0. The 18 Pass→Fail are one chunk-context
  cluster (single chunk, image.atomic_operations.add, CS load fault
  at GPU 0x40 under load), reprobe-proven Pass; the directed 44 are
  not in the local universe, so no deterministic movement is
  expected or seen.
- Translated 371,901 vs 370,170 (+1,731): accounting-changed 1,071
  cases, deltas +1/+2/+3/+4 (562/290/190/5), one −1, 23 zero
  (verdict flips). Explained by harness chunking (below): chunk-size
  25 means more deqp processes and less in-process pipeline/shader
  cache reuse, so shared-shader families (pipeline variants, blit)
  re-translate at chunk boundaries; retry accounting 39 vs baseline
  144 also merges differently. No decline or verdict effect.

Universe harness note: jobs=4 throughout. Three chunk-size-250
attempts were discarded in full under sustained parallel-agent load
(22–88; monster coopmat chunks heading for the 3600 s chunk timeout
plus sequential isolated-retry cascade). The accepted run used
`--chunk-size 25` (wall 18,862.8 s, 5,842 chunks, 39 retries,
no-verdict 0) — per-case verdict/accounting comparability unchanged,
chunking is harness mechanics; the translated-count delta above is
its visible signature and is explained, not hidden.
