---
kind: landing
date: 2026-12-01
topic: lgpu-test-suite-research
queue-id: none
blocks: []
supersedes: []
---

# Existing Test Suites for LGPU↔Lavapipe Alignment — Research Study

*Study, 2026-12-04. Question posed by the user: the goal is a
comprehensive test suite verifying that the LGPU model is aligned
with the Mesa Lavapipe model — which existing test suites can be
used? Checked against: the Mesa fork's own CI configuration in
`/Local/chenpeng/mesa-lgpu` (branch `lgpu-sim`, the Mesa 26.3.1
release tree), the LGPU repo's function lists and M6 report, and
the upstream documentation of each candidate suite (sources in §8).*

## 1. The question, the layers, and the yardstick

"The LGPU model" exists in three layers, and a test suite can only
verify the layers it can actually drive:

- **L1 — the Mesa fork sim path** (`/Local/chenpeng/mesa-lgpu`,
  branch `lgpu-sim`). The real Lavapipe Vulkan ICD, with
  `LGPU_SIM=1` routing fragment/vertex/compute shading through the
  Xlgpu translator and the C warp interpreter inside llvmpipe.
  This layer presents a genuine Vulkan driver interface: anything
  that can run against a Vulkan ICD can run against L1, in two
  arms — `LGPU_SIM` off (stock Lavapipe behaviour, the reference)
  and on (the LGPU shader path). Alignment at L1 is therefore an
  **A/B differential** on one driver, not a comparison of two
  codebases.
- **L2 — the block model** (`/Local/chenpeng/lgpu`). Per-block C
  processes plus Spike firmware, driven by a custom harness
  replaying hand-written workloads (triangle, texquad, depthtri,
  Mandelbulb, SAXPY, reduction, rtquery). L2 has **no Vulkan ICD
  frontend**: workloads enter as scene/packet data constructed by
  the host-SW processes. No off-the-shelf Vulkan test binary can
  drive L2 at all; §4.1 sizes what an adapter would have to be.
- **L3 — the directed checkers/differentials already in the repo**
  (TEX checker, 40 cases vs the fork's gallivm service; SFU
  differential, 29,771 cases vs Spike; RT checker, 14 cases; Spike
  ISA differentials). These stay as they are; the question is what
  to add around them.

