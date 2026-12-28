# LGPU Interface Formats — consolidated documentation

Status: written at M6 (phase closure), consolidating the formats
pinned at M0–M5. Governing document:
`docs/plans/LGPU_Block_Validation_Plan.md` §5 (the contract surface).

**The headers are normative; this document is the map to them.**
Every format below lives in `blocks/common/lgpu_block.h` (M0),
`lgpu_m1.h`, `lgpu_m2.h`, `lgpu_m3.h`, `lgpu_m4.h`, `lgpu_m5.h` —
fixed-width, little-endian, naturally aligned C structs, shared
verbatim between host-native code, GPU block processes, and the
RISC-V firmware. No format in those headers changed at M6; this
document records what was pinned, the conventions that grew
around the pinned bytes, and the limitations found. Formats the
HW doc fixes (§6.1–§6.6) were consumed as-is and are listed in
§14 with their owners.

## 1. Conventions

**Spaces and offsets.** Two memory spaces: host space (16 MiB)
and GPU space (64 MiB), one backing store each. A GPU-space
"address" in any block-visible structure is a **GPU-space
offset**; each process translates offsets into its own mapping
(the firmware sees offset `o` at DRAM base `0x80000000` + `o`).
Host processes never map GPU space; GPU blocks never map host
space; the Copy Engine maps both (G1).

**Offset form of block-visible values (F-M5-WINDOW, M5).**
Memory values written by host SW into block-visible structures
are GPU **offsets, not SH pointers** — a host process cannot
mint addresses in another process's mapping. Two consumers
forced the rule: LBVH kernel push arguments (buffer_reference
addresses are offsets) and the FS's cbuf1 descriptor-set
buffer, whose SSBO record the shader uses directly as its load
base. SH therefore runs every warp (CS and graphics) under the
interpreter's **offset window**: guest addresses below 64 MiB
translate into GPU space; pointer-form launch state that SH
itself publishes passes through. Pointers exist only inside
one process; everything that crosses a block boundary is an
offset. The one field that looks absolute, the BVH instance
node's `bvh_ptr`, carries a GPU-space offset in block form
(§12).

**Rings.** Every work queue has the CT shape of M0: a 64 B
header (magic, version, entry count/size, volatile head/tail)
followed by fixed-size entries; single producer per ring; wake
by the consumer's doorbell register; completion by status
registers or the stats/tileinfo regions. **Sizing rule
(F-RING, M2):** a ring's region must hold the 64 B header
**plus** n_entries × entry_size — the original Q2_BE/Q2_TEXREQ
adjacency violated it and the 8,192nd BE entry overwrote the
TEXREQ header. Producers throttle on the deep rings (Q2_SH,
Q2_BE): wait while head − tail ≥ n_entries − 32.

**Structs are exactly entry-sized.** Ring entry structs carry
`_Static_assert`s on their sizes (a stride mismatch corrupts
every entry after the first — M1 bring-up).

**Statistics.** A per-block stats region (`lgpu_stats`, 16
u64 counters per block id) carries the traffic evidence every
gate audits; counter meanings are per block and documented in
the headers (M1 §stats, M3 §stats, M5 §stats).

**Reserved-field conventions.** Three pinned structs grew by
convention inside their reserved words, never by layout
change; all three are part of the formats as built:

- the submission record's reserved[0..3] (§4);
- the draw state's reserved[0..2] + chained extension records
  (§8);
- the CS descriptor's reserved0/reserved[0..2] push extension
  (§11, F-M5-PUSH).

## 2. Register file (M0, `lgpu_block.h`)

One 4 KiB page, internal to the controller, MMIO to the host,
format version `0x00010000`. Pending/mask/status semantics
(G4): producers set `IRQ_PENDING` bits (EXEC, DMA, H2G); the
firmware owns `IRQ_MASK` and maintains `IRQ_STATUS = PENDING &
MASK` — interrupt aggregation lives in the firmware; there is
no aggregator block. Contents: `MAGIC`/`VERSION`; boot
(`BOOT_GO` host→fw releases the platform boot hold,
`BOOT_ACK` fw→host); CT doorbells + status (H2G, G2H); DMA
doorbell + `DMA_STATUS` (jobs completed — the watermark count
of §11) + `DMA_SEQ_ACK`; per-block {doorbell, status} u32
pairs for 16 block ids at `LGPU_REG_BLOCK_DB`; firmware
heartbeat, state, and consumed/completed counters. The
firmware waits only through its HAL (poll this phase); the
host waits via OS events on page flags.

