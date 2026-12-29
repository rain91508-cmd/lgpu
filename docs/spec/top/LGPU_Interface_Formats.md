# LGPU Interface Formats

All statements in this file are requirements. The headers are normative.
This file is the map to the headers. Each format below lives in a common
header. Headers are `blocks/common/lgpu_block.h`, `lgpu_m1.h`, and
`lgpu_m2.h`.

They also include `lgpu_m3.h`, `lgpu_m4.h`, and `lgpu_m5.h`.

Formats are fixed-width C structs. Byte order is little-endian.
Alignment is natural. Host-native code shares them verbatim. GPU block
processes share them verbatim.

RISC-V firmware shares them verbatim. This file records the pinned
bytes. It records conventions in reserved words. It records limitations.

Top HW sections 6.1 to 6.6 fix some formats. This file consumes those
formats as they stand. Section 14 lists them with owners.

## 1. Conventions

**Spaces and offsets.** Two memory spaces exist. Host space is 16 MiB.
GPU space is 64 MiB. Each space has one backing store. A GPU-space
address in a block-visible structure is an offset.

Each process translates offsets into its own mapping. Firmware sees
offset o at DRAM base `0x80000000` plus o. Host processes never map GPU
space. GPU blocks never map host space. The Copy Engine maps both
spaces.

**Offset form of block-visible values.** Host SW writes memory values
into block-visible structures. Those values are GPU offsets, not SH
pointers. A host process cannot mint addresses in another process
mapping. Two consumers force the rule. LBVH kernel push arguments are
one consumer.

Their buffer_reference addresses are offsets. The FS cbuf1
descriptor-set buffer is the other consumer. Its SSBO record is the
shader load base.

SH runs every warp under the offset window of the interpreter. Warps are
CS and graphics warps. Guest addresses below 64 MiB translate into GPU
space. Pointer-form launch state from SH passes through. Pointers exist
only inside one process.

Every value across a block boundary is an offset. One field looks
absolute. It is the `bvh_ptr` field of the BVH instance node. In block
form, it carries a GPU-space offset. Section 12 gives the layout.

**Rings.** Every work queue has the CT shape. A 64 B header comes first.
It holds magic and version. It holds entry count and entry size. It
holds volatile head and tail.

Fixed-size entries follow the header. Each ring has a single producer.
The consumer doorbell register wakes the consumer. Completion uses
status registers. It can use stats and tileinfo regions.

**Ring sizing rule.** A ring region holds the 64 B header. It also holds
n_entries times entry_size. Producers throttle on deep rings. Deep rings
are Q2_SH and Q2_BE. They wait while head minus tail is at least
n_entries minus 32.

**Structs are exactly entry-sized.** Ring entry structs carry
`_Static_assert` checks on size. A stride mismatch corrupts every later
entry.

**Statistics.** A per-block stats region carries traffic evidence. The
struct is `lgpu_stats`. It has 16 u64 counters for each block id.
Counter meanings are per block. Headers document the meanings.

**Reserved-field conventions.** Three pinned structs use reserved words
by convention. Layout does not change. All three conventions are part of
the formats.

- The submission record uses reserved[0..3]. Section 4 gives it.
- The draw state uses reserved[0..2]. Chained extension records follow
  it. Section 8 gives both.
- The CS descriptor uses a push extension. Fields are reserved0 and
  reserved[0..2]. Section 11 gives the convention.

## 2. Register file (`lgpu_block.h`)

The register file is one 4 KiB page. It is internal to the controller.
It is MMIO to the host. Format version is `0x00010000`.

Producers set `IRQ_PENDING` bits. Producers are EXEC, DMA, and H2G.
Firmware owns `IRQ_MASK`. It maintains the status relation `IRQ_STATUS = PENDING & MASK`. Interrupt aggregation lives in firmware.

No aggregator block exists.

Contents include `MAGIC` and `VERSION`. Boot uses `BOOT_GO` and
`BOOT_ACK`. `BOOT_GO` from host to firmware releases the boot hold.
`BOOT_ACK` goes from firmware to host. CT doorbells and status cover H2G
and G2H.

DMA has a doorbell and `DMA_STATUS`. `DMA_STATUS` is the watermark count
of §11. DMA also has `DMA_SEQ_ACK`.

Per-block pairs stand at `LGPU_REG_BLOCK_DB`. Each pair is doorbell and
status u32 values. Pairs cover 16 block ids. Contents also include
firmware heartbeat and state. They include consumed and completed
counters.

