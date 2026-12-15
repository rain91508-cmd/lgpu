# LGPU SPR + RV32 Design Record

Status: RULED design, not yet implemented. All decisions in this record were
ruled by the user on 2026-12-08. This document is the reference the two
migration landings (§6) will be priced and briefed against.

## 0. Context

The texture unit's operand model grew as staging conventions on top of the
RISC-V f-register group encoding: a tex instruction names a group base, the
operands and the 4-component result share one in-place register group, and
everything that did not fit the group (offsets, min-lod, the sparse residency
code, gradient operands for txd) became an encoding fight — exhausted funct3
and aux space, fixed staging registers, and decline families in the CTS
program whose only blocker was operand carriage, not semantics. In parallel,
the base ISA (RV64IMAFD with a separate floating-point register file) diverged
from how real GPU register files work, and global/SSBO atomics had no
instruction path at all (the `ssbo_atomic` decline family — the largest masked
successor family in the decline census).

This redesign addresses all three at once: texture operands move out of the
general register file into a dedicated scratchpad register space (§1, §2),
the base ISA pivots to RV32GC with FP in the integer registers (§3), shader
pointers become 32-bit GPU addresses (§4), and memory atomics become standard
RISC-V AMO instructions (§5).

## 1. SPR — scratchpad register space

A new architectural register space, the **scratchpad registers (SPR)**:

- **256 registers, each strictly 32 bits wide**, organized as **32 banks of
  8 registers**.
- What touches SPR:
  1. ordinary instructions, through the GPR window (§1.2, as amended by
     Landing 3),
  2. SPR push/pop instructions,
  3. texture-unit instructions (tex, stex, image atomics), as operand
     source and/or destination.
- **No ALU operations on SPR storage directly.** SPR is a staging/scratch
  space, not a compute register file. Its hardware cost is bounded by its
  port count (window port, push/pop port, texture-unit port), not by
  operand size. (Landing 3 amendment: an ordinary instruction whose
  operands are window registers operates on the *window*, whose contents
  are the mapped banks' — the ALU still has no port to SPR storage
  itself; see §1.2.)
- SPR is **shader-managed scratch**: it is *not* preserved by hardware across
  calls. A program that needs SPR contents preserved across a call preserves
  them itself with push/pop. This is what makes a 256-register space
  (1 KiB per lane) coherent: it is a compiler-managed operand file with a
  bulk spill mechanism, not architectural call state.

### 1.1 Push/pop

Push and pop instructions save and restore SPR contents to/from the per-lane
stack in memory:

- One instruction moves **up to 2 consecutive banks** (16 registers,
  64 bytes).
- Spilling the full space is therefore 16 push instructions; the common case
  (a handful of live staging banks around a call) is one or two.
- Push and pop operate on the lane's **ordinary stack through x2**, the
  standard stack pointer: push moves the pointer by 32 bytes per bank and
  stores the banks in slot order; pop is the exact inverse. There is no
  dedicated SPR stack and no SPR stack pointer.
- Lanes masked off by divergence do not participate in a push/pop: their
  stacks and their pointers do not move.

### 1.2 GPR↔SPR access: the bank-mapping window (Landing 3 amendment)

*This section replaces the transfer design of the 2026-12-08 pin.
The GPR↔SPR transfer instructions (spr.st / spr.ld, plain and sync
forms, as executed in Landing 2) are **retired** by the user's
ruling of 2026-12-14 (grill item 1, option A as refined). Tag
0x06 is reused by the switch instruction below; the push/pop
group (§1.1) is unchanged.*

- **Names.** All 256 SPR words carry absolute architectural names,
  **spr0..spr255**. spr0..spr23 **alias x8..x31** — banks 0–2 are the
  GPR window's home banks by construction, not a separate register
  file viewed through one.
- **The window.** A window of **3 consecutive banks** backs
  x8..x31: window register x(8+8k+s) is slot s of bank (base+k).
  Which banks are mapped is **per-lane architectural state** in CSR
  **`lgpu.sprmap` (0x8DA)**, bits [4:0] holding the base; the reset
  mapping is base 0. The CSR is read-only through Zicsr like every
  other Xlgpu CSR (any writing form is illegal); the mapping
  changes only through the switch instruction.
