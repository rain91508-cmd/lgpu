# SFU Algorithms

All statements in this file are requirements. This file defines one
algorithm for each SFU op. The FL model implements each algorithm. CL
and RTL reproduce each algorithm bit-for-bit. The SFU contract stands in
ISA section 8.

The executable reference is `tools/sfu_ref.py`. Each step in the
reference is an exact binary32 operation on bit patterns. Section 9
gives the measured errors. The validator is `tools/sfu_validate.py`. A
disagreement between this file and the reference is a defect in one of
them.

A fix changes both together.

## 1. Common rules

- All arithmetic is f32. The format is IEEE-754 binary32. The rounding
  mode is round-to-nearest-even.
- `fmaf(a, b, c)` is a single-rounded fused multiply-add. The other
  operations are f32 add, sub, mul, and div. Integer bit operations and
  the §8 constant tables complete the set.
- No double precision exists in any algorithm. This rule makes the
  algorithms reproducible in CL and RTL.
- Polynomials use Horner evaluation in fma form. The form is `p = c_n`,
  then repeated `p = fmaf(p, x, c_{n-1})` steps. The last step is `p = fmaf(p, x, c_0)`. Coefficient lists start at the lowest degree.
- Coefficient fits use 60-digit precision. The fit method is Chebyshev
  interpolation at Chebyshev–Lobatto nodes. The method is near-minimax.
  Coefficients then round to f32.
- Errors in §9 are errors of the final f32 algorithms. They are not
  errors of the real-valued fits.
- Any NaN input produces the canonical quiet NaN `0x7FC00000`. Each op
  section tables its special cases.
- Error bounds are the PTX `.approx` ceilings. ULP error is against the
  correctly rounded result.

| Op | Bound |
|---|---|
| `rcp`, `rsqrt`, `sqrt.approx` | at most 2 ULP |
| `exp2`, `log2` | at most 2 ULP in the primary range |
| `sin`, `cos` on [-π, π] | at most 2^-21.25, about 4.241e-7 absolute |

## 2. sfu.rcp

The algorithm is a seed with three Newton iterations. Two iterations
leave about 110 ULP in the worst case. The seed error is about 5
percent.

The third quadratic step is required. Section 9 gives the measured
error.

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

The high-side scaling is required. For `a >= 2^126`, the result is in
the denormal range. A denormal seed loses mantissa bits. A denormal
Newton step also loses mantissa bits. The 2-ULP bound uses those bits.

Special cases:

- `rcp(±∞) = ±0`
- `rcp(±0) = ±∞`
- `rcp(NaN) = NaN`

A negative input uses the positive algorithm on `|x|`. The sign then
applies again. The symmetry is exact.

## 3. sfu.rsqrt

The algorithm is a seed with four Newton iterations. It computes `y ≈ 1/sqrt(x)`. Three iterations leave a 3-ULP tail. The fourth iteration
brings the worst case to the bound. Section 9 gives the measured error.

The value `h = 0.5 * xs` is exact. Each iteration is exactly:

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

Special cases:

- `rsqrt(+0) = +∞`
- `rsqrt(-0) = -∞`
- `rsqrt(+∞) = +0`
- `rsqrt(x) = NaN` for `x < 0`, with `-∞` included
- `rsqrt(NaN) = NaN`

The `-0` case is not in the `x < 0` case. Its result is `-∞`.

## 4. sfu.sqrt.approx

The algorithm is one refinement step on the §3 result. Special cases are
exact.

```
if x is a special: (table below)
r = rsqrt_positive(x)                 # §3 algorithm, full path
s = x * r                             # fmul
e = fmaf(-s, s, x)                    # residual
s = fmaf(0.5 * e, r, s)               # 0.5*e is an exact fmul
```

Special cases:

- `sqrt(±0) = ±0`
- `sqrt(+∞) = +∞`
- `sqrt(x) = NaN` for `x < 0`, with `-∞` included
- `sqrt(NaN) = NaN`

## 5. sfu.exp2

Range reduction uses an exact integer split. A degree-6 minimax
polynomial covers `[-1/2, 1/2]`. Bit construction gives the scale.
Powers of two scale exactly. The final denormal rounding is the only
exception.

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

The thresholds match correct rounding of the true function. For `x >= 128`, the result is `+∞`. The value `2^128` rounds to `+∞`. It exceeds
the largest finite f32 by over half an ULP.

For `x <= -150`, the result is `+0`. The value `2^-150` is half the
smallest denormal. The round-to-nearest-even tie goes to `+0`. The
algorithm path agrees with both thresholds. The `n = 128` case has
explicit handling above.

Values of n from -150 to -126 take the two-step scale.

Special cases:

- `exp2(+∞) = +∞`
- `exp2(-∞) = +0`
- `exp2(NaN) = NaN`

## 6. sfu.log2

The form is an `atanh` form. The decomposition centres on √2. A residual
correction applies to the division for `s`. The sum `m + 1` is not exact
in f32. It drops the low bit of m.

An uncorrected quotient adds up to about 1 ULP of error in `s`.

