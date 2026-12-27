---
kind: landing
date: 2026-12-15
topic: gates-fbfetch
queue-id: none
blocks: []
supersedes: []
---

# Gates item 5 — framebuffer fetch / subpass input attachments — landing record, 2026-12-15

Ruling (user, 2026-12-14, grill item 9 option A): a DEDICATED FETCH
PATH — the texture unit never sees the framebuffer. Block-model
form: a new backend function reading the per-slice Tile SRAM at the
fragment's tile-relative position (core sends attachment selector +
sample; backend computes the SRAM offset from position + residency
metadata; SRAM non-addressable; residency by construction).
Functional-sim form: the same request serviced from the draw's
render-target state against the memory-resident surface.

State: /Local/chenpeng/gates-fbfetch/RESUME.md (measurement, recon,
design, full gate detail). Tips at start: lgpu 7dd664f, mesa-lgpu
74ca369, riscv-isa-sim fb2fb1b. Decline baseline of record (local
instrument, post-dynhandles): 16,002 events / 14,347 cases.

## Measurement first (before any implementation)

- The 405-set, reconstructed exactly from the re-census working
  state (succgates/recensus/families-current.json["subpass"]):
  180 multisample pipeline cases, 108
  descriptor_limits.fragment_shader.input_attachments_*, 99
  multisample_shader_builtin, 12 push_descriptor.graphics, 6
  image.general_layout.input_attachment. Baseline on the
  pre-change build: 405 Pass (fallback), 1,808 decline events, 3
  translated shaders. (The post-dynhandles universe jsonl
  attributes 1,804 events to the same set — a 4-event instrument
  variance between runs; nothing gates on the exact pre-count.)
- Reason census over the 405 (LGPU_DEBUG, per-case attribution):
  1,258 events "image op on subpass image outside subset"; 20
  events "tex size without a traced image handle slot"; 2 events
  "store_output with non-constant offset". 376 cases carried only
  the subpass reason.
- The wider family, enumerated and NOT absorbed: the Dec-6
  `load_output` population — 3,462 cases / 3,536 events, recovered
  exactly from decline-census/runs/full/reasons.json, ALL still
  declining post-dynhandles (3,136 blend_operation_advanced + ~326
  extended_dynamic_state). It does NOT share the 405's mechanism:
  those shaders read back their own OUTPUT variable
  (nir_intrinsic_load_output on the fb_fetch_output var — no
  descriptor, no bindless handle, no subpass image), where the
  405's form is a subpassInput image read through
  bindless_image_load with image_dim=Subpass. Overlap with the
  405: zero. The fetch service's documented extension point for
  that family: same gfxio op, selector = output index, entry
  published from the shim's live tile pointer. Left for a later
  item, with its population on record.
- Name-visible residue: 58 further declining cases carry
  subpass/input_attachment name tokens but belong to neither set;
  probed representatives decline with "tex size without a traced
  image handle slot" — the unseeded-size-handles family. With the
  405 + 3,462 + 58, every fb-named declining case is accounted.

## Recon (summary; full text in RESUME.md)

- A subpass load reaches the translator as
  nir_intrinsic_bindless_image_load, image_dim=Subpass/SubpassMS,
  coords = the staged fragcoord triple; the handle prepass
  resolves its handle to a tex slot with is_storage=true, exactly
  like a storage image. The dim check in image_op_common was the
  only gate.
- Lavapipe writes INPUT_ATTACHMENT descriptors into the set
  exactly like STORAGE_IMAGE (lvp_descriptor_set.c): the slot's
  lp_jit_image IS the attachment view (base/strides/extent/
  num_samples/sample_stride). The descriptor binding the shader
  named is the selector; there is no separate Vulkan input-
  attachment index at this level.
