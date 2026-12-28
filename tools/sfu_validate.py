"""sfu_validate.py -- measured error validation for the SFU algorithms.

Validates tools/sfu_ref.py (the exact reference of
docs/spec/top/SFU_Algorithms.md) against high-precision true values
(mpmath), per the ADR-0012 contract:

  rcp / rsqrt / sqrt.approx : <= 2 ULP, exhaustive over all finite
                              positive inputs (the algorithms are
                              sign-symmetric or NaN on negatives by
                              construction; negatives and specials
                              are checked exactly, separately)
  exp2 / log2               : <= 2 ULP in the primary range;
                              exhaustive over all inputs whose
                              result is finite, plus boundary bands
  sin / cos                 : <= 2^-21.25 absolute error,
                              exhaustive over all f32 in [-pi, pi]

Bulk scans use numpy: each f32 operation is emulated by computing
in float64 and rounding to float32 (exact for mul; for add/div/fma
a double-rounding is possible in principle). The worst 1000 bulk
candidates per op are therefore re-verified with the exact
Fraction path (sfu_ref) against mpmath true values, and both
numbers are reported. Special cases are checked exactly.
"""
import os
import struct
import sys
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sfu_ref  # noqa: E402

BOUND_ULP = 2
BOUND_TRIG = 2.0 ** -21.25
TOPK = 1000
CHUNK = 1 << 22


# ---------------------------------------------------------------------------
# numpy bulk mirrors of the sfu_ref algorithms
# ---------------------------------------------------------------------------

def _bits(v):
    return v.view(np.uint32)


def _frombits(b):
    return b.view(np.float32)


def _fma(a, b, c):
    return (a.astype(np.float64) * b.astype(np.float64)
            + c.astype(np.float64)).astype(np.float32)


def _mul(a, b):
    return (a.astype(np.float64) * b.astype(np.float64)).astype(np.float32)


def _add(a, b):
    return (a.astype(np.float64) + b.astype(np.float64)).astype(np.float32)


def _sub(a, b):
    return (a.astype(np.float64) - b.astype(np.float64)).astype(np.float32)


def _div(a, b):
    return (a.astype(np.float64) / b.astype(np.float64)).astype(np.float32)


def _horner(coef_vals, x):
    p = np.full_like(x, coef_vals[-1])
    for c in reversed(coef_vals[:-1]):
        p = _fma(p, x, np.float32(c))
    return p


def _coef_vals(bits_list):
    return [struct.unpack("f", struct.pack("I", b))[0] for b in bits_list]


def _ord(b):
    b = b.astype(np.int64)
    return np.where((b >> 31) & 1 == 1, -(b & 0x7FFFFFFF), b & 0x7FFFFFFF)


def _ulp(a_bits, t_bits):
    return np.abs(_ord(a_bits) - _ord(t_bits))


def bulk_rcp(x):
    lo = x < np.float32(2.0 ** -126)
    hi = x >= np.float32(2.0 ** 126)
    xs = np.where(lo, _mul(x, np.float32(2.0 ** 64)), x)
    xs = np.where(hi, _mul(xs, np.float32(2.0 ** -64)), xs)
    y = _frombits((0x7EF311C7 - _bits(xs).astype(np.int64)).astype(np.uint32))
    for _ in range(3):
        y = _mul(y, _fma(-xs, y, np.float32(2.0)))
    y = np.where(lo, _mul(y, np.float32(2.0 ** 64)), y)
    y = np.where(hi, _mul(y, np.float32(2.0 ** -64)), y)
    return y


def bulk_rsqrt(x):
    lo = x < np.float32(2.0 ** -126)
    hi = x >= np.float32(2.0 ** 126)
    xs = np.where(lo, _mul(x, np.float32(2.0 ** 64)), x)
    xs = np.where(hi, _mul(xs, np.float32(2.0 ** -64)), xs)
    ib = _bits(xs).astype(np.int64)
    y = _frombits((0x5F3759DF - (ib >> 1)).astype(np.uint32))
    h = _mul(np.float32(0.5), xs)
    for _ in range(4):
        y = _mul(y, _fma(-h, _mul(y, y), np.float32(1.5)))
    y = np.where(lo, _mul(y, np.float32(2.0 ** 32)), y)
    y = np.where(hi, _mul(y, np.float32(2.0 ** -32)), y)
    return y


