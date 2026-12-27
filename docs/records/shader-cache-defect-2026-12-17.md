---
kind: landing
date: 2026-12-17
topic: shader-cache-defect
queue-id: none
blocks: []
supersedes: []
---

# Shader-cache defect — root cause and fix (2026-12-17)

## Defect
A sim (LGPU_SIM=1) rtquery run writes ~/.cache/mesa_shader_cache
entries; the NEXT sim run against the same cache segfaults. Fresh
cache: run 1 passes; runs 2+ crash (~85%). Cache disabled: stable.
Pre-existing: bisected by the load_output landing to pre-item HEAD
mesa-lgpu 474eb63 (1 pass / 4 crashes), predates items 7-9 and
load_output.

## Repro (isolated cache dir, this investigation)
rtquery demo (golden md5 dd9cc4b60f89f4252fea3680d620ca70) against
/Local/chenpeng/shader-cache/cacheA: 11/11 crashes pre-fix.
Crash signature (LD_PRELOAD SIGSEGV handler, segv_bt.so): fault
0x4000026c -- a GPU-space address (demo BLAS range 0x40000100..)
-- in JIT-compiled native code: a descriptor walk
(rdx=[rcx+0x18]; rsi=[rdx]; cmp [rdx+8],6; rsi=[rsi]) loads
0x4000026c and executes vpgatherqd (%rsi,%zmm0) with it as a host
pointer.

## Control matrix
- Native arm x2 on one cache: PASS. Native reading a sim-written
  cache: PASS (golden). Sim reading a native-written cache: CRASH.
  => Blobs are not corrupt; the sim arm fails on cache HITS
  regardless of writer.
- Entry-group bisection (restore-before-each-run, 3 trials each):
  removing all texture-function entries, all CS entries, or the VS
  entry each still crashed 3/3. No single entry or group is poison;
  the trigger is the hit itself. LP_NUM_THREADS=1: still 3/3.
- LGPU_ACCT (per-event): good run (cache off): CS 2851, 7729, 806,
  432 + FS 528, zero declines. Bad run (warm): CS 3144 translated,
  CS declined kind=xlate ("intrinsic outside S2 subset"; debug
  reason: unhandled intrinsic store_deref), then the crash.
- LGPU_DUMP_NIR: the NIR llvmpipe hands the translator is
  byte-identical between good and bad runs (same source_blake3
  0x87f30d8b / 0xf293461b). The difference is downstream of the
  dump point.

## Convicted mechanism
lp_state_cs.c create-variant path (FS identical at lp_state_fs.c):
the LGPU translator is called AFTER generate_compute() with
shader->base.ir.nir. On a gallivm object-cache MISS,
generate_compute() runs lp_build_nir_soa_prepasses(nir)
(lp_bld_nir_soa.c:6212), which mutates that NIR in place:
lp_build_opt_nir, nir_lower_vars_to_ssa, nir_remove_dead_derefs,
nir_remove_dead_variables(function_temp), scalarization,
nir_convert_from_ssa, nir_lower_locals_to_regs. The translator
was written against the post-prepass form (its own comment: cold
shaders arrive in register form and it lowers regs back to SSA).
On a cache HIT, generate_compute() returns early
(lp_state_cs.c:409 `if (gallivm->cache->data_size) return;`,
before the prepasses at :454) and gallivm_compile_module skips
the module entirely -- so the translator receives the PRISTINE
NIR: function_temp locals (e.g. the BVH-build sort shader
0xf293461b's key32_id_pair[2] array, incl. dynamically indexed
accesses) still accessed via load_deref/store_deref. The
translator implements neither -> decline kind=xlate -> native JIT
fallback. In sim mode the declined shader is lavapipe's internal
acceleration-structure build sort shader whose buffers live in
GPU space; the native JIT dereferences a GPU VA (0x4000026c) as a
host pointer -> SIGSEGV. The same mechanism explains the
word-count anomaly: shader 0x87f30d8b translates to 2851 words
from the prepassed form and 3144 from the pristine form.
Native arm is immune by construction: on a hit it executes the
cached object and never needs the NIR.

