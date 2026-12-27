# NVIDIA Per-Data-Type Compute Throughput — Blackwell (B200 / RTX 5090), Hopper (H100), Ada (RTX 4090)

All figures are **vendor peak (theoretical) rates**, not measured/real-world sustained rates — no source below is a benchmark. "Real-world" in the mission sense = the shipping parts' published peaks. TFLOPS = FP operations; TOPS = integer operations. Tensor figures are **dense unless labelled sparse**; NVIDIA's datacenter datasheets headline the *sparse* (2:4 structured sparsity) number, which is exactly 2× dense. FMA counts as 2 FLOPs throughout.

## Summary

- **FP32 vector is a minor part of every headline.** B200 (HGX): 75 TFLOPS FP32 vs 2,250 dense FP16 tensor; RTX 5090: 104.8 TFLOPS FP32 vs 209.5 dense FP16 tensor (FP32 accumulate); H100 SXM: 67 TFLOPS FP32 vs 989 dense FP16 tensor.
- **FP64 split verified exactly as expected:** GeForce/GB202 = **1:64** (2 FP64 cores/SM, explicitly "for program correctness"), datacenter GH100/GB100 = **1:2** for vector FP64, and H100 *tensor* FP64 (67) actually equals its FP32 rate.
- **Per-SM per-clock, FP32 = 128 results/clock/SM on every part from CC 8.6 onward** (CC 8.0 A100 = 64). What changes is everything else: FP64 is 64 (CC 9.0/10.0), 32 (8.0) or 2 (8.6/8.9/10.3/12.x); MUFU/SFU is 16 everywhere (1/8 of FP32).
- **Consumer tensor FP16/FP8 with FP32 accumulate is halved** vs FP16 accumulate on GeForce (Ada and Blackwell alike) — a GeForce-only cap datacenter parts do not have.
- **INT32:** dedicated, concurrently-issuable INT32 pipes on Volta/Turing/A100/Hopper (64/SM on H100, i.e. ½ the FP32 result rate for multiply); consumer Ampere/Ada make half the lanes shared FP32/INT32; consumer Blackwell (GB202) unifies all 128 lanes as FP32-*or*-INT32, restoring a 1:1 peak INT32 rate but **not** concurrent additive throughput.

---

## Findings

### 1. Headline throughput per data type

#### 1a. Headline table (dense; sparse = 2× dense for tensor rows)

| Data type | B200 — HGX/DGX (1,000 W) | B200 — in GB200 (1,200 W) | RTX 5090 (GB202, CC 12.0) | H100 SXM (GH100, CC 9.0) | RTX 4090 (AD102, CC 8.9) |
|---|---|---|---|---|---|
| FP64 (vector) | **37** | **40** | **1.64** (=104.8/64) | **34** | **1.29** |
| FP64 Tensor | **37** | **40** | ~0 / minimal¹ | **67** | ~0 / minimal¹ |
| FP32 (vector, CUDA cores) | **75** | **80** | **104.8** | **67** | **82.6** |
| TF32 Tensor | 1,100 (2,200 sparse) | 1,250 (2,500 sparse) | 104.8 (209.5 sparse) | 495 (989 sparse) | 82.6 (165.2 sparse) |
| FP16 / BF16 Tensor, FP32 acc | 2,250 (4,500 sparse) | 2,500 (5,000 sparse) | 209.5 (419 sparse) | 989 (1,979 sparse) | 165.2 (330.4 sparse) |
| FP16 Tensor, FP16 acc | = FP32-acc rate (no halving) | = FP32-acc rate | 419 (838 sparse) | = FP32-acc rate | 330.3 (660.6 sparse) |
| FP8 Tensor, FP32 acc | 4,500 (9,000 sparse) | 5,000 (10,000 sparse) | 419 (838 sparse) | 1,979 (3,958 sparse) | 330.3 (660.6 sparse)² |
| FP8 Tensor, FP16 acc | = FP32-acc rate | = FP32-acc rate | 838 (1,676 sparse) | = FP32-acc rate | 660.6 (1,321 sparse)² |
| INT8 Tensor | 4,500 TOPS (9,000 sparse) | 5,000 TOPS (10,000 sparse) | 838 TOPS (1,676 sparse) | 1,979 TOPS (3,958 sparse) | 660.6 TOPS (1,321 sparse)² |
| FP4 Tensor (context) | 9,000 (18,000 sparse) | 10,000 (20,000 sparse) | 1,676 (3,352 sparse)³ | — | — |
| FP16/BF16 **non-tensor** (CUDA cores) | ≈ FP32 rate⁴ | ≈ FP32 rate⁴ | **104.8** (= FP32) | ≈ 2× FP32⁴ (see §3) | **82.6** (= FP32) |

