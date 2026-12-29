# RT demo selection — a ray-tracing workload for the RT block sign-off

Date: 2026-11-29. Scope: the block-validation phase builds every block
of the HW diagram at full scope, including RT. This note records which
ray-tracing support the pinned Lavapipe actually has, why the sign-off
workload is a custom demo, the proof run, and how the workload maps
onto the RT block.

Reference build throughout: Mesa 26.3.1 (tag `mesa-26.3.1`,
`fec8830e`) in `/Local/chenpeng/lavapipe-demo/`, driver
`prefix/lib/x86_64-linux-gnu/libvulkan_lvp.so`, device
`llvmpipe (LLVM 20.1.8, 256 bits)`, API 1.4.363.

## 1. Verified RT support on the pinned build

Source advertisement (`lvp_device.c`, extension table and feature
structs) and a runtime probe (minimal C program in the demo harness
pattern: `vkEnumerateDeviceExtensionProperties` +
`vkGetPhysicalDeviceFeatures2`/`Properties2` against the built
driver) agree:

| Capability | Advertised | Feature bit | Verdict |
|---|---|---|---|
| `VK_KHR_acceleration_structure` | yes | `accelerationStructure = 1` | **works** (device build) |
| `VK_KHR_ray_query` | yes | `rayQuery = 1` | **works** (FS and CS) |
| `VK_KHR_ray_tracing_pipeline` | yes | `rayTracingPipeline = 1`, `rayTraversalPrimitiveCulling = 1` | **works** |
| `VK_KHR_deferred_host_operations` | yes | (dependency ext) | present |
| AS host commands | — | `accelerationStructureHostCommands = 0` | device-side build only (`vkCmdBuildAccelerationStructuresKHR`) |
| also present | `VK_KHR_ray_tracing_maintenance1`, `VK_KHR_ray_tracing_position_fetch` | both features = 1 | bonus, unused here |

Properties from the probe: `maxGeometryCount = maxInstanceCount =
2^24 − 1`, `maxPrimitiveCount = 2^29 − 1`, `shaderGroupHandleSize =
32`, `maxRayRecursionDepth = 31`, `maxRayDispatchInvocationCount =
2^30`. So all three of {AS build, ray query, ray-tracing pipeline}
are exposed by the pinned build; §3's run is the functional proof for
the first two.

Toolchain note: the bundled glslangValidator (16.6.0) compiles
`GL_EXT_ray_query` only at `#version 460` — at `#version 450` the
extension's functions exist but the `rayQueryEXT` type is not
declared ("undeclared identifier"). The demo shaders therefore use
`#version 460`.

## 2. Survey of existing demos — all rejected

- **SaschaWillems `rayquery`** (Vulkan examples tree): needs
  `VK_KHR_ray_query` + AS in a fragment shader — the right API shape.
  But it is a windowed `VulkanExampleBase` application with loaded
  scene assets and an interactive camera; building it means building
  the whole examples framework, and its output is not a deterministic
  single-frame render without surgery. MIT code, heavy tree.
- **Khronos Vulkan-Samples `ray_queries`**: ray-query shadows over a
  rasterized Sponza scene. Same disqualifiers, plus a multi-megabyte
  glTF asset and the full samples framework.
- **Konstantin Seurer's lavapipe RT validation setup (QVK2 / Quake II
  RTX)**: this is how the lvp RT stack itself was proven upstream, but
  it is a complete game — proprietary game data, interactive,
  seconds-to-minutes per frame on CPU. Not redistributable, not
  deterministic, not a sign-off artifact.
- **Mesa tree**: no RT demo exists in-tree; the lvp CI carries only
  dEQP/CTS include lists (an external suite), and
  `src/vulkan/runtime/bvh/` holds the LBVH build shaders, not a
  workload.

Decision: **design a custom demo** in the existing harness pattern
(offscreen, fixed scene, PNG out) — the same pattern as
`tests/workloads/triangle.c` / `texquad.c`. Full control over
determinism and scene content, ~1.5 s runtime, no external assets.

## 3. The chosen demo: `tests/workloads/rtquery.c`

Scene (all constants fixed in the source; no time, no randomness):

- **BLAS 0**: one triangle. **BLAS 1**: one quad (2 triangles, XZ
  plane). Both `VK_GEOMETRY_OPAQUE_BIT_KHR`, non-indexed fp32.
