# LGPU Fabric Communication Spec

All statements in this file are requirements.
This file defines two fabric mechanisms.
Stream tunnels carry block-to-block data.
The watch unit carries wakeups for waits on data in memory.
Section 4 gives the disposition of each channel.
A format, parameter, or name that this file defines is marked
*(spec-defined)*.

All other formats and names come from the pinned headers.
The bus API is Top Bus.
The pinned wire formats are in `lgpu_block.h`, `lgpu_m1.h`,
`lgpu_m2.h`, `lgpu_m3.h`, `lgpu_m4.h`, and `lgpu_m5.h`.

## 1. The principle and the two mechanisms

GPU RAM is used only for large data amounts.
GPU RAM is also used when producer and consumer speeds mismatch.
All other data streams block-to-block.

Two fabric mechanisms implement the principle.

| | Stream tunnels (§3) | Watch unit (§2) |
|---|---|---|
| Carries | Block-to-block request and response records | Wakeups only. The data stays in memory. |
| Data location | Fabric-owned FIFOs. The data never enters the GPU address space. | The ring or record stays in GPU or host memory. |
| Wait form | A blocked push or pop is the wait. | The return value of `lgpu_bus_watch_wait()` (§2.5). |
| Programmed by | Firmware, through tunnel bindings. | Firmware, through table entries. |
| Frozen | During a run. | During a run. |

The decision rule applies to each channel in §4.

- A channel streams when it is block-to-block.
  Its records are consumed in order on arrival.
  Neither side needs the data to persist.
  Neither side needs random access to the data.
  All graphics-pipeline request channels qualify.
  Both send-class channels, TEX and RT, qualify.
- Data stays in memory when it is large.
  Data stays in memory when it is randomly accessed.
  Texture images, acceleration structures, and vertex buffers
  are examples.
  Index buffers, the framebuffer, and descriptor tables are
  examples.
- Data stays in memory under a deliberate total decoupling.
  The bin arena is the example.
  The geometry phase completes before the tile phase starts.
- A queue stays a memory ring when an endpoint is not a block.
  The firmware cannot be a tunnel endpoint.
  Host SW cannot be a tunnel endpoint.
  Every firmware-posted queue stays a memory ring.
  Every host-posted queue stays a memory ring.
  The watch unit serves the waits on those rings (§2).
  Firmware writes reach the watch unit through the Spike snoop
  hook (§2.1).

  Host-posted waits rest on the backstop alone (§2.6).

## 2. The watch unit

### 2.1 Role and placement

The watch unit is a hardware block in the bus fabric.
It snoops every write transaction on the GPU-side bus.
The target space can be GPU space, the register page, or host
space.
Reads are never snooped.
The unit also receives each firmware write from the Spike
platform hook.
It compares the write address range against a table of watched
ranges.

A write that overlaps an active entry trips the entry.
The unit sets the pending bit of the owner block for that entry.
The unit increments the wake counter of the owner block.
A block learns of trips only from its wait call return value
(§2.5).
The unit makes no calls into blocks.

The snoop domain has two parts.
The first part is the set of GPU-side bus writes.
The target space of a bus write does not matter.
The second part is the firmware writes from the Spike hook.
A watch entry can name host space.
Only a GPU-side writer can trip such an entry.

In practice that writer is the DMA block.
DMA is the one block with bus transactions to host space.

Host-originated writes are outside the domain.
The watch unit resides on the GPU.
Host memory traffic stays on the host side.
The host forwards no snoop information to the GPU.
No host write is observable by the unit.
Host SW is the only producer class outside the domain.

A wait on a location that host SW writes can never trip.
Such a wait rests on the backstop alone (§2.6).
Sections 2.7 and 4 mark each such wait.

The firmware is inside the domain through Spike.
The RISC-V controller of the GPU has a memory port on the
fabric.
Its writes are snoopable like the writes of a block.
Those writes do not traverse the bus API of this model.
That fact is an artifact of the Spike platform seam.
It is not an architectural property.

The Spike LGPU platform therefore reports firmware writes.
It hooks the store path of the shared-memory device.
That path is the GPU-space window.
The window carries the communication writes of the firmware.
Firmware-local memory is not affected.
The platform also hooks the write path of the register-page
device.

That path carries the doorbell writes of the firmware.

On each hooked write, the platform evaluates the watch table.
The table lives in GPU space (§2.2).
Spike can therefore read the table.
On a trip, the platform sets the pending bit of the owner
block.
It increments the wake counter of the owner block.
Both values are in the register page.

The effect is the same as a fabric-tripped bus write.
A firmware write wakes its waiter as promptly as a block
write.
The backstop (§2.6) remains as the guarantee under both forms.
The backstop is not the primary coverage for firmware-posted
waits.

### 2.2 Watch table and entry format

The table is a fabric-owned region in GPU space.
GPU space lets the firmware program the table through its DRAM
window.
The placement is *(spec-defined)*.
`LGPU_GPU_OFF_WATCHTAB = 0x3FF2000` is the table offset.
The offset is in the free tail of the GPU map.
The highest assigned region of the map ends at `0x3FF2000`.

A future header change pins the placement.

The entry format is *(spec-defined)* and is 32 bytes.

