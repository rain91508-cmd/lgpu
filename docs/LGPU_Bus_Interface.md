# LGPU Bus Interface

The unified bus-access API for the LGPU block model:
`blocks/common/lgpu_bus.h`. Every access a hardware block process
makes to modeled memory — the host space, the GPU space, or the
MMIO register page — goes through this one header.

Before this conversion there was no unified access path: each
block process carried its own `map_file()` (34 copies across the
tree), its own `GPU(off)` macro as raw pointer arithmetic, and
per-file volatile register dereferences. Nothing validated an
access, and there was no single point where bus behavior could be
observed. The conversion replaced all of that in the hardware
block processes with the API below, with block semantics —
offsets, polling behavior, statistics, output bytes — unchanged
(the full M5 gate chain passes: see the conversion commit).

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

/* structures */
uint8_t *lgpu_bus_ptr(int space, uint64_t off, uint64_t len);
uint8_t *lgpu_bus_try_ptr(int space, uint64_t off, uint64_t len);

/* scalars and bulk */
uint8_t  lgpu_bus_rd8 (int space, uint64_t off);
uint16_t lgpu_bus_rd16(int space, uint64_t off);
uint32_t lgpu_bus_rd32(int space, uint64_t off);
uint64_t lgpu_bus_rd64(int space, uint64_t off);
void lgpu_bus_wr8 (int space, uint64_t off, uint8_t v);
void lgpu_bus_wr16(int space, uint64_t off, uint16_t v);
void lgpu_bus_wr32(int space, uint64_t off, uint32_t v);
void lgpu_bus_wr64(int space, uint64_t off, uint64_t v);
void lgpu_bus_read (int space, uint64_t off, void *dst, uint64_t len);
void lgpu_bus_write(int space, uint64_t off, const void *src, uint64_t len);

/* register page */
uint32_t lgpu_bus_reg_rd(uint32_t off);
void     lgpu_bus_reg_wr(uint32_t off, uint32_t v);
```

`lgpu_bus_init` maps exactly the spaces named in the mask (the
other paths are ignored and may be NULL) and records the bases.
`lgpu_bus_ptr` validates that the space is mapped and that
`[off, off+len)` lies inside it, and returns the pointer to
dereference; a failed check is a hard fault (message + abort),
the codebase's style for a model bug. `lgpu_bus_try_ptr` is the
non-faulting form returning NULL, reserved for descriptor-driven
accesses whose contract is to fault the *request*, not the
process (today: the Copy Engine's job descriptors only — and even
there the space id is checked explicitly first, so a job can
never name the register page).

Trace: with `LGPU_BUS_TRACE` set in the environment, every typed,
bulk, and register access prints one line to stderr (program,
direction, space, offset, length, and the value for scalar and
register accesses). Off by default; checked-pointer acquisitions
are not traced.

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

- **Structures** (rings, records, descriptor tables, stats) are
  reached through `lgpu_bus_ptr()` with the object's size as the
  checked length, at the same points where the code previously
  computed a `GPU(off)` / `host_sp + off` pointer. A pointer so
  acquired is then dereferenced as before — shared-memory polls
  through it re-read memory exactly as they did.
- **Scalars and registers** go through the typed helpers, never
  raw dereferences. Register polls (doorbells, status) call
  `lgpu_bus_reg_rd()` on every iteration; nothing caches a
  register value across a poll boundary.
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
   shell's scratch buffer, as before. Not bus memory.
2. **Declared local windows** — the param block and the per-lane
   stack arena are core-local launch state (the SLM class): the
   shell declares each warp's two windows in the warp state, and
   accesses inside them are served directly. These are the only
   pointer-form guest values left, and they name SH-private
   memory, never GPU-space data.
3. **Everything else** is a GPU-space offset and goes through the
   bus. The old identity-map fallback (a guest address
   reinterpreted as a host pointer) is gone; an address in none
   of these classes faults in the bus.

The block copy of the interpreter therefore diverges from the
Mesa fork's sim copy by this seam (as it already did by the M3
tex scoreboard); the divergence is noted in the file banner. The
RT traversal core (`blocks/rt/lgpu_trav.c`) diverges from its
fork copy the same way: its private read helpers are now bus
reads on the GPU space and its interface no longer takes a base
pointer.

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
- **The gallivm sampling service** (`blocks/tex/lp_lgpu_tex.c`,
  the fork-mirrored file) — not converted. Its JIT-compiled
  sampler dereferences texel memory through base pointers the
  TEX shell programs into it; the shell resolves those pointers
  through the bus. Compiled code is the Spike class, not a block
  process.
- **Instruction fetch** in SH reads the shader words through the
  `prog` pointer the shell resolved through `lgpu_bus_ptr` at
  launch; fetch itself is not a guest memory access.
- **Process-private heap memory** (malloc'd buffers inside the
  blocks) is not modeled space and stays native.