The coverage yardstick is the unexercised surface recorded at M6
(`docs/LGPU_Block_Function_Lists.md`, `docs/reports/Block_M6_report.md`):
blending, logic ops, write masks and MSAA resolve (BE's list is
*derived, unexercised* in full on this point — "no gate workload
blends, writes a stencil, or renders MSAA"), texture formats
beyond R8G8B8A8_UNORM, NPOT textures, true SAMPLE_LOD,
gather/fetch (fault by design at L2), anisotropy, depth-compare
sampling, tessellation (TG's list likewise unexercised), dynamic
descriptor indexing, queries (no QRY process was built at all),
AABB/procedural RT candidates and multi-level TLAS, and most
Vulkan draw/dispatch shapes beyond the seven workloads. The
implemented Vulkan subset is small and Vulkan-1.0-ish: one queue,
no tessellation/geometry shaders in the translator subset, limited
formats.

The repo's golden discipline is **pixel-exact / md5-based**:
goldens come from the LGPU reference build of stock Lavapipe
26.3.1 (`LGPU_REF_SFU=1`, so shader math follows the D-ISA-12
contract), and gates compare bit-for-bit. Most candidate suites
judge with *tolerances* instead. That difference is a design
input, not a detail; §5 compares judging models explicitly.

## 2. What Mesa itself runs against Lavapipe (evidence from the fork tree)

Before assessing any suite in the abstract, here is what upstream
Mesa 26.3.1 actually curates for Lavapipe, as found in the fork at
`/Local/chenpeng/mesa-lgpu/src/gallium/frontends/lavapipe/ci/`:

| File | What it is |
|---|---|
| `deqp-lvp.toml` | The dEQP-VK suite definition: `deqp-vk` against the CTS mustpass list `/deqp-vk/mustpass/vk-main.txt`, `renderer_check = "llvmpipe"`, `tests_per_group = 5000`, `fraction = 3`; plus a second pass at fraction 100 with `NIR_DEBUG=clone,serialize` (NIR stress), and a third at `tests_per_group = 1` |
| `gitlab-ci.yml` | Jobs: `lavapipe-vkcts` (15 min timeout, `DEQP_FRACTION: 9`), `lavapipe-vkcts-full` (manual/nightly, fraction 1, 2 h timeout, *base runtime 1 h 15 m*), `lavapipe-vkcts-asan` + `-asan-full` (ASan build, fractions 1000/40), `lavapipe-vkd3d` (vkd3d-proton test suite, 15 min, base runtime 8 m), `lavapipe-traces` (trace replay), `android-angle-lavapipe` (ANGLE-on-lvp CTS) |
| `lvp-fails.txt` | 883 lines of expected failures (`test,Fail` / `,Crash` / `,Timeout`) |
| `lvp-skips.txt` | 108 lines of regex skips — mostly tests that time out in the LLVM JIT (dual-source blending on r16_unorm, ray_query with tessellation stages) and graphicsfuzz cases |
| `lvp-flakes.txt` | 139 lines of known-flaky tests |
| `lvp-asan-fails.txt` / `lvp-asan-skips.txt` | 71 / 16 lines for the ASan variant |
| `lvp-vkd3d-{fails,flakes,skips}.txt` | 28 / 2 / 5 lines for the vkd3d-proton suite |
| `traces-lavapipe.toml` | Trace replay set (tracie): Unigine Sanctuary/Tropics/Heaven apitraces (D3D9/D3D11, replayed through the vkd3d-proton/wine stack — the job extends `.test-vkd3d-proton` and `.test-wine`) plus one GFXReconstruct capture (`LunarG-VulkanSamples/.../Hologram...gfxr`), each with a per-device **SHA256 checksum** expected for `lvp` |
| `gitlab-ci-inc.yml` | `.lavapipe-test` sets `VK_DRIVER: lvp` and `LVP_POISON_MEMORY: "1"` (uninitialised memory is poisoned during CI runs) |

The runner is **deqp-runner** (Rust): it parallelises a CTS run
across the machine's CPUs, compares results against a baseline
file (the fails list), automatically re-runs unexpected failures
to detect flakes, and supports flakes lists of regexes. Mesa's CI
semantics are strict in both directions — per the fork's
`.gitlab-ci.yml`, "normally, a test not matching its expected
result fails the job"; an `allow_improvements_over_expectations`
option exists precisely because an expected-failure that starts
passing is otherwise a job failure too. Mesa's own CI docs (fork:
`docs/ci/docker.rst`) describe the same model: pass a skip list to
cut runtime, pass expected failures, "and the job will only fail
on tests that aren't listed". Fractions exist because "dEQP
takes a long time to run" (`docs/ci/docker.rst`); Mesa's CI policy
target is a deqp-runner-reported runtime of about 10 minutes per
job (`docs/ci/index.rst`).

The GL-side sibling is worth one paragraph because it shares the
gallivm core with Lavapipe. `src/gallium/drivers/llvmpipe/ci/`
curates dEQP-GLES2/3/3.1, the KHR GL CTS and EGL
(`deqp-llvmpipe.toml`; fails 93 lines, skips 43, flakes 74) plus
**Piglit's `quick` profile** — all against llvmpipe *the GL
driver*. None of that executes a single Vulkan entry point; its
relevance to LGPU is only that it guards the shared gallivm
reference (§4.8).

Two facts frame everything below. First, **no CTS checkout exists
on whss5 today** — Mesa CI builds VK-GL-CTS inside its test-vk
container image; adopting it here means fetching and building it
ourselves (§4.1). Second, Mesa's curation is the strongest
evidence available for determinism: a baseline-file CI model only
works because Lavapipe's results are stable enough to diff
against 883 recorded failures, and tracie's per-device SHA256
frame checksums treat lvp output as bit-stable. The flakes list
(139 entries, with skips comments blaming JIT timeouts) marks the
known nondeterministic tail.
## 3. Candidate inventory

| Candidate | What it is | Drives | Coverage vs the unexercised list | Integration cost | Determinism / judging | Verdict |
|---|---|---|---|---|---|---|
| **VK-GL-CTS (dEQP-VK)** | Khronos' Vulkan conformance suite, ~2.8 M test cases total; Mesa runs the mustpass subset | **L1** (as an ICD client); L2: no | Broadest of any candidate: API, pipeline, texture formats/sampling, blending, MSAA, compute, derivatives, queries — but only the cases whose shaders the translator accepts measure LGPU; the rest measure stock lvp in both arms | High once: fetch + build the CTS (deqp-vk only), adopt deqp-runner + Mesa's lvp lists; runtime is the standing cost | Results stable enough for Mesa's baseline-file CI; judging is per-test with spec-derived checks and tolerances (result codes include QualityWarning), **not** bit-exact | **Usable as-is at L1** (with Mesa's curation); not usable at L2 |
| **deqp-runner + Mesa's lvp lists** | The harness and baseline files Mesa CI uses (fork: `src/gallium/frontends/lavapipe/ci/`) | L1 | — (it is what makes the CTS operable at our scale) | Low: reuse the fork's files as the starting baseline | Defines the pass model: unexpected result in either direction fails | **Usable as-is** — adopt wholesale as the L1 harness |
| **Amber** | Google's script-based shader test framework (AmberScript/VkScript); EXPECT probes on buffers/images | **L1** | Aimable: scripts are cheap to write per feature — sampling modes, formats, derivatives, arithmetic; corpus in `tests/cases/` | Low: small CMake build; runs against any ICD via the loader | Probe comparisons are exact (`EQ_RGBA` etc.) or tolerance-based per script; scripts are deterministic by construction | **Usable as-is at L1** — the best targeted shader-level A/B tool |
| **VkRunner** | Igalia's shader_runner-for-Vulkan (`.vk_shader_test` scripts: shaders + draw/compute commands + probes) — *not in the original candidate list; found via Piglit/Mesa CI docs* | **L1** | Similar aimability to Amber; existing corpus in Piglit's `tests/vulkan/` | Low: small tool (needs glslang); scripts auto-discovered by Piglit | Probes with per-test `tolerance`; deterministic scripts | **Usable as-is at L1** |
| **Piglit** | OpenGL/OpenCL test suite (thousands of GL tests); Mesa runs its `quick` profile against llvmpipe-the-GL-driver | Neither LGPU layer (GL frontend only) | Its Vulkan profile is only a harness that runs VkRunner scripts and skips entirely without vkrunner | n/a | n/a | **Not usable** for Vulkan alignment — except as the distribution vehicle for the VkRunner corpus above |
| **Crucible** | Intel-era (2015–16) Vulkan test framework in C; reference-image comparison | L1 in principle | Early-Vulkan functional tests (draw, texture, depth/stencil, compute) — overlaps Amber/VkRunner with an older, smaller corpus | Medium: dormant upstream, not in Mesa's GitLab CI (listed only for Intel's legacy CI in `docs/ci/index.rst`); expect bit-rot fixes | Judged against reference PNGs (committed, build-generated, or CPU-rasterised at runtime); per-test process isolation available | **Usable with effort at L1, low priority** — no advantage over Amber/VkRunner |
| **Trace replay (apitrace + tracie)** | Recorded application frames replayed and checksummed; Mesa already curates a set for lvp | **L1** | Real-application shapes (Unigine engines via D3D→Vulkan, one native Vulkan capture); exercises whatever the apps use, opaque and unsteerable | Low: the fork's `traces-lavapipe.toml` is directly reusable | **SHA256 frame checksums** — the closest judging model to this repo's md5 discipline; Mesa treats lvp frames as bit-stable | **Usable as-is at L1** as a real-workload differential |
| **GFXReconstruct** | LunarG's Vulkan capture/replay layer + `gfxrecon-replay` (`--screenshots`, `--replace-shaders`, `gfxrecon-extract` for SPIR-V) | **L1** (replay against the ICD); L2: no | Same as trace replay, plus a route to *manufacture* captures from any Vulkan app we run on stock lvp | Low–medium: build the tools; capture on stock lvp, replay A/B | Replay is designed for verbatim playback; screenshots give bit-comparable frames | **Usable as-is at L1**; a capture *source* for workload design, not an L2 driver |
| **SaschaWillems Vulkan examples** | ~100 example programs (tessellation, geometry shader, compute, ray tracing, …) with a benchmark mode | L1 as programs; L2 as *designs* | Categories map well onto the unexercised list, but only the subset inside the translator's reach measures LGPU at L1 | Low per example; headless/benchmark entry points exist (`-b`, `-bfs N` fixed frames; dedicated headless examples render once and write a file) | Interactive mode is time/camera-driven — determinism requires fixed-frame benchmark mode with pinned state | **Workload-source only** (L1 exerciser secondarily) |
| **Khronos Vulkan-Samples** | Khronos' official sample framework with batch/benchmark mode | L1 as programs; L2 as *designs* | Similar to SaschaWillems; framework supports `--benchmark --stop-after-frame N`, `--headless-surface`, `--screenshot <frame>` | Low–medium (framework build); headless surface needs `VK_EXT_headless_surface` (its README notes SwiftShader supports it — the software-implementation precedent again) | Fixed-frame + screenshot modes are built for scripted capture | **Workload-source only** (L1 exerciser secondarily) |
| **vkd3d-proton test suite** | The D3D12-on-Vulkan implementation's own test suite, run by Mesa CI on lvp (`lavapipe-vkd3d`, base runtime 8 min) — *found in the fork's CI, not in the original list* | **L1** through a second, independent frontend | Game-like shader/draw shapes through D3D12 semantics; indirect for LGPU (differences attribute to lvp's D3D12 layer as much as to shading) | Medium: needs the vkd3d-proton build and Mesa's wine-based runner setup | Baseline-file judging via its own fails/flakes/skips lists in the fork | **Usable with an adapter at L1** — optional, later |
| **Mesa in-tree unit tests** | llvmpipe `lp_test_*` (format, arit, blend, lerp, conv, printf, lookup) as meson `test()`s; NIR compiler tests | Neither (they test gallivm/NIR directly) | Blend and format conversion are exactly unexercised-at-L2 areas — but tested here in the *reference*, not in LGPU | Trivial: `meson test` in the existing fork build | Bit-exact unit assertions | **Usable as-is** — as reference guarding, not as LGPU tests |
| **Fossilize** | Shader-database capture/replay through the Vulkan pipeline-compile path | L1 compile path only | Compile coverage of real game shaders; no rendering assertions | Medium; not curated for lvp upstream | n/a | **Workload-source only** (translator compile exerciser); not recommended now |

## 4. Candidate assessments

### 4.1 Vulkan CTS (VK-GL-CTS / dEQP-VK)

**What it is.** The Khronos conformance suite: at XDC 2025 its
maintainers put it at ~2.8 million Vulkan test cases and ~5 M
lines of Vulkan-specific code, Apache 2.0 licensed. The checked-in
mustpass list (`external/vulkancts/mustpass/main/vk-default.txt`
in the CTS repo; Mesa's toml references the installed path
`/deqp-vk/mustpass/vk-main.txt`) defines the conformance subset.
Tests self-judge: each case checks its results against
spec-derived expectations with per-test tolerances, and reports
one of Pass / NotSupported / QualityWarning /
CompatibilityWarning / Waiver (plus Fail/Crash/Timeout in
practice). There is no reference image and no bit-exactness
requirement anywhere in the model — conformance explicitly allows
implementation-defined variation inside the spec's rules.

**How Mesa runs it on Lavapipe** is §2: deqp-runner + the fork's
`deqp-lvp.toml` + the 883-line fails baseline. That curation *is*
the integration: adopting the CTS without adopting Mesa's lists
would mean re-deriving a thousand known results.

**Fit at L1.** This is the only candidate that exercises the
whole driver, and the A/B design is clean: same binary, same
caselist, `VK_DRIVER=lvp`, once with `LGPU_SIM` unset and once
set. Two qualifications matter more than the headline:

1. **Attribution.** Most CTS groups (api.*, synchronisation,
   memory, robustness) never execute a translated shader; both
   arms run identical native code and the comparison carries no
   LGPU signal. The signal concentrates in pipeline, texture,
   image, derivative, subgroup and compute groups. The suite
   should be *selected by group*, not run whole.
2. **Decline masking — the central methodological problem.** When
   the translator declines a shader variant, llvmpipe silently
   falls back to the native gallivm JIT, and the test passes
   having executed zero LGPU code. A green CTS run with
   `LGPU_SIM=1` therefore does **not** by itself demonstrate any
   LGPU coverage. Detection exists today but is manual: declines
   are only printed under `LGPU_DEBUG` (fork:
   `src/gallium/drivers/llvmpipe/lp_lgpu_nir.c` —
   `lp_lgpu: %s translation declined: %s` at line 3884, and the
   matching `translated: %u words` line at 3932; `LGPU_DEBUG` is
   read at lines 47–51). Counting declined-vs-translated per test
   group by scanning stderr is feasible with no code change.
   There is **no aggregate counter and no strict mode** (fail the
   variant/draw on decline); adding one is a fork change. Which
   policy to adopt is an open decision (§7) — but under any
   policy, a group's coverage claim must be stated as
   "N tests, M declines", never as a bare pass count.

**Cost.** No CTS checkout exists on whss5; the CTS must be fetched
(its `external/` sources via its fetch script) and built —
building `deqp-vk` alone on 16 cores is a substantial one-time
build (order tens of minutes; the full CTS with GL targets is
much more and unnecessary). Runtime is the standing cost: Mesa's
own numbers for *native* lvp are fraction 9 ≈ a 15-minute CI job
and the full mustpass ≈ 1 h 15 m base runtime on freedesktop.org
runners. This box is shared and slower per core; a full native
baseline run here is a multi-hour job. With `LGPU_SIM=1`,
shader-heavy groups additionally execute through a scalar C warp
interpreter — orders of magnitude slower per shader than the JIT
— so SIM-on CTS work is realistic only for selected groups, not
for fractions of the whole mustpass. That is acceptable: the
groups that matter are enumerable (§6).

**Fit at L2: none, and the gap should be stated plainly.** dEQP
binaries speak to a Vulkan loader and an ICD. L2 has neither: its
inputs are scene/packet files built by the repo's host-SW
processes, its shaders are Xlgpu word streams, its memory is the
two-space model. An "adapter" that let dEQP drive L2 would have
to implement the Vulkan frontend itself — device/queue/memory/
pipeline/command-buffer objects, SPIR-V→NIR→Xlgpu translation for
arbitrary shaders, the full draw/dispatch state space — i.e. a
second Lavapipe-class driver project, larger than everything the
block phase built. The realistic bridge already exists and was
used for M2–M5: run a case at L1 under the fork's env-gated word
dump capture (`LGPU_CAPTURE`, M6 item F5) and hand-build the
corresponding L2 workload from the captured shader words plus a
scene constructed for it. That is a per-case, human-scale
process; it converts *individual* CTS cases into L2 workloads but
cannot bulk-import the suite. Industrialising it is exactly the
deferred "COMP translator-as-library" item (F5), and even then
the scene side (buffers, textures, descriptors in lvp's memory)
is not in the word dump.

### 4.2 Amber

Amber (Google, Apache 2.0) is a script framework for shader-level
tests: an AmberScript file declares shaders (GLSL, SPIR-V asm or
binary), buffers/images, a pipeline, commands, and **EXPECT**
assertions — buffer/image probes with exact (`EQ_RGBA …`) or
tolerance comparisons. Its corpus lives in `tests/cases/`, and
its README documents the workflow this study cares about: point
`VK_ICD_FILENAMES` at a software ICD and run. **SwiftShader is a
first-class backend** (`AMBER_ENABLE_SWIFTSHADER` builds it as the
ICD) — i.e. the other major software Vulkan implementation is
tested exactly this way, and SwiftShader's own dEQP documentation
shows the same pattern at CTS scale (run `deqp-vk` against the
ICD via `VK_ICD_FILENAMES`, curate a master test list). Amber is
also a build dependency of Android's dEQP, and the CTS itself
carries Amber-executed tests (the fork's `lvp-skips.txt` lists
`dEQP-VK.graphicsfuzz.*` cases — GraphicsFuzz generates Amber
scripts, and its generated tests were upstreamed into the CTS).

Fit: **L1, as the targeted shader-alignment tool.** Where the CTS
is a flood, Amber is a scalpel: one script per behaviour, seconds
per run, assertions stated in the script. Writing scripts against
the unexercised list (sampling modes and LOD behaviour, formats,
derivatives, arithmetic edge cases) is the cheapest way to aim
tests at specific LGPU semantics — with the same decline caveat
as §4.1 (a declined shader makes the script test native code;
`LGPU_DEBUG` accounting applies). Amber cannot drive L2 (same
missing-frontend reason), and its scripts are not L2 workloads.

### 4.3 VkRunner and Piglit

**Piglit itself is not usable for this project.** It is "a
collection of automated tests for OpenGL and OpenCL
implementations"; Mesa runs its `quick` profile against
llvmpipe's GL frontend (§2), which shares no code path with the
Vulkan layers under test beyond gallivm itself. Its Vulkan
surface is plumbing: the `vulkan` profile "consists entirely of
VkRunner tests" and every test skips if vkrunner is absent, and a
`deqp_vk` profile exists only to run the CTS under Piglit's
reporting.

**VkRunner, the tool Piglit's Vulkan profile wraps, is a real
candidate** (found during this research; it also appears in Mesa's
own CI documentation list of test tools). Written by Igalia
(originally for Intel's CI), it runs `.vk_shader_test` scripts:
`[vertex/fragment/compute shader]` sections in GLSL (compiled via
glslangValidator), a `[test]` section of draw/compute commands,
and `probe` / `relative probe` assertions with per-test
`tolerance`. It is integrated into both Piglit (any
`.vk_shader_test` under `tests/vulkan/` is auto-discovered) and
the VK-GL-CTS. Fit and caveats are Amber's: L1-only, script-cheap,
aimable, subject to decline accounting. Amber and VkRunner
overlap heavily; Amber is the better primary (larger corpus,
image/buffer EXPECT model, SwiftShader precedent), VkRunner a
cheap second corpus if wanted.
### 4.4 Crucible

Crucible is Mesa's own early Vulkan test framework (Intel, 2015):
tests are C functions written against its API (`crucible.h`),
run headless with no window system, and judged by comparison
against **reference images** — PNGs committed in the repo,
generated at build time by `crucible bootstrap-test`, or
rasterised on the CPU at runtime. It offers per-test process
isolation. Its test list covers the early-Vulkan functional core:
clears, simple draws, textures, depth/stencil, compute dispatch.

Two facts cap its value here. First, it is **dormant for Mesa CI
purposes**: it appears in the fork's `docs/ci/index.rst` only in
the Intel legacy-CI test list ("the Intel CI runs a lot more
tests: Crucible, CTS, dEQP, Piglit, Skia, VkRunner, WebGL"), and
in no GitLab CI job in the tree. Second, everything it covers is
covered better by Amber/VkRunner scripts or CTS groups, with
living maintenance. Verdict: usable at L1 with bit-rot risk, but
there is no gap it fills; not recommended as part of the
composition. As an L2 workload source it has no advantage over
the demo corpora (§4.6).

### 4.5 Trace replay: apitrace/tracie and GFXReconstruct

Mesa already replays recorded frames against lvp in CI (§2): the
fork's `traces-lavapipe.toml` lists Unigine apitraces (replayed
through wine + vkd3d-proton, since they are D3D captures) and one
native Vulkan **GFXReconstruct** capture, each pinned to a
per-device SHA256 checksum for `lvp`. This is the one place in
Mesa's own practice where Lavapipe output is judged
**bit-exactly** — the same discipline as this repo's md5 gates.

GFXReconstruct (LunarG, MIT) is the general tool: a Vulkan layer
captures an application's API calls and memory contents into a
self-contained `.gfxr`; `gfxrecon-replay` plays it back "as
close to the original as possible" — verbatim playback for
regression testing, architecture simulation and silicon bring-up
are its stated use cases — with `--screenshots` /
`--screenshot-all` to dump presented frames, `--replace-shaders`
to substitute shader binaries, and companion tools
(`gfxrecon-extract` pulls the SPIR-V out of a capture;
`gfxrecon-toascii` lists the call stream).

Fit: **L1, as the real-workload differential.** Capture (or
reuse) a handful of traces on stock lvp, replay with `LGPU_SIM`
off and on, compare screenshots bit-for-bit. This tests the
translator/interpreter against application-shaped shader mixes
that no test author enumerated — the complement to the CTS's
enumerated cases. It does not steer coverage (you get what the
app does), and it cannot drive L2: a `.gfxr` is an API recording,
and turning one into scene/packet form is the same unsolved bulk
extraction as §4.1 (SPIR-V extraction feeds COMP only). Note the
in-tree trace set is small and partly D3D-flavoured; capturing
two or three native-Vulkan traces from §4.6 programs on stock
lvp would give cleaner material.

### 4.6 Workload corpora: SaschaWillems examples and Khronos Vulkan-Samples

Neither corpus is a test suite — nothing in either asserts a
result — but both are the practical source of new *workloads*,
which is what L2 consumes and what L1 A/B runs need beyond
synthetic cases.

- **SaschaWillems/Vulkan**: ~100 single-purpose examples
  (tessellation, geometry shaders, compute, ray tracing, deferred,
  …). Entry points for scripted use: a benchmark mode (`-b`,
  `-bfs N` renders a fixed frame count) and dedicated headless
  examples that submit once, read back and store to disk (the
  `headless` and `offscreen` examples). Interactive mode animates
  from wall-clock time and mouse state, so determinism requires
  the fixed-frame path with pinned camera/scene state.
- **KhronosGroup/Vulkan-Samples**: the official samples in a
  framework with batch operation: `vulkan_samples sample <name>
  --benchmark --stop-after-frame N`, plus `--headless-surface`
  (VK_EXT_headless_surface) and `--screenshot <frame>`. Its README
  explicitly notes SwiftShader supports the headless surface —
  the framework was designed to run against software
  implementations.

Conversion into this repo's flow, per workload: (i) at L1, run
the example on the fork with `LGPU_SIM` off/on and compare the
rendered frame md5 — no conversion at all, just harnessing;
(ii) at L2, the rtquery precedent — pick an example whose
features sit inside the implemented subset, and hand-build the
corresponding host-SW scene/packet workload, with the golden
taken from the LGPU reference build (`LGPU_REF_SFU=1`) exactly
as the seven existing workloads do. Step (ii) is days per
workload, not minutes; the corpora's role is to prioritise *which*
workloads are worth that cost (blending and MSAA examples first —
BE's unexercised list is the largest single gap).

### 4.7 vkd3d-proton test suite

Found in the fork's CI rather than in the original candidate
list: Mesa runs the vkd3d-proton project's own D3D12 test suite
against lvp (`lavapipe-vkd3d`, 15-minute job, 8-minute base
runtime; baseline files `lvp-vkd3d-fails.txt` 28 lines, flakes 2,
skips 5). The tests speak D3D12 and reach lvp through
vkd3d-proton's translation layer, so at L1 they exercise the
translator/interpreter through a second, independent,
game-oriented frontend. Attribution is weaker (a divergence could
live in the D3D12 layer), and setup needs the vkd3d-proton build
plus Mesa's wine-based runner. Verdict: a legitimate later
addition at L1, not part of the first composition.

### 4.8 Mesa in-tree tests (llvmpipe / NIR)

The fork's llvmpipe carries unit tests registered as meson
`test()`s (`src/gallium/drivers/llvmpipe/meson.build`):
`lp_test_format`, `lp_test_arit`, `lp_test_blend`, `lp_test_lerp`,
`lp_test_conv`, `lp_test_printf`, `lp_test_lookup_multiple`.
These test gallivm's code generation directly — arithmetic,
blending, format conversion — with bit-exact assertions, and the
NIR tree has its own compiler tests. They execute **no LGPU
code**: the interpreter and translator are separate
implementations. Their role is guarding the *reference*: when an
L1 A/B divergence appears, a green lp_test run on the same build
is evidence the native side is intact. Cost is minutes in the
existing build; adopting them is free and should be unconditional.
(Fossilize, Mesa's shader-database replay, would exercise the
translator's compile path over real game shaders, but asserts
nothing about results and is not curated for lvp; noted for
completeness, not recommended.)

## 5. Determinism and pass criteria vs the repo's golden discipline

| Suite | How it judges | Relation to the repo's pixel-exact/md5 gates |
|---|---|---|
| L2/L3 (existing) | Bit-exact vs `LGPU_REF_SFU` contract goldens | The discipline itself |
| dEQP-VK | Per-test spec checks with tolerances; QualityWarning is a conformance pass | **Weaker.** A test can pass in both arms while the arms differ within tolerance. For alignment, the CTS verdict is a first filter only; the A/B *image/buffer comparison* on covered groups is the actual gate |
| Amber / VkRunner | Script-stated probes, exact or per-script tolerance | Controllable: write probes exact where the LGPU contract is exact (integer, unorm round-trips), tolerant only where D-ISA-12 allows ULP slack (SFU) |
| Trace replay (tracie model) | SHA256 of the rendered frame | **Identical discipline** — bit-exact frame comparison |
| Demo corpora | Nothing (no assertions) | Goldens must be manufactured: md5 of the frame from the reference build, as the repo already does |
| lp_test_* | Bit-exact unit assertions | Same discipline, but on the reference implementation |

Determinism evidence: Lavapipe is deterministic enough in
practice for Mesa to run baseline-file CI (883 recorded expected
failures stay recorded) and SHA256 frame checksums against it.
The known exceptions are the flakes list (139 entries) and
JIT-timeout skips — variance in *whether a slow test finishes*,
not in pixel values. For the LGPU arms specifically: the C warp
interpreter is deterministic (fixed order, no wall-clock inputs),
and the L2 block model has already demonstrated bit-stable gates
across the M0–M5 chain. The one structural nondeterminism to
design around is CTS *scheduling* (deqp-runner parallelises and
retries), which affects wall time, not results.

One asymmetry deserves emphasis. The repo's goldens come from the
**LGPU_REF_SFU reference build** because stock Lavapipe's SFU
polynomials legitimately differ from the D-ISA-12 contract. At
L1 the A/B comparison is internal (SIM off vs on, same build), so
no golden is needed and the SFU question shows up as an A/B
difference to be *explained*, not a failure: Mandelbulb-class
shaders will differ between arms by exactly the sanctioned SFU
distance unless the off-arm also runs `LGPU_REF_SFU=1`. The
clean L1 setup is therefore: off-arm = reference build
(`LGPU_REF_SFU=1`, `LGPU_SIM` off), on-arm = same build with
`LGPU_SIM=1` — then any residual difference is a genuine
translator/interpreter divergence, with the S5 attribution as the
worked example.
## 6. Recommended composition

Ordered so each phase is useful alone and later phases inherit
its baselines. L1 first: it is the only layer existing suites can
drive, and its A/B results tell us where L2 workload effort
(phase 4) buys the most.

**Phase 0 — reference guarding (days, no new dependencies).**
Add the fork's `lp_test_*` meson tests (and the NIR test suite)
to the regular fork test runs. They guard the native reference
that every A/B comparison stands on. Keep the L3 directed
checkers as they are.

**Phase 1 — L1 CTS beachhead (the core of the suite).**
Fetch and build VK-GL-CTS (`deqp-vk` target only) and deqp-runner
on whss5. Reproduce Mesa's own curation first: run
`deqp-lvp.toml` with Mesa's `lvp-fails/skips/flakes` lists,
`LGPU_SIM` **off**, `LGPU_REF_SFU=1`, at a modest fraction, and
confirm the result matches the recorded baseline shape (the
883-line fails list is the expectation, not a target to beat).
Then run **selected groups** with `LGPU_SIM=1`, chosen against
the unexercised list: texture format/sampling groups (formats
beyond R8G8B8A8_UNORM, NPOT, LOD paths), blending groups,
derivatives, compute and subgroup groups, query groups. Every
SIM-on run carries `LGPU_DEBUG=1` decline accounting; a group is
reported as "N tests / M declines / K divergences", and for the
groups claimed as covered, capture and compare the rendered
outputs between arms bit-exactly (the CTS verdict alone is not
the gate, per §5). Maintain the LGPU-specific baseline as new
files in this repo (an `lgpu-fails`/`lgpu-skips` pair in the
Mesa format), never by editing Mesa's lists in the fork.

**Phase 2 — L1 script suites (targeted semantics).**
Build Amber; adopt its `tests/cases` corpus as-is for a first
A/B pass, then write scripts aimed at the unexercised list where
the CTS is too blunt or too slow under the interpreter: sampling
edge cases, format conversions, SFU-adjacent arithmetic (with
D-ISA-12 tolerances stated in the script), barrier/shared-memory
compute shapes. Add Piglit's VkRunner corpus (`tests/vulkan/`)
if a second script corpus is wanted — it is nearly free once
VkRunner builds.

**Phase 3 — L1 real-workload differential.**
Replay the fork's tracie set (Unigine apitraces + the Hologram
`.gfxr`) A/B with frame checksums, in the tracie model. Capture
two or three native-Vulkan traces with GFXReconstruct from
SaschaWillems/Vulkan-Samples programs running on stock lvp, and
add them to the set. In parallel, run a handful of those example
programs directly (benchmark/headless modes, fixed frames) A/B
with frame-md5 comparison.

**Phase 4 — L2 workload growth (the only route to L2 coverage).**
No suite drives L2 (§4.1); its alignment suite grows
workload-by-workload, prioritised by phase 1–3 findings and by
the unexercised list: blending/MSAA first (BE's list is wholly
unexercised there), then texture formats/NPOT at TEX, then the
remaining RT shapes. Sources: the §4.6 corpora for scene designs,
and individual CTS/Amber cases via the existing `LGPU_CAPTURE`
word-dump bridge where a shader is the interesting part. Goldens
from the LGPU reference build, md5 gates, exactly as the seven
existing workloads. If the capture bridge is to become a bulk
path rather than a per-case one, that is the F5
translator-as-library work and should be ruled as its own
program.

**Explicitly not in the composition:** Piglit's GL profiles (no
Vulkan path), Crucible (dormant, fully overlapped), Fossilize
(compile-only signal), and — for now — the vkd3d-proton suite
(phase 5 candidate if a second frontend's shapes are wanted).

## 7. Open decisions for the user

1. **Layer order.** This study recommends L1 first (phases 0–3),
   L2 growth after (phase 4), because only L1 can consume
   existing suites. The alternative — growing L2 workloads first
   — spends the same effort with no suite leverage. *Needs a
   ruling before any build starts.*
2. **Decline policy at L1.** (a) Count-and-report: use today's
   `LGPU_DEBUG` stderr lines, no fork change; coverage claims
   carry decline counts. (b) Strict mode: add a fork option that
   fails a variant/draw on decline, making "covered" mean
   "executed on LGPU"; a fork change with its own maintenance.
   (c) Count now, strict later for the groups claimed as gates.
   The study recommends (c).
3. **CTS scope.** Full-mustpass native baseline (multi-hour runs
   on this box) vs fraction runs + selected groups (the Mesa CI
   shape). The study recommends the Mesa shape; a full baseline
   is a one-off calibration, not a gate.
4. **L1 judging standard.** CTS verdicts only, or verdicts plus
   bit-exact arm-vs-arm output comparison on covered groups
   (§5). The study recommends the latter — it is what makes the
   L1 suite an *alignment* suite rather than a conformance
   sample.
5. **Baseline ownership.** Adopt Mesa's fails-list mechanism with
   LGPU-owned baseline files in this repo (recommended), vs a
   simpler pass/fail ledger per group.
6. **SFU arm configuration.** Run the CTS/script A/B with the
   off-arm on the `LGPU_REF_SFU=1` reference build (recommended,
   §5) so SFU-contract differences do not masquerade as
   divergences — or run stock and itemise the known SFU distance
   per affected group.

## 8. Sources

In-tree (fork `/Local/chenpeng/mesa-lgpu`, branch `lgpu-sim`;
lgpu repo `/Local/chenpeng/lgpu`):

- `src/gallium/frontends/lavapipe/ci/` — `deqp-lvp.toml`,
  `deqp-lvp-asan.toml`, `gitlab-ci.yml`, `gitlab-ci-inc.yml`,
  `traces-lavapipe.toml`, `lvp-fails.txt` (883), `lvp-skips.txt`
  (108), `lvp-flakes.txt` (139), `lvp-asan-fails.txt` (71),
  `lvp-asan-skips.txt` (16), `lvp-vkd3d-{fails,flakes,skips}.txt`
  (28/2/5), `lvp-android-angle-fails.txt` (145).
- `src/gallium/drivers/llvmpipe/ci/` — `deqp-llvmpipe.toml`,
  `llvmpipe-{fails,skips,flakes}.txt` (93/43/74);
  `src/gallium/drivers/llvmpipe/meson.build` (`lp_test_*`
  registrations); `lp_lgpu.c` (`LGPU_SIM`), `lp_lgpu_nir.c`
  (`LGPU_DEBUG`, decline/translated logging at lines 3884/3932).
- `docs/ci/index.rst`, `docs/ci/docker.rst` (Mesa CI test set,
  expected-failure semantics, fractioning rationale);
  top-level `.gitlab-ci.yml` (expected-result job semantics).
- lgpu repo: `docs/LGPU_Block_Function_Lists.md`,
  `docs/reports/Block_M6_report.md` (the unexercised yardstick;
  F5 / `LGPU_CAPTURE`).

Web (read 2026-12-04):

- VK-GL-CTS: project README (mustpass lists, result codes,
  fractioning) —
  https://chromium.googlesource.com/external/github.com/KhronosGroup/VK-GL-CTS/+/refs/heads/main/README.md ;
  XDC 2025, Ricardo Garcia (Igalia), "VK-GL-CTS" (scale,
  Apache 2.0) — https://indico.freedesktop.org/event/10/contributions/442/attachments/227/342/XDC2025%20-%20VK-GL-CTS.pdf
- deqp-runner documentation (parallel runs, baseline comparison,
  flake re-runs) — https://docs.rs/crate/deqp-runner/0.23.2
- SwiftShader dEQP guide (ICD selection via `VK_ICD_FILENAMES`,
  curated test lists) —
  https://swiftshader.googlesource.com/SwiftShader/+/refs/heads/main/docs/dEQP.md
- Amber: https://github.com/google/amber (Apache 2.0; EXPECT
  model; SwiftShader backend; `tests/cases/` corpus)
- Crucible: https://gitlab.freedesktop.org/mesa/crucible
  (headless design, reference-image judging, bootstrap
  generation)
- Piglit: https://piglit.freedesktop.org (GL/OpenCL scope;
  `vulkan.py` = VkRunner-only profile; `deqp_vk.py`, `replay.py`)
- VkRunner: https://blogs.igalia.com/nroberts/2019/02/18/vkrunner-a-vulkan-testing-tool/
  (script format, probes/tolerances, Piglit + CTS integration)
- GFXReconstruct: https://github.com/LunarG/gfxreconstruct
  (MIT); LunarG, "GFXReconstruct" (Vulkanised 2023) —
  https://dev.vulkan.org/user/pages/09.events/vulkanised-2023/vulkanised_2023_gfxrreconstruct_tools_to_capture_and_replay_graphics_api_calls.pdf ;
  `gfxrecon-replay` man page (screenshot/replace-shader options)
- SaschaWillems/Vulkan: https://github.com/SaschaWillems/Vulkan
  (benchmark mode, `-bfs`, headless examples)
- KhronosGroup/Vulkan-Samples: https://github.com/KhronosGroup/Vulkan-Samples
  (batch/benchmark mode, headless surface, screenshots)