```c
struct lgpu_watch_entry {
  uint32_t owner;    // enum lgpu_block_id (lgpu_block.h:73)
  uint32_t slot;     // owner's local slot number for this entry, from 0
  uint32_t space;    // bus space id: LGPU_BUS_HOST / LGPU_BUS_GPU / LGPU_BUS_REG
  uint32_t enable;   // 0 = inert (never trips, not counted against the pool)
  uint64_t base;     // first watched byte (offset in `space`)
  uint64_t size;     // watched length in bytes (a 4-byte head word, or a whole ring)
};  // 32 bytes
```

Per-block fabric state is not part of a table entry.
Each block has a **pending bitmask**.
Bit *i* is set when slot *i* of the block has tripped.
The bit stays set until a wait call returns it.
Each block has one **wake counter**.
Every trip of an entry of the block increments the counter.

The bitmask uses the local slot numbering of the owner.
The interest mask of the wait call uses the same numbering
(§2.5).
Neither mask uses table indices.

### 2.3 Allocation and programming protocol

- The firmware allocates every entry.
  Blocks never request entries.
  Blocks never release or reprogram entries.
  No dynamic requesting occurs while a shader run executes.
- The default assignment is static and is made at boot.
  The firmware writes the standing-wait entries before it
  releases a block.
  Section 2.7 lists the standing waits.
- The firmware can reallocate entries at run boundaries.
  The watchpoint count of SH varies per shader run.
  A run with no texture or trace work needs no response waits.
  The firmware can rewrite any entries between runs.
  It never rewrites entries during a run.
  The table is frozen while a run executes.
- Activation is atomic.
  The firmware writes entry descriptors with `enable = 0`.
  It sets `enable = 1` on the complete new set.
  It then rings the commit doorbell.
  The doorbell register is *(spec-defined)*.
  `LGPU_REG_WATCH_COMMIT = 0x110` is its register-page offset.
  The offset is the first free word after
  `LGPU_REG_FW_COMPLETED` in the `lgpu_block.h:40` map.

  The unit activates the new table at the commit.
  It never snoops against a half-written table.
- Capacity is one global pool of `LGPU_WATCH_TABLE_SIZE`
  entries.
  The parameter is *(spec-defined)* with default 32.
  A config register carries the maximum count for SH.
  The register is *(spec-defined)* as `LGPU_CFG_SH_WATCH_MAX`.
  The maximum is at least 1.
  A fixed-function block has a fixed count.

  The fixed count equals its §2.7 inventory count.
- Exhaustion degrades a wait to the backstop (§2.6).
  A requested assignment can exceed the pool.
  The firmware then grants the entries that remain.
  The ungranted waits use the backstop for that run.
  A launch never fails because of a watchpoint.

### 2.4 Trigger semantics

- **Address only.** The unit compares space and range.
  It never inspects data.
  A write of the same value trips like a write of a new value.
- **Any overlap trips.** A write range can intersect an enabled
  entry range in part.
  A partial overlap trips the entry.
- **Per transaction.** Evaluation is per bus transaction.
  A long transfer splits into bursts.
  `LGPU_BUS_MAX_BURST` has default 256 B in Top Bus.
  The transfer trips on its first overlapping burst.
  It does not wait for transfer completion.
- **Self-writes are masked.** A write by the owner block never
  trips its own entry.
  A consumer can therefore watch its whole input ring.
  Its own tail updates do not trip the entry.
- **Register writes are snooped like data writes.** The
  doorbell rendezvous (§4.2) depends on this rule.
- **Atomic writes are snooped like data writes.** The atomic
  transaction of the bus is `lgpu_bus_atomic`.
  It is a write transaction in the snoop domain.
  Its read-modify-write runs the same evaluation over its word.
  Section 5 states the atomic form.
- **Trips coalesce.** Repeated trips before a wait set one pending
  bit.
  No trip count is kept.
  No trip count is returned.

### 2.5 The wait interface

```c
/* (spec-defined; joins the bus API next to lgpu_bus_fence) */
uint32_t lgpu_bus_watch_wait(uint32_t interest_mask);
```

- `interest_mask` uses the local slot numbering of the caller.
  It names the entries that can wake the caller now.
- A pending interested bit returns at once.
  The call clears those bits and returns them.
  Events during block work are never slept through.
- With no pending interested bit, the call suspends the block.
  The suspension is on the wake counter of the block.
  The comparison value is the current counter value.
  A trip between the check and the suspension changes the
  counter.
  The call then returns instead of sleeping.
  Check-then-sleep is race-free by construction.
- The return value is the mask of all interested tripped
  entries.
  Trips coalesce under §2.4.
  Exactly the returned bits are cleared.
  The clear is implicit in the return.
  A trip during handling sets its bit again.
  The next wait then returns at once.
- A trip outside the interest mask sets its pending bit.
  It does not wake this call.
  The first later wait with that entry returns the bit.
- A return of **0** means the backstop expired (§2.6).
  No event occurred.
  The block re-checks its state through the bus.
  The block then waits again.

One suspension serves any number of watchpoints.
The block sleeps on its single wake counter.
The pending bitmask identifies the tripped entries.

### 2.6 The backstop contract

Correctness never depends on the watch unit.
Every wait carries a timed backstop.
The parameter is `LGPU_WATCH_BACKSTOP_US` *(spec-defined)*.
Its default is 1000 µs.
The default is 5 to 20 times the current poll cadences.
The current poll cadences are 50 to 200 µs.

