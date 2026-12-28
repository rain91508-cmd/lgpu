# ADR-0013: Descriptor handles into resident tables

- Status: Accepted, handle width amended by ADR-0015
- Date: 2026-11-28 (user), ruled option (b, revised toward NVIDIA)
- Source identifier: D-ISA-13 (ISA spec section 11 bullet list, extracted 2026-12-28, queue Q11)

## Context

`tex.*` instructions need a descriptor reference form. The security analysis that preceded the ruling: raw addresses would make bad references indistinguishable from shader-shaped bytes, so descriptors could not stay driver-validated (ISA spec section 11 bullet, as drafted).

## Decision

`tex.*` descriptor reference RULED (b, revised toward NVIDIA) 2026-11-28 (user): handles into resident descriptor tables (ISA spec section 5.3) — the NVIDIA bindless model. Two driver-managed tables (image, sampler) in device memory; bases and sizes are CS launch state; a handle is an opaque table offset in an x-register (64-bit as drafted; 32-bit under ADR-0015); hardware bounds-checks handles, so descriptors are always driver-validated and Vulkan image robustness stays implementable. Lavapipe adoption: operand encodings are unchanged from the address draft (same registers, same forms — only the value's meaning and provenance change), the descriptor formats are unchanged (the table is an array of the existing section 6 descriptors, which Lavapipe already builds as memory arrays), and the compiler change is nil — the driver gains a table allocator and publishes handles via the param block (static bindings) or handle arrays (descriptor indexing). Deliberate difference from NVIDIA: image and sampler handles stay separate operands, matching Vulkan's separate image/sampler objects and free sampler reuse across images, rather than one combined texture-object handle.

## Consequences

A handle must be entry-aligned and inside its table; a misaligned or out-of-table handle faults the warp. Per-lane handles are legal and are how non-uniform indexing works. A shader must never see host pointers.

## Homes

ISA spec section 5.3, section 6 (descriptor formats), section 9 (param-block handle area). Top set: docs/spec/top/LGPU_Interface_Formats.md (descriptor tables). Block set: docs/spec/block/LGPU_Block_Function_Lists.md (table build, handle bounds-check).

## Dependents

Code: isa/lgpu_isa.py, tools/gen_enc_h.py, tools/lgpu_enc.h, blocks/sh/lgpu_enc.h, blocks/common/lgpu_m2.h, blocks/common/lgpu_m3.h, blocks/host/lgpu_mem2.c, blocks/tex/lgpu_tex.c, blocks/tex/lgpu_tex_sample.h, blocks/harness/harness_m2.py, blocks/checker/tex_block_diff.py, blocks/checker/tex_refd.c. Plans: LGPU_Block_Validation_Plan.md, Mesa_LGPU_Sim_Plan.md, Shader_ISA_Bringup_Plan.md. Records naming it are append-only and not edited.

## Supersession

Supersedes: the address-draft operand meaning (no separate ADR). Handle width amended by ADR-0015.

## Gaps

The full text of option (a) is not recorded in the spec bullet; the raw-address form is named as the rejected direction.