¹ GeForce/GB202 and Ada: NVIDIA states only that "a very minimal number of FP64 Tensor Cores are included for program correctness" — no TFLOPS figure is published. Do not quote a number.
² RTX 4090 FP8/INT8 accumulate split is from secondary transcriptions of the Ada whitepaper table; the FP16-accumulate FP8 figure (660.6 dense) is the one behind NVIDIA's marketed "1,321 AI TOPS" (sparse). Flagged secondary.
³ NVIDIA's marketed "3,352 AI TOPS" for the RTX 5090 is this **sparse FP4** number — not INT8.
⁴ See §3/§4: the CUDA-guide half2 throughput implies 1× FP32 FLOPs on CC 10.0 and 2× on CC 9.0; NVIDIA does not publish a non-tensor FP16 TFLOPS line for B200/H100 in the product tables cited. Flagged as derived, not a published headline.

**Sources for 1a**
- B200 HGX column — Lenovo Press product guide republishing NVIDIA's HGX B200 datasheet (FP64 37, FP64 Tensor 37, FP32 75, TF32 1.1/2.2 PF, BF16/FP16 2.25/4.5 PF, FP8 4.5/9 PF, INT8 4.5/9 POPS, FP4 9/18 PF, "without/with structural sparsity"): https://lenovopress.lenovo.com/lp2226-thinksystem-nvidia-b200-180gb-1000w-gpu — read 2026-11-28, index + live fetch.
- B200 GB200 column — NVIDIA Blackwell datasheet (per-GPU GB200 column: FP32 80, FP64/FP64 Tensor 40; all tensor rows printed sparse, dense = ½): https://www.tomorrow-net.co.jp/cms_k6TztgC2/wp-content/uploads/2025/03/blackwell-datasheet-3645868-1.pdf — read 2026-11-28, index only (PDF hosted on a third-party mirror; treat as NVIDIA datasheet content, mirror-flagged).
- H100 SXM column — NVIDIA official H100 product page, "* With sparsity" (FP64 34, FP64 Tensor 67, FP32 67, TF32 989*, BF16 1,979*, FP16 1,979*, FP8 3,958*, INT8 3,958*): https://www.nvidia.com/en-us/data-center/h100/?srsltid=AfmBOoqWAaX8PZwmHBIh0JCR_r5nQbL51HvL51FPB8KiXzFSJvyJlGUz — read 2026-11-28, verified via fetch. Dense = starred value ÷ 2.
- RTX 5090 column — NVIDIA RTX Blackwell whitepaper v1.1, Appendix A (170 SMs, 21,760 CUDA cores, 2,407 MHz boost, FP32 non-tensor 104.8; tensor dense/sparse pairs as tabulated): https://images.nvidia.com/aem-dam/Solutions/geforce/blackwell/nvidia-rtx-blackwell-gpu-architecture.pdf — read 2026-11-28, index; tensor-row transcription cross-checked at https://aiwiki.ai/wiki/nvidia_geforce_rtx_5090 (secondary).
- RTX 4090 column — Ada whitepaper figures as transcribed by secondary sources (FP32 82.6, FP16 tensor FP32-acc 165.2, FP16-acc 330.3): https://www.spheron.network/blog/rtx-4090-for-ai-ml/ and https://vast.ai/pricing/gpu/RTX-4090 — read 2026-11-28, index, **secondary**.

#### 1b. FP32 vector TFLOPS — cores, SMs, clock (the arithmetic behind the headline)

Peak FP32 = CUDA cores × 2 (FMA) × boost clock. Every part below has **128 FP32 CUDA cores/SM**, so FP32/SM/clock = 256 FLOPs.

