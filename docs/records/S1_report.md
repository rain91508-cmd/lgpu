---
kind: landing
date: 2026-12-01
topic: s1-report
queue-id: none
blocks: []
supersedes: []
---

# Mesa LGPU Sim — Milestone S1 Report

Date: 2026-11-28. Executor: Muse subagent session on whss5, per
`docs/Mesa_LGPU_Sim_Plan.md` milestone S1. All work under
`/Local/chenpeng/` on whss5; the pinned reference tree
`/Local/chenpeng/lavapipe-demo` was not modified.

**Verdict: S1 complete.** With `LGPU_SIM` unset the fork build is
pixel-identical to the golden; with `LGPU_SIM=1` the triangle demo
renders the flat magenta triangle with a coverage mask identical to
the golden (0 / 480,000 mismatched pixels).

## Step 0 — fork checkout and baseline

- Cloned `https://github.com/rain91508-cmd/mesa.git` branch `lgpu-sim`
  to `/Local/chenpeng/mesa-lgpu` (HEAD `55b508c`, "Import Mesa 26.3.1").
- Built unmodified in `/Local/chenpeng/mesa-lgpu-build/` with the
  reference recipe (meson `--buildtype=release -Dcpp_rtti=false
  -Dvulkan-drivers=swrast -Dgallium-drivers=llvmpipe -Dplatforms=[]
  -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled
  -Dglx=disabled -Dgbm=disabled -Dllvm=enabled -Dshared-llvm=disabled
  -Dspirv-tools=disabled -Dmicrosoft-clc=disabled
  -Dgallium-rusticl=false -Dzstd=disabled -Dlibunwind=disabled
  -Dvalgrind=disabled -Dlmsensors=disabled -Dvideo-codecs=[]
  -Dtools=[] -Dallow-fallback-for=libdrm`, the lavapipe-demo
  native.ini, its venv/deps on PATH, and
  `LD_LIBRARY_PATH` including `deps/llvm/lib/x86_64-unknown-linux-gnu`
  — required, otherwise the meson sanity-check binary cannot load
  `libc++.so.1`).
- Triangle demo against the new build's ICD:
  `pngcmp.py results/triangle_base.png tests/goldens/triangle.png`
  → **mismatched pixels: 0 / 480000, IDENTICAL**. Baseline verified
  before any change was layered on.

## Step 1 — LLVM RISC-V check (plan A1)

Using the LLVM 20.1.8 prebuilt in `lavapipe-demo/deps/llvm/bin`:

```
$ llc --version
  LLVM version 20.1.8
    riscv32     - 32-bit RISC-V
    riscv64     - 64-bit RISC-V

$ clang --target=riscv64 -march=rv64imaf -O2 -c t.c -o t.o
  # t.c: int f(int a, int b) { return a * 3 + b; }
$ llvm-objdump -d t.o
       0: 00151613        slli    a2, a0, 0x1
       4: 00b50533        add     a0, a0, a1
       8: 00a6053b        addw    a0, a2, a0
       c: 00008067        ret

$ llvm-mc -triple=riscv64 -filetype=obj t.s -o t2.o   # addi/lui
       0: 00150513        addi    a0, a0, 0x1
       4: 123455b7        lui     a1, 0x12345
```

The RISC-V backend is present and functional in the pinned LLVM —
the S2 NIR→LLVM retarget has its code generator.

## Step 2 — the real seams (file:line, Mesa 26.3.1 tree)

Fragment side:

- Function type `lp_jit_frag_func`: `src/gallium/drivers/llvmpipe/lp_jit.h:246-261`
  (context, resources, x, y, facing, a0, dadx, dady, `uint8_t **color`,
  depth, mask0, mask1, thread_data, stride[], depth_stride,
  color_sample_stride[], depth_sample_stride).
- Per-variant pointers `lp_fragment_shader_variant::jit_function[2]`
  ([RAST_WHOLE]/[RAST_EDGE_TEST]): `lp_state_fs.h:155`; assigned in
  `lp_state_fs.c:4044-4058`. **Interception point** — the S1 override
  sits immediately after those assignments, gated on `variant->key`.
- Call sites: `lp_rast.c:373` (RAST_WHOLE, full-tile blocks),
  `lp_rast.c:481` (RAST_EDGE_TEST, inside
  `lp_rast_shade_quads_mask_sample`), `lp_rast_linear_fallback.c:112`.
