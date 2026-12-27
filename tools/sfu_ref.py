"""sfu_ref.py -- bit-exact Python reference for the LGPU SFU algorithms.

This is the executable form of docs/spec/top/SFU_Algorithms.md: the ONE
algorithm per SFU op that the FL model implements and CL/RTL must
reproduce bit-for-bit (D-ISA-12). Every function takes and returns
an f32 bit pattern (int). Every arithmetic step is an f32 operation
(IEEE-754 binary32, round-to-nearest-even, single-rounded fma)
emulated exactly with fractions.Fraction: the exact rational result
of each operation is rounded once to binary32. No double precision
is used anywhere in the algorithms themselves; Fraction is exact
rational arithmetic, used only to emulate the f32 rounding steps.

Special-case contract (PTX .approx where defined): any NaN input
produces the canonical quiet NaN 0x7FC00000.
"""
from fractions import Fraction

CANON_NAN = 0x7FC00000
INF_BITS = 0x7F800000
F32_ONE = 0x3F800000


# ---------------------------------------------------------------------------
# Exact binary32 primitives
# ---------------------------------------------------------------------------

def _round_mag_to_bits(a):
    """Round a non-negative Fraction to binary32; return magnitude bits.

    Handles normals, denormals (RNE) and overflow to infinity.
    """
    if a == 0:
        return 0
    # Overflow threshold: RNE rounds to infinity at max + ulp/2.
    if a >= Fraction(2) ** 128 - Fraction(2) ** 103:
        return INF_BITS
    # e = floor(log2(a))
    p, q = a.numerator, a.denominator
    e = p.bit_length() - q.bit_length()
    # a in [2^(e-1), 2^(e+1)); adjust so 2^e <= a < 2^(e+1)
    if a < Fraction(2) ** e:
        e -= 1
    elif a >= Fraction(2) ** (e + 1):
        e += 1
    if e < -126:
        # Denormal (or zero): round to a multiple of 2^-149, RNE.
        scaled = a / Fraction(2) ** -149
        k = _round_int_rne(scaled)
        return k  # k <= 2^23; k == 2^23 is the min normal, same bits
    scaled = a / Fraction(2) ** (e - 23)
    mi = _round_int_rne(scaled)
    if mi == 1 << 24:
        mi >>= 1
        e += 1
        if e > 127:
            return INF_BITS
    return ((e + 127) << 23) | (mi - (1 << 23))


def _round_int_rne(fr):
    """Round a non-negative Fraction to the nearest integer, ties to even."""
    n = fr.numerator // fr.denominator
    rem = fr - n
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and n % 2 == 1):
        n += 1
    return n


def f32_to_frac(bits):
    """Exact value of a finite f32 bit pattern as a Fraction."""
    sign = -1 if (bits >> 31) & 1 else 1
    exp = (bits >> 23) & 0xFF
    man = bits & 0x7FFFFF
    if exp == 0xFF:
        raise ValueError("non-finite has no Fraction value")
    if exp == 0:
        return sign * Fraction(man) * Fraction(2) ** -149
    return sign * Fraction((1 << 23) | man) * Fraction(2) ** (exp - 150)


def frac_to_f32(fr):
    """Round a Fraction to binary32 (RNE) and return its bit pattern."""
    if fr == 0:
        return 0
    if fr < 0:
        return 0x80000000 | _round_mag_to_bits(-fr)
    return _round_mag_to_bits(fr)


def _val(bits):
    return f32_to_frac(bits)


def fadd(a, b):
    return frac_to_f32(_val(a) + _val(b))


def fsub(a, b):
    return frac_to_f32(_val(a) - _val(b))


def fmul(a, b):
    return frac_to_f32(_val(a) * _val(b))


def fdiv(a, b):
    return frac_to_f32(_val(a) / _val(b))


def fma(a, b, c):
    return frac_to_f32(_val(a) * _val(b) + _val(c))


def fneg(bits):
    return bits ^ 0x80000000


def _is_nan(bits):
    return ((bits >> 23) & 0xFF) == 0xFF and (bits & 0x7FFFFF) != 0


def _is_inf(bits):
    return (bits & 0x7FFFFFFF) == INF_BITS


def _pow2_f32(k):
    """Bit pattern of 2^k for -149 <= k <= 127 (exact)."""
    if k >= -126:
        return (k + 127) << 23
    return 1 << (k + 149)


def _horner(coef_bits, x_bits):
    """p = c_n; p = fmaf(p, x, c_i) descending. coef_bits low->high."""
    p = coef_bits[-1]
    for c in reversed(coef_bits[:-1]):
        p = fma(p, x_bits, c)
    return p


def _bits_of_float_const(fr):
    return frac_to_f32(fr)