| Part | SMs | FP32 CUDA cores | Boost clock used | FP32 TFLOPS (check) |
|---|---|---|---|---|
| B200 (HGX) | **148**⁵ | 18,944⁵ | ≈1.98 GHz implied by 75 TFLOPS⁵ | 75 (18,944×2×1.98 GHz ≈ 75.0) |
| RTX 5090 | 170 | 21,760 | 2.407 GHz (whitepaper; product page rounds to 2.41) | 104.8 (21,760×2×2.407 GHz = 104.75) |
| H100 SXM | 132 | 16,896 | ≈1.98 GHz implied by 67 TFLOPS | 67 (16,896×2×1.98 GHz ≈ 66.9) |
| RTX 4090 | 128 | 16,384 | 2.52 GHz | 82.6 (16,384×2×2.52 GHz = 82.58) |

⁵ **Flagged secondary / not NVIDIA-published.** NVIDIA's B200 product materials omit SM and CUDA-core counts. 148 SMs / 18,944 cores / 592 Tensor Cores is TechPowerUp's database entry: http://www.techpowerup.com/gpu-specs/b200-sxm-192-gb.c4210 — read 2026-11-28, index. It is consistent with the official 75 TFLOPS at a ~1.98 GHz boost and with 74-of-80 SMs enabled per die × 2 dies, but treat the SM count itself as unverified-by-NVIDIA. (Launch-day reports of 160 SMs / 20,480 cores describe the full physical dual-die configuration, not the enabled count.)
- H100 SM/core counts are official — NVIDIA Hopper in-depth: 132 SMs, 128 FP32 cores/SM, 16,896 FP32 cores/GPU: https://developer.nvidia.com/blog/nvidia-hopper-architecture-in-depth/?ref=blog.dialoglabor.solutions — read 2026-11-28, index.
- RTX 5090 counts/clock are official — NVIDIA product page (21,760 CUDA cores, boost 2.41 GHz, 3,352 AI TOPS): https://www.nvidia.com/en-us/geforce/graphics-cards/50-series/rtx-5090/ — read 2026-11-28, index; and the RTX Blackwell whitepaper above.

**GB200 note:** a GB200 Grace Blackwell Superchip contains **2× B200 GPUs** + 1 Grace CPU; the per-GPU figures in the GB200 column above are higher than HGX because that configuration is rated to 1,200 W/GPU vs 1,000 W for HGX. The GB200 NVL72 rack total is 72 GPUs. Do not divide NVL72 totals by anything other than 72.

### 2. The FP64 split: consumer 1:64 vs datacenter 1:2 — verified

| Part / CC | FP32 vector | FP64 vector | Ratio FP64:FP32 | FP64 cores/SM |
|---|---|---|---|---|
| RTX 5090 / GB202, CC 12.0 | 104.8 | 1.64 | **1:64** | **2** |
| RTX 4090 / AD102, CC 8.9 | 82.6 | 1.29 | **1:64** | 2 |
| H100 / GH100, CC 9.0 | 67 | 34 | **≈1:2** (34/67) | 64 |
| B200 HGX / GB100, CC 10.0 | 75 | 37 | **≈1:2** (37/75) | 64 (implied by CC 10.0 guide rate) |
| B200 in GB200, CC 10.0 | 80 | 40 | **1:2 exactly** | 64 |

- The expected pattern is **confirmed exactly**. The CUDA Programming Guide's compute-capability table gives "Ratio of FP32 to FP64 Throughput" as 2:1 for CC 8.0, 9.0 and (by column inheritance) 10.0, and 64:1 for CC 8.6, 8.9, 10.3 and 12.x: https://docs.nvidia.com/cuda/cuda-programming-guide/05-appendices/compute-capabilities.html — read 2026-11-28, index. Note CC **10.3 (B300/Blackwell Ultra) flips back to 64:1** in that table — do not assume all datacenter Blackwell is 1:2. (Secondary corroboration: NVIDIA's CCCL FP guide states 1:2 on "A100, H100 and B200" and 1:64 on "L40S, B300, RTX PRO 6000 Blackwell and the consumer GPUs": https://nvidia.github.io/cccl/unstable/libcudacxx/extended_api/fp/fp_optimization_guide.html)
- Consumer mechanism, in NVIDIA's own words (RTX PRO Blackwell whitepaper, same GB202 silicon): "The GB202 GPU also includes 384 FP64 Cores (two per SM)… The FP64 TFLOP rate is 1/64th the TFLOP rate of FP32 operations. The small number of FP64 Cores are included to ensure any programs with FP64 code operate correctly. Similarly, a very minimal number of FP64 Tensor Cores are included for program correctness." Full GB202 = 192 SMs × 2 = 384; RTX 5090 (170 SMs) has 340. Source: https://www.nvidia.com/content/dam/en-zz/Solutions/design-visualization/quadro-product-literature/pdf/NVIDIA-RTX-Blackwell-PRO-GPU-Architecture-v1_1.pdf — read 2026-11-28, index.
- Datacenter asymmetry worth noting: on H100, **FP64 Tensor (67) = FP32 vector (67) = 2× FP64 vector (34)** — tensor FP64 is the fastest FP64 path. On B200, FP64 Tensor = FP64 vector (37 = 37), so there is no tensor bonus for FP64. Both from the official tables in §1a.
- RTX 5090/4090 FP64 TFLOPS (1.637 / 1.290) are TechPowerUp-database values, i.e. FP32 ÷ 64 at boost — NVIDIA does not print an FP64 TFLOPS line for GeForce: https://topcpu.net/en/gpu-c/geforce-rtx-4090-vs-geforce-rtx-5090 (TechPowerUp mirror) — read 2026-11-28, index, **secondary but arithmetic-exact** given the whitepaper's 1/64 statement.

