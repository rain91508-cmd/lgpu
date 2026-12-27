# LGPU Fabric Communication Spec

**Status: §3 (stream tunnels) IMPLEMENTED — stage 1 landed
2026-12-04; §2 (the watch unit) remains TARGET DESIGN.**
The tunnel mechanism, the channel-type table, and the §4
dispositions describe the current tree; §5 states the exact
implementation state, including the two stage-1 additions the
implementation needed (the TUNSTAT status mirror, §5, and the
non-blocking try-form stream calls). §2 is still a
ruled-but-unimplemented design: every wait §2 marks as watched
is today still a poll loop (`usleep` + re-read). This spec
defines the two fabric mechanisms — **stream tunnels** for
block-to-block data and the **watch unit** for the
memory-resident waits that remain — and maps every channel in
the design onto its disposition (§4). Where this spec defines
new formats, parameters, or names, they are marked
*(spec-defined)*; everything else cites the pinned headers or
block sources it is grounded in.

Governing context: the bus API is `docs/spec/top/LGPU_Bus_Interface.md`
(`blocks/common/lgpu_bus.h`); the external-call classification of
the blocks is `docs/records/LGPU_HW_Block_Interface_Audit.md`. The pinned
wire formats referenced throughout are `blocks/common/lgpu_block.h`
(M0), `lgpu_m1.h` (M1), `lgpu_m2.h` (M2), `lgpu_m3.h` (M3),
`lgpu_m4.h` (M4), `lgpu_m5.h` (M5).

## 1. The principle and the two mechanisms

**Principle (user ruling, 2026-12-04):** GPU RAM is used only when
the data amount is large, or when producer and consumer processing
speeds mismatch. Everything else streams block-to-block.

Two fabric mechanisms implement the principle:

| | Stream tunnels (§3) | Watch unit (§2) |
|---|---|---|
| Carries | Block-to-block request/response records | Nothing — it carries *wakeups* for data that stays in memory |
| Data location | Fabric-owned FIFOs; never enters the GPU address space | The ring/record stays in GPU or host memory, as today |
| Wait form | Blocked push (full) / pop (empty) *is* the wait | `lgpu_bus_watch_wait()` return value (§2.5) |
| Programmed by | Firmware (tunnel bindings) | Firmware (table entries) |
| Frozen | During a run | During a run |

Decision rule, applied per channel in §4:

- **Stream it** if the channel is block-to-block, its records are
  consumed on arrival in order, and neither side needs the data to
  persist or be randomly accessed. All graphics-pipeline request
  channels and both send-class channels (TEX, RT) qualify.
- **Keep it in memory** if the data is large or randomly accessed
  (texture images, the BVH, vertex/index buffers, the framebuffer,
  descriptor tables), if it is a deliberate total decoupling (the
  bin arena: the geometry phase completes before the tile phase
  starts), or if an endpoint is not a block process — the firmware
  and host SW cannot be tunnel endpoints, so every firmware- or
  host-posted queue stays a memory ring, and the waits on those
  rings are served by the watch unit (§2) — firmware writes reach
  it through the Spike snoop hook (§2.1); host-posted waits rest
  on the backstop alone (§2.6).

## 2. The watch unit

### 2.1 Role and placement

The watch unit is a new hardware block resident in the bus fabric.
It snoops **every write transaction issued on the GPU-side bus**
— targeting GPU space, the register page, or host space; reads
are never snooped — **plus every firmware write reported to it
by the Spike platform hook (§2.1)**, and
compares the write's address range against a table of watched
ranges. A write that overlaps an active entry *trips* it: the unit
sets the owner block's pending bit for that entry and bumps the
owner's wake counter. A block learns of trips only as the return
value of its wait call (§2.5); the unit makes no calls into blocks.

The snoop domain is the set of GPU-side bus writes, whatever
space they target, plus the firmware writes reported by the
Spike hook below. In particular, a watch entry naming
host space can only ever be tripped by a GPU-side writer — in
practice the DMA block, the one block whose bus transactions
target host space. Host-originated writes are outside the domain
by construction: the watch unit resides on the GPU, host memory
traffic stays on the host side, and the host forwards no snoop
information to the GPU, so no host write is observable in
principle. Host SW is therefore the only producer class outside
the domain; waits on locations it writes can never trip and
rest on the backstop alone (§2.6), and §2.7/§4 mark each such
wait explicitly.

**The firmware is inside the domain, via Spike.** Architecturally
the GPU's RISC-V controller has a memory port on the same fabric,
so its writes are snoopable like any block's; that they do not
traverse this model's bus API is an artifact of the Spike
platform seam, not an architectural property. Spike's LGPU
platform therefore reports them: it hooks (a) the shared-memory
device's store path — the GPU-space window, which is exactly the
firmware's communication writes; firmware-local memory is
unaffected — and (b) the register-page device's write path,
which carries the firmware's doorbell writes. On each hooked
write the platform evaluates the watch table — the table lives
in GPU space (§2.2), so Spike can read it — and on a trip sets
the owner block's pending bit and bumps its wake counter in the
register page, exactly as a fabric-tripped bus write does. A
firmware write thus wakes its waiter as promptly as a block
write; the backstop (§2.6) remains underneath as the guarantee,
but it is no longer the primary coverage for firmware-posted
waits.

### 2.2 Watch table and entry format