Firmware waits only through its HAL. The wait form is poll. The host
waits through OS events on page flags.

## 3. CT mailbox (`lgpu_block.h`)

The mailbox is a CT-style circular-buffer pair in GPU DRAM. The shape is
the GuC CT shape. The H2G ring is at GPU offset `0x1000000`. The G2H
ring is at `0x1010000`.

The header is `lgpu_ct_header`, 64 B. It holds magic `CTLG` and version.
It holds 64 entries and head and tail. Messages are `lgpu_ct_msg`, 128
B. A message holds type and seq.

It holds payload GPU offset and length. It holds flags. It holds a
completion-record offset and a submitter token. It holds status. Message
types are SUBMIT, BOOT_CONFIG, COMPLETION, and FENCE.

COMPLETION is G2H only.

**Enqueue form.** The host cannot map GPU space. A post is therefore a
Copy Engine job. CT_POST copies the payload to GPU staging. It writes
the message into the H2G ring. The Copy Engine is the single producer of
the ring head.

CT_ACK advances the G2H tail. All crossed bytes stay inside logged DMA
jobs.

**Doorbell-change semantics.** The EXEC HAL wakes on doorbell change. A
constant doorbell and seq value never wakes it. Such a submission is
never consumed. SUBMISSION therefore carries the per-submission token in
two places. Places are CT message seq and H2G doorbell value.

Multi-submission flows require the token in both places.

## 4. Submission payload and completion record (`lgpu_block.h`)

`lgpu_submission` is 64 B with magic `SUBM`. It holds opcode, draw
count, and token. It holds reserved[10]. Opcodes are NULL, DRAW, DRAW2,
and DISPATCH.

Reserved-word conventions are part of the format. Words reserved[0..2]
carry the command stream GPU offset and length. Offset form is lo and hi
words. Word reserved[3] carries the DMA watermark for DISPATCH
submissions. Section 11 gives the watermark.

For DISPATCH, `n_draws` carries the expected executed item count. Items
are draws plus dispatches. Firmware verifies the count.

`lgpu_completion` is 64 B with magic `DONE`. It holds status and
executed item count. It holds echoed token and seq. Completion signals
in memory. The G2H doorbell only wakes the consumer.

## 5. DMA job descriptor, completion, and audit

Headers are `lgpu_block.h` and `lgpu_m4.h`. The job ring has 64 jobs in
host space. `lgpu_dma_job` holds op and seq. It holds src and dst space
and offset. It holds length and requester.

Requesters are SUBMISSION, MEM, and HARNESS. It holds volatile status
and a fill byte. It holds a 128 B payload area. The area holds the CT
message for CT ops.

Job ops are COPY (1), FILL (2), CT_POST (3), and CT_ACK (4). COPY_PITCH
(5) completes the set. It is buffer to image with pitch and layout
conversion.

**Extended parameter block convention.** COPY_PITCH parameters are
row_bytes, rows, src_pitch, and dst_pitch. The struct is
`lgpu_dma_pitch`, 16 B. Parameters ride in the ct_msg payload area of
the job. Non-CT ops reinterpret that area. The length field `job.len` is
rows times row_bytes.

Audit accounting stays exact. The descriptor does not grow.

Completion is the status field of the job. Registers `DMA_STATUS` and
`DMA_SEQ_ACK` complete the form. Every job appends to an audit log. Log
fields are op, spaces, offsets, length, requester, and result.
Requesters are SUBMISSION and MEM at each gate.

Every cross-space byte stands inside a logged job.

## 6. Shader bundles

COMP emits the bundle in host space. MEM places it in GPU space. Every
consumer reads it from GPU DRAM. No block sees a host-space shader. No
block sees an in-process JIT product.

- **Graphics bundle:** The header is `lgpu_bundle_hdr`, 64 B, magic
  `BNDL`. It holds VS and FS word offsets and counts. Words are the
  translator verbatim .text. It holds interp channel count. It holds VS
  in and out slot counts.

  Header reserved[0] is the tex slot record count. Header reserved[1] is
  their byte offset after FS words. Slot records are
  `lgpu_tex_slot_rec`, 16 B. Kind 1 is image. Kind 2 is sampler.

  Kind 3 is acceleration structure. Fields cbuf and offset name the
  translator source binding. FE and MEM turn them into draw-state
  publications.