- Llvmpipe does not copy tiles: the rasterizer's color pointers
  address the surface's mapped memory directly, and the FS shim
  commits through them. The reference arm (gallivm) reads the
  attachment image's memory at the staged fragcoord — the same
  memory. Semantics, as ruled: cross-subpass reads see the
  earlier subpass's completed writes (memory-resident in the
  sim); the same-draw self-dependency case follows the
  functional model's in-order fragment execution — a fetch sees
  writes committed by earlier fragments at that pixel (earlier
  stamps of the same draw have committed through the color
  pointer into the same surface memory the fetch reads; the
  fetching fragment's own not-yet-committed rtwrite is not
  visible to it, exactly as in the reference, whose output
  stores also land in the epilogue). No ordering machinery
  beyond this exists at the functional level, and none was
  invented.
- The block pipeline has NO subpass execution surface: its FS
  executes captured demo programs; no render-pass machinery
  exists block-side.

## What landed

Encoding (lgpu): FBFETCH in the gfxio group — funct3 2 (rtwrite
0, zwrite 1, 2 was free), pinned in isa/lgpu_isa.py with
enc_fbfetch(rs1, rs2, fbase); lgpu_enc.h regenerated and
byte-identical in its three homes (md5
e268047bf2831059d680f4f702d66b50). Word form: rs1 field = t1
(x6) = attachment selector (the subpass slot's published entry
handle), rs2 field = t2 (x7) = sample index, rd field = 28 =
first of the four x-registers receiving the texel.

Sim (mesa-lgpu):
- Translator: tex_slot.is_subpass; bindless_image_load on a
  Subpass/SubpassMS dim routes to xlate_subpass_load, which
  emits fbfetch (FS only; sample from src[2] for SubpassMS,
  else 0). The NIR's staged fragcoord triple is dead by
  construction and is not consumed — the executor's own
  position is the address. Store/atomic/sparse-load on subpass
  images keep the existing gate and reason (input attachments
  are read-only).
- Publication: a subpass slot publishes through the storage
  branch of lp_lgpu_tex_build_tables unchanged (the descriptor
  lavapipe wrote IS a storage-form descriptor) and the entry
  is flagged img_entry_is_fetch[] in the tex ctx.
- Service (lp_lgpu_tex_fb_fetch): per participating lane —
  helpers included, as for tex, since their values feed quad
  data flow — address = base + sample·sample_stride +
  layer·img_stride + y·row_stride + x·blocksize through the
  region table; layer = the launch's view_index; position =
  the shim's per-lane pix_x/pix_y. Conversion follows the
  attachment format through the same machinery the color path
  uses: color formats through util_format_unpack_rgba, the
  exact inverse of the util_format_pack_rgba the store path
  and the FS color commit use (float-class formats → float
  words, pure-integer → raw sign-extended words);
  depth/stencil attachments — which have no rgba unpack in
  the format tables at all — through the format layer's own
  zs fetch (util_format_unpack_z_float /
  util_format_unpack_s_8uint, replicated zzz1 / sss1 exactly
  as lp_bld_format_soa.c does for the JIT image path).
  Out-of-extent positions read zero (the image path's
  robustness); a selector that is not a published fetch
  entry faults the warp.
- Interp: gfxio funct3=2 dispatches to a new fb_fetch
  callback on the warp state (trace_op-shaped); results are
  plain x registers under the dquery contract (read back
  immediately; no SPR bank sync). No callback installed →
  fault.