- **The switch.** `spr.map` (custom-1, funct7 = (aux<<5)|0x06;
  rs1 field = target base, 0..29 — 30/31 are illegal and trap)
  remaps the window to banks base..base+2. aux bit 0 is the wait
  bit: the **sync form** `spr.map.sync` stalls until every bank in
  the target triple is idle, then remaps; with the target equal to
  the current mapping it is a **pure wait**, the successor of the
  retired mask-0 sync transfer (grill item 2, ruled 2026-12-14).
  The plain form remaps immediately. aux bit 1 is a
  divergent-context marker for the translator's elimination pass
  (below); executors ignore it.
- **Switch-before-use is a translator contract.** Ordinary
  instructions carry no SPR names, so an executor has nothing to
  check: code that uses spr names outside the current mapping must
  switch first. The executors trap only on the illegal forms
  (base > 29, and the retired transfer encodings no longer exist
  as forms — the encoder refuses them).
- **Compilation strategy (adopted with the design).** The
  translator always emits a switch before an SPR-name use in its
  staging sequences, switch and use inside the same
  clobber-declared asm block, and every staging block restores
  base 0 before it ends, so code outside staging always runs at
  the home mapping. A **switch-elimination post-pass** in the
  translator, running over the final program bytes, replaces a
  switch with a nop only when the mapping-state dataflow (32
  bases + unknown; joins meet; entry state base 0) proves the
  target equals the current mapping **and the switch is the
  plain form** — a wait-form switch is a synchronization point
  and is never eliminated (grill item 2). Switches emitted in
  non-warp-convergent contexts carry the marker bit; the pass
  treats a marked switch as poisoning the state to unknown. A
  switch may be eliminated only when the CSR value is provably
  identical without it, so a shader reading `lgpu.sprmap`
  observes identical values with the pass on or off.
- **Racing writes (grill item 2, point 3 — parent-derived,
  recorded pending any user override).** If a tex operation is
  launched into an already-mapped bank and the window writes
  that bank before the operation completes, the **completion
  write lands last and overwrites the racing write** — the
  operation owns its destination bank until it completes. A
  racing read keeps the defined race of §1.3.

### 1.3 Race semantics (ruled)

- A **plain** read of a bank with an outstanding texture operation returns
  **either the bank's old value or the operation's result** — a defined race
  with exactly two legal outcomes. It never returns a third value.
- The **sync form is the only ordered read path** (Landing 3: the
  `spr.map.sync` wait of §1.2, which stalls until the target banks are
  idle). Synchronization is the
  program's obligation, the same principle as the standing ruling that
  uninitialized memory is normal in hardware and initialization is the shader
  program's obligation if it needs it.
- Consequence for verification: a conformance check on a racy read must
  accept either of the two legal values, never exactly one.

### 1.4 Outstanding operations (ruled)

- Each bank tracks **only one outstanding operation** — a single busy
  state, no counter and no tag.
- A tex/iatom **launch whose destination bank already has an outstanding
  operation waits at launch** until that operation completes. The
  double-issue case (two operations in flight on one bank) cannot occur.
- Outstanding state attaches **only to destination banks**: source
  operands are copied out of the source bank at issue (into the texture
  request record), so a source bank is never pending. A sync switch
  (`spr.map.sync`, §1.2) naming only idle banks is a no-op wait.

## 2. Texture-unit operand model

Tex, stex, and image atomics all take their operands from SPR banks — **one
operand model for the whole texture unit**, with no surviving register-group
convention.

### 2.1 Instruction shape

The texture instruction keeps its current R-format shape; fields are
reinterpreted, nothing grows:

- `rs1` = the handle register (unchanged).
- `rd` field = the **destination bank** number.
- `rs2` field = the **source bank** number.
- The **sampler handle rides in t2 (x7)** at every tex-class
  instruction. Landing 2 carried this as a translator convention
  (its judgment call 3, the design having reassigned the rs2
  field to the source bank without pinning sampler carriage);
  **grill item 3 (user ruling, 2026-12-14, option A) pins it
  architecturally**: at any tex, stex, or iatom instruction, the
  sampler handle is in t2. It is contract now, not convention —
  recorded here during Landing 3, whose design amendment folds
  the ruling in; no implementation change was needed.