- Color pointer semantics (`lp_rast_priv.h:158`): `color[buf]` points
  into the tile's 64×64 staging buffer, **already offset to the
  stamp** (`x % TILE_SIZE`, `y % TILE_SIZE`); the JIT adds only the
  lane's in-stamp offset `dy*stride + dx*bpp`.
- Mask ABI: the rasterizer delivers sample 0's 16 stamp bits in
  mask0[15:0] in **raster order** (bit y·4+x; built by the SSE code in
  `lp_rast_tri.c` and copied verbatim by `lp_rast_shade_quads_mask`,
  `lp_rast.c:502`). The JIT pairs bit k with the pixel whose raster
  index is k, executing it on the lane with swizzled coordinates
  `x=(i&1)+((i&4)>>1)`, `y=((i&2)>>1)+((i&8)>>2)` — see
  `generate_quad_mask`, `lp_state_fs.c:208-300`, and the store/fetch
  offsets in `lp_state_fs.c:660-676`.
- Variant key `lp_fragment_shader_variant_key`: `lp_state_fs.h:70-101`
  (depth, stencil, blend, alpha, nr_cbufs, multisample, zsbuf_format,
  cbuf_format[], cbuf_nr_samples[], occlusion_count, …) — the FS
  gating source.
- **Linear rasterizer trap (plan-critical):** `permit_linear` at
  `lp_state_derived.c:242` is true for the demo (no zsbuf, single
  R8G8B8A8_UNORM cbuf, single viewport); the linear path never calls
  `jit_function[RAST_*]`. S1 forces it off under `LGPU_SIM`.

Vertex side (in `src/gallium/auxiliary/draw/` — the Vulkan vertex
path runs through the draw module, not llvmpipe's own VS code):

- Function type `draw_jit_vert_func`: `draw_llvm.h:145-158`; assigned
  `draw_llvm.c:563` (**interception point**); called from
  `draw_pt_fetch_shade_pipeline_llvm.c:380`.
- `vertex_header` (`draw_vertex_header.h:38-47`): bitfields
  clipmask:14 | edgeflag:1 | pad:1 | vertex_id:16, then `clip_pos[4]`,
  then `data[][4]`, one vec4 per output slot.
- Output contract of the native JIT (from `draw_llvm.c`):
  `store_clip` (line 2009) writes the clip-space position to
  clip_pos; `generate_clipmask` computes the frustum mask with
  unordered comparisons (bit0 x>w, bit1 0>x+w, bit2 y>w, bit3 0>y+w,
  bit4 z-half/full, bit5 z>w); `generate_viewport` (unless bypassed)
  rewrites the position output in place to
  `(x·(1/w)·scale+translate, …, 1/w)` using `lp_build_fmuladd`;
  `convert_to_aos` stores data[] and the header word
  (clipmask | edgeflag<<14 if !need_edgeflags | 0xffff<<16). The
  function's bool return is "any vertex's clipmask nonzero" and
  selects the clip pipeline vs the fast emit path in the caller.
- The JIT context (`draw_vs_jit_context`, `draw_llvm.h:64-68`)
  carries only planes + viewports — **no vertex-element layout**. The
  layout lives in the variant key (`key->vertex_element[]`, with the
  per-element stride in `src_stride`, used at `draw_llvm.c:1800`),
  so the VS shim needs a call-site hook:
  `lp_lgpu_vs_prepare(draw, &current_variant->key)` immediately
  before the jit call in `draw_pt_fetch_shade_pipeline_llvm.c`.
- Vertex record size (`stride` argument) = `fpme->vertex_size` =
  sizeof(vertex_header) + nr_slots·16 with nr_slots =
  MAX2(num_inputs, total_vs_outputs) (17 for the demo); slots beyond
  the shader's outputs are **not written by the native JIT** (they
  contain recycled garbage — verified by dump; the shim zeroes them,
  a difference in unused memory only).

## Step 3 — implementation

New files, all in `src/gallium/drivers/llvmpipe/` (the plan's
`lp_lgpu_*` option; the alternative `lgpusim/` directory was not
needed). One structural deviation: the two draw-module call sites
cannot `#include "lp_lgpu.h"` — libgallium and libllvmpipe are
separate static targets and the auxiliary target has no llvmpipe
include path — so `draw_llvm.c` and
`draw_pt_fetch_shade_pipeline_llvm.c` declare the three hook
functions locally with a comment. Tracked-file diff: 5 files,
+45/−1 lines.

