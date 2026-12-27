---
kind: landing
date: 2026-12-01
topic: lavapipe-hw-gpu-partition-report
queue-id: none
blocks: []
supersedes: []
---

# Modeling a Hardware GPU on Lavapipe/llvmpipe Functionality

**Partitioning report — shader array vs. fixed-function ASIC vs. host/control CPU**

Basis: Mesa **26.3.1** source (the build running on whss5: Lavapipe frontend
`src/gallium/frontends/lavapipe/`, ~18.6k LOC; llvmpipe driver
`src/gallium/drivers/llvmpipe/`, ~45.5k LOC; Gallivm code generation
`src/gallium/auxiliary/gallivm/`, ~51.9k LOC), Mesa's llvmpipe documentation,
and measurements from the Mandelbulb demo profiled in this project.

---

## 1. The partitioning rule

| Class | Criterion | Destination |
|---|---|---|
| **S — Shader array** | Programmable (arbitrary user code) **and** compute-dense: the same operation applied to a large, regular stream of elements (vertices, fragments, compute invocations) | SIMT/SIMD shader processor array |
| **A — ASIC logic** | Compute- or bandwidth-dense but **fixed-function or configurable only**: the algorithm is defined by the API/spec, the user only sets state (modes, formats, factors) | Dedicated hardware blocks (rasterizer, TMU, ROP, fetch, DMA) |
| **C — Control CPU** | Control-dense and compute-light: irregular, branchy, sequential, or one-off work — API bookkeeping, command interpretation, compilation, synchronization | Host CPU or a dedicated on-chip control/command processor |

One structural fact drives the whole mapping: **llvmpipe is a tile-based
renderer**, architecturally much closer to a mobile TBDR GPU than to a desktop
immediate-mode GPU. Primitives are binned into 64×64-pixel tiles
(`TILE_ORDER 6`, `lp_scene`/`cmd_bin`), each tile is rendered entirely in
fast local tile buffers by a worker thread (up to 32 rasterizer threads,
`LP_MAX_THREADS`), and the finished tile is written back to memory. That
bin → tile-local render → writeback flow maps 1:1 onto hardware tile memory.

A second fact matters just as much: **in llvmpipe, most "fixed-function"
stages are not separate code — they are JIT-compiled and fused into the
shader binary.** Gallivm generates one LLVM function per pipeline variant
(keyed by shader + blend state + depth state + formats + sampler states)
containing interpolation, the user fragment shader, texture sampling,
depth/stencil test, blending/logic-op, and pixel-format conversion, in SoA
(structure-of-arrays) SIMD form. So the S/A boundary below is drawn by
*function* (is the algorithm user-programmable?), not by where llvmpipe
happens to execute it. Where llvmpipe's fusion differs from the natural
hardware split, it is noted — a hardware design would unfuse exactly those
parts into TMU/ROP blocks.

## 2. System-level data flow

```
App ──Vulkan API──▶ Lavapipe frontend (C) ──records──▶ command list
                                                          │ submit (threaded, C)
                                                          ▼
                                              lvp_execute walks commands (C)
                                                          │ Gallium calls
                                                          ▼
   llvmpipe: state → JIT variant cache (C compile / S+A codegen)
             draw module: fetch (A) → vertex shader (S) → clip (A)
             setup: plane equations + binning into 64×64 tiles (A)
             rasterizer threads: per tile — coverage (A) → interp (A/S)
                 → fragment shader (S) → depth/blend (A) in tile buffers
             tile writeback (A) ──▶ framebuffer in DRAM
   copies/clears: memcpy/memset engines (A)     compute: kernel grid (S)
```

All memory is host DRAM in llvmpipe (no VRAM): vertex/index buffers, textures
(mip chains in single allocations), descriptor buffers, framebuffers. In the
hardware model these become VRAM/HBM, with tile buffers as on-chip SRAM.

## 3. Part-by-part classification

### 3.1 Class S — shader array processor (programmable, compute-dense)