### 3. Per-SM per-clock instruction throughput by compute capability

Source: CUDA C++ Best Practices Guide 13.5, **Table 5, "Throughput of Native Arithmetic Instructions (Number of Results per Clock Cycle per Multiprocessor)"** — https://docs.nvidia.com/cuda/cuda-c-best-practices-guide/index.html#throughput-of-native-arithmetic-instructions — read 2026-11-28, verified via fetch (table at lines 2010–2066). The guide warns these are *max theoretical* rates, in some cases "only achieved via specific sequences of instructions." Blank cells in the HTML table inherit the value to their left; the values below are read on that basis. Ratios are relative to FP32 = 1 (in *results*, i.e. scalar operations, per clock per SM).

| Operation (results/clock/SM) | CC 8.0 (A100) | CC 8.6 / 8.9 (RTX 3090 / 4090) | CC 9.0 (H100) | CC 10.0 (B200) | CC 10.3 (B300) | CC 12.0 / 12.1 (RTX 5090) | Ratio to FP32 (9.0 / 10.0 / 12.0) |
|---|---|---|---|---|---|---|---|
| FP32 add/mul/FMA | 64 | 128 | 128 | 128 | 128 | 128 | 1 / 1 / 1 |
| FP64 add/mul/FMA | 32 | 2 | 64 | 64 | 2 | 2 | 0.5 / 0.5 / **0.015625 (1/64)** |
| FP16×2 (half2) add/mul/FMA — *half2 results* | 128 | 64 | 128 | 64 | 64 | 64 | see below |
| FP16 scalar ops implied (×2 halves) | 256 | 128 | 256 | 128 | 128 | 128 | 4 / 1 / 1 in ops; **2 / 1 / 1 in FLOPs**⁶ |
| INT32 add/subtract | 128⁷ | 128⁷ | 128⁷ | 128⁷ | 128⁷ | 128⁷ | 1 (guide max)⁷ |
| INT32 multiply / multiply-add (IMAD) | 64 | 64 | 64 | 64 | 64 | 64 | 1 (8.0) / 0.5 / 0.5 / 0.5 |
| INT32 shift, logic (LOP3), min/max⁸ | 64 | 64 | 64 (min/max 128) | 64 (min/max 128) | 64 | 64 (min/max 128) | 0.5, min/max up to 1 on 9.0+ |
| FP32 special functions — MUFU (rcp, rsqrt, lg2, ex2, sin, cos) | 16 | 16 | 16 | 16 | 16 | 16 | **0.125 (1/8) everywhere** |
| Conversions to/from FP64 | 16 | 2 | 16 | 16 | 2 | 2 | tracks the FP64 pipe |

