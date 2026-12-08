# LGPU SPR Slot Layout Table — DRAFT for ruling

Status: DRAFT, written 2026-12-08 for ruling as one document before
Landing 2 starts (process ruled 2026-12-08, item 4(a) of the
pre-implementation set). Companion to `docs/LGPU_SPR_RV32_Design.md`.
Nothing in this table is implemented yet; Landing 2 codes the
translator and the shader core against it once ruled.

## 0. Conventions that govern every form

- Slots are 32-bit. A form's source layout occupies the source
  bank(s) in a fixed order; results occupy the destination bank.
  Slots are numbered across the two-bank space: slots 0–7 are the
  first bank, slots 8–15 the second consecutive bank (bank b+1).
- A form's bank count is set by what it stages: the translator
  asserts the second-bank flag only when the layout crosses slot 7.
  The texture unit reads exactly the slots its (form, descriptor)
  shape requires; every other slot in an occupied bank is undefined
  and never read.
- Coordinates come first, in dimension order (x, y, z as the form's
  dimensionality requires), with the array layer immediately after
  the last spatial coordinate. Sampled forms carry coordinates and
  layer as floats (as NIR delivers them); fetch / load / store /
  atomic forms carry integer coordinates, layer included.
- After the coordinate block, scalar and vector operands follow one
  canonical relative order in every form that has them:
  lod/bias, then ddx, then ddy, then comparator, then min-lod,
  then offsets. A form's absolute slot numbers follow from which
  predecessors it carries; the table below gives them per form for
  the worst case.
- Types: lod, bias, comparator, min-lod and gradients are float
  scalars (one gradient component per spatial dimension, per
  direction). Offsets are integers, one per spatial dimension,
  never one for the layer. The fetch/load level is an integer
  scalar; a multisample sample index is an integer scalar.
- A 64-bit value (the R64 image forms) occupies two consecutive
  slots, low word first. **Draft decision: no alignment
  constraint** — a pair may start at any slot. (Alternative, if
  ruled otherwise: pairs start on even slots, and a form whose
  coordinate block has odd length pads one slot before a pair.
  This draft takes the unconstrained form; it is the one place
  where the table makes a non-forced choice.)
- Destination layouts are one bank for every current form: the
  result set never exceeds 5 slots. The encoding's second
  destination bank is headroom no current form uses.
- The descriptor-query instruction (size / levels / samples) is
  not in this table: it uses no SPR banks (ruled 2026-12-08,
  item 7(c)).

## 1. tex.sample (funct3 0) — implicit derivatives

Source, worst case 9 slots (3D array, shadow, min-lod, offset):

| slots | content |
|---|---|
| 0–2 | coordinates x, y, z (as dimensionality requires) |
| 3 | array layer (array forms only) |
| next | comparator (shadow forms only) |
| next | min-lod (when present) |
| next… | offset components, one per spatial dimension |

A plain 2D sample stages slots 0–1 (plus slot 2 for the layer in
array forms) and nothing else — one bank, usually three transfers
or fewer. Only the everything-at-once case crosses into the
second bank.

Destination: §5.

## 2. tex.sample_lod (funct3 1) and tex.sample_bias (funct3 2)

Source, worst case 10 slots (3D array, shadow, min-lod, offset):

| slots | content |
|---|---|
| 0–2 | coordinates |
| 3 | array layer |
| 4 | lod (sample_lod) or bias (sample_bias) |
| next | comparator (shadow forms only) |
| next | min-lod (when present) |
| next… | offset components |

Destination: §5.

## 3. tex.gather (funct3 3)

The component selector stays in the instruction's aux field, as
ruled for the sparse group — it is not a slot. Gather exists only
for 2D textures (arrays included); there is no 3D gather.

Source, worst case 11 slots (2D array, four-offset form):

| slots | content |
|---|---|
| 0–1 | coordinates x, y |
| 2 | array layer |
| 3… | offsets: the base form carries one offset (2 components); the four-offset form carries four offsets (8 components), in texel order |

