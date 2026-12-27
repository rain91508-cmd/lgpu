---
kind: landing
date: 2026-12-08
topic: spr-encoding
queue-id: none
blocks: []
supersedes: []
---

# SPR transfer + push/pop encodings — encoding-only landing (2026-12-08)

The user directed: land the extended SPR instruction encoding
first, ahead of the two migration landings of the SPR redesign
(`docs/LGPU_SPR_RV32_Design.md`). This landing pins the
encodings only. Execution is out of scope and remains reserved
in every executor — the stex-reservation precedent: the words
decode and disassemble, and trap as illegal instructions
everywhere, until Landing 2 gives them semantics.

What was pinned is the EXTENDED mask form (the follow-up ruling
that widened the design record §1.2's 4-bit mask to an 8-bit
slot mask the same day): any 4-or-fewer of a bank's 8 slots,
rank-order pairing. The design record's §7 was updated in this
landing to record the pinned layout and the supersession.

## Encoding as landed

Two new sibling groups on custom-1, funct7 = (aux<<5)|tag,
taking the next free low-5 tags after stex (interp 0x01, gfxio
0x02, tex 0x03, iatom 0x04, stex 0x05, trace low5 0x1F):

- **spr transfer group, tag 0x06.** aux bit 0 = direction
  (0 = `spr.st`, GPR→SPR; 1 = `spr.ld`, SPR→GPR), aux bit 1 =
  the sync form. `rs1` = bank (0..31); the rd field = GPR base;
  the 8-bit slot mask rides split: mask[4:0] in the `rs2`
  field, mask[7:5] in the funct3 position. Pairing: the k-th
  set mask bit (slots counted upward) pairs with GPR[base+k] —
  slots positional, GPR side dense. popcount(mask) ≤ 4 is
  required (a larger popcount is an illegal encoding);
  base + popcount ≤ 32 is required; mask = 0 is legal and, in
  the sync form, is a pure wait on the bank.
- **spr push/pop group, tag 0x07.** funct3 0 = `spr.push`,
  1 = `spr.pop` (2..7 reserved); aux = banks − 1 (1 or 2
  consecutive banks; aux 2/3 reserved); `rs1` = first bank;
  `rs2`/rd = 0.

Layout note (judgment call, recorded): the brief's sketch put
mask[7:5] + sync + direction together in funct7, but under the
pin's (aux<<5)|tag convention aux is only 2 bits — five payload
bits cannot ride there beside a 5-bit tag. The landed split
keeps the sibling-group shape: aux carries exactly the two
form bits (direction, sync — the role aux plays in tex/iatom),
and mask[7:5] rides in the funct3 position, the pin's own
precedent for immediate payload there (interp's attr[7:5],
setrecon's offset bits). The budget closes exactly: bank 5 +
mask 8 + GPR base 5 + direction 1 + sync 1 = 20 payload bits in
the 25 available.

Pin (`isa/lgpu_isa.py`): `SPRX_*` / `SPRPP_*` constants,
`SPR_BANKS` / `SPR_BANK_SLOTS` / `SPR_REGS`, validating
encoders `enc_sprx` / `enc_sprpp`, decoders `decode_sprx` /
`decode_sprpp` (mnemonic None for an illegal mask or a
reserved funct3/aux), and DECODERS entries in the tex/iatom
mask form. `tools/gen_enc_h.py` emits the `LGPU_SPRX_*`,
`LGPU_SPRPP_*` and SPR geometry defines; `lgpu_enc.h`
regenerated — md5 `5923b31f…`, byte-identical in all three
copies (tools/, blocks/sh/, the Mesa fork's llvmpipe dir;
was `a50be145…`). The spec gains the SPR paragraph at the end
of §5.3 (reserved status stated) and two §8 table rows, per
the pin/spec fix-together rule.

Spike (`lgpu-dev`): `do_sprx` / `do_sprpp` handlers trap via
`tex_illegal` (the iatom reservation pattern — the group
decodes to a deliberate illegal instruction, never to another
group's handler); disassembly names registered for all six
forms (the transfer forms are told apart by aux, so their
disasm masks cover the whole funct7 and leave funct3
don't-care; push/pop follow the iatom family pattern).
Directed tests: `xlgpu/spr_directed.c` + `run_spr.sh`
(`make spr`) — six cases, one per form, each a `.word`
literal of the pin's encoding.

Sim interpreters: NO change. Verified by inspection of both
copies (fork `lp_lgpu_interp.c`, `blocks/sh/lp_lgpu_interp.c`):
the custom-1 dispatch is a whitelist — interp, tex/iatom/stex,
trace, gfxio — and every other funct7 falls through to
`FAULT()`. The SPR funct7 values (0x06/0x26/0x46/0x66,
0x07/0x27/0x47/0x67) hit no branch and fault cleanly; no
decode guard was needed and none was added.

## Verification

- Pin checks: every form round-trips through enc/decode;
  illegal encodings (popcount > 4, GPR group overflow, bank
  out of range, reserved funct3/count) raise at encode time;
  a hand-built popcount-5 word decodes with mnemonic None;
  no SPR word is claimed by the tex/iatom/stex/trace
  decoders, and no existing-group word is claimed by the SPR
  decoders.
- Spike directed: **SPR: ALL PASS** — all six cases trap
  (exit 238) in the plain run and disassemble to their pinned
  names in the `spike -d` trace, immediately before the
  trap_illegal_instruction exception.
- Spike suite, regression-free: harness PASS; directed
  I/M/A/F/D/Zba/Zbb/Zbs/Zca/Zfh PASS; TEX 38/38 bit-exact +
  3/3 illegal; STEX ALL PASS; SFU 29,771/29,771 bit-exact;
  CS harness PASS; far harness exit 0.
- Fork rebuilt and installed with the new header (compiles
  in-tree; the first attempt failed only on `llvm-ar` not
  being on PATH — it lives in lavapipe-demo/deps/llvm/bin —
  and the rerun with the corrected PATH is the build of
  record).
- Demo gates byte-exact in both modes: triangle `c04b34ff…`,
  texquad `0904bd97…`, fractal contract `e05bda4d…`, saxpy
  `9b86fc53…`, reduce `62778836…`.
- Block chain: `run_m5.sh` RC=0 from cold state (the stale
  m4-runs directory moved aside per the standing wart) — M0 /
  M2 / M3 / M4 / M5 gate runs all pass, including the rtquery
  gate (`dd9cc4b6…`).
- No translator or executor semantics changed, so no CTS sets
  were re-run and the decline/diverged accounting is
  untouched.

## Boundaries

- No SPR state exists anywhere yet: no transfer or push/pop
  semantics, no bank operands for tex/stex/iatom. All of that
  is Landing 2; the base pivot + address space is Landing 1.
- `tools/lgpu_asm.py` gains no spr mnemonics in this landing —
  assembler support lands with execution; the directed tests
  use `.word` literals, the house style for reserved groups.
