# LGPU Bus Interface

All statements in this file are requirements. This file specifies the
unified bus-access API of the LGPU block model. The API header is
`blocks/common/lgpu_bus.h`. Its logging companion is
`blocks/common/lgpu_log.h`.

Every block access to modeled memory uses this header. Modeled memory is
the host space, the GPU space, and the MMIO register page. Each access
is a transaction. The bus hands out no raw data pointers. One window
exception exists.

Its section below gives the exception.

All data movement is transactional. Bursts have a size limit, as in AXI
and CHI. Order uses a bus fence transaction. Diagnostics use per-module
debug flags in gem5 style. Stream tunnels and the watch unit stand in
the same header.

Their sections below give both APIs.

## The API

The API is header-only. It is static inline functions over per-process
globals. Exactly one translation unit in each binary defines the
globals. It defines `LGPU_BUS_GLOBALS` before the header include.

```c
/* spaces */
LGPU_BUS_HOST  (= LGPU_SPACE_HOST)   LGPU_BUS_MAP_HOST
LGPU_BUS_GPU   (= LGPU_SPACE_GPU)    LGPU_BUS_MAP_GPU
LGPU_BUS_REG   (the register page)   LGPU_BUS_MAP_REG

void lgpu_bus_init(unsigned mask, const char *host_path,
                   const char *gpu_path, const char *reg_path);

/* the unified primitives */
void lgpu_bus_read (int space, uint64_t off, void *buf, uint64_t len);
void lgpu_bus_write(int space, uint64_t off, const void *buf, uint64_t len);
void lgpu_bus_copy(int dst_space, uint64_t dst_off,
                   int src_space, uint64_t src_off, uint64_t len);

/* typed scalars, built on the primitives */
uint8_t  lgpu_bus_rd8 (int space, uint64_t off);
uint16_t lgpu_bus_rd16(int space, uint64_t off);
uint32_t lgpu_bus_rd32(int space, uint64_t off);
uint64_t lgpu_bus_rd64(int space, uint64_t off);
void lgpu_bus_wr8 (int space, uint64_t off, uint8_t v);
void lgpu_bus_wr16(int space, uint64_t off, uint16_t v);
void lgpu_bus_wr32(int space, uint64_t off, uint32_t v);
void lgpu_bus_wr64(int space, uint64_t off, uint64_t v);

/* register page (REG is a space like the others) */
uint32_t lgpu_bus_reg_rd(uint32_t off);
void     lgpu_bus_reg_wr(uint32_t off, uint32_t v);

/* the atomic transaction */
uint64_t lgpu_bus_atomic(int space, uint64_t off, int op,
                         unsigned width, uint64_t operand);

/* ordering, validation, and the window exception */
void lgpu_bus_fence(void);
bool lgpu_bus_range_ok(int space, uint64_t off, uint64_t len);
uint8_t *lgpu_bus_window(int space, uint64_t off, uint64_t len);
```

`lgpu_bus_init` maps exactly the spaces in the mask. Other paths are
ignored. They can be NULL. The call records the bases. It also runs the
one-time debug-flag parse.

The logging section below gives the parse.

### The burst rule

`LGPU_BUS_MAX_BURST` caps one bus transaction. The unit is bytes. An
`#ifndef` guard protects the definition. The default is 256.

`lgpu_bus_read` and `lgpu_bus_write` validate the full range once. The
range is `[off, off+len)`. They execute any length as a transaction
sequence. Each transaction has at most `LGPU_BUS_MAX_BURST` bytes.
Transactions run in order.

Each burst is traceable under the BUS flag.

`lgpu_bus_copy` moves data between spaces burst by burst. A bounded
staging buffer holds each burst. Its size is `LGPU_BUS_MAX_BURST` bytes.
No unbounded intermediate storage exists. A failed bounds check is a
hard fault.

The fault prints a message and aborts. That form marks a model defect.

Register accesses are 4-byte transactions on the REG space. They use the
same primitives. An alignment check applies inside the bus. REG bursts
move byte by byte through a volatile loop. Doorbell and status polling
semantics stay exact.