# Coefficient tables: f32 bit patterns of the minimax polynomials
# fitted at 60-digit precision (Chebyshev interpolation, near-minimax)
# and rounded to f32; see docs/spec/top/SFU_Algorithms.md for decimal values.
EXP2_COEFS = [0x3F800000, 0x3F317219, 0x3E75FDF0, 0x3D635716,
              0x3C1D94F2, 0x3AAFC47F, 0x3922363F]          # degree 6, f in [-1/2, 1/2]
LOG2_COEFS = [0x4038AA3B, 0x3F76384F, 0x3F13BB62, 0x3ED30CFD,
              0x3EA3CC70, 0x3E90D7D3]                      # degree 5 in t = s^2
SIN_COEFS = [0x3F800000, 0xBE2AAAAB, 0x3C088889, 0xB9500CFF,
             0x3638EE84, 0xB2D702C7, 0x2F297305]           # degree 6 in t = y^2 (S)
COS_COEFS = [0x3F800000, 0xBF000000, 0x3D2AAAAB, 0xBAB60B5D,
             0x37D00BE2, 0xB493C636, 0x3108CDF7]           # degree 6 in t = y^2 (C)

PI_F32 = 0x40490FDB        # pi rounded to f32
HALF_PI_F32 = 0x3FC90FDB   # pi/2 rounded to f32
LOG2_M_SPLIT = 0x3504F4    # first significand with 1+f >= sqrt(2)


# ---------------------------------------------------------------------------
# sfu.rcp -- seed 0x7EF311C7, three Newton iterations
# ---------------------------------------------------------------------------

def _rcp_positive(a_bits):
    """1/x for a finite positive f32 bit pattern (not zero)."""
    out_scale = None
    x = a_bits
    if a_bits < 0x00800000:            # denormal input
        x = fmul(x, _pow2_f32(64))
        out_scale = _pow2_f32(64)
    elif a_bits >= 0x7E800000:         # x >= 2^126: result denormal-range
        x = fmul(x, _pow2_f32(-64))
        out_scale = _pow2_f32(-64)
    y = (0x7EF311C7 - x) & 0xFFFFFFFF  # seed bit trick on the scaled input
    neg_x = fneg(x)
    for _ in range(3):
        y = fmul(y, fma(neg_x, y, 0x40000000))   # y * fmaf(-x, y, 2.0)
    if out_scale is not None:
        y = fmul(y, out_scale)
    return y


def rcp(bits):
    if _is_nan(bits):
        return CANON_NAN
    sign = bits & 0x80000000
    a = bits & 0x7FFFFFFF
    if _is_inf(bits):
        return sign                    # rcp(+-inf) = +-0
    if a == 0:
        return sign | INF_BITS         # rcp(+-0) = +-inf
    return sign | _rcp_positive(a)


# ---------------------------------------------------------------------------
# sfu.rsqrt -- seed 0x5F3759DF, four Newton iterations
# ---------------------------------------------------------------------------

def _rsqrt_positive(a_bits):
    """1/sqrt(x) for a finite positive f32 bit pattern (not zero)."""
    out_scale = None
    x = a_bits
    if a_bits < 0x00800000:            # denormal input
        x = fmul(x, _pow2_f32(64))
        out_scale = _pow2_f32(32)
    elif a_bits >= 0x7E800000:         # x >= 2^126: seed degrades at
        x = fmul(x, _pow2_f32(-64))    # the top of the range (measured
        out_scale = _pow2_f32(-32)     # 3 ULP at 0x7F7FFFFE unscaled)
    y = (0x5F3759DF - (x >> 1)) & 0xFFFFFFFF
    h = fmul(0x3F000000, x)            # 0.5 * x (exact)
    neg_h = fneg(h)
    for _ in range(4):
        t = fmul(y, y)
        y = fmul(y, fma(neg_h, t, 0x3FC00000))   # y * fmaf(-h, y*y, 1.5)
    if out_scale is not None:
        y = fmul(y, out_scale)
    return y


def rsqrt(bits):
    if _is_nan(bits):
        return CANON_NAN
    sign = bits & 0x80000000
    a = bits & 0x7FFFFFFF
    if a == 0:
        return sign | INF_BITS         # rsqrt(+-0) = +-inf
    if sign:
        return CANON_NAN               # rsqrt(x<0) = NaN (incl. -inf)
    if _is_inf(bits):
        return 0                       # rsqrt(+inf) = +0
    return _rsqrt_positive(a)


# ---------------------------------------------------------------------------
# sfu.sqrt.approx -- rsqrt seed plus one refinement step
# ---------------------------------------------------------------------------

def sqrt_approx(bits):
    if _is_nan(bits):
        return CANON_NAN
    sign = bits & 0x80000000
    a = bits & 0x7FFFFFFF
    if a == 0:
        return bits                    # sqrt(+-0) = +-0
    if sign:
        return CANON_NAN               # sqrt(x<0) = NaN (incl. -inf)
    if _is_inf(bits):
        return INF_BITS                # sqrt(+inf) = +inf
    r = _rsqrt_positive(a)
    s = fmul(bits, r)
    e = fma(fneg(s), s, bits)          # fmaf(-s, s, x)
    s = fma(fmul(0x3F000000, e), r, s)  # fmaf(0.5*e, r, s)
    return s


