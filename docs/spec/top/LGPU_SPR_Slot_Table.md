# LGPU SPR Slot Layout Table

All statements in this file are requirements. This table defines the SPR
slot layout of every texture form. The translator and the shader core
use this table. The SPR design record is `docs/records/LGPU_SPR_RV32_Design.md`.

## 0. Conventions that govern every form

- Each slot is 32 bits wide. A form source layout occupies the source
  banks in a fixed order. Results occupy the destination bank.
- Slots have numbers across the two-bank space. Slots 0 to 7 are the
  first bank. Slots 8 to 15 are the second bank, bank b+1.
- The staged data sets the bank count of a form. The translator asserts
  the second-bank flag only for a layout past slot 7.
- The texture unit reads only the slots of the form shape. The
  descriptor also sets the shape. Every other slot in an occupied bank
  is undefined. The texture unit never reads those slots.
- Coordinates come first, in dimension order. The order is x, y, then z,
  as the dimensionality requires. The array layer follows the last
  spatial coordinate at once.
- Sampled forms carry float coordinates and a float layer. Fetch, load,
  store, and atomic forms carry integer coordinates. The layer of those
  forms is also an integer.
- Scalar and vector operands follow the coordinate block. Every form
  uses one canonical relative order for them. The order is lod or bias,
  ddx, ddy, comparator, min-lod, then offsets.
- The predecessors in a form set its absolute slot numbers. The tables
  below give the numbers for the worst case.
- Lod, bias, comparator, and min-lod are float scalars. Gradients are
  float scalars. Each gradient has one component for each spatial
  dimension, in each direction.
- Offsets are integers, one for each spatial dimension. No offset exists
  for the layer. The fetch or load level is an integer scalar. A
  multisample sample index is an integer scalar.
- A 64-bit value occupies two consecutive slots. The low word is first.
  The R64 image forms use such values. No alignment constraint applies
  to the pair. A pair can start at any slot.
- Destination layouts use one bank for every current form. The result
  set has at most 5 slots. No current form uses the second destination
  bank of the encoding.
- The descriptor-query instruction uses no SPR banks. It is not in this
  table. Its forms are size, levels, and samples.

## 1. tex.sample (funct3 0) — implicit derivatives

Source, worst case 9 slots. The worst case is a 3D array form with
shadow, min-lod, and offset.

| slots | content |
|---|---|
| 0–2 | coordinates x, y, z, as dimensionality requires |
| 3 | array layer, array forms only |
| next | comparator, shadow forms only |
| next | min-lod, when present |
| next… | offset components, one for each spatial dimension |

A plain 2D sample stages slots 0 and 1 only. An array form adds slot 2
for the layer. The GPR window stages the operands under spr.map. No
transfers stage the sample. Only the full worst case crosses into the
second bank.

Destination: §5.

## 2. tex.sample_lod (funct3 1) and tex.sample_bias (funct3 2)

Source, worst case 10 slots. The worst case is a 3D array form with
shadow, min-lod, and offset.

| slots | content |
|---|---|
| 0–2 | coordinates |
| 3 | array layer |
| 4 | lod for sample_lod, bias for sample_bias |
| next | comparator, shadow forms only |
| next | min-lod, when present |
| next… | offset components |

Destination: §5.

## 3. tex.gather (funct3 3)

The component selector is in the aux field of the instruction. It is not
a slot. Gather exists only for 2D textures. Arrays are included. No 3D
gather form exists.

Source, worst case 11 slots. The worst case is a 2D array form with four
offsets.

| slots | content |
|---|---|
| 0–1 | coordinates x, y |
| 2 | array layer |
| 3… | offsets in texel order |

The base form carries one offset of 2 components. The four-offset form
carries four offsets of 8 components in total.

Destination: the four gathered values of the selected component are at
slots 0 to 3. Sparse residency follows §5.

## 4. tex.fetch (funct3 4) and tex.load (funct3 5)