- **CS bundle:** The header is `lgpu_bundle4_hdr`, 64 B, magic `BND4`.
  It holds CS word offset and count. One kernel stands in each bundle4
  region slot. Slots are 32 KiB. One kernel stands in each bundle5
  region slot.

  Slots are 128 KiB. The morton_sort word stream is about 68 KiB. It
  does not fit a bundle4 slot. Launch shape lives in the CS descriptor
  of §11. It does not live in the bundle.

  Graphics uses the same split. A bundle holds words. Draw and
  descriptor state hold launch state.
- **Sizing:** The fractal bundle is about 79 KiB. Its FS has 19,594
  words. It exceeds the 64 KiB bundle regions. BUNDLE3 is a dedicated 1
  MiB region in each space. Sizing is region configuration, not format.

## 7. Command-packet stream

REC records the stream in host space. A fixup table stands with it. MEM
resolves fixups into the GPU-resident stream. Firmware decodes that
stream. The stream fills the Top HW section 6.1 role.

A packet is `lgpu_packet`, 32 B. It holds opcode and arg0. It holds
three u64 fields a, b, and c. A fixup entry is 16 B. It holds packet
index and field a, b, or c.

It holds object id. Objects are BUNDLE and VBUF. They are IBUF and
DRAWSTATE. The DRAWSTATE field is DSTATE base plus a×128. They are
CSDESC.

The CSDESC field is CS_DESC plus idx×512.

- The base packet set is END, SET_BUNDLE, and SET_VBUF. It is
  SET_VIEWPORT, CLEAR, and DRAW.
- Added packets are SET_IBUF and SET_DRAWSTATE. They are SET_PASS,
  DRAW_INDEXED, and DRAW. SET_PASS bit0 means depth attached. SET_ELEMS
  completes the format. Its definition stands in `lgpu_m2.h`.

  No other packet conveys the vertex element list. `lgpu_geom2_req`
  requires that list. Packet 11 therefore carries four packed element
  records and a count.
- DISPATCH is a packet. Its a field is the GPU offset of `lgpu_cs_desc`.
  It is legal anywhere in a stream. It interleaves with draw packets at
  packet boundaries.

## 8. Dispatch tokens, draw state, and fragment records

Work rings stand in GPU space. They have the §1 ring shape. Rings are
Q_GEOM, Q_RAST, Q_SH, and Q_BE. The second set is Q2_GEOM at 16×128 B
and Q2_RAST at 256×128 B. It is Q2_SH at 8192×320 B and Q2_BE at
8192×512 B.

Q4_SH serves CS workgroups under §11. TEX and RT rings stand in §10 and
§12.

- **GEOM request:** Structs are `lgpu_geom_req` and `lgpu_geom2_req`,
  each 128 B. A request holds bundle and vbuf offsets. It can hold an
  ibuf offset. It holds vertex counts and strides. The second form holds
  an element list.

  It holds viewport scale and translate. It holds arena and draw state
  offsets.
- **RAST request:** Structs are `lgpu_rast_req` and `lgpu_rast2_req`,
  each 128 B. A request holds tile id and coordinates. It holds a
  setup-record offset. It is the per-tile token of the pull queue. The
  queue itself is the arena tile list of §9.
- **SH request:** Structs are `lgpu_sh_req` at 256 B and `lgpu_sh2_req`
  at 320 B. A request holds stage VS or FS. It holds a bundle offset. It
  holds VS record arrays. Or it holds one FS 4×4 stamp.

  Stamp data is a lane-order coverage mask. It is interp coefficient
  triples. The second form has 4 channels. It is a w triple. It is
  position z and w triples.

  Param qword 68 is their source. It holds facing and a draw-state
  offset. It is flags, with SH2_DEPTH.
- **BE request:** Structs are `lgpu_be_req` at 384 B and `lgpu_be2_req`
  at 512 B. Ops are CLEAR and FRAG. The second form adds CLEAR2, FRAG2,
  and FLUSH. FRAG carries per-lane rtwrite f32 bits. The second form
  adds per-lane depth.

  FLUSH completes the format. Its definition stands in `lgpu_m2.h`. Only
  firmware knows the last fragment of a tile. Primitives interleave in
  the pull queue. The FLUSH token rides Q2_BE.

  It stands after FRAG records of that tile.

**Draw state.** `lgpu_draw_state` is 128 B for each draw. It stands in
GPU space. MEM writes it. Firmware, GEOM, RAST, and SH read it. It holds
image and sampler table offsets and byte sizes.