That error gives 3-ULP results. The correction writes `m + 1` exactly as
`hi + lo`. It then takes one residual step. The result `s` is accurate
to about 0.1 ULP.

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

For `x = 1`, the result is exactly `+0`. The values are m = 1, s = 0,
and e = 0.

Special cases:

- `log2(±0) = -∞`
- `log2(x) = NaN` for `x < 0`, with `-∞` included
- `log2(+∞) = +∞`
- `log2(NaN) = NaN`

## 7. sfu.sin / sfu.cos on [-π, π]

The fold at π/2 is exact. It uses the f32 π values `PI = 0x40490FDB` and
`HALF_PI = 0x3FC90FDB`. For `a = |x| > HALF_PI`, the value `y = PI - a`
is exact. The Sterbenz condition is `HALF_PI < a <= PI <= 2*PI`.

In the fold case, `sin(x) = sign(x) * sin_poly(y)`. Also, `cos(x) = -cos_poly(y)`. Otherwise `y = a`. The signs are then direct. The value t
is `y * y`, one fmul.

```
sin_poly(y) = y * S6(t)      # §8, degree 6 in t
cos_poly(y) = C6(t)          # §8, degree 6 in t
```

Special cases:

- `sin(±0) = ±0`
- `cos(±0) = 1`
- `sin(±∞) = NaN`
- `cos(±∞) = NaN`

Infinite inputs are outside the hardware domain. The compiler reduces
larger arguments in software. ISA section 8 gives that rule. Inputs with
`|x| > PI` are outside the contract. PI here is the f32 value.

## 8. Coefficients

The values below are f32 values. Bit patterns stand in
`tools/sfu_ref.py`.

exp2 `P6(f)` has degree 6 on `f ∈ [-1/2, 1/2]`: `1.0,
0.6931472420692444, 0.24022650718688965, 0.05550297349691391,
0.009618030861020088, 0.0013410000829026103, 0.00015469732170458883`

log2 `Q5(t)` has degree 5. The t range is `[0, 0.02943725152285941]`.
The maximum t is `(3-2√2)²`. The coefficients are `2.885390043258667,
0.9617967009544373, 0.5770779848098755, 0.4122084677219391,
0.3199191093444824, 0.28289660811424255`.

sin `S6(t)` has degree 6 on `t ∈ [0, (π/2)²]`: `1.0,
-0.1666666716337204, 0.008333333767950535, -0.00019841267203446478,
2.7556970962905325e-06, -2.50305571825038e-08, 1.5411323606162597e-10`

cos `C6(t)` has degree 6 on `t ∈ [0, (π/2)²]`: `1.0, -0.5,
0.0416666679084301, -0.0013888884568586946, 2.4801065592328086e-05,
-2.7525101131686824e-07, 1.990768216941774e-09`

## 9. Measured errors

The method is an exhaustive bulk scan for each op. Bulk scans use numpy.
They emulate f32 operations in float64, with rounding. The validator
header gives the double-rounding caveat.

The worst 1000 candidates for each op get an exact recheck. The recheck
uses the exact Fraction path. True values come from mpmath. Special
cases get exact checks. The exact-recheck column is the number of
record.

| Op | Inputs, exhaustive | Worst error, exact recheck | Bound | Verdict |
|---|---|---|---|---|
| rcp | 2,139,095,039 positive finite, plus specials and sign samples | 1 ULP at bits 0x03000078. Bulk worst is also 1 ULP. No input is over bound. | 2 ULP | PASS |
| rsqrt | 2,139,095,039 positive finite, plus specials | 2 ULP at bits 0x03E09F84. Bulk worst is also 2 ULP. No input is over bound. | 2 ULP | PASS |
| sqrt.approx | 2,139,095,039 positive finite, plus specials | 2 ULP at bits 0x005E61B7. Bulk worst is also 2 ULP. No input is over bound. | 2 ULP | PASS |
| exp2 | 2,249,588,737 inputs with finite result, plus boundary bands | 1 ULP at bits 0x348A7FAB. Bulk worst is also 1 ULP. No input is over bound. | 2 ULP | PASS |
| log2 | 2,139,095,039 positive finite, plus specials | 2 ULP at bits 0x3F367E04. Bulk worst is also 2 ULP. No input is over bound. | 2 ULP | PASS |
| sin | 2,157,060,024 inputs in [-π, π] | 1.385e-7 absolute at bits 0x3FC7B075. No bulk input is over bound. | 4.241e-7 absolute | PASS |
| cos | 2,157,060,024 inputs in [-π, π] | 1.668e-7 absolute at bits 0x3FDA709D. No bulk input is over bound. | 4.241e-7 absolute | PASS |

All special cases in §2 to §7 check exactly. All seven ops pass their
bounds.

The sin and cos fit target is 1e-7 maximum absolute error. Measured
errors are 1.385e-7 and 1.668e-7. The residue is f32 Horner rounding. It
is not fit truncation. Both ops pass the 4.241e-7 bound.

The margin is over 2.5 times.