Typed scalar accesses are single small transactions.

### Ordering: the bus fence

`lgpu_bus_fence()` is a full-barrier transaction. Its bus implementation
performs the barrier. It emits a trace event under the BUS flag. Blocks
call it at each ordering site. Ring publication is record write, fence,
then head advance.

Ring consumption is head read, fence, then record read. No block calls
`__sync_synchronize` itself.

### The atomic transaction: `lgpu_bus_atomic`

`lgpu_bus_atomic(space, off, op, width, operand)` does one
read-modify-write. The operation is indivisible. The word is single and
naturally aligned. Width is 4 or 8. The result is the old value.

ISA section 5.5 assigns a global AMO to the memory system. Global
addresses execute at the L2 atomic units. Scope is `.gpu`. Atomics live
where the data is coherent. The bus therefore performs the RMW itself,
in one place.

An issuing block never splits an AMO into a bus read and a bus write.

- **One generic primitive:** `op` is an `enum lgpu_bus_atomic_op` value.
  Values are RISC-V A-extension funct5[6:2] codes. Ops are add, swap,
  xor, or, and, and signed and unsigned min and max. The SH interpreter
  decode produces the same codes. An AMO passes from decoder to bus with
  no remapping table.
- **GPU space only:** Any other space faults. A bad width faults. An
  unaligned address faults. An out-of-range address faults. An AMO is a
  single aligned word, never a burst.

  The aq and rl bits have no model. The interpreter treats them the same
  way.
- **The write snoops like a write:** After the RMW, the atomic runs the
  shared watch evaluator. The evaluator is `lgpu_watch_snoop`. Trips are
  address-only. It runs over the atomic word. A write burst runs the
  same evaluator.

  The snoop domain is every GPU-side bus write. No atomic-shaped hole
  exists in that domain.

Inside the bus, the RMW is a host `__atomic` compare-exchange loop. It
operates on the mapped word. Indivisibility is per address. It holds
across block processes. Processes share the MAP_SHARED backing.

It is not only across threads.

### Validation without data movement: `lgpu_bus_range_ok`

`lgpu_bus_range_ok(space, off, len)` reports range validity. It answers
for `[off, off+len)` inside a mapped space. It touches no memory. The
Copy Engine uses it for untrusted job descriptors. DMA pre-validates
every job-driven range with it.

The `LGPU_JOB_ERROR` contract stays intact. A bad job faults the
request, not the process. DMA jobs can name HOST and GPU spaces only.
They can never name REG.

### The window exception: `lgpu_bus_window`

One compiled-code path cannot transact for each access. It is the only
permitted checked raw pointer use. `lgpu_bus_window` grants it once at
setup time. The call is `lgpu_bus_window(space, off, len)`. The grant is
bounds-checked.

A failed check is a hard fault.

1. **SH shell to interpreter fetch:** The shell resolves the shader
   program pointer once at launch. Interpreter instruction fetch reads
   through it. Fetch is compiled-code execution. It is not a guest
   memory access.

No other call site can use `lgpu_bus_window`. The header comment states
that rule. Exactly this one class uses it. The class has four SH sites.
They are VS, FS, and two compute launch paths.

The TEX sampler uses no window grant. It is a calculating sampler in
plain C. It works over the descriptor pair. Every texel fetch is an
`lgpu_bus_read` transaction.

## Stream tunnels

Top Fabric section 3 governs the fabric stream API. Shared definitions
stand in `blocks/common/lgpu_stream.h`. A channel type is fixed by the
architecture. It has one producer block type and one consumer block
type. It has one pinned record format, one scope, and one FIFO depth.

The registry is `lgpu_stream_types`. It holds 10 types. Types are
VS_DISPATCH1, FS_STAMP1, and FRAG1. They are VS_DISPATCH2, FS_STAMP2,
and FRAG2. They are TEX_REQ and TEX_RESP.

They are RT_REQ and RT_RESP. Record formats are the existing request and
response structs. Their names follow the `lgpu_*_req` and `lgpu_*_resp`
forms.

