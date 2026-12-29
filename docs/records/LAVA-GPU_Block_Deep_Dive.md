---
kind: audit
date: 2026-11-28
topic: block-deep-dive
queue-id: Q12
blocks: []
supersedes: []
---

# LAVA-GPU — Block Deep Dive

**Purpose.** Take every Lavapipe function block down one level: which
Mesa 26.3.1 code it actually is, what that code does in detail, how its
data moves in LAVA-GPU (streamed between blocks, held in core-local or
slice-local SRAM, passed through the shared L2, or resident in DRAM),
and the key data structures at each hop. Where the dive exposes
something the base spec left implicit, §6 records it as a numbered
refinement. Companions: `Base_Model_Spec_LAVA-GPU.md` (the blocks and
rulings), `LAVA-GPU_HW_Architecture.md`, `LAVA-GPU_SW_Architecture_and_Mapping.md`.

Code references are to the Mesa 26.3.1 tree
(`mesa/src/gallium/{frontends/lavapipe, drivers/llvmpipe, auxiliary/{gallivm,draw}}`),
verified against the project's build on whss5.

## 0. Data-path taxonomy (used in every block entry)

| Class | Medium | Scope | Coherence | What lives there |
|---|---|---|---|---|
| **P0** | register / FIFO stream | adjacent blocks | n/a | vertices, primitives, fragment stamps, dispatch tokens — data in flight, never stored |
| **P1** | core-local SRAM/cache | one Xe-core | none (barrier-restored) | register files, L1, SLM, texture cache, RTU stack |
| **P2** | slice-local SRAM | one slice | none (single owner) | tile color/depth buffers, HiZ, vertex cache, bin staging |
| **P3** | shared L2 | whole chip | **the coherence point** | every inter-slice / CS / copy-engine transfer transits here |
| **P4** | DRAM | device | via L2 | textures, buffers, render targets (between tiles), bin arena, command buffers, page tables, shader bundles |

**Placement rule:** data sits at the lowest class whose scope covers
all its consumers for its whole lifetime, and descends only at defined
events — tile flush (P2→P4), barrier (P1/P2 visibility restored at P3),
pass end (arena released), submission (host→P4). Most of the
architecture is this rule applied 22 times.

---

## 1. Host and control-plane blocks

### FE — Vulkan frontend · pure SW
- **Lavapipe code:** `frontends/lavapipe/lvp_device.c`, `lvp_image.c`,
  `lvp_descriptor_set.c`, `lvp_formats.c`, `lvp_private.h` (all object
  structs); gallium state trackers are *not* involved — Lavapipe talks
  Vulkan directly.
- **Function in detail:** object create/destroy and lifetime rules for
  devices, buffers, images, descriptor sets, pipelines; format
  capability tables (which formats support sampling/blending/storage,
  and their HW encodings); descriptor-set layout bookkeeping (binding →
  slot arithmetic that REC and COMP both consume); feature/extension
  gating. It computes nothing about pixels; its output is *decisions
  and records* the other five SW components read.
- **Data management:** host memory only (P4 of the *host*, never
  device). Records are tens to hundreds of bytes per object; descriptor
  *layouts* are small, descriptor *contents* are built by REC into
  device DRAM tables (see TEX).
- **Key structures:** `struct lvp_device` / `lvp_physical_device`
  (capability + format tables), per-object structs in `lvp_private.h`,
  `lvp_descriptor_set_layout` (binding map consumed by COMP for shader
  interface matching and by REC for table construction).

### REC — Command recorder · pure SW
- **Lavapipe code:** `lvp_cmd_buffer.c` (recording),
  `lvp_private.h:633` `struct lvp_cmd_buffer`; commands are Vulkan
  runtime `vk_cmd_type` records plus Lavapipe extensions
  (`LVP_CMD_WRITE_BUFFER_CP`, `DISPATCH_UNALIGNED`, `FILL_BUFFER_ADDR`,
  `ENCODE_AS`, `SAVE_STATE`/`RESTORE_STATE`).
- **Function in detail:** each `vkCmd*` appends a typed record + a
  snapshot/delta of current pipeline state to the buffer's pool. The
  crucial Lavapipe fact: recording stores *host structs*, and all
  interpretation is deferred to submit time (`lvp_execute.c` walks the
  records and calls llvmpipe). LAVA-GPU inverts the split: REC emits
  the HW packet format directly (HW doc §6.1), translating bindings to
  device addresses and inserting barrier packets where Vulkan sync
  requires them, so submit is copy + doorbell.
- **Data management:** host pool memory while recording (P0/P1-host);
  at submit, the finished buffer is copied to DRAM (P4) through the
  host BAR (which transits L2, P3). Command buffers are read by the CS
  exactly once, sequentially — the cheapest DRAM traffic in the system.
- **Key structures:** the packet stream itself; per-buffer state
  shadow (current pipeline, descriptor pointers, viewport/scissor) —
  REC's copy exists so state packets are deltas; the CS keeps the
  device-side shadow (HW doc §2.1).
- **Refinement note:** Lavapipe's SAVE/RESTORE_STATE commands exist
  because a CPU executor must save its own state around internal
  operations; the HW CS needs no equivalent — internal operations
  (clears, resolves) are packets in the same stream. The extension set
  does not carry over.