The table is a fabric-owned region in GPU space — in GPU space so
the firmware can program it through its DRAM window. *(Spec-defined
placement: `LGPU_GPU_OFF_WATCHTAB = 0x3FF2000`, in the free tail of
the current GPU map, whose highest assigned region ends at
0x3FF2000; to be pinned by a future header change.)*

Entry format *(spec-defined)*, 32 bytes:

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

Per-block fabric state (not table entries): a **pending bitmask**
— bit *i* set ⇔ the block's slot *i* has tripped since it was last
returned by a wait call — and one **wake counter**, bumped on
every trip of any of the block's entries. The bitmask and the wait
call's interest mask (§2.5) are in the owner's local slot
numbering, not table indices.

### 2.3 Allocation and programming protocol

- The **firmware allocates** every entry. Blocks never request,
  release, or reprogram entries, and there is no dynamic
  requesting while a shader run executes.
- **Static boot assignment by default:** before any block is
  released, the firmware writes the entries for the design's
  standing waits (§2.7) into the table.
- **Reallocation at run boundaries:** SH's needed watchpoint count
  varies per shader run (a run that issues no texture or trace
  work has no use for the response waits). Between runs — never
  during one — the firmware may rewrite any entries; the table is
  frozen while a run executes.
- **Atomic activation:** the firmware writes entry descriptors
  with `enable = 0`, sets `enable = 1` on the complete new set,
  then rings the commit doorbell *(spec-defined register:
  `LGPU_REG_WATCH_COMMIT = 0x110` in the register page,
  `lgpu_block.h:40` map, first free word after
  `LGPU_REG_FW_COMPLETED`)*. The unit activates the new table at
  the commit; it never snoops against a half-written table.
- **Capacity:** one global pool of `LGPU_WATCH_TABLE_SIZE`
  entries *(spec-defined parameter, default 32)*. SH's maximum is
  carried in a config register *(spec-defined:
  `LGPU_CFG_SH_WATCH_MAX`)* and is at least 1; fixed-function
  blocks have fixed counts equal to their §2.7 inventory.
- **Exhaustion:** if a run's requested assignment exceeds the
  pool, the firmware grants what remains; the ungranted waits
  degrade to the backstop (§2.6) for that run. A launch never
  fails over a watchpoint.

### 2.4 Trigger semantics

- **Address-only.** The unit compares space + range; it never
  inspects data. A write of the same value trips exactly like a
  write of a new value.
- **Any overlap trips.** A write whose byte range intersects an
  enabled entry's range trips it, including partial overlaps.
- **Per transaction.** Evaluation is per bus transaction: a long
  transfer split into bursts (`LGPU_BUS_MAX_BURST`, default
  256 B, `docs/spec/top/LGPU_Bus_Interface.md`) trips on its first
  overlapping burst, not at transfer completion.
- **Self-writes are masked.** A write by the entry's owner block
  never trips that entry. (This is what makes whole-ring watches
  usable: a consumer watching its whole input ring does not trip
  on its own tail updates.)
- **Register writes are snooped like data writes.** The doorbell
  rendezvous (§4.2) depends on this.
- **Atomic writes are snooped like data writes.** The bus's
  atomic transaction (`lgpu_bus_atomic`; bus-atomic landing,
  2026-12-05, ruling G3) is a write transaction in the domain:
  its read-modify-write runs the same evaluation over its word.
- **Coalescing.** Repeated trips of an entry before the owner
  waits set one pending bit; no trip count is kept or returned.

### 2.5 The wait interface

```c
/* (spec-defined; joins the bus API next to lgpu_bus_fence) */
uint32_t lgpu_bus_watch_wait(uint32_t interest_mask);
```

Semantics:

- `interest_mask` is in the calling block's local slot numbering:
  the set of its entries it is currently willing to be woken for.
- If any interested bit is already pending, the call clears those
  bits and returns them immediately — events that arrived while
  the block was working are never slept through.
- Otherwise the call suspends the block on its wake counter, with
  the counter's current value as the comparison: a trip landing
  between the check and the suspension changes the counter and
  the call returns instead of sleeping. Check-then-sleep is
  race-free by construction.
- On return, the value is the bitmask of **all** interested
  entries that tripped (coalesced; §2.4), and exactly those bits
  are cleared (implicit clear). Trips during the block's handling
  set the bits again, so the next wait returns immediately.
- Trips on entries outside the interest mask set their pending
  bits but do not wake this call; they are returned by the first
  later wait that includes them.
- A return of **0** means the backstop expired (§2.6): no event —
  the block re-checks all of its state through the bus and
  re-waits.

One suspension serves any number of watchpoints: the block sleeps
on its single wake counter; the pending bitmask disambiguates.

### 2.6 The backstop contract

Correctness never depends on the watch unit. Every wait carries
a timed backstop, `LGPU_WATCH_BACKSTOP_US` *(spec-defined
parameter, default 1000 µs — 5–20× the 50–200 µs poll cadences of
the current loops)*: `lgpu_bus_watch_wait()` returns 0 on expiry,
the block re-reads the state it cares about through the bus, and
waits again. A watch is therefore a latency and power mechanism
only:

- a **tripped** wait is woken as soon as the producer's write
  reaches the fabric;