def bulk_sqrt(x):
    r = bulk_rsqrt(x)
    s = _mul(x, r)
    e = _fma(-s, s, x)
    s = _fma(_mul(np.float32(0.5), e), r, s)
    return np.where(x == 0, x, s)


EXP2_C = _coef_vals(sfu_ref.EXP2_COEFS)
LOG2_C = _coef_vals(sfu_ref.LOG2_COEFS)
SIN_C = _coef_vals(sfu_ref.SIN_COEFS)
COS_C = _coef_vals(sfu_ref.COS_COEFS)


def bulk_exp2(x):
    n = np.rint(x.astype(np.float64))
    f = _sub(x, n.astype(np.float32))
    p = _horner(EXP2_C, f)
    ni = n.astype(np.int64)
    p2 = np.where(ni == 128, _mul(p, np.float32(2.0)), p)
    nie = np.where(ni == 128, 127, ni)
    reg = nie >= -125
    sreg = _frombits(((nie + 127).clip(0, 254).astype(np.uint32))
                     << np.uint32(23))
    r_reg = _mul(p2, sreg)
    s1 = _frombits(((ni + 64 + 127).clip(0, 254).astype(np.uint32))
                   << np.uint32(23))
    r_den = _mul(_mul(p, s1), np.float32(2.0 ** -64))
    return np.where(reg, r_reg, r_den)


def bulk_log2(x):
    lo = x < np.float32(2.0 ** -126)
    xs = np.where(lo, _mul(x, np.float32(2.0 ** 32)), x)
    eadj = np.where(lo, np.int64(-32), np.int64(0))
    ib = _bits(xs).astype(np.int64)
    sig = ib & 0x7FFFFF
    biased = ((ib >> 23) & 0xFF).astype(np.int64)
    big = sig >= sfu_ref.LOG2_M_SPLIT
    mbits = np.where(big, (126 << 23) | sig, (127 << 23) | sig).astype(np.uint32)
    e = np.where(big, biased - 127 + 1, biased - 127) + eadj
    m = _frombits(mbits)
    num = _sub(m, np.float32(1.0))
    hi = _add(m, np.float32(1.0))
    lo_r = _sub(m, _sub(hi, np.float32(1.0)))
    s0 = _div(num, hi)
    r = _sub(_fma(-hi, s0, num), _mul(lo_r, s0))
    s = _add(s0, _div(r, hi))
    t = _mul(s, s)
    q = _horner(LOG2_C, t)
    return _fma(s, q, e.astype(np.float32))


def bulk_sincos(x):
    a = np.abs(x)
    sw = a > np.float32(1.5707963705062866)
    y = np.where(sw, _sub(np.float32(3.1415927410125732), a), a)
    t = _mul(y, y)
    s = np.copysign(_mul(y, _horner(SIN_C, t)), x).astype(np.float32)
    c = _horner(COS_C, t)
    c = np.where(sw, -c, c).astype(np.float32)
    return s, c


# ---------------------------------------------------------------------------
# Chunk workers: each returns (worst_err, [(err, in_bits), ...] top list,
# count_over_bound, n)
# ---------------------------------------------------------------------------

def _top(err, in_bits, k=64):
    if err.size == 0:
        return []
    idx = np.argpartition(err, -min(k, err.size))[-min(k, err.size):]
    return [(float(err[i]), int(in_bits[i])) for i in idx]


def work_ulp(task):
    op, lo, hi = task
    b = np.arange(lo, hi, dtype=np.uint32)
    x = _frombits(b)
    if op == "rcp":
        y = bulk_rcp(x)
        true = (1.0 / x.astype(np.float64)).astype(np.float32)
    elif op == "rsqrt":
        y = bulk_rsqrt(x)
        true = (1.0 / np.sqrt(x.astype(np.float64))).astype(np.float32)
    elif op == "sqrt":
        y = bulk_sqrt(x)
        true = np.sqrt(x.astype(np.float64)).astype(np.float32)
    elif op == "exp2":
        y = bulk_exp2(x)
        true = np.exp2(x.astype(np.float64)).astype(np.float32)
    elif op == "log2":
        y = bulk_log2(x)
        true = np.log2(x.astype(np.float64)).astype(np.float32)
    else:
        raise ValueError(op)
    err = _ulp(_bits(y).astype(np.int64), _bits(true).astype(np.int64))
    return (int(err.max()) if err.size else 0, _top(err, b),
            int((err > BOUND_ULP).sum()), int(err.size))