`lgpu_bus_watch_wait()` returns 0 on backstop expiry.
The block re-reads its state through the bus.
The block then waits again.
A watch is a latency and power mechanism only.

- A tripped wait wakes when the producer write reaches the
  fabric.
- An untrippable wait wakes by the backstop alone.
  Its producer is host SW, outside the snoop domain (§2.1).
  The wake is at most one backstop interval late.
  Firmware-produced waits are not in this class.
  The Spike hook (§2.1) reports firmware writes.
  Those waits trip like block writes.
  The backstop remains under them.
- A channel can later convert to a tunnel (§3).
  Its wait then leaves the watch unit entirely.
  Until conversion, the wait is an ordinary watched wait.

### 2.7 Per-block wait inventory

This section lists every block wait in the current sources.
Each row names the producer and the coverage of the wait.
"Watched" means an entry can trip the wait.
"Backstop-only" means no entry can trip the wait.
The producer of a backstop-only wait is outside the snoop
domain (§2.1).
"Tunnel" means conversion retires the wait (§4).

Until conversion, a tunnel wait is a watched wait.

| Block | # | Wait (current site) | Producer | Coverage |
|---|---|---|---|---|
| GEOM | 2 | Q_GEOM ring head (`geom/lgpu_geom.c:315`) | Firmware | **Watched** through the Spike hook (§2.1). |
| | | SH doorbell-acknowledge word (`geom/lgpu_geom.c:112`) | SH | **Watched** (§4.2). |
| GEOM2 | 2 | Q2_GEOM ring head (`geom/lgpu_geom2.c:549`) | Firmware | **Watched** through the Spike hook (§2.1). |
| | | SH doorbell-acknowledge word (`geom/lgpu_geom2.c:381`) | SH | **Watched** (§4.2). |
| RAST | 1 | Q_RAST ring head (`rast/lgpu_rast.c:183`) | Firmware | **Watched** through the Spike hook (§2.1). |
| RAST2 | 2 | Q2_RAST ring head (`rast/lgpu_rast2.c:197`) | Firmware | **Watched** through the Spike hook (§2.1). |
| | | Q2_SH ring tail, backpressure (`rast/lgpu_rast2.c:134`) | SH | Tunnel. A blocking push replaces the wait. |
| BE | 1 | Q_BE ring head (`be/lgpu_be.c:208`) | SH (FRAG) and firmware (CLEAR) | Tunnel for FRAG. The ring residue is watched. The firmware CLEAR trips through the Spike hook (§2.1). See (§4.3). |
| BE2 | 1 | Q2_BE ring head (`be/lgpu_be2.c:251`) | SH (FRAG2) and firmware (CLEAR2 and FLUSH) | Tunnel for FRAG2. The ring residue is watched. The firmware posts trip through the Spike hook (§2.1). See (§4.3). |
| TEX | 1 | TEXREQ ring head, the service-loop no-progress wait (`tex/lgpu_tex.c:477`) | SH | Tunnel. A blocked pop replaces the wait. |
| RT | 1 | RTREQ ring head, the service-loop no-progress wait (`rt/lgpu_rt.c:216`) | SH | Tunnel. A blocked pop replaces the wait. |
| DMA | 1 | DMA job ring head (`dma/lgpu_dma.c:174`) | Host SW (SUBMISSION and MEM) | Backstop-only. |
| SH | 5 | Graphics input ring head, Q_SH and Q2_SH (`sh/lgpu_sh.c:1347`) | GEOM and GEOM2, RAST and RAST2 | Tunnel, through pop-any. |
| | | Compute input ring head, Q4_SH, in the same service loop | Firmware | **Watched** through the Spike hook (§2.1). |
| | | TEXRESP ring head, the warp-scheduler park wait (`sh/lgpu_sh.c:1048`) | TEX | Tunnel, through pop-any. |
| | | RTRESP ring head, in the same park wait | RT | Tunnel, through pop-any. |
| | | Q2_BE ring tail, backpressure (`sh/lgpu_sh.c:342`) | BE2 | Tunnel. A blocking push replaces the wait. |

SH is the only block with a varying count.
A graphics run uses waits 1, 3, 4, and 5.
A compute run adds wait 2.
A compute run can drop waits 3 and 4.
The firmware reallocates the SH assignment at run boundaries
(§2.3).
`LGPU_CFG_SH_WATCH_MAX` sizes the assignment.

All other block inventories are fixed.
The firmware is not a watch client.
Its waits use its HAL poll.
Those waits are the CT H2G head and the DMA watermark.
The `wg_done` wait also uses the HAL poll.
Those firmware waits do not change.

After tunnel conversion, the permanent entries are fixed.
Two entries watch the doorbell-acknowledge words.
Five entries watch firmware-posted ring heads.
Those heads are Q_GEOM, Q2_GEOM, Q_RAST, Q2_RAST, and Q4_SH.
The Spike hook trips all five (§2.1).
Two entries watch the BE and BE2 ring residues.

The remaining pool capacity is headroom.
Headroom serves memory-resident waits of future channels.
Headroom also serves watched waits before conversion.
The only backstop-only block wait is the DMA job-ring head.
Its producer is host SW (§2.1).

## 3. Stream tunnels

### 3.1 Channel types

A **channel type** is fixed by the architecture.
It is a typed connection with a fixed format.
It acts as a fixed-type function call.
A channel type is never generic.
No channel type carries more than one record format.
No binding changes the endpoints of a type.