A tunnel is one bound instance of a type. Firmware writes the binding
table in GPU space. The table offset is `LGPU_GPU_OFF_TUNTAB`. Bindings
are 32 bytes. Firmware writes them with `enable = 0`.

It completes the set. It then rings the commit doorbell
`LGPU_REG_TUN_COMMIT`. The doorbell is a generation counter. Bindings
are frozen during a run. A tunnel ID is its binding-table index.

```c
void     lgpu_bus_stream_push(uint32_t tunnel, const void *rec);
void     lgpu_bus_stream_pop(uint32_t tunnel, void *rec_out);
uint32_t lgpu_bus_stream_pop_any(const uint32_t *tunnels,
                                 uint32_t n, void *rec_out);
/* non-blocking forms: 1 = transferred, 0 = full/empty/unbound */
int      lgpu_bus_stream_try_push(uint32_t tunnel, const void *rec);
int      lgpu_bus_stream_try_pop(uint32_t tunnel, void *rec_out);
int      lgpu_bus_stream_try_pop_any(const uint32_t *tunnels,
                                     uint32_t n, void *rec_out,
                                     uint32_t *which);
```

Push blocks on a full tunnel FIFO. Pop blocks on an empty FIFO. The wait
inside the call is a bounded sleep-retry. The bound is 100 µs. Tunnel
waits keep this form.

The watch unit covers the ring waits that remain.

`pop_any` arbitrates round-robin over the inbound set of the caller. The
scan starts after the last-served tunnel. The returned tunnel id is the
source identity of the record. Records carry no requester field.

The `try_*` forms serve multiplexed callers. Such callers cannot
hard-block on one tunnel. SH interpreter callbacks are one case. A full
TEX_REQ parks the warp instead. A block there can deadlock against the
TEX response push.

The SH warp scheduler is another case. Response collection interleaves
with slice execution. Graphics input interleaves the same way. TEX, RT,
and BE service loops also use try forms. They poll residue concerns
beside tunnel traffic.

Tunnel records do not move through a modeled space. FIFOs live in
fabric-private shared memory. A backing file stands beside the GPU
backing. Its name is `<gpu_path>.fab`. The stream layer creates
and maps it on first use.

The pattern is the file-per-space pattern of modeled spaces. No block
can address the file through bus reads or writes. Only stream calls
reach it.

The layout is pinned in `lgpu_stream.h`. It has a header page. It has
per-tunnel SPSC state. It has fixed-stride slot areas. Python
supervisors drive tunnels through the layout directly.

They impersonate a producer or a consumer. FIFO discipline is the SPSC
discipline of the rings. The producer alone writes head. The consumer
alone writes tail.

Activation is lazy and idempotent. Each stream call checks
`LGPU_REG_TUN_COMMIT`. A change triggers re-resolution of the process
view. The mechanism is `lgpu_stream_sync`. The first process at a new
generation claims activation.

The claim uses `flock`. It writes depth and record size for each bound
tunnel. Values go into fabric state.

A rebind over live state resets FIFO state in full. Bindings change only
on a quiesced system. Generation 0 means no active set. Try forms then
report empty or full. A block on an unconfigured fabric sees no tunnel
traffic.

Per-tunnel progress mirrors into GPU space. The offset is
`LGPU_GPU_OFF_TUNSTAT`. It holds cumulative pushed and popped counts for
each tunnel. Each side writes its own count. It holds bound type and
depth from activation.

Firmware reads tunnel occupancy through its DRAM window. The EXEC drain
discipline depends on occupancy before FLUSH. Top Fabric section 5 gives
that discipline.

Stream transfers trace under the BUS flag. Their kind is their own kind.
Lines are `stream push` and `stream pop`. They differ from rd and wr
lines. They move no modeled-space bytes.

Hard errors in the stream layer fault through `LGPU_ERR`. Bus faults use
the same path. Under `LGPU_NO_LOG`, stream logging compiles away. It
compiles away with the rest of the log layer. The mechanism is
unaffected.

## Watch unit