### COMP — Shader compiler · pure SW
- **Lavapipe code:** `lvp_pipeline.c`, `lvp_pipeline_cache.c`,
  `frontends/lavapipe/nir/` (Lavapipe's own NIR lowering passes), then
  gallivm (`auxiliary/gallivm/lp_bld_*.c`) generating LLVM IR that LLVM
  JIT-compiles to host code; per-stage/per-state *variants* keyed by
  the state the JIT fuses in (blend, depth, sampler, format state —
  `drivers/llvmpipe/lp_state_fs.c`, `lp_jit.c`).
- **Function in detail:** SPIR-V → NIR → lowering (Lavapipe passes:
  descriptor indexing, I/O) → code generation. In llvmpipe the
  generated fragment function is a *fusion*: user shader + interpola-
  tion (`lp_bld_interp.c`) + sampling (`lp_bld_jit_sample.c` in
  gallivm) + depth test (`lp_bld_depth.c`) + blend
  (`lp_bld_blend_aos.c`). LAVA-GPU compiles only the user shader, once
  per stage (base spec P3): everything gallivm fused from *fixed*
  function becomes HW state (sampler entries, backend state template),
  and everything fused from *shader* code stays in the binary.
- **Data management:** host-only until a pipeline is created; the
  product (bundle) is uploaded once via staging → copy engine → DRAM
  (P4), then read by the CS (bind) and XVEs (fetch) through L2 (P3).
  Instruction fetch thereafter behaves like any cached read (L1i per
  core, P1).
- **Key structures:** the **shader bundle** {per-stage ISA binaries,
  state template, early-z flag, interface digest}; the pipeline cache
  (host, keyed by SPIR-V + state digest) — the cache is a data
  structure with system-level effect: it converts the ~1.3 s cold JIT
  measured in the project profile into ~0.08 s.
- **Refinement note:** variant keying disappears. llvmpipe recompiles
  the FS when blend state changes because blend is *in* the code; in
  LAVA-GPU blend state is a register write. COMP's variant space is
  exactly {stage × shader source}, which is what makes the cache small
  and the bind cheap.

### MEM — Memory management · SW policy + HW walker
- **Lavapipe code:** `lvp_device.c` (memory types), `lp_memory.c` /
  `lp_texture.c` (llvmpipe resource allocation — plain host malloc +
  layout math), `lvp_image.c` (tiling/layout decisions).
- **Function in detail (SW half):** DRAM buddy allocation, VA-space
  layout, page-table construction, image layout selection (tiled vs
  linear, mip packing), staging for uploads, bin-arena allocation and
  pass splitting (SW doc §2.4). **(HW half):** the MMU walks the tables
  (HW doc §2.4); TLBs cache translations at two levels — per-slice
  mini-TLBs (P2) and a shared TLB in front of L2 (P3).
- **Data management:** page tables live in DRAM (P4), are read by the
  walker through L2 (P3) on TLB miss, and are *written* by the host
  through the BAR ahead of the dependent submission (SW doc §6
  obligation 5). Image/buffer payloads are P4, reached via P3 always,
  and via P1/P2 only when a cache or tile buffer interposes (TEX, ZS).
- **Key structures:** page tables (format HW doc §6.4); allocator free
  lists (host); the image layout record {base VA, tiling, mip offsets}
  that becomes the image descriptor entry (HW doc §6.2).

### EXEC — Submission + Command Streamer · SW/HW split at the doorbell
- **Lavapipe code:** `lvp_execute.c` (the submit-time walk — a single
  threaded interpreter over `vk_cmd_type` records, calling llvmpipe
  entry points), `lvp_pipe_sync.c` (fences/semaphores), `lp_fence.c`,
  `lp_scene_queue.c` (llvmpipe's own pipelining of scenes — see BIN).
- **Function in detail:** the SW half (submission runtime, SW doc §2.5)
  copies buffers to DRAM, orders page-table writes, rings the
  doorbell, and reclaims at fences. The HW half (CS, HW doc §2.1)
  fetches packets, programs state, dispatches, executes barriers,
  signals fences. The Lavapipe walk is the *functional* specification
  of the CS's decode semantics — every `vk_cmd_type` case in
  `lvp_execute.c` corresponds to a packet family (HW doc §6.1) — with
  one structural change: the walk is sequential and single-threaded,
  while the CS's *dispatches* fan out to 5 slices and 2 engines; all
  ordering the walk got for free from program order must be
  re-established by packet order + barrier packets + completion
  counters (§6, R10).
- **Data management:** packet stream P4→P3→CS (sequential prefetch);
  state writes are P0 (register writes on-chip); dispatch tokens P0;
  fence/semaphore values P4 via P3 (they must be host-visible, so they
  may not live in any on-chip cache).
- **Key structures:** the packet stream; CS state shadow; completion
  counters {draws done, tiles done, copies done} that barrier packets
  wait on.

---
---

## 2. Geometry path (per slice)

### VF — Vertex fetch · HW
- **Lavapipe code:** the gallium **draw module**:
  `auxiliary/draw/draw_pt_fetch.c` (fetch), `draw_pt_fetch_shade_pipeline*.c`
  (fetch+shade pipeline assembly), `draw_pt_vsplit.c` (splitting draws
  at index-width limits); llvmpipe state in `lp_state_vertex.c`, entry
  from `lp_draw_arrays.c`.
- **Function in detail:** given a draw's element descriptors (buffer
  VA, stride, format, instance divisor) and either an index stream or
  a sequential range, produce vertices in batches of 16: read indices
  (16/32-bit), gather each vertex's elements, decode every packed
  format (normalized ints, halfs, 10-10-10-2, …) to FP32 vec4, apply
  instance-rate stepping. All gather addresses go through the MMU.
- **Data management:** vertex/index buffers are **P4 read via P3** —
  the only geometry-path DRAM reads. Sequential draws prefetch
  perfectly; indexed gathers are random within the buffer's working
  set and rely on L2 hit rate (a well-authored mesh's working set is
  small — that is what the vertex cache below exploits one stage
  later). Output is a **P0 stream** into XVE register loads at
  dispatch. VF itself holds only a fetch FIFO (a few batches).
- **Key structures:** element descriptor array (in the state packet);
  the fetch batch {16 vertices × n_attributes × vec4} — at 8
  attributes, 2 KB per batch in flight.

### SH-V — Vertex / tessellation / geometry shading · XVE execution
- **Lavapipe code:** `draw_vs_llvm.c` / `draw_vs_exec.c`,
  `draw_gs.c`, `draw_tess.c` (shader execution sides), state in
  `lp_state_vs.c` / `lp_state_gs.c` / `lp_state_tess.c`; the output
  record is the draw module's `struct vertex_header`
  (`draw_vertex_header.h`, verified): `{clipmask bitfield, edgeflag,
  vertex_id, clip_pos[4], data[][4]}` — clip position plus a flexible
  array of attribute vec4s.
- **Function in detail:** run the user shader per vertex (16-wide
  batches); emit one vertex record per vertex: clip-space position +
  all output attributes, with the clipmask precomputed (which of the
  6 frustum + user planes the vertex is outside) to make PA's job a
  mask test. Geometry shaders additionally consume/emitted whole
  primitives (they run between PA passes — see PA).
- **Data management:** attributes in **P0**; shader buffer/texture
  reads go **P1 (L1/tex cache) → P3 → P4** like any shader load;
  output records stream **P0** to PA — *except* that indexed reuse is
  captured by the **post-shader vertex cache (P2, in the GFE)**: a CAM
  keyed by (draw, vertex index) holding recent vertex records, checked
  by VF's index stream before dispatch. This cache is the difference
  between vertex shading cost ∝ vertices and ∝ index count.
- **Key structures:** the **vertex record** (= `vertex_header`):
  16 B clip_pos + 16 B per attribute → 144 B at 8 attributes; the
  vertex cache itself (sizing in §6, R3).
- **Contrast with llvmpipe:** the draw module materializes *all*
  vertices into host-memory buffers before assembly — unbounded,
  cacheless, and the reason llvmpipe's geometry path is memory-bound.
  The HW path is bounded everywhere: FIFOs + cache + backpressure.

### TG — Tessellation generator · HW fixed function
- **Lavapipe code:** `auxiliary/draw/draw_tess.c` TG carriage over
  `lgpu_tg_core.h` (ADR-0016; exactness contract ADR-0019,
  Q8.5 ruled (a) bit-exact Microsoft FXP transcription,
  clean-room rejected; the host CHWTessellator call is
  replaced by the TG model core, identical copy in lgpu
  `blocks/geom/`; the control/evaluation shaders are SH-V class,
  state `lp_state_tess.c`).
- **Function in detail:** the hull shader (on XVEs) emits per-patch
  tessellation factors + control points; TG reads the factors and
  generates the subdivided domain: point grids for quads/triangles/
  isolines at the requested spacing (equal/fractional-even/
  fractional-odd), emitting (u,v) coordinates + the index topology
  connecting them; the domain shader (XVEs) evaluates each generated
  point from the control points.
- **Data management:** patch data flows **P0** through a patch buffer
  (**P2**, small: a patch is ≤ 32 control points ≈ ≤ 4.6 KB at 8
  attributes; a handful of patches in flight per slice). Generated
  points stream **P0** into domain-shader dispatches. Generated
  indices stream through a 64-index (128 B) staging FIFO into
  the per-draw L2 index arena (**P3**, ADR-0017 Q8.2 ruled
  (a)): append-only, monotonic per draw, sized from
  factor-derived count sums so append offsets are computable
  ahead, writes no-allocate/evict-first and never through the
  texture or slice caches — write-once/read-once sequential,
  no reuse to capture. TG owns no other memory.
- **Key structures:** patch record {control-point vertex records,
  factors[6], patch id, topology/spacing mode}; staging FIFO
  (64 indices); arena descriptor {base, cap_indices, policy
  flags, append offset} per job.
- **Rate width:** parameterizable 1/2/4 points/cycle, default 2
  (ADR-0018, Q8.4 ruled (b) wider against the scalar
  recommendation): width replicated point-placement lanes
  (placement is pure per point), stitch sequencer unrolled to
  issue 2*width triangles/cycle in ring order trailing
  placement by a ring (streams overlap; cycles =
  max(point beats, index beats)); beats of width points /
  6*width indices slice the scalar stream consecutively, so
  output is bit-identical at every width. Coupled knob: SETUP
  bandwidth `LGPU_SETUP_PRIMS_PER_CYCLE` (default 1); coupling
  width >= ceil(SETUP/2) — TG must not bottleneck if SETUP
  widens past 1 primitive/cycle.

### PA — Primitive assembly, clip, cull · HW
- **Lavapipe code:** `draw_pt_post_vs.c` (clipmask testing, clipping,
  culling, viewport transform), `draw_prim_assembler.c` (primitive
  reassembly around geometry shaders), `draw_pt_emit.c`.
- **Function in detail:** assemble vertex records into primitives per
  topology (lists/strips/fans, adjacency); trivial-reject by clipmask
  AND (whole primitive outside) / accept by OR; clip partial
  primitives against 6 frustum + user planes (polygon splitting,
  interpolating *all* attributes at new vertices); back-face cull by
  signed area; perspective divide + viewport transform; select the
  provoking vertex for flat attributes.
- **Data management:** **P0** streaming; the only storage is the
  clip scratch (a clipped polygon grows to ≤ ~10 vertices — a few KB
  of FIFO). Tessellated-draw indices are read from the L2 index
  arena (**P3** via L2, ADR-0017) sequentially with prefetch on
  computable append addresses, read-once/drop; binning stays
  global as in the existing tile flow. Output: screen-space
  primitives (positions + attributes) **P0** to SETUP.
- **Key structures:** none persistent — the primitive in flight
  {3–10 vertex records + topology/facing metadata} is the structure.

### SETUP — Triangle setup · HW
- **Lavapipe code:** `lp_setup_tri.c` / `lp_setup_line.c` /
  `lp_setup_point.c` / `lp_setup_rect.c`, emitting
  `struct lp_rast_triangle` { `lp_rast_shader_inputs inputs`, then a
  trailing array of `lp_rast_plane` } (layout verified in
  `lp_rast.h`: edge planes first, then per-varying planes);
  `lp_setup_analysis.c` decides which varyings interpolate how.
- **Function in detail:** per primitive: 3 edge equations in fixed
  point; the depth plane (z as a0 + dadx·x + dady·y); per-varying
  coefficient triples (a0, dadx, dady) plus the 1/w plane for
  perspective correction; facing and signed area; the tile bounding
  box. Points/lines have their own record variants (width/round caps
  expand to quads here).
- **Data management:** input **P0**; output is the geometry path's
  first **P4 write**: the setup record appends to the bin arena via
  **P3**, through a small write-combining buffer (**P2**) so appends
  leave the slice as full cache lines. The bbox passes **P0** to BIN.
- **Key structures:** the **setup record** {header: type, bbox, draw
  id, state index (§6 R1), facing; inputs: per-varying triples;
  planes: 3 edge + depth + per-varying}. ≈ 300–400 B at 8 varyings,
  +≈ 48 B per extra varying.
- **Rate note (the D1 tax, quantified):** phase separation means every
  setup record makes a full DRAM round trip: traffic ≈ 2 × prims ×
  ~350 B. At 2M primitives/pass and 60 passes/s that is ≈ 84 GB/s —
  ~18% of the 456 GB/s budget, before textures or tile flushes. Real
  TBDRs pay the same tax; mitigations (packed/fixed-point
  coefficients, varying discipline) are §6 R11.

### BIN — Binning · HW mechanics over a SW-allocated arena
- **Lavapipe code:** `lp_scene.c` / `lp_scene.h` (`struct lp_scene`:
  one scene per draw batch, `bins[TILES_Y][TILES_X]`, block-allocated
  from the scene), `lp_scene_queue.c` (scene pipelining); appends are
  (opcode, arg) command pairs — verified opcodes include
  `LP_RAST_OP_CLEAR_COLOR`, `CLEAR_ZSTENCIL`, `TRIANGLE_1..8` with
  `union lp_rast_cmd_arg` carrying the triangle pointer.
- **Function in detail:** llvmpipe's bin is a *replay script*: every
  rasterizer-visible event (clears, state, triangles) is appended, in
  draw order, to the bins of every tile it touches, so a tile renders
  by replaying its bin. LAVA-GPU keeps the order guarantee but narrows
  the content to primitive references (state rides the setup record,
  §6 R1): for each primitive, append its 32-bit entry to the bin list
  of every tile in its bbox; count entries per tile (the scheduler's
  cost estimate, D2); register tiles as their lists close.
- **Data management — the multi-writer problem:** all 5 slices bin
  concurrently into shared per-tile lists in **P4**. Direct appends
  would serialize on per-tile tail atomics in L2, so BIN stages
  locally: each slice accumulates entries in a **bin staging buffer
  (P2, ~64 KB)**; when a tile's staging chunk fills (4 KB), it flushes
  through **P3** into the arena as a linked chunk. The per-tile **tail
  table** (≤ 60×34 = 2,040 tiles at 4K → {chunk ptr, count} ≈ 32 KB)
  lives in **P4**, cached in P3. At geometry-phase end, staging drains
  and every list is closed. Tile registration to the scheduler is
  **P0**.
- **Key structures:** bin entry (32 b, HW doc §6.3); bin chunk
  {next-chunk ptr, entry count, entries[]}; tail table; the arena
  itself (SW doc §3).
- **Correspondence:** llvmpipe already pipelines — `lp_scene_queue`
  renders scene *n* on rasterizer threads while the API thread builds
  scene *n+1*. D1's "overlap only between passes" is exactly this,
  mechanized.

---

## 3. Raster and fragment path (per slice)

### RAST — Rasterizer · HW
- **Lavapipe code:** `lp_rast.c` (tile walk + command replay),
  `lp_rast_tri.c` + `lp_rast_tri_tmp.h` (edge stepping), `lp_rast_rect.c`,
  `lp_rast_linear*.c` (fast paths for rectangles/simple cases).
- **Function in detail:** take the assigned tile; walk its bin chunks
  in order; per entry, fetch the setup record; step the edge equations
  over the tile at 4×4-stamp granularity (a 64×64 tile = 256 stamps);
  consult HiZ to reject stamps whose depth range cannot pass; emit
  covered stamps {x, y, coverage mask, primitive ref, coefficient
  base} as dispatches to the slice's cores. The bin entry's class tag
  gives the full-tile fast path (a primitive covering the whole tile
  skips edge stepping entirely).
- **Data management:** bin chunks and setup records are read **P4 via
  P3** — chunk reads are sequential (prefetchable); setup-record reads
  are random within the pass's arena region and rely on L2. RAST
  writes *nothing* to memory; every output is **P0**. It never touches
  the tile buffers — ZS/ROP own them; RAST only asks ZS's HiZ summary
  (P2, on-chip read) whether a stamp can live.
- **Key structures:** walk state {chunk ptr, entry index, current
  setup record}; stamp work item {tile-local x/y, coverage, prim ref}.

### INTERP — Interpolation · HW (inside the rasterizer)
- **Lavapipe code:** `lp_bld_interp.c` (coefficient evaluation
  codegen) with `lp_setup_analysis.c` (mode selection: perspective /
  linear / flat per varying).
- **Function in detail:** per stamp and varying, evaluate
  (a0 + dadx·x + dady·y) and the perspective denominator
  (w0 + dwdx·x + dwdy·y), divide where required; also produce the
  screen-space derivatives (dadx, dady scaled to the stamp) that TEX
  uses for LOD and shaders use for derivative built-ins. Flat varyings
  pass the provoking vertex's value through.
- **Data management:** coefficients arrive with the setup-record
  stream (**P3 → P0**); evaluation is arithmetic in RAST; results ride
  the fragment dispatch (**P0**) as per-stamp base values + step
  vectors. INTERP owns no storage and touches no memory — it is the
  purest P0 block in the machine.

### SH-F — Fragment shading · XVE execution
- **Lavapipe code:** the gallivm fragment function (`lp_state_fs.c`,
  keying/analysis in `lp_state_fs_analysis.c`), which in llvmpipe runs
  *inside* the rasterizer thread with interpolation, sampling, depth,
  and blend fused into it.
- **Function in detail:** run the user fragment shader per 4×4 stamp
  (16 lanes = one XVE thread): inputs are INTERP's interpolants +
  derivatives + coverage; the shader may sample (TEX), load/store
  buffers and images (LSU), and discard (kills lanes in the mask).
  Outputs: per-attachment colors and optional depth replacement,
  delivered to the backends.
- **Data management:** instruction fetch **P1/P3**; data accesses via
  **P1 L1 → P3 → P4**; outputs are a **P0** stream into the backends'
  per-tile in-order queues. The stamp is the quantum: a fully covered
  tile is 256 dispatches per draw layer.
- **The seam that matters:** llvmpipe fuses SH-F + ZS + ROP into one
  JIT function per stamp; LAVA-GPU cuts it at the queue — shader on
  cores, depth/blend in backends — and the *only* thing crossing the
  cut is {stamp id, coverage mask, colors, depth}. API ordering is
  preserved by the queue's order + single-tile ownership, not by
  fusion.

### TEX — Texture sampling · HW (per core)
- **Lavapipe code:** gallivm `lp_bld_jit_sample.c` + `lp_bld_sample_*`
  (addressing/LOD/filtering codegen), `lp_bld_format_*.c` (conversion,
  incl. S3TC/BC decode and sRGB), state in `lp_state_sampler.c`,
  layouts in `lp_texture.c`; descriptors reach the JIT as the
  `lp_jit_texture` / sampler structs baked into the generated code's
  constants.
- **Function in detail:** per sample operation: LOD from derivatives
  (with anisotropy, up to 16 taps along the footprint), address
  generation over the tiled layout and mip chain, texel fetch,
  filtering (point → aniso, plus comparison filtering for shadow
  maps), BC decompression, sRGB expansion, conversion to FP32 vec4.
  Results return to threads out of order.
- **Data management:** texel data is the largest **P4 read** stream in
  typical fragment workloads: **P4 → P3 → texture cache (P1, 32 KB per
  core)**. Descriptors are the opposite profile — tiny but needed at
  line rate; llvmpipe's answer is to bake them into code, which
  LAVA-GPU cannot do (P3: no state in binaries). The HW answer
  (§6 R6): the bound descriptor set is fetched at bind/dispatch into
  sampler-local storage (**P1**); per-sample work reads only that.
- **Key structures:** image descriptor entry + sampler entry (HW doc
  §6.2); mip-tail packing (sub-64-wide mips packed into shared blocks,
  from `lp_texture.c` layout rules) is part of the HW image layout
  (HW doc §6.5).

### ZS — Depth/stencil · HW (render backends)
- **Lavapipe code:** `lp_bld_depth.c` (the depth test/write codegen,
  fused into the FS in llvmpipe), `lp_bld_alpha.c` (alpha test),
  clears from `lp_clear.c` (as bin commands in llvmpipe; as pass-state
  load/clear ops in LAVA-GPU). llvmpipe has **no HiZ** — the summary
  hierarchy is an Xe2-style addition, recorded as such.
- **Function in detail:** per stamp: evaluate z from the setup depth
  plane; compare against the tile depth buffer (all Vulkan compare
  ops), apply stencil ops on pass/fail, write survivors back; the
  **early-z** path performs this test in the backend *before* SH-F
  dispatch for flag-eligible pipelines (HW doc §5.5); maintain the
  per-tile **HiZ summary** (min/max per 8×8 block) that RAST consults.
- **Data management:** **P2 only.** During a tile's residence, depth
  traffic is exactly zero at P3/P4 — the single largest bandwidth
  saving of the tile architecture, since an immediate-mode renderer
  pays a P4 depth read+write per fragment. Depth enters/leaves P2 only
  through WB at tile boundaries.
- **Key structures:** tile depth/stencil buffer (128 KB P2, D5); HiZ
  summary (64 blocks × {min,max} ≈ 512 B per tile, P2); depth-plane
  coefficients (inside the setup record).

### ROP — Blend and output merge · HW (render backends)
- **Lavapipe code:** `lp_bld_blend_aos.c` (blend equations),
  `lp_bld_blend_logicop.c`, `lp_bld_alpha.c` (alpha-to-coverage) — all
  JIT-fused into the FS in llvmpipe; state from `lp_state_blend.c`.
- **Function in detail:** per surviving fragment: read the destination
  from the tile color buffer, apply the per-attachment blend equation
  (including dual-source), logic op, and write mask; convert to the
  attachment's format on write; alpha-to-coverage folds FS alpha into
  sample coverage at this stage.
- **Data management:** **P2 only** — read-modify-write inside tile
  SRAM, fed by the per-tile in-order queue from SH-F. Like ZS, zero
  P3/P4 traffic during residence; the queue order *is* the blending
  order the API promises.
- **Key structures:** tile color buffers (512 KB P2, D5); backend
  state registers (from the pipeline state template, via CS).

### WB — Writeback / tile load-store · HW (render backends)
- **Lavapipe code:** `lp_rast.c`'s tile load/store paths with
  `lp_surface.c` (surface ↔ tile image transfer), `lp_clear.c`.
- **Function in detail:** at tile assignment: load-op LOAD streams the
  tile's attachments from DRAM into P2 (decompressing); CLEAR
  initializes P2 from the pass's clear values (no DRAM read);
  DON'T-CARE leaves P2 undefined. At tile completion: stream dirty
  buffers back, applying **MSAA resolve** (sample averaging in the WB
  unit) and updating compression metadata in the L2↔DRAM path. Store-op
  DON'T-CARE skips the write entirely.
- **Data management:** the largest bulk streams in the machine:
  **P2 ↔ P3 ↔ P4**, worst case 640 KB in + 640 KB out per tile visit.
  At 4K (2,040 tiles) a full LOAD+STORE pass moves ≈ 2.6 GB — which
  makes **load/store-op choice the first-order DRAM-traffic decision
  in the whole design**, ahead of geometry (§6 R11): a CLEAR+DON'T-CARE
  pass pays ~0 in, and only dirty color out.
- **Key structures:** flush descriptor {tile coord, attachment list,
  per-attachment dirty masks, resolve flags} — produced jointly by the
  scheduler (assignment) and backends (dirty state).

---
---

## 4. Compute, copy, ray tracing, queries

### SH-C — Compute shading · XVE execution
- **Lavapipe code:** `lp_state_cs.c` (state + JIT), `lp_cs_tpool.c`
  (a host thread pool that walks workgroups and calls the JIT kernel —
  the direct ancestor of the CS's batch assignment).
- **Function in detail:** the CS (streamer) assigns **workgroup
  batches to individual Xe-cores** (D3); a core executes a batch
  workgroup by workgroup: threads map onto its XVE lanes, shared
  variables live in SLM, workgroup barriers resolve inside the core,
  and a batch completes before the core takes fragment work or another
  batch.
- **Data management:** workgroup-local data is **P1** (SLM + register
  files); global loads/stores go **P1 L1 → P3 → P4**; **global atomics
  execute at L2** — P3 is the coherence point, so it is the only place
  an atomic can be made visible to all observers in order. Compute
  never touches P2: the D3 interleave with graphics is *temporal*
  (same cores, different quanta), never spatial sharing of tile SRAM.
- **Key structures:** workgroup batch descriptor {grid range, kernel
  bundle ptr, descriptor ptr, SLM size} (in the dispatch packet);
  per-core batch state.

### DMA — Copy engine · HW
- **Lavapipe code:** the copy cases of `lvp_execute.c` (host memcpy
  and format-converting copies via llvmpipe), `lp_surface.c`
  (pipe-level surface copies).
- **Function in detail:** buffer↔buffer copies; buffer↔image with
  pitch-linear ↔ tiled layout conversion; image↔image (including
  between tilings); buffer/image fills; standalone MSAA resolves for
  images not produced by the tile path. Format conversion (including
  BC decompression on read) is in the engine.
- **Data management:** pure streaming **P4 → P3 → P4**; the engine has
  no cache and no P1/P2 access — a copy of a just-rendered image is
  ordered after the producing tiles' WB by a barrier packet (HW doc
  §2.3), not by any engine shortcut. Host-visible staging traffic also
  transits P3 via the BAR.
- **Key structures:** copy job descriptor {src VA + layout, dst VA +
  layout, extent, format} (the copy packet payload).

### RT — Ray tracing · the Lavapipe BVH, traversed in HW
- **Lavapipe code:** the full stack exists and maps. **Build:**
  Mesa's shared Vulkan-runtime BVH (`src/vulkan/runtime/bvh/` —
  `vk_bvh_defines.h`, LBVH build shaders `lbvh_main.comp`) driven from
  `lvp_acceleration_structure.c`; **encode:** `lvp_encode_as` +
  `lvp_flatten_as` (host) producing the final `lvp_bvh_*` format
  (`lvp_acceleration_structure.h`); **traversal:** generated as NIR
  shader code by `nir/lvp_nir_ray_tracing.c` (+ `lvp_nir_lower_ray_queries.c`
  for ray queries), with `lvp_ray_tracing_pipeline.c` doing pipeline/
  hit-group plumbing. In llvmpipe the traversal *executes* as shader
  code; in LAVA-GPU the same algorithm is the RTU's fixed function —
  the NIR lowering is its reference implementation.