No binding changes the format or scope of a type.

```c
/* (spec-defined) static channel-type descriptor, fabric-resident */
struct lgpu_stream_type {
  const char *name;
  uint32_t producer_type;   // enum lgpu_block_id of the producing block type
  uint32_t consumer_type;   // enum lgpu_block_id of the consuming block type
  uint32_t record_size;     // the pinned record struct's size
  uint32_t scope;           // LGPU_SCOPE_SLICE or LGPU_SCOPE_GPU
  uint32_t depth;           // FIFO depth, per-type fabric parameter (section 3.2)
};
```

### 3.2 Channel-type table for the whole design

Depths are *(spec-defined)* fabric parameters.
The table shows the default depth of each type.
`LGPU_TUN_<NAME>_DEPTH` overrides the depth of one type.
A record size is the pinned struct size from its header.

| # | Type name | Producer to consumer | Record format (size) | Scope | Depth (default) |
|---|---|---|---|---|---|
| 1 | `VS_DISPATCH1` | GEOM to SH | `lgpu_sh_req` (256 B, `lgpu_m1.h:196`) | slice | 16 |
| 2 | `FS_STAMP1` | RAST to SH | `lgpu_sh_req` (256 B, `lgpu_m1.h:196`) | slice | 16 |
| 3 | `FRAG1` | SH to BE | `lgpu_be_req` (384 B, `lgpu_m1.h:218`) | slice | 64 |
| 4 | `VS_DISPATCH2` | GEOM2 to SH | `lgpu_sh2_req` (320 B, `lgpu_m2.h:282`) | slice | 16 |
| 5 | `FS_STAMP2` | RAST2 to SH | `lgpu_sh2_req` (320 B, `lgpu_m2.h:282`) | slice | 16 |
| 6 | `FRAG2` | SH to BE2 | `lgpu_be2_req` (512 B, `lgpu_m2.h:314`) | slice | 64 |
| 7 | `TEX_REQ` | SH to TEX | `lgpu_tex_req` (1408 B, `lgpu_m2.h:337`) | slice | 16 |
| 8 | `TEX_RESP` | TEX to SH | `lgpu_tex_resp` (1024 B, `lgpu_m2.h:359`) | slice | 16 |
| 9 | `RT_REQ` | SH to RT | `lgpu_rt_req` (1088 B, `lgpu_m5.h:72`) | slice | 16 |
| 10 | `RT_RESP` | RT to SH | `lgpu_rt_resp` (1088 B, `lgpu_m5.h:101`) | slice | 16 |

- All ten types are slice-scope.
  Every block-to-block dataflow is intra-slice.
  A slice contains GEOM, RAST, SH, and BE.
  The cores of a slice contain TEX and RT.
  Cross-slice traffic goes through memory or the firmware.
  The memory path is L2 or the framebuffer.
  Cross-slice traffic never goes block-to-block.

  The GPU-scope class exists for completeness (§3.5).
  Its global pool also exists for completeness.
  No channel type in the current design uses either one.
- `VS_DISPATCH*` and `FS_STAMP*` are distinct types.
  The two types share one record format.
  A type is a producer type, consumer type, and format triple.
  Each graphics-generation ring carries two producer types
  into SH (§4.3).
- `FRAG*` depth 64 preserves the current pacing headroom.
  Producer flow control keeps at least 32 slots free.
  The current rings are 8192 entries deep.
  The flow-control sites are `rast/lgpu_rast2.c:128` and
  `sh/lgpu_sh.c:336`.
  A 64-deep FIFO with blocking push subsumes that check.
- `TEX_REQ` depth 16 matches the in-flight table depth of TEX.
  That depth is 16 in `lgpu_m3.h:77`.
  The tunnel holds every request that TEX can work on.
- A response record matches its request by `request_id`.
  The formats already carry that field.
  The field sites are `lgpu_m2.h:342` and `lgpu_m5.h:74`.
  Out-of-order completion is a consumer-block property.
  The tunnel form does not change that property.

### 3.3 Tunnels: binding and programming

A **tunnel** is one bound instance of a channel type.
It is a finite fabric resource.
Its FIFO has the depth of the type.
It binds to one producer instance of the type.
It binds to one consumer instance of the type.
The instance identity encoding is *(spec-defined)*.

The identity is a 32-bit word.
Bits [7:0] hold the block id from `enum lgpu_block_id`.
Bits [15:8] hold the slice.
Bits [23:16] hold the per-slice index.
The current single-slice model uses slice 0 and index 0.

The binding format is *(spec-defined)* and is 32 bytes.
Bindings sit in a fabric-owned table region in GPU space.
The placement is *(spec-defined)*.
`LGPU_GPU_OFF_TUNTAB = 0x3FF3000` is the table offset.
The table sits next to the watch table.

```c
struct lgpu_tunnel_binding {
  uint32_t type;       // channel-type id (index into the section 3.2 table)
  uint32_t producer;   // instance word of the producing block instance
  uint32_t consumer;   // instance word of the consuming block instance
  uint32_t enable;     // 0 = unbound
  uint32_t depth;      // instantiated depth (the type depth parameter)
  uint32_t reserved[3];
};  // 32 bytes
```

The programming protocol matches the watch unit protocol
(§2.3).