Block side (lgpu): the function lists gain SH (13) (fetch
sends: marshal selector + sample, position from launch state,
pend the texel group in the scoreboard; the texture unit never
sees the framebuffer) and BE (9) FBFETCH (Tile SRAM offset from
fragment position + residency metadata; cross-subpass and
same-draw visibility through the tile's own ordering), marked
***derived, unexercised*** in the lists' own idiom: **the block
execution gap is stated plainly — no block subpass execution
surface exists today, so the design amendment + the sim landed
and no block subpass model was fabricated.** The block interp
decodes fbfetch (plus its scoreboard mask arm: reads rs1+rs2,
writes rd..rd+3); with no BE service wired into a block FS
launch it faults as an out-of-subset send.

Spike (riscv-isa-sim): fbfetch decoded and disassembled
(match 0x0400202B, mask 0xFE00707F); execution raises
illegal-instruction — Spike's harness carries no render-target
state (its rtwrite/zwrite are capture-only). liblgpu.so
rebuilt clean.

## Directed verification (gates-fbfetch/directed/fb_check.c)

Vulkan harness on lavapipe; sim arm and native control arm
produce identical analytic readbacks; sim arm LGPU_ACCT clean,
zero declines, the fetch FSs accounted as translated:
- (a) two-subpass: subpass 0 writes pattern(x,y); subpass 1
  fetches its own pixel and adds a constant. A readback =
  pattern exactly; B readback = pattern+delta at every pixel.
- (b) self-dependency: one subpass, A as color + input
  attachment (BY_REGION self-dependency), A cleared to a
  sentinel; draw 2's fetch observed draw 1's committed writes
  (final A = pattern+delta; the sentinel appears nowhere).
- (c) sample selector: 4xMS attachment written with sample
  shading (sample s holds pattern + s·32 in r); subpass 1
  subpassLoads sample 2 explicitly; B's r channel proves
  sample 2's plane was read.

## Post-gate defect: depth/stencil fetch conversion

The first declining differential (run on the build before
this fix) improved every total but showed 10 Pass→Crash
flips, all input-attachment cases on depth or stencil
attachments (image.depth_stencil_descriptor.depth_ia_* ×8,
fragment_operations.transient_attachment_bit ×2). Root
cause, reproduced in isolation and localized with an
instrumented build: the fetch service called
util_format_unpack_rgba on a depth/stencil format — the
format tables carry NO rgba unpack for zs formats (NULL
function pointer; the process died inside the call on a
Z16 attachment, 8×8). Fixed at the source in the service:
zs attachments take the format layer's own zs fetch
(unpack_z_float / unpack_s_8uint, replicated zzz1 / sss1,
mirroring lp_bld_format_soa.c). All 10 cases then Pass with
the fetch executing. Every gate below was re-run on the
fixed build; the pre-fix universe run was discarded as
gate evidence and re-run in full.

Two further anomalies from that pre-fix run, both resolved
as not this change (detail in RESUME.md): 15 Pass→Fail
flips in the multisample sample_id / sample_position /
verify_location family — the family's documented run-to-run
instability (verify_location is one half of the instability
pair already on record from the sparse/dynhandles items);
the cases Pass in the 405-set run and in isolated re-runs
(fixcheck + 3× stability runs, all identical Pass), and
that universe run executed under extreme box load (load
average ~54, 35 users). And 9 depth_stencil_separate_access
cases "grew" 0→1 decline in the chunk run while showing
decl 0 / translated 0 in four isolated runs — a chunk
attribution leak, not a decline of those cases. The fixed
build's own 405 chunk re-run flipped the two
general_layout.input_attachment cases Pass→Fail; isolated
they Pass 3/3 on the fixed build — the same instability
class.

## Gates (final build)

- 405-set differential vs the pre-change verdict: 405/405
  Pass on the sim arm (two chunk-run Fail flips of the
  general_layout pair, 3/3 Pass in isolation — see above),
  405/405 Pass on the ref arm, executed DIVERGED 0. Declines
  1,808 events → 11; translated shaders 3 → 1,800. 394 cases
  fully retired. The 11 residual cases carry exactly 1 event
  each, every one individually explained and probed
  first-hand: 8 × "tex size without a traced image handle
  slot" (multisample.min_sample_shading ×2,
  multisample_shader_builtin.sample_id ×2,
  sample_position.distribution ×4 — a nir txs on a classic
  sampler2DMS texture with a constant handle in a companion
  verification shader: the unseeded-size-handles family, NOT
  a subpass query; no subpass size/levels/samples query
  exists anywhere in the 405) and 3 × "store_output with
  non-constant offset" (write_sample_mask.1_samples ×3 — the
  gl_SampleMask output-store family). No subpass decline
  remains anywhere in the set.
- Regress 6,407: identical to the gates-dynhandles regress
  run — 0 diffs in verdicts, decline counts, decline kinds,
  translated flags.