## 3. CT mailbox (M0, `lgpu_block.h`)

CT-style circular-buffer pair in GPU DRAM (G2, GuC CT shape):
H2G ring at GPU offset `0x1000000`, G2H at `0x1010000`. Header
(`lgpu_ct_header`, 64 B: magic `CTLG`, version, 64 entries,
head/tail) + messages (`lgpu_ct_msg`, 128 B: type, seq,
payload GPU offset + length, flags, completion-record offset,
submitter token, status). Message types: SUBMIT, BOOT_CONFIG,
COMPLETION (G2H only), FENCE.

**Enqueue realization (M0).** On GuC the CT buffer is
host-mapped; here the host may not map GPU space, so posting
is itself a Copy Engine job: CT_POST copies the payload to GPU
staging and writes the message into the H2G ring (the Copy
Engine is the ring head's single producer); CT_ACK advances
the G2H tail. All crossed bytes remain inside logged DMA jobs.

**Doorbell-change semantics (F-M5-DOORBELL, M5).** EXEC's HAL
wakes on doorbell **change**; a submission posted with a
constant doorbell/seq value is never consumed. SUBMISSION
therefore carries the per-submission token in both the CT
message seq and the H2G doorbell value. The M0–M4
single-submission flow masked this; multi-submission flows
(the M5 build sequence) require it.

## 4. Submission payload + completion record (M0, `lgpu_block.h`)

`lgpu_submission` (64 B, magic `SUBM`): opcode, draw count,
token, reserved[10]. Opcodes: NULL (M0), DRAW (M1), DRAW2
(M2), DISPATCH (M4). Reserved-word conventions, all part of
the format as built: **reserved[0..2]** carry the command
stream's GPU offset (lo/hi) and length (M1); **reserved[3]**
carries the **DMA watermark** for DISPATCH submissions (M4,
§11); for DISPATCH, `n_draws` carries the expected executed
item count (draws + dispatches), verified by the firmware.

`lgpu_completion` (64 B, magic `DONE`): status, executed item
count, echoed token, seq. Completion is signalled **in
memory**; the G2H doorbell only wakes the consumer (G2).

## 5. DMA job descriptor + completion + audit (M0; full form M4, `lgpu_block.h`, `lgpu_m4.h`)

Job ring of 64 in host space. `lgpu_dma_job`: op, seq,
src/dst space + offset, length, requester (SUBMISSION / MEM /
HARNESS), volatile status, fill byte, and a 128 B payload area
(the CT message for CT ops). Job set: COPY (1), FILL (2),
CT_POST (3), CT_ACK (4) at M0; **COPY_PITCH (5)** completes
the set at M4 (buffer↔image with pitch/layout conversion).

**Extended parameter block convention (M4).** COPY_PITCH's
parameters {row_bytes, rows, src_pitch, dst_pitch}
(`lgpu_dma_pitch`, 16 B) ride in the job's ct_msg payload
area, reinterpreted for non-CT ops; `job.len` = rows ×
row_bytes so audit accounting stays exact. The descriptor
does not grow — the same discipline as M3's tex.store
marshaling inside the pinned tex request (§10). (Directed
evidence: pitched host→GPU→host round trips byte-exact, gaps
untouched.)

**Completion** is the job's status field + the `DMA_STATUS` /
`DMA_SEQ_ACK` registers. **Every job is appended to an audit
log** (op, spaces, offsets, length, requester, result) — the
phase's migration evidence: at every gate, requesters ⊆
{SUBMISSION, MEM} and every cross-space byte is inside a
logged job.

## 6. Shader bundles (M1; trailer M2; CS forms M4/M5)

The only shader form in the pipeline (plan §4): COMP emits the
bundle in host space, MEM places it in GPU space, every
consumer reads it from GPU DRAM. No block ever sees a
host-space shader or an in-process JIT product.

- **Graphics bundle** (`lgpu_bundle_hdr`, 64 B, magic `BNDL`):
  VS/FS word offsets + counts (the translator's verbatim
  .text), interp channel count, VS in/out slot counts.
  M2 trailer convention: header reserved[0] = number of tex
  slot records, reserved[1] = their byte offset (after the FS
  words). Slot records (`lgpu_tex_slot_rec`, 16 B): kind 1 =
  image, 2 = sampler (M2), **3 = acceleration structure**
  (M5); cbuf/offset name the translator's source binding,
  which FE/MEM turn into draw-state publications.
- **CS bundle** (`lgpu_bundle4_hdr`, 64 B, magic `BND4`): CS
  word offset + count; one kernel per slot of the bundle4
  region (32 KiB slots, M4) or bundle5 region (128 KiB slots,
  M5 — morton_sort's ~68 KiB word stream does not fit a
  bundle4 slot). The launch shape lives in the CS descriptor
  (§11), not the bundle — the same split as graphics (bundle =
  words; draw/desc state = launch state).
- **Sizing (M3):** the fractal bundle is ~79 KiB (FS 19,594
  words), over the v2 64 KiB bundle regions; BUNDLE3 is a
  dedicated 1 MiB region in each space. Sizing is region
  configuration, not format.

## 7. Command-packet stream (M1; v2 M2; DISPATCH M4)

REC records the stream in host space with a fixup table; MEM
resolves fixups into the GPU-resident stream the firmware
decodes (the HW §6.1 role). Packet: `lgpu_packet` (32 B:
opcode, arg0, three u64 fields a/b/c). Fixup entry (16 B):
packet index, field (a/b/c), object id — objects: BUNDLE,
VBUF (M1); IBUF, DRAWSTATE (field ← DSTATE base + a×128)
(M2); CSDESC (field ← CS_DESC + idx×512) (M4).

- v1 set: END, SET_BUNDLE, SET_VBUF, SET_VIEWPORT, CLEAR,
  DRAW.
- v2 additions: SET_IBUF, SET_DRAWSTATE, SET_PASS (bit0:
  depth attached), DRAW_INDEXED, DRAW, **SET_ELEMS** — a
  format completion documented in `lgpu_m2.h`: no pinned
  packet could convey the vertex element list `lgpu_geom2_req`
  requires, so packet 11 carries the four packed element
  records + count.
- M4 addition: DISPATCH (a = GPU offset of the `lgpu_cs_desc`),
  legal anywhere in a stream, interleaved with draw packets
  at packet boundaries (D3).

## 8. Dispatch tokens, draw state, fragment records (M1; v2 M2; extensions M3/M5)

**Work rings** (GPU space; §1 ring shape): Q_GEOM / Q_RAST /
Q_SH / Q_BE (M1) and the v2 set Q2_GEOM (16×128 B), Q2_RAST
(256×128 B), Q2_SH (8192×320 B), Q2_BE (8192×512 B), plus
Q4_SH for CS workgroups (§11) and the TEX/RT rings (§10/§12).

- **GEOM request** (`lgpu_geom_req` 128 B; `lgpu_geom2_req`
  128 B): bundle/vbuf(/ibuf) offsets, vertex counts/strides,
  element list (v2), viewport scale/translate, arena + draw
  state offsets.
- **RAST request** (`lgpu_rast_req` / `lgpu_rast2_req`,
  128 B): tile id + coords, setup-record offset (the D2 pull
  queue's per-tile token; the queue itself is the arena tile
  list, §9).
- **SH request** (`lgpu_sh_req` 256 B; `lgpu_sh2_req` 320 B):
  stage (VS/FS), bundle offset, VS record arrays, or one FS
  4×4 stamp: lane-order coverage mask, interp coefficient
  triples (v2: 4 channels), w triple, position z/w triples
  (param qword 68 source, E-S5-1), facing, draw-state offset,
  flags (SH2_DEPTH).
- **BE request** (`lgpu_be_req` 384 B; `lgpu_be2_req` 512 B):
  CLEAR / FRAG (v1); CLEAR2 / FRAG2 / **FLUSH** (v2). FRAG
  carries per-lane rtwrite f32 bits (+ per-lane depth at v2).
  FLUSH is a format completion documented in `lgpu_m2.h`: D2
  interleaves prims, so only the firmware knows a tile's last
  fragment; the token rides Q2_BE ordered after that tile's
  FRAGs.

**Draw state** (`lgpu_draw_state`, 128 B, per draw, in GPU
space; written by MEM, read by firmware/GEOM/RAST/SH): image
+ sampler table offsets and byte sizes, up to 8 published
handles (param qword 4+slot values), scissor, depth mode word
(`LGPU_DEPTH_MODE` pack; the func field carries the pipe func
**+ 1** — the Vulkan-style encoding where 0 means "no func" —
decoded by `LGPU_DEPTH_FUNC`; F-DEPTH-FUNC, M2). Reserved
conventions: reserved[0..1] = the bundle GPU offset (MEM
publishes it so RAST can fill SH fragment records — the rast2
request carries no bundle field); reserved[2] = extension
flags. **Extension records stack in milestone order** after
the 128 B record: the M3 const ext (`lgpu_draw_state3_ext`,
32 B; flag `LGPU_M3_DS_CONST`; the constants offset SH
publishes at FS param qword 36) first, then the M5 RT ext
(`lgpu_draw_state5_ext`, 104 B; flag `LGPU_M5_DS_RT`; TLAS
offset + AS slot ordinal, FS SSBO offsets by binding —
published at param qwords 52..67 — and the cbuf1
descriptor-set buffer offset, published at qword 37).

## 9. Bin arena + setup records + tile info (M1; arena2 M2)

The arena is the medium between GEOM's BIN write side and
RAST's read side (HW §3.1/§3.2 split).

- **Setup record** (`lgpu_setup_rec` 256 B; `lgpu_setup_rec2`
  320 B): three fixed-point half-edge planes (`lgpu_plane`,
  24 B: int64 c, dcdx, dcdy, eo), 8 channels of interp
  coefficients (a0/dadx/dady), bbox, front-facing flag, tile
  count; v2 adds scissor, draw-state offset, depth mode. The
  coefficients are anchored at the primitive's original v0
  (F-CLIP-COEF) and the orientation normalization of F2 is
  part of the record's contract.
- **Tile entries** (`lgpu_tile_entry`, 16 B: tx, ty, covered-
  stamp cost) — the firmware's D2 pull queue sorts these
  cost-descending, tile-id tiebreak. Arena2 form: per-prim
  slots of 16 KiB under an `lgpu_arena2_hdr` prim count.
- **Tile info** (`lgpu_tileinfo`, 64 B per tile): state
  (EMPTY/OPEN/DONE), stamp count (published by RAST before
  emission), fragments seen (BE) — the firmware's drain
  counters.

## 10. Descriptor tables + tex request/response (M2; async discipline M3)

**Descriptor tables** (ISA section 5.3. GPU space, built by MEM,
consumed by TEX/SH from DRAM): image descriptor
(`lgpu_img_desc`, 32 B, one entry per mip level: level texel
base offset, row/img strides, dims, raw pipe format/target
bytes); sampler descriptor (`lgpu_samp_desc`, 16 B: raw pipe
wrap/filter bytes — E-S3-1 enum pin — lod bias, lod clamps).
Table bases + byte sizes are launch state (draw state →
SH → FS param qwords 0–3); handles are per-slot table offsets
published at qword 4+slot. **Handle rule:** a handle must be
aligned to its descriptor size and lie fully inside the
table's byte size; violations fault the warp.

**Tex request** (`lgpu_tex_req`, 1408 B, ring Q2_TEXREQ):
funct3 (sample/lod/bias/gather/fetch/load/store/size), aux,
**request_id** (the async correlation key, carried from the
format's first pinning — M3 changed behavior, not format),
table offsets + sizes, active/dead lane masks, per-lane image
+ sampler handles, per-lane coordinates for the full 2×2 quad
(derivatives and rho are computed sampler-side), per-lane
lod/level operands. **Response** (`lgpu_tex_resp`, 1024 B):
request_id, status (OK/FAULT), per-lane RGBA as raw f32 bit
patterns, per-lane u64 size results, and — for stex-group
requests (the sparse group tag 0x05, pinned 2026-12-07) — the
per-lane residency codes in the `residency[32]` field claimed
from the record's reserved words (the record stays 1024 B;
the block TEX has no sparse path and leaves the field 0).

**Async contract (M3, part of the format's contract per plan
§5):** per-warp outstanding queue bounded at depth 8 (≥ the
ruled floor of 4); responses may complete out of order and
are installed by request_id; stores drain at bar.wg / scoped
fences / syncwarp / endpgm; the memory-model clause is in the
ISA spec §7 (M6).

**Load/store marshaling convention (M3, in `lgpu_m3.h`):**
tex.load/store data rides the pinned request's existing
payload slots — LOAD: coords[0..1] = x/y bit patterns,
coords[2..3] = z/w; STORE: coords[0..1] = x/y, coords[2] =
data.r, coords[3] = data.g, lod slot = data.b, level slot =
data.a bits. The struct did not change.

## 11. CS dispatch formats (M4; push extension M5)

- **CS descriptor** (`lgpu_cs_desc`, 512 B, GPU DRAM, built by
  MEM, fetched **in place** by EXEC and SH — G2's in-place
  fetch of control structures, exercised deliberately): bundle
  offset, grid, workgroup size, SLM bytes, up to 8 SSBO
  bindings {GPU offset, num_elements}, push constants **in
  place** (SH points CS param qword 32 at the record's own
  push bytes; nothing copies them). 16 records at a 512 B
  stride.
- **Push-extension convention (F-M5-PUSH, M5).**
  `lgpu_cs_desc.push` is 16 B; the LBVH build kernels take
  40–72 B argument blocks. Convention: when
  `desc.reserved0` has `LGPU_M5_DESC_PUSH_EXT` set, the push
  bytes live in GPU space at the u64 offset in
  `desc.reserved[0..1]`, with the byte length in
  `desc.reserved[2]` (≤ 256); SH publishes a pointer to those
  bytes at param qword 32 exactly as for the inline form. The
  pinned struct is unchanged; this convention is part of the
  CS descriptor format as built.
- **Workgroup token** (`lgpu_sh4_req`, 256 B, ring Q4_SH):
  one workgroup per request {desc offset, wgid, linear id} —
  the bar.wg scope and the D3 batch unit. EXEC issues batches
  of 256.
- **CS status** (`lgpu_cs_stat`, 64 B): SH's counters
  (wg_done — EXEC's drain counter — warps, bar.wg generation
  releases, slices) + the firmware's watermark evidence
  (watermark, DMA status at consume, at first dispatch, wait
  polls).
- **DMA watermark (F-M4-2).** MEM computes the watermark as
  (DMA status after its synchronous staging placements) + 1
  (the submission's own CT_POST) + (bulk migration jobs it
  posts after the submission) and publishes it in the
  submission's reserved[3]; EXEC waits at the first DISPATCH
  until `LGPU_REG_DMA_STATUS` reaches it. This is how "Copy
  Engine jobs ordered by the firmware" is realized without
  the firmware posting jobs (it has no host-space access) or
  the host timing them (racy by construction).
- **SLM + descriptor heap:** SLM is a per-workgroup GPU-space
  region reached through the ISA aperture
  `0xFFFE_0000_0000 + [0, slmsize)`; the descriptor heap SH
  builds per workgroup ({u64 base, u64 num_elements} per
  binding, the lp_jit_buffer shape) is launch state in GPU
  space, not a copied structure.

**Limitation — dispatch_unaligned (F-M5-UNALIGNED, M5).**
lvp's `dispatch_unaligned` remainder-workgroup form (a final
workgroup with a partial lane count and a grid base) has **no
representation** in `lgpu_cs_desc`: the record has no
grid-base field. MEM5 handles counts below the subgroup size
8 exactly (every dispatch in the rtquery scene) and **fails
loudly above** — it does not approximate. A grid-base
convention or a desc extension is an open decision carried
out of the phase (M6 report, open items).

