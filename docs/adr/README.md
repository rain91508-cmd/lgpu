# ADR set

Decisions that are hard to reverse, surprising without context, and
a real trade-off among genuine alternatives. Each entry names its
homes (where the mechanism lives) and dependents (what restates or
consumes it). A superseding entry replaces the ruled text; the
superseded entry stays.

ADR-0016 (2026-12-28, queue Q8.1) is the first ADR past the
extracted set; ADR-0017 (Q8.2) extends it. ADR-0001 to ADR-0015 were extracted on 2026-12-28 (queue Q11) from
the D-ISA-1 to D-ISA-15 bullet list that stood in ISA spec
section 11. The source identifier stays in each ADR header so old
references in records and in the Mesa tree resolve by search. New
references use the ADR identifier.

| ADR | Title | Status |
|---|---|---|
| [ADR-0001](ADR-0001-rv64-base.md) | RV64 base ISA | Superseded by ADR-0015 |
| [ADR-0002](ADR-0002-amo-only-no-lr-sc.md) | AMOs only, no LR/SC | Accepted |
| [ADR-0003](ADR-0003-scoreboard-interlock-no-waitcnt.md) | Scoreboard interlock, no wait counters | Accepted |
| [ADR-0004](ADR-0004-no-vs-export-instruction.md) | No VS export instruction | Accepted |
| [ADR-0005](ADR-0005-kill-deferred-semantics.md) | Deferred kill semantics | Accepted |
| [ADR-0006](ADR-0006-ids-via-csrs.md) | IDs via CSRs, minimal entry registers | Accepted |
| [ADR-0007](ADR-0007-setrecon-standalone-encoding.md) | Standalone setrecon before the branch | Accepted |
| [ADR-0008](ADR-0008-syncwarp-mask-disagreement.md) | Syncwarp mask disagreement is defined | Accepted |
| [ADR-0009](ADR-0009-mask-stack-depth.md) | Mask-stack depth equals the warp-width parameter | Accepted, amended 2026-12-25 |
| [ADR-0010](ADR-0010-warp-width-32.md) | Architectural warp width is 32 threads | Accepted |
| [ADR-0011](ADR-0011-fp16-fp64-base-support.md) | FP16 and FP64 in the base ISA, no packed forms | Accepted, restated by ADR-0015 |
| [ADR-0012](ADR-0012-sfu-precision-contract.md) | SFU precision contract, PTX form | Accepted |
| [ADR-0013](ADR-0013-descriptor-handles-resident-tables.md) | Descriptor handles into resident tables | Accepted, handle width amended by ADR-0015 |
| [ADR-0014](ADR-0014-setrecon-far-and-fs-param-map.md) | Setrecon reach tiers and the FS param-block map | Accepted, amended 2026-12-27 |
| [ADR-0015](ADR-0015-rv32-base-pivot-address-space.md) | RV32 base pivot and 32-bit address space | Accepted |
| [ADR-0016](ADR-0016-dedicated-scalar-tg-per-slice.md) | Dedicated scalar tessellation generator (TG) per slice | Accepted |
| [ADR-0017](ADR-0017-l2-index-arena-append.md) | TG index carriage — L2 index arena append | Accepted |

Supersession chain: ADR-0015 supersedes ADR-0001, restates
ADR-0011, and amends ADR-0002, ADR-0013, and ADR-0014. ADR-0014
extends ADR-0007 and carries the setrecon.xfar and setrecon.wide
amendments. ADR-0009 carries the escape-point amendment.