# ---------------------------------------------------------------------------
# sfu.exp2 -- round/fraction split, degree-6 minimax, bit-built scale
# ---------------------------------------------------------------------------

def exp2(bits):
    if _is_nan(bits):
        return CANON_NAN
    if bits == INF_BITS:
        return INF_BITS                # exp2(+inf) = +inf
    if bits == (0x80000000 | INF_BITS):
        return 0                       # exp2(-inf) = +0
    x = _val(bits)
    if x >= 128:
        return INF_BITS                # 2^128 itself rounds to +inf
    if x <= -150:
        return 0                       # 2^-150 is the RNE tie to +0
    # n = round-to-nearest-even integer of x (exact rational rounding)
    fl = x.numerator // x.denominator
    rem = x - fl
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and fl % 2 == 1):
        fl += 1
    n = fl
    f = fsub(bits, frac_to_f32(Fraction(n)))   # exact
    p = _horner(EXP2_COEFS, f)
    if n == 128:
        p = fmul(p, 0x40000000)        # * 2.0 (exact)
        n = 127
    if n >= -125:
        return fmul(p, _pow2_f32(n))
    # Denormal-result range: two exact scalings, one final rounding.
    return fmul(fmul(p, _pow2_f32(n + 64)), _pow2_f32(-64))


# ---------------------------------------------------------------------------
# sfu.log2 -- sqrt(2)-centred atanh form, degree-5 minimax in s^2
# ---------------------------------------------------------------------------

def log2(bits):
    if _is_nan(bits):
        return CANON_NAN
    sign = bits & 0x80000000
    a = bits & 0x7FFFFFFF
    if a == 0:
        return 0x80000000 | INF_BITS   # log2(+-0) = -inf
    if sign:
        return CANON_NAN               # log2(x<0) = NaN (incl. -inf)
    if _is_inf(bits):
        return INF_BITS                # log2(+inf) = +inf
    e_adj = 0
    x = bits
    if a < 0x00800000:                 # denormal input
        x = fmul(x, _pow2_f32(32))
        e_adj = -32
    sig = x & 0x7FFFFF
    biased = (x >> 23) & 0xFF
    if sig >= LOG2_M_SPLIT:
        m = (126 << 23) | sig          # m = (1+f)/2 in [sqrt(2)/2, 1)... 
        e = biased - 127 + 1 + e_adj   # (m significand kept; exponent -1)
    else:
        m = (127 << 23) | sig          # m = 1+f in [1, sqrt(2))
        e = biased - 127 + e_adj
    num = fsub(m, F32_ONE)             # exact (Sterbenz)
    hi = fadd(m, F32_ONE)              # m+1, rounded; hi+lo is exact:
    lo = fsub(m, fsub(hi, F32_ONE))    # the residual of m+1 (exact)
    s0 = fdiv(num, hi)
    # One residual-corrected division step: s = (m-1)/(m+1) to ~0.1 ULP,
    # removing the error the rounded m+1 would otherwise inject.
    r = fsub(fma(fneg(hi), s0, num), fmul(lo, s0))
    s = fadd(s0, fdiv(r, hi))
    t = fmul(s, s)
    q = _horner(LOG2_COEFS, t)
    return fma(s, q, frac_to_f32(Fraction(e)))


# ---------------------------------------------------------------------------
# sfu.sin / sfu.cos -- [-pi, pi], Sterbenz fold at pi/2, minimax in y^2
# ---------------------------------------------------------------------------

def _trig_reduce(bits):
    """Return (y_bits, swapped) with y in [0, pi/2] for |x| in domain."""
    a = bits & 0x7FFFFFFF
    if a > HALF_PI_F32:
        return fsub(PI_F32, a), True   # exact (Sterbenz)
    return a, False


def sin(bits):
    if _is_nan(bits) or _is_inf(bits):
        return CANON_NAN
    y, _swapped = _trig_reduce(bits)   # sin(pi - a) = sin(a): same poly
    t = fmul(y, y)
    r = fmul(y, _horner(SIN_COEFS, t))
    return (bits & 0x80000000) | r     # sign symmetry (r >= 0 in domain)


def cos(bits):
    if _is_nan(bits) or _is_inf(bits):
        return CANON_NAN
    y, swapped = _trig_reduce(bits)
    t = fmul(y, y)
    r = _horner(COS_COEFS, t)
    if swapped:
        r = fneg(r)                    # cos(pi - a) = -cos(a)
    return r


OPS = {
    "sfu.rcp": rcp,
    "sfu.rsqrt": rsqrt,
    "sfu.sqrt.approx": sqrt_approx,
    "sfu.exp2": exp2,
    "sfu.log2": log2,
    "sfu.sin": sin,
    "sfu.cos": cos,
}
