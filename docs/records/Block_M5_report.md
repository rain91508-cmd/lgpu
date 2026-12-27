---
kind: landing
date: 2026-12-01
topic: block-m5-report
queue-id: none
blocks: []
supersedes: []
---

# Block M5 Report — RT traversal: rtquery pixel-exact, RT block traversal-only, LBVH build as SW + SH-C compute

Milestone M5 of the LGPU block-validation phase
(`docs/LGPU_Block_Validation_Plan.md` §6). Suite:
`blocks/harness/run_m5.sh`, run from cold state on the M5 tree —
**all gates pass, including the full M4 regression chain**
(final line of the suite log: `ALL M5 GATE RUNS PASSED`,
with `ALL M4 GATE RUNS PASSED`, `ALL M3 GATE RUNS PASSED` and
`ALL M2 GATE RUNS PASSED` inside the chain).

## Verdict

- (a) rtquery pixel-exact: readback md5
  `dd9cc4b60f89f4252fea3680d620ca70` == the golden,
  `tools/pngcmp.py` 0/480,000 mismatched. No sanctioned
  divergence class exists for this workload and none was used.
- (b) AS build through the partition: 12 firmware DISPATCHes
  (3 builds × the 4 LBVH kernels) executed as SH-C compute;
  host encode/flatten in MEM5; both BLAS byte-identical to the
  reference build's own encode; the TLAS compacted size
  (712 B) matches the reference exactly; DMA audit clean
  (41 jobs, requesters ⊆ {SUBMISSION, MEM}, 4 CT_POSTs,
  3 AS placements into GPU space, 3 encode readbacks).
- (c) Async evidence: directed test passes — RT ring burst
  in-flight peak 4 with out-of-order completion by request id;
  one warp with 2 trace.querys outstanding (per-warp peak 2)
  while a sibling warp executed during the park; a third
  query on a busy group base parks at issue.
- (d) Directed RT checker: 14/14 directed rays bit-exact vs
  the stock lavapipe reference build's own ray queries over
  the same scene (10 hits / 4 misses in the oracle population),
  plus bad-TLAS and empty-request protocol checks.
- (e) Regressions: `run_m4.sh`'s full chain green on the M5
  tree (SAXPY, reduction, mixed D3, COPY_PITCH, Spike
  differential, and the whole M3 suite: Mandelbulb
  pixel-exact vs the contract golden, M3 async directed,
  SFU differential, texquad, depthtri, TEX checker, M1, M0).

## Design as implemented

### The partition, as built

AS **build** is software, per the RT demo selection finding.
The four Lavapipe LBVH build kernels (leaf, morton_sort,
lbvh_main, lbvh_generate_ir — GLSL from the Vulkan runtime,
compiled SPIR-V→NIR by the stock flow) run as **SH-C compute**
through the M4 DISPATCH path; host encode/flatten
(`lvp_encode_as`, re-homed without its lvp device state) runs
in **MEM5**. The finished AS lives in GPU space in the real
Lavapipe layout (verified against the fork sources: header
40 B, box node 56 B, triangle node 48 B, AABB node 32 B,
instance node 120 B; node references are 32-bit
offset|type-tag). All bulk movement is Copy Engine jobs.

The **RT block** (`blocks/rt/`) is its own process and is
**traversal-only**. Its function list, exactly as built:

1. BVH node fetch (header, box, triangle, AABB, instance
   nodes, in the pinned Lavapipe layout);