Destination: the four gathered values of the selected component
at slots 0–3; sparse residency per §5.

## 4. tex.fetch (funct3 4) and tex.load (funct3 5)

Integer coordinates. Source, worst case 5 slots, always one bank:

| slots | content |
|---|---|
| 0–2 | coordinates (integer) |
| 3 | array layer |
| 4 | level (fetch, mipmapped load) **or** sample index (multisample fetch/load) |

One slot serves both post-coordinate roles: whether slot 4 is a
level or a sample index is a property of the image descriptor,
not of the instruction — the same convention the fetch path uses
today.

Destination: §5.

## 5. Destination layout — all sampling and fetch/load forms

| slots | content |
|---|---|
| 0–3 | texel components, format-expanded (missing channels filled by the format defaults, view swizzle applied) |
| 4 | sparse residency code (stex forms only) |
| 5–7 | undefined |

Shadow forms put the single compared result at slot 0; slots 1–3
are undefined. For stex.gather, slot 4 carries the per-texel
residency bitmask (one bit per gathered texel); for the other
stex forms it carries the residency code for the one texel
addressed. Plain (non-sparse) forms never write slot 4.

## 6. tex.store (funct3 6)

No destination bank: the instruction's destination-bank field is
unused and the operation creates no outstanding state.

Source, exactly one bank in all cases:

| slots | content |
|---|---|
| 0–3 | integer coordinates, then array layer (unused coordinate slots undefined) |
| 4–7 | the four data components to store |

**Draft decision:** the data block is anchored at slots 4–7 for
every dimensionality, rather than packed immediately after the
coordinates. The store is the one form whose data has no other
positional cue, and a fixed anchor gives the shader core a single
shape to decode; the cost is up to three undefined slots for
low-dimensional stores.

## 7. stex forms (tag 0x05, funct3 0–5)

Source layouts are identical to the tex form of the same funct3,
slot for slot. Destination layouts are §5 including the residency
slot. There is no sparse store form.

## 8. iatom forms (tag 0x04)

Source, worst case 8 slots — always exactly one bank:

| slots | content |
|---|---|
| 0–2 | integer coordinates |
| 3 | array layer |
| next… | the RMW value: 1 slot, or a pair for 64-bit forms (width from the image descriptor's format, as ruled) |
| next… | the compare value (compare-exchange forms only): 1 slot, or a pair for 64-bit forms |

Destination: the operation's old value at slot 0 — or the pair at
slots 0–1 for 64-bit forms. No other destination slot is written.

Worst-case check: 3D array coordinates (4 slots) + a 64-bit value
pair + a 64-bit compare pair = 8 slots. The form fits its bank
with nothing to spare, which is the bound the one-bank source
guarantee for iatom rests on.

## 9. Gradient form — tex sample with explicit derivatives (txd)

txd has no funct3 of its own in the current pin (funct3 space is
exhausted; the form arrives with Landing 2's re-encoding, per the
design record). Its layout is tabled here so the re-encoding is
designed against it.

Source, worst case 15 slots (3D array, shadow, min-lod, offset):

| slots | content |
|---|---|
| 0–2 | coordinates |
| 3 | array layer |
| 4–6 | ddx, one component per spatial dimension |
| next… | ddy, one component per spatial dimension |
| next | comparator (shadow forms only) |
| next | min-lod (when present) |
| next… | offset components |

2D forms stage 4 + 2 + 2 = 8 slots before the scalar tail —
exactly one bank without the tail, two with it. 3D is the only
texture form whose operand set fundamentally requires the second
source bank, which is the case the two-bank source exists for.

Destination: §5.

## 10. Summary of bank usage

| form | src banks | dst banks |
|---|---|---|
| sample / sample_lod / sample_bias | 1 (2 only in the everything case) | 1 |
| gather | 1–2 | 1 |
| fetch / load | 1 | 1 |
| store | 1 | — |
| txd | 1–2 | 1 |
| stex (all) | as tex | 1 |
| iatom | 1 | 1 |