- `lp_lgpu.c/.h` — `lp_lgpu_sim_enabled()` (getenv `LGPU_SIM`, read
  once, cached) and the hook prototypes.
- `lp_lgpu_interp.c/.h` — the warp interpreter: 32 lanes, per-lane
  x[32] (uint64) and f[32] (uint64, FLEN-64 NaN-boxing for 32-bit
  floats), warp-uniform PC, active mask, hardware mask stack with
  the spec's two-arrival reconvergence at `setrecon` points,
  deferred-kill mask (dead lanes lose side effects, keep data flow),
  exited mask (`endpgm`), identity-addressed host memory via memcpy
  (unaligned-safe) with the SLM aperture
  `[0xFFFE_0000_0000, +slmsize)` redirected to a shim scratch buffer,
  CSR reads served by a shim callback (writes fault — Xlgpu CSRs are
  read-only in v1). Instruction subset: full RV64I integer +
  M-extension, OP-32 word forms, FLW/FLD/FSW/FSD, FMV.W.X/FMV.X.W,
  Zicsr reads, fence as nop, and Xlgpu setrecon/kill/endpgm/
  rtwrite/zwrite. Anything else faults with pc+word reported.
- `lp_lgpu_fs.c` — FS shim. Gate (on the variant key): nr_cbufs==1,
  cbuf_format[0]==R8G8B8A8_UNORM, zsbuf NONE, 1 sample, no
  multisample, depth off, alpha off, blend off (incl. logicop and
  alpha-to-coverage), colormask RGBA, no occlusion query. Per stamp:
  permute the rasterizer mask from raster order into lane order,
  serve CSRs (pix.x/pix.y per lane from stamp origin + swizzle,
  laneid, facing; primid/sampleid/helper = 0 — the rasterizer passes
  no primitive ID to this ABI), run `lgpu_s1_fs` with a0 → static
  param block {1,0,1,1} (magenta), commit RT0 via
  `util_format_pack_rgba` at `color[0] + dy*stride[0] + dx*4`.
  One stamp (16 lanes) per warp, per the plan.
- `lp_lgpu_vs.c` — VS shim. Gate (on the variant key): exactly two
  non-instanced vertex elements, one R32G32_FLOAT and one
  R32G32B32_FLOAT in either order; no GS/TES, no edgeflags, no user
  clip planes. `lp_lgpu_vs_prepare` (thread-local layout; prepare
  and jit run back-to-back on one thread inside
  `llvm_pipeline_generic`) also discovers the position slot
  (`draw->vs.position_output`) and the color slot — **the unique
  non-position output in the VS's tgsi info**: Vulkan VS outputs are
  generic slots, there is no TGSI_SEMANTIC_COLOR to find (this cost
  one bring-up iteration, see below). Per batch of ≤32 vertices:
  marshal {vec4 pos, vec4 color} records (missing components filled
  0,0,0,1), run `lgpu_s1_vs` with a1/a2/a3 per ISA §9, scatter
  vertex_header records replicating the native contract bit-for-bit
  (clipmask via the same unordered comparisons; viewport transform
  via `fmaf` to match `lp_build_fmuladd`; header edgeflag=1,
  vertex_id=0xffff), return "any clipmask nonzero".
- `lp_lgpu_shaders.h` — generated by `tools/lgpu_asm.py` from
  `tools/shaders/lgpu_s1_fs.asm` / `lgpu_s1_vs.asm` (LGPU repo).
  FS (10 words): csrr pix.x/pix.y/laneid to scratch, flw the four
  param floats, rtwrite, endpgm. VS (9 words): a 4×(ld/sd) copy loop
  over the 32-byte record with a `blt` back-edge, endpgm.

Encoding verification:

- Xlgpu encodings were pinned this milestone in `isa/lgpu_isa.py`
  (spec §8 reserved the custom-0/custom-1 funct space; S1 assigns
  the bit layouts) and are consumed by both the assembler and,
  transcribed once, the C decoder. Encoder spot values:
  setrecon +16 = `0x0001000B`, kill = `0x0600000B`,
  endpgm = `0x0600100B`, rtwrite t3,f8 = `0x040E042B`
  (funct7 0x02<<25 | rs1 28<<15 | fbase 8<<7 | 0x2B), zwrite f8 =
  `0x0400142B`.