def work_trig(task):
    _op, lo, hi = task
    mag = np.arange(lo, hi, dtype=np.uint32)
    out = []
    worst = 0.0
    over = {"sin": 0, "cos": 0}
    n = 0
    for sign in (0, 0x80000000):
        b = (mag | np.uint32(sign)).astype(np.uint32)
        x = _frombits(b)
        s, c = bulk_sincos(x)
        for name, y, tf in (("sin", s, np.sin), ("cos", c, np.cos)):
            err = np.abs(y.astype(np.float64) - tf(x.astype(np.float64)))
            worst = max(worst, float(err.max()) if err.size else 0.0)
            over[name] += int((err > BOUND_TRIG).sum())
            out += [(name, e, i) for e, i in _top(err, b)]
        n += int(b.size)
    return worst, out, over, n


def _ranges(lo, hi):
    return [(s, min(s + CHUNK, hi)) for s in range(lo, hi, CHUNK)]


# ---------------------------------------------------------------------------
# Exact re-verification of the worst bulk candidates
# ---------------------------------------------------------------------------

def exact_recheck(op, cand_bits):
    import mpmath as mp
    mp.mp.dps = 50
    ref = sfu_ref.OPS["sfu.sqrt.approx" if op == "sqrt" else "sfu." + op if not op.startswith("sfu.") else op]
    truefn = {
        "rcp": lambda v: 1 / v,
        "rsqrt": lambda v: 1 / mp.sqrt(v),
        "sqrt": lambda v: mp.sqrt(v),
        "exp2": lambda v: mp.power(2, v),
        "log2": lambda v: mp.log(v, 2),
        "sin": mp.sin,
        "cos": mp.cos,
    }[op]

    def b2f(b):
        return struct.unpack("f", struct.pack("I", b & 0xFFFFFFFF))[0]

    def f2b(v):
        return struct.unpack("I", struct.pack("f", float(v)))[0]

    worst_ulp = 0
    worst_abs = 0.0
    wat = None
    for b in cand_bits:
        got = ref(b)
        tv = truefn(mp.mpf(b2f(b)))
        if op in ("sin", "cos"):
            err = abs(mp.mpf(b2f(got)) - tv)
            if err > worst_abs:
                worst_abs = float(err)
                wat = b
        else:
            tb = f2b(float(tv))
            d = abs(_ord1(got) - _ord1(tb))
            if d > worst_ulp:
                worst_ulp = d
                wat = b
    return worst_ulp, worst_abs, wat


def _ord1(b):
    return -(b & 0x7FFFFFFF) if (b >> 31) & 1 else (b & 0x7FFFFFFF)


def check_specials():
    """Exact-ref checks of every documented special case. Returns lines."""
    F = lambda v: struct.unpack("I", struct.pack("f", v))[0]  # noqa: E731
    INF = 0x7F800000
    cases = [
        ("rcp", 0x7FC00001, sfu_ref.CANON_NAN), ("rcp", INF, 0),
        ("rcp", 0x80000000 | INF, 0x80000000), ("rcp", 0, INF),
        ("rcp", 0x80000000, 0x80000000 | INF),
        ("rsqrt", 0x7FC00001, sfu_ref.CANON_NAN), ("rsqrt", 0, INF),
        ("rsqrt", 0x80000000, 0x80000000 | INF),
        ("rsqrt", F(-1.0), sfu_ref.CANON_NAN),
        ("rsqrt", 0x80000000 | INF, sfu_ref.CANON_NAN),
        ("rsqrt", INF, 0),
        ("sqrt", 0, 0), ("sqrt", 0x80000000, 0x80000000),
        ("sqrt", INF, INF), ("sqrt", F(-1.0), sfu_ref.CANON_NAN),
        ("sqrt", F(4.0), F(2.0)),
        ("exp2", INF, INF), ("exp2", 0x80000000 | INF, 0),
        ("exp2", F(128.0), INF), ("exp2", F(-150.0), 0),
        ("exp2", F(0.0), F(1.0)), ("exp2", F(10.0), F(1024.0)),
        ("log2", 0, 0x80000000 | INF), ("log2", 0x80000000, 0x80000000 | INF),
        ("log2", F(-1.0), sfu_ref.CANON_NAN), ("log2", INF, INF),
        ("log2", F(1.0), 0), ("log2", F(8.0), F(3.0)),
        ("sin", INF, sfu_ref.CANON_NAN), ("sin", 0, 0),
        ("sin", 0x80000000, 0x80000000), ("sin", 0x3FC90FDB, F(1.0)),
        ("cos", INF, sfu_ref.CANON_NAN), ("cos", 0, F(1.0)),
    ]
    bad = []
    for name, inp, want in cases:
        got = sfu_ref.OPS["sfu.sqrt.approx" if name == "sqrt" else "sfu." + name](inp)
        if got != want:
            bad.append(f"{name}(0x{inp:08X}) = 0x{got:08X}, want 0x{want:08X}")
    return bad