- funct7's aux bits: bit 0 is the source **"second consecutive bank"**
  flag. Bit 1 was the destination's second-bank flag until the
  2026-12-14 ruling repurposed it: a tex result is at most 5 slots
  inside the one destination bank, so a destination never spans two
  banks; for the sampled forms (sample / sample.lod / sample.bias
  and their stex mirrors) bit 1 is now the **min-lod-staged** flag --
  the shader's min-lod operand sits in the source layout after the
  comparator, before the offsets (slot table). For fetch/load/store
  the bit keeps its (unreachable) destination-second-bank meaning
  and is never set.
- `funct3` = the form (unchanged); the group tag is unchanged.

The source is **1 or 2 consecutive banks (8 or 16 slots)**;
the destination is always the one bank (results are at most 5 slots).

The bank is the synchronization domain: the sync switch form (§1.2) waits
on the outstanding texture operations that wrote the banks it maps (the
outstanding-operation rules are in §1.4).

### 2.2 Slot layouts are conventions, not encodings

Which operand sits in which slot inside the source bank(s), and which result
lands in which slot of the destination bank(s), is a **per-form convention**,
not an encoding property. The full table is drafted from the forms'
operand shapes and ruled as one document before Landing 2 starts (§7). This is the point of
the design: operand-layout questions (gradient carriage, min-lod, offsets,
residency) stop being encoding questions and become conventions that can be
set once and, if necessary, changed without touching the encoding.

Known worst cases, measured against the forms that exist today:

| Form | Source slots | Destination slots | Banks |
| --- | --- | --- | --- |
| Plain sample (+ lod/bias, + offsets) | ≤ 8 | 4 (+ residency) | 1 + 1 |
| Store | 4 coords + 4 data = 8 | — | 1 src |
| 3D gradient sample (txd) | 3 coords + 6 gradients = 10 | 4 | 2 src |
| Gather with offsets | ≈ 12 | 4 | 2 src |
| Image atomic | coords + value + compare ≤ 8 | 1 (old value) | 1 + 1 |

Standing conventions carried into the new model:

- The **sparse residency code** lands at **destination slot 4** (the earlier
  stex ruling: residency at f[base+4], group-wide; in SPR terms, slot 4 of
  the destination bank).
- **64-bit values** (the R64 image forms) occupy **2 consecutive slots as a
  pair**. SPR slots are strictly 32 bits (§1); the pair is the stated
  convention for the one 64-bit form family, not an exception mechanism.

### 2.3 Image atomics

The iatom group migrates to SPR banks in the same landing as tex (§6,
Landing 2): coordinates + RMW value + compare value fit one bank, pairs
included; the old value returns via the destination bank. Image atomics keep
their custom group and funct3/aux assignments — only the operand carriage
changes (see also §5: image atomics are not memory atomics).

### 2.4 The size query is not a tex form

The size/levels/samples query **leaves the tex group**: it becomes a
separate **descriptor-query instruction** with a **register result by
construction** — it touches no texels, only descriptor fields, and it was
already the odd form in the old encoding (the one result that landed in
an integer register while everything else wrote the register group). It
serves both the texture-size and the image-size query shapes, which
already share one emit path today. The tex group's funct3 7 is freed.
Under Landing 1 the existing SIZE encoding persists mechanically; the
query instruction's own encoding is pinned as part of Landing 2
preparation (§7).

### 2.5 What this supersedes

- The **f-register group convention** for tex, stex, and iatom (operands and
  results staged in an in-place group of the floating-point register file,
  with fixed staging registers for offsets and friends) is retired in full.
- The **"tex outstanding id" proposal** (each tex instruction carries an
  outstanding id; the bulk transfer carries the same id to sync/wait on) is
  **subsumed**: the destination bank is the synchronization domain and the
  sync switch form is the wait mechanism. No separate id field exists.

## 3. Base ISA pivot: RV32GC + Zfinx family

The shader base ISA becomes **RV32GC with Zfinx, Zdinx, Zhinx, Zhinxmin**,
replacing RV64IMAFD.