| Part (llvmpipe source) | What it computes | Data source & access pattern |
|---|---|---|
| **Vertex / tessellation-eval / geometry shader execution** (draw module LLVM path, `draw_llvm.c`, `draw_pt_fetch_shade_pipeline_llvm.c`; NIR→LLVM via gallivm `lp_bld_nir_soa.c`) | Arbitrary user ALU/FP math per vertex, in SoA batches sized to the SIMD width | Inputs: vertex attribute streams fetched sequentially from vertex buffers in DRAM (indexed draws turn this into a gather); uniforms/push constants are small, read once and **broadcast** to all lanes; outputs written as a sequential stream of clip-space vertices to an intermediate buffer |
| **Fragment shader execution** (`lp_state_fs.c` + gallivm NIR→LLVM; invoked per 4×4 stamp, `LP_RASTER_BLOCK_SIZE 4`) | Arbitrary user math per fragment — in the demo, the entire raymarcher: ~0.32 s of the 0.59 s frame, plus the shading math | Inputs: interpolated varyings computed on the fly from per-triangle coefficients (streaming, affine); texture/SSBO accesses are **gathers** (random, cache-dependent, 2D-local for textures); push constants/uniforms broadcast; output: 1 color (+ optional depth) per lane into the tile-local ROP path |
| **Compute shader execution** (`lp_state_cs.c`, `lp_cs_tpool.c`) | Arbitrary user kernels over a 3D grid of workgroups; JIT'd once, run by a thread pool | Reads/writes buffers and images via gather/scatter in DRAM; workgroup shared memory is a small per-workgroup scratch buffer (→ on-chip shared memory/SRAM per shader core); barriers are intra-workgroup synchronization only |
| **Ray-tracing callable/hit shaders** (Lavapipe RT support, `lvp_ray_tracing_pipeline.c`) | User shaders invoked during traversal | Random-access reads of acceleration structures and instance data in DRAM; low locality, latency-sensitive (traversal itself is class A/C — see §4) |

### 3.2 Class A — ASIC logic (fixed/configurable, dense)