- The firmware binds all tunnels at boot.
  The firmware can rebind tunnels at run boundaries.
  Bindings are frozen while a run executes.
  No block binds a tunnel.
  No block unbinds or reroutes a tunnel.
- The firmware writes bindings with `enable = 0`.
  It completes the set.
  It then rings the tunnel commit doorbell.
  The doorbell register is *(spec-defined)*.
  `LGPU_REG_TUN_COMMIT = 0x114` is its offset.
  The fabric activates the new binding set at the commit.
  Activation is atomic.
- A slice-scope type binds only within one slice.
  The producer and consumer instances share the slice.
  A binding cannot express a cross-slice slice-scope tunnel
  that the fabric honors.
  Scope is a property of the type (§3.2).
  Scope is never a binding choice.
- Blocks receive their tunnel IDs as configuration.
  The path is the config-register path.
  That path also carries the SH watchpoint capacity.
  A block refers to a tunnel only by ID.

### 3.4 Push and pop interface

```c
/* (spec-defined; joins the bus API) */
void     lgpu_bus_stream_push(uint32_t tunnel, const void *rec);
uint32_t lgpu_bus_stream_pop_any(const uint32_t *tunnels, uint32_t n,
                                 void *rec_out);
void     lgpu_bus_stream_pop(uint32_t tunnel, void *rec_out);
```

- A push copies one whole record into the tunnel FIFO.
  The record has the pinned format of the tunnel type.
  Records are never split.
  Records are never merged or partially delivered.
- Push blocks while the FIFO is full.
  Pop blocks while the FIFO is empty.
  That blocking is the wait for a streamed channel.
  A streamed channel has no poll loop.
  No watchpoint is registered on a tunnel.
  The tail-watch pacing of §2.7 is this backpressure.
  The tunnel form makes the backpressure structural.
- `pop_any` serves a consumer with several inbound tunnels.
  It blocks until at least one tunnel is non-empty.
  It returns the tunnel ID and one record from that tunnel.
  Arbitration among ready tunnels is round-robin.
  Arbitration is inside the fabric call.
  It resumes after the last-served tunnel.
  Source identity is structural.

  The arrival tunnel is the source of the record.
  No record format gains a requester field.
- Order is FIFO per tunnel.
  No ordering is defined across tunnels.
  A consumer can merge several streams.
  SH merges VS, FS, and response traffic.
  Such a consumer tolerates any interleaving.
- A blocked push has no timeout in this file.
  A blocked pop has no timeout in this file.
  The current backpressure polls also wait indefinitely.
  The harness aborts a run with a faulted block as a whole.

### 3.5 Pools and scopes

- The slice-scope pool holds the tunnels of one slice.
  All slice-scope bindings of that slice draw from it.
- The GPU-scope pool is one global pool.
  It serves GPU-scope types.
  No current type uses it (§3.2).
- Pool sizes are fabric parameters *(spec-defined)*.
  `LGPU_TUN_SLICE_POOL` has default 16 per slice.
  The table in §3.2 needs 10 tunnels for one full slice.
  `LGPU_TUN_GPU_POOL` has default 8.
- Pool exhaustion is a configuration error.
  The error occurs at boot or at a run boundary.
  The firmware reports it at commit time.
  Exhaustion is never a mid-run event.
  A tunnel is the channel itself.
  A tunnel is not an optimization.
  No degraded mode exists for a missing tunnel.

## 4. Ring inventory and disposition mapping

This section lists every ring in the current design.
The census sources are `lgpu_block.h` and `lgpu_m1.h` to
`lgpu_m5.h`.
Sizes and depths are the pinned values.
Dispositions follow the rule of §1.
Dispositions use the mechanisms of §2 and §3.