- an **untrippable** wait — its producer is host SW, the one
  producer class outside the snoop domain (§2.1) — is woken by
  the backstop alone, one backstop interval late at worst.
  Firmware-produced waits are no longer in this class: the Spike
  hook (§2.1) reports firmware writes, so they trip like block
  writes, with the backstop underneath;
- a wait whose channel later converts to a tunnel (§3) leaves
  the watch unit entirely; until conversion it is an ordinary
  watched wait.

### 2.7 Per-block wait inventory

Every wait a block performs in the current sources, its producer,
and its coverage under this spec. "Watched" = an entry can trip
it; "backstop-only" = no entry can trip it (producer outside the
snoop domain, §2.1); "tunnel" = the wait is retired when its channel converts
(§4) — until then it is a watched wait like any other.

| Block | # | Wait (current site) | Producer | Coverage |
|---|---|---|---|---|
| GEOM | 2 | Q_GEOM ring head (`geom/lgpu_geom.c:315`) | Firmware | **Watched** (Spike hook, §2.1) |
| | | SH doorbell-acknowledge word (`geom/lgpu_geom.c:112`) | SH | **Watched** (§4.2) |
| GEOM2 | 2 | Q2_GEOM ring head (`geom/lgpu_geom2.c:549`) | Firmware | **Watched** (Spike hook, §2.1) |
| | | SH doorbell-acknowledge word (`geom/lgpu_geom2.c:381`) | SH | **Watched** (§4.2) |
| RAST | 1 | Q_RAST ring head (`rast/lgpu_rast.c:183`) | Firmware | **Watched** (Spike hook, §2.1) |
| RAST2 | 2 | Q2_RAST ring head (`rast/lgpu_rast2.c:197`) | Firmware | **Watched** (Spike hook, §2.1) |
| | | Q2_SH ring tail — backpressure (`rast/lgpu_rast2.c:134`) | SH | Tunnel (blocking push replaces it) |
| BE | 1 | Q_BE ring head (`be/lgpu_be.c:208`) | SH (FRAG) + firmware (CLEAR) | Tunnel for FRAG; the ring residue is watched (firmware CLEAR, Spike hook §2.1; §4.3) |
| BE2 | 1 | Q2_BE ring head (`be/lgpu_be2.c:251`) | SH (FRAG2) + firmware (CLEAR2/FLUSH) | Tunnel for FRAG2; ring residue watched (firmware CLEAR2/FLUSH, Spike hook §2.1; §4.3) |
| TEX | 1 | TEXREQ ring head, as the service loop's no-progress wait (`tex/lgpu_tex.c:477`) | SH | Tunnel (blocked pop replaces it) |
| RT | 1 | RTREQ ring head, as the service loop's no-progress wait (`rt/lgpu_rt.c:216`) | SH | Tunnel (blocked pop replaces it) |
| DMA | 1 | DMA job ring head (`dma/lgpu_dma.c:174`) | Host SW (SUBMISSION, MEM) | Backstop-only |
| SH | 5 | Graphics input ring head — Q_SH / Q2_SH (`sh/lgpu_sh.c:1347`) | GEOM/GEOM2 + RAST/RAST2 | Tunnel (pop-any) |
| | | Compute input ring head — Q4_SH (same service loop) | Firmware | **Watched** (Spike hook, §2.1) |
| | | TEXRESP ring head (warp-scheduler park wait, `sh/lgpu_sh.c:1048`) | TEX | Tunnel (pop-any) |
| | | RTRESP ring head (same park wait) | RT | Tunnel (pop-any) |
| | | Q2_BE ring tail — backpressure (`sh/lgpu_sh.c:342`) | BE2 | Tunnel (blocking push replaces it) |

SH is the only block whose count varies: a graphics run uses
waits 1, 3, 4, 5; a compute run adds 2 and may drop 3–4. Its
assignment is therefore the one the firmware reallocates at run
boundaries (§2.3), sized by `LGPU_CFG_SH_WATCH_MAX`. All other
blocks' inventories are fixed. The firmware itself is not a watch
client: its waits (CT H2G head, the DMA watermark, `wg_done`) go
through its HAL poll by the G4 design and are unchanged.

Steady state after tunnel conversion, the table's permanent
entries are the two doorbell-acknowledge watches plus the five
firmware-posted head watches (Q_GEOM, Q2_GEOM, Q_RAST, Q2_RAST,
Q4_SH — all tripped through the Spike hook, §2.1) and BE/BE2's
ring-residue watches; the pool's remaining capacity is headroom
for memory-resident waits of future channels, and for the
pre-conversion operation of every watched wait above. The only
backstop-only block wait left is DMA's job-ring head (host
producer, §2.1).

## 3. Stream tunnels

### 3.1 Channel types

A **channel type** is fixed by the architecture — a typed,
fixed-format connection, basically a fixed-type function call.
It is never generic: no channel type carries more than one record
format, and no binding can change a type's endpoints, format, or
scope.

```c
/* (spec-defined) static channel-type descriptor, fabric-resident */
struct lgpu_stream_type {
  const char *name;
  uint32_t producer_type;   // enum lgpu_block_id of the producing block type
  uint32_t consumer_type;   // enum lgpu_block_id of the consuming block type
  uint32_t record_size;     // the pinned record struct's size
  uint32_t scope;           // LGPU_SCOPE_SLICE or LGPU_SCOPE_GPU
  uint32_t depth;           // FIFO depth — per-type fabric parameter (§3.2)
};
```

### 3.2 Channel-type table for the whole design