## 12. RT request/response + the AS layout (M5)

**RT rings** (GPU space; modeled on the TEX rings — single
producer SH, single consumer RT, doorbell via the register
file): RTREQ (64 × `lgpu_rt_req` 1088 B), RTRESP (64 ×
`lgpu_rt_resp` 1088 B). A request carries the TLAS GPU offset,
the query flags word (SPIR-V RayFlags values — corrected to
the SPIR-V masks everywhere after F-M5-FLAGS), the 8-bit cull
mask, the active lane mask, and per-lane rays
(`lgpu_rt_lane_ray`, 32 B: origin, direction, tmin, tmax;
inactive lanes carry tmax < tmin and are answered as misses
without traversal). A response carries a status (OK /
CANDIDATE / BAD_TLAS) and per-lane committed hit records
(`lgpu_rt_hit`, 32 B: hit word — type in bits [1:0],
front-face at bit 8 — t, barycentrics, primitive id,
geometry id, instance custom index, instance node offset
within the TLAS). CANDIDATE (an AABB or non-opaque candidate
was reached) is outside the pinned opaque subset; SH treats
it as a fault. The ISA side is `trace.query` (custom-1
funct7 0x7F; errata E-M5-1/2/3): the response's hit record is
exactly the 8-word summary the ISA pins for f[B..B+7] on
completion.

