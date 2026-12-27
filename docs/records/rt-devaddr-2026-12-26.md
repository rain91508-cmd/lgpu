---
kind: landing
date: 2026-12-26
topic: rt-devaddr
queue-id: none
blocks: []
supersedes: []
---

# RT device_address crash — root cause and fix (2026-12-26)

Tips at start: mesa-lgpu `lgpu-sim` 31bb783, lgpu `master` ddfd6cc.
Push on commit, no CI (user rule 2026-12-24). Work dir
`/Local/chenpeng/rt-devaddr/` (census, lists, run evidence).

## Root mechanism

`*_device_address` is VK_KHR_device_address_commands, not geometry
address form: CTS creates the AS with
`vkCreateAccelerationStructure2KHR`, `addressRange.address =
bufferBDA + offset`. While the LGPU sim is enabled the BDA this
driver handed out is the registry GPU form (e.g. `0x40000500`), and
vk-common stores it verbatim in `accel_struct->addr`, so
`vk_acceleration_structure_get_va()` returns GPU form for
device-address-created ASes and host form for traditional
buffer+offset ASes. Every consumer assumed host form.

`lvp_GetAccelerationStructureDeviceAddressKHR` treated the
already-GPU-form va as a host pointer: `lp_lgpu_gpu_addr_of` missed,
`lp_lgpu_gpu_addr_for((void *)va, size)` then registered the GPU
address itself as a host range. The handed-out instance reference
named that poisoned region; the TLAS build kernel's load translated
into it and the interpreter `memcpy` segfaulted on the GPU address
as a host pointer. Confirmed on one directed case
(`...sparse_binding_structures.chit_shader.gpu_built.aabbs.
different_instances.nopadding.0_0_0_0_bottomgeneric_device_address`):
ref Pass, sim Crash, fault `0x4000050c`, registry assign
`host=0x40000500 size=152` from
`lvp_GetAccelerationStructureDeviceAddressKHR`, region
base `0x40005300` host `0x40000500`.

Sibling root, same class: the serialization copy handlers read the
`VkDeviceOrHostAddressKHR` union as `hostAddress`, but
`CmdCopyAccelerationStructureToMemoryKHR` /
`CmdCopyMemoryToAccelerationStructureKHR` carry a device address
(the host form belongs to the host commands lavapipe does not
implement). In sim that is GPU form; the handler segfaulted writing
the serialization header at `0x47a34500`.

## Fix (mesa, 3 files)

- `lvp_acceleration_structure.c`: GetASDeviceAddress returns a
  <=32-bit va unchanged while sim is enabled — it is already the
  app-visible GPU form; only wider host VAs need translation (the
  same form rule `resolve_bda` applies).
- `lvp_execute.c`: copy-AS, copy-memory<->AS and write-properties
  handlers resolve `get_va()` through `lvp_lgpu_resolve_bda`
  (identity for host form, GPU form to host); copy-memory<->AS
  resolve `src/dst.deviceAddress` the same way.
- `lp_lgpu.c`: registry assign refuses a "host" value inside
  `[LP_LGPU_GPU_SPACE_BASE, LP_LGPU_GPU_SPACE_END)` — a GPU address
  is never a host range to register; `lp_lgpu_gpu_addr_for` is the
  identity for a registered GPU address. This retires the poison
  class at the registry, not only at the one caller.

Defect 8 preserved: no shader-visible value changes form. The
app-visible AS address stays the registry GPU form it already was;
host pointers are recovered only host-side in execute handlers and
never handed to a shader. The registry guard makes the converse
confusion (GPU form registered as host backing) a refusal instead
of a poisoned region.

## Directed results (sim arm, final binary)

- device_address 210 ray_query + 72 ray_tracing_pipeline:
  **282/282 Pass, declined 0** (`runs/devaddr282-final/`).
- Serialization crash subset `operations.*.serialization.
  gpu_built.*` 104 (of 476 population; rest sampled
  NotSupported both arms): **104/104 Pass, declined 0**
  (`runs/ser104/`).

## Sibling shapes re-censused

Census exact from mustpass (`CENSUS-NOTES.md`): serialization 476
(crash subset 104, above), stress 26, watertightness 126 (117
executed), builtin instanceid 39 (35 executed). Sampled crashes
pre-fix: stress 7, watertightness 46, instanceid 2 (both RTP
`*_256_256`). Re-run of those 55 sampled crash cases against the
fix: still faulting — CS interpreter faults in the large-AS build
kernel, traditional AS form, **not** the device_address root and
not retired by this landing. Full sibling populations were not
re-run locally (heavy sim cases under host load; chunk/case
timeouts); exact status is recount work. Named remainder:
stress/watertightness/instanceid large-AS CS fault shape.

## Regression verification (local, sampled per 2026-12-22 rule)

- Regress 6,407: **6,407/6,407 Pass, declined 0**.
- Sample tranche1 1,000 vs stage-exec baseline: flips 0,
  refPass-simNonPass 0, declined-cases 8 (as baseline).
- Sample mechanism 1,000: declined-cases 0; 3 robustness
  `oob_uniform_read` Fail, deterministic isolated; 2 already Fail
  in the stage-exec baseline, 1 Pass->Fail vs that baseline.
  A/B: all 3 Fail identically on the unpatched tree (31bb783)
  isolated — pre-existing, not this landing.
- Sample capability 1,000 (207 RT): declined-cases 1;
  refPass-simNonPass 7 = 4 watertightness Crash (pre-existing
  sampled crash shape, isolated timeout under load) + 2 heavy
  stress/watertightness timeouts (Pass in admit sample) + 1
  `rayqueryterminate.tesc` Fail, deterministic isolated, Pass in
  admit sample, Fail identically on the unpatched tree —
  pre-existing (stage-exec era), not this landing.
- Goldens x6 byte-exact, twice: triangle c04b34ff, texquad
  0904bd97, Mandelbulb e05bda4d, saxpy 9b86fc53, reduce 62778836,
  rtquery dd9cc4b6 (native = sim = checked-in golden).
- Block chain `run_m5.sh` solo cold: M2-M5 gates all passed.
- Strict groups: no new declines in any sample above
  (mechanism declined-cases 0; tranche1 declines unchanged).

## Revised expected headlines

Stage-exec expectation was PASS-ON ~1,463,180 / fallback ~11,600 /
diverged ~1,720. This landing retires 282 device_address + 104
serialization Crash shapes directed Pass declined 0: diverged
**~1,720 -> ~1,334**, PASS-ON **~1,463,180 -> ~1,463,566**,
fallback unchanged ~11,600, if those shapes were fully inside the
prior diverged estimate. Exact only by recount; baselines not
rewritten. Remaining named diverged: stress/watertightness/
instanceid large-AS CS fault shape (sampled 55 crash cases),
entrants remainder ~90, capability fallback/diverged estimates.