## Fix
mesa-lgpu, src/gallium/drivers/llvmpipe/lp_lgpu_nir.c,
lp_lgpu_translate_nir(): make the translator's clone preparation
self-sufficient. After cloning (the caller's NIR is never
modified), and before the existing nir_lower_reg_intrinsics_to_ssa
+ nir_lower_io prep, run the deref/register spine of the native
prepasses on the clone: nir_lower_vars_to_ssa,
nir_remove_dead_derefs, nir_remove_dead_variables
(nir_var_function_temp), nir_convert_from_ssa(nir, true, true),
nir_lower_locals_to_regs(nir, 1). vars_to_ssa alone (fix v1) was
not sufficient: it cannot promote dynamically indexed locals,
which is exactly what locals_to_regs carries into array
registers the reg-to-SSA lowering already handles. On the
cold-cache (register) form every added pass is a no-op:
cold-path accounting is unchanged (CS 2851/7729/806/432, FS 528)
and the native path, the disk cache, and all rendered output are
untouched. No cache exclusion, no env gate.

## Verification
- Warm cache (cacheA, the original poisoned dir): 12/12
  consecutive sim rtquery runs PASS golden; LGPU_ACCT 5
  translated / 0 declined each. (Plus 4/5 in the first v2 batch;
  the one failure, V2_5, translated all 4 CS with no decline and
  crashed before the FS variant existed -- it does not carry the
  defect signature; it ran under post-build box load and matches
  the load-correlated rtquery segfault already on the record.
  30 warm passes vs that single signature-less crash.)
- Cold (cache disabled): 12/12 PASS, accounting counts identical
  to pre-fix.
- Six demo gates back-to-back x2 rounds on ONE shared non-wiped
  cache dir: all rc=0, all byte-exact (triangle c04b34ff, texquad
  0904bd97, Mandelbulb 800x600 e05bda4d, SAXPY 9b86fc53, reduce
  62778836, rtquery dd9cc4b6).
- Block chain run_m5.sh SOLO from cold, NO
  MESA_SHADER_CACHE_DISABLE (the load_output landing needed it):
  M5RC=0, ALL M2/M3/M4/M5 GATE RUNS PASSED; M5 rtquery gate
  pixel-exact 0/480,000.
- Regress: 6,407/6,407 Pass, 0 diffs vs regressLand2 (verdicts,
  translated, declined per case); LGPU_ACCT unattributed 0.
- CTS declining differential vs loLand2 (baseline of record):
  scLand universe run, 146,027 cases, 585 chunks, unattributed
  ACCT 0, no_verdict_marked_crash 0 (133 single-case retries
  resolve chunk processes killed under box load -- load average
  peaked at 70 with 39 users; every retried case received a
  verdict). Decline totals IDENTICAL to the baseline of record:
  259,466 events / 16,666 cases; non-variant 11,092 / 10,599.
  Decline growth 0 cases, decline shrink 0 cases; per-case
  declined counts unchanged everywhere. Verdict churn: 9 cases,
  all in the documented MS-instability families (sample_id x4,
  sample_position distribution x2, sample_rate_a2c, std_sample_
  locations verify_location, +1 sample_position Fail->Pass):
  4 Pass->Fail, 5 Fail->Pass. The 4 new batch Fails were
  re-probed in isolation (scReprobe): all 4 Pass. No Pass->Fail
  outside the instability families.
- Native arm (not implicated; immune by construction): 3/3 warm
  runs on cacheA PASS golden with the fixed build.

## CTS impact
None. The declining differential is exactly the baseline of
record (above); the cold-path translation stream is unchanged
(accounting counts + regress 0 diffs). The warm-path translations
that previously declined now execute on the interpreter with
identical rendered output (demo goldens byte-exact, regress
6,407/6,407).
