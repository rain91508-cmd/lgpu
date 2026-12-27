# SFU Algorithms (D-ISA-12)

The one algorithm per SFU op that the FL model implements and
CL/RTL must reproduce **bit-for-bit** (spec §8, D-ISA-12). The
executable reference is `tools/sfu_ref.py` (every step an exact
binary32 operation on bit patterns); measured errors are in §9
below, produced by `tools/sfu_validate.py`. If this document and
`tools/sfu_ref.py` disagree, that is a bug in one of them — fix
both together.

## 1. Common rules

- All arithmetic is f32 (IEEE-754 binary32, round-to-nearest-even).
  `fmaf(a, b, c)` is a single-rounded fused multiply-add. The only
  other operations are f32 add/sub/mul/div, integer bit operations,
  and the constant tables in §8. **No double precision anywhere** —
  that is what makes the algorithms reproducible in CL/RTL.
- Polynomials are evaluated by Horner in fma form:
  `p = c_n; p = fmaf(p, x, c_{n-1}); …; p = fmaf(p, x, c_0)`,
  coefficients listed lowest-degree first.
- Polynomial coefficients were fitted at 60-digit precision
  (Chebyshev interpolation at Chebyshev–Lobatto nodes, which is
  near-minimax, via mpmath) and rounded to f32. The errors in §9
  are the **measured errors of the final f32 algorithms**, not of
  the real-valued fits.
- Any NaN input produces the canonical quiet NaN `0x7FC00000`.
  Per-op special cases are tabulated in each section.
- Error bounds (D-ISA-12, PTX `.approx` ceilings): `rcp`/`rsqrt`
  ≤ 2 ULP; `exp2`/`log2` ≤ 2 ULP in the primary range;
  `sin`/`cos` ≤ 2^-21.25 ≈ 4.241e-7 absolute error on [-π, π];
  `sqrt.approx` ≤ 2 ULP. ULP is measured against the
  correctly rounded result.

## 2. sfu.rcp

Seed + Newton, three iterations. (The two-iteration form leaves
~110 ULP worst case — the seed's ~5% error needs the third
quadratic step; measured §9.)

```
a = |x|                                   # sign applied at the end
if a is denormal:      xs = a * 2^64,  out = 2^64     # fmul, exact
elif a >= 2^126:       xs = a * 2^-64, out = 2^-64    # result is in
else:                  xs = a,         out = 1        # denormal range
y = bit_float(0x7EF311C7 - bit_int(xs))               # seed
repeat 3 times:  y = y * fmaf(-xs, y, 2.0)
if out != 1: y = y * out                              # fmul
result = copysign(y, x)
```

The high-side scaling is required: for `a >= 2^126` the result is
denormal-range, and a denormal seed/Newton would lose the
mantissa bits the 2-ULP bound is measured in.

Specials: `rcp(±∞) = ±0`; `rcp(±0) = ±∞`; `rcp(NaN) = NaN`.
Negative inputs are the positive algorithm on `|x|` with the sign
reapplied (exact symmetry).

## 3. sfu.rsqrt

Seed + Newton for `y ≈ 1/sqrt(x)`, four iterations. (Three
iterations leave a 3-ULP tail; the fourth brings the worst case
to the bound, §9.) With `h = 0.5 * xs` (exact), each iteration is
exactly:

```
t = y * y            # fmul
y = y * fmaf(-h, t, 1.5)
```

```
if x is denormal:  xs = x * 2^64,  out = 2^32    # fmul, exact
elif x >= 2^126:   xs = x * 2^-64, out = 2^-32   # seed degrades at
else:              xs = x,         out = 1       # the range top
y = bit_float(0x5F3759DF - (bit_int(xs) >> 1)) # seed
h = 0.5 * xs
repeat 4 times: (the two steps above)
if out != 1: y = y * out
```

Specials: `rsqrt(+0) = +∞`; `rsqrt(-0) = -∞`;
`rsqrt(+∞) = +0`; `rsqrt(x) = NaN` for `x < 0` (including `-∞`
and `-0` is *not* in this case — see `-0` above);
`rsqrt(NaN) = NaN`.