Depths are *(spec-defined)* fabric parameters with the defaults
shown; each is overridable per type (`LGPU_TUN_<NAME>_DEPTH`).
Record sizes are the pinned struct sizes, cited to their headers.

| # | Type name | Producer → Consumer | Record format (size) | Scope | Depth (default) |
|---|---|---|---|---|---|
| 1 | `VS_DISPATCH1` | GEOM → SH | `lgpu_sh_req` (256 B, `lgpu_m1.h:196`) | slice | 16 |
| 2 | `FS_STAMP1` | RAST → SH | `lgpu_sh_req` (256 B, `lgpu_m1.h:196`) | slice | 16 |
| 3 | `FRAG1` | SH → BE | `lgpu_be_req` (384 B, `lgpu_m1.h:218`) | slice | 64 |
| 4 | `VS_DISPATCH2` | GEOM2 → SH | `lgpu_sh2_req` (320 B, `lgpu_m2.h:282`) | slice | 16 |
| 5 | `FS_STAMP2` | RAST2 → SH | `lgpu_sh2_req` (320 B, `lgpu_m2.h:282`) | slice | 16 |
| 6 | `FRAG2` | SH → BE2 | `lgpu_be2_req` (512 B, `lgpu_m2.h:314`) | slice | 64 |
| 7 | `TEX_REQ` | SH → TEX | `lgpu_tex_req` (1408 B, `lgpu_m2.h:337`) | slice | 16 |
| 8 | `TEX_RESP` | TEX → SH | `lgpu_tex_resp` (1024 B, `lgpu_m2.h:359`) | slice | 16 |
| 9 | `RT_REQ` | SH → RT | `lgpu_rt_req` (1088 B, `lgpu_m5.h:72`) | slice | 16 |
| 10 | `RT_RESP` | RT → SH | `lgpu_rt_resp` (1088 B, `lgpu_m5.h:101`) | slice | 16 |

Notes on the table:

