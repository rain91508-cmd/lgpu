---
kind: landing
date: 2026-12-07
topic: image-atomic
queue-id: none
blocks: []
supersedes: []
---

# Image atomics — the iatom group — 2026-12-07

Implements the user's 2026-12-07 ruling (a'): image atomics get a
sibling group tag on custom-1 beside tex, a fresh funct3 space,
and tex's operand format shared unchanged. Retires the
image_atomic family's encoding block (4,636 cases in the
2026-12-06 decline census; the CS/image unit record left it as
the named residual).

## The pin (lgpu d662c71)

- Group tag: funct7 low-5 = **0x04** — the next free value on
  custom-1 (taken: interp 0x01, gfxio 0x02, tex 0x03, trace
  0x1F). funct7 = (aux<<5)|0x04, decoder rule
  (funct7 & 0x1F) == 0x04, exactly tex's shape.
- funct3 = op family, aux = form:
  - ADD (0): iadd 0, fadd 1, inc_wrap 2, dec_wrap 3
  - SUB (1): isub 0
  - MIN (2): imin 0, umin 1, fmin 2
  - MAX (3): imax 0, umax 1, fmax 2
  - AND (4) / OR (5) / XOR (6): form 0
  - XCHG (7): xchg 0, cmpxchg 1, fcmpxchg 2
  All 17 nir_atomic_op forms fit funct3+aux; remaining aux
  values are reserved and rejected at encode time.
- Operand format shared with tex: rs1 = image handle x-register
  (rs2 unused), rd = f-group base; coords on the descriptor
  axes in f[B..B+3], value in f[B+4], compare in f[B+5]; the
  old texel value returns in f[B], like tex.load's group
  result. The handle names the level entry (no lod operand).
- `isa/lgpu_isa.py` (enc_iatom/decode_iatom, reserved forms
  rejected), `tools/gen_enc_h.py`; `lgpu_enc.h` regenerated —
  all three copies byte-identical (md5 d3bbe0370acf86aca29c4).
  Spec section 5.3 (the "not in v1" paragraph replaced) and
  section 8 table updated.

## Fork implementation (mesa-lgpu 13cef40, branch lgpu-sim)

- **Translator** (`lp_lgpu_nir.c`): `bindless_image_atomic` and
  `bindless_image_atomic_swap` lower to the iatom group. Coords
  staged on the descriptor axes exactly as tex.store (incl.
  the cube-array layer*6+face fold). The old decline "image
  atomic outside subset (no tex encoding for image atomics)"
  is deleted. Named boundaries: 64-bit value/comparand
  ("image atomic 64-bit outside subset") and formats without
  a 32-bit first channel ("image atomic format outside
  subset"). One correction found by the CTS set, recorded
  here because it is invisible in the code's shape: the swap
  intrinsic's operands follow the SPIR-V OpAtomicCompareExchange
  order — src[3] is the COMPARATOR, src[4] the value (gallivm
  passes them to LLVMBuildAtomicCmpXchg in that order). The
  first landing had them reversed; every translated integer
  compare_exchange case failed until the mapping was fixed.
- **Service** (`lp_lgpu_tex.c`): `lp_lgpu_tex_iatom` mirrors
  tex.store's addressing, handle validation, bounds and lane
  discipline (dead/exited lanes never write; out-of-range
  lanes drop the RMW and read 0). The RMW itself is one host
  atomic step on the texel word — `__atomic` fetch-ops where
  they exist, a compare-exchange loop for min/max, the float
  forms and the wrap forms, a single CAS for compare-exchange
  — so concurrent warps/workgroups sharing an image can never
  observe a torn load/compute/store (the run-14 defect shape).
  The old value is written to f[B] NaN-boxed by direct bit
  construction (integer results must not round-trip a float).
- **Interpreter** (`lp_lgpu_interp.c/.h`): the tex op carries
  the group tag; dispatch accepts 0x03 and 0x04.

## Block model (lgpu 94e82aa)

- `lgpu_tex_req.reserved0` becomes `group` (record size/layout
  unchanged; zeroed records still read as the tex group, so
  fabricated harness records are unaffected). Marshaling
  convention stated in `lgpu_m3.h`: coords[0..2] = axis bits,
  lod slot = value bits, level slot = compare bits; response
  rgba[l][0] = old value bits.
- SH marshals iatom, installs the old value NaN-boxed at f[B];
  the block interpreter pends f[B] and counts the op
  store-class, so the implicit drains (bar.wg / fence /
  endpgm) cover its side effect.
- TEX executes the integer AMO forms through `lgpu_bus_atomic`
  (the section 5.5 discipline: the RMW is the memory system's;
  isub rides ADD with the negated operand) for descriptor
  format 8 (R32_FLOAT, the only 32-bit scalar format the
  descriptor table carries), target 2D, level 0. The float
  forms, wrap forms and compare-exchange have no bus
  primitive and fault — out of coverage, like LOAD/STORE off
  format 1.
- Spike (riscv-isa-sim 177405c): the group is reserved — a
  dispatch entry routes tag 0x04 to the illegal-instruction
  handler (the model's tex scope is sample/sample.lod; even
  tex.load/store trap), with per-funct3 disassembly names, so
  the tag can never fall into another group's handler. The
  extlib rebuilds and carries the names.

## Verification (all on whss5, local only)

- The 4,636-case image_atomic set, SIM arm (runset iatom2):
  **4,636 Pass / 0 Fail**; 2,876 shaders translated (one atomic
  shader per r32 case). Encoding-reason declines: **0** — the
  old reason no longer exists.
- Residual declines in the set (measured by a full LGPU_DEBUG
  re-run over the 3,788 declining cases; ACCT closes exactly:
  7,408 xlate + 780 publish = 8,188 events):
  - 1,760 cases / 1,760 events: "image atomic 64-bit outside
    subset" — the r64i/r64ui forms; this landing's stated
    boundary (the iatom group is a 32-bit form).
  - 2,028 cases / 5,648 events: "tex handle def used outside
    tex" — companion fill/read shaders of the same cases, a
    pre-existing translator boundary that the census's
    first-failure accounting had masked under the atomic
    reason.
  - 780 publish events: "tex table build failed" in companion
    launches (the resident-table publish boundary, as in the
    CS/image unit).
  - Fully retired (no decline of any kind): **848 cases**.
    Declining-case total by census-model arithmetic:
    ~44,774 -> ~43,926 (not a fresh universe run).
- Demo gates (batch/gates.sh): all five byte-exact in both
  modes (triangle, texquad, fractal scene, saxpy, reduce md5s
  identical native vs sim).
- Regression sample (the 6,407-case list): **6,407 Pass,
  0 declines** — DIVERGED stays 0.
- Block chain: `blocks/harness/run_m5.sh` **FULL PASS**
  (M5-RC=0; rtquery pixel-exact, async directed, ray checker
  14/14, and the whole M4/M3 regression inside it). The first
  attempt aborted on a stale m4-runs directory
  (FileExistsError in the M4 Spike-differential setup) — an
  environment artifact, cleared by moving the stale tree
  aside; the re-run is the verdict of record.

## Commits (local only, no pushes, no CI)

- lgpu master: d662c71 (pin), 94e82aa (block model), this
  record.
- mesa-lgpu lgpu-sim: 13cef40 (translator, service,
  interpreter, enc.h copy).
- riscv-isa-sim lgpu-dev: 177405c (Spike reservation).