- **Function in detail:** raygen (SH-C class) emits rays; the RTU
  walks the BVH exactly as the NIR traversal does: fetch a box node,
  test the ray against **both child AABBs carried inline in that
  node**, descend by stack order; at triangle leaves run the
  watertight ray/triangle test (with the shared-edge rules for
  triangle pairs); at instance nodes transform the ray by the stored
  world→object matrix and continue into the BLAS; on closest-hit or
  miss, launch the corresponding shader on the XVEs with the hit
  record; any-hit shaders may interrupt traversal per candidate.
- **Data management:** BVH nodes are **P4 read via P3**, pointer-
  chasing — the worst locality in the system (each node fetch depends
  on the previous test). The format fights back structurally: a box
  node is 56 B and carries both child bounds, so one fetch buys a
  full binary step (it is the format's prefetch unit); triangle nodes
  carry no bounds (the parent tested them already). A small node
  cache per core (**P1**) is the only other BVH storage. Ray state is
  two-part, following Intel's documented RT execution model: the BVH
  walk state lives in the RTU during a traversal segment, while the
  *continuation* state across shader invocations (payload, resume
  point) spills to a per-ray stack in **P4 via P1** (driver-allocated,
  ≥ 256 B/ray) and is reloaded by a continue message — the RTU holds
  no ray state between shader dispatches. Instance/BLAS indirection
  adds one dependent fetch per level.
- **Key structures:** the **Lavapipe BVH** (base spec §4.7): header +
  nodes by 32-bit offset|type-tag — box 56 B, triangle 48 B (fp32
  coords inline), AABB 32 B, instance 120 B (both transform
  directions, SBT offset inline); ray record {origin, direction,
  t-range, ray id, flags}; traversal stack entry {node offset, resume
  state}.
- **Feasibility note (why this mapping is sound):** the build was
  already staged like our seam — LBVH is compute shaders (→ SH-C
  kernels) and encode is host code (→ SW), so no build hardware is
  implied; the final format is fixed-layout and offset-based, hence
  freezable as a HW format (HW doc §6.6); and the traversal semantics
  (SBT resolution, culling flags, any-hit order) are pinned by the
  NIR reference. The cost is equally concrete: binary, fp32,
  uncompressed nodes traverse deeper than a native wide BVH — the
  dual-bounds box node and encode-time subtree flattening are the
  format's compensations, and a wider encode remains a SW-only
  future change.

### QRY — Queries and timestamps · HW counters, SW pools
- **Lavapipe code:** `lvp_query.c` (Vulkan query pools),
  `lp_query.c` (gallium queries — occlusion and pipeline statistics
  accumulated in host structs by the executing threads).
- **Function in detail:** occlusion counting (samples passing ZS,
  counted where they pass — the backends), pipeline statistics
  (vertices in at GFE, primitives out at PA, invocations at dispatch),
  timestamps (CS at packet boundaries, copy engine at job boundaries).
  A query-end packet makes the CS reduce the distributed counters into
  the query buffer and mark availability.
- **Data management:** counters are on-chip registers distributed per
  slice/block (**P2**-class, never in memory); only the *reduction*
  moves: query-end writes results **via P3 to P4** query buffers,
  which the host reads after the fence. Counting itself costs no
  bandwidth anywhere.
- **Key structures:** per-slice counter set {occlusion, per-stage
  stats}; query buffer entry {u64 values[], availability flag}.

---

## 5. Cross-block data-flow matrix

| Producer → Consumer | Path | Mechanism |
|---|---|---|
| Host (REC) → CS | P4 via BAR/P3 | buffer copy at submit; CS prefetches sequentially |
| CS → all blocks | P0 | state register writes, dispatch tokens |
| VF → SH-V | P0 | attribute batches at dispatch (vertex cache P2 may short-circuit) |
| SH-V → PA | P0 | vertex records; clipmask precomputed |
| TG → SH-V (domain) | P0 | generated points + patch buffer P2 |
| TG → L2 index arena | P3 | index append via 64-index staging FIFO, monotonic per draw, no-allocate/evict-first (ADR-0017) |
| L2 index arena → PA | P3 | sequential prefetch read-once/drop; binning global at PA |
| PA → SETUP | P0 | screen-space primitives |
| SETUP → arena | P4 via P3 | setup-record append, write-combined in P2 |
| SETUP → BIN | P0 | tile bbox |
| BIN → arena | P4 via P2 staging + P3 | 4 KB chunk flushes; tail table P4/P3 |
| Arena → RAST | P4 via P3 | bin chunks sequential; setup records random-in-region |
| RAST → SH-F | P0 | stamp dispatches; INTERP values ride along |
| RAST → ZS | P2 read | HiZ summary consult (early rejection) |
| SH-F → TEX | P1 → P3 → P4 | sample ops; texels via texture cache P1 |
| SH-F → ZS/ROP | P0 | per-tile in-order queues (the ordering mechanism) |
| ZS/ROP ↔ tile buffers | P2 | read-modify-write in slice SRAM |
| WB ↔ DRAM | P2 ↔ P3 ↔ P4 | tile load/store, resolve, compression |
| SH-C ↔ DRAM | P1 → P3 → P4 | L1 + SLM local; atomics at L2 |
| DMA ↔ DRAM | P4 via P3 | streaming copies, no cache |
| RTU ↔ BVH | P4 via P3 (+P1 node cache) | dependent pointer-chasing |
| Counters → query buffer | on-chip → P3 → P4 | CS reduction at query-end |

The matrix has exactly **three P4 writers** on the render path
(SETUP/BIN appends, WB flushes, DMA) and **three P4 readers** (VF
gathers, arena walks, TEX) — every other hop is on-chip. That is the
tile architecture's whole bandwidth argument in one observation.

## 6. Refinements the dive exposes

Items the base spec left implicit, now made concrete. **R1–R3 are
proposed as adoptions** (they close real gaps); R4–R11 are recorded
design notes with a recommended direction, open for ruling if wanted.

- **R1 — Per-draw state inside a tile (adopt).** llvmpipe bins carry
  state commands because a tile replays draws from many pipelines.
  LAVA-GPU's prim-ref bins need the equivalent: the setup record
  header carries a **state index** into a per-pass **state table**
  (DRAM: pipeline bundle ptr + descriptor ptr per draw segment);
  RAST/backends switch state when the index changes between
  consecutive entries. Cost: one table fetch per draw segment per
  tile, cached in the slice for the tile's duration.
- **R2 — Bin multi-writer protocol (adopt).** Per-slice bin staging
  (P2) + 4 KB linked chunks + a DRAM tail table, as specified in BIN
  above. Without staging, concurrent appends from 5 slices serialize
  on L2 atomics per entry; with it, DRAM sees only full-chunk writes.
- **R3 — Vertex cache sizing (adopt).** Vertex record = 16 B +
  16 B/attribute; a 64 KB P2 cache holds ~450 records at 8 attributes,
  ~250 at 16. Indexed-draw reuse distances in real meshes are mostly
  < 256, so 64 KB captures the bulk; the cache is sized in *bytes*,
  capacity varies with attribute count (recorded, not hidden).
- **R4 — Geometry load balance.** llvmpipe bins from effectively one
  setup thread into one scene; LAVA-GPU spreads draw batches across
  slices' GFEs, so bin staging (R2) sees different tile mixes per
  slice and the D2 cost estimate (entry counts) is what rebalances at
  the *tile* phase. Geometry-phase imbalance (one huge draw) is
  accepted: draws are the dispatch quantum.
- **R5 — HiZ granularity.** Per-8×8-block min/max (≈ 512 B/tile)
  rejects at stamp-block granularity matching RAST's 4×4 stepping
  with 2×2 blocks per query. Finer HiZ costs SRAM and update traffic
  in ZS for little rejection gain at 64×64 tiles.
- **R6 — Descriptor residence.** Bound-set descriptors are fetched at
  bind/dispatch into per-core sampler/LSU-local storage (P1); shaders
  never fetch descriptors per sample/load. This replaces llvmpipe's
  JIT-baked constants without reintroducing per-access table walks.
- **R7 — Indirect draws.** `drawIndirect` arguments live in DRAM; the
  CS reads them at dispatch (P4 via P3) — VF/SH-V see only the
  resolved counts. llvmpipe reads them on the CPU in `lvp_execute`;
  the packet semantics already allow the HW form, no format change.
- **R8 — Atomics point.** All global atomics (shader, compute) execute
  at L2. No per-core atomic units; L1 is write-through so an atomic
  always reaches its ordering point in one hop.
- **R9 — Fast paths.** llvmpipe's `lp_rast_linear*` / rect paths (and
  `lp_clear`) exist because full generality is wasted on clears and
  screen-aligned rects. LAVA-GPU equivalents: clears are WB
  initializations (no RAST involvement), full-tile primitives take
  RAST's class-tag fast path, and plain rect copies/blits route to the
  copy engine. No additional hardware.