Top Fabric section 2 governs the fabric watch API. Shared definitions
stand in `blocks/common/lgpu_watch.h`. The watch unit snoops bus writes.
It checks a firmware-allocated table of address ranges. A write that
overlaps an enabled entry trips the unit.

A trip sets the pending bit of the owner block. Bit numbering is local
to the owner slot. The bit stands in the register page. The trip bumps
the per-block wake counter. A block wait then returns its trips.

It does not poll the waited-on location itself.

Entries are 32 bytes. Fields are owner, slot, space, enable, base, and
size. Space is a bus space id. The table stands at
`LGPU_GPU_OFF_WATCHTAB` in GPU space. The pool is
`LGPU_WATCH_TABLE_SIZE`, which is 32.

Per-block notify state is register-page state. It is not table state.
`LGPU_REG_WATCH_STAT` holds one pair for each block id. A pair holds pending u32 and wake u32. The SH reallocation bound stands at
`LGPU_CFG_SH_WATCH_MAX`.

```c
void     lgpu_bus_watch_set_self(uint32_t blk);
uint32_t lgpu_bus_watch_wait(uint32_t interest_mask);
```

`lgpu_bus_watch_wait` returns pending bits in the interest mask. Clear
is implicit. Exactly the returned bits clear. The call returns at once
on pending bits. Otherwise it suspends on the wake counter of the
caller.

The counter snapshot precedes the pending re-check. A trip between check
and sleep still wakes the wait.

In the process model, suspension is a bounded sleep-retry. The bound is
50 µs. The retry keys on the counter value. The contract is the return
semantics. A return of 0 is backstop expiry.

The backstop is `LGPU_WATCH_BACKSTOP_US`, 1000 µs. The block re-checks
its condition and waits again. Correctness never depends on the watch.

An interest mask of 0 is the pure backstop form. The DMA job-ring wait
uses it. Its producer is host software. Host software can hold no entry.
A block names itself once with `lgpu_bus_watch_set_self`.

Its own writes mask out of the snoop. Its notify registers serve its
waits. Blocks learn slot masks from firmware assignment. The assignment
is pinned in `lgpu_watch.h`.

The snoop stands in the bus write path. Each `lgpu_bus_write` burst gets
a range check. Each register write gets a check. The destination side of
each copy burst gets a check. Checks run against the active table.

Checks are address-only. Any overlap trips, for each transaction. Notify
writes use the raw burst path. They cannot recurse into the snoop.

Activation mirrors tunnel discipline. Table and commit form the
discipline. `LGPU_REG_WATCH_COMMIT` is a generation counter. Generation
0 means no active set. One difference applies.

The watch keeps no fabric-private state. Nothing needs a flock claim. A
generation change only re-reads the table. The new table enters the
process view. Activation never resets notify state.

A stale pending bit costs one spurious immediate return at most. The
backstop is the guarantee.

Trips trace under the BUS flag as their own kind. Lines are `watch trip`
lines. Under `LGPU_NO_LOG`, watch logging compiles away. It compiles
away with the rest of the log layer. The mechanism is unaffected.

Firmware writes get snoop coverage outside this layer. Firmware runs on
Spike. Its platform hook evaluates the same table. It evaluates
shared-memory stores. It evaluates register-page device stores.

The hook stands in the riscv-isa-sim fork. The entry format mirrors
there. Its source pin is `lgpu_watch.h`. Host-originated writes are
unobservable in principle. The host sends the GPU no snoop information.

The one host-produced wait is therefore backstop-only. That wait is the
DMA wait.

## Logging: module debug flags

`blocks/common/lgpu_log.h` provides the diagnostic channels of the
model. They are its only diagnostic channels.

```c
LGPU_LOG(MODULE, fmt, ...)   /* flag-gated module diagnostics */
LGPU_ERR(fmt, ...)           /* hard-error lines: always on    */
LGPU_PERROR(msg)             /* perror, excludable              */
LGPU_AUDIT(stream, fmt, ...) /* DMA audit log: not flag-gated   */
```