- **All ten types are slice-scope.** In the architecture every
  block-to-block dataflow is intra-slice (a slice's GEOM/RAST/SH/
  BE and its cores' TEX/RT); cross-slice traffic goes through
  memory (L2/framebuffer) or the firmware, never block-to-block.
  The GPU-scope class and its global pool (§3.5) are specified
  for completeness; **no channel type in the current design uses
  them.**
- `VS_DISPATCH*` and `FS_STAMP*` are distinct types sharing one
  record format: a type is a (producer type, consumer type,
  format) triple, and the two graphics generations' rings each
  carry two producer types into SH (§4.3).
- `FRAG*` depth 64 preserves the current pacing headroom: the
  producers' flow control today keeps ≥32 slots free in the
  8192-deep rings (`rast/lgpu_rast2.c:128`, `sh/lgpu_sh.c:336`);
  a 64-deep FIFO with blocking push subsumes that check.
- `TEX_REQ` depth 16 matches TEX's in-flight table depth
  (16, `lgpu_m3.h:77`): the tunnel can hold every request TEX
  can be working on.
- Response records are matched to requests by the `request_id`
  field the formats already carry (`lgpu_m2.h:342`,
  `lgpu_m5.h:74`) — out-of-order completion is a property of the
  consumer blocks, unchanged by streaming.

### 3.3 Tunnels: binding and programming

A **tunnel** is one bound instance of a channel type: a finite
fabric resource — a FIFO of the type's depth — bound to **one
producer instance** and **one consumer instance** of the type.
Instance identity *(spec-defined encoding)*: a 32-bit word with
the block id (`enum lgpu_block_id`) in bits [7:0], the slice in
bits [15:8], and the per-slice index in bits [23:16]; the current
single-slice model uses slice 0, index 0 throughout.

Binding format *(spec-defined)*, 32 bytes, held in a
fabric-owned table region in GPU space *(spec-defined placement:
`LGPU_GPU_OFF_TUNTAB = 0x3FF3000`, next to the watch table)*:

```c
struct lgpu_tunnel_binding {
  uint32_t type;       // channel-type id (index into the §3.2 table)
  uint32_t producer;   // instance word of the producing block instance
  uint32_t consumer;   // instance word of the consuming block instance
  uint32_t enable;     // 0 = unbound
  uint32_t depth;      // instantiated depth (the type's depth parameter)
  uint32_t reserved[3];
};  // 32 bytes
```

Programming protocol — the same pattern as the watch unit (§2.3):

- The **firmware binds all tunnels** at boot and may rebind at
  run boundaries; bindings are frozen while a run executes, and
  no block binds, unbinds, or reroutes a tunnel.
- The firmware writes bindings with `enable = 0`, completes the
  set, then rings the tunnel commit doorbell *(spec-defined
  register: `LGPU_REG_TUN_COMMIT = 0x114`)*; the fabric activates
  the new binding set atomically at the commit.
- A slice-scope type can only be bound between instances of the
  same slice — the binding has no way to express otherwise that
  the fabric would honor; there is no cross-slice binding of a
  slice-scope type. Scope is a property of the type (§3.2),
  never a binding choice.
- Blocks are **handed their tunnel IDs as configuration** (the
  same config-register path that carries SH's watchpoint
  capacity); a block refers to tunnels only by ID.

### 3.4 Push/pop interface

```c
/* (spec-defined; joins the bus API) */
void     lgpu_bus_stream_push(uint32_t tunnel, const void *rec);
uint32_t lgpu_bus_stream_pop_any(const uint32_t *tunnels, uint32_t n,
                                 void *rec_out);
void     lgpu_bus_stream_pop(uint32_t tunnel, void *rec_out);
```

Semantics:

- A push copies exactly one whole record of the tunnel type's
  pinned format into the tunnel's FIFO. Records are never split,
  merged, or partially delivered.
- **Push blocks while the FIFO is full; pop blocks while the
  FIFO is empty.** That blocking *is* the wait for streamed
  channels: no poll loop, and no watchpoint is ever registered
  on a tunnel. (The current producers' explicit tail-watch
  pacing — §2.7 — is exactly this backpressure, made structural.)
- `pop_any` serves a consumer with several inbound tunnels: it
  blocks until at least one is non-empty, then returns the
  **tunnel ID** and one record from it. Arbitration among ready
  tunnels is round-robin inside the fabric call, resuming after
  the last-served tunnel. Source identity is therefore
  structural — the tunnel a record arrived on *is* its source —
  and no record format gains a requester field.
- Ordering is FIFO per tunnel. No ordering is defined across
  tunnels; consumers that merge streams (SH merging VS, FS, and
  response traffic) already tolerate any interleaving.
- Blocked push/pop have no timeout in this spec, matching the
  current backpressure polls, which also wait indefinitely; a
  run whose block faults is aborted as a whole by the harness,
  as today.

### 3.5 Pools and scopes

- **Slice-scope pool:** one pool of tunnels per slice, from
  which all of that slice's slice-scope bindings are drawn.
- **GPU-scope pool:** one global pool for GPU-scope types
  (currently unused, §3.2).
- Pool sizes are fabric parameters *(spec-defined:
  `LGPU_TUN_SLICE_POOL` default 16 per slice — the §3.2 table
  needs 10 tunnels for a full single-slice instantiation;
  `LGPU_TUN_GPU_POOL` default 8)*. Exhaustion is a boot/run-
  boundary configuration error reported by the firmware at
  commit time, never a mid-run event: unlike watchpoints, a
  tunnel is the channel itself, not an optimization, so there
  is no degraded mode to fall back to.

## 4. Ring inventory and disposition mapping

Every ring in the current design (census of `lgpu_block.h`,
`lgpu_m1.h`–`lgpu_m5.h`), with its target disposition. Sizes and
depths are the pinned values, cited; dispositions follow §1's
rule and the §2/§3 mechanisms.

| Ring | Location (space + offset) | Producer → Consumer | Record (size × depth) | Disposition |
|---|---|---|---|---|
| CT H2G | GPU `0x1000000` (`lgpu_block.h:22`) | DMA block (CT_POST job, for host SW) → Firmware | `lgpu_ct_msg` (128 B × 64) | **Stays a ring.** Consumer is the firmware — not a watch client (HAL poll, §2.7). The DMA's post is a bus write, but there is no block wait to wake. |
| CT G2H | GPU `0x1010000` (`lgpu_block.h:23`) | Firmware → Host SW | `lgpu_ct_msg` (128 B × 64) | **Stays a ring.** Both endpoints are outside the block fabric; the host's wait is SW's own. |
| DMA job ring | HOST `0x0` (`lgpu_block.h:27`) | Host SW (SUBMISSION, MEM) → DMA | `lgpu_dma_job` (192 B × 64) | **Stays a ring.** DMA's head wait is **backstop-only** (host producers are outside the snoop domain, §2.1). |
| Q_GEOM | GPU `0x1C00000` (`lgpu_m1.h:29`) | Firmware → GEOM | `lgpu_geom_req` (128 B × 16) | **Stays a ring.** GEOM's head wait is **watched** (firmware producer, via the Spike hook, §2.1). |
| Q_RAST | GPU `0x1C10000` (`lgpu_m1.h:30`) | Firmware → RAST | `lgpu_rast_req` (128 B × 256) | **Stays a ring.** RAST's head wait is **watched** (firmware producer, via the Spike hook, §2.1). (Producer is EXEC's D2 pull queue — §4.3.) |
| Q_SH | GPU `0x1C20000` (`lgpu_m1.h:31`) | GEOM (VS) + RAST (FS) → SH | `lgpu_sh_req` (256 B × 8192) | **Becomes tunnels** `VS_DISPATCH1` + `FS_STAMP1`. SH's head wait becomes pop-any over both. |
| Q_BE | GPU `0x1E40000` (`lgpu_m1.h:32`) | SH (FRAG) + Firmware (CLEAR) → BE | `lgpu_be_req` (384 B × 8192) | **Split** (§4.3): FRAG becomes tunnel `FRAG1`; the ring stays for firmware CLEAR posts, BE's wait on it **watched** (firmware producer, via the Spike hook, §2.1). |
| Q2_GEOM | GPU `0x2300000` (`lgpu_m2.h:24`) | Firmware → GEOM2 | `lgpu_geom2_req` (128 B × 16) | **Stays a ring.** Head wait **watched** (firmware producer, via the Spike hook, §2.1). |
| Q2_RAST | GPU `0x2310000` (`lgpu_m2.h:25`) | Firmware → RAST2 | `lgpu_rast2_req` (128 B × 256) | **Stays a ring.** Head wait **watched** (firmware producer, via the Spike hook, §2.1); RAST2's Q2_SH tail wait is retired by `FS_STAMP2`'s blocking push. |
| Q2_SH | GPU `0x2320000` (`lgpu_m2.h:26`) | GEOM2 (VS) + RAST2 (FS) → SH | `lgpu_sh2_req` (320 B × 8192) | **Becomes tunnels** `VS_DISPATCH2` + `FS_STAMP2`. |
| Q2_BE | GPU `0x25C0000` (`lgpu_m2.h:27`) | SH (FRAG2) + Firmware (CLEAR2, FLUSH) → BE2 | `lgpu_be2_req` (512 B × 8192) | **Split** (§4.3): FRAG2 becomes tunnel `FRAG2`; the ring stays for CLEAR2/FLUSH, BE2's wait on it **watched** (firmware producer, via the Spike hook, §2.1). |
| Q2_TEXREQ | GPU `0x29C1000` (`lgpu_m2.h:33`) | SH → TEX | `lgpu_tex_req` (1408 B × 64) | **Becomes tunnel** `TEX_REQ`. TEX's head wait becomes a blocked pop. |
| Q2_TEXRESP | GPU `0x29D9000` (`lgpu_m2.h:34`) | TEX → SH | `lgpu_tex_resp` (1024 B × 64) | **Becomes tunnel** `TEX_RESP`. SH's park wait becomes a pop. |
| Q4_SH | GPU `0x3610000` (`lgpu_m4.h:62`) | Firmware → SH | `lgpu_sh4_req` (256 B × 1024) | **Stays a ring.** SH's head wait is **watched** (firmware producer, via the Spike hook, §2.1). |
| RTREQ | GPU `0x3F50000` (`lgpu_m5.h:26`) | SH → RT | `lgpu_rt_req` (1088 B × 64) | **Becomes tunnel** `RT_REQ`. |
| RTRESP | GPU `0x3F70000` (`lgpu_m5.h:27`) | RT → SH | `lgpu_rt_resp` (1088 B × 64) | **Becomes tunnel** `RT_RESP`. |