| Ring | Location (space and offset) | Producer to consumer | Record (size and depth) | Disposition |
|---|---|---|---|---|
| CT H2G | GPU `0x1000000` (`lgpu_block.h:22`) | DMA block, by CT_POST job for host SW, to firmware | `lgpu_ct_msg` (128 B, depth 64) | **Stays a ring.** The consumer is the firmware. The firmware is not a watch client (§2.7). The DMA post is a bus write. No block wait needs a wakeup. |
| CT G2H | GPU `0x1010000` (`lgpu_block.h:23`) | Firmware to host SW | `lgpu_ct_msg` (128 B, depth 64) | **Stays a ring.** Both endpoints are outside the block fabric. The host wait belongs to host SW. |
| DMA job ring | HOST `0x0` (`lgpu_block.h:27`) | Host SW (SUBMISSION and MEM) to DMA | `lgpu_dma_job` (192 B, depth 64) | **Stays a ring.** The DMA head wait is **backstop-only**. Host producers are outside the snoop domain (§2.1). |
| Q_GEOM | GPU `0x1C00000` (`lgpu_m1.h:29`) | Firmware to GEOM | `lgpu_geom_req` (128 B, depth 16) | **Stays a ring.** The GEOM head wait is **watched**. The firmware producer trips through the Spike hook (§2.1). |
| Q_RAST | GPU `0x1C10000` (`lgpu_m1.h:30`) | Firmware to RAST | `lgpu_rast_req` (128 B, depth 256) | **Stays a ring.** The RAST head wait is **watched**. The firmware producer trips through the Spike hook (§2.1). The producer is the D2 pull queue of EXEC (§4.3). |
| Q_SH | GPU `0x1C20000` (`lgpu_m1.h:31`) | GEOM (VS) and RAST (FS) to SH | `lgpu_sh_req` (256 B, depth 8192) | **Becomes tunnels** `VS_DISPATCH1` and `FS_STAMP1`. The SH head wait becomes pop-any over both tunnels. |
| Q_BE | GPU `0x1E40000` (`lgpu_m1.h:32`) | SH (FRAG) and firmware (CLEAR) to BE | `lgpu_be_req` (384 B, depth 8192) | **Split** (§4.3). FRAG becomes tunnel `FRAG1`. The ring stays for firmware CLEAR posts. The BE wait on the ring is **watched** through the Spike hook (§2.1). |
| Q2_GEOM | GPU `0x2300000` (`lgpu_m2.h:24`) | Firmware to GEOM2 | `lgpu_geom2_req` (128 B, depth 16) | **Stays a ring.** The head wait is **watched**. The firmware producer trips through the Spike hook (§2.1). |
| Q2_RAST | GPU `0x2310000` (`lgpu_m2.h:25`) | Firmware to RAST2 | `lgpu_rast2_req` (128 B, depth 256) | **Stays a ring.** The head wait is **watched** through the Spike hook (§2.1). The `FS_STAMP2` blocking push retires the RAST2 Q2_SH tail wait. |
| Q2_SH | GPU `0x2320000` (`lgpu_m2.h:26`) | GEOM2 (VS) and RAST2 (FS) to SH | `lgpu_sh2_req` (320 B, depth 8192) | **Becomes tunnels** `VS_DISPATCH2` and `FS_STAMP2`. |
| Q2_BE | GPU `0x25C0000` (`lgpu_m2.h:27`) | SH (FRAG2) and firmware (CLEAR2 and FLUSH) to BE2 | `lgpu_be2_req` (512 B, depth 8192) | **Split** (§4.3). FRAG2 becomes tunnel `FRAG2`. The ring stays for CLEAR2 and FLUSH. The BE2 wait on the ring is **watched** through the Spike hook (§2.1). |
| Q2_TEXREQ | GPU `0x29C1000` (`lgpu_m2.h:33`) | SH to TEX | `lgpu_tex_req` (1408 B, depth 64) | **Becomes tunnel** `TEX_REQ`. The TEX head wait becomes a blocked pop. |
| Q2_TEXRESP | GPU `0x29D9000` (`lgpu_m2.h:34`) | TEX to SH | `lgpu_tex_resp` (1024 B, depth 64) | **Becomes tunnel** `TEX_RESP`. The SH park wait becomes a pop. |
| Q4_SH | GPU `0x3610000` (`lgpu_m4.h:62`) | Firmware to SH | `lgpu_sh4_req` (256 B, depth 1024) | **Stays a ring.** The SH head wait is **watched**. The firmware producer trips through the Spike hook (§2.1). |
| RTREQ | GPU `0x3F50000` (`lgpu_m5.h:26`) | SH to RT | `lgpu_rt_req` (1088 B, depth 64) | **Becomes tunnel** `RT_REQ`. |
| RTRESP | GPU `0x3F70000` (`lgpu_m5.h:27`) | RT to SH | `lgpu_rt_resp` (1088 B, depth 64) | **Becomes tunnel** `RT_RESP`. |

Two record channels are not rings.
Neither channel is a queue.
Neither channel takes a watchpoint or a tunnel.
The submission payload staging area is at GPU `0x1100000`.
Its record is `lgpu_submission` at 64 B (`lgpu_block.h:24`).
It is a single-record area.

The CT message that announces it references the area.
The completion records are at GPU `0x1110000`.
Each record is `lgpu_completion` at 64 B (`lgpu_block.h:25`).
The firmware writes the completion records.
Host SW reads the completion records.

The design has 16 rings.
Six rings become tunnels with 10 channel types.
Two rings split.
Block-produced traffic of a split ring streams.
Firmware-posted residue of a split ring stays in the ring.
Eight rings stay rings.

Every staying block wait is watched, with one exception.
Firmware-posted waits trip through the Spike hook (§2.1).
The register case of §4.2 is also watched.
The exception is the DMA job-ring head wait.
It is the only backstop-only block wait.
Its producer is host SW.

### 4.2 The doorbell rendezvous

The GEOM to SH dispatch rendezvous is not a ring.
GEOM posts a VS request.
GEOM writes the SH doorbell register with a sequence value.
The register is `LGPU_REG_BLOCK_DB + 8*LGPU_BLK_SH`.
The value is 7 in v1 (`geom/lgpu_geom.c:111`).
The value is the run sequence in v2 (`geom/lgpu_geom2.c:380`).

GEOM waits for SH to write the acknowledge half of the pair.
The acknowledge offset is `+4` from the doorbell register.
SH writes the same sequence value there.
The wait is a watchpoint on the register-page word.
The word is `LGPU_REG_BLOCK_DB + 8*LGPU_BLK_SH + 4`.
Its space is `LGPU_BUS_REG` and its size is 4.

The entry is a standing watch entry.
Its producer is a block and its target is a register.
Register writes are therefore snooped (§2.4).
The rendezvous protocol does not change.
Sequence namespaces do not change.
The bound is 60,000 tries.

Only the wait mechanism is the watch.

### 4.3 Dual-producer and split rings

