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