Coordinates are integers. Source, worst case 5 slots. The source is
always one bank.

| slots | content |
|---|---|
| 0–2 | integer coordinates |
| 3 | array layer |
| 4 | level, or sample index for multisample forms |

Slot 4 serves both post-coordinate roles. It is a level for fetch and
for a mipmapped load. It is a sample index for a multisample fetch or
load. The image descriptor sets the role of slot 4. The instruction does
not set the role.

Destination: §5.

## 5. Destination layout — all sampling and fetch/load forms

| slots | content |
|---|---|
| 0–3 | texel components, format-expanded |
| 4 | sparse residency code, stex forms only |
| 5–7 | undefined |

Format expansion fills missing channels with format defaults. The view
swizzle applies to the components. Shadow forms put the single compared
result at slot 0. Slots 1 to 3 are undefined for shadow forms.

For stex.gather, slot 4 carries a per-texel residency bitmask. The
bitmask has one bit for each gathered texel. For the other stex forms,
slot 4 carries one residency code. The code is for the one addressed
texel. Plain forms never write slot 4.

Plain forms are the non-sparse forms.

## 6. tex.store (funct3 6)

The form has no destination bank. The destination-bank field of the
instruction is unused. The operation creates no outstanding state.

Source, exactly one bank in all cases:

| slots | content |
|---|---|
| 0–3 | integer coordinates, then array layer |
| 4–7 | the four data components to store |

Unused coordinate slots are undefined. The data block is at slots 4 to 7
for every dimensionality. It is not packed after the coordinates. The
store data has no other positional cue. The fixed anchor gives the
shader core one shape to decode.

Low dimensionality stores can have up to three undefined slots.

## 7. stex forms (tag 0x05, funct3 0–5)

Source layouts are identical to the tex form of the same funct3. The
identity is slot for slot. Destination layouts follow §5. The residency
slot is included. No sparse store form exists.

## 8. iatom forms (tag 0x04)

Source, worst case 8 slots. The source is always exactly one bank.

| slots | content |
|---|---|
| 0–2 | integer coordinates |
| 3 | array layer |
| next… | the RMW value, 1 slot or a 64-bit pair |
| next… | the compare value, compare-exchange forms only |

The image descriptor format sets the value width. The compare value is 1
slot, or a pair for 64-bit forms.

Destination: the old value of the operation is at slot 0. For 64-bit
forms, the pair is at slots 0 and 1. No other destination slot is
written.

Worst case: 3D array coordinates use 4 slots. A 64-bit value pair and a
64-bit compare pair add 4 slots. The total is 8 slots. The form fits its
bank with nothing to spare. This bound supports the one-bank source
guarantee for iatom.

## 9. Gradient form — tex sample with explicit derivatives (txd)

txd has no funct3 of its own in the current pin. The funct3 space is
exhausted. The form takes a funct3 in the re-encoding. This table gives
its layout for that re-encoding.

Source, worst case 15 slots. The worst case is a 3D array form with
shadow, min-lod, and offset.

| slots | content |
|---|---|
| 0–2 | coordinates |
| 3 | array layer |
| 4–6 | ddx, one component for each spatial dimension |
| next… | ddy, one component for each spatial dimension |
| next | comparator, shadow forms only |
| next | min-lod, when present |
| next… | offset components |

A 2D form stages 8 slots before the scalar tail. The count is 4 + 2 + 2
slots. That is one bank without the tail. It is two banks with the tail.

The 3D form requires the second source bank. It is the only texture form
with that requirement. The two-bank source exists for that case.

Destination: §5.

## 10. Summary of bank usage

| form | src banks | dst banks |
|---|---|---|
| sample / sample_lod / sample_bias | 1, or 2 in the full worst case | 1 |
| gather | 1–2 | 1 |
| fetch / load | 1 | 1 |
| store | 1 | — |
| txd | 1–2 | 1 |
| stex, all forms | as tex | 1 |
| iatom | 1 | 1 |
