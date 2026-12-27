---
kind: landing
date: 2026-12-19
topic: xlate-rtpub
queue-id: none
blocks: []
supersedes: []
---

# xlate RT-publication + B-CALL — landing record

Date: 2026-12-19 (whss5). Item: RT-dispatch memory publication,
the unblocking item named by the xlate-outcall record §3, ruled by
the user 2026-12-19; it re-applies the B-CALL inline pre-pass
(scoping: /Local/chenpeng/xlate-scope/SCOPING.md, bundle B-CALL,
3,464 cases). Outcome: **landed in full — the whole B-CALL
population converts and executes; the yield realized is the
scoping computation plus 23 further cases under the item's other
translator additions.** Trees at start: mesa lgpu-sim `e8d5f08`,
lgpu master `b420dcb`, spike lgpu-dev `6812514` untouched. Work
area: /Local/chenpeng/xlate-rtpub/ (RESUME.md; directed run tags
fix1–fix5, rtpub1–rtpub4, reprobe1 there; rtpubLand / rtpubReg in
/Local/chenpeng/succgates/runs/). Local commits only; nothing
pushed.

## 1. The corrected diagnosis

The outcall record framed the B-CALL execution fault as "the SBT
sits in no registered region of the interpreter's per-launch
registry". Phase 0 of this item, with registry diagnostics,
showed that framing wrong. The SBT application buffer **is**
registered globally (BindBufferMemory2 / GetBufferDeviceAddress
notes) and **is** in the launch table via
`lp_lgpu_launch_add_all`; `gpu_addr_of` on it yields a valid GPU
address. The fault is one level up: the dispatcher's first load
is of the 104-byte `VkTraceRaysIndirectCommand2KHR` that lvp
builds in its internal upload buffer and binds as SSBO[0], and
that struct's four SBT address fields hold **host pointers** —
`lvp_trace_rays` resolves the SBT addresses to host form because
the native JIT dereferences them raw. The shader reads the field
verbatim and loads at its low 32 bits, an address that names
nothing in GPU space. Registration was never missing; the struct
*contents* are host-form. Two further host-form reaches of the
same kind sat behind it, in the traversal data itself (§2.3,
§2.4). The common shape: data the driver prepares for a host
consumer (the native JIT, the host trace service) is read by a
GPU-space consumer (the sim's dispatcher shader), so the fix is
publication — translate the data at the boundary where the
GPU-space launch is assembled — never a change to the host form,
which the native path still needs.

## 2. What changed (mesa fork only, 8 files, +471/−18)

No ISA change, no interpreter change (`lp_lgpu_interp.c`
untouched in both copies; the two-copies rule not triggered), no
enc.h change (md5 `cd163142dfb98a9d869f15bffcc10aae` in all
three copies, unchanged), spike untouched.

### 2.1 Pointer-struct notes + translated-copy publication

- API (`lp_lgpu.h:158–182`, impl `lp_lgpu.c:457/482/495`):
  `lp_lgpu_note_ptr_struct(base, size, offsets, n_offsets)` /
  `lp_lgpu_forget_ptr_struct(base)` /
  `lp_lgpu_ptr_struct_note_for(base, size, out)`. A note records
  a driver-built struct whose fields hold host pointers, by
  exact (base, size) and the byte offsets of its address fields
  (≤ 8). The table (≤ 64 notes) lives under the registry lock,
  beside the descriptor notes it generalises.
- Note site (`lvp_execute.c:5209–5238`): `lvp_trace_rays` — the
  funnel for all three trace-rays command handlers — notes the
  command struct with the offsets of
  `raygenShaderRecordAddress`, `missShaderBindingTableAddress`,
  `hitShaderBindingTableAddress` and
  `callableShaderBindingTableAddress`, only when the sim is
  enabled, and forgets it after `launch_grid` returns (the call
  is synchronous, so the note's lifetime is exactly the launch).
- Publication (`lp_lgpu_cs.c`, in `lp_lgpu_cs_func` :133, the
  SSBO loop): when an SSBO publication's (base, size) matches a
  note, the CS shim publishes a **translated copy** — the noted
  fields rewritten to the registry GPU addresses of the ranges
  they name via `lp_lgpu_gpu_addr_of` — under the launch's
  region table, exactly the CB1 descriptor-heap copy pattern.
  A noted field naming no registered range refuses the launch
  (the registry cannot back the address the shader would
  dereference). The original struct stays in host form, so a
  refused launch still runs natively on valid pointers; the
  copy is freed on every exit path of the shim.

### 2.2 Descriptor-shadow AS-slot renote

`lvp_descriptor_set.c`, `lvp_lgpu_renote_set_base` (:476; AS
bindings counted at :490–493, noted at :501–528). Sets without
buffer descriptors publish through the heap copy, whose 16-byte
walk translates any resolvable field — which is why graphics
dispatchers worked once §2.1 landed. Sets **with** buffer
descriptors publish the descriptor shadow, and the renote only
ever noted buffer slots, so an acceleration-structure entry —
a bare u64 host VA in set memory — stayed host-form in the
shadow and the dispatcher dereferenced it in GPU space. The
renote now notes ACCELERATION_STRUCTURE slots too: the note's
data is the VA the entry names and its size is 0, i.e. the
shadow resolves the pointer by containment in the AS buffer's
registered range, which the bind-time note already established.
A VA naming no registered range (the capture-replay form) is
left unnoted, keeping the set memory's value, exactly as the
heap-copy publication leaves it.

### 2.3 Instance base_ptr stored as-is; host walker translates

`lvp_acceleration_structure.c:419` (`lvp_encode_as`):
`output_instance->bvh_ptr = ir_instance->base_ptr`. The encoder
previously resolved the IR instance's base_ptr — already the
app-visible address, GPU space under the sim and the host VA
natively — back to a host pointer, on the stated assumption
that the BVH is only walked in host space. The trace-rays
dispatcher walks it in GPU space. The encoded BVH now keeps the
app-visible form, and the one host-space walker, the FS trace
service (`lp_lgpu_fs.c`, `lp_lgpu_fs_trace_op` :290–347),
translates instance references in a **private TLAS copy**
before walking: each instance node's BLAS address is resolved
back through the warp's region table; the app-visible BVH is
never written. (The M5 block-chain rtquery gate exercises this
service and renders pixel-exact, §3.)

### 2.4 Scratch intrinsics

`lp_lgpu_nir.c`: `scratch_addr` (:3588) and the
`load_scratch` / `store_scratch` cases in `xlate_intrinsic`
(:5517 / :5525). Native gallivm addresses a per-thread private
buffer at `scratch_ptr + byte offset`, sized by the shader's
`scratch_size`. The model's per-lane provision is the lane's
own stack frame: one byte-array alloca in the entry block,
created lazily at the first scratch access, sized
`nir->scratch_size` (16 if zero), 16-byte aligned; accesses go
through its integer address — the per-lane stacks are
registered regions — reusing the `cs_load` / `cs_store`
component walk. The alloca is uninitialized, matching native
scratch, whose initial contents are undefined. This was the
second blocker for the pipeline_cache cases (their stage
shaders carry `store_scratch`).

### 2.5 The B-CALL inline pre-pass, re-applied as-is

`lp_lgpu_nir.c:8345–8420` (guard) and `:8471–8525`
(application, in `lp_lgpu_translate_nir`, on the translator's
clone, before any analysis). When a shader has more than one
function impl and the whole call graph is acyclic and fully
implemented (`lgpu_inline_prepass_safe` :8394 — DFS over call
edges; valid SPIR-V/GLSL admit no recursion, so the guard fires
only on malformed input), the pre-pass runs the canonical
inline recipe — lower returns, inline every callee into the
entrypoint, clean the deref casts, drop the non-entrypoints —
followed by the locals-to-registers spine, because inlining can
carry callee locals into the entrypoint. A surviving call
instruction declines with the gate's own reason, and a shader
the guard rejects keeps the multi-impl decline at the gate
(:8532), exactly as before the pre-pass existed. Single-impl
shaders — the whole previously translating population — never
enter the block.

### 2.6 Two ALU ops, and a pre-existing bcsel defect

- `nir_op_pack_64_2x32_split` (`lp_lgpu_nir.c:6954`):
  `(src1 << 32) | src0`, sources normalised to i32 first, then
  widened into the 64-bit result.
- `nir_op_b2b1` (`lp_lgpu_nir.c:6976`): bools live in i32 lanes
  as clean 0/1, so b2b1 is the identity up to the nonzero test.
- **Judgment call — the bcsel fix.** In `xlate_alu`'s
  `nir_op_bcsel` case (:6636; new branch at :6676): a 1-bit
  def's blended result was truncated to i1, violating the
  translator's bool-lane convention (comparisons zext to i32;
  the slotted reload assumes that width). This is a
  **pre-existing defect**, not part of the RT design: the newly
  translating pipeline_cache stage shaders were its first
  population to build an invalid mixed-width consumer from it,
  and LLVM rejected the module fatally ("Do not know how to
  promote this operator operand"). The fix keeps a 1-bit def's
  blend at the i32 lane width. It is landed in this item
  because this item's population exposed it; the full
  differential was watched for any movement attributable to it
  outside the RT population, and the only such movement is the
  8 ldexp conversions of §3 — no verdict changed outside the
  instability classes.

## 3. Verification (final build)

The installed build was re-verified against the source diff
before the verification runs (ninja: nothing to recompile;
install re-ran clean).

- **Directed** (bcall.txt, 3,464 cases; runs rtpub3 and
  rtpub4, two full runs on the final build): **3,464/3,464
  Pass executed — every case translated, 0 declines** — the
  scoping computation realized in full. An intermediate run
  (rtpub2) showed 3 Fail among the pipeline_cache cases
  (ahit/chit/isect); those cases Pass in the earlier fix5 run
  and in both full final-build runs. The pipeline_cache subset
  (fix5): 6/6 Pass executed, 0 declines, 0 faults.
- **Full differential** (rtpubLand vs f64Land, universe
  146,027; wall 14,783 s under heavy box contention, load
  60–78): declines **9,275 → 5,788 cases / 9,578 → 6,091
  events**. The delta is exactly −3,487 cases and events,
  decomposed without remainder: the **3,464 B-CALL cases**
  (every member converts; none still declines; all Pass),
  **15** `zero_initialize_workgroup_memory` cases under the
  scratch support (§2.4), and **8** `precision_double`
  ldexp / ldexp_subnormals cases under the §2.6 additions.
  Decline increases: **0**. No new decline kind anywhere; the
  4 `variant_cbuf_format` holdouts unchanged. Three
  translated-count-only changes, all accounted: two cases
  translate a second program under the scratch support
  (Pass → Pass), and one cooperative_matrix case records
  t 9 → 5 across chunk accountings (Pass in both runs and in
  the solo reprobe — the standing translated-count chunk
  artifact class).
- **Verdict changes** (27): Fail → Pass 16, Pass → Fail 5,
  Pass → Crash 6. The 16 and the 5 are the documented
  MS-instability families (multisample_shader_builtin
  sample_id / sample_position / write_sample_mask,
  min_sample_shading, sample_rate_a2c, sample_locations_ext)
  flipping in both directions. The 6 Pass → Crash are
  cooperative_matrix spacetodepth / tensorlayout2d cases that
  produced no verdict under load (the run's no-verdict count
  rose 1 → 7; the class's verdicts have flipped Pass ↔ Crash
  in both directions across the last three full runs, always
  through the timeout path, never a wrong result). **Solo
  reprobe (runs/reprobe1): 12/12 Pass** — all 5 Pass → Fail,
  all 6 Pass → Crash (each executes its full configuration
  sweep; the reprobe chunk's 2,533 s wall is dominated by
  these cases' genuine runtime), and the t-artifact case.
  **Deterministic Pass → Fail 0; executed DIVERGED 0 outside
  the standing ledger + MS-instability + the 4 fragcoord.**
- **Regress** (rtpubReg vs f64Reg): **6,407/6,407 Pass,
  0 diffs.**
- **Goldens**: 6/6 byte-exact ×2 rounds (triangle c04b34ff…,
  texquad 0904bd97…, Mandelbulb e05bda4d…, SAXPY 9b86fc53…,
  reduce 62778836…, rtquery dd9cc4b6…), run on the final
  build (goldens.log, GOLDENS-DONE).
- **Block chain** run_m5.sh SOLO from cold: **rc=0, ALL
  M2/M3/M4/M5 GATE RUNS PASSED** (log
  /Local/chenpeng/xlate-rtpub/m5_run.log; stale m4-runs /
  m5-runs moved aside first). The M5 rtquery gate renders
  pixel-exact (0/480,000) through the FS trace service —
  direct evidence for §2.3's private-copy walk.

## 4. Leftovers

None for this item. Standing boundaries, by construction: a
capture-replay AS VA naming no registered range stays unnoted
(§2.2), and a multi-impl shader whose call graph is cyclic or
has an impl-less callee keeps the gate's decline (§2.5) —
neither shape occurs in the population. The B-CALL bundle of
the xlate remainder is closed; the local decline ledger's
centre of gravity is now the remaining bundles (B-DERIV /
B-TXD, B-VSMEM, B-IMG64, B-SIZE, B-ALU, B-FSSMALL,
B-INTERPIDX) at 5,784 xlate cases.