- Every base-RV word in both shaders was cross-checked against
  `llvm-mc -triple=riscv64 -mattr=+f,+d` (Xlgpu lines filtered out;
  branch offsets unaffected): **FS 8/8 words MATCH, VS 8/8 words
  MATCH**. The remaining words are the Xlgpu customs above.

## Step 4 — exit test (final build, fork commit 5462011)

Demo: `lavapipe-demo/demo/triangle`, 800×600, R8G8B8A8_UNORM,
clear (13,18,31,255), run against `/Local/chenpeng/mesa-lgpu-build/prefix`.

- (a) `LGPU_SIM` unset → pngcmp vs golden: **0 / 480,000 mismatched,
  IDENTICAL** (no native regression).
- (b) `LGPU_SIM=1` → coverage comparison (per pixel "is clear color"
  vs not, sim vs golden): **coverage mismatches: 0 / 480,000**;
  covered pixels 153,000 in both; every covered sim pixel is exactly
  (255,0,255,255) magenta (0 exceptions); exact-pixel diffs vs
  golden = 153,000 = precisely the covered set (color by design).

Bring-up defects found and fixed on the way (kept here because each
is a real ABI fact S2 will need):

1. **Color slot discovery**: gating assumed a TGSI COLOR output;
   Vulkan VS outputs are generic → color_slot −1 → fail-safe
   clip-all → empty image. Fixed by scanning the VS info for the
   unique non-position output.
2. **Tile-buffer addressing**: first FS commit used absolute pixel
   coords against the stamp-offset tile pointer → heap overrun /
   segfault. The block pointer is already stamp-relative
   (`lp_rast_priv.h:158`); only in-stamp lane offsets may be added.
3. **Mask order**: first version paired mask bit i with lane i's
   swizzled pixel; the ABI pairs bit k with raster pixel k
   (`generate_quad_mask`). Symptom: 900 edge pixels (450 sim-only +
   450 native-only) displaced by one pixel in 2-px chunks along both
   slanted edges, interior exact. Root-caused with two control
   builds: (i) LGPU_SIM=1 with both shims gated off (native JIT
   through the standard rasterizer) = pixel-identical to the golden,
   proving the delta was not the rasterizer path; (ii) VS-shim-only
   build = pixel-identical to the golden, isolating the FS side.
   Fixed by permuting the mask into lane order in the shim.

## Commits

- Mesa fork, branch `lgpu-sim` (local only): **`5462011`**
  "llvmpipe: LGPU_SIM Xlgpu shader simulation (Mesa LGPU sim plan
  S1)" — 12 files, +1223/−1. **Not pushed**: whss5 has no GitHub
  credentials; push from the local VM is pending.
- LGPU repo: **`39c01c3`** "ISA encodings pinned for S1 + shader
  assembler" (isa/lgpu_isa.py, tools/lgpu_asm.py,
  tools/shaders/lgpu_s1_{fs,vs}.asm); this report committed
  separately.

## Open issues for S2

- The FS shim's fixed signature carries no format: gating is
  R8G8B8A8_UNORM only. B8G8R8A8 and other formats need the variant
  key (or format) plumbed to the shim — do this before the S2
  translator makes FS variants common.
- Depth/stencil: zwrite results are captured by the interpreter but
  not committed (no zsbuf in the S1 gate); early/late-z semantics
  vs the native JIT's depth path need a design pass.
- Blending, alpha test, MSAA (mask1, per-sample loops, sample
  strides), occlusion queries, and `ps_invocations` fidelity
  (pipeline-statistics queries undercount under sim today) are all
  outside the S1 gate.
- `lgpu.primid` CSR reads 0: the FS JIT ABI receives no primitive
  ID; S2's interp instruction needs it plumbed from
  `lp_rast_shader_inputs` (it exists there as part of the setup
  inputs, not in the jit context).
- VS: instanced draws (instance_divisor), draws with GS/TES, user
  clip planes / clip distances, and shaders with more/fewer than
  two outputs are gated to native. The interpreter faults on
  divergent `jalr` targets and on divergent branches whose
  `setrecon` is missing (falls back to reconverge-at-warp-end);
  both need spec-conformance tests against Spike.
- The NIR→LLVM scalar translator (the actual S2 milestone) will
  replace the two canned shader binaries; the interpreter's subset
  will need the full F/D arithmetic set and the `interp`/`tex.*`
  sends (S3) on top of this milestone's seams.