def main():
    procs = min(16, os.cpu_count() or 4)
    print(f"sfu_validate: bulk scans with {procs} processes, "
          f"chunk {CHUNK}")
    results = {}

    ulp_ranges = {
        # positive finite, bits 1 .. 0x7F7FFFFF (zero is a special)
        "rcp": [(1, 0x7F800000)],
        "rsqrt": [(1, 0x7F800000)],
        "sqrt": [(1, 0x7F800000)],
        # exp2: values in (-150, 128): pos bits < 0x43000000,
        # negative bits 0x80000000 .. 0xC3160000 (magnitude <= 150.0)
        "exp2": [(0, 0x43000000), (0x80000000, 0xC3160001)],
        "log2": [(1, 0x7F800000)],
    }
    with Pool(procs) as pool:
        for op, spans in ulp_ranges.items():
            tasks = []
            for lo, hi in spans:
                tasks += [(op, s, e) for s, e in _ranges(lo, hi)]
            worst = 0
            over = 0
            n = 0
            cands = []
            for w, top, ov, cnt in pool.imap_unordered(work_ulp, tasks):
                worst = max(worst, w)
                over += ov
                n += cnt
                cands += top
            cands.sort(key=lambda t: -t[0])
            cand_bits = [b for _e, b in cands[:TOPK]]
            ew, _ea, wat = exact_recheck(op, cand_bits)
            results[op] = (worst, ew, wat, over, n)
            print(f"{op}: bulk worst {worst} ULP over {n} inputs, "
                  f"{over} over bound; exact recheck of worst "
                  f"{len(cand_bits)}: {ew} ULP at bits 0x{(wat or 0):08X} "
                  f"-> {'PASS' if ew <= BOUND_ULP else 'FAIL'}",
                  flush=True)
        # trig: magnitude bits 0 .. 0x40490FDB (pi_f32), both signs
        tasks = [("trig", s, e) for s, e in _ranges(0, 0x40490FDC)]
        worst = 0.0
        over = {"sin": 0, "cos": 0}
        n = 0
        cands = {"sin": [], "cos": []}
        for w, top, ov, cnt in pool.imap_unordered(work_trig, tasks):
            worst = max(worst, w)
            n += cnt
            for k in over:
                over[k] += ov[k]
            for name, e, b in top:
                cands[name].append((e, b))
        for name in ("sin", "cos"):
            cands[name].sort(key=lambda t: -t[0])
            cand_bits = [b for _e, b in cands[name][:TOPK]]
            _ew, ea, wat = exact_recheck(name, cand_bits)
            results[name] = (ea, wat, over[name], n)
            print(f"{name}: exact-recheck worst abs err {ea:.6g} "
                  f"at bits 0x{(wat or 0):08X} over {n} inputs, "
                  f"{over[name]} over bound (bulk) "
                  f"-> {'PASS' if ea <= BOUND_TRIG else 'FAIL'}",
                  flush=True)
    bad = check_specials()
    print("specials:", "ALL OK" if not bad else "FAILURES: " + "; ".join(bad))
    print("DONE")


if __name__ == "__main__":
    main()