- **No separate floating-point register file.** FP values live in the integer
  GPRs (the Zfinx family), exactly as in real GPU register files: one file,
  values are bit patterns, FP and integer instructions read and write the
  same registers. All f↔x move instructions and the translator's float
  staging through them disappear.
- **Doubles** occupy even–odd register pairs (Zdinx).
- **Half-precision** values occupy the low half of a 32-bit register
  (Zhinx/Zhinxmin).
- **64-bit integers** likewise occupy register pairs, and Landing 1
  includes **full register-pair lowering** for them in the translator —
  a usage census runs first to price the obligation (§6). There is no
  width carve-out: the pivot does not leave i64 arithmetic behind as a
  new decline family.
- The stage CSRs are unchanged: INSTANCEID `0x8D7`, BASEINSTANCE `0x8D8`,
  VIEWINDEX `0x8D9`.

## 4. Address space: one 32-bit GPU address space (ruled option (b))

- A pointer in a shader is a **32-bit GPU address held in one register**.
  Buffer-device-address pointers are GPU addresses in the same space.
- **Host pointers never appear in shader-visible registers.** The functional
  simulator translates GPU addresses to host memory **at the memory boundary**
  (the load/store path) through a **region table** — the same discipline the
  block model's bus already uses for GPU-space addresses.
- This aligns the ISA with the hardware truth: the GPU's own address space
  was never going to hold host pointers, and 32 bits covers 4 GiB of it.
  Addressing stays single-register; there is no register-pair tax on address
  formation (the rejected alternative was faithful-RV32 pointer pairs, which
  would have permanently taxed every shader's address math to preserve a
  simulator convenience).

Implementation consequence, recorded so it is priced: the functional sim's
shader-visible buffers move into registered GPU-space regions, and the
interpreter's memory path gains the region translation. Texture/image data
accessed through descriptors and the texture service is service-side and is
not affected — only shader-visible memory (SSBO/UBO contents, global memory,
buffer-device-address targets) goes through the region table.

Two consequences are ruled with the address space:

- **The parameter block is re-packed to 32-bit words.** It does not stay
  64-bit qwords: every value in it (buffer bases, table bases, handles)
  is a 32-bit GPU address or a 32-bit id under this design, and the §9
  layout offsets are rewritten as part of Landing 1. Vendor binding
  entries are 64-bit only because vendor address spaces are 64-bit;
  Intel's binding-table entries are 32-bit offsets — handles and ids are
  32-bit even in 64-bit machines.
- **An unmapped address is a clean fault.** An access to a GPU address
  belonging to no registered region traps, with the faulting GPU address
  and the access kind recorded, and the launch fails diagnosably. It is
  not zero-filled, and it does not crash the host process: the region
  table is what makes a wild access a defined, diagnosable event.

## 5. Atomics (ruled option (a))

### 5.1 Memory atomics are standard RISC-V AMOs

- Global and SSBO memory atomics are **standard `AMO*.W`** instructions plus
  **Zacas `AMOCAS.W` / `AMOCAS.D`** (the .D form operates on a register pair
  under RV32), executed through the existing **L2 bus-atomic path** — per the
  standing §5.5 ruling, atomics live where the data is coherent.
