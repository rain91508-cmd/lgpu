---
kind: landing
date: 2026-12-01
topic: block-m3-report
queue-id: none
blocks: []
supersedes: []
---

# Block Validation — M3 Report: TEX Asynchronous + Implicit Synchronization (G7)

**Verdict: M3 gate PASS — all three parts.** (a) The Mandelbulb
(fractal) workload renders through the full block pipeline
pixel-exact against the LGPU-contract golden
`e05bda4d9a7a777bad0faebfe7f19f98` (0 mismatched pixels), with
the stock-golden delta at exactly the sanctioned S5 distance
(1,524 px, max channel delta 81). (b) The directed async test
proves the G7 behavior against the real SH and TEX block
binaries: per-warp outstanding peak 2 with a scoreboard park and
a sibling warp executing while the first is parked; TEX burst
co-residency peak 4 with out-of-order completions and
per-request-id-correct payloads; implicit drains at endpgm and
bar.wg; the bounded per-warp queue parking at depth 8; killed
lanes' loads dropped on arrival (16/16) while their stores still
land. (c) Regressions: texquad, depthtri, triangle pixel-exact
and the M0 heartbeat green, via the full M2 suite. The S5 SFU
differential re-run against the SH block is **29,771/29,771
bit-exact** (4 REF-UNDEFINED cases tallied apart, as at S5).

One substrate defect was found and fixed on the way (F-BE-UNORM,
below): the BE blocks' float→UNORM conversion rounded half-up
where gallivm — the path that produced every golden — rounds
nearest-even. The fractal gate is the first workload whose
pixels land on exact .5 ties; it differed on exactly 7 pixels
before the fix and is bit-exact after it. No format changed
anywhere at M3; the M2 TEX interface carried the async behavior
as designed.

## The async model, as implemented

### SH block: resident-warp scheduler (`blocks/sh/lgpu_sh.c`)

The M2 shell ran one v2 warp to completion per dispatch. The M3
shell keeps up to `LGPU_SH3_SLOTS` = 8 resident warps (a slot per
in-flight Q2_SH dispatch), each with its own interpreter state,
CSR file, param block, and 32×256 KiB stack arena. One scheduler
pass is: **install** TEX responses → **launch** new dispatches
into free slots → run **one slice** per runnable warp (slot
order) → **commit** finished warps in arrival order. The ordered
commit is load-bearing, not cosmetic: it preserves the M2
depth-ordering guarantee (fragments reach BE in dispatch order)
and the firmware/GEOM `DBST == seq` waits, exactly as the
synchronous shell did. bar.wg returns from a slice as a
suspension (the workgroup is the one warp) and the warp is
simply runnable on the next pass. A fault in any slice is a hard
error, as at M2.

### The scoreboard (interpreter, `lp_lgpu_interp.{c,h}`)