Non-ring record channels, for completeness — neither is a queue
and neither takes a watchpoint or a tunnel: the **submission
payload staging** (GPU `0x1100000`, `lgpu_submission` 64 B,
`lgpu_block.h:24`) is a single-record area referenced by the CT
message that announces it, and the **completion records** (GPU
`0x1110000`, `lgpu_completion` 64 B, `lgpu_block.h:25`) are
written by the firmware and read by host SW.

Counts: 16 rings — **6 become tunnels** (carrying 10 channel
types), **2 split** (their block-produced traffic streams, their
firmware-posted residue stays), **8 stay rings**. Of the staying
waits, all are watched — the firmware-posted ones through the
Spike hook (§2.1), plus the register case of §4.2 — except DMA's
job-ring head wait, the design's only backstop-only block wait
(its producer is host SW).

### 4.2 The doorbell rendezvous — the watch unit's register case

The GEOM→SH dispatch rendezvous is not a ring: GEOM posts a VS
request, writes SH's doorbell register with a sequence value
(`LGPU_REG_BLOCK_DB + 8*LGPU_BLK_SH`, value 7 in v1,
`geom/lgpu_geom.c:111`; the run's seq in v2,
`geom/lgpu_geom2.c:380`), and waits for SH to write the
acknowledge half of the pair (`+4`) with the same value. Under
this spec that wait is a watchpoint on the register-page word
`LGPU_REG_BLOCK_DB + 8*LGPU_BLK_SH + 4` (space `LGPU_BUS_REG`,
size 4) — a standing watch entry whose producer is a block and
whose target is a register, and the reason register writes are
snooped (§2.4). The rendezvous protocol itself (sequence
namespaces, the 60,000-try bound — audit finding F13) is
unchanged; only its wait mechanism becomes the watch.

### 4.3 Notes: dual-producer and split rings

Three census facts shape the mapping and are recorded here so
they are not smoothed over:

- **Q_RAST / Q2_RAST are firmware-posted, not GEOM-posted.**
  EXEC's D2 pull queue reads the bin arena's tile entries and
  posts one rast request per tile (`firmware/firmware.c:177`,
  `:351`). There is no GEOM→RAST block channel in the code, so
  there is nothing to stream: the rings stay, and their head
  waits are watched through the Spike hook (§2.1).
- **Q_SH / Q2_SH have two block producers.** GEOM posts VS
  requests and RAST posts FS stamps into the same ring
  (`lgpu_m1.h:188`, `lgpu_m2.h:278`). A tunnel has exactly one
  producer instance, so the conversion is two channel types
  sharing the record format (§3.2), and SH's single head wait
  becomes one pop-any over both tunnels.
- **Q_BE / Q2_BE are mixed-producer.** SH posts FRAG entries;
  the firmware posts CLEAR (v1) and CLEAR2 + FLUSH (v2) entries
  (`firmware/firmware.c:117`, `:247`, `:382`). Tunnels bind
  block instances only, so the disposition is a split: the SH
  traffic streams on `FRAG1`/`FRAG2`, the ring remains for the
  firmware's entries, and BE's ring wait is watched through the
  Spike hook (§2.1).
  FLUSH's ordering guarantee — it is ordered after its tile's
  FRAGs — was previously carried by sharing one ring; after the
  split it is carried by EXEC's posting discipline plus BE's
  per-record completion, stated explicitly in §5 (the landed
  form is stronger than this section's sketch: EXEC observes
  the FRAG2 tunnel drained through the status mirror before
  posting FLUSH at all).