Modules are BUS, TEX, SH, GEOM, RAST, BE, RT, and DMA. The style is gem5
style. `LGPU_LOG(MODULE, ...)` prints to stderr only with its flag
enabled. The enabled set parses once. Parse stands inside
`lgpu_bus_init`.

The source is `getenv("LGPU_DEBUG")`. Names are comma-separated and
case-insensitive. The name `all` enables every module. That getenv is
the only one in the model. Bus transaction tracing is BUS module
`LGPU_LOG` output.

Default state has `LGPU_DEBUG` unset. Every block module is enabled. BUS
is disabled. Ready and info lines of blocks stay visible. They are
observable behavior of the model.

An operator can opt into selectivity. The bus trace is firehose-class.
It has one line for each transaction. It stays opt-in. Any `LGPU_DEBUG`
list replaces the default in full.

An example is `LGPU_DEBUG=Sh,Tex`. An empty value silences all
`LGPU_LOG` output.

`LGPU_ERR` is the always-on sibling for hard-error lines. Cases are
usage errors, bus faults, and per-request faults. It is visible in every
normal build. Flags do not affect it. `LGPU_PERROR(msg)` is
`perror(msg)` in normal builds.

DMA audit-log writes are an always-on observability stream. They are not
diagnostics. They go through `LGPU_AUDIT`. Flags do not gate them. They
keep their file-open and write structure.

`LGPU_NO_LOG` is the compile-time total exclusion. The formal
equivalence build uses it. Under it, all four macros compile away. They
are `LGPU_LOG`, `LGPU_ERR`, `LGPU_PERROR`, and `LGPU_AUDIT`. The
LGPU_DEBUG parse also compiles out.

That parse holds the only getenv of the model. No `fprintf`, `perror`,
or `getenv` symbol is undefined in that build. The check covers every
hardware-block object with `-DLGPU_NO_LOG`. The nm tool verifies it.

## Space and permission model

Modeled spaces stand in `blocks/common/lgpu_block.h`. Top Formats
section 1 gives their sizes. Spaces are host space, GPU space, and the
register page. Permissions hold by construction. A process maps only
spaces that it can touch.

An access to an unmapped space faults at the accessor.

| process | maps |
|---|---|
| GEOM, RAST, BE, SH, TEX, RT | GPU + REG |
| Copy Engine (DMA) | HOST + GPU + REG |
| firmware (EXEC) | none. It runs on Spike. Exclusions below give the rule. |
| host SW (FE, COMP, MEM, SUBMISSION, WSI) | no bus conversion. Exclusions below give the rule. |

## Conversion rules

- **Structures:** Rings, records, and descriptor tables have no in-place
  dereference. Ring headers use field-wise access. Access uses typed
  helpers at `offsetof` positions. Records enter block-local copies with
  `lgpu_bus_read`. Local code processes them.

  `lgpu_bus_write` publishes them. `lgpu_bus_fence()` stands at each
  ordering point.
- **Block-to-block records:** Converted channels move records through
  stream calls. Top Fabric section 4 names the channels. Producers push.
  Consumers pop or pop-any. No block reads head or tail words of another
  channel.

  Other rings keep ring discipline. They are firmware and
  host-posted rings. Names are Q_GEOM, Q_RAST, Q2_GEOM, and Q2_RAST.
  Names also include Q4_SH and Q_BE/Q2_BE residue. CT and DMA complete
  the list.
- **Statistics:** Counters are `struct lgpu_stats` u64 lanes. Typed
  64-bit read-modify-write maintains them. The address form is
  `stats_base + offsetof(struct lgpu_stats, c) + 8*i`.
- **Scalars and registers:** Typed helpers carry all accesses. Raw
  dereferences do not occur. Register polls call `lgpu_bus_reg_rd()` on
  every iteration. Polls cover doorbells and status. Nothing caches a
  register value across a poll boundary.
- **memcpy and memset:** They remain on block-internal memory only.
  Examples are local structs and warp state. Buffers for staging are another example. DMA fill stage and bus copy staging are included. No
  modeled-space operand is a memcpy or memset argument.

  Modeled data moves only through primitives.