- **TLAS**: 4 instances — the triangle twice (rotY ±, scaled), the
  quad as a ground plane and again scaled/rotated overhead — so
  traversal exercises instance nodes (ray transform into object
  space), box nodes, and triangle leaves of the Lavapipe BVH
  (deep-dive formats: box 56 B, triangle 48 B, AABB 32 B, instance
  120 B).
- Built with `vkCmdBuildAccelerationStructuresKHR` in the same
  command buffer that renders (host commands are not exposed).
- **Fragment shader** (fullscreen triangle VS): per pixel, a primary
  ray query (committed closest hit) shaded by instance palette,
  geometric normal reconstructed from the object-space vertices
  (SSBO) via `rayQueryGetIntersectionObjectToWorldEXT`, barycentrics
  and hit T; then a **shadow ray query**
  (`TerminateOnFirstHit`, any-hit semantics) toward a fixed light.
  Misses get an analytic gradient. 800×600, PNG out.

Build and run (from `tests/workloads/`):

```sh
G=/Local/chenpeng/lavapipe-demo/deps/glslang/bin/glslangValidator
$G -V --target-env vulkan1.2 rtquery.vert -o rtquery_vert.spv
$G -V --target-env vulkan1.2 rtquery.frag -o rtquery_frag.spv
gcc -O1 -o rtquery rtquery.c \
    -I/Local/chenpeng/lavapipe-demo/deps/vk-headers/include \
    -l:libvulkan.so.1 -lm        # + stb_image_write.h on the include path
VK_ICD_FILENAMES=/Local/chenpeng/lavapipe-demo/prefix/share/vulkan/icd.d/lvp_icd.x86_64.json \
LD_LIBRARY_PATH=/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu:/Local/chenpeng/lavapipe-demo/prefix/lib/x86_64-linux-gnu \
./rtquery rtquery.png
```

Proof run (2026-11-29, reference build): two consecutive runs are
**byte-identical**, md5 **`dd9cc4b60f89f4252fea3680d620ca70`**
(committed as `tests/goldens/rtquery.png`, provenance updated).
Content checks: 10,925 distinct colors; a hit/miss map derived from
the PNG (pixels differing from their row's background-gradient mode)
shows the designed scene — two floating triangle silhouettes, the
overhead quad as a thin band near the top, and the ground quad
filling the lower frame in perspective; sample pixels match the
analytic background exactly where the scene has no geometry.
Runtime ≈ 1.5 s.

Build note: the geometry structs referenced by
`VkAccelerationStructureBuildGeometryInfoKHR.pGeometries` must
outlive the `vkCmdBuildAccelerationStructuresKHR` call that consumes
them (they are dereferenced at record time, in a later function) —
the workload keeps them in file-scope storage; a first cut with
stack locals rendered an all-miss image.

## 4. Mapping to the block phase

- **AS build is not RT-block hardware.** On Lavapipe the build is
  LBVH compute shaders (`src/vulkan/runtime/bvh/lbvh_main.comp` et
  al., driven by `lvp_acceleration_structure.c`) plus host-side
  encode/flatten (`lvp_encode_as`, `lvp_flatten_as`) producing the
  frozen `lvp_bvh_*` format. In block terms the build therefore
  lands in **SW** (REC/COMP issue the build; MEM owns the AS storage
  and scratch) with the LBVH kernels executing as **SH-C compute
  dispatches** on the SH block — exactly the deep-dive record's staging.
  The RT block's function list starts at a built BVH in DRAM.
- **Traversal is the RT block.** The FS ray queries become
  tex-class sends from the SH block to the RT block process — the
  same asynchronous pattern as TEX (Grill 7 ruling (a)): the warp
  parks, the RT block walks the BVH (box-node fetch + dual-AABB
  test, watertight triangle test, instance transform, traversal
  stack), and the response is the committed hit record {type, T,
  barycentrics, instance id/custom index, primitive/geometry index,
  object↔world transforms}. The shadow query exercises the
  any-hit/terminate-on-first-hit path of the same interface.
  Synchronization is the ruled implicit model: a consumer of the hit
  record stalls on the scoreboard; no explicit tex/rt sync exists.
- **Sign-off diff.** The block pipeline renders `rtquery.c`'s scene
  and is compared against `tests/goldens/rtquery.png` with
  `tools/pngcmp.py`: **pixel-exact (0 mismatched pixels)** is the
  target, the same standard as the other graphics goldens. Because
  the workload's only inputs are the fixed scene and the Lavapipe
  BVH format, a mismatch localizes to the RT block's traversal or
  the AS-build staging, with no SFU-class sanctioned divergence
  (the shader's arithmetic is plain fp32 in the SH block).