It holds up to 8 published handles. Handle values stand at param qword
4+slot. It holds scissor and a depth mode word. The pack form is
`LGPU_DEPTH_MODE`. The func field carries the pipe func plus 1.

Value 0 means no func in that encoding. `LGPU_DEPTH_FUNC` decodes it.

Reserved words reserved[0..1] hold the bundle GPU offset. MEM publishes
it for RAST. RAST fills SH fragment records from it. The rast2 request
has no bundle field. Word reserved[2] holds extension flags.

Extension records stack after the 128 B record. Stack order is fixed.
The const extension is first. It is `lgpu_draw_state3_ext`, 32 B, flag
`LGPU_M3_DS_CONST`. It holds the constants offset.

SH publishes it at FS param qword 36. The RT extension is second. It is
`lgpu_draw_state5_ext`, 104 B, flag `LGPU_M5_DS_RT`. It holds TLAS
offset and AS slot ordinal. It holds FS SSBO offsets for each binding.

They publish at param qwords 52..67. It holds the cbuf1 descriptor-set
buffer offset. It publishes at qword 37.

## 9. Bin arena, setup records, and tile info

The arena is the medium between BIN and RAST. BIN is the write side in
GEOM. RAST is the read side. Top HW sections 3.1 and 3.2 give the split.

- **Setup record:** Structs are `lgpu_setup_rec` at 256 B and
  `lgpu_setup_rec2` at 320 B. A record holds three fixed-point half-edge
  planes. A plane is `lgpu_plane`, 24 B. Fields are int64 c, dcdx, dcdy,
  and eo. It holds 8 channels of interp coefficients.

  Coefficients are a0, dadx, and dady. It holds bbox and a front-facing
  flag. It holds tile count. The second form adds scissor and draw-state
  offset. It adds depth mode.

  Coefficients anchor at original v0 of the primitive. Orientation
  normalization is part of the record contract.
- **Tile entries:** `lgpu_tile_entry` is 16 B. Fields are tx, ty, and
  covered-stamp cost. The firmware pull queue sorts entries by cost
  descending. Tile id breaks ties. The arena2 form has per-prim slots of
  16 KiB.

  An `lgpu_arena2_hdr` prim count stands over them.
- **Tile info:** `lgpu_tileinfo` is 64 B for each tile. State is EMPTY,
  OPEN, or DONE. Stamp count stands in the record. RAST publishes it
  before emission. Fragments seen by BE stand in the record.

  The fields are firmware drain counters.

## 10. Descriptor tables and tex request/response

Descriptor tables follow ISA section 5.3. They stand in GPU space. MEM
builds them. TEX and SH consume them from DRAM. An image descriptor is
`lgpu_img_desc`, 32 B.

There is one entry for each mip level. It holds level texel base offset.
It holds row and image strides and dims. It holds raw pipe format and
target bytes. A sampler descriptor is `lgpu_samp_desc`, 16 B.

It holds raw pipe wrap and filter bytes. It holds lod bias and lod
clamps.

Table bases and byte sizes are launch state. Path is draw state, then
SH, then FS param qwords 0 to 3. Handles are per-slot table offsets.
They publish at qword 4+slot. A handle aligns to its descriptor size.

It lies fully inside the table byte size. Hardware checks
this one time, at handle resolution. Violations fault the
warp.

That check covers the handle only. It does not cover data
access through the descriptor. Hardware does no per-access
bounds checking on descriptor data. Top HW section 6.2
gives that rule.

**Tex request.** `lgpu_tex_req` is 1408 B on ring Q2_TEXREQ. It holds
funct3 and aux. Funct3 forms are sample, lod, bias, gather, fetch, load,
store, and size. It holds request_id. That field is the async
correlation key.

It holds table offsets and sizes. It holds active and dead lane masks.
It holds per-lane image and sampler handles. It holds per-lane
coordinates for the full 2×2 quad. Derivatives and rho compute at the
sampler.

It holds per-lane lod and level operands.

**Tex response.** `lgpu_tex_resp` is 1024 B. It holds request_id and
status OK or FAULT. It holds per-lane RGBA as raw f32 bit patterns. It
holds per-lane u64 size results. Stex-group requests use the sparse
group tag 0x05.

Their per-lane residency codes stand in the `residency[32]` field.
Reserved words of the record supply that field. The record stays 1024 B.
Block TEX has no sparse path. It leaves the field 0.