2. box (dual-AABB) test, per box node over both children;
3. watertight triangle test (Mesa's shear/permutation form);
4. instance transform (world→object by the node's wto
   matrix, TLAS↔BLAS level switch);
5. traversal stack management;
6. committed-closest-hit and TerminateOnFirstHit query
   semantics (candidate/commit discipline transcribed from
   `lvp_nir_ray_tracing.c`).

Nothing else: no build, no shading, no candidate shading
callbacks. Traversal semantics were extracted from Mesa's own
ray-query lowering (`lvp_nir_ray_tracing.c` /
`lvp_nir_lower_ray_queries.c`) and re-homed as a scalar C
core (`blocks/rt/lgpu_trav.{c,h}`), the way M2 re-homed
gallivm sampling for TEX. The fork's synchronous service
(`lp_lgpu_trav.c`) is a copy of the same core; the gate-(d)
checker does **not** use it (independence, below).

### Formats (`blocks/common/lgpu_m5.h`; M0–M4 formats untouched)

- RT rings in GPU space: RTREQ (64 × `lgpu_rt_req` 1088 B),
  RTRESP (64 × `lgpu_rt_resp` 1088 B). A request carries, per
  lane: origin/direction/tmin/tmax (`lgpu_rt_lane_ray` 32 B),
  plus the TLAS GPU offset, the query flags word and the cull
  mask. A response carries, per lane, the committed hit
  record (`lgpu_rt_hit` 32 B: hit word with type in bits
  [1:0] and front-face at bit 8, t, barycentrics, primitive
  id, geometry id, instance custom index, instance node
  offset within the TLAS) and a status (OK / CANDIDATE /
  BAD_TLAS).
- AS area: three 64 KiB slots (BLAS0, BLAS1, TLAS) in GPU
  space; build scratch (the Vulkan runtime's IR BVH layout)
  in a 128 KiB GPU scratch region.
- `lgpu_draw_state5_ext` (104 B, chained after the M3 const
  ext under a new bit of the draw state's reserved word):
  TLAS offset + AS slot ordinal, FS SSBO GPU offsets by
  binding, and the cbuf1 descriptor-set buffer offset.
- Kernel bundles for the build kernels live in a new BUNDLE5
  area (128 KiB slots; morton_sort's word stream does not
  fit bundle4's 32 KiB slots). LBVH kernel arguments
  (40–72 B) exceed `lgpu_cs_desc.push` (16 B), so a
  reserved-field convention carries them: `LGPU_M5_DESC_PUSH_EXT`
  in `reserved0`, the push block's GPU offset in
  `reserved[0..1]`, its length in `reserved[2]` — the pinned
  struct itself is unchanged (finding F-M5-PUSH, below).

### The trace send (pinned at M5, errata E-M5-1/2/3)

COMP translates `rayQueryEXT` to a new send-class
instruction, pinned in `isa/lgpu_isa.py` and the ISA spec
§8/§9 with errata in `docs/Shader_ISA_Bringup_Plan.md`:

- `trace.query`: custom-1, funct7 = 0x7F (the spec's reserved
  RTU slot), funct3 = 0. XS form mirroring tex: rd = the
  f-register group base B (B ≤ 24); at issue f[B..B+7] =
  origin.xyz, direction.xyz, tmin, tmax; on completion the
  group holds the 8-word hit summary in place. rs1 = the
  TLAS handle; rs2 packs ray flags (bits [15:0], SPIR-V
  RayFlags values) | cull mask (bits [23:16]). All 8 summary
  registers are pended in the scoreboard at issue.
- The translator emits one `trace.query` per ray-query
  object (at its first `rq_proceed`); the remaining
  committed getters are served from the summary group, and
  instance-node getters (instance id, ObjectToWorld /
  WorldToObject, object-space ray) lower to ordinary loads
  from TLAS handle + instance node offset + the node's
  field offsets — the scoreboard park on the pending
  summary covers those loads.
- FS SSBO bases are pinned at param qwords 52..67 (E-M5-2);
  ballot/vote/activemask and shfl are pinned (E-M5-3) —
  the LBVH kernels are their first consumers.
- Opaque subset, stated plainly: the translator emits
  `trace.query` only when the initialize flags are a
  compile-time constant carrying Opaque (the ray flag then
  makes every accepted hit commit in the RT block, so the
  one-shot send is exact for any scene). Non-constant or
  non-Opaque flags decline. AABB (procedural) candidates and
  non-opaque candidate flows break the one-shot model: the
  RT block reports them with status CANDIDATE and SH faults
  (documented subset boundary; the gate workloads contain
  no AABB geometry and no non-opaque flow).

### SH→RT async discipline (G7 mirrored)

`trace` is a suspension cause beside `tex` in SH's resident
-warp scheduler: the warp issues up to the bounded per-warp
outstanding queue (`LGPU_RTQ_DEPTH` = 8; the translator's
two group bases, 16 and 8, make 2 queries concurrently
outstanding per warp in practice — a third issue on a busy
base parks at issue), the scoreboard parks only on consuming
a pending summary register, responses are installed by
request id across slots (out-of-order completion across
warps is normal), and the RT block serves its ring with the
M3 TEX block's in-flight table + rotating cursor discipline
(in-flight cap 16), so bursts complete out of order by
construction. In the sign-off render: 45,068 trace sends,
45,068 scoreboard parks, 73,820 slices executed by other
warps while one was parked on a query.

### AS build flow (four submissions)

lvp interleaves build→encode per AS because the TLAS leaf
kernel reads the referenced BLASs' **encoded** header bounds
(finding F-M5-INTERLEAVE). MEM5 therefore sequences:
submission 1 = BLAS0's 4 DISPATCHes → MEM5 encodes BLAS0 →
submission 2 = BLAS1 → encode → submission 3 = TLAS →
encode, place TLAS + draw state → submission 4 = the DRAW2
draw. Scratch sizes are MEM5's re-implementation of the
Vulkan runtime's `build_state_init` arithmetic and matched
the reference build's own scratch sizes exactly
(248/332/724 B). Kernel grids follow lvp's
`dispatch_unaligned` remainder form (finding F-M5-UNALIGNED).

### Translator widening (fork, M5)

Zero declines over the exercised set, cold cache. New in
COMP's translator: ray queries (above); array registers
(demoted to frame slots); global atomics (RISC-V AMO via
LLVM AtomicRMW); subgroup intrinsics at subgroup size 8
(ballot/vote/shfl pinned forms, shuffle via absolute-lane
shfl.idx); ALU additions (idiv/udiv/irem/urem, bit_count,
ufind_msb/ifind_msb, isign, iabs, f2f32 from f16/f64,
narrow load_const); a barrier fix (bar.wg only at workgroup
execution scope — generate_ir's memory-only barriers would
otherwise corrupt the CS generation scheduler); the
pipeline guard that stops lavapipe from inlining ray-query
traversal ahead of the FS seam (under `LGPU_SIM`); and
two-attempt code generation (finding F-M5-CODEGEN).

## Gate evidence

### (a) rtquery pixel-exact

```
rtquery block render md5 dd9cc4b60f89f4252fea3680d620ca70 (golden dd9cc4b60f89f4252fea3680d620ca70)
check ok: rtquery readback md5 == golden
mismatched pixels: 0 / 480000
m5_stat: trace_sends=45068 trace_parks=45068 trace_hwm=1
         full_parks=0 slices_while_parked=73820 build_dispatches=12
rt stats: requests=45068 lanes=715935 hits=284059 misses=431876
          faults=0 box=2088013 tri=552209 inst=407664
```

Trace sends are data-dependent (the shadow query issues only
on a primary hit), so there is no fixed send count; the
harness checks the invariants instead: SH sends == RT
requests, hits + misses == active lanes, both populations
present, zero fault responses, zero SH/RT error counters.
The render's per-warp trace HWM is 1 by construction of the
shader (primary consumed before the shadow issues); the
≥2-outstanding evidence is gate (c)'s directed test.

### (b) AS build evidence

Firmware DISPATCH count == 12 and CS wg_done == 12 (3 builds
× leaf/morton_sort/lbvh_main/lbvh_generate_ir), CS warps 57.
Kernel word streams (COMP5 cross-checks the rtquery run's
dumps word-for-word against the rtbuild bundle): leaf 2494,
morton_sort 16981, lbvh_main 773, lbvh_generate_ir 378.
AS residence checks read the GPU-space slots back: headers
sane (compacted 152/208/712 B, leaf offsets 96/96/208,
instance counts 0/0/4); TLAS instance 0 references the BLAS0
slot with custom index 0 and visibility mask 0xFF. Both BLAS
encodes are byte-identical to the reference build's own
encodes of the same scene (verified during bring-up over
152/208 B). DMA audit: 41 jobs, every job done, requesters
⊆ {SUBMISSION(1), MEM(2)}, exactly 4 CT_POSTs (3 builds +
draw), 3 AS placements into AS5, 3 GPU→host encode
readbacks — all bulk movement is Copy Engine jobs.

### (c) Async evidence (`checker/m5_async_diff.py`)

```
P0 burst: RT in-flight peak reached 4; out-of-order
  completions observed (c[6] >= 1); payloads match the
  single-post references per request_id
M5 evidence P1: trace_sends=2 trace_parks=1 trace_hwm=2
  slices_while_parked=1
M5 evidence P2: trace_sends=3 trace_parks=2 (third query on
  the busy group base parked at issue)
M5 ASYNC DIRECTED PASS
```

P1's warp A issues two trace.querys (hit at group base 16,
miss at base 8) before consuming either; warp B (a 300k
-iteration ALU sibling) executes during A's park; both
fragments match the P0 single-post references bit-for-bit.

### (d) Directed RT checker (`checker/m5_ray_diff.py`)

The reference is **independent of the block's traversal
code**: the oracle is the stock lavapipe reference build
itself, running a directed-ray micro-workload
(`tests/workloads/rtrays.c` + `rtrays.frag`: a 14×1
offscreen render, one FS ray query per ray, against the same
scene AS built by the reference build, hit records to an
SSBO, AS bytes dumped). The checker relocates those exact
AS bytes into the AS5 slots (patching only the instance
bvh_ptr device VAs to slot offsets) and posts the same rays
to the real `lgpu_rt` binary over the pinned rings;
responses are compared bit-exact (type, t as raw bits,
barycentrics, primitive id, geometry id, custom index,
instance id via the node offset, front-face bit).

Coverage: clean miss; camera-center primary; closest-hit
ordering across both BLAS geometries; each of the 4 instance
transforms; the shadow query's TerminateOnFirstHit
semantics; both of the quad's two triangles and a ray
through their shared diagonal (watertightness); back-face
under CullBackFacing with an instance cull-disable;
tmax-range miss; cull-mask visibility miss.
Result: `M5 ray checker GATE PASS (14/14 directed rays
bit-exact)`; oracle population 10 hits / 4 misses. Protocol
checks: a bad TLAS offset returns status BAD_TLAS; an empty
request returns OK with a zeroed lane.

Does **not** cover: AABB/procedural geometry (the scene has
none; the block reports CANDIDATE — the opaque-subset
boundary), non-opaque any-hit candidate flows, multi-level
TLAS nesting (instances of instances), and SBT record
fetching (rtquery's SBT offset is 0 and no hit shader runs).

### (e) Regressions

`run_m5.sh` step 5 is `run_m4.sh`, whose chain is the whole
M3 suite inside the M4 suite inside M5: SAXPY bit-exact
(1,048,576/1,048,576), reduction bit-exact (4096/4096,
bar.wg releases exact), mixed D3, COPY_PITCH, Spike
differential 8/8, Mandelbulb pixel-exact vs the contract
golden, M3 async directed, SFU differential, texquad,
depthtri, TEX checker, M1 triangle, M0. Suite tail:

```
ALL M2 GATE RUNS PASSED
ALL M3 GATE RUNS PASSED
ALL M4 GATE RUNS PASSED
ALL M5 GATE RUNS PASSED
```

## Findings

- **No grouping finding.** Traversal extracted cleanly as
  its own block at the diagram boundary (G6 (a)); the LBVH
  build ran as ordinary SH-C compute; encode stayed host
  SW. Nothing had to be fused, and nothing was worked
  around.
- **F-M5-FLAGS**: the trace RayFlags constants first pinned
  in `isa/lgpu_isa.py` assigned SkipClosestHitShader's bit
  (0x008) to SkipTriangles, shifting every cull/skip bit
  from there one position. rtquery's two flag words (0x1,
  0x5) were unaffected, which is why the fork render stayed
  pixel-exact; only gate (d)'s cull-flag ray exposed it.
  Corrected to the SPIR-V masks at every site (ISA pins,
  generated enc.h copies, both traversal copies, the
  checker workload) with a correction note appended to
  erratum E-M5-1.
- **F-M5-WINDOW (address forms)**: GPU-space data structures
  written by host SW carry GPU **offsets**, not SH pointers
  — a host process cannot mint SH addresses (G1's separate
  spaces). Two consumers forced the issue: the LBVH kernels'
  push arguments (buffer_reference addresses are offsets),
  and the FS's cbuf1 descriptor-set buffer, whose SSBO
  record the shader uses directly as its load base. SH
  therefore runs **every** warp (CS and graphics) under the
  interpreter's offset window: guest addresses below 64 MiB
  translate into GPU space, pointer-form launch state SH
  itself publishes passes through. This is an interface
  fact for M6's format documentation: block-visible memory
  values are offsets; pointers exist only inside one
  process.
- **F-M5-CODEGEN (fork translator)**: neither RISC-V
  selector level survives every exercised shader. At the
  default level, SelectionDAG silently drops five reachable
  blocks of morton_sort (261 blocks) — the setrecon fixup
  catches it (43 of 48 labels). At CodeGenLevelNone
  (FastISel) nothing is dropped, but the fractal FS bloats
  from 19,594 to 51,216 words (~200 KiB of .text) and its
  reconvergence offsets pass setrecon.far's ±128 KiB reach
  — the fixup catches that too. COMP now emits at the
  default level first and retries at None on any object or
  fixup rejection, each attempt from a **fresh clone** of
  the module (the default pipeline mutates the module it
  runs on; with a shared module the retry reproduced the
  first attempt's object exactly). A program is accepted
  only from a fully checked attempt; both failing is a
  decline. This defect was invisible until gate (e) ran the
  M3 fractal gate on the M5 fork — the M5 capture set
  (rtquery + the four kernels) passes at either level
  individually.
- **F-M5-INTERLEAVE**: AS builds are not three independent
  kernel batches. The TLAS leaf kernel dereferences the
  referenced BLASs' encoded headers, so build/encode
  interleave per AS exactly as lvp sequences them. The
  partition absorbed this in MEM5's submission sequencing
  (four submissions); no format changed.
- **F-M5-UNALIGNED**: lvp's `dispatch_unaligned`
  remainder-workgroup form (a final workgroup with a
  partial lane count and a grid base) has no representation
  in the pinned `lgpu_cs_desc` (no grid-base field). MEM5
  supports counts below the subgroup size 8 exactly — every
  dispatch in this scene — and fails loudly above. M6
  carry-in: a grid-base convention or a desc extension
  decision.
- **F-M5-PUSH**: the LBVH kernel argument blocks (40–72 B)
  exceed `lgpu_cs_desc.push` (16 B). Carried by the
  reserved-field convention in `lgpu_m5.h` (PUSH_EXT flag +
  offset/length in reserved words), the M3/M4 pattern; the
  pinned struct is unchanged, but M6's interface docs
  should record the convention as part of the CS descriptor
  format.
- **F-M5-DOORBELL**: the M0–M4 single-submission flow masked
  that EXEC's HAL wakes on doorbell **change**; a second
  submission posted with a constant doorbell/seq is never
  consumed. SUBMISSION5 carries the per-submission token in
  both the CT message seq and the H2G doorbell. Worth an
  explicit line in M6's submission format documentation.
- **F-M5-WAIT**: EXEC's per-request block-status wait
  (2×10⁸ spins) was calibrated for M1–M4 latencies and is
  20× below EXEC's own drain waits; an RT-latency-bound
  draw (45k sequential-ish RT round trips through RAST's
  flow control) exceeded it while still making progress.
  Raised to 4×10⁹ with the calibration recorded in the
  firmware source. Liveness calibration, not a semantics
  change — the 0xDEAD hard-failure path is unchanged.
- **F-M5-ORACLE (reference-build defects, not LGPU's)**: the
  stock build segfaults on (i) compute-shader ray queries
  (its CS ray-query JIT path) and (ii) unguarded
  committed-payload getters on a miss (instance_addr
  dereference at 0x8). Gate (d)'s oracle therefore uses the
  fragment form with hit-guarded getters — the same
  discipline rtquery.frag itself uses.
- **Watch item (M4 carry-in) did not trigger**: no LBVH
  kernel and no part of the rtquery path issues a tex-class
  send from a compute context; the kernels use global/shared
  memory, atomics and barriers only. CS warps still fault on
  tex sends, as at M4.
- **Warm-cache discipline**: Mesa's disk cache is not keyed
  by the LGPU switches and produced false declines twice
  during M5 bring-up; `harness_m5.py` wipes its scratch and
  both shader-cache dirs itself, and every gate number in
  this report is from cold caches.

## M6 carry-ins

1. F-M5-UNALIGNED: decide the grid-base convention (or a
   `lgpu_cs_desc` extension) so `dispatch_unaligned` is
   representable for counts ≥ subgroup size.
2. F-M5-WINDOW + F-M5-PUSH + F-M5-DOORBELL: the interface
   format documentation should state the offset-form rule
   for block-visible memory values, the CS descriptor
   push-extension convention, and the doorbell-change
   submission semantics.
3. The G7 memory-model clause for the ISA spec (a warp's
   tex/RT-class store is not visible to its own later loads
   until a sync point) — already M6's, per the G7 ruling.
4. E-M5-3's deferred XW member-mask operand for the
   collective instructions (ballot/vote/shfl are pinned
   without it; the ISA §5 signatures carry explicit masks).
5. The opaque-subset boundaries (non-Opaque/non-constant
   flags decline; AABB/non-opaque candidates fault at SH)
   if a future workload needs candidate flows — that would
   be a translator + RT-format milestone, not a patch.
6. F5 (COMP translator-as-library) remains deferred from
   M2, unchanged.
