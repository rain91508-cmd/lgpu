# LGPU Bus Interface

The unified bus-access API for the LGPU block model:
`blocks/common/lgpu_bus.h`, with its logging companion
`blocks/common/lgpu_log.h`. Every access a hardware block process
makes to modeled memory — the host space, the GPU space, or the
MMIO register page — goes through this one header, as a
**transaction**: the bus hands out no raw data pointers.

History: v1 of this API (the 2026-12-03 conversion) replaced 34
per-block `map_file()` copies and raw `GPU(off)` pointer
arithmetic with a checked pointer accessor (`lgpu_bus_ptr`), typed
scalar helpers, and register helpers. **v2** (this document)
removes the pointer form entirely: all data movement is
transactional and burst-limited like AXI/CHI, ordering goes
through a bus fence transaction, and diagnostics move to
gem5-style per-module debug flags. Block semantics — offsets,
polling behavior, statistics, output bytes — are unchanged (the
full M5 gate chain passes: see the v2 commit).

**Fabric stage 1** (2026-12-04) adds the stream-tunnel API to
the same header (`lgpu_bus_stream_*`, below): fixed-type FIFO
channels between block instances, programmed by the firmware
through a binding table, moving records through fabric-private
backing instead of a modeled space. It is an addition, not a
change: the transactional API above is untouched, and the full
M5 gate chain passes with the tunnels in place.

## The API

Header-only: static inline functions over per-process globals.
Exactly one translation unit per binary defines the globals by
defining `LGPU_BUS_GLOBALS` before including the header.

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

/* the atomic transaction (bus-atomic landing, 2026-12-05) */
uint64_t lgpu_bus_atomic(int space, uint64_t off, int op,
                         unsigned width, uint64_t operand);

/* ordering, validation, and the window exception */
void lgpu_bus_fence(void);
bool lgpu_bus_range_ok(int space, uint64_t off, uint64_t len);
uint8_t *lgpu_bus_window(int space, uint64_t off, uint64_t len);
```

`lgpu_bus_init` maps exactly the spaces named in the mask (the
other paths are ignored and may be NULL) and records the bases;
it also runs the one-time debug-flag parse (see Logging).

### The burst rule

`LGPU_BUS_MAX_BURST` (bytes, `#ifndef`-guarded, **default 256**)
caps a single bus transaction. `lgpu_bus_read` / `lgpu_bus_write`
validate the whole `[off, off+len)` range once, then execute any
length as a sequence of transactions of at most
`LGPU_BUS_MAX_BURST` bytes each, in order; every burst is
individually traceable under the BUS flag. `lgpu_bus_copy` moves
data between spaces burst-by-burst through a bounded staging
buffer of `LGPU_BUS_MAX_BURST` bytes — no unbounded intermediate
storage anywhere. A failed bounds check is a hard fault (message
+ abort), the codebase's style for a model bug.

Register accesses are 4-byte transactions on the REG space
through the same primitives (with the v1 alignment check kept);
inside the bus, REG bursts move byte-by-byte through a volatile
loop so doorbell/status polling semantics are preserved exactly.
Typed scalar accesses are single small transactions.

### Ordering: the bus fence

`lgpu_bus_fence()` is a full-barrier transaction: its
implementation (in the bus) performs the barrier and emits a
trace event under the BUS flag. It replaces every direct
`__sync_synchronize` in the hardware blocks one-for-one at the
same sites — ring publication (record write → fence → head
advance) and consumption (head read → fence → record read) keep
exactly the v1 ordering. No block calls `__sync_synchronize`
itself.

### The atomic transaction: `lgpu_bus_atomic`

`lgpu_bus_atomic(space, off, op, width, operand)` performs one
indivisible read-modify-write of a single naturally aligned
word (width 4 or 8) and returns the old value (bus-atomic
landing, 2026-12-05, rulings G1–G3). The ISA assigns a global
AMO's RMW to the memory system — global addresses execute at
the L2 atomic units, `.gpu` scope, "atomics live where the
data is coherent" (ISA §5.5) — so the bus performs the RMW
itself, in one place; an issuing block never splits an AMO
into a bus read and a bus write. Before this landing the SH
interpreter did exactly that split, and its correctness rested
entirely on the harness running a single SH process.

- **G1 — one generic primitive.** `op` is an
  `enum lgpu_bus_atomic_op` whose values are the RISC-V
  A-extension funct5[6:2] codes (add, swap, xor, or, and,
  signed/unsigned min/max) — the same decode the SH
  interpreter produces from the instruction, so an AMO passes
  from decoder to bus with no remapping table.