⁶ FLOP ratio: an FP32 FMA result = 2 FLOPs and a half2 FMA result = 2 halves × 2 FLOPs = 4 FLOPs. So CC 9.0: 128 half2 × 4 = 512 FP16 FLOPs/clk/SM vs 128 × 2 = 256 FP32 FLOPs/clk/SM → FP16 CUDA-core FLOPs = 2× FP32. CC 8.6/8.9, 10.0, 12.0: 64 × 4 = 256 → **1× FP32**. CC 8.0: 128 × 4 = 512 vs 128 FP32 FLOPs → 4×… in ops, 2× in FLOPs vs its own 64-result FP32 (64×2=128 FLOPs → 512/128 = 4×). **Correction to the table's shorthand:** for CC 8.0 the FP16:FLOP ratio is 4, not 2; the "2 / 1 / 1" in the row above refers to 9.0 / 10.0 / 12.0 only.
⁷ **Read with care.** Table 5 (CUDA 13.5, restructured) prints a single value of 128 for `add.s32` spanning all listed CCs. This is a *maximum-throughput-with-the-right-sequence* figure, not a core count: the Hopper whitepaper lists **64 dedicated INT32 cores/SM** on H100 (see §5), and earlier CUDA guide versions printed lower INT-add values for several CCs. Use 64/SM as the dedicated-pipe rate for H100 and 128 only as the guide's stated ceiling. Flagged as a guide-version discrepancy.
⁸ Min/max: Table 5 shows 128 for FP32/INT32 min/max appearing at CC 9.0/10.0 and 12.0 in different rows (FP32 min/max is 64 again on 12.0, INT32 min/max 128 on 9.0+); the collapsed HTML rendering makes exact column attribution for these two rows less certain than for the FP32/FP64/MUFU rows. Flagged.

**Cross-checks (independent of Table 5):**
- FP32 128/SM on H100 and FP64 64/SM match the Hopper whitepaper core counts exactly (128 FP32, 64 FP64 cores/SM): https://developer.nvidia.com/blog/nvidia-hopper-architecture-in-depth/?ref=blog.dialoglabor.solutions
- FP64 2/SM on GB202 matches the RTX Blackwell whitepaper's "two FP64 cores per SM" (§2).
- A secondary transcription of the same guide table (Fixstars, citing CUDA 13.0) gives CC 9.0 vs CC 12.0: FP64 64 vs 2, FP32 128 vs 128 — agreeing on the rows that matter: https://blog.us.fixstars.com/what-kind-of-gpu-is-the-nvidia-rtx-pro-6000-blackwell-max-q/
- MUFU = 16/SM = 4 per SM sub-partition (SMSP), i.e. one MUFU warp instruction every 8 cycles per scheduler — consistent across all CCs in the table; no generation in scope raises it.

**What this means in TFLOPS:** multiply results/clock/SM × SMs × clock × (2 if FMA). E.g. RTX 5090 FP64: 2 × 170 × 2.407 GHz × 2 = 1.64 TFLOPS ✓; H100 FP32: 128 × 132 × ~1.98 GHz × 2 = 67 ✓.

### 4. Tensor-core vs CUDA-core split

**Essentially all headline FP16/BF16/FP8 throughput is Tensor Core.** The CUDA (vector) pipes contribute only the non-tensor row:

| Part | FP16/BF16 tensor, dense (FP32 acc) | FP16 non-tensor (CUDA cores) | Tensor share of the two combined | FP8 tensor, dense (FP32 acc) |
|---|---|---|---|---|
| B200 (HGX) | 2,250 | ≈75 (= FP32 rate, CC 10.0 half2 = 1×)⁴ | ≈97% | 4,500 |
| H100 SXM | 989 | ≈134 (= 2× FP32, CC 9.0 half2 = 2×)⁴ | ≈88% | 1,979 |
| RTX 5090 | 209.5 | 104.8 (= FP32 rate) | ≈67% | 419 |
| RTX 4090 | 165.2 | 82.6 (= FP32 rate) | ≈67% | 330.3² |

⁴ Derived from §3's half2 rates × SMs × clock, **not** a published NVIDIA headline for B200/H100 — flagged. For the GeForce parts the non-tensor FP16 figure *is* published in the architecture whitepapers (RTX 5090: "Peak FP16 TFLOPS (non-Tensor) 104.8"; RTX 4090: 82.6) and equals FP32 exactly.