- Q_RAST and Q2_RAST are firmware-posted rings.
  GEOM does not post to either ring.
  The D2 pull queue of EXEC reads bin arena tile entries.
  It posts one rast request per tile.
  The posting sites are `firmware/firmware.c:177` and
  `firmware/firmware.c:351`.
  No GEOM to RAST block channel exists in the code.
  Nothing on that path can stream.

  The rings stay.
  The Spike hook watches their head waits (§2.1).
- Q_SH and Q2_SH have two block producers.
  GEOM posts VS requests into Q_SH.
  RAST posts FS stamps into Q_SH.
  The format sites are `lgpu_m1.h:188` and `lgpu_m2.h:278`.
  A tunnel has exactly one producer instance.
  Conversion therefore uses two channel types.
  The two types share the record format (§3.2).

  The single SH head wait becomes one pop-any over both
  tunnels.
- Q_BE and Q2_BE have mixed producers.
  SH posts FRAG entries.
  The firmware posts CLEAR entries in v1.
  The firmware posts CLEAR2 and FLUSH entries in v2.
  The posting sites are `firmware/firmware.c:117`,
  `firmware/firmware.c:247`, and `firmware/firmware.c:382`.
  A tunnel binds block instances only.
  The disposition is therefore a split.

  SH traffic streams on `FRAG1` and `FRAG2`.
  The ring remains for firmware entries.
  The Spike hook watches the BE ring wait (§2.1).
  FLUSH is ordered after the FRAG records of its tile.
  One shared ring does not carry that order after the split.
  Section 5 states the posting discipline that carries it.

  The discipline also uses per-record completion in BE.

## 5. Implementation forms

The stream registry is in `blocks/common/lgpu_stream.h`.
It carries the channel types of §3.2 without change.
The ten types carry producer and consumer block types.
The pinned record structs give the record sizes.
All ten types have slice scope.
FRAG types have depth 64 and the other types have depth 16.

The header also carries the binding format of §3.3.
The header also carries the fabric backing layout.

The stream layer is in `blocks/common/lgpu_bus.h`.
It carries the `lgpu_bus_stream_*` API.
The blocking forms are `push`, `pop`, and `pop_any` (§3.4).
A blocking form retries after a bounded 100 µs sleep.
The retry is inside the call.
The API also has non-blocking try forms.

The try forms are `try_push`, `try_pop`, and `try_pop_any`.
SH interpreter callbacks cannot block.
A full `TEX_REQ` tunnel parks the warp instead.
A block there can deadlock against a TEX response push.
The SH scheduler multiplexes response collection with slice
execution.
The TEX, RT, and BE service loops poll several concerns in
one loop.

Those loops use the try forms.
Pop-any arbitration is round-robin in the fabric call.
The returned tunnel id is the source identity.
Stream transfers trace under the BUS flag.
Push and pop trace as separate kinds.

The binding table sits at the §3.3 placement.
`LGPU_GPU_OFF_TUNTAB = 0x3FF3000` is that placement.
`LGPU_REG_TUN_COMMIT = 0x114` is in `lgpu_block.h`.
Offset `0x110` is free for `LGPU_REG_WATCH_COMMIT`.
A comment in the header states that reservation.
Per-tunnel status mirrors at `LGPU_GPU_OFF_TUNSTAT`.

That offset is `0x3FF4000`.
Each tunnel has a 32 B status record.
The record holds cumulative `pushed` and `popped` counts.
The producer side of a stream call writes `pushed`.
The consumer side of a stream call writes `popped`.
The record also holds the bound type and depth.

Activation writes the type and depth.
The firmware reads tunnel occupancy through its DRAM window.
Occupancy is pushed minus popped.

The FIFO backing is fabric-private shared memory.
It is a file beside the GPU backing file.
Its name is the GPU backing path with a `.fab` suffix.
The bus stream layer creates the file on first use.
The layer maps the file on first use.
Tunnel data is not in the GPU address space.

Activation follows the table and commit protocol of §3.3.
A process re-resolves its view when `TUN_COMMIT` changes.
The first observer of a new generation claims activation.
A file lock serializes the claim.
A rebind over live state resets FIFO state as a whole.
Section 3.3 assumes a quiesced rebind.

EXEC programs the boot binding set at boot.
The set contains every channel type.
Each binding is producer instance 0 to consumer instance 0.
The table index equals the type id.
EXEC commits generation 1 before BOOT_ACK.
BOOT_ACK releases the block processes.

The boot function is `program_boot_tunnels` in
`firmware/firmware.c`.

Section 4 gives the tunnel conversion of each ring.
The GEOM to SH doorbell rendezvous does not change.
Its wait is the watch of §4.2.
Firmware-posted and host-posted rings stay memory rings.
Those rings are Q_GEOM, Q_RAST, Q2_GEOM, and Q2_RAST.
Q4_SH, CT, and DMA rings also stay memory rings.

SH response collection is one pop-any operation.
Its tunnels are `TEX_RESP` and `RT_RESP`.
Collection uses the try form inside the scheduler loop.
A converted ring region is unused backing.
Its pinned offset in its M-header does not change.
Directed checkers drive tunnels through the fabric backing.

The layout for that access is in `lgpu_stream.h`.
A directed checker plays the firmware configuration role in a
directed run.