## 5. Implementation status

Stage 1 (stream tunnels, §3) is **landed**. Stage 2 — the
watch unit (§2) and the Spike snoop hook — is **landed** as
well: both fabric features now exist in code.

- **§3 exists in code.** `blocks/common/lgpu_stream.h` carries
  the channel-type registry (the §3.2 table verbatim: the ten
  types, producer/consumer block types, the pinned record
  structs as record sizes, slice scope, the default depths —
  FRAG types 64, the rest 16), the binding format (§3.3), and
  the fabric backing layout. `blocks/common/lgpu_bus.h` carries
  the stream layer and the `lgpu_bus_stream_*` API: the §3.4
  signatures (`push`, `pop`, `pop_any` — blocking, via a
  bounded 100 µs sleep-retry inside the call) plus the
  non-blocking try forms (`try_push`, `try_pop`,
  `try_pop_any`) the implementation required — SH's
  interpreter callbacks cannot block (a full TEX_REQ parks the
  warp instead; blocking there could deadlock against TEX's
  response push), SH's scheduler multiplexes response
  collection with slice execution, and the TEX/RT/BE service
  loops poll several concerns in one loop. Pop-any arbitration
  is round-robin in the fabric call; the returned tunnel id is
  the source identity. Stream transfers are traced under the
  BUS flag as their own kind (`stream push` / `stream pop`).
- **Header pinning.** The binding table sits at the §3.3
  placement (`LGPU_GPU_OFF_TUNTAB = 0x3FF3000`);
  `LGPU_REG_TUN_COMMIT = 0x114` is assigned in `lgpu_block.h`
  (§3.3's register; `0x110` is left free for the stage-2
  `LGPU_REG_WATCH_COMMIT`, noted in a comment there). One
  addition the §3 design left open: per-tunnel status is
  mirrored at `LGPU_GPU_OFF_TUNSTAT = 0x3FF4000` (32 B per
  tunnel: cumulative `pushed`/`popped`, written by the
  producer/consumer side of each stream call; bound type and
  depth, written at activation) so the firmware can read
  tunnel occupancy — pushed − popped — through its DRAM
  window. The FIFO backing is fabric-private shared memory: a
  file beside the GPU backing (`<gpu_path>.fab`), created and
  mapped by the bus stream layer on first use; tunnel data is
  not in the GPU address space. Activation follows §3.3's
  table+commit protocol: a process re-resolves its view
  whenever TUN_COMMIT changes; the first observer of a new
  generation claims the activation (flock-serialized), and a
  rebind over live state resets FIFO state wholesale, as
  §3.3's quiesced-rebind rule assumes.
- **Firmware.** EXEC programs the boot binding set at boot —
  every channel type, producer instance 0 → consumer instance
  0, table index = type id — and commits generation 1 before
  BOOT_ACK releases the block processes
  (`program_boot_tunnels`, `firmware/firmware.c`).
- **§4 conversions landed** for all ten channel types: Q_SH →
  VS_DISPATCH1 + FS_STAMP1; Q2_SH → VS_DISPATCH2 + FS_STAMP2;
  the TEX/RT request/response rings → TEX_REQ / TEX_RESP /
  RT_REQ / RT_RESP; Q_BE / Q2_BE split into the FRAG1 / FRAG2
  tunnels plus a residue ring carrying only the firmware's
  CLEAR / CLEAR2 / FLUSH entries. The GEOM→SH doorbell
  rendezvous is untouched (its wait becomes the watch in
  stage 2), and the firmware/host-posted rings (Q_GEOM,
  Q_RAST, Q2_GEOM, Q2_RAST, Q4_SH, CT, DMA) are unchanged
  memory rings. SH's response collection is one pop-any over
  {TEX_RESP, RT_RESP} (try form, inside the scheduler loop).
  The converted rings' GPU regions are now unused backing;
  their pinned offsets in the M-headers are unchanged. The
  directed checkers drive tunnels through the fabric backing
  directly (layout pinned in `lgpu_stream.h`), playing the
  firmware's configuration role in directed runs.
- **FLUSH discipline (as implemented).** With FRAG traffic on
  the FRAG2 tunnel and FLUSH on the Q2_BE residue ring, the
  ordering the shared ring used to carry is carried by EXEC's
  posting discipline: in `exec2_drain_d2` EXEC posts FLUSH
  only after (1) SH's REQ counter reaches the VS_DISPATCH2 +
  FS_STAMP2 pushed totals read from TUNSTAT — SH pushes a
  warp's FRAG2 record before counting the request, so every
  fragment of the draw is then inside the tunnel — and (2)
  FRAG2 occupancy (pushed − popped) is zero, so BE2 has taken
  every fragment. BE2 polls the residue ring and the tunnel in
  one loop and completes each popped fragment before looking
  again, so a FLUSH posted after (2) is only ever observed
  after the last fragment completed; the existing STAT_TILES
  wait then covers the flushes themselves.
- **Gate.** The full `run_m5.sh` chain passes from a clean
  state with the tunnels in place: 342 check-ok, all
  pixel-exact gates (triangle, texquad, depthtri, Mandelbulb,
  rtquery), TEX checker 40/40, traffic counts unchanged (tex
  sends/responses 18,765).