Key structural points:
- **Consumer CUDA-core FP16 = 1:1 with FP32, not 2:1.** Despite packed half2 execution, GB202/AD102 deliver the same *FLOP* rate for FP16 as for FP32 on CUDA cores (64 half2 results/clock/SM, §3). The old Pascal-era "FP16 = 2× FP32 on CUDA cores" does not apply; and on GeForce the FP16 vector rate is sometimes misreported as 2× by databases that double-count half2.
- **Datacenter Hopper is the exception:** CC 9.0's half2 rate (128/clock/SM) gives CUDA-core FP16 = 2× FP32 FLOPs. CC 10.0 (B200) drops back to 1× in the guide table — so on B200, non-tensor FP16 ≈ FP32 ≈ 75 TFLOPS, and *all* of the 30× gap to the 2,250 TFLOPS headline is Tensor Cores.
- **GeForce FP32-accumulate halving (tensor):** on RTX 4090 and RTX 5090, FP16/BF16/FP8 tensor math accumulating in FP32 runs at **half** the FP16-accumulate rate (5090: 209.5 vs 419 dense; 4090: 165.2 vs 330.3). Datacenter H100/B200 publish a single tensor rate with no such halving (H100 FP16 = 989 dense for either accumulate precision, per the Hopper whitepaper as transcribed in secondary comparisons). This is the single biggest hidden consumer-vs-datacenter tensor difference after FP64. FP4 and INT8 on the 5090 are *not* halved (INT8 dense 838 = the FP16-acc FP8 rate).
- **TF32** exists only on Tensor Cores; there is no CUDA-core TF32 path. Its dense rate is ½ the FP16 tensor rate on H100/B200, but on GeForce it collapses to the FP32 vector rate (5090: 104.8; 4090: 82.6) because of the FP32-accumulate halving applied twice over.
- Sparse figures are Tensor-Core-only (2:4 structured sparsity in the matrix operand); CUDA-core rates never have a sparse variant.

### 5. INT32 vs FP32: same pipes or separate pipes?

It depends on the generation — there is no single answer, which is precisely why INT32 peaks are often misquoted:

| Generation | Organisation | INT32 peak vs FP32 | Concurrent FP32+INT32? |
|---|---|---|---|
| Volta (GV100) / Turing (CC 7.x) | **Separate dedicated INT32 cores**, 64/SM alongside 64 FP32/SM | Multiply/add ≈ **1:1** in results/clock (64 vs 64) | **Yes** — Turing whitepaper: a "new independent integer datapath that can execute instructions concurrently with the floating-point math datapath"; RTX 2080 Ti quoted "14.2 TFLOPS FP32" and "14.2 TIPS concurrent with FP, through independent integer execution unit" |
| Ampere datacenter — A100 (CC 8.0) | Separate 64 INT32/SM alongside 64 FP32/SM | **1:1** (64 vs 64 results) | Yes |
| Ampere/Ada consumer (CC 8.6/8.9) | **128 lanes/SM: 64 FP32-only + 64 shared FP32/INT32** | INT32 = 64/clock = **½ FP32** (128) | Only partially — the 64 shared lanes must choose FP32 *or* INT32 each cycle; the 64 FP32-only lanes cannot do INT32 |
| Hopper — H100 (CC 9.0) | **Separate dedicated INT32 cores, 64/SM**, alongside 128 FP32/SM (Hopper whitepaper core counts) | IMAD = 64/clock = **½ FP32**; simple add ceiling 128 in guide Table 5⁷ | Yes, FP32 and INT32 pipes are distinct (issue-slot contention aside) |
| Blackwell datacenter — B200 (CC 10.0) | Guide rates identical to CC 9.0 (FP32 128, IMAD 64, FP64 64). Per-SM INT32 core count **not published by NVIDIA**; secondary sources claiming "128 INT32 cores/SM" for B200 could not be verified against an NVIDIA document — **flagged unverified** | IMAD **½ FP32** per guide | Presumed separate as on Hopper — **not explicitly verified** |
| Blackwell consumer — GB202 (CC 12.0) | **Fully unified: all 128 lanes/SM are FP32/INT32 cores** (vs Ada's 64+64 split) | Peak INT32 (non-tensor) = **104.8 TOPS on RTX 5090 = 1:1 with FP32** in the whitepaper spec table | **No** — whitepaper v1.1 note: "the unified cores can only operate as either FP32 or INT32 cores in any given clock cycle." The 1:1 is an either/or peak, not additive. NVIDIA claims "many integer instructions" at up to 2× Ada's throughput; per the guide, the doubling applies to specific ops (add, min/max, compare), **not** IMAD/shift/logic, which stay at 64/clock |

Sources for §5:
- Turing whitepaper (concurrent FP32/INT32, 64+64 cores/SM, 2080 Ti 14.2 TFLOPS + 14.2 TIPS concurrent), via NVIDIA forum quotation: https://forums.developer.nvidia.com/t/is-it-possible-to-have-fp-unit-and-int-unit-in-a-same-core-work-in-parallel/71086/8 — read 2026-11-28, index (whitepaper PDF itself: https://www.nvidia.com/content/dam/en-zz/Solutions/design-visualization/technologies/turing-architecture/NVIDIA-Turing-Architecture-Whitepaper.pdf, as linked there).
- H100 INT32 cores/SM = 64 — NVIDIA Hopper in-depth: https://developer.nvidia.com/blog/nvidia-hopper-architecture-in-depth/?ref=blog.dialoglabor.solutions — read 2026-11-28, index.
- GB202 unification + either/or caveat — RTX Blackwell whitepaper v1.1 INT-operation note, via NVIDIA forum quotation: https://forums.developer.nvidia.com/t/blackwell-integer/320578?page=7 — read 2026-11-28, index; corroborated by TechPowerUp's RTX 5090 architecture review ("Unlike Ada… Blackwell SM features concurrent FP32+INT32 capability on all 128 SIMD units" — note TechPowerUp's word "concurrent" here means *capability on each unit*, not simultaneous issue; the whitepaper's either/or note governs): https://www.techpowerup.com/review/msi-geforce-rtx-5090-suprim-liquid/2.html
- Consumer Ampere/Ada 64+64 lane split — secondary (NVIDIA forum / architecture reviews); the Ada whitepaper SM diagram shows 64 FP32+INT32 and 64 FP32-only units per SM. Flagged secondary.

**Bottom line for Q5:** "Dedicated INT32 at 1:1" is true only for Volta/Turing/A100, where FP32 itself was 64/SM. From Hopper onward the dedicated INT32 pipe is 64/SM against 128 FP32/SM (½ rate for multiply-class ops). Consumer Blackwell restores a nominal 1:1 INT32 *peak* by unification, but because the lanes are shared, a mixed FP32+INT32 workload cannot exceed the combined 128 results/clock/SM — unlike Turing/Hopper, where the two pipes' peaks are (issue permitting) additive.

---

## Could not verify / open questions

1. **B200 SM count, CUDA-core count, boost clock, INT32 cores/SM** — NVIDIA publishes none of these for B200. 148 SMs / 18,944 cores is TechPowerUp (secondary, internally consistent with the official 75 TFLOPS FP32). The implied ~1.98 GHz boost is derived, not published.
2. **B200/H100 non-tensor FP16 TFLOPS** — not printed in the product tables; values in §4 are derived from the CUDA guide's half2 throughput (CC 9.0 = 2× FP32 FLOPs, CC 10.0 = 1×). Treat as derived estimates.
3. **RTX 4090 FP8/INT8 accumulate split and several Ada tensor rows** — taken from secondary transcriptions of the Ada whitepaper, not read directly from NVIDIA's PDF in this run.
4. **Guide Table 5 INT32-add = 128 and the min/max rows** — the CUDA 13.5 table's restructured/spanning layout makes these rows less certain than FP32/FP64/MUFU; the INT-add figure conflicts with whitepaper dedicated-core counts (64/SM on H100) and with earlier guide versions. See footnote 7.
5. **CC 10.0 vs 12.0 naming:** the mission's "10.0/12.0" pairing is correct — B200 = CC 10.0, RTX 5090 = CC 12.0 — but note CC 10.3 (B300) has a *different* FP64 rate (2/clock, 64:1) from CC 10.0 (64/clock, 2:1) in both NVIDIA tables. Architecture name alone does not determine the FP64 ratio; the specific CC/SKU does.
6. **Sustained/real-world benchmark rates** (e.g. achieved cuBLAS GEMM TFLOPS) were out of scope of the authoritative sources requested; all numbers here are peaks. Achieved dense GEMM is typically 85–98% of tensor peak on H100/B200 and lower on GeForce FP32-accumulate paths, but no benchmark source was verified in this run — do not quote an achieved figure from this report.
7. The NVIDIA Blackwell datasheet PDF was read via a third-party mirror (tomorrow-net.co.jp) in the index; its per-GPU table agrees with Lenovo's republication and NVIDIA's HGX totals, but the canonical nvidia.com PDF was not fetched directly.

## Sources

| # | Source | URL (verbatim) | Read | Flag |
|---|---|---|---|---|
| 1 | NVIDIA H100 product page (official specs) | https://www.nvidia.com/en-us/data-center/h100/?srsltid=AfmBOoqWAaX8PZwmHBIh0JCR_r5nQbL51HvL51FPB8KiXzFSJvyJlGUz | 2026-11-28 | verified via fetch |
| 2 | Lenovo Press, ThinkSystem HGX B200 product guide (NVIDIA datasheet republication) | https://lenovopress.lenovo.com/lp2226-thinksystem-nvidia-b200-180gb-1000w-gpu | 2026-11-28 | verified via fetch |
| 3 | NVIDIA Blackwell datasheet (GB200 vs HGX B200 per-GPU table) | https://www.tomorrow-net.co.jp/cms_k6TztgC2/wp-content/uploads/2025/03/blackwell-datasheet-3645868-1.pdf | 2026-11-28 | index, mirror-hosted |
| 4 | CUDA C++ Best Practices Guide 13.5, Table 5 (throughput of native arithmetic instructions) | https://docs.nvidia.com/cuda/cuda-c-best-practices-guide/index.html#throughput-of-native-arithmetic-instructions | 2026-11-28 | verified via fetch |
| 5 | CUDA Programming Guide, Compute Capabilities (FP32:FP64 ratio table) | https://docs.nvidia.com/cuda/cuda-programming-guide/05-appendices/compute-capabilities.html | 2026-11-28 | index |
| 6 | NVIDIA RTX Blackwell GPU Architecture whitepaper v1.1 (GeForce, GB202, RTX 5090 Appendix A) | https://images.nvidia.com/aem-dam/Solutions/geforce/blackwell/nvidia-rtx-blackwell-gpu-architecture.pdf | 2026-11-28 | index |
| 7 | NVIDIA RTX PRO Blackwell GPU Architecture whitepaper v1.1 (GB202 FP64 note: 2/SM, 1/64) | https://www.nvidia.com/content/dam/en-zz/Solutions/design-visualization/quadro-product-literature/pdf/NVIDIA-RTX-Blackwell-PRO-GPU-Architecture-v1_1.pdf | 2026-11-28 | index |
| 8 | NVIDIA GeForce RTX 5090 product page | https://www.nvidia.com/en-us/geforce/graphics-cards/50-series/rtx-5090/ | 2026-11-28 | index |
| 9 | NVIDIA Hopper Architecture In-Depth (H100 SM core counts) | https://developer.nvidia.com/blog/nvidia-hopper-architecture-in-depth/?ref=blog.dialoglabor.solutions | 2026-11-28 | index |
| 10 | TechPowerUp GPU Database, NVIDIA B200 (148 SM / 18,944 cores) | http://www.techpowerup.com/gpu-specs/b200-sxm-192-gb.c4210 | 2026-11-28 | index, secondary |
| 11 | TechPowerUp data via topcpu (RTX 5090/4090 FP64, FP16, FP32) | https://topcpu.net/en/gpu-c/geforce-rtx-4090-vs-geforce-rtx-5090 | 2026-11-28 | index, secondary |
| 12 | Fixstars blog, RTX PRO 6000 Blackwell vs H100 PCIe (guide-table transcription, CC 12.0 vs 9.0) | https://blog.us.fixstars.com/what-kind-of-gpu-is-the-nvidia-rtx-pro-6000-blackwell-max-q/ | 2026-11-28 | index, secondary |
| 13 | NVIDIA CCCL FP Optimization Guide (FP64 1:2 vs 1:64 per part) | https://nvidia.github.io/cccl/unstable/libcudacxx/extended_api/fp/fp_optimization_guide.html | 2026-11-28 | index |
| 14 | NVIDIA Turing whitepaper excerpts (concurrent INT32/FP32) via Developer Forum | https://forums.developer.nvidia.com/t/is-it-possible-to-have-fp-unit-and-int-unit-in-a-same-core-work-in-parallel/71086/8 | 2026-11-28 | index, secondary quotation |
| 15 | RTX Blackwell whitepaper INT-unification note via Developer Forum | https://forums.developer.nvidia.com/t/blackwell-integer/320578?page=7 | 2026-11-28 | index, secondary quotation |
| 16 | RTX 4090 tensor table transcriptions (Spheron / Vast.ai) | https://www.spheron.network/blog/rtx-4090-for-ai-ml/ | 2026-11-28 | index, secondary |
| 17 | RTX 5090 whitepaper tensor-table transcription (AI Wiki) | https://aiwiki.ai/wiki/nvidia_geforce_rtx_5090 | 2026-11-28 | index, secondary |