**Async contract:** the G7 discipline mirrored — per-warp
outstanding queue depth 8, scoreboard park on consumption
only, responses installed by request_id, RT in-flight cap 16
with out-of-order completion.

**AS layout** (the frozen Lavapipe BVH, HW §6.6; verified
against the fork sources at M5): header 40 B (`bounds,
compacted/serialization sizes, instance count, leaf offset`),
box node 56 B, triangle node 48 B, AABB node 32 B, instance
node 120 B. Node references are 32-bit (byte offset | type
tag) within their AS buffer; the root ref is header_size |
internal. The instance node's `bvh_ptr` is the one absolute
field: in block form it carries a **GPU-space offset** (§1).
AS residence: three 64 KiB slots in GPU space (BLAS0, BLAS1,
TLAS) + a 128 KiB build-scratch region (the Vulkan runtime's
IR BVH layout). Build/encode interleave (F-M5-INTERLEAVE):
the TLAS leaf kernel reads the referenced BLASs' **encoded**
headers, so the flow is build→encode per AS (four submissions
at M5) — a sequencing fact about the format's consumers,
recorded here because it constrains any future producer.

## 13. Host-space records (FE/COMP/MEM staging)

Host-space-only records (never block-visible across the
HW/SW boundary in GPU form): the scene records (scene /
scene2 / scene3 / scene4 / scene5 — FE's workload captures,
including M5's `lgpu_build5` AS build descriptions), the
packet area + fixup tables (§7), and the allocation tables
(§8's producers). Their layouts are in the milestone headers
alongside the GPU formats; the boundary rule is that a
host-space record crosses only as a Copy Engine payload or
not at all.

## 14. Formats owned by the HW doc (consumed as-is)

| Format | Owner | Phase use |
|---|---|---|
| Command packets | HW §6.1 | the role §7's stream fills; the pinned packet set is the block form |
| Descriptor entries | HW §6.2 | realized as section 10 tables (ISA section 5.3) |
| Setup records + bin entries | HW §6.3 | realized as §9's arena formats |
| Page tables | HW §6.4 | **not produced in this phase** (MMU unmodelled, G2); MEM's function is derived/unexercised (function lists, MEM (9)) |
| Image memory layout | HW §6.5 | texture/framebuffer regions follow it in shape (tightly packed rows at M2) |
| BVH nodes | HW §6.6 | §12's layout, frozen from lvp and verified at M5 |
| Descriptor tables + param block | ISA section 9 | param word map: 0–3 tables, 4+slot handles, 36 FS const base, 52..67 FS SSBO bases, 68+ position coefficients |
| Shader bundle | SW doc §3 | §6's forms |

## 15. Limitations and open format items (carried out of the phase)

1. **F-M5-UNALIGNED** (§11): no grid-base in `lgpu_cs_desc`;
   counts < 8 exact, louder failure above. Decision owed: a
   grid-base convention or a desc extension.
2. **Opaque-subset boundary** (§12): non-constant/non-Opaque
   ray flags decline in COMP; AABB/non-opaque candidates
   return CANDIDATE and fault at SH. Candidate flows would be
   a translator + RT-format milestone, not a patch.
3. **F5** (not a format, but the bundle's production path):
   COMP's translator capture seam — see the function lists.
4. **v1 GEOM coefficient deviation** (F-CLIP-COEF): the v1
   setup record's coefficients carry the M1 orientation swap;
   v2 records are the correct form. The v1 path is gated only
   on its own (rounding-insensitive) workload.