## 4. sfu.sqrt.approx

One refinement step on the §3 result. Specials are exact.

```
if x is a special: (table below)
r = rsqrt_positive(x)                 # §3 algorithm, full path
s = x * r                             # fmul
e = fmaf(-s, s, x)                    # residual
s = fmaf(0.5 * e, r, s)               # 0.5*e is an exact fmul
```

Specials: `sqrt(±0) = ±0`; `sqrt(+∞) = +∞`; `sqrt(x) = NaN` for
`x < 0` (including `-∞`); `sqrt(NaN) = NaN`.

## 5. sfu.exp2

Range reduction by an exact integer split, degree-6 minimax on
`[-1/2, 1/2]`, scaling by bit construction. All scalings by powers
of two are exact except the final denormal rounding.

```
n = round_to_nearest_even_int(x)      # exact (x is f32)
f = x - (f32)n                        # fsub, exact
p = P6(f)                             # §8 coefficients, Horner
if n == 128: p = p * 2.0; n = 127     # fmul, exact
if n >= -125:
    result = p * bit_float((n + 127) << 23)           # fmul
else:                                 # denormal-result range
    result = (p * 2^(n+64)) * 2^-64   # two fmuls; first exact,
                                      # second rounds once (denormal)
```

Thresholds (verified against correct rounding of the true
function): `x >= 128 → +∞`, because `2^128` itself rounds to
`+∞` (it exceeds the largest finite f32 by more than half an ULP);
`x <= -150 → +0`, because `2^-150` is exactly half the smallest
denormal and the RNE tie goes to `+0`. The §8 starting values
(129 / -151) were conservative; the exact thresholds are 128 /
-150 and the algorithm's own path agrees with them (n = 128 is
handled above; n ∈ [-150, -126] takes the two-step scale).
`exp2(+∞) = +∞`; `exp2(-∞) = +0`; `exp2(NaN) = NaN`.

## 6. sfu.log2

`atanh` form on a √2-centred decomposition. The division for `s`
is residual-corrected: `m + 1` is not exact in f32 (it drops m's
low bit), and the uncorrected quotient injects up to ~1 ULP of
error in `s`, which measured as 3-ULP results. The correction
represents `m + 1` exactly as `hi + lo` and takes one
residual step, giving `s` to ~0.1 ULP.

```
if x is denormal: xs = x * 2^32, e_adj = -32   # fmul, exact
else:             xs = x,        e_adj = 0
sig = significand_bits(xs); biased = exponent_bits(xs)
if sig >= 0x3504F4:        # 1+f >= sqrt(2)
    m = bit_float((126 << 23) | sig)   # m = (1+f)/2 in [sqrt(2)/2, 1)
    e = biased - 127 + 1 + e_adj
else:
    m = bit_float((127 << 23) | sig)   # m = 1+f in [1, sqrt(2))
    e = biased - 127 + e_adj
num = m - 1                  # fsub, exact (Sterbenz)
hi  = m + 1                  # fadd (rounded)
lo  = m - (hi - 1)           # fsubs, exact: hi + lo == m + 1 exactly
s0  = num / hi               # fdiv
r   = fmaf(-hi, s0, num) - lo * s0     # fma, fmul, fsub
s   = s0 + r / hi                      # fdiv, fadd
t   = s * s                            # fmul
result = fmaf(s, Q5(t), (f32)e)        # §8 coefficients
```

`x = 1` gives exactly `+0` (m = 1, s = 0, e = 0). Specials:
`log2(±0) = -∞`; `log2(x) = NaN` for `x < 0` (including `-∞`);
`log2(+∞) = +∞`; `log2(NaN) = NaN`.

## 7. sfu.sin / sfu.cos on [-π, π]

Exact fold at π/2 using the f32 π (`PI = 0x40490FDB`,
`HALF_PI = 0x3FC90FDB`): for `a = |x| > HALF_PI`,
`y = PI - a` is exact (Sterbenz: `HALF_PI < a <= PI <= 2*PI`),
`sin(x) = sign(x) * sin_poly(y)`, `cos(x) = -cos_poly(y)`;
otherwise `y = a` and the signs are direct. With `t = y * y`
(fmul):