| Part (source) | What it computes | Data source & access pattern |
|---|---|---|
| **Vertex fetch & format conversion** (draw module `draw_pt_fetch.c`, JIT'd in the LLVM path via gallivm format builders) | Decodes vertex attributes from packed/interleaved buffer formats (incl. normalized ints, half floats) into shader-ready floats | **Pure streaming** sequential reads from vertex buffers in DRAM; indexed mode = index stream + indexed gather; tiny state (formats/strides) from descriptors |
| **Primitive assembly, clipping, culling, viewport transform** (draw module `draw_pt*.c`, clip in C) | Assembles points/lines/triangles from the vertex stream, clips against frustum/guardband (plane tests + occasional vertex splitting), back-face culling by signed area, clip→NDC→window transform | Reads/writes the intermediate clip-space vertex stream **sequentially**; per-primitive scalar work, very high primitive rate, no external memory traffic |
| **Tessellation primitive generator** (fixed core between the two programmable tessellation stages) | Subdivides patches into point/line/triangle grids per tess levels | Small per-patch inputs, generated vertices streamed to the evaluation shader; dense but tiny data volume |
| **Triangle setup & tile binning** (`lp_setup_tri.c`, `lp_scene.c`) | Per triangle: edge/plane equations (`lp_rast_plane`), scissor planes, per-varying interpolation coefficients (a0, dadx, dady), bounding box; appends the primitive reference to every 64×64 tile bin it overlaps | Reads clip-space vertices (small, sequential); **writes append-only per-tile command lists** into a scene arena — write-streaming with poor locality across bins, read back once per tile (streaming) by the rasterizer |
| **Rasterizer / coverage** (`lp_rast.c`, `lp_rast_tri.c`, per-tile threads) | Walks each tile's bin, evaluates edge equations per 4×4 stamp, produces coverage masks; also point/line/rect rasterization and a "linear" fast path for trivial fullscreen draws | Reads bin command lists sequentially per tile; all state is **tile-local** (edge equations broadcast within the tile); outputs masks feeding the fragment stage — no DRAM traffic |
| **Varying interpolation** (gallivm `lp_bld_interp.c`, fused into the FS variant) | Evaluates each varying as a0 + dadx·x + dady·y per pixel (perspective-correct via 1/w), flat/perspective modes per API state | Coefficients: per-triangle, broadcast to all stamps of the triangle; pure FMA per pixel per varying — dense, regular, register-local. (In llvmpipe this is fused into shader code; in hardware it is the rasterizer's interpolators — class A either way, since the function is fixed) |
| **Texture sampling (TMU)** (`lp_tex_sample.c`, gallivm `lp_bld_sample`/`lp_bld_jit_sample`, fused into FS variants) | Address generation, LOD selection from derivatives, mip-level selection, nearest/bilinear/trilinear/anisotropic filtering, border/wrap modes, BC/S3TC decompression, sRGB expansion, format decode | **Gather** reads from texture allocations in DRAM with strong 2D spatial locality (texel neighborhoods reused across adjacent pixels and filter taps); sampler state is small config; mip chain = one allocation, level offsets by LOD. Highest random-access bandwidth consumer in the pipeline |
| **Depth/stencil test** (gallivm `lp_bld_depth.c`, fused into FS variant; early- or late-z chosen by FS analysis) | Per-fragment depth compare against stored depth, stencil ops (increment, replace, …), depth write | **Read-modify-write on the tile-local depth buffer** — extreme locality (tile SRAM), zero DRAM traffic until tile writeback; this is precisely why tiling exists |
| **Blending, logic ops, color write (ROP)** (gallivm `lp_bld_blend*.c`, fused into FS variant) | Per-attachment blend equations/factors, logic ops, write masks, dual-source blending; converts result to the attachment's pixel format | **Read-modify-write on tile-local color buffers** (same locality story as depth); final values converted and held in tile buffers |
| **Framebuffer tile writeback & surface copies** (`lp_rast` tile flush, `lp_surface.c`) | Converts tile buffers from internal layout/format to the framebuffer image layout in DRAM; MSAA resolve would live here too | **Pure streaming** writes (and reads, for resolve) of whole tiles/rows to DRAM — DMA-class traffic |
| **Copies, clears, resolves, blits** (Lavapipe `lvp_execute.c` — buffer copies are plain `memcpy`; clears via Gallium or direct fill) | Data movement only: buffer↔buffer, buffer↔image (with format conversion on image paths), fill/clear of images | Pure streaming sequential reads+writes in DRAM at memory bandwidth; image paths add row-pitch/layout conversion — a DMA/copy engine with format-convert capability |
| **Query/readback plumbing** (`lp_query.c`, timestamp/occlusion counters) | Accumulates occlusion counts, timestamps at stage boundaries | Tiny counter/timestamp writes, negligible bandwidth; control-flavored but conventionally part of the fixed pipeline tail |

### 3.3 Class C — host / dedicated control CPU (control-dense, low compute)

| Part (source) | What it does | Data source & access pattern |
|---|---|---|
| **Vulkan API frontend** (Lavapipe `lvp_device.c`, `lvp_image.c`, `lvp_descriptor_set.c`, `lvp_formats.c`, ~18.6k LOC total) | Object creation/lifetime, state validation-by-construction, format capability tables, descriptor set layout bookkeeping | Pointer-heavy, irregular, tiny data volumes; reads app-supplied structs; writes driver-private records in host memory. Sequential, branchy, latency-bound |
| **Command buffer recording** (`lvp_cmd_buffer.c`) | Translates each `vkCmd*` call into Lavapipe's internal command list (typed command structs + state snapshots) | Sequential appends to growing command-list allocations; per-command small writes; no bulk data touched |
| **Command execution / submission** (`lvp_execute.c`, threaded submit via the Vulkan runtime's submit thread) | Walks the recorded command list at submit time, translates Vulkan state into Gallium state calls, dispatches draws/copies, handles synchronization primitives (fences, semaphores, timeline waits) | **Sequential read of the command stream with pointer chasing** into state objects; the classic command-processor workload — irregular, order-sensitive, compute-light per command. Maps to a GPU command processor or the host driver thread |
| **Shader compilation orchestration** (Lavapipe `lvp_pipeline.c`, `lvp_pipeline_cache.c`, `nir/` lowering passes; gallivm builders; LLVM optimizer + ORC JIT) | SPIR-V → NIR, NIR lowering/optimization passes, NIR → LLVM IR, LLVM optimization and native code generation, disk cache management | Whole-program, irregular compiler data structures; large but one-off per pipeline (measured: ~1.3 s cold for the demo's large fragment shader, ~0.08 s from disk cache). Irregular and branchy — this is why every real GPU compiles shaders on the host CPU, never on the shader array |
| **State → variant management** (`lp_state_*.c`, `lp_state_derived.c`) | Tracks Gallium state objects, derives JIT variant keys, looks up/inserts compiled variants, binds state at draw time | Hash-table/dictionary work over small structs; per-draw-call frequency, tiny data |
| **Memory management** (`lp_memory.c`, Lavapipe device memory) | Allocation/free of buffer and image storage (host malloc/mmap), mapping for CPU access | Allocator metadata, irregular; bulk data itself never touched by this code |
| **WSI / presentation** (`lvp_wsi.c`) | Swapchain image acquisition/present, format/mode negotiation | Small control operations + handoff of finished images (the copy itself is class A) |
| **Fences, queries bookkeeping, error paths, device enumeration** | Completion tracking, capability reporting | Negligible compute; pure control |

## 4. Boundary cases worth a deliberate decision

- **Interpolation, sampling, depth, blending in llvmpipe are fused into the
  JIT'd fragment function.** A literal "copy llvmpipe" model would put them
  on the shader array. The functional split says otherwise: their algorithms
  are fixed by the API (user supplies only state), and every shipping GPU
  implements them as TMU/ROP/rasterizer ASIC. Classify by function → **A**.
  Keeping them fused has one real cost worth modeling if you choose S:
  they consume shader-array issue slots and registers in llvmpipe.
- **Triangle setup** is per-primitive scalar math (plane equations) — low
  FLOPs per triangle but at full primitive rate, and it gates everything
  downstream. llvmpipe runs it on the frontend thread (C-like placement);
  hardware puts it in the rasterizer (**A**). If primitive rates are high
  and triangles are tiny, setup — not shading — becomes the bottleneck.
- **Binning** is bookkeeping, not math: list appends and pointer work. It is
  nevertheless on the dense-data path and in hardware lives in the tiler
  (**A**), fed by the command stream from **C**.
- **Ray-tracing traversal** (Lavapipe supports RT pipelines): BVH traversal
  is random-access, latency-bound pointer chasing — vendors split it between
  dedicated traversal ASIC (**A**) and shader-array hit/miss shaders (**S**).
  Listed for completeness; the demo does not exercise it.
- **The demo's PNG encode** (1.54 s of its 2.2 s process time, stb_image_write)
  is application-side host work, not driver functionality — a reminder that
  in the end-to-end picture, class C often dominates wall time even when it
  is a minority of the "rendering".

## 5. What the demo's profile says under this partition

Measured at 3840×2160 on the 26.3.1 build (Vulkan timestamps + ablation):

| Class | Contents in this workload | Time |
|---|---|---|
| S | The whole fragment shader: primary raymarch ~0.32 s, soft-shadow march ~0.13 s, AO ~0.10 s, normals + lighting ~0.05 s | ~0.55 s |
| A | Fixed floor: clear, rasterizing the single triangle, 33 MB image→buffer copy-out | ~0.04 s |
| C | Instance/device setup, pipeline creation (disk-cached), PNG encode | ~1.66 s |

Note the general lesson in this row split: the demo's shadow and AO passes
are *user shader code* (class S), because the application expressed them in
the shader — even though in a classic rasterizer application the equivalent
effects (shadow maps, SSAO) ride on fixed-function/post-process machinery.
**The S/A split of a workload depends on how the application expresses it**;
the S/A split of the *machine's functionality* (this report's subject) is
fixed by the API contract.

## 6. Summary for the hardware model

- **Shader array** needs: high-throughput FP32/INT SIMD with SoA-friendly
  gather/scatter, fast broadcast of uniforms/descriptors, per-core shared
  scratch (compute), and enough threads to hide DRAM latency on texture and
  buffer gathers. Its workload is VS/FS/CS/RT shader code — everything the
  user can program.
- **ASIC blocks** need: vertex fetch + format decode, clip/cull, tessellation
  generator, triangle setup + 64×64-class tiling/binning, edge-equation
  rasterization, interpolators, texture units (filtering + decompression +
  format decode), depth/stencil + blend ROPs operating on **on-chip tile
  buffers**, tile writeback, and a copy/fill/resolve DMA engine. Their
  defining trait: tile-local read-modify-write traffic stays on chip;
  DRAM sees only streams and texture gathers.
- **Control CPU** (host or embedded command processor) needs: the Vulkan
  frontend, command recording/execution, submission and synchronization,
  memory management, WSI — and, heaviest of all, the **shader compiler**
  (SPIR-V/NIR/LLVM), which is irregular compiler work that no GPU block
  should ever try to absorb.

*Sources: Mesa 26.3.1 tree on whss5 (`/Local/chenpeng/lavapipe-demo/mesa`),
docs.mesa3d.org/drivers/llvmpipe.html, and this project's profiling session
(scene_prof.c timings and shader ablations, 2026-11-26).*