The interpreter's tex callback now returns a four-way result
(`LP_LGPU_TEXCB_FAULT / SYNC / ASYNC / FULL`). On ASYNC the
interpreter marks the op's destinations **pending** in the warp
state (`pend_f` / `pend_x` bitmasks, plus `tex_out_loads` /
`tex_out_stores` counters): sample-class ops pend their f-group
in place, SIZE pends its x destination, LOAD pends its f-group,
STORE pends nothing but counts as an outstanding store. Before
dispatching each instruction, a hazard check
(`insn_access()` — a per-opcode read/write-set classifier,
including the OP-FP funct7 split, fmadd's rs3, the tex group's
in-place read, and rtwrite/zwrite's register reads) parks the
warp with `LP_LGPU_RUN_TEXWAIT` if the instruction **reads** a
pending register, or **writes** a pending register it does not
also read (WAW). The park is taken before the instruction
executes and after the reconvergence arrival for its pc was
consumed, so resumption is exact. Independent instructions and
further tex issues proceed — the scoreboard is per-register,
not per-warp.

Responses are matched by `request_id` across the slots' queue
tables and installed between slices: participating lanes only,
skipping lanes in `exec_killed`/`exec_exited` at arrival (the
drop is counted, SH c[15]); SIZE results land as u64; a FAULT
response is a hard error. Installing the last awaited response
wakes the parked warp.

### Implicit drains (G7 (ii))

`insn_is_drain_point()` — plain FENCE, the scoped
fence.acq/rel/acqrel forms, bar.wg, syncwarp, and endpgm — parks
the warp before taking effect while `tex_out_stores > 0`. A
warp therefore cannot arrive at a barrier, pass a fence, or
retire with a tex store in flight. Loads do not drain: they are
scoreboarded, and a warp may retire with loads outstanding
(their late responses find no queue entry and are discarded).

### Bounded queue (G7 (iii))

Per-warp outstanding depth `LGPU_TEXQ_DEPTH` = **8** (the ruled
floor was 4). Issuing into a full queue returns
`LP_LGPU_TEXCB_FULL` and the warp parks **at** the tex
instruction — nothing is posted — resuming when a response
frees a slot. The TEXREQ ring itself is also flow-controlled
(head − tail < 64).

### Killed lanes (G7 (iv))

Deferred kill, as the interpreter already modeled it: a store
issued before the kill completes (its request's `dead` mask is
the at-issue mask; TEX writes lanes in `part & ~dead-at-issue`,
so lanes killed *after* issue still store). A load whose lanes
are killed while it is in flight is dropped at install (above).
The observable half of the drop is the warp's suppressed
rtwrite; the drop itself is counted at SH c[15] — see the
evidence note in the directed test.

### Memory-model clause (implemented behavior)

The implementation provides **no ordering** between an
outstanding tex store and a later same-warp tex load: the load
is issued while the store is in flight, and TEX's serve
rotation may take the load first. Ordering exists only at the
drain points. That is the ruled clause (own store invisible to
own later loads until a sync point); its spec text lands at M6,
per the plan. The directed test pins the sync-point side
(store → bar.wg → load observes the store).

### TEX block: asynchronous service (`blocks/tex/lgpu_tex.c`)

The M2 synchronous loop is now a request queue with an
in-flight table (`LGPU_TEX3_INFLIGHT` = 16): each pass ingests
every pending ring request into free table slots, serves **one**
request from a rotating cursor, and posts responses as soon as
the response ring has room (a pending-post slot preserves
completion order in the ring). When an ingest batch finds the
table empty, the cursor starts at the newest entry, so a burst
completes out of order by construction — across warps *and*
within one (correctness never depends on it: responses carry
request_ids and SH installs by id). In-flight peak and
out-of-order completions are counted (TEX c[5], c[6]). The M2
checker protocol (single post/wait, doorbell = request_id)
still works unchanged.

**LOAD and STORE are implemented** in the TEX block (they were
declined at M2): per-lane level-0 descriptor fetch with the
D-ISA-13 handle rules (misaligned or out-of-table handle,
non-RGBA8 format, non-2D target, non-linear tiling → FAULT).
LOAD takes integer coordinates from the coord slots' bit
patterns and returns byte/255.0f per channel; out-of-range
lanes are dropped silently. STORE's data travels in the pinned
request's remaining payload slots — the format did not change:
coords[2] = data.r, coords[3] = data.g, lod = data.b,
level = data.a bits (the marshaling convention is documented in
`lgpu_m3.h`). Byte conversion is floor(clamp(v,0,1)·255 + 0.5),
NaN → 0. Sample-class, gather, fetch, and SIZE paths are the
M2 gallivm service, unchanged.

### Host SW, COMP, and sizing (`lgpu_m3.h`, `*_fe3/comp3/mem3/submit3`)

The fractal scene gets the v3 host set: FE3 emits the
buffer-less fullscreen-triangle scene (3 verts, no elements, one
draw, push constants {800, 600, 8, 0}); COMP3 runs the demo
under `LGPU_CAPTURE` with a **cold Mesa shader cache** (the disk
cache is not keyed by the LGPU mode switches — the reference
renders the golden policy cites are all cold-cache, and a warm
cache silently served stock-compiled shaders during M3
bring-up); MEM3 places bundle/constants/draw states; SUBMIT3
posts through the v2 firmware. Capacity growth got the sizing
treatment in `lgpu_m3.h`, not ad-hoc bumps: the fractal bundle
is 78,532 B (VS 23 + FS 19,594 words), over the 64 KiB v2
bundle regions, so BUNDLE3 is a dedicated 1 MiB region in each
space, constants get CONST3 (64 KiB), and COMP3's capture cap
is 65,536 words per stage. The push constants reach the FS
through the **M3 draw-state extension**: `LGPU_M3_DS_CONST` in
`lgpu_draw_state.reserved[2]`, with a 32 B `lgpu_draw_state3_ext`
record after the pinned 128 B draw state (M3 draw-state stride
160 B); SH publishes the constants pointer at param qword 36
(`LGPU_PARAM_FS_CONST_BASE_QW`) on FS launch. gl_FragCoord
flows as designed at S5: xy from the pix CSRs, z/w from the
position coefficients at param qword 68, which SH fills from
the RAST2 record's `pos_a0`.

### Fork fix (Mesa, whss5 checkout, not pushed)

The fractal VS has **zero vertex elements** (it synthesizes
positions from gl_VertexIndex), and the fork's VS admission
required exactly 2, so the stage was silently excluded before
translation. Two changes in the fork: `lp_lgpu_nir.c` gains the
`nir_intrinsic_load_vertex_id` lowering (VS: `csrr` of
LGPU_CSR_VERTEXID truncated to i32), and `lp_lgpu_vs.c` admits
`nr_vertex_elements == 0` under capture (no GS/TES, no
edgeflags, no user clip planes). With them, capture reports
`VS translated: 23 words, 0 interp channels, in 0 / out 2
slots` and `FS translated: 19594 words`, no declines.

## Gate evidence

Everything below is from `blocks/harness/run_m3.sh`, run from
cold state on whss5 (build, fractal gate, directed async test,
SFU differential, then the whole M2 suite as the regression
stage). Individual stages were also run standalone during
bring-up with identical verdicts.

### (a) Fractal through the pipeline — PASS

```
comp3: bundle emitted: VS 23 words, FS 19594 words,
       0 interp channels, VS in 0 / out 2 slots, 0 tex slot records
readback PNG md5 == contract golden (e05bda4d9a7a777bad0faebfe7f19f98)  ok
pngcmp vs tests/goldens/fractal_contract.png: mismatched pixels: 0 / 480000, IDENTICAL
stock delta: 1524 px mismatched, max channel delta 81 (S5 sanctioned: 1524 px, max 81)  ok
traffic: GEOM req=1 prims=3 clipped=1 | RAST req=260 stamps=30300 |
         SH req=30301 warps=30301 tex-sends=0 slices=30301 |
         TEX req=0 resp=0 | BE req=131 frags=30300 tiles-done=130
DMA audit: 9 jobs, requesters MEM + SUBMISSION only, all done
M3 FRACTAL GATE PASS
```

The contract golden itself was installed at M3 from a fresh
reference-build render (`LGPU_REF_SFU=1`, cold shader cache,
md5 `e05bda4d…`), with its provenance recorded in
`tests/goldens/PROVENANCE.md`; the stock delta was verified
independently at install time (1,524 / 480,000, max 81). TEX is
idle on this workload (the FS binds no textures) — asynchrony
is gated by (b), determinism under the scheduler by this render
(30,301 warps through the 8-slot scheduler, one slice each: the
FS issues no tex ops, so no warp ever parks).

`prims=3` is the clipper's honest output, not a defect: the
fullscreen triangle's hypotenuse (x + y = 2 in NDC) passes
exactly through the (1, 1) clip corner, the two clip-plane
intersections round to distinct vertices, and the clipped
polygon is a pentagon fanned into 3 prims (one a hairline
sliver). The sliver and the fan seams double-stamp 300 of the
30,300 stamp blocks; every affected pixel receives the same
FragCoord-exact color twice, so the output is unaffected.

### (b) Directed async test (`checker/m3_async_diff.py`) — PASS

Drives the real `lgpu_sh` + `lgpu_tex` binaries over the pinned
rings with hand-assembled FS warps and raw TEX-ring requests:

```
P0 burst: TEX in-flight peak=4, ooo completions=2, responses posted=8
  singles + burst payloads match per request_id (order-independent)
P1: SH scoreboard parks=1, outstanding peak=2, slices=3,
    slices-while-parked=1; warp A color == f32(sample1+sample2),
    warp B (sibling) color == its constant
P2: store -> endpgm: drain parks delta=1; texel (5,7) == (255,128,64,255)
P3: store -> bar.wg -> load: drain parks delta=1;
    load observes (51,102,153,204)/255
P4: nine tex.size: queue-full parks delta=1, outstanding peak=8,
    sum of all nine results correct
P5: killed load: dropped-at-install delta=16 (all participating
    lanes), warp retires, no fragment posted;
    store issued before the kill landed: texel (21,22) == (26,51,77,102)
no SH hard errors, no TEX hard errors
M3 ASYNC DIRECTED PASS
```

Evidence note (stated plainly, per the checker's docstring):
the P5 load-drop is black-box-indistinguishable from the
deferred-kill suppression of the consuming rtwrite — dead lanes
produce no output either way. Its evidence is the SH-side
counter (c[15] delta == 16, counted at install where the drop
happens) plus the install code path; the store half of (iv) is
fully black-box (texel contents in texture memory).

### (c) Regressions — PASS

`run_m3.sh` runs `harness/run_m2.sh` as its last stage:
texquad and depthtri pixel-exact through the v2 pipeline (now
with the async TEX block and the scheduler SH — response
reordering does not change results), the TEX checker
differential (40/40 cases bit-exact vs the sim service, all
four negatives faulting), the M1 harness + checker (triangle
pixel-exact), and the M0 heartbeat — `ALL M2 GATE RUNS PASSED`,
then `ALL M3 GATE RUNS PASSED` for the suite as a whole. The
TEX checker (`checker/tex_block_diff.py`) was updated for M3
scope: the M2 "tex.load unimplemented" negative is replaced by
a positive LOAD case (checked against the pattern data,
byte/255) plus a LOAD bad-handle negative; the M2 result
stands for M2.

### SFU differential vs the SH block (`checker/m3_sfu_diff.py`) — PASS

The S5 suite (sfu_cases.h, 29,775 cases, seed 20261129)
executed by the SH block as directed VS dispatches, compared
against `tools/sfu_ref.py` with sfu_diff.py's grouping:

```
sfu.rcp [in-domain]: 4137/4137      sfu.sin [in-domain]: 4135/4135
sfu.rsqrt [in-domain]: 4137/4137    sfu.sin [OUT-OF-DOMAIN]: 267/267
sfu.sqrt.approx [in-domain]: 4137/4137
sfu.cos [in-domain]: 4136/4136      sfu.exp2 [in-domain]: 4216/4216
sfu.cos [OUT-OF-DOMAIN]: 267/267    sfu.log2 [in-domain]: 4339/4339
REF-UNDEFINED: 4 cases (sin/cos of ±FLT_MAX; SH returns -inf bits)
TOTAL: 29771/29771 bit-exact
M3 SFU DIFFERENTIAL: ALL BIT-EXACT
```

## Findings

- **F-BE-UNORM (substrate, fixed at M3).** `pack_unorm` in
  `blocks/be/lgpu_be.c` and `lgpu_be2.c` computed
  `(uint8_t)(f * 255.0f + 0.5f)` — round-half-up. gallivm's
  float→UNORM conversion (lp_bld_conv.c) scales by 255 and
  rounds with `lp_build_iround`, which is round-to-nearest-even
  on SSE2. The first fractal gate differed from the contract
  golden on exactly 7 pixels; every one was an exact .5 tie in
  f32 (f·255 lands on k + 0.5; e.g. pixel (277,42) channel 0:
  f = 0x3E028283, f·255 = 32.5 in f32, half-up → 33,
  nearest-even → 32 = golden). No M1/M2 workload ever produced
  a tie, so the divergence was latent from M1. Both BE copies
  now use `rintf(f * 255.0f)` (default nearest-even mode), with
  the clamps unchanged; the full regression suite confirms no
  M1/M2 pixel moved. The TEX block's STORE conversion is a
  separate path (floor(clamp(v,0,1)·255 + 0.5), NaN → 0): no
  golden exercises tex.store yet — its bytes are pinned by the
  directed test's expectations (P2/P3/P5) — and it is not
  affected by this fix.
- **F-CLIP-CORNER (informational).** The fullscreen triangle
  clips to a pentagon, not a quad (see gate (a)); the fan emits
  a hairline sliver prim. Harmless for FragCoord-exact shaders;
  recorded because a future coverage-sensitive workload (MSAA
  at M5/M6, or a derivative-using FS) would see the seam.
- **Zero-rt fragment suppression (SH shell, M3).** The M2 shell
  posted a BE fragment for every FS warp, painting the zeroed
  rt_color of a warp that wrote nothing. At M3 that case is
  real (fully-killed warps), so `sh3_commit` posts only when
  `rt_written[0] != 0`. The case cannot arise in the M1/M2
  workloads (every FS warp writes RT 0); regressions confirm
  no change there.
- **Cold-cache discipline (COMP).** Mesa's disk shader cache is
  not keyed by the LGPU mode switches: a warm cache served
  stock-compiled shaders to an `LGPU_REF_SFU=1` reference
  render during bring-up, reproducing the stock image instead
  of the contract golden. COMP3 now runs the ICD with a fresh
  `MESA_SHADER_CACHE_DIR` per run, matching the reference
  document's cold-cache gate conditions.
- **No format findings.** The pinned M2 TEX request carried
  everything M3 needed (request_id, per-lane handles, the six
  payload slots sufficed for STORE's data under the documented
  marshaling convention). No format was extended.

## Dispositions of the M3 scope items

1. *SH warp scheduling* — done: 8-slot resident scheduler,
   slices, ordered commit (§"SH block" above).
2. *Implicit sync* — done, exactly as ruled: scoreboard (i),
   drains at bar.wg / scoped fences / endpgm (ii), bounded
   per-warp queue, depth 8 ≥ 4 (iii), deferred-kill load-drop /
   store-complete (iv). No tex.sync exists.
3. *TEX asynchronous service* — done: 16-entry in-flight table,
   concurrent multi-warp service, out-of-order completion,
   request-id-matched installation; LOAD/STORE implemented.
4. *Mandelbulb through COMP + the pipeline* — done, including
   the S5 machinery in block form (SFU via the interpreter,
   gl_FragCoord via param qword 68) and the fork fix for the
   0-element VS; no native fallback anywhere (no decline was
   met after the fix). Sizing handled in `lgpu_m3.h`.
5. *Gate* — (a), (b), (c) all run and pass (above).
6. *SFU checker* — re-run against the SH block: 29,771/29,771
   bit-exact (above).

## Commits

lgpu repo (this milestone; not pushed — canonical on whss5):

- (M3 layout + host v3) `blocks/common/lgpu_m3.h`,
  `blocks/host/lgpu_{fe3,comp3,mem3}.c`,
  `blocks/submission/lgpu_submit3.c`, `blocks/Makefile`
- (SH scheduler + scoreboard) `blocks/sh/lgpu_sh.c`,
  `blocks/sh/lp_lgpu_interp.{c,h}`
- (TEX async + LOAD/STORE) `blocks/tex/lgpu_tex.c`
- (F-BE-UNORM) `blocks/be/lgpu_be.c`, `blocks/be/lgpu_be2.c`
- (harness + checkers) `blocks/harness/harness_m3.py`,
  `blocks/harness/run_m3.sh`, `blocks/checker/m3_async_diff.py`,
  `blocks/checker/m3_sfu_diff.py`,
  `blocks/checker/tex_block_diff.py` (M3 LOAD case)
- (contract golden) `tests/goldens/fractal_contract.png`,
  `tests/goldens/PROVENANCE.md`
- (report) this file

Mesa fork (`lgpu-sim`, whss5 checkout, committed, not pushed):

- VS admission for zero vertex elements under capture +
  `load_vertex_id` lowering (`lp_lgpu_vs.c`, `lp_lgpu_nir.c`) —
  the fractal VS fix.

Spike: unchanged at M3 (`lgpu-dev` remains `edc279b`).

## M4 carry-ins

- Compute (COMP CS path + the resident-table machinery's
  CS side) and the DMA migration remain M4 scope, unchanged.
- The memory-model clause's spec text lands at M6; the
  implementation behavior is pinned by `m3_async_diff.py` P3
  and the no-ordering note above.
- TEX's serve policy (newest-first on a fresh burst) is a
  fairness-naive rotation; if M4's compute traffic starves a
  warp class, revisit with measurements — correctness does not
  depend on it.
- F-CLIP-CORNER: if a later milestone needs exact coverage,
  the clipper's corner intersections want a tie-break rule;
  not M3 work.
