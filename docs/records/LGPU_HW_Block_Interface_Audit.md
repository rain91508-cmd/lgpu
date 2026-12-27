---
kind: audit
date: 2026-12-01
topic: lgpu-hw-block-interface-audit
queue-id: none
blocks: []
supersedes: []
---

# LGPU HW Block Interface + External-Call Audit

Date: 2026-12-03. Tree: lgpu master @ `0e06193` (the unified bus API
landing). Audit only — no code was modified for this report.

Revision 2026-12-03: per the user's ruling, externals called only
by the `lgpu_bus_*` implementation itself (the bus header's
mapping, fault, and trace plumbing) are excluded from SCAFFOLD
and counted as MEM-API plumbing; SCAFFOLD counts were recomputed
by per-symbol source attribution (a symbol stays SCAFFOLD for a
block only if the block's own source calls it directly). See the
classification legend.

Revision 2026-12-03 (LGPU_LOG): this revision is not audit-only —
it accompanies the code change that wraps every HW block
`fprintf` in `LGPU_LOG` (`blocks/common/lgpu_log.h`). A
formal-equivalence-checking build defines `LGPU_NO_LOG`, which
excludes all logging: the macro expands to `((void)0)` and the
resulting objects reference no `fprintf` at all (verified by
`nm -u` on every in-scope TU). `fprintf` therefore leaves the
SCAFFOLD rows below; SCAFFOLD counts and the §9 totals are
recomputed. DMA's audit-log `fopen`/`fflush` remain SCAFFOLD —
only its `fprintf` writes leave, through the same macro.

Revision 2026-12-03 (DMA audit log): the DMA block's audit log
is now excludable as a whole under `LGPU_NO_LOG`: the
`fopen`/`perror` open in `main` and the per-record `fflush`
are guarded by the same switch as the log's `LGPU_LOG`
record writes. `fopen`, `fflush`, and `perror` therefore
leave DMA's SCAFFOLD row; SCAFFOLD counts and the section 9
totals are recomputed. See F12.

Revision 2026-12-03 (bus API v2): this revision accompanies
the bus API v2 landing — the bus hands out no raw data
pointers. `lgpu_bus_ptr` / `lgpu_bus_try_ptr` are gone; all
block data movement goes through the burst-limited primitives
`lgpu_bus_read` / `lgpu_bus_write` / `lgpu_bus_copy`, the typed
helpers built on them, and `lgpu_bus_range_ok` (DMA's
non-faulting job validation). The ordering fence is now the
bus transaction `lgpu_bus_fence`, so `__sync_synchronize`
leaves every block's SCAFFOLD row (it survives only inside
the bus implementation — MEM-API plumbing). The model's only
`getenv` is now the bus's one-time `LGPU_DEBUG` parse
(gem5-style module flags in `lgpu_log.h`): TEX's own
`LGPU_TEX_DEBUG` read is gone, so `getenv` leaves TEX's
SCAFFOLD row; SH's direct `perror` calls became the
`LGPU_PERROR` log-layer macro and leave SH's row on the same
precedent as `fprintf`. MEM-API counts are recomputed per
block (the transactional surface is wider than the pointer
surface it replaces: typed helpers at four widths, the bulk
primitives, the fence, and — for TEX and SH — the
`lgpu_bus_window` setup-time grant that formalizes F3/F2).
New totals: MEM-API 97 / STREAM 2 / EMBED 42 / CONFIG 37 /
SCAFFOLD 15 = 193. Findings numbering is unchanged; F2, F3,
F4, and F11 texts are updated to the v2 forms.

Revision 2026-12-04 (calculating sampler): this revision
accompanies the code change that replaces the TEX block's
gallivm JIT sampling service with a calculating sampler
(`tex/lgpu_tex_sample.{c,h}`, LGPU-owned plain C). Hardware
cannot JIT (the user's ruling): the sampler now *computes*
from the (texture state, sampler state) pair as data,
transcribing the arithmetic of `lp_build_sample_soa_code`
for the covered set (R8G8B8A8_UNORM, 2D, REPEAT /
CLAMP_TO_EDGE, NEAREST/LINEAR filters, SAMPLE / SAMPLE_LOD /
SAMPLE_BIAS) and faulting anything outside it. With the JIT
go: all 37 CONFIG calls (TEX was all of CONFIG), the sampler
cache and its `LP_LGPU_TEX_CACHE_SIZE` bound, the service's
`pthread_mutex_lock` / `pthread_mutex_unlock` / `free`
SCAFFOLD, the shell's `lgpu_bus_window` grant (texel reads
are now `lgpu_bus_read` transactions), and the `lp_build_init`
ordering dependency. F3 and F10 are RESOLVED; recommendation
3 is landed by this change. The seam is re-pinned on LGPU
types (the pinned descriptor structs plus a per-level table),
per that recommendation. This is a deliberate divergence
from the Mesa fork for this one file: the fork keeps its JIT
service for the sim phase, and `checker/tex_refd.c` now
compiles the fork's copy directly, so the checker remains a
live gallivm oracle for the block (its 40 directed cases pass
bit-exact, and the full M5 gate suite passes). New totals:
MEM-API 96 / STREAM 2 / EMBED 45 / CONFIG 0 / SCAFFOLD 12
= 155. TEX's SCAFFOLD residue is the shell's `usleep` only.