FLUSH ordering uses the posting discipline of EXEC.
FRAG traffic uses the `FRAG2` tunnel.
FLUSH uses the Q2_BE residue ring.
In `exec2_drain_d2`, EXEC posts FLUSH after two conditions.
First, the SH REQ counter reaches the pushed totals.
The totals are the `VS_DISPATCH2` and `FS_STAMP2` totals.

EXEC reads those totals from TUNSTAT.
SH pushes a warp FRAG2 record before it counts the request.
Every fragment of the draw is then inside the tunnel.
Second, `FRAG2` occupancy is zero.
Occupancy is pushed minus popped.
BE2 has then taken every fragment.

BE2 polls the residue ring and the tunnel in one loop.
BE2 completes each popped fragment before it looks again.
A FLUSH after the second condition is observed only after the
last fragment completes.
The STAT_TILES wait covers the flushes after that point.

The watch entry format is in `blocks/common/lgpu_watch.h`.
The format is the 32 B format of §2.2.
A static assertion checks the size.
The header carries the table placement of §2.2.
The header carries the pool and backstop parameters.
The header carries the boot-assignment slot numbering.

The watch layer is in `blocks/common/lgpu_bus.h`.
Its snoop is in the write path.
The snoop evaluates each burst.
It covers both data spaces and the register page.
It masks writes by the entry owner.
Notify state is in the register page.

`LGPU_REG_WATCH_STAT = 0x120` is its offset.
Each block id has one pending and wake pair there.
`lgpu_bus_watch_wait` has the semantics of §2.5.
The pending and interest bits combine with implicit clear.
Suspension keys on the wake counter.
The process model retries after a bounded 50 µs sleep.

The contract is the return semantics, not the retry.
Expiry of `LGPU_WATCH_BACKSTOP_US` returns 0.
The backstop default is 1000 µs.
Mask 0 is the pure backstop form.
Activation uses the table and commit discipline of §3.3.
`LGPU_REG_WATCH_COMMIT = 0x110` is the commit register.

The watch unit keeps no fabric-private state.
A generation change only re-reads the table.
Activation never resets notify state.
`LGPU_CFG_SH_WATCH_MAX = 0x1A0` pins the SH bound.
The value equals 5, the §2.7 inventory size for SH.

EXEC programs the boot watch assignment of §2.7.
The assignment has 8 entries.
GEOM has 3 entries.
They watch the Q_GEOM head and the Q2_GEOM head.
They also watch the SH doorbell-acknowledge word.
RAST has 2 entries for the Q_RAST and Q2_RAST heads.

BE has 2 entries for the Q_BE and Q2_BE residue heads.
SH has 1 entry for the Q4_SH head.
EXEC commits generation 1 before BOOT_ACK.
The boot function is `program_boot_watches`.
At each compute dispatch, EXEC re-states the SH entry.
EXEC then recommits the table.

That re-statement is the run-boundary mechanism of §2.3.
Its function is `realloc_sh_watches`.
DMA holds no entry.
Its producer is host SW and its wait is backstop-only.

Section 2.7 gives the coverage of each block wait.
The converted waits are `lgpu_bus_watch_wait` calls.
GEOM and GEOM2 wait on input heads and doorbell acknowledge.
The rendezvous protocol and 60,000-try bound do not change.
RAST and RAST2 wait on input heads.
BE and BE2 wait on residue-ring heads.

SH waits on its compute-input head.
The DMA job-ring wait is the backstop form.
The SH Q2_BE backpressure wait needs no entry.
That wait is the blocking push of the `FRAG2` tunnel.
Converted blocks do not call `usleep` in their own source.
SH scheduler cadence sleeps remain direct sleeps.

TEX and RT service-loop cadence sleeps remain direct sleeps.
Those cadence sleeps are tunnel waits with no watch entries.

The Spike platform evaluates the same table on firmware
writes.
`shared_mem_t::store` is the GPU-window evaluator.
`shared_page_device_t::store` is the register-page evaluator.
The two paths share one evaluator.
A trip sets the pending bit in the register-page backing.
A trip increments the wake counter in the same backing.

The MMU of Spike caches a direct host pointer per page.
That TLB fast path bypasses the device store.
A page with an enabled GPU-space entry declines the fast
path.
`shared_mem_t::contents()` returns nullptr for such a page.
A nullptr guard in `sim_t::addr_to_mem` marks the page MMIO.
Every firmware access to a watched page traverses the device.

The boot assignment fixes the watched set.
Ring pages receive their first touch after that programming.
A cached page disposition therefore cannot go stale.

`lgpu_bus_atomic` is part of the bus API in Top Bus.
It performs one indivisible read-modify-write.
The bus itself performs the operation.
ISA section 5.5 places global AMOs at the L2 atomic units.
The atomic form covers GPU space only.
Its write snoops like a write burst (§2.4).

The SH interpreter issues each AMO as one request.
The request goes to the memory side.
SH does not split an AMO into a bus read and a bus write.
The directed test is `blocks/checker/bus_atomic_test.c`.

## 6. References

- Top Bus defines the bus API.
  The watch wait and stream calls join that API.
  Section 2.4 uses its burst semantics.
- Block Function Lists gives the function list of each block.
  The watch unit has an entry in that list.
- The pinned formats are in `blocks/common/lgpu_block.h`.
  The other pinned formats are in `lgpu_m1.h` to `lgpu_m5.h`.
  Sizes and depths are cited at each use in this file.