- **Guest-visible values are offsets:** SH marshals values for shader
  dereference. Examples are vertex in and out bases. Constant and SSBO
  bases are examples. The TLAS handle is an example. CS descriptor-heap
  entries and param qwords are examples.

  The published value is the GPU offset. The interpreter reaches it
  through the bus. No raw host address enters a guest register. None
  enters a GPU-space record.

## The SH interpreter seam

`blocks/sh/lp_lgpu_interp.c` routes device-memory loads and stores
through the bus. It uses its `load_mem` and `store_mem` seam. Accessors
are `lp_lgpu_bus_load` and `lp_lgpu_bus_store`. Declarations stand in
`lp_lgpu_interp.h`. The shell binds them to bus read and write on GPU
space.

Address classes stand in order.

1. **SLM aperture:** This class is core-local SRAM. The shell SLM buffer
   serves it directly. It is not bus memory. The buffer is a shell-local
   array. The GPU-space CS-SLM region has no consumer.

   It is unused backing.
2. **Declared local windows:** The param block is one window. The
   per-lane stack arena is another. Both are core-local launch state in
   the SLM class. The shell declares both windows in warp state.
   Declaration is for each warp.

   Accesses inside them serve directly. They name SH-private memory.
   They never name GPU-space data.
3. **All other addresses:** Each one is a GPU-space offset. It goes
   through the bus. No identity-map fallback exists. A guest address
   never becomes a host address by reinterpretation. An address in no
   class faults in the bus.

Instruction fetch is the window exception above. The shell grants the
program pointer at launch. The grant uses `lgpu_bus_window`.

AMOs use the same seam. The interpreter issues each lane AMO as one
atomic request. The request form is `amo_mem`. It never performs the RMW
itself. A bus-class address goes to `lp_lgpu_bus_atomic`.

The shell forwards it to `lgpu_bus_atomic`. The bus executes the RMW at
L2.

A core-local address goes to `lp_lgpu_local_atomic`. It carries the
resolved pointer. Core-local means SLM aperture or a declared local
window. The shell performs the RMW on its own memory. That action is the
SLM unit in execution.

Killed lanes issue no request. They read the current value. They lose
the side effect, as stores do.

The block interpreter copy diverges from the Mesa fork sim copy. This
seam is the cause. The file banner notes the divergence. The RT
traversal core diverges from its fork copy the same way. Its file is
`blocks/rt/lgpu_trav.c`.

Its private read helpers are bus typed reads on GPU space. Its interface
takes no base pointer.

## Exclusions and residuals

- **Firmware:** Firmware in `blocks/firmware/` has no bus conversion. It
  runs as RISC-V code on Spike. Its bus is the Spike platform. That
  platform is an mmap DRAM window. It is also a register-page device.

  Register access goes through its HAL.
- **Host software:** Host software has no bus conversion. Its trees are
  `blocks/host/` and `blocks/submission/`. It accesses its own memory
  natively. It reaches GPU space only through DMA jobs. MMIO doorbells
  are the other path.

  Its mappings enforce that rule. MEM and SUBMISSION map no GPU space at
  all. The bus models the hardware block memory system. It does not
  model the host memory system.
- **Checker tooling:** Checker tooling has no bus conversion. It stands
  in `blocks/checker/`. It includes `tex_refd` and `m1_harness.c`. It is
  testbench code, not blocks.
- **TEX sampling service:** The block sampler is LGPU-owned code that
  calculates samples. Its file is `blocks/tex/lgpu_tex_sample.c`. It
  reads texels through the bus. No window grant remains in the block.
  The fork gallivm JIT service is `lp_lgpu_tex.c`.

  It stays untouched in the fork. It serves the sim phase. It serves the
  TEX checker reference driver. The block service file diverges from the
  fork mirror by design. Its class matches the interpreter divergence.

  It matches the traveller divergence.
- **Process-private heap memory:** Heap buffers inside blocks are not
  modeled space. Malloc buffers are the example. They stay native.