- The **same AMO instructions addressed into the SLM aperture execute at the
  core**, per the standing SLM ruling (SLM atomics are the core's business).
  The address decides where an atomic executes; the instruction does not
  change.
- This gives the `ssbo_atomic` decline family an instruction path for the
  first time and **retires it by construction**: the translator lowers NIR
  SSBO/global atomics to standard instructions.

### 5.2 Forms with no standard encoding become CAS loops

Under RV32 there is no standard encoding for:

- 64-bit integer RMWs other than compare-and-swap (no `AMOADD.D` etc.), and
- floating-point atomic RMWs at any width.

The **translator lowers these to `AMOCAS` retry loops** over the value's bit
pattern (load, compute, compare-and-swap, retry on failure) — what real
compilers do on CAS-only hardware. **No custom AMO encodings are added.** The
loop is a translator detail, invisible to the ISA.

### 5.3 Image atomics are not memory atomics

Image atomics are texel-addressed and executed by the texture unit. They
**stay in the custom iatom group** (§2.3); §5.1 does not apply to them. Their
only change in this redesign is operand carriage (SPR banks).

## 6. Migration: two landings (ruled option (c))

The base pivot and the address space are one semantic change (what a register
holds and what a pointer means flip together, in the same translator code);
the SPR re-encoding changes only how texture operands are staged, not any
operation's semantics. They therefore land separately:

- **Landing 1 — base + address space.** RV32GC + Zfinx/Zdinx/Zhinx/Zhinxmin;
  32-bit GPU addresses with region translation at the sim's memory boundary.
  Texture groups are **mechanically re-pointed from f-registers to integer
  registers** in this landing (the float file no longer exists); the operand
  model is otherwise unchanged. Landing 1 also carries the §4 parameter-
  block re-pack (§9 offsets rewritten), the unmapped-address fault, and
  full i64 register-pair lowering (§3) — with **no width carve-out at
  its close gate**.
- **Landing 2 — SPR + texture re-encoding.** The SPR space, transfers
  (plain and sync forms), and push/pop are introduced; tex, stex, and iatom
  move to bank operands per §2.
- **Landing 3 — bank mapping (added 2026-12-14, after the two-landing
  plan above closed).** The transfers are retired and replaced by the
  §1.2 window mapping (spr.map / spr.map.sync, CSR lgpu.sprmap), under
  the user's 2026-12-14 rulings (grill items 1–3). The tex bank
  convention renumbers out of the home banks (source 3/4, destination
  5/6).

**Gates at each landing's close** (unchanged from the CTS program's standing
discipline):

- Demo goldens byte-exact.
- **DIVERGED stays 0.**
- The decline count is **at or below the pre-migration count** (≈ 36,053
  cases, census-model estimate as of 2026-12-08). Counts may wobble
  mid-landing; they may not be higher at close.

## 7. Open details for the landing briefs

Listed, not decided — each is settled in its landing's brief, not here:

- Transfer and push/pop encodings — **PINNED 2026-12-08** in an
  encoding-only landing (execution remains reserved in every executor
  until Landing 2; landing record: `spr-encoding-2026-12-08.md` in
  `tests/cts/runs/`). Both groups are custom-1 sibling tags beside
  tex/iatom/stex, funct7 = (aux<<5)|tag. **Transfer group, tag 0x06:**
  aux bit 0 = direction (0 = `spr.st`, GPR→SPR; 1 = `spr.ld`, SPR→GPR),
  aux bit 1 = the sync form; `rs1` = bank (5 bits); the rd field = GPR
  base (5 bits); the slot mask is **8 bits** — mask[4:0] in the `rs2`
  field, mask[7:5] in the funct3 position. The 8-bit mask supersedes
  the 4-bit mask described in §1.2 (extended by the follow-up ruling
  the same day): it selects any 4-or-fewer of the bank's 8 slots, the
  k-th set bit (slots counted upward) pairs with GPR[base+k] — slots
  positional, GPR side dense — popcount > 4 is an illegal encoding,
  and mask = 0 in the sync form is a pure wait on the bank.
  **Push/pop group, tag 0x07:** funct3 0 = `spr.push`, 1 = `spr.pop`;
  aux = banks − 1 (1 or 2 consecutive banks; aux 2/3 reserved);
  `rs1` = first bank; `rs2`/rd = 0.
- The per-form SPR slot layout table (source and destination slot maps for
  every tex/stex/iatom form) — **process ruled 2026-12-08**: the table is
  drafted in full from the forms' operand shapes and **ruled as one
  document before Landing 2 starts**. It is not fixed incrementally
  during the landing.
- The **descriptor-query instruction's** encoding (§2.4) — to be pinned
  in the same encoding-only style as the SPR encodings above, as part of
  Landing 2 preparation. No bit layout is fixed here.
- Spike modeling scope for SPR, the transfer forms, and push/pop (decode and
  disassembly at minimum; execution scope to be set in the brief, following
  the existing precedent that Spike executes a narrow slice and the sim's
  interpreter is the functional executor of record).
- Block-model (SH) consumption of bank operands when building the §6 TEX
  request record, and where the destination-bank writeback lands in the
  block model's response path.