**Async contract.** The per-warp outstanding queue has depth 8. The
floor is 4. Responses can complete out of order. Request_id installs
each response. Stores drain at bar.wg.

They drain at scoped fences, syncwarp, and endpgm. ISA section 7 gives
the memory-model clause.

**Load/store marshaling convention.** The convention stands in
`lgpu_m3.h`. Tex load and store data ride payload slots of the request.
For LOAD, coords[0..1] hold x and y bit patterns. Coords[2..3] hold z
and w. For STORE, coords[0..1] hold x and y.

Coords[2] holds data.r. Coords[3] holds data.g. The lod slot holds
data.b. The level slot holds data.a bits. The struct does not change.

## 11. CS dispatch formats

- **CS descriptor:** `lgpu_cs_desc` is 512 B in GPU DRAM. MEM builds it.
  EXEC and SH fetch it in place. It holds bundle offset, grid, and
  workgroup size. It holds SLM bytes.

  It holds up to 8 SSBO bindings. A binding is GPU offset and
  num_elements. Push constants stand in place. SH points CS param qword
  32 at the push bytes of the record. Nothing copies them.

  Sixteen records stand at a 512 B stride.
- **Push-extension convention:** `lgpu_cs_desc.push` is 16 B. LBVH build
  kernels take 40 to 72 B argument blocks. A set `LGPU_M5_DESC_PUSH_EXT`
  bit in `desc.reserved0` selects the extension. Push bytes then live in
  GPU space. Their u64 offset stands in `desc.reserved[0..1]`.

  Byte length stands in `desc.reserved[2]`. Length is at most 256. SH
  publishes a pointer to those bytes at param qword 32. Publication
  matches the inline form. The pinned struct does not change.

  The convention is part of the CS descriptor format.
- **Workgroup token:** `lgpu_sh4_req` is 256 B on ring Q4_SH. One
  workgroup stands in each request. Fields are desc offset, wgid, and
  linear id. The token is the bar.wg scope unit. It is the batch unit.

  EXEC issues batches of 256.
- **CS status:** `lgpu_cs_stat` is 64 B. It holds SH counters. Counters
  are wg_done, warps, and bar.wg generation releases. They include
  slices. Wg_done is the EXEC drain counter.

  It holds firmware watermark evidence. Evidence is watermark and DMA
  status at consume. It is DMA status at first dispatch. It is wait
  polls.
- **DMA watermark:** MEM computes the watermark in three parts. Part one
  is DMA status after synchronous staging placements. Part two is 1 for
  the CT_POST of the submission. Part three is bulk migration jobs after
  the submission. MEM publishes the sum in reserved[3] of the
  submission.

  EXEC waits at the first DISPATCH. It waits until `LGPU_REG_DMA_STATUS`
  reaches the watermark. Firmware posts no jobs. It has no host-space
  access. Host timing of jobs is racy by construction.

  The watermark gives firmware order over Copy Engine jobs.
- **SLM and descriptor heap:** SLM is a per-workgroup GPU-space region.
  Access uses the ISA aperture. The aperture form is `0xFFFE_0000_0000 + [0, slmsize)`. SH builds a descriptor heap for each workgroup. Each
  binding entry is u64 base and u64 num_elements.

  The shape is the lp_jit_buffer shape. The heap is launch state in GPU
  space. It is not a copied structure.

**Limitation: dispatch_unaligned.** The lvp `dispatch_unaligned` form
has no representation here. That form is a final workgroup with partial
lane count and grid base. `lgpu_cs_desc` has no grid-base field. MEM
handles counts below subgroup size 8 exactly. Every dispatch in the
rtquery scene is such a count.

Above that size, MEM fails loudly. It does not approximate. No grid-base
convention exists. No descriptor extension for it exists.

## 12. RT request/response and the AS layout

RT rings stand in GPU space. They follow the TEX ring form. SH is the
single producer. RT is the single consumer. The register file carries
the doorbell.

RTREQ has 64 records of `lgpu_rt_req`, 1088 B each. RTRESP has 64
records of `lgpu_rt_resp`, 1088 B each.

A request holds the TLAS GPU offset. It holds the query flags word. Flag
values are SPIR-V RayFlags values. It holds the 8-bit cull mask and
active lane mask. It holds per-lane rays.