- **§2 exists in code (stage 2).** `blocks/common/lgpu_watch.h`
  carries the §2.2 entry format (32 B, static-asserted), the
  table placement (`LGPU_GPU_OFF_WATCHTAB = 0x3FF2000`), the
  pool and backstop parameters, and the boot assignment's
  slot numbering. `blocks/common/lgpu_bus.h` carries the
  watch layer: the snoop in the write path (per burst, both
  data spaces and the register page, the owner's own writes
  masked), the notify state in the register page
  (`LGPU_REG_WATCH_STAT = 0x120`: one {pending, wake} pair
  per block id), and `lgpu_bus_watch_wait` with §2.5's
  semantics — pending∩interest with implicit clear,
  suspension keyed on the wake counter (a bounded 50 µs
  sleep-retry in the process model; the contract is the
  return semantics), 0 on the `LGPU_WATCH_BACKSTOP_US`
  (1000 µs) backstop, mask 0 the pure backstop form.
  Activation follows the tunnels' table+commit discipline
  (`LGPU_REG_WATCH_COMMIT = 0x110`, the register stage 1
  reserved for it), except the watch keeps no fabric-private
  state: a generation change only re-reads the table, and
  notify state is never reset by activation. SH's
  reallocation bound is pinned at `LGPU_CFG_SH_WATCH_MAX =
  0x1A0` (= 5, the §2.7 inventory size).
- **Firmware (stage 2).** EXEC programs the §2.7 boot
  assignment — 8 entries: GEOM ×3 (Q_GEOM head, Q2_GEOM
  head, the SH doorbell-ack word), RAST ×2 (Q_RAST /
  Q2_RAST heads), BE ×2 (Q_BE / Q2_BE residue heads), SH
  ×1 (Q4_SH head) — and commits generation 1 before
  BOOT_ACK (`program_boot_watches`); at each compute
  dispatch it re-states SH's entry and recommits
  (`realloc_sh_watches`), the §2.3 run-boundary mechanism.
  DMA holds no entry (host producer, backstop-only, as
  designed).
- **§2.7 conversions landed.** GEOM/GEOM2's input-head
  waits and the doorbell-acknowledge rendezvous wait
  (protocol and 60,000-try bound unchanged), RAST/RAST2's
  input-head waits, BE/BE2's residue-ring head waits, and
  SH's compute-input head wait are `lgpu_bus_watch_wait`
  calls; DMA's job-ring wait is the backstop form. SH's
  Q2_BE backpressure wait needed no entry — it is the
  FRAG2 tunnel's blocking push (stage 1). The converted
  blocks no longer call `usleep` in their own source; the
  residual direct sleeps (SH's scheduler cadence, the
  TEX/RT service-loop cadences — tunnel waits, no watch
  entries) are accounted in the audit.
- **Spike snoop hook.** The fork's platform evaluates the
  same table on firmware writes — `shared_mem_t::store`
  (the GPU window) and `shared_page_device_t::store` (the
  register page) share one evaluator; a trip sets the
  pending bit and bumps the wake counter in the
  register-page backing. One platform subtlety the landing
  had to solve: Spike's MMU caches a direct host pointer
  per page (the TLB fast path), which bypasses the device
  store entirely — a page carrying an enabled GPU-space
  entry therefore declines the fast path
  (`shared_mem_t::contents()` returns nullptr for it,
  marking the page MMIO through a nullptr guard in
  `sim_t::addr_to_mem`), so every firmware access to a
  watched page traverses the device. The watched set is
  fixed by the boot assignment and the ring pages are
  first touched only after it is programmed, so a page's
  cached disposition cannot go stale. Verified live in
  gate runs: firmware-posted trips fire (RAST, BE, and SH
  wake counters advance; the compute runs show commit
  generation 2+ from the dispatch-boundary reallocation).
- **Gate (stage 2).** The full `run_m5.sh` chain passes
  from a clean state with both fabric stages in place:
  342 check-ok, all pixel-exact, TEX checker 40/40,
  traffic 18,765 unchanged.
- **Bus atomics (2026-12-05).** `lgpu_bus_atomic` joins the
  bus API (`docs/spec/top/LGPU_Bus_Interface.md`): one indivisible
  read-modify-write performed by the bus itself — ISA §5.5
  places global AMOs at the L2 atomic units — GPU space only,
  its write snooping exactly like a write burst (§2.4, ruling
  G3). SH's interpreter now issues each AMO to the memory side
  as one request instead of splitting it into a bus read and
  a bus write (the split's correctness had rested on the
  harness running a single SH process). Directed test:
  `blocks/checker/bus_atomic_test.c`.

## 6. References

- `docs/spec/top/LGPU_Bus_Interface.md` — the bus API the watch wait and
  stream calls join; burst and fence semantics cited in §2.4.
- `docs/records/LGPU_HW_Block_Interface_Audit.md` — per-block interface
  and external-call audit; finding F13 (the §4.2 rendezvous) and
  the STREAM class this spec's tunnels give substance to.
- `docs/spec/block/LGPU_Block_Function_Lists.md` — the per-block function
  lists; the watch unit's entry is recorded there (fabric
  stage 2).
- Pinned formats: `blocks/common/lgpu_block.h`,
  `lgpu_m1.h`–`lgpu_m5.h` (all sizes/depths cited inline).