Revision 2026-12-04 (stream tunnels): this revision
accompanies fabric stage 1 — the stream tunnels of
`docs/LGPU_Fabric_Communication_Spec.md` §3, landed as
definitions in `blocks/common/lgpu_stream.h` and a stream layer
in `lgpu_bus.h`. The firmware binds the ten channel types at
boot (table + TUN_COMMIT); the converted channels of the
fabric spec's §4 (Q_SH, Q2_SH, the TEX/RT request/response
rings, and the FRAG halves of Q_BE/Q2_BE) no longer move as
ring records in GPU space: producers push and consumers pop
fabric FIFOs in fabric-private backing, and stream transfers
are traced under the BUS flag as their own kind. The
`lgpu_bus_stream_*` entry points are classified STREAM — by
purpose, per the governing framing's clause (b); they are not
counted as MEM-API even though they live in the bus header.
STREAM thereby becomes the real inter-block mechanism: every
block process now holds STREAM calls. TEX's and RT's shells
also shed MEM-API entry points (their ring publication /
consumption, with its fence and 32-bit typed sites, is
stream-layer plumbing now): TEX 9 → 6, RT 9 → 5 at block
level. The doorbell payloads that carried a ring head + 1
(SH→BE, TEX→own, RT→own) now carry a per-post counter with the
identical sequence (F5's census is amended, not resolved).
The firmware/host-posted rings are untouched, as is the
GEOM→SH doorbell rendezvous. New totals: MEM-API 89 /
STREAM 15 / EMBED 45 / CONFIG 0 / SCAFFOLD 12 = 161.

Revision 2026-12-04 (soft-FP): this revision accompanies the
soft-FP landing — the fixed-function blocks' floating-point
datapath is now Berkeley SoftFloat (Release 3e, pinned in
`third_party/PINS.yaml`), reached through the seam in
`blocks/common/lgpu_sfp.h` (see `docs/LGPU_SoftFP_Adoption.md`).
Every native FP external in GEOM, BE, TEX, and RT is replaced
by the seam's SoftFloat entry points, classified EMBED: the FP
datapath is internal HW logic, now in its pinned form. The
seam's classification helpers (isnan / isinf / finite, sign)
are bit operations and make no calls; `fminf` / `fmaxf` are
composed in the seam from `f32_lt` and are not separate
symbols; the seam's `softfloat_roundingMode` data reference
(the init pin in each converted block process) is named here
and not counted, per the plumbing precedent. SH's interpreter
FP externals are untouched (SH is a processor; the ruling's
scope is the fixed-function blocks). New totals: MEM-API 105 /
STREAM 15 / EMBED 80 / CONFIG 0 / SCAFFOLD 5 = 205.

Revision 2026-12-05 (bus atomics): this revision accompanies
the bus-atomic landing (rulings G1–G3;
`docs/LGPU_Bus_Interface.md`). The bus gains one entry point,
`lgpu_bus_atomic` — a single indivisible read-modify-write
performed by the bus (ISA §5.5 places global AMOs at the L2
atomic units), GPU space only, its write snooping through the
shared watch evaluator exactly like a write burst. SH is its
only caller: the shell forwards the interpreter's new atomic
seam (`lp_lgpu_bus_atomic`, with `lp_lgpu_local_atomic` for
the core-local classes) to it, and the interpreter's AMO case
no longer splits an AMO into a bus read and a bus write (the
split's correctness had rested on the harness running a
single SH process). SH's MEM-API set grows by the one name;
no other block's set moves. New totals: MEM-API 106 /
STREAM 15 / EMBED 80 / CONFIG 0 / SCAFFOLD 5 = 206.

Governing framing (the user's): a HW block's interface must be
clearly defined — as call arguments, return data structures, or
external function calls. An external function call is **embedded**
into the HW implementation (it becomes internal logic) unless it is
(a) the memory API (`lgpu_bus_*`) or (b) an API that streams data in
or out to another block. This audit identifies, per HW block: its
interfaces, and every external function call, classified against
that rule.

Byte formats and per-block function lists are already documented in
`docs/LGPU_Interface_Formats.md` and
`docs/LGPU_Block_Function_Lists.md`; the bus API itself in
`docs/LGPU_Bus_Interface.md`. This audit's new material is the
**call-level** interface: process contracts, cross-TU signatures,
callback surfaces, and the classified call inventory.

## Scope

In scope (HW blocks only, `blocks/`): GEOM (`geom/lgpu_geom.c`,
`geom/lgpu_geom2.c`), RAST (`rast/lgpu_rast.c`, `rast/lgpu_rast2.c`),
BE (`be/lgpu_be.c`, `be/lgpu_be2.c`), TEX (`tex/lgpu_tex.c` shell +
`tex/lgpu_tex_sample.{c,h}` calculating sampler), RT (`rt/lgpu_rt.c` +
`rt/lgpu_trav.{c,h}`), SH (`sh/lgpu_sh.c` + `sh/lp_lgpu_interp.{c,h}`),
DMA (`dma/lgpu_dma.c`), and `blocks/common/*.h` as the format/API
source. Excluded: `blocks/host/`, `blocks/submission/`,
`blocks/firmware/`, `blocks/checker/`, `blocks/harness/` (the TEX
sampler's reference consumer, `checker/tex_refd.c`, is noted
where relevant; the sampler is audited once, under TEX).

## Method

Ground truth first: undefined symbols (`nm -u`) per translation
unit — the block objects compiled to a scratch directory with the
`blocks/Makefile` flags (`gcc -O2 -Wall -Wextra -Icommon
-ffp-contract=off`, `-Ish` / `-Irt` where the Makefile uses them),
plus the retained TEX objects in `blocks/build/`
(`lgpu_tex_main.o`, `lgpu_tex_sample.o`). Cross-checked against a
source scan of every in-scope file, so function-pointer calls,
macro/builtin calls, and compiler-inlined calls (which leave no
symbol) are not missed. Every call listed below traces to a symbol
or a source line.

Counting rules for the summary: the unit is a **distinct external
function name at source level, per block process** (union over its
TUs). Fortify aliases are normalized (`__fprintf_chk` → `fprintf`,
`__memcpy_chk` → `memcpy`; `open64`/`mmap64` in the TEX build →
`open`/`mmap`). Compiler runtime residue is excluded from the
counts: `__libc_start_main`, `__cxa_finalize`, `__gmon_start__`,
`_ITM_registerTMCloneTable`, `_ITM_deregisterTMCloneTable`,
`__stack_chk_fail`, and pure data objects (`stderr`,
`program_invocation_short_name` — the latter is a data dependency
of the bus header's fault/trace path, noted in §1). Compiler
builtins that carry datapath or ordering semantics
(`__builtin_ffs`, `__builtin_ctz`, `__builtin_popcount`,
`__sync_synchronize`) are counted, traced to source lines.

## Classification legend

- **MEM-API** — an `lgpu_bus_*` call: the memory interface. Stays
  an interface.
- **STREAM** — a call whose purpose is streaming data into or out
  of another block. (Since fabric stage 1 the class has real
  substance: the `lgpu_bus_stream_*` calls — classified here by
  purpose, not as MEM-API, though they live in the bus header —
  plus the two interpreter callbacks that *originate* SH's client
  streams, §8. The firmware/host-posted channels still move as
  bus-written rings, MEM-API. Still no block process calls
  another block process: tunnels are fabric resources bound by
  the firmware, not endpoints a block can invoke.)
- **EMBED** — becomes internal HW logic (datapath, internal data
  movement, internal cross-TU entries).
- **CONFIG** — exists only to build/configure the datapath at
  setup time; its *output* is embedded logic, but the mechanism
  itself has no HW form. The HW equivalent is named in each case.
- **SCAFFOLD** — no HW counterpart at all (logging, poll delays,
  env switches, threading primitives, block-called fatal paths):
  model scaffolding, neither embedded nor interface. Attribution
  rule (2026-12-03 revision): a symbol counts as SCAFFOLD for a
  block only if the block's own source calls it directly.
  Externals a TU references solely through `lgpu_bus.h` inlining
  are the memory API's own plumbing: they belong to MEM-API, are
  excluded from the SCAFFOLD rows, and are *not* added to the
  per-block MEM-API counts (which count distinct `lgpu_bus_*`
  entry points only).

The libc names recurring in every block's main-TU object
(`open`, `mmap`, `close`, `getenv`, `perror`, `exit`, `abort`,
`fprintf`, `usleep`) come mostly from `lgpu_bus.h` itself:
`lgpu_bus_init`'s mapping path (`open`/`mmap`/`close`, with
`perror`/`exit` on failure), the `lgpu_bus_fault` path
(`LGPU_ERR`/`abort`), and the `LGPU_DEBUG` flag parse
(`getenv`, run once from `lgpu_bus_init`). Fabric stage 1 adds
`flock`, `ftruncate`, and `fstat` to that plumbing list (the
fabric backing's open/claim path in the stream layer) — same
classification: bus plumbing, counted in no block's row.
Fabric stage 2 adds `clock_gettime` (the backstop clock
inside `lgpu_bus_watch_wait`) and the watch/stream waits'
own `usleep` calls — same classification.
Per-symbol greps of each block's own sources (the attribution
rule above) found: `open`, `mmap`, `close`, and `abort` are
bus-only in **every** block — excluded everywhere. Since the
bus v2 revision, `getenv` and `__sync_synchronize` are also
bus-only everywhere (the flag parse, and the barrier inside
`lgpu_bus_fence`), and `perror` reaches blocks only through
the `LGPU_PERROR` log-layer macro — none of the three is
counted in any block's SCAFFOLD row. `exit` is bus-only except
SH's own hard-error helpers. `usleep` (poll-loop delays) was
called directly by every block's main TU; since fabric
stage 2 it is called directly only by SH's, TEX's, and RT's
main TUs (their residual cadence sleeps — see §9) and stays
SCAFFOLD there; in the converted blocks it survives only as
bus plumbing inside the watch/stream waits. `fprintf` is called directly
nowhere in HW block code since the LGPU_LOG revision: block
stderr logging and the bus fault/trace messages go through
`LGPU_LOG` / `LGPU_ERR`, which are `fprintf`-backed in a normal
build and
excluded entirely under `LGPU_NO_LOG`, so it leaves the
SCAFFOLD rows. Each block table below lists only
its block-called SCAFFOLD names.

## 1. The common memory interface: `blocks/common/lgpu_bus.h`

Every HW block's memory interface is the bus header (v1 landed
at `0e06193`; v2 — the transactional form inventoried here —
landed 2026-12-03; full description in
`docs/LGPU_Bus_Interface.md`).
Entry points, and which blocks call them:

| Entry point | Signature (abridged) | Used by |
|---|---|---|
| `lgpu_bus_init` | `(unsigned mask, const char *host_path, const char *gpu_path, const char *reg_path)` | all block main TUs |
| `lgpu_bus_read` / `lgpu_bus_write` | `(int space, uint64_t off, void *, uint64_t len)` — the unified primitives; any length runs as ≤ `LGPU_BUS_MAX_BURST` (default 256 B) transactions | all blocks |
| `lgpu_bus_copy` | `(dst_space, dst_off, src_space, src_off, len)` — burst-by-burst through a bounded staging buffer | DMA, BE v1, BE v2 |
| `lgpu_bus_atomic` | `(int space, uint64_t off, int op, unsigned width, uint64_t operand) -> uint64_t` — one indivisible RMW of an aligned word, performed by the bus; GPU space only; snoops like a write (bus-atomic landing, 2026-12-05) | SH shell |
| `lgpu_bus_rd32` / `lgpu_bus_wr32` | `(int space, uint64_t off) -> uint32_t` / `(int space, uint64_t off, uint32_t)` | all blocks (rd64/wr64: all but DMA) |
| `lgpu_bus_reg_rd` / `lgpu_bus_reg_wr` | `(uint32_t off) -> uint32_t` / `(uint32_t off, uint32_t v)` | reg_rd: DMA, GEOM v1, GEOM v2; reg_wr: all |
| `lgpu_bus_fence` | `()` — full-barrier transaction (F11) | all blocks |
| `lgpu_bus_range_ok` | `(int space, uint64_t off, uint64_t len) -> bool` — bounds query, touches no memory | DMA only |
| `lgpu_bus_window` | `(int space, uint64_t off, uint64_t len) -> uint8_t *` — checked setup-time grant, exception-only (F2; the TEX use closed with F3) | SH shell |
| `lgpu_bus_watch_set_self` | `(uint32_t blk)` — name the caller's block id to the watch unit (its own writes masked; its notify registers) (fabric stage 2) | DMA, GEOM v1, GEOM v2, RAST v1, RAST v2, BE v1, BE v2, SH shell |
| `lgpu_bus_watch_wait` | `(uint32_t interest_mask) -> uint32_t` — pending∩interest with implicit clear; 0 on backstop expiry (fabric stage 2) | DMA (backstop form, mask 0), GEOM v1, GEOM v2, RAST v1, RAST v2, BE v1, BE v2, SH shell |

Spaces are `LGPU_BUS_HOST` / `LGPU_BUS_GPU` / `LGPU_BUS_REG`
(`lgpu_bus.h`); `lgpu_bus_init` maps exactly the spaces in its
mask, so the per-process permission set (G1) is enforced at map
time and re-checked per access. The v1 pointer accessors
(`lgpu_bus_ptr`, `lgpu_bus_try_ptr`) no longer exist: no block
holds a raw pointer into a modeled space outside the two
`lgpu_bus_window` grants. The header's own external calls (`open`, `mmap`, `close`,
`getenv` (the one `LGPU_DEBUG` parse), `perror`, `exit`, `abort`, `__sync_synchronize` (inside
`lgpu_bus_fence`), `memcpy` inside the burst path, `clock_gettime` and `usleep` (the fabric watch/stream waits' backstop and poll), and `fprintf` reached only through `LGPU_LOG` /
`LGPU_ERR`) are the
interface's implementation plumbing:
under the attribution rule they are counted as MEM-API, not
SCAFFOLD, and appear in no block's SCAFFOLD row. (Where a block's
own source also calls one of these names directly, that call is
the block's and is listed in its SCAFFOLD row; see the legend.)
The header also reads the data object
`program_invocation_short_name` for fault/trace lines.

Two register conventions are used by every block and are part of
the de-facto interface (see F5 for their documentation status):
the per-block pair at `LGPU_REG_BLOCK_DB + 8*id` (doorbell,
written by *producers*) and `+ 4` (status, written by the block
itself: `1` = ready, the request's seq / request_id = last
completed, `0xDEAD` = hard fault).

The watch unit (fabric stage 2) is the fabric's second
block. It has no process of its own: its snoop lives in the
bus write path above, its table and notify state are the
firmware-programmed GPU/register-page state pinned in
`blocks/common/lgpu_watch.h`, and its second evaluator is
the Spike platform hook (firmware writes; the entry format
is mirrored in the fork with its source pinned to
`lgpu_watch.h`). Its interface is the two watch entry
points in the table; per-block assignments are the
firmware's boot table (fabric spec §2.7).

## 2. DMA — Copy Engine (`dma/lgpu_dma.c`, single TU)

### Process interface

- argv: `lgpu_dma <host_space> <gpu_space> <regfile> <audit_log>`
  (the only HW block that takes a fourth argument, and the only
  one mapping all three spaces).
- Bus init mask: `MAP_HOST | MAP_GPU | MAP_REG` — the only process
  permitted both memory spaces (G1).
- Consumes: the DMA job ring in host space
  (`LGPU_HOST_OFF_DMA_RING`, `struct lgpu_dma_header` +
  `LGPU_DMA_N` × `struct lgpu_dma_job`, `lgpu_block.h`). Job ops:
  `COPY`, `FILL`, `CT_POST`, `CT_ACK`, and `COPY_PITCH`
  (`LGPU_DMA_COPY_PITCH`, parameters overlaid on the job's CT
  payload field as `struct lgpu_dma_pitch`, `lgpu_m4.h`).
- Produces: the job payloads themselves (copies/fills in either
  space); CT H2G ring posts in GPU space (this block is the
  single producer of the H2G head); G2H tail advances (`CT_ACK`).
- Registers: writes `LGPU_REG_DMA_STATUS` (jobs completed),
  `LGPU_REG_DMA_SEQ_ACK` (last completed seq), read-modify-writes
  `LGPU_REG_IRQ_PENDING` (sets `LGPU_IRQ_DMA`), writes its
  BLOCK_DB status slot = 1 at ready. Note: it never reads
  `LGPU_REG_DMA_DOORBELL` — the engine polls the ring header in
  memory; the doorbell register is notification for observers.
- Stats: none of its own (it writes no `lgpu_stats` slot); its
  observability channel is the audit log file (argv[4], one line
  per job) — see F12.
- Cross-TU interfaces: none (single TU).

### External calls

| Call | Class | Note |
|---|---|---|
| `lgpu_bus_init`, `lgpu_bus_copy`, `lgpu_bus_fence`, `lgpu_bus_range_ok`, `lgpu_bus_rd32`, `lgpu_bus_read`, `lgpu_bus_reg_rd`, `lgpu_bus_reg_wr`, `lgpu_bus_watch_set_self`, `lgpu_bus_watch_wait`, `lgpu_bus_wr32`, `lgpu_bus_write` | MEM-API (12) | `range_ok` + an explicit space check form the job-facing validation: job descriptors are untrusted, every job-driven range is pre-validated (a bad space/range errors the *job*, `LGPU_JOB_ERROR`, never the engine); a job can never name the register page. The copy/fill datapath itself is `lgpu_bus_copy` / `lgpu_bus_write`. The job-ring wait is the watch's backstop form (`lgpu_bus_watch_wait(0)`): the producer is host SW, so DMA holds no watch entry (fabric spec §2.7) |
| `memset` | EMBED (1) | the FILL staging buffer (block-internal; the fill itself is a bus write). The audit log's `fopen`, `fflush`, and open-failure `perror` are guarded by `LGPU_NO_LOG` together with its `LGPU_AUDIT` record writes (the whole log is excludable), so none of them is counted here (F12) |

## 3. GEOM — Geometry Front-End (`geom/lgpu_geom.c` v1, `geom/lgpu_geom2.c` v2)

### Process interface (both versions)

- argv: `lgpu_geom[2] <gpu_space> <regfile>`; bus mask
  `MAP_GPU | MAP_REG`.
- Registers: own BLOCK_DB status (1 = ready, request seq =
  completed, `0xDEAD` = fault). As a *consumer of SH*, GEOM is the
  one in-scope block that reads a peer's status register: it
  polls `BLOCK_DB + 8*LGPU_BLK_SH + 4` until it equals the
  dispatch seq (see the rendezvous below).
- Stats: `struct lgpu_stats` at `LGPU_GPU_OFF_STATS +
  128*LGPU_BLK_GEOM` (REQ/ITEMS/TILES/ERR per `lgpu_m1.h`).
- Cross-TU interfaces: none (single TU each).

### v1 (`lgpu_geom.c`, M1 formats, `lgpu_m1.h`)

- Consumes: Q_GEOM ring (`LGPU_GPU_OFF_Q_GEOM`,
  `struct lgpu_geom_req`, 128 B). Reads the shader bundle
  (`lgpu_bundle_hdr`) and the raw vertex buffer named by the
  request.
- Produces: VS input records at `LGPU_GPU_OFF_VSIN` (VF output);
  bin-arena output at the request's `arena_off` (`struct
  lgpu_setup_rec` + `struct lgpu_tile_entry[]`, SETUP/BIN); and a
  **synchronous VS dispatch to SH**: pushes an `lgpu_sh_req`
  (stage VS) onto the VS_DISPATCH1 stream tunnel (fabric stage
  1), writes SH's doorbell
  (`BLOCK_DB + 8*LGPU_BLK_SH` = seq 7), then spin-polls SH's
  status register for 7 (60000 × `usleep(100)` timeout → hard
  error). The dispatch is a call in everything but form: stream
  push (STREAM) + doorbell (MEM-API) + blocking status poll.
  Seq 7 is a GEOM-private constant (F13).

### v2 (`lgpu_geom2.c`, M2 formats, `lgpu_m2.h`)

- Consumes: Q2_GEOM ring (`LGPU_GPU_OFF_Q2_GEOM`,
  `struct lgpu_geom2_req`). Reads the bundle, the draw-state
  records (`lgpu_draw_state`; the bundle offset arrives in
  `reserved[0..1]` — F6), vertex/index buffers.
- Produces: the v2 prim arena (`LGPU_GPU_OFF_ARENA2`):
  `lgpu_setup_rec2` prim slots with tile lists and stamp-scratch
  bases, appended at the arena header's `n_prims`; VS dispatches
  to SH over the VS_DISPATCH2 stream tunnel (`lgpu_sh2_req`)
  with the same doorbell + status-poll rendezvous as v1, seqs
  from a local counter starting at 100.

### External calls (per version)

| Call | Class | Note |
|---|---|---|
| `lgpu_bus_init`, `lgpu_bus_fence`, `lgpu_bus_rd32`, `lgpu_bus_rd64`, `lgpu_bus_read`, `lgpu_bus_reg_rd`, `lgpu_bus_reg_wr`, `lgpu_bus_watch_set_self`, `lgpu_bus_watch_wait`, `lgpu_bus_wr32`, `lgpu_bus_wr64`, `lgpu_bus_write` | MEM-API (12) | reg_rd used only for the SH status poll; the input-head waits and the SH doorbell-ack rendezvous wait are `lgpu_bus_watch_wait` on the boot assignment (fabric spec §2.7; the rendezvous protocol is unchanged) |
| `lgpu_bus_stream_push` | STREAM (1) | the VS dispatch to SH (VS_DISPATCH1 at v1, VS_DISPATCH2 at v2) |
| `f32_add`, `f32_sub`, `f32_mul`, `f32_div`, `f32_mulAdd`, `f32_eq`, `f32_le`, `f32_lt`, `f32_roundToInt`, `f32_to_i32_r_minMag` | EMBED (10) | the SoftFloat seam (`lgpu_sfp.h`): viewport transform, clip test, fixed-point snap, setup coefficients — the FP datapath is Berkeley SoftFloat (IEEE-exact), no FPU |
| `memcpy`, `memset` | EMBED (2) | record marshaling (compiler-inlined in v1; `__memcpy_chk` symbol in v2) |
| `__builtin_ffs` | EMBED (1, v2 only) | clip-plane priority walk in `clip_tri` |
| `usleep` | — | no longer block-called: the poll delays left with fabric stage 2 (the waits are `lgpu_bus_watch_wait`, MEM-API); `usleep` survives only as bus plumbing inside the watch wait. Ring ordering is `lgpu_bus_fence` (MEM-API, F11); stderr logging goes through `LGPU_LOG` and is not counted |


## 4. RAST — Binning + Rasterizer (`rast/lgpu_rast.c` v1, `rast/lgpu_rast2.c` v2)

### Process interface (both versions)

- argv: `lgpu_rast[2] <gpu_space> <regfile>`; bus mask
  `MAP_GPU | MAP_REG`.
- Registers: own BLOCK_DB status (1 / seq / `0xDEAD`); writes
  SH's doorbell (`BLOCK_DB + 8*LGPU_BLK_SH` = `100 + tile_id`,
  only when the tile produced ≥ 1 stamp) — a pure notification;
  SH polls its rings, not the doorbell (F5).
- Stats: slot `LGPU_BLK_RAST` (REQ/STAMPS/ITEMS/ERR).
- Cross-TU interfaces: none.

### v1 (`lgpu_rast.c`, `lgpu_m1.h`)

- Consumes: Q_RAST ring (`LGPU_GPU_OFF_Q_RAST`,
  `struct lgpu_rast_req`) — per-tile dispatches from the
  firmware's D2 queue. Reads the prim's `lgpu_setup_rec` from the
  M1 bin arena.
- Produces: the tile's entry in the tileinfo table
  (`LGPU_GPU_OFF_TILEINFO`, `struct lgpu_tileinfo`: stamp count
  published, then state = `LGPU_TILE_OPEN`); one `lgpu_sh_req`
  (stage FS) per covered stamp into the FS_STAMP1 stream tunnel,
  carrying the interp coefficient triples and facing — the
  INTERP data stream of the partition, as tunnel records.

### v2 (`lgpu_rast2.c`, `lgpu_m2.h`)

- Consumes: Q2_RAST ring (`LGPU_GPU_OFF_Q2_RAST`,
  `struct lgpu_rast2_req`, per-(prim, tile)). Reads
  `lgpu_setup_rec2` from the prim slot, the `lgpu_draw_state`
  (scissor, depth mode), and the bundle header — reached via the
  bundle offset in the draw state's `reserved[0..1]` (F6).
- Produces: the stamp list in the prim slot's stamp scratch
  (`LGPU_ARENA2_STAMPS_OFF`: count word at +0 — the firmware's
  drain counter — records at +16); one `lgpu_sh2_req` (stage FS)
  per covered stamp into the FS_STAMP2 stream tunnel (the
  blocking push is the pacing the ring's headroom rule provided),
  with `draw_state_off` forwarded by offset and the depth flag
  derived from the draw state.

### External calls (each version)

| Call | Class | Note |
|---|---|---|
| `lgpu_bus_init`, `lgpu_bus_fence`, `lgpu_bus_rd32`, `lgpu_bus_rd64`, `lgpu_bus_read`, `lgpu_bus_reg_wr`, `lgpu_bus_watch_set_self`, `lgpu_bus_watch_wait`, `lgpu_bus_wr32`, `lgpu_bus_wr64`, `lgpu_bus_write` | MEM-API (11) | no register reads; the input-head wait is `lgpu_bus_watch_wait` on the boot assignment (fabric spec §2.7) |
| `lgpu_bus_stream_push` | STREAM (1) | the FS stamp stream to SH (FS_STAMP1 at v1, FS_STAMP2 at v2) |
| `memset` | EMBED (1) | request-record zeroing (compiler-inlined; source-traced) |
| `usleep` | — | no longer block-called: the poll delays left with fabric stage 2 (the waits are `lgpu_bus_watch_wait`, MEM-API); `usleep` survives only as bus plumbing inside the watch wait. Ring ordering is `lgpu_bus_fence` (MEM-API, F11); stderr logging goes through `LGPU_LOG` and is not counted |

## 5. BE — Render Backends (`be/lgpu_be.c` v1, `be/lgpu_be2.c` v2)

### Process interface (both versions)

- argv: `lgpu_be[2] <gpu_space> <regfile>`; bus mask
  `MAP_GPU | MAP_REG`.
- Registers: own BLOCK_DB status (1 = ready; the magic value 55
  acknowledges a CLEAR dispatch — a firmware-side convention,
  F5/F13; `0xDEAD` on bad request type).
- Stats: slot `LGPU_BLK_BE` (REQ/ITEMS/STAMPS/ERR; TILES in v2
  via FLUSH).
- Cross-TU interfaces: none.

### v1 (`lgpu_be.c`, `lgpu_m1.h`)

- Consumes: the Q_BE residue ring (`LGPU_GPU_OFF_Q_BE`,
  `struct lgpu_be_req`, 384 B) — `LGPU_BE_CLEAR` only (from the
  firmware) since fabric stage 1 — and the FRAG1 stream tunnel
  (`LGPU_BE_FRAG` from SH, one 4×4 stamp of rtwrite results).
  The residue ring is polled first each pass; whichever path
  produced a record, it is fully processed before the next look.
- Reads/writes: the resident tile buffers (`LGPU_GPU_OFF_TILEC`
  color, `LGPU_GPU_OFF_TILED` depth) and the framebuffer image
  (`LGPU_GPU_OFF_FB`); reads the tileinfo table (tile state,
  stamp counts) to decide flush: when `frags_seen` reaches
  `n_stamps`, WB flushes the tile to the framebuffer and marks
  the tile `LGPU_TILE_DONE`. ZS is pass-through at v1 (no depth
  attachment in the M1 pipeline).

### v2 (`lgpu_be2.c`, `lgpu_m2.h`)

- Consumes: the Q2_BE residue ring (`LGPU_GPU_OFF_Q2_BE`,
  `struct lgpu_be2_req`, 512 B) — `LGPU_BE2_CLEAR` and
  `LGPU_BE2_FLUSH` (the firmware's per-tile completion token)
  since fabric stage 1 — and the FRAG2 stream tunnel
  (`LGPU_BE2_FRAG`, with per-lane depth + `depth_mode`). FLUSH
  ordering is carried by EXEC's posting discipline (it posts
  FLUSH only after observing the FRAG2 tunnel drained through
  the fabric status mirror; fabric spec §5) plus the same
  residue-first, complete-before-next-look loop discipline as
  v1.
- Reads/writes: tile color/depth buffers, framebuffer, and the
  depth image (`LGPU_GPU_OFF_DEPTHIMG`); ZS depth test + write
  runs in the resident tile. No tileinfo table at v2 — completion
  is the FLUSH record + stats counters.

### External calls (each version)

| Call | Class | Note |
|---|---|---|
| `lgpu_bus_init`, `lgpu_bus_copy`, `lgpu_bus_fence`, `lgpu_bus_rd32`, `lgpu_bus_rd64`, `lgpu_bus_read`, `lgpu_bus_reg_wr`, `lgpu_bus_watch_set_self`, `lgpu_bus_watch_wait`, `lgpu_bus_wr32`, `lgpu_bus_wr64`, `lgpu_bus_write` | MEM-API (12) | the residue-ring head wait is `lgpu_bus_watch_wait` beside the FRAG try-pop (fabric spec §2.7) |
| `lgpu_bus_stream_try_pop` | STREAM (1) | the FRAG tunnel (FRAG1 at v1, FRAG2 at v2), polled beside the residue ring |
| `memcpy` | EMBED (1) | tile load/flush row movement (symbol in v1, inlined in v2) |
| `f32_lt`, `f32_mul`, `f32_roundToInt`, `f32_to_i32_r_minMag` | EMBED (4) | the SoftFloat seam: UNORM pack in `pack_unorm` (gallivm's nearest-even conversion, via the seam's round-to-int) + the depth-compare ordering (the v1 set; v2 adds the row below) |
| `f32_eq`, `f32_le` | EMBED (2, v2 only) | the seam's remaining `depth_pass` comparisons (EQUAL / LEQUAL / GEQUAL) |
| `usleep` | — | no longer block-called: the poll delays left with fabric stage 2 (the waits are `lgpu_bus_watch_wait`, MEM-API); `usleep` survives only as bus plumbing inside the watch wait. Ring ordering is `lgpu_bus_fence` (MEM-API, F11; fence sites: 3 in v1, 1 in v2); stderr logging goes through `LGPU_LOG` and is not counted |

## 6. TEX — Texture Samplers (`tex/lgpu_tex.c` shell + `tex/lgpu_tex_sample.{c,h}` sampler)

Two TUs: the block shell (`lgpu_tex.c`, built by
`tex/build_tex.sh` as plain C) and the calculating sampler
(`lgpu_tex_sample.c`, LGPU-owned). The sampler is a
transcription of the arithmetic of gallivm's
`lp_build_sample_soa_code` for the covered set (see the
2026-12-04 revision note); the fork's JIT service survives
only in the fork (sim phase) and as the checker's reference
(`checker/build_refd.py` compiles the fork's
`lp_lgpu_tex.c` directly — the reference is again an
independent implementation, not the block's own code).

### Process interface (shell)

- argv: `lgpu_tex <gpu_space> <regfile>`; bus mask
  `MAP_GPU | MAP_REG`.
- Consumes: the TEX_REQ stream tunnel (`struct lgpu_tex_req`,
  1408 B, `lgpu_m2.h` + the M3 LOAD/STORE marshaling in
  `lgpu_m3.h`). Requests are ingested into an in-flight table
  (`LGPU_TEX3_INFLIGHT` = 16) and served
  newest-first-then-round-robin; responses may complete out of
  order and are matched by `request_id`.
- Produces: the TEX_RESP stream tunnel (`struct lgpu_tex_resp`,
  1024 B).
- Reads: the image/sampler descriptor tables named per request
  (`lgpu_img_desc` 32 B, `lgpu_samp_desc` 16 B; handles are
  entry-aligned byte offsets, validated D-ISA-13-style before
  use) and texel data — all through `lgpu_bus_read`. Writes:
  texel data for `tex.store` (through `lgpu_bus_write`).
  There is no window grant in this block anymore.
- Registers: own doorbell (`BLOCK_DB + 8*LGPU_BLK_TEX` = a
  per-post response counter — the value the response ring's
  head + 1 carried before the tunnels — on each post), own
  status (1 = ready; then the last posted `request_id`).
- Stats: slot `LGPU_BLK_TEX`: REQ/ITEMS/ERR named; c[5]
  in-flight high-water, c[6] out-of-order completions, c[7]
  responses posted, c[8+funct3] per-op counts (documented across
  `lgpu_m2.h`/`lgpu_m3.h` — F7).

### Cross-TU interface: shell ↔ sampler (`lgpu_tex_sample.h`)

```c
struct lgpu_tex_level { uint64_t base_off; uint32_t row_stride, img_stride; };
struct lgpu_tex_image {
  uint8_t format, target, tiling;
  uint32_t width, height, depth;   // level 0
  uint32_t levels;                 // 1..16
  struct lgpu_tex_level level[16];
};

int lgpu_tex_sample(const struct lgpu_tex_image *img,
                    const struct lgpu_samp_desc *samp,  // pinned, lgpu_m2.h
                    unsigned funct3, unsigned aux,
                    const float *coords,   // SoA [4][8]
                    const float *lod,      // [8]
                    float *out);           // SoA [4][8]
    // 0 on success; -1 = outside the covered set (shell faults)
```

What crosses: **LGPU types only** (recommendation 3, landed).
The shell decodes the pinned descriptors into a per-(image,
sampler) cached entry and hands the sampler the level-0
dimensions, the per-level (base offset, row stride, image
stride) table, and the sampler descriptor bytes as
`lgpu_samp_desc`. The sampler derives the static sampler
state (filter/wrap/LOD-clamp configuration) from those bytes
itself, reads texels with `lgpu_bus_read` at the descriptor
offsets, and returns a status. No gallium types, no function
pointers, no compiled code, no setup-ordering precondition
(F10 closed). The covered set is pinned in
`lgpu_tex_sample.h`; GATHER and FETCH return -1 (faulted) —
they were never exercised by any gate, and the JIT's gather /
fetch machinery is deliberately not transcribed.

### External calls — shell TU (`lgpu_tex_main.o`)

| Call | Class | Note |
|---|---|---|
| `lgpu_bus_init`, `lgpu_bus_rd64`, `lgpu_bus_read`, `lgpu_bus_reg_wr`, `lgpu_bus_wr64`, `lgpu_bus_write` | MEM-API (6) | the ring-era fence/rd32/wr32 sites left with the rings — publication ordering lives inside the stream layer now (plumbing); the `lgpu_bus_window` grant is gone with the JIT (F3 closed) |
| `lgpu_bus_stream_try_pop`, `lgpu_bus_stream_try_push` | STREAM (2) | TEX_REQ ingest (try-pop into the in-flight table); TEX_RESP response post (try-push, retried by the service loop while the tunnel is full) |
| `lgpu_tex_sample` | EMBED (1) | the sampling datapath executing — a direct call into the block's own sampler TU |
| `f32_add`, `f32_div`, `f32_lt`, `f32_mul`, `f32_roundToInt`, `f32_to_i32_r_minMag`, `ui32_to_f32` | EMBED (7) | the SoftFloat seam: tex.load's unorm→float division by 255; tex.store's clamp + round-nearest pack; the NaN clamp is a bit-pattern test in the seam, not a call |
| `memcpy`, `memset`, `memcmp` | EMBED (3) | descriptor marshaling; `memcmp` is the state-cache key compare |
| `__builtin_ctz` | EMBED (1) | first-lane select in the 8-lane block packing |
| `usleep` | SCAFFOLD (1) | block-called only: poll delay; ring ordering is `lgpu_bus_fence` (MEM-API, F11); stderr logging (the `TDBG` macro — `LGPU_LOG(TEX, ...)` — ready/fault lines) goes through `LGPU_LOG` / `LGPU_ERR` and is not counted. The model's only `getenv` is the bus's `LGPU_DEBUG` parse (MEM-API plumbing) |

### External calls — sampler TU (`lgpu_tex_sample.o`)

| Call | Class | Note |
|---|---|---|
| `lgpu_bus_read` | MEM-API (1) | every texel fetch is a bus transaction on the GPU space (already in the shell's set; TEX union unchanged) |
| `f32_add`, `f32_div`, `f32_eq`, `f32_lt`, `f32_mul`, `f32_mulAdd`, `f32_roundToInt`, `f32_sub`, `f32_to_i32_r_minMag`, `i32_to_f32`, `ui32_to_f32` | EMBED (11; 4 unique beyond the shell's set) | the SoftFloat seam: the transcribed coordinate conversion (`lp_build_ifloor` / `lp_build_iround` / itrunc semantics, incl. the integer-indefinite result), `lp_build_mad` in the SoA float path, the LOD / rho arithmetic; the conversion guards and the `fast_log2` bit extraction are bit operations in the seam |
| `memcpy` | EMBED (1) | float bit extraction for the exponent helpers (already in the shell's set) |

The sampler TU has no CONFIG and no SCAFFOLD: no LLVM or
gallivm symbols, no pthread, no heap (verified by `nm -u`).
Its undefined symbols beyond the table are the bus header's
own plumbing (`abort`, `__fprintf_chk`, the bus globals),
counted as MEM-API plumbing per the legend.

## 7. RT — Ray Tracing Unit (`rt/lgpu_rt.c` shell + `rt/lgpu_trav.{c,h}` traveller)

### Process interface (shell)

- argv: `lgpu_rt <gpu_space> <regfile>`; bus mask
  `MAP_GPU | MAP_REG`.
- Consumes: the RT_REQ stream tunnel (`struct lgpu_rt_req`:
  per-lane origin/dir/tmin/tmax, flags, cull mask, TLAS offset,
  `request_id`). Ingested into an in-flight table
  (`LGPU_RT_INFLIGHT` = 16) with the TEX async discipline;
  responses may complete out of order.
- Produces: the RT_RESP stream tunnel (`struct lgpu_rt_resp`:
  per-lane `lgpu_rt_hit` + status — OK / CANDIDATE / BAD_TLAS).
- Registers: own doorbell = a per-post response counter (the
  value the response ring's head + 1 carried) per post; own
  status (1 = ready; then last posted `request_id`).
- Stats: slot `LGPU_BLK_RT`: c[0] responses posted, c[1] active
  lanes, c[2] lane hits, c[3] lane misses, c[4] fault responses,
  c[5] in-flight high-water, c[6] out-of-order completions,
  c[7]/c[8]/c[9] cumulative box tests / triangle tests /
  instance nodes (documented in `lgpu_m5.h` — F7).

### Cross-TU interface: shell ↔ traveller (`lgpu_trav.h`)

```c
struct lgpu_trav_hit {          // == struct lgpu_rt_hit layout
  uint32_t hit_word;            // [1:0]: 0 none / 1 triangle / 2 AABB; bit 8: front-face
  float t, bary_u, bary_v;
  uint32_t primitive_id, geometry_id, instance_custom_index,
           instance_node_off;
};
struct lgpu_trav_stats { uint64_t box_tests, tri_tests, instance_nodes; };

int lgpu_trav_query(uint64_t tlas,                 // GPU-space offset
                    const float origin[3], const float dir[3],
                    float tmin, float tmax,
                    uint32_t flags, uint32_t cull_mask,   // SPIR-V ray-query values
                    struct lgpu_trav_hit *out,
                    struct lgpu_trav_stats *stats);
    // returns LGPU_TRAV_OK / LGPU_TRAV_CANDIDATE / LGPU_TRAV_BAD_STACK
```

The shell enforces the layout identity with
`_Static_assert(sizeof(struct lgpu_trav_hit) ==
sizeof(struct lgpu_rt_hit))` and `memcpy`s the traveller's
record into the response. The traveller is a pure function of
its arguments plus GPU-space reads: every AS read goes through
its internal `rd32`/`rd64`/`rdf` wrappers over
`lgpu_bus_rd32` / `lgpu_bus_rd64` (`LGPU_BUS_GPU`) — the
traveller TU is the one block TU that calls the typed bus
accessors directly and touches no other bus entry point (its
only undefined bus references are the `lgpu_bus_base` /
`lgpu_bus_len` globals behind the inlines).
One format duplication lives here: the BVH node-type constants
are re-defined in `lgpu_trav.c` instead of taken from
`lgpu_m5.h`, deliberately, to keep the file self-contained for
the fork copy (F9).

### External calls

| Call | TU | Class | Note |
|---|---|---|---|
| `lgpu_bus_init`, `lgpu_bus_rd64`, `lgpu_bus_reg_wr`, `lgpu_bus_wr64` | shell | MEM-API (4) | the ring-era fence/read/typed sites left with the rings (stream-layer plumbing now) |
| `lgpu_bus_stream_try_pop`, `lgpu_bus_stream_try_push` | shell | STREAM (2) | RT_REQ ingest (try-pop into the in-flight table); RT_RESP response post (try-push, retried while the tunnel is full) |
| `lgpu_bus_rd32`, `lgpu_bus_rd64` | traveller | MEM-API (2) | all AS fetch (rd64 is in the shell's set, rd32 is the traveller's alone; block-level MEM-API union is 5) |
| `lgpu_trav_query` | shell→trav | EMBED (1) | internal cross-TU entry; the traveller core is the RT datapath |
| `f32_add`, `f32_div`, `f32_eq`, `f32_le`, `f32_lt`, `f32_mul`, `f32_sub` | traveller | EMBED (7) | the SoftFloat seam: the whole traversal datapath (slab test, watertight triangle test, instance transforms); `fminf` / `fmaxf` are composed in the seam from `f32_lt` + bit classification, not separate calls |
| `memcpy`, `memset` | both | EMBED (2) | hit-record copy; request/response zeroing |
| `usleep` | shell | SCAFFOLD (1) | block-called only: poll delay; ring ordering is `lgpu_bus_fence` (MEM-API, F11); stderr logging goes through `LGPU_LOG` and is not counted. The traveller TU contributes no SCAFFOLD — its `abort` undefined (and, in a normal build, the `fprintf` behind `LGPU_LOG`) comes from the bus fault path inlined from `lgpu_bus.h` (MEM-API plumbing; absent under `LGPU_NO_LOG`) |

## 8. SH — Shader Array (`sh/lgpu_sh.c` shell + `sh/lp_lgpu_interp.{c,h}` interpreter)

Two TUs: the block shell and the Xlgpu warp interpreter
(extracted from the Mesa fork at M1; the block copy has since
diverged by the M3 scoreboard and the bus seam). This is the
only HW block whose internal interface is a callback surface.
(Since fabric stage 1 every block process holds STREAM-class
calls — the stream API; SH remains the only one whose streams
*originate* in a callback, below.)

### Process interface (shell)

- argv: `lgpu_sh <gpu_space> <regfile>`; bus mask
  `MAP_GPU | MAP_REG`.
- Consumes: the VS_DISPATCH1 / FS_STAMP1 tunnels
  (`struct lgpu_sh_req` — v1 dispatches from GEOM/RAST) and the
  VS_DISPATCH2 / FS_STAMP2 tunnels (`struct lgpu_sh2_req` — v2
  dispatches), each generation's pair drained by one pop-any;
  and the Q4_SH ring (`LGPU_GPU_OFF_Q4_SH`,
  `struct lgpu_sh4_req` — CS workgroups from the firmware; a
  memory ring still). Service priority per pass: v2 scheduler,
  then CS, then v1.
- Produces: the FRAG1 tunnel (`lgpu_be_req`, v1) and the FRAG2
  tunnel (`lgpu_be2_req`, v2) — fragment results to BE; the
  TEX_REQ tunnel (tex requests, as TEX's client) and the
  RT_REQ tunnel (trace requests, as RT's client); VS output
  records at the dispatch's `out_off`;
  the SHDBG directed-stamp dump (`LGPU_GPU_OFF_SHDBG`); the CS
  descriptor heap (`LGPU_GPU_OFF_CS_HEAP`); and the core-local
  CS SLM buffer (shell-private since bus v2, zeroed at
  workgroup launch — the GPU-space CS-SLM region has no
  remaining consumer).
- Consumes (as client): the TEX_RESP and RT_RESP tunnels,
  drained together by one pop-any in the scheduler (the
  returned tunnel id routes each record); responses are
  matched to resident warps by `request_id` and installed into
  the warp state between interpreter slices.
- Registers: own BLOCK_DB status (1 = ready; last completed
  dispatch seq; `0xDEAD` = hard error); doorbell writes to BE
  (a per-post counter per FRAG post — the value the FRAG
  rings' head + 1 carried), TEX (request_id per tex post), RT
  (request_id per trace post).
- Stats: slot `LGPU_BLK_SH` — named REQ/ITEMS/WARPS/ERR plus
  c[8] tex sends, c[9] scoreboard parks, c[10] tex outstanding
  high-water, c[11] drain parks, c[12] queue-full parks, c[13]
  slices, c[14] slices-while-parked, c[15] dropped response
  lanes (documented in `lgpu_m3.h`); plus two dedicated
  structures written in GPU space: `struct lgpu_cs_stat`
  (`LGPU_GPU_OFF_CS_STAT`: warps/slices/barriers/wg_done — the
  firmware's CS drain counter is `wg_done`) and
  `struct lgpu_m5_stat` (`LGPU_GPU_OFF_M5STAT`: trace sends /
  parks / high-water / full parks / slices-while-parked).

### Cross-TU interface: shell ↔ interpreter (`lp_lgpu_interp.h`)

Run entry points (the interpreter owns no state between calls
except what `lp_lgpu_warp_state` carries):

```c
int lp_lgpu_warp_run(struct lp_lgpu_warp_state *w,
                     const uint32_t *prog, unsigned prog_words);
    // to completion; bar.wg counts as immediately complete;
    // 0 ok, -1 fault (fault_pc/fault_word in the state)

int lp_lgpu_warp_run_slice(struct lp_lgpu_warp_state *w,
                           const uint32_t *prog, unsigned prog_words);
    // resumable: LP_LGPU_RUN_DONE / LP_LGPU_RUN_BARRIER /
    // LP_LGPU_RUN_TEXWAIT (+ exec_park_cause: SCORE / DRAIN / FULL)
```

The state structure (`struct lp_lgpu_warp_state`, ~the whole
interface) carries in: both register files, initial masks, the
callback table below, SLM pointer + size, the two declared local
windows (param block, stack arena — address + size), interp
coefficient pointers + channel count, pixel coordinates; and
carries out: `rt_color[8][32][4]` + `rt_written[]` masks,
`depth_value[]` + `depth_written`, scoreboard state
(`pend_f`/`pend_x`, `tex_out_loads`/`tex_out_stores`,
`trace_out`), saved execution state for resumption, and fault
reporting. The shell reads the outputs directly from the
structure after/between runs — the structure *is* the return
data structure.

Callback surface provided by the shell (function pointers +
opaque, installed per launch):

```c
typedef bool (*lp_lgpu_csr_read_fn)(void *opaque, unsigned lane,
                                    uint32_t csr, uint64_t *value);
    // shell: sh_csr_read (graphics) / sh4_csr_read (CS);
    // false = unimplemented CSR, interpreter faults

typedef int (*lp_lgpu_tex_fn)(void *opaque,
                              struct lp_lgpu_warp_state *w,
                              const struct lp_lgpu_tex_op *op);
    // op: funct3, aux, group_base, rs1, rs2, rd, active/dead/exited
    // returns LP_LGPU_TEXCB_FAULT / SYNC / ASYNC / FULL
    // shell: sh3_tex_op (v2 path); NULL on v1 and CS paths
    // (a tex send then faults the warp — deliberate)

typedef int (*lp_lgpu_trace_fn)(void *opaque,
                                struct lp_lgpu_warp_state *w,
                                const struct lp_lgpu_trace_op *op);
    // op: group_base, rs1 (TLAS handle), rs2 (packed flags/cull),
    // active/dead/exited; same TEXCB_* return codes
    // shell: sh5_trace_op

uint64_t lp_lgpu_bus_load(uint64_t addr, unsigned size);
void     lp_lgpu_bus_store(uint64_t addr, uint64_t value, unsigned size);
    // the interpreter's memory seam, implemented by the shell
    // over lgpu_bus_read / lgpu_bus_write (GPU space)

uint64_t lp_lgpu_bus_atomic(uint64_t addr, unsigned amo_op,
                            unsigned size, uint64_t operand);
uint64_t lp_lgpu_local_atomic(uint8_t *ptr, unsigned amo_op,
                              unsigned size, uint64_t operand);
    // the atomic seam (bus-atomic landing, 2026-12-05): the
    // interpreter issues each AMO as one request and never
    // performs the RMW; bus_atomic forwards to
    // lgpu_bus_atomic (the bus executes, at L2), local_atomic
    // performs the RMW on a core-local pointer the shell
    // resolved (the SLM unit executes)
```

How the interpreter routes a guest access (`load_mem` /
`store_mem` in `lp_lgpu_interp.c`): (1) the SLM aperture
(`0xFFFE_0000_0000 + [0, slm_size)`) → direct pointer into the
shell-provided SLM buffer; (2) an address inside a declared
local window (param block / stack arena) → the address *is* the
shell's host pointer, dereferenced directly; (3) anything else
→ a GPU-space offset through `lp_lgpu_bus_load` /
`lp_lgpu_bus_store`. Classes (1) and (2) are the documented
core-local classes (see F4); class (3) is MEM-API. Instruction
fetch is *not* routed: the run loop dereferences
`prog[pc / 4]` through the pointer the shell grants via
`lgpu_bus_window` at launch (F2). AMOs route by the same
classes through the atomic seam: classes (1)/(2) to
`lp_lgpu_local_atomic` on the resolved pointer, class (3) to
`lp_lgpu_bus_atomic` — one request per lane, the RMW executed
on the memory side in both cases.

The tex/trace callbacks are the model's originating STREAM
calls: each marshals the warp's op into the pinned request
record (`lgpu_tex_req` / `lgpu_rt_req`), pushes it onto the
target block's request tunnel (the try form — a full tunnel
parks the warp with nothing posted), rings the doorbell, and
returns ASYNC; the response stream returns through the
response tunnels and the shell's install functions
(`sh3_install_response`, `sh5_install_response`), which write
results into the warp state's register files and clear
scoreboard bits. The callback is the stream's *origin*; since
fabric stage 1 the transport itself is the fabric's stream API
(STREAM), not MEM-API ring writes.

### External calls

| Call | TU | Class | Note |
|---|---|---|---|
| `lgpu_bus_atomic`, `lgpu_bus_init`, `lgpu_bus_fence`, `lgpu_bus_rd32`, `lgpu_bus_rd64`, `lgpu_bus_read`, `lgpu_bus_reg_wr`, `lgpu_bus_watch_set_self`, `lgpu_bus_watch_wait`, `lgpu_bus_window`, `lgpu_bus_wr32`, `lgpu_bus_wr64`, `lgpu_bus_write` | shell | MEM-API (13) | read/write appear as the `lp_lgpu_bus_load`/`store` definitions; `lgpu_bus_window` is the setup-time grant for the interpreter's program pointer (F2); `lgpu_bus_atomic` is the AMO seam's forward (bus-atomic landing) |
| `lp_lgpu_bus_load`, `lp_lgpu_bus_store`, `lp_lgpu_bus_atomic`, `lp_lgpu_local_atomic` | interp (undefined) → shell (definition) | MEM-API (the seam) | counted at block level in the 5 above |
| tex callback (`sh3_tex_op` via `lp_lgpu_tex_fn`) | interp→shell | STREAM (1) | originates the SH→TEX request stream |
| trace callback (`sh5_trace_op` via `lp_lgpu_trace_fn`) | interp→shell | STREAM (1) | originates the SH→RT request stream |
| `lgpu_bus_stream_push`, `lgpu_bus_stream_try_push`, `lgpu_bus_stream_try_pop_any` | shell | STREAM (3) | FRAG posts (blocking push, FRAG1/FRAG2); tex/trace sends (try-push, from the callbacks); response collection and graphics input (try-pop-any over the tunnel pairs) |
| `lp_lgpu_warp_run`, `lp_lgpu_warp_run_slice` | shell→interp | EMBED (2) | internal cross-TU entries; the interpreter core is the SH datapath |
| CSR provider (`sh_csr_read` / `sh4_csr_read` via `lp_lgpu_csr_read_fn`) | interp→shell | EMBED (1) | SH-internal state (identity/position CSRs), not a stream to another block |
| `fma`, `fmaf`, `sqrt`, `sqrtf`, `nearbyint`, `nearbyintf`, `ceil`, `floor` | interp | EMBED (8) | FPU/SFU datapath: FMA and fsqrt instructions; the `lgpu_sfu_*` D-ISA-12 algorithms are built from `fmaf`/`nearbyintf`; `ceil`/`floor`/`nearbyint` implement fcvt rounding modes (`floor` source-traced, compiler-inlined) |
| `memcpy`, `memset` | both | EMBED (2) | marshaling, state zeroing |
| `__builtin_popcount` | shell | EMBED (1) | dropped-lane accounting at response install (`__popcountdi2` is its runtime form in the object) |
| `aligned_alloc` | shell | SCAFFOLD (1) | per-lane stack arenas (host allocation of core-local launch state) |
| `exit`, `usleep` | shell | SCAFFOLD (2) | block-called only: `exit` in the shell's own fatal paths (`sh3_hard_error` / `sh4_hard_error`); the scheduler's no-progress cadence sleep (the compute-input wait is a watch wait since fabric stage 2); ring ordering is `lgpu_bus_fence` (MEM-API, F11; 12 sites). The fatal paths' `perror` calls go through the `LGPU_PERROR` log-layer macro and are not counted (the `fprintf` precedent); fault/hard-error stderr logging goes through `LGPU_LOG` / `LGPU_ERR` and is not counted |


## 9. Consolidated classification summary

Distinct external call names per block process, by class
(counting rules in §Method). Per-block detail in §§2–8.

| Block process | MEM-API | STREAM | EMBED | CONFIG | SCAFFOLD | Total |
|---|---:|---:|---:|---:|---:|---:|
| DMA (`lgpu_dma`) | 12 | 0 | 1 | 0 | 0 | 13 |
| GEOM v1 (`lgpu_geom`) | 12 | 1 | 12 | 0 | 0 | 25 |
| GEOM v2 (`lgpu_geom2`) | 12 | 1 | 13 | 0 | 0 | 26 |
| RAST v1 (`lgpu_rast`) | 11 | 1 | 1 | 0 | 0 | 13 |
| RAST v2 (`lgpu_rast2`) | 11 | 1 | 1 | 0 | 0 | 13 |
| BE v1 (`lgpu_be`) | 12 | 1 | 5 | 0 | 0 | 18 |
| BE v2 (`lgpu_be2`) | 12 | 1 | 7 | 0 | 0 | 20 |
| TEX (`lgpu_tex`: shell + sampler) | 6 | 2 | 16 | 0 | 1 | 25 |
| RT (`lgpu_rt`: shell + traveller) | 5 | 2 | 10 | 0 | 1 | 18 |
| SH (`lgpu_sh`: shell + interpreter) | 13 | 5 | 14 | 0 | 3 | 35 |
| **Total** | **106** | **15** | **80** | **0** | **5** | **206** |

Reading of the table:

- The memory interface is genuinely unified: every block's
  modeled-memory traffic goes through `lgpu_bus_*`, and no
  block holds a raw pointer into a modeled space outside the
  one remaining `lgpu_bus_window` grant (F2; TEX's closed
  with F3). The per-block MEM-API
  sets grew under v2 (9–10 entry points, from 3–5): the single
  pointer accessor was replaced by the typed helpers at four
  widths, the bulk primitives, and the fence — one header, a
  wider but uniform transactional surface. (Stage 1 narrowed
  two sets again — TEX 6, RT 5: their shells no longer
  publish/consume rings directly, so the fence and the 32-bit
  typed helpers left their sets; that work is stream-layer
  plumbing now.) Stage 2 added the two watch entry points
  to every waiting block's set (all but TEX/RT, which wait
  on tunnels only).
- STREAM is now the real inter-block mechanism (fabric stage
  1): the converted channels move as `lgpu_bus_stream_*`
  transfers over fabric FIFOs, and every block process holds
  STREAM calls — producers push, services try-push/try-pop,
  SH additionally arbitrates with pop-any. The two interpreter
  callbacks remain the only stream *origins* inside a block.
  Still no block process calls another block process: tunnels
  are fabric resources, bound by the firmware.
- CONFIG is now zero (2026-12-04): it was entirely TEX's
  gallivm/LLVM JIT machinery (37 of 37), and it left with the
  JIT. What every block computes is in its source (EMBED) or
  transacted through the bus (MEM-API).
- SCAFFOLD (5), after the 2026-12-03 attribution, LGPU_LOG,
  DMA audit-log, and bus-v2 revisions, counts only block-called
  names. Fabric stage 2 removed the largest piece: the
  `usleep` poll delay is no longer block-called in DMA, GEOM,
  RAST, or BE — their waits are `lgpu_bus_watch_wait`
  (MEM-API), and the sleep inside it is bus plumbing. What
  remains is one cadence `usleep` each in SH (scheduler
  no-progress), TEX, and RT (service loops — tunnel waits,
  no watch entries), plus SH's `exit` fatal path and
  `aligned_alloc` (the TEX service's mutex pair + `free`
  left with the JIT). Ring ordering left
  SCAFFOLD with bus v2: it is the `lgpu_bus_fence` transaction
  (MEM-API; F11). `fprintf`
  logging is wrapped in `LGPU_LOG` and excluded under
  `LGPU_NO_LOG`, so it is counted nowhere; DMA's audit log is
  excludable as a whole under the same switch (F12). The bus header's own
  SCAFFOLD is no longer the largest class.

## 10. Findings

### Bus bypasses (data crossing a boundary without `lgpu_bus_*`)

- **F3 — JIT sampler texel reads — RESOLVED 2026-12-04.**
  The calculating sampler (§6) reads every texel through
  `lgpu_bus_read`; the window grant is deleted. The original
  finding read: the TEX
  shell programs `lp_jit_texture.base =
  lgpu_bus_window(LGPU_BUS_GPU, img0->base_va, 1)` (plus per-level
  strides/offsets) into the resources struct; the JIT-compiled
  sampler then dereferences that raw host pointer for every
  texel fetch. Since bus v2 the pointer is *granted* through
  the bus's checked window exception — window exception (i),
  the sanctioned form of this bypass (so the base is validated
  once) — but no sampled read
  or its address arithmetic passes through the bus. This is the
  residual recorded in `docs/LGPU_Bus_Interface.md`; it is
  unavoidable while the datapath is JIT-compiled gallivm code,
  and it disappears when the sampler becomes fixed logic
  reading through the bus (or its CL/RTL equivalent).
- **F2 — SH instruction fetch.** The interpreter's run loop
  fetches `prog[pc / 4]` through the `const uint32_t *prog`
  the shell grants via `lgpu_bus_window` at launch (all three
  launch paths: v1, v2 scheduler, CS) — window exception (ii)
  of the v2 API. Data loads/stores from
  the same warp go through the bus; fetch does not. The bus doc
  takes the position that "fetch itself is not a guest memory
  access"; under this audit's framing it is still a
  boundary-crossing read that no per-access interface defines —
  the program window is now at least a named, checked bus
  grant rather than an ad-hoc pointer. Flagged as an implicit
  interface, not a defect.
- **F4 — interpreter local classes.** SLM-aperture accesses and
  accesses inside the two declared local windows (param block,
  stack arena) are served by direct pointer dereference inside
  the interpreter, by design (core-local state, documented in
  `lp_lgpu_interp.h` and the bus doc). Two consequences worth
  recording: (a) RESOLVED at bus v2 for CS workgroups: the
  "SLM buffer" is now a shell-local array handed to the
  interpreter as `w->slm`, so CS SLM traffic is core-local in
  fact, not just in name; the GPU-space region
  (`LGPU_GPU_OFF_CS_SLM`) has no remaining consumer and is
  unused backing. (b) guest registers a0/sp carry *host
  pointers* for the param block and stack arena — the only
  pointer-form guest values left in the model (F14).

### Implicit / undocumented interfaces

- **F1 — dead interface surface in the warp state.** The shell
  sets `w->tex_img_table`, `w->tex_img_table_bytes`,
  `w->tex_samp_table`, `w->tex_samp_table_bytes` at every FS
  launch (`lgpu_sh.c`), and `lp_lgpu_interp.h` documents them
  as "resident descriptor tables the callback validates handles
  against" — but the block-copy interpreter never reads them
  (grep-verified: no use in `lp_lgpu_interp.c`). Handle
  validation in fact happens in TEX. The fields are vestigial
  from the sim form, where the in-process callback did
  validate. An interface field that is written, documented,
  and unused is worse than an absent one: a CL/RTL porter
  would implement validation in the wrong block. (Bus v2
  update: the shell no longer writes the four fields at all —
  the assignments were removed in the transactional
  conversion, since the block interpreter provably never reads
  them. The header fields themselves remain as dead surface
  in `lp_lgpu_warp_state`; removing them is a fork-coordinated
  header change, still owed.)
- **F5 — doorbell payload semantics are unpinned.**
  `lgpu_block.h` defines the per-block register pair only as
  "{doorbell, status} u32 pairs". The payload conventions live
  in producer code and differ per pair: GEOM→SH doorbell =
  dispatch seq (constant 7 at v1; a counter from 100 at v2);
  RAST→SH = `100 + tile_id`, written only for non-empty tiles;
  SH→BE = FRAG-ring head + 1 (a per-post counter carrying the
  same sequence since fabric stage 1); TEX→own = response
  head + 1 (likewise a per-post counter since stage 1);
  SH→TEX / SH→RT = the request_id; TEX/RT status =
  last posted request_id; BE status = 55 to acknowledge CLEAR.
  No in-scope block ever *reads* a doorbell (GEOM reads SH's
  *status*); the doorbells are notifications whose only
  consumers are the firmware and the harness. The status side
  is better behaved (1 / seq / 0xDEAD everywhere) but equally
  unpinned.
- **F6 — interfaces smuggled through `reserved` fields.** Four
  live payloads ride fields named `reserved` in pinned structs:
  (1) `lgpu_draw_state.reserved[0..1]` = the bundle GPU offset
  (consumed by GEOM2, RAST2, SH; documented in an `lgpu_m2.h`
  comment); (2) `lgpu_bundle_hdr.reserved[0..1]` = tex-slot
  record count / byte offset (with accessor macros
  `LGPU_BUNDLE_NTEXSLOTS` / `LGPU_BUNDLE_TEXSLOTS_OFF` — the
  most formal of the four); (3) `lgpu_cs_desc.reserved[0..1]` =
  the M5 push-extension GPU offset (read by SH via
  `memcpy(&poff, d->reserved, 8)` when `reserved0`'s
  `LGPU_M5_DESC_PUSH_EXT` bit is set); (4)
  `lgpu_draw_state.reserved[2]` = flag bits (`LGPU_M3_DS_CONST`,
  `LGPU_M5_DS_RT`) that gate two extension records stacked
  after the draw state in milestone order — the record layout
  at `draw_state_off` is determined by flag bits plus a
  stacking convention stated in SH's code comments and the
  m3/m5 headers. Each is documented *somewhere*; none is a
  named field in the pinned format.
- **F7 — stats indices are a fragmented convention.** The
  shared `struct lgpu_stats { uint64_t c[16]; }` gets named
  slots 0–5 in `lgpu_m1.h` (REQ/ITEMS/WARPS/TILES/ERR/STAMPS),
  but the names are per-block in effect and are silently
  overridden: RT's c[2]/c[3] are lane hits/misses (not
  WARPS/TILES), TEX's and RT's c[5] are in-flight high-waters
  (not STAMPS). The full dictionary is spread across four
  headers (m1 names; m2's c[8+funct3]; m3's SH c[8..15] and TEX
  c[5..7]; m5's RT c[0..9]) and must be assembled by the
  reader. The M5 additions (`lgpu_cs_stat`, `lgpu_m5_stat`)
  show the better pattern: named structs.
- **F8 — TEX op encodings live in SH's directory.** The
  `LGPU_TEX_F3_*` / `LGPU_TEX_AUX_*` constants that define the
  TEX request funct3 space are defined in `sh/lgpu_enc.h` (the
  Xlgpu encoding header), and the TEX shell includes
  `../sh/lgpu_enc.h`. The encodings are ISA-level constants;
  the dependency direction (TEX → SH's header) is an artifact
  of where they were first pinned.
- **F9 — duplicated BVH format constants.** `lgpu_trav.c`
  re-defines the Lavapipe BVH node-type constants that
  `lgpu_m5.h` also pins, deliberately, to stay self-contained
  for the fork copy (stated in the traveller's header). Two
  definitions of one format, kept in agreement by hand.
- **F10 — TEX service ordering dependency via a global —
  RESOLVED 2026-12-04.** The calculating sampler has no
  gallivm state and no init call; the dependency left with
  the JIT. The original finding read:
  `lp_lgpu_tex_vector_length()` (and every JIT build) depends
  on the gallivm global `lp_native_vector_width`, valid only
  after the shell's one `lp_build_init()` call. Nothing in
  `lp_lgpu_tex.h` states the precondition; the shell enforces
  it only by faulting when the length reads ≠ 8.
- **F13 — the GEOM→SH rendezvous is an unpinned protocol.**
  GEOM's VS dispatch is a blocking remote call assembled from a
  ring write, a doorbell write, and a status poll with a
  6-second timeout and magic seq values (7 at v1; ≥ 100 at
  v2; RAST's doorbells live in the same 100+ namespace as
  `100 + tile_id`). The seq namespaces (1 = ready, 7 = v1 VS,
  100+ = v2/tile) are conventions distributed across three
  blocks' sources. It works because there is exactly one
  producer per ring; the protocol itself is defined nowhere.
- **F14 — local windows are host pointers.** The interpreter's
  param-block and stack-arena windows are identified by the
  shell's host addresses, and those addresses are loaded into
  guest registers (a0, sp). Documented and deliberate (the bus
  doc's core-local class), but the interface is stated in
  host-process terms; a CL/RTL stage needs the windows as
  address *ranges in a defined space* (param SRAM, stack SRAM),
  not as pointer identity.

### Non-fitting calls

- **F11 — `lgpu_bus_fence` (every block; 1–12 sites each).**
  The ordering primitive that makes the shared-memory ring
  protocol correct (publish payload, fence, advance head). At
  bus v1 this was a direct `__sync_synchronize` in every block,
  classified SCAFFOLD because it fit nowhere cleanly; at v2 it
  is the bus transaction `lgpu_bus_fence` (MEM-API), and the
  barrier itself survives only inside the bus implementation.
  The finding's substance is unchanged: the fence has no HW
  counterpart because in HW the ordering *is* the
  interconnect's contract. Its call sites mark exactly the
  places where the model's transport
  (shared memory + polling) substitutes for a bus protocol;
  the CL stage will have to replace each site with an explicit
  ordering/visibility rule.
- **F12 -- DMA's audit log.** The log as a whole is now
  excludable under `LGPU_NO_LOG` (the `fopen`/`perror` open
  and the per-record `fflush` are guarded by the same switch
  as its `LGPU_LOG` record writes), so none of its calls is
  counted in DMA's SCAFFOLD row. But the log is a *stream out of the block* that the harness gate
  consumes as the cross-space traffic proof — functionally an
  interface to the testbench. It is the DMA block's only
  observability channel (it has no stats slot). Flagged so the
  CL/RTL stage decides consciously whether an audit/trace
  stream is a defined observability interface or remains
  testbench scaffolding.
- The TEX service's `free` sits between CONFIG and SCAFFOLD
  (it disposes of a CONFIG artifact); counted SCAFFOLD, noted
  here.

## 11. Recommendations — interfaces to formally define before CL/RTL

In priority order:

1. **Pin the doorbell/status protocol** (F5, F13): per
   block-pair payload semantics for the doorbell word, the
   status values (ready / seq / 0xDEAD), and the seq
   namespaces — one section in the interface-formats doc,
   sourced from the producer code inventoried here. The
   GEOM→SH blocking rendezvous should be named as the
   synchronous-dispatch pattern it is.
2. **Promote the four reserved-field payloads to named
   fields** (F6) in `lgpu_m2.h` / `lgpu_m5.h` at the next
   format revision: draw-state bundle offset, bundle tex-slot
   count/offset, CS-desc push-extension offset, and the
   draw-state extension-record stacking rule.
3. **Re-pin the TEX shell↔service boundary on LGPU types**
   (F3, F10, §6) — LANDED 2026-12-04 with the calculating
   sampler (§6): the seam is the pinned descriptor set plus a
   per-level table, the init precondition is gone, and texel
   fetch reaches memory through the bus. The original text:
   the de-facto sampler parameter set is the
   fields of `lp_static_texture_state` /
   `lp_static_sampler_state` / `lp_jit_texture` that the shell
   actually fills. Extract that list as the pinned "sampler
   state" interface (the HW sampler's descriptor-parameter
   set), state the `lp_build_init` precondition or eliminate
   it, and define how texel fetch reaches memory once the JIT
   is gone.
4. **Define the SH internal interface as a spec** (§8, F1,
   F2, F14): `lp_lgpu_interp.h` already is the de-facto
   contract — promote it: remove or use the dead descriptor
   table fields (F1; the shell-side writes are already gone at
   bus v2); decide the fetch interface for CL (the v2 model
   declares it as the `lgpu_bus_window` program grant beside
   the
   SLM/param/stack local classes — the CL form of that grant
   is the open decision); restate the local windows
   as address ranges in defined core-local spaces rather than
   host pointers.
5. **One stats dictionary** (F7): a single table of per-block
   `lgpu_stats` index assignments (assembled from m1/m2/m3/m5
   as inventoried here), or migration of the remaining
   indexed counters to named structs on the `lgpu_m5_stat`
   pattern.
6. **Move the TEX funct3/aux encodings** (F8) to
   `blocks/common/` (or `isa/`) so TEX no longer includes a
   header from SH's directory.
7. **Resolve the BVH constant duplication** (F9): either pin
   the traveller's copy as the shared fork/block form, or
   include `lgpu_m5.h` — one definition of the node format.
8. **Decide the DMA audit stream's status** (F12): name it a
   testbench-only observability interface in the formats doc,
   so its absence from HW is a decision rather than an
   omission.

Not recommended to change: the ring-through-bus streaming
discipline itself (the audit confirms no block bypasses it for
inter-block data), the traveller's typed-accessor fetch model
(the cleanest block interface in the tree), and DMA's
`lgpu_bus_range_ok` job-facing validation (the one place a
non-faulting bus form is contractually required).

---

*Evidence base: `nm -u` on per-TU objects built with the
`blocks/Makefile` flags (scratch dir, tree untouched) and on
`blocks/build/lgpu_tex_{main,service}.o`; source scans of all
in-scope files at `0e06193`. Counts follow the rules in
§Method; runtime-residue symbols are excluded from all
tables. The bus-v2 revision's counts were recomputed from
source scans of the v2 tree (distinct `lgpu_bus_*` entry
points per block process; per-symbol attribution for
SCAFFOLD), with the `LGPU_NO_LOG` nm proof re-run over all
13 hardware TUs.*