```
sin_poly(y) = y * S6(t)      # §8, degree 6 in t
cos_poly(y) = C6(t)          # §8, degree 6 in t
```

Specials: `sin(±0) = ±0`; `cos(±0) = 1`; `sin(±∞) = cos(±∞) =
NaN` (outside the hardware domain; the compiler reduces larger
arguments in software, §8 of the ISA spec). Inputs with
`|x| > PI` (the f32 value) are outside the contract.

## 8. Coefficients (f32 values; bit patterns in tools/sfu_ref.py)

exp2 `P6(f)`, f ∈ [-1/2, 1/2], degree 6:
`1.0, 0.6931472420692444, 0.24022650718688965,
0.05550297349691391, 0.009618030861020088, 0.0013410000829026103,
0.00015469732170458883`

log2 `Q5(t)`, t ∈ [0, 0.02943725152285941] (t_max = (3-2√2)²),
degree 5: `2.885390043258667, 0.9617967009544373,
0.5770779848098755, 0.4122084677219391, 0.3199191093444824,
0.28289660811424255`

sin `S6(t)`, t ∈ [0, (π/2)²], degree 6:
`1.0, -0.1666666716337204, 0.008333333767950535,
-0.00019841267203446478, 2.7556970962905325e-06,
-2.50305571825038e-08, 1.5411323606162597e-10`

cos `C6(t)`, t ∈ [0, (π/2)²], degree 6:
`1.0, -0.5, 0.0416666679084301, -0.0013888884568586946,
2.4801065592328086e-05, -2.7525101131686824e-07,
1.990768216941774e-09`

## 9. Measured validation (tools/sfu_validate.py)

Method: exhaustive bulk scans (numpy; f32 ops emulated in
float64 and rounded — see the validator header for the
double-rounding caveat), with the worst 1000 candidates per op
re-verified through the exact Fraction path against mpmath true
values; specials checked exactly. The exact-recheck column is
the number of record.

| Op | Inputs (exhaustive) | Worst error (exact recheck) | Bound | Verdict |
|---|---|---|---|---|
| rcp | 2,139,095,039 positive finite (+ specials/sign samples) | 1 ULP at bits 0x03000078 (bulk worst also 1 ULP, 0 over bound) | 2 ULP | PASS |
| rsqrt | 2,139,095,039 positive finite (+ specials) | 2 ULP at bits 0x03E09F84 (bulk worst also 2 ULP, 0 over bound) | 2 ULP | PASS |
| sqrt.approx | 2,139,095,039 positive finite (+ specials) | 2 ULP at bits 0x005E61B7 (bulk worst also 2 ULP, 0 over bound) | 2 ULP | PASS |
| exp2 | 2,249,588,737 inputs with finite result + boundary bands | 1 ULP at bits 0x348A7FAB (bulk worst also 1 ULP, 0 over bound) | 2 ULP | PASS |
| log2 | 2,139,095,039 positive finite (+ specials) | 2 ULP at bits 0x3F367E04 (bulk worst also 2 ULP, 0 over bound) | 2 ULP | PASS |
| sin | 2,157,060,024 inputs in [-π, π] | 1.385e-7 abs at bits 0x3FC7B075 (bulk: 0 inputs over bound) | 4.241e-7 abs | PASS |
| cos | 2,157,060,024 inputs in [-π, π] | 1.668e-7 abs at bits 0x3FDA709D (bulk: 0 inputs over bound) | 4.241e-7 abs | PASS |

Special cases (§2-§7 tables): all checked exactly — ALL OK.

First rsqrt run (before the §3 high-side scaling was added)
measured 3 ULP at exactly one input, bits 0x7F7FFFFE; the scaling
fixed that input class and the row above is the re-run.

All seven ops PASS their D-ISA-12 bounds. Notes: the sin/cos
fit target of 1e-7 max absolute error was not quite met
(measured 1.385e-7 / 1.668e-7 — the residue is f32 Horner rounding,
not fit truncation); both pass the 4.241e-7 bound with >2.5×
margin.