- **G2 — GPU space only.** Any other space faults, as do a bad
  width, an unaligned address, and an out-of-range one (an AMO
  is a single aligned word, never a burst). aq/rl are not
  modeled, exactly as the interpreter treats them.
- **G3 — the write snoops like a write.** After the RMW, the
  atomic runs the shared watch evaluator
  (`lgpu_watch_snoop`, address-only trips, fabric W5) over its
  word, exactly as a write burst does — the snoop domain stays
  "every GPU-side bus write", with no atomic-shaped hole.

Inside the bus the RMW is a host `__atomic` compare-exchange
loop on the mapped word: per-address, and indivisible across
the block *processes* sharing the MAP_SHARED backing, not just
across threads. Directed coverage:
`blocks/checker/bus_atomic_test.c` (every op × width against a
sequential reference; eight processes hammering adds on one
word with the exact old-value multiset checked; a live watch
trip on an atomic's write; the HOST-space fault).

### Validation without data movement: `lgpu_bus_range_ok`

`lgpu_bus_range_ok(space, off, len)` answers whether
`[off, off+len)` lies inside a mapped space. It touches no
memory. It exists for the Copy Engine's untrusted job
descriptors: DMA pre-validates every job-driven range with it
(exactly where v1 used the non-faulting `try_ptr`), keeping the
`LGPU_JOB_ERROR` contract — a bad job faults the *request*, not
the process. DMA additionally enforces its standing rule that
jobs may name the HOST and GPU spaces only, never REG.

### The window exception: `lgpu_bus_window`

One compiled-code path cannot transact per access and is the
**only** permitted use of a checked raw pointer, granted once at
setup time by `lgpu_bus_window(space, off, len)` (bounds-checked;
a failed check is a hard fault):

1. **SH shell → interpreter fetch.** The shell resolves the
   shader program pointer once at launch; the interpreter's
   instruction fetch reads through it. Fetch is compiled-code
   execution, not a guest memory access.

No other call site may use `lgpu_bus_window`; the header comment
says so, and the grep proof lists exactly this one class (four
SH sites — VS, FS, and the two compute launch paths).

The second v2 exception — the TEX shell's grant for the JIT
sampler's texture bases — closed on 2026-12-04: the block's
sampler is now a calculating sampler (plain C over the
descriptor pair), and every texel fetch is an `lgpu_bus_read`
transaction. See the audit's 2026-12-04 revision (F3).

## Stream tunnels (fabric stage 1)

The fabric stream API (governing spec:
`docs/spec/top/LGPU_Fabric_Communication_Spec.md` §3; shared definitions
in `blocks/common/lgpu_stream.h`). A **channel type** is fixed
by the architecture — one producer block type, one consumer
block type, one pinned record format, one scope, one FIFO
depth. The registry (`lgpu_stream_types`, 10 types) holds
VS_DISPATCH1 / FS_STAMP1 / FRAG1, VS_DISPATCH2 / FS_STAMP2 /
FRAG2, TEX_REQ / TEX_RESP, RT_REQ / RT_RESP — the record
formats are the existing `lgpu_*_req` / `lgpu_*_resp` structs,
unchanged. A **tunnel** is one bound instance of a type: the
firmware writes the binding table (`LGPU_GPU_OFF_TUNTAB` in
GPU space, 32-byte bindings) with `enable = 0`, completes the
set, and rings the commit doorbell (`LGPU_REG_TUN_COMMIT` — a
generation counter). Bindings are frozen while a run executes;
a tunnel's ID is its binding-table index.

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

Push blocks while the tunnel's FIFO is full and pop blocks
while it is empty (a bounded 100 µs sleep-retry inside the
call; tunnel waits keep this form — the watch unit below
covers the ring waits that remain). `pop_any` arbitrates round-robin over the
caller's inbound set — the scan starts after the last-served
tunnel — and the returned tunnel id is the record's source
identity (records carry no requester field). The `try_*` forms
exist for callers that multiplex several concerns in one loop
and cannot hard-block on one tunnel: SH's interpreter
callbacks (a full TEX_REQ parks the warp instead — blocking
there could deadlock against TEX's response push), SH's warp
scheduler (response collection interleaved with slice
execution; graphics input likewise), and the TEX/RT/BE service
loops (they poll their residue concerns alongside).

Tunnel records do **not** move through a modeled space. The
FIFOs live in fabric-private shared memory: a backing file
beside the GPU backing (`<gpu_path>.fab`), created and mapped
by the stream layer on first use — the same file-per-space
pattern as the modeled spaces, but no block can address it
through `lgpu_bus_read` / `lgpu_bus_write`; only the stream
calls reach it. The layout (header page, per-tunnel SPSC
state, fixed-stride slot areas) is pinned in `lgpu_stream.h`
because the Python supervisors drive tunnels through it
directly when they impersonate a producer or consumer, exactly
as they drove the memory rings. FIFO discipline is the rings'
SPSC discipline: head written by the producer only, tail by
the consumer only.

Activation is lazy and idempotent. Every stream call first
re-resolves the process's view if `LGPU_REG_TUN_COMMIT`
changed (`lgpu_stream_sync`): the first process to observe a
new generation claims the activation under `flock`, writing
each bound tunnel's depth/record size into the fabric state
(a rebind over live state resets the FIFO state wholesale —
bindings change only on a quiesced system); a generation of 0
means no set is active, and the try forms then report
empty/full, so a block launched against an unconfigured
fabric simply sees no tunnel traffic. Per-tunnel progress is
mirrored into GPU space (`LGPU_GPU_OFF_TUNSTAT`: cumulative
pushed/popped per tunnel, each written by its own side of the
stream calls, plus the bound type/depth from activation), so
the firmware can read tunnel occupancy through its DRAM
window — EXEC's D2 drain discipline depends on it before
posting FLUSH (fabric spec §5).

Stream transfers are traced under the BUS flag as their own
kind (`stream push` / `stream pop` lines), distinct from the
rd/wr lines: they move no modeled-space bytes. Hard errors in
the stream layer fault through `LGPU_ERR` like bus faults.
Under `LGPU_NO_LOG` the stream layer's logging compiles away
with the rest of the log layer; the mechanism is unaffected.

## Watch unit (fabric stage 2)

The fabric watch API (governing spec:
`docs/spec/top/LGPU_Fabric_Communication_Spec.md` §2; shared
definitions in `blocks/common/lgpu_watch.h`). The watch unit
snoops bus writes against a firmware-allocated table of
address ranges; a write that overlaps an enabled entry trips
it — the owner block's pending bit (in the owner's local
slot numbering) is set in the register page and its
per-block wake counter is bumped — so a block's wait returns
the trips it was waiting for instead of polling the
waited-on location itself. Entries are 32 bytes (`{owner,
slot, space, enable, base, size}`; space is a bus space id),
the table sits at `LGPU_GPU_OFF_WATCHTAB` in GPU space, and
the pool is `LGPU_WATCH_TABLE_SIZE` (32). Per-block notify
state is register-page state, not table state:
`LGPU_REG_WATCH_STAT` holds one {pending u32, wake u32} pair
per block id. SH's reallocation bound is published at
`LGPU_CFG_SH_WATCH_MAX`.

```c
void     lgpu_bus_watch_set_self(uint32_t blk);
uint32_t lgpu_bus_watch_wait(uint32_t interest_mask);
```

`lgpu_bus_watch_wait` returns pending∩interest with
implicit clear — exactly the returned bits are cleared — and
returns at once if any are already pending. Otherwise it
suspends on the caller's wake counter: the counter is
snapshotted before the pending re-check, so a trip landing
between the check and the sleep still wakes the wait (in
the process model the suspension is a bounded 50 µs
sleep-retry keyed on the counter value; the contract is the
return semantics). A return of 0 is backstop expiry
(`LGPU_WATCH_BACKSTOP_US`, 1000 µs): the block re-checks its
condition and re-waits, so correctness never depends on the
watch. An interest mask of 0 is the pure backstop form —
DMA's job-ring wait, whose producer is host software and
can hold no entry. A block names itself once with
`lgpu_bus_watch_set_self` (its own writes are masked out of
the snoop, and its notify registers are the ones its waits
read); blocks learn their slot masks from the firmware's
assignment, pinned in `lgpu_watch.h`.

The snoop sits in the bus write path: every
`lgpu_bus_write` burst, every register write, and the
destination side of every `lgpu_bus_copy` burst is
range-checked against the active table — address-only, any
overlap trips, per transaction. The notify writes
themselves go through the raw burst path so they cannot
recurse into the snoop. Activation mirrors the tunnels'
table+commit discipline (`LGPU_REG_WATCH_COMMIT` is a
generation counter; a generation of 0 means no set is
active), with one difference: the watch keeps no
fabric-private state, so there is nothing to claim under
flock — a generation change only re-reads the table into
the process's view, and notify state is never reset by
activation (a stale pending bit costs at most one spurious
immediate return; the backstop is the guarantee). Trips are
traced under the BUS flag as their own kind (`watch trip`
lines); under `LGPU_NO_LOG` the watch layer's logging
compiles away with the rest of the log layer, the mechanism
unaffected.

Firmware writes are snooped too, but not by this layer: the
firmware runs on Spike, whose platform hook evaluates the
same table on its shared-memory and register-page device
stores (the riscv-isa-sim fork; the entry format is
mirrored there with its source pinned to `lgpu_watch.h`).
Host-originated writes remain unobservable in principle —
the host sends the GPU no snoop information — which is why
the one host-produced wait (DMA's) is backstop-only by
design.

## Logging: module debug flags

`blocks/common/lgpu_log.h` provides the model's only diagnostic
channels:

```c
LGPU_LOG(MODULE, fmt, ...)   /* flag-gated module diagnostics */
LGPU_ERR(fmt, ...)           /* hard-error lines: always on    */
LGPU_PERROR(msg)             /* perror, excludable              */
LGPU_AUDIT(stream, fmt, ...) /* DMA audit log: not flag-gated   */
```

Modules are **BUS, TEX, SH, GEOM, RAST, BE, RT, DMA** (gem5
style). `LGPU_LOG(MODULE, ...)` prints to stderr only when
MODULE's flag is enabled. The enabled set is parsed **once**,
inside `lgpu_bus_init`, from `getenv("LGPU_DEBUG")`:
comma-separated module names, case-insensitive, `all` enables
everything. That getenv is the only one in the model (v1's
`LGPU_BUS_TRACE` and TEX's `LGPU_TEX_DEBUG` are gone; bus
transaction tracing is the BUS module's `LGPU_LOG` output, in the
v1 trace line format).

**Default state** (LGPU_DEBUG unset): every block module enabled,
BUS disabled. The blocks' ready/info lines were unconditional in
v1 and are part of the model's observable behavior, so they stay
visible unless the operator opts into selectivity; the bus trace
is firehose-class (one line per transaction) and stays opt-in,
as it was under `LGPU_BUS_TRACE`. Setting LGPU_DEBUG to any list
replaces the default wholesale (e.g. `LGPU_DEBUG=Sh,Tex`);
setting it empty silences all `LGPU_LOG` output.

`LGPU_ERR` is the always-on sibling for hard-error lines (usage
errors, bus faults, per-request faults): visible in every normal
build regardless of flags. `LGPU_PERROR(msg)` is `perror(msg)`
normally. DMA's audit-log writes are an always-on observability
stream, not diagnostics: they go through `LGPU_AUDIT`, are not
flag-gated, and keep their file-open/write structure from the
audit-log landing.

`LGPU_NO_LOG` remains the compile-time total exclusion for the
formal-equivalence build: under it, `LGPU_LOG` / `LGPU_ERR` /
`LGPU_PERROR` / `LGPU_AUDIT` all compile away **and** the
LGPU_DEBUG parse (the model's only getenv) is compiled out.
Verified by nm: no `fprintf`, `perror`, or `getenv` undefined
symbols in any hardware-block object built with
`-DLGPU_NO_LOG`.

## Space and permission model

The modeled spaces are the ones pinned in
`blocks/common/lgpu_block.h`: the host space (16 MiB), the GPU
space (64 MiB), and the 4 KiB register page. Permissions follow
the G1 audit, enforced by construction: a process maps only the
spaces it may touch, and an access to an unmapped space faults at
the accessor.

| process | maps |
|---|---|
| GEOM, RAST, BE, SH, TEX, RT | GPU + REG |
| Copy Engine (DMA) | HOST + GPU + REG |
| firmware (EXEC) | — (runs on Spike; see exclusions) |
| host SW (FE/COMP/MEM/SUBMISSION/WSI) | not converted (see exclusions) |

## Conversion rules

- **Structures** (rings, records, descriptor tables) are never
  dereferenced in place. Ring headers are accessed field-wise
  through the typed helpers at `offsetof` positions; records are
  read into block-local copies with `lgpu_bus_read`, processed
  locally, and published with `lgpu_bus_write`, with
  `lgpu_bus_fence()` at exactly the points the v1 code fenced.
- **Block-to-block records** on the converted channels (fabric
  spec §4) move through the stream calls, not through rings:
  producers push, consumers pop or pop-any, and no block reads
  another channel's head/tail words. The remaining rings
  (firmware/host-posted: Q_GEOM, Q_RAST, Q2_GEOM, Q2_RAST,
  Q4_SH, Q_BE/Q2_BE residue, CT, DMA) keep the ring discipline
  above.
- **Statistics** counters (`struct lgpu_stats`, u64 lanes) are
  maintained by typed 64-bit read-modify-write at
  `stats_base + offsetof(struct lgpu_stats, c) + 8*i`.
- **Scalars and registers** go through the typed helpers, never
  raw dereferences. Register polls (doorbells, status) call
  `lgpu_bus_reg_rd()` on every iteration; nothing caches a
  register value across a poll boundary.
- **memcpy/memset** remain only on block-internal memory — local
  structs, warp state, staging buffers (including the DMA fill
  stage and the bus's own copy staging). No modeled-space operand
  is ever a memcpy/memset argument; modeled data moves only
  through the primitives.
- **Guest-visible values are offsets.** Where SH marshals values
  a shader will dereference — vertex in/out bases, constant and
  SSBO bases, the TLAS handle, CS descriptor-heap entries and
  param qwords — the value published is the GPU offset, and the
  interpreter reaches it through the bus. No raw host pointer to
  GPU-space data enters a guest register or a GPU-space record.

## The SH interpreter seam

`blocks/sh/lp_lgpu_interp.c` routes its device-memory loads and
stores through the bus via its existing `load_mem`/`store_mem`
seam: the accessors it needs (`lp_lgpu_bus_load` /
`lp_lgpu_bus_store`) are declared in `lp_lgpu_interp.h` and bound
in the shell to `lgpu_bus_read` / `lgpu_bus_write` on the GPU
space. Address classes, in order:

1. **SLM aperture** — core-local SRAM; served directly from the
   shell's SLM buffer, as before. Not bus memory. (In v2 the
   buffer is a shell-local array; the GPU-space CS-SLM region has
   no remaining consumer and is unused backing.)
2. **Declared local windows** — the param block and the per-lane
   stack arena are core-local launch state (the SLM class): the
   shell declares each warp's two windows in the warp state, and
   accesses inside them are served directly. These name
   SH-private memory, never GPU-space data.
3. **Everything else** is a GPU-space offset and goes through the
   bus. The old identity-map fallback (a guest address
   reinterpreted as a host pointer) is gone; an address in none
   of these classes faults in the bus.

Instruction fetch is the window exception above: the shell
grants the program pointer via `lgpu_bus_window` at launch.

AMOs take the same seam (bus-atomic landing, 2026-12-05): the
interpreter issues each lane's AMO as one atomic request
(`amo_mem`) and never performs the RMW itself. A bus-class
address goes to `lp_lgpu_bus_atomic`, which the shell forwards
to `lgpu_bus_atomic` — the RMW is executed in the bus, at L2.
A core-local address (SLM aperture or a declared local window)
goes to `lp_lgpu_local_atomic` with the resolved pointer, and
the shell performs the RMW on its own memory — the SLM unit
executing. Killed lanes issue no request: they read the
current value and lose the side effect, like stores.

The block copy of the interpreter therefore diverges from the
Mesa fork's sim copy by this seam (as it already did by the M3
tex scoreboard); the divergence is noted in the file banner. The
RT traversal core (`blocks/rt/lgpu_trav.c`) diverges from its
fork copy the same way: its private read helpers are bus typed
reads on the GPU space and its interface takes no base pointer.

## Exclusions and residuals

- **Firmware** (`blocks/firmware/`) — not converted. It runs as
  RISC-V code on Spike; its bus is Spike's platform (the mmap
  DRAM window and the register-page device), and its register
  access already goes through its HAL.
- **Host software** (`blocks/host/`, `blocks/submission/`) — not
  converted, by decision. Host SW accesses its own memory
  natively; it reaches GPU space only through DMA jobs and MMIO
  doorbells, which its mappings already enforce (MEM and
  SUBMISSION do not map GPU space at all). The bus models the
  hardware blocks' memory system, not the host's.
- **Checker tooling** (`blocks/checker/`, incl. `tex_refd` and
  `m1_harness.c`) — testbench, not blocks; not converted.
- **The TEX sampling service** — converted 2026-12-04, by
  replacement: the block's sampler is now LGPU-owned
  calculating code (`blocks/tex/lgpu_tex_sample.c`) that reads
  texels through the bus; no window grant remains in the block.
  The fork's gallivm JIT service (`lp_lgpu_tex.c`) is untouched
  in the fork, where it serves the sim phase and the TEX
  checker's reference driver. The block's service file is a
  deliberate divergence from the fork mirror (recorded in the
  audit's 2026-12-04 revision), in the same class as the
  interpreter and traveller divergences above.
- **Process-private heap memory** (malloc'd buffers inside the
  blocks) is not modeled space and stays native.
