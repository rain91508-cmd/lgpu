---
kind: landing
date: 2026-12-23
topic: vs-shimfixes
queue-id: none
blocks: []
supersedes: []
---

# VS shim fixes landing record — Landing 1 of 2 (691 divergences)

Date: 2026-12-23 EST. Diagnosis: /Local/chenpeng/vs-widening-diag/
DIAGNOSIS.md (recount6 STOP: 691 new divergences admitted by the
B-VSGLOBAL one-element VS gate). Work dir /Local/chenpeng/
vs-shimfixes/. Mesa fork only; spike and lgpu model untouched.
Local commits only; no pushes, no CI dispatched. Landing 2
(draw_id + VS f64 stores, 1,256 declines) follows separately;
the 6 frame-bound declines stay ledgered.

## Mechanisms and fixes as landed

1. Multiview 494 — VS shim indexed the viewport array by view_id
   (lp_lgpu_vs.c, pre-fix :648 `viewports[view_id]`); native
   generate_viewport always reads viewports[0], gl_ViewIndex
   selects the framebuffer layer, not the viewport. These
   pipelines set exactly 1 viewport, so view 1 read unset/stale
   viewports[1] and collapsed. Fix: `viewports[0]` (both element
   branches share the path); view_id=0 population bit-identical.
   Same landing, the diagnosis's optional mirror:
   writes_viewport_index bypass — prepare now sets
   bypass_viewport = has_gs_or_tes || key->bypass_viewport ||
   info.writes_viewport_index, exactly native draw_llvm.c:1668-69,
   so a gl_ViewportIndex VS is not double-transformed (post-VS/
   clip stages apply viewports[viewport_index]).
2. Interface_matching 196 (98 in_block + 98 loose_var) —
   lp_lgpu_vs_prepare claimed generic output entries per variable,
   but component-packed variables share one driver_location, so
   scalar x4 claimed 4 entries against 1 distinct slot -> poison
   -> clip-all. Fix: claim per distinct translator slot; a slot
   already claimed by a packed sibling keeps its mapping and is
   not counted again; poison only on distinct-count mismatch or
   table overflow. Distinct driver_locations in NIR variable
   order pair with generic info indices in order (dense ascending
   assignment); partially overlapping packed arrays claim their
   unclaimed tail in ascending order under the same argument.
   Gate comment corrected: the key's distinct-slot bound alone
   never made prepare poison-free (clip/cull, non-NIR, position
   shape, distinct-count mismatch are prepare-side facts).
3. graphics_library.misc 1 — VS writes gl_ClipDistance[5] +
   gl_CullDistance[3]; gate admitted, translator succeeded,
   prepare poisoned on num_written_clipdistance (a fact the
   variant key does not carry) -> clip-all. Fix: install-site
   predicate in draw_llvm.c (draw_llvm_create_variant, both
   element branches): a VS writing clip/cull distances is
   refused the shim and keeps native JIT. Permanent predicate;
   full clip/cull carriage is a deferred bundle (leftover).

## Verification (final build = installed prefix containing exactly
## the landed source; build1.log after source mtimes)

Pre-fix prefix on the same lists reproduced the diagnosis:
multiview subset 18/22 Fail (mosaic), interface subset 44/44
Fail, gfxlib 1/1 Fail, overlapping 26/26 Pass, controls Pass.

Directed 691, run twice on the final build (directed + recheck,
identical accounting):
- multiview 494/494 Pass EXECUTED, translated 1976, declined 0.
  Overlapping-26 subset: 26/26 Pass executed, declined 0. It also
  passed locally pre-fix (clip path masked the zero vp[1]); the
  CI-only failure's stale-vp[1] explanation remains flagged, not
  proven — local proof for overlapping is the CI recount's.
- interface 196/196 Pass EXECUTED (98 in_block + 98 loose_var),
  translated 392, declined 0.
- graphics_library 1/1 Pass, declined 0, via native VS +
  sim FS (predicate refusal, not VS-executed): debug log shows
  FS translated twice, no VS translation; translated=2 is the
  two FS modules. Full clip/cull carriage deferred.
- directed36 (defect-13 vertex) 36/36 Pass executed declined 0;
  declined16 16/16 Pass executed declined 0; controls 3/3 Pass
  (3 xlate declines = draw_id forms, Landing 2).

Sampled differential: sample 5,823 (identical list to
B-VSGLOBAL) vs xlate-vsglobal runs/sample2 baseline:
Pass->Pass 5,812, Fail->Pass 11, Pass->Fail 0, declined 0.
The 11 are the baseline's known multisample flips, reprobe-
proven Pass in the B-VSGLOBAL landing; two compute cases differ
only in translated-module count (verdict Pass both). Deterministic
Pass->Fail = 0. Local-vs-deferred: directed + sample + regress
are local; full-set judgment (incl. overlapping-26 under CI
chunking and the 691 transitions) is the CI recount's, per the
user's amendment. Expected recount movement: diverged
871 -> 180 (defect-13 remainder), PASS-ON-LGPU +690 (gfxlib
Passes via native VS, FS on LGPU), fallback unchanged 1,262
until Landing 2.

Regress 6,407/6,407 Pass, declined 0, identical to the
B-VSGLOBAL regress2 baseline (changed 0). Goldens x6 byte-exact,
2 rounds, md5s identical to B-VSGLOBAL (tri c04b34ff, tex
0904bd97, fractal e05bda4d, saxpy 9b86fc53, reduce 62778836,
rtquery dd9cc4b6). Block chain run_m5.sh SOLO from cold
(m4-runs/m5-runs moved aside): ALL M2/M3/M4/M5 GATE RUNS
PASSED, rc=0. No stop-rule events: no newly-executing Fail in
any shape.

## Leftovers

- Full gl_ClipDistance/gl_CullDistance carriage in the VS shim
  (deferred bundle; install-site refusal is the disposition).
- Overlapping-26 CI proof (stale-vp[1] flagged, not proven).
- writes_viewport_index bypass landed as mirror; no directed
  gl_ViewportIndex population was in the 691 — covered by
  sample/regress differential only.
- Adjacent latent, separable (diagnosis): mixed-kind/interp
  packed vars in collect_io_info, unpopulated.
- Landing 2: draw_id CSR + VS f64 stores (1,256 declines);
  6 frame-bound declines ledgered.