- Declining differential vs the dynhandles verdict (16,002
  events / 14,347 cases), final build: events 16,002 →
  14,194 (−1,808, exactly the 405 set's pre-change event
  count); declining cases 14,347 → 13,938 (409 shed); cases
  grew: 0. Verdict flips: 50 — 49 Pass→Fail, all in the
  documented MS sample-location instability family
  (sample_id / sample_position / verify_location /
  write_sample_mask / min_sample_shading samples_8), and 1
  Pass→Crash (a texture.shadow cube_array case, the run's
  single no-verdict row: its chunk process died under load).
  Spot verification: 8 sampled flips including the crash
  case run isolated ×2 on the final build — 8/8 Pass both
  times; with the 405 re-run, the 26-case fixcheck and the
  24-case ×3 stability runs, every flip class is explained
  and none touches the fetch mechanism.
- Six demo gates byte-exact: triangle c04b34ff, texquad
  0904bd97, Mandelbulb 800×600 e05bda4d, SAXPY 9b86fc53,
  reduce 62778836, rtquery dd9cc4b6.
- Block chain run_m5.sh SOLO from cold (stale m4-runs /
  m5-runs moved aside): ALL M0–M5 GATE RUNS PASSED.
- LGPU_ACCT clean in every run above (unattributed 0/0).

## Judgment calls

1. **Fetch-entry publication reuses the storage form.** The
   subpass slot's entry is published exactly as a storage
   image's (descriptor + side arrays), flagged as a fetch
   entry in the ctx. The alternative — a parallel fetch-entry
   array — would duplicate the publication for no behavioral
   difference; the flag is what enforces the fetch discipline
   (only lp_lgpu_tex_fb_fetch reads a fetch entry; the
   translator emits no tex op against a subpass slot).
2. **No subpass size form.** bindless_image_size/levels/
   samples and tex size on subpass images keep their existing
   gates: the 405's reason census contains no such query (the
   only size declines in the set are the unseeded family's
   classic-texture txs), and GLSL exposes no size query on
   subpassInput. If a future population needs it, dquery
   against the fetch entry is the natural form.
3. **Out-of-extent reads return zero** rather than faulting:
   helper lanes at a stamp edge can carry positions outside
   the attachment, and the image path's own robustness rule
   is read-zero. A bad SELECTOR (not a fetch entry) does
   fault — that is a programming error, not a position.
4. **Spike arm is decode + illegal-instruction**, not a
   capture stub: rtwrite/zwrite capture because the harness
   models fragment OUTPUT as a log; a fetch's result feeds
   the shader, so a stub returning invented texels would
   silently corrupt any directed program that used it. The
   encoding is pinned and named in the disassembler; the
   trap states the missing RT state honestly.
5. **The 26-case mixed census vs the 11-case residual.** The
   pre-landing debug census attributed 26 mixed cases; the
   run_arm instrument of record attributes residual events to
   11 cases (its per-case accounting dedupes repeated
   pipeline-creation attempts the raw debug log prints). The
   two named families are the same in both counts, and each
   residual case's reason was probed first-hand.
6. **The load_output wider family is enumerated, not
   absorbed** (see Measurement): different intrinsic,
   different publication source. Its extension point is
   documented above so a later item starts from the design,
   not from scratch.
7. **Depth/stencil conversion.** The brief's "format
   conversion follows the attachment format through the same
   conversion the color path uses" holds literally for color
   attachments. A depth/stencil attachment has no color-path
   conversion — the format tables' rgba unpack is NULL for
   zs formats (the first universe run crashed 10 cases on
   exactly that) — so the fetch uses the format layer's own
   zs fetch (z/s unpack + replicate), which is the
   conversion the reference's image path applies to these
   formats. Found by the gate, fixed at the source, and the
   full gate suite re-run on the fixed build.

## Commits (local, no pushes)

- mesa-lgpu lgpu-sim: 58e0019
- lgpu master: this commit
- riscv-isa-sim lgpu-dev: 6812514