- **R10 — Ordering after the walk.** `lvp_execute`'s sequential walk
  gave Lavapipe all intra-queue ordering for free. In LAVA-GPU that
  ordering is re-established by exactly three mechanisms — packet
  order at the CS, barrier packets (HW doc §5.3), and the per-tile
  in-order queues — and §5's matrix shows no fourth is needed.
- **R11 — The two DRAM-traffic taxes, stated plainly.** (i) Setup
  records round-trip DRAM (SETUP note: ≈ 84 GB/s at 2M prims × 60
  passes/s) — the price of D1's phase separation, paid by every TBDR;
  mitigation is record packing, not a different phase model.
  (ii) Tile load/store dominates when passes choose LOAD+STORE
  (~2.6 GB per 4K pass); mitigation is API-visible (clear/don't-care)
  and already in the model. Both taxes are *visible in the data
  management columns above* — which is the point of writing them per
  block.
- **R12 — No thread sorting for RT dispatches (recorded gap).**
  Intel's RT path includes a Thread Sorting Unit that bins hit/
  callable shader dispatches by shader-record address and re-emits
  them as coherent SIMD groups on the parent ray's Xe-core
  (`Intel_GPU_Architecture_Overview.md` §9). LAVA-GPU's RTU launches
  hit shaders unsorted; divergence cost lands on the XVEs. Adding a
  TSU is a new block, not a refinement of an existing one — recorded
  here and in the base spec's deviation list for a future ruling.

*Companions: `Base_Model_Spec_LAVA-GPU.md` (§3 block entries, §4 data
structures, §5 data management, §6 data flow — this document is the
per-block expansion of those sections), `LAVA-GPU_HW_Architecture.md`
(block placement), `LAVA-GPU_SW_Architecture_and_Mapping.md` (§4.1
seam table — this document's §1/§4 give the code-level evidence for
each seam).*