A ray is `lgpu_rt_lane_ray`, 32 B. Fields are origin, direction, tmin,
and tmax. Inactive lanes carry tmax below tmin. They answer as misses
without traversal.

A response holds status OK, CANDIDATE, or BAD_TLAS. It holds per-lane
committed hit records. A hit is `lgpu_rt_hit`, 32 B. The hit word holds
type in bits [1:0]. It holds front-face at bit 8.

Fields include t and barycentrics. They include primitive id and
geometry id. They include instance custom index. They include instance
node offset inside the TLAS.

CANDIDATE means an AABB candidate. It can mean a non-opaque candidate.
It is outside the pinned opaque subset. SH treats it as a fault. The ISA
form is `trace.query`.

Its encoding is custom-1 funct7 0x7F. The hit record is the 8-word
summary of the ISA. Completion places it at f[B..B+7].

**Async contract.** The per-warp outstanding queue has depth 8.
Scoreboard park happens on consumption only. Request_id installs
responses. The RT in-flight cap is 16. Completion can be out of order.

**AS layout.** The layout is the frozen Lavapipe BVH. Top HW section 6.6
gives the node format. The header is 40 B. Fields are bounds and
compacted and serialization sizes. They are instance count and leaf
offset.

A box node is 56 B. A triangle node is 48 B. An AABB node is 32 B. An
instance node is 120 B. Node references are 32-bit values inside the AS
buffer.

A reference is byte offset with type tag. The root reference is
header_size with internal tag.

The `bvh_ptr` field of the instance node looks absolute. In block form,
it carries a GPU-space offset. Section 1 gives the offset rule. AS
residence is three 64 KiB slots in GPU space. Slots are BLAS0, BLAS1,
and TLAS.

A 128 KiB build-scratch region stands with them. That layout is the
Vulkan runtime IR BVH layout.

Build and encode interleave per AS. The TLAS leaf kernel reads encoded
headers of referenced BLASs. Flow is therefore build, then encode, for
each AS. The flow constrains every future producer.

## 13. Host-space records

Host-space records never cross the HW/SW boundary in GPU form. They are
scene records. Names are scene, scene2, scene3, scene4, and scene5. They
are FE workload captures. They include `lgpu_build5` AS build
descriptions.

Host records also include the packet area and fixup tables of §7. They
include allocation tables for producers of §8. Layouts stand in the
milestone headers beside GPU formats.

The boundary rule is exact. A host-space record crosses only as a Copy
Engine payload. Otherwise it does not cross.

## 14. Formats owned by Top HW

| Format | Owner | Use in this set |
|---|---|---|
| Command packets | Top HW section 6.1 | Stream of §7 fills this role. The packet set here is the block form. |
| Descriptor entries | Top HW section 6.2 | Section 10 tables realize them. ISA section 5.3 also applies. |
| Setup records and bin entries | Top HW section 6.3 | Arena formats of §9 realize them. |
| Page tables | Top HW section 6.4 | No producer exists in this set. The MMU has no model. MEM function is derived and unexercised. |
| Image memory layout | Top HW section 6.5 | Texture and framebuffer regions follow its shape. Rows are tightly packed. |
| BVH nodes | Top HW section 6.6 | Layout of §12 applies. The form is frozen from lvp. |
| Descriptor tables and param block | ISA section 9 | Param words 0 to 3 hold tables. Word 4+slot holds handles. Word 36 holds FS const base. Words 52..67 hold FS SSBO bases. Words 68 and up hold position coefficients. |
| Shader bundle | Top SW section 3 | Forms of §6 apply. |

## 15. Limitations and open format items

1. **No grid base:** `lgpu_cs_desc` has no grid-base field. Section 11
   gives the limitation. Counts below 8 are exact. Counts above fail
   loudly. No grid-base convention exists.

   No descriptor extension exists.
2. **Opaque-subset boundary:** Section 12 gives the boundary. COMP
   declines non-constant ray flags. It declines non-Opaque ray flags.
   AABB candidates return CANDIDATE. Non-opaque candidates return
   CANDIDATE.

   Both fault at SH. Candidate flows need translator and RT format work.
3. **Bundle production path:** The COMP translator capture seam is the
   production path. It is not a format. The function lists give the
   seam.
4. **First-form GEOM coefficient deviation:** Setup record coefficients
   of the first form carry an orientation swap. Second-form records are
   the correct form. The first-form path gates only on its own workload.
   That workload is rounding-insensitive.
