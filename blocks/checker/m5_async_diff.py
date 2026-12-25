#!/usr/bin/env python3
"""m5_async_diff.py — M5 directed gate (c): RT asynchrony in SH.

Drives the real SH and RT block binaries over the fabric stream
tunnels (fabric stage 1) with hand-assembled FS-stage warps
(pushed straight to the FS_STAMP2 tunnel, the records RAST2
posts) and raw RT_REQ tunnel requests, mirroring the M3 async
checker's structure:

  P0  RT-level burst: four requests posted atomically must be in
      flight together (RT c[5] peak == 4), complete out of order
      (RT c[6] >= 1), and return per-request-correct payloads
      matched by request_id. Single-post references are taken
      first; the two P1 rays' references come from here.
  P1  Scoreboard + interleave: warp A issues TWO trace.querys
      (group bases 16 and 8 — a hit ray and a miss ray) before
      consuming either, runs independent ALU work, then parks on
      the first consuming read (m5 trace_parks >= 1, per-warp
      trace HWM == 2). Sibling warp B (long ALU loop) executes
      while A is parked (m5 slices_while_parked >= 1). A's
      fragment must equal the P0 single-post reference values —
      response order cannot change the result.
  P2  Bounded outstanding: warp C issues three queries over the
      two group bases (16, 8, 16). The third issue targets a base
      whose group is still pending, so it parks at issue
      (scoreboard) until the first query lands; all three results
      are then consumed correctly. The per-warp outstanding
      bound for trace is the two-base pool by construction (the
      pinned queue table depth is 8; the pool is the effective
      bound — stated here, not hidden).

The scene is a hand-built minimal AS in the AS5 slots (one
triangle BLAS, one identity-instance TLAS, custom index 7),
written in the pinned Lavapipe layout by this checker; traversal
correctness itself is gate (d)'s subject — here the AS only needs
to make the two rays' outcomes distinct and stable (a hit with a
known reference record vs a clean miss).

Usage: m5_async_diff.py <run_dir> <blocks_dir>
Exit 0 iff every check passes.
"""
import mmap
import os
import struct
import subprocess
import sys
import time

GPU_SIZE = 64 << 20
REG_SIZE = 4096
R_MAGIC, R_VERSION, R_BLOCK_DB = 0x000, 0x004, 0x040
BLK_SH, BLK_RT = 4, 7

OFF_STATS = 0x2200000
# Fabric stream tunnels (lgpu_stream.h; fabric stage 1): the
# checker drives tunnels through the fabric backing file
# directly (layout pinned in lgpu_stream.h) and plays the
# firmware's configuration role — bindings programmed into the
# GPU image, committed via TUN_COMMIT before the blocks launch.
FAB_HDR_SIZE = 4096
FAB_STATE_OFF = 64
FAB_TUN_STRIDE = 64 * 1408
FAB_SIZE = FAB_HDR_SIZE + 24 * FAB_TUN_STRIDE
OFF_TUNTAB = 0x3FF3000
OFF_TUNSTAT = 0x3FF4000
REG_TUN_COMMIT = 0x114
TUN_VS_DISPATCH2, TUN_FS_STAMP2, TUN_FRAG2 = 3, 4, 5
TUN_RT_REQ, TUN_RT_RESP = 8, 9
BLK_GEOM, BLK_RAST, BLK_SH, BLK_BE, BLK_RT_ID = 2, 3, 4, 6, 7
TUN_DEPTHS = {TUN_VS_DISPATCH2: 16, TUN_FS_STAMP2: 16,
              TUN_FRAG2: 64, TUN_RT_REQ: 16, TUN_RT_RESP: 16}
OFF_M5STAT = 0x3FF0000
OFF_AS5 = 0x3FC0000
AS5_SLOT = 0x10000
OFF_BUNDLE = 0x800000      # + 0x10000 per program
OFF_DSTATE = 0x900000      # + 512 per program

RING_MAGIC = 0x52494E47
VERSION = 0x00010000
BUNDLE_MAGIC = 0x424E444C
RT_REQ_MAGIC = 0x52545135
RT_RESP_MAGIC = 0x52545235

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "..", "isa"))
import lgpu_isa as isa  # noqa: E402


# ------------------------------------------------------------ asm ---
def r_type(op, f3, f7, rd, rs1, rs2):
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | \
        (rd << 7) | op


def i_type(op, f3, rd, rs1, imm):
    return ((imm & 0xFFF) << 20) | (rs1 << 15) | (f3 << 12) | \
        (rd << 7) | op


def b_type(op, f3, rs1, rs2, imm):
    return (((imm >> 12) & 1) << 31) | (((imm >> 5) & 0x3F) << 25) | \
        (rs2 << 20) | (rs1 << 15) | (f3 << 12) | \
        (((imm >> 1) & 0xF) << 8) | (((imm >> 11) & 1) << 7) | op


def addi(rd, rs1, imm):
    return i_type(0x13, 0, rd, rs1, imm)


def lw(rd, rs1, imm):
    return i_type(0x03, 2, rd, rs1, imm)


def lui(rd, imm20):
    return ((imm20 & 0xFFFFF) << 12) | (rd << 7) | 0x37


def li(rd, val):
    val &= 0xFFFFFFFF
    signed = val - 0x100000000 if val >= 0x80000000 else val
    if -0x800 <= signed < 0x800:
        return [addi(rd, 0, signed)]
    hi = (val + 0x800) >> 12
    lo = val - (hi << 12)
    return [lui(rd, hi), addi(rd, rd, lo)]


def fadd_s(frd, frs1, frs2):
    return r_type(0x53, 0, 0x00, frd, frs1, frs2)


def blt(rs1, rs2, imm):
    return b_type(0x63, 4, rs1, rs2, imm)


def fbits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


class Asm:
    def __init__(self):
        self.w = []

    def emit(self, *words):
        for x in words:
            if isinstance(x, (list, tuple)):
                self.w.extend(x)
            else:
                self.w.append(x)
        return self

    def li(self, rd, val):
        return self.emit(li(rd, val))

    def fconst(self, frd, val, scratch=31):
        # Zfinx: a float constant in an x register is just its
        # bit pattern loaded as an integer (no fmv exists).
        return self.li(frd, fbits(val))

    def done(self):
        return self.w


# ------------------------------------------------------- programs ---
# The scene triangle lies in the z=0 plane (the rtquery BLAS0
# verts), so hit rays travel down -Z onto its face.
HIT_RAY = ((0.1, 0.0, 2.0), 0.01, (0.0, 0.0, -1.0), 100.0)
MISS_RAY = ((0.0, 5.0, 4.6), 0.01, (0.0, 1.0, 0.0), 100.0)
HIT2_RAY = ((-0.3, -0.3, 3.0), 0.01, (0.0, 0.0, -1.0), 100.0)


def _trace_prelude(a):
    a.emit(lw(29, 10, 16))          # TLAS handle = param word 4
    a.li(30, 0xFF0001)              # flags Opaque | cull 0xFF << 16
    a.fconst(28, 0.0)


def _set_ray(a, base, ray):
    o, tmin, d, tmax = ray
    a.fconst(base + 0, o[0]).fconst(base + 1, o[1]).fconst(base + 2, o[2])
    a.fconst(base + 3, d[0]).fconst(base + 4, d[1]).fconst(base + 5, d[2])
    a.fconst(base + 6, tmin).fconst(base + 7, tmax)


def prog_two_queries():
    """A: two queries (hit @16, miss @8) issued back-to-back,
    independent ALU, then consume both and rtwrite a mix."""
    a = Asm()
    _trace_prelude(a)
    _set_ray(a, 16, HIT_RAY)
    a.emit(isa.enc_trace(16, 29, 30))
    _set_ray(a, 8, MISS_RAY)
    a.emit(isa.enc_trace(8, 29, 30))
    for _ in range(40):
        a.emit(addi(23, 23, 1))
    # color = (hit.t, hit.bary_u, miss.t, miss.hit_word)
    # hit_word is an integer word (0x101 for a hit): move it with
    # addi, not fadd -- as float bits it is a denormal, and OP-FP
    # .s arithmetic flushes denormals (FTZ+DAZ, ruling 2026-12-25).
    a.emit(fadd_s(24, 17, 28), fadd_s(25, 18, 28),
           fadd_s(26, 9, 28), addi(27, 8, 0))
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


def prog_sibling():
    a = Asm()
    a.emit(addi(23, 0, 0))
    a.li(24, 300000)
    loop_at = len(a.w)
    a.emit(addi(23, 23, 1))
    a.emit(blt(23, 24, (loop_at - len(a.w)) * 4))
    a.fconst(24, 0.25).fconst(25, 0.5).fconst(26, 0.75).fconst(27, 1.0)
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


def prog_three_queries():
    """C: hit @16, miss @8, hit2 @16 — the third issue parks at
    issue until the first query lands; consume all three."""
    a = Asm()
    _trace_prelude(a)
    _set_ray(a, 16, HIT_RAY)
    a.emit(isa.enc_trace(16, 29, 30))
    _set_ray(a, 8, MISS_RAY)
    a.emit(isa.enc_trace(8, 29, 30))
    _set_ray(a, 16, HIT2_RAY)
    a.emit(isa.enc_trace(16, 29, 30))
    # color = (hit2.t, hit2.bary_u, miss.t, hit2.hit_word)
    # (hit_word moved by addi: see prog_two_queries.)
    a.emit(fadd_s(24, 17, 28), fadd_s(25, 18, 28),
           fadd_s(26, 9, 28), addi(27, 16, 0))
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


PROGRAMS = [prog_two_queries(), prog_sibling(), prog_three_queries()]
TILES = [21, 22, 23]


# ------------------------------------------------------------ AS ----
def build_scene(gpu):
    """Hand-built AS in the pinned layout: BLAS0 = the rtquery
    triangle (identity placement in its own buffer), TLAS = one
    identity instance of it, custom index 7."""
    import math
    tri = [(-0.85, -0.65, 0.0), (0.85, -0.65, 0.0), (0.0, 0.95, 0.0)]
    mn = [min(v[i] for v in tri) for i in range(3)]
    mx = [max(v[i] for v in tri) for i in range(3)]
    eps = 1.1920928955078125e-07

    def inflated(lo, hi):
        return ([lo[i] - max(abs(lo[i]), 1.0) * eps for i in range(3)],
                [hi[i] + max(abs(hi[i]), 1.0) * eps for i in range(3)])

    def put_as(base, leaf_off, leaf_writer, root_bounds, compacted,
               inst_count):
        struct.pack_into("<6f", gpu, base, *(root_bounds[0] + root_bounds[1]))
        struct.pack_into("<QQII", gpu, base + 24, compacted,
                         56 + 8 * inst_count + compacted, inst_count,
                         leaf_off)
        # root box at 40: child0 = leaf (inflated bounds), child1
        # invalid (NaN bounds)
        lo, hi = inflated(root_bounds[0], root_bounds[1])
        struct.pack_into("<6f", gpu, base + 40, *(lo + hi))
        nan = float("nan")
        struct.pack_into("<6f", gpu, base + 64,
                         nan, nan, nan, nan, nan, nan)
        struct.pack_into("<II", gpu, base + 88, leaf_off | leaf_writer[0],
                         0xFFFFFFFF)
        leaf_writer[1](base + leaf_off)

    blas = OFF_AS5

    def tri_leaf(off):
        for i, v in enumerate(tri):
            struct.pack_into("<3f", gpu, off + i * 12, *v)
        struct.pack_into("<II", gpu, off + 40, 0, 1 << 31)  # prim 0, opaque

    # BLAS compacted = 40 + align56(56 + 48) = 152
    put_as(blas, 96, (0, tri_leaf), (mn, mx), 152, 0)

    tlas = OFF_AS5 + 2 * AS5_SLOT

    def inst_leaf(off):
        struct.pack_into("<Q", gpu, off + 0, blas)          # bvh_ptr
        struct.pack_into("<I", gpu, off + 8, 7 | (0xFF << 24))
        struct.pack_into("<I", gpu, off + 12, 1 << 29)      # CULL_DISABLE
        ident = (1.0, 0.0, 0.0, 0.0,
                 0.0, 1.0, 0.0, 0.0,
                 0.0, 0.0, 1.0, 0.0)
        struct.pack_into("<12f", gpu, off + 16, *ident)     # wto
        struct.pack_into("<I", gpu, off + 68, 0)            # instance_id
        struct.pack_into("<12f", gpu, off + 72, *ident)     # otw

    # TLAS compacted = 40 + align56(56 + 120) = 264
    put_as(tlas, 96, (2, inst_leaf), (mn, mx), 264, 1)
    return tlas


# ------------------------------------------------------------ main --
def fab_push(fab, gmem, tun, rec):
    depth = TUN_DEPTHS[tun]
    head, tail = struct.unpack_from("<II", fab, FAB_STATE_OFF + tun * 16)
    assert head - tail < depth, "tunnel full"
    off = FAB_HDR_SIZE + tun * FAB_TUN_STRIDE + (head % depth) * len(rec)
    fab[off:off + len(rec)] = rec
    fab.flush()
    struct.pack_into("<I", fab, FAB_STATE_OFF + tun * 16, head + 1)
    fab.flush()
    struct.pack_into("<Q", gmem, OFF_TUNSTAT + tun * 32, head + 1)
    gmem.flush()


def fab_push_burst(fab, gmem, tun, recs):
    # Atomic multi-post: every record is written before the head
    # is published once, so the consumer's ingest pass sees the
    # whole burst together.
    depth = TUN_DEPTHS[tun]
    head, tail = struct.unpack_from("<II", fab, FAB_STATE_OFF + tun * 16)
    assert head - tail + len(recs) <= depth, "tunnel burst too deep"
    for k, rec in enumerate(recs):
        off = FAB_HDR_SIZE + tun * FAB_TUN_STRIDE + \
            ((head + k) % depth) * len(rec)
        fab[off:off + len(rec)] = rec
    fab.flush()
    struct.pack_into("<I", fab, FAB_STATE_OFF + tun * 16,
                     head + len(recs))
    fab.flush()
    struct.pack_into("<Q", gmem, OFF_TUNSTAT + tun * 32,
                     head + len(recs))
    gmem.flush()


def fab_pop(fab, gmem, tun, rec_size):
    depth = TUN_DEPTHS[tun]
    head, tail = struct.unpack_from("<II", fab, FAB_STATE_OFF + tun * 16)
    if head == tail:
        return None
    off = FAB_HDR_SIZE + tun * FAB_TUN_STRIDE + (tail % depth) * rec_size
    rec = bytes(fab[off:off + rec_size])
    struct.pack_into("<I", fab, FAB_STATE_OFF + tun * 16 + 4, tail + 1)
    fab.flush()
    struct.pack_into("<Q", gmem, OFF_TUNSTAT + tun * 32 + 8, tail + 1)
    gmem.flush()
    return rec


def main():
    run_dir, blocks = sys.argv[1], sys.argv[2]
    bin_dir = os.path.join(blocks, "bin")
    os.makedirs(run_dir, exist_ok=True)
    gpu_path = os.path.join(run_dir, "gpu_space.bin")
    reg_path = os.path.join(run_dir, "regfile.bin")
    with open(gpu_path, "wb") as f:
        f.truncate(GPU_SIZE)
    with open(reg_path, "wb") as f:
        f.truncate(REG_SIZE)
    gf = open(gpu_path, "r+b")
    gpu = mmap.mmap(gf.fileno(), GPU_SIZE)
    rf = open(reg_path, "r+b")
    reg = mmap.mmap(rf.fileno(), REG_SIZE)
    struct.pack_into("<II", reg, R_MAGIC, 0x4C475055, VERSION)

    # Tunnel bindings (types at their own table indices),
    # committed before the blocks launch. No BE process runs in
    # this checker: the driver consumes the FRAG2 tunnel itself.
    for tun, (prod, cons) in (
            (TUN_VS_DISPATCH2, (BLK_GEOM, BLK_SH)),
            (TUN_FS_STAMP2, (BLK_RAST, BLK_SH)),
            (TUN_FRAG2, (BLK_SH, BLK_BE)),
            (TUN_RT_REQ, (BLK_SH, BLK_RT_ID)),
            (TUN_RT_RESP, (BLK_RT_ID, BLK_SH))):
        struct.pack_into("<8I", gpu, OFF_TUNTAB + tun * 32,
                         tun, prod, cons, 1, TUN_DEPTHS[tun], 0, 0, 0)
    struct.pack_into("<I", reg, REG_TUN_COMMIT, 1)
    with open(gpu_path + ".fab", "wb") as f:
        f.truncate(FAB_SIZE)
    fabf = open(gpu_path + ".fab", "r+b")
    fab = mmap.mmap(fabf.fileno(), FAB_SIZE)

    tlas_off = build_scene(gpu)

    # bundles + draw states (with the M5 RT ext), one per program
    for i, words in enumerate(PROGRAMS):
        boff = OFF_BUNDLE + i * 0x10000
        struct.pack_into("<IIIIIIIIII", gpu, boff, BUNDLE_MAGIC, VERSION,
                         64, 0, 64, len(words), 0, 0, 0, 1)
        for j, w in enumerate(words):
            struct.pack_into("<I", gpu, boff + 64 + 4 * j, w)
        doff = OFF_DSTATE + i * 512
        struct.pack_into("<QIIQ", gpu, doff, 0, 0, 0, 0)
        struct.pack_into("<iiii", gpu, doff + 88, 0, 0, 800, 600)
        struct.pack_into("<Q", gpu, doff + 108, boff)   # bundle (res 0..1)
        struct.pack_into("<I", gpu, doff + 116, 0x2)    # reserved[2]=DS_RT
        # lgpu_draw_state5_ext at doff + 128
        struct.pack_into("<QII", gpu, doff + 128, tlas_off, 0, 0)

    procs, logs = [], {}

    def launch(name, argv):
        lf = open(os.path.join(run_dir, name + ".log"), "w")
        p = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                             text=True)
        procs.append(p)
        logs[name] = lf
        return p

    def wait_blk(blk):
        for _ in range(200):
            if struct.unpack_from("<I", reg, R_BLOCK_DB + 8 * blk + 4)[0]:
                return True
            time.sleep(0.05)
        return False

    ok = True

    def check(name, cond):
        nonlocal ok
        print(("check ok: " if cond else "CHECK FAIL: ") + name)
        ok = ok and bool(cond)

    def stat(blk, i):
        return struct.unpack_from("<Q", gpu,
                                  OFF_STATS + 128 * blk + 8 * i)[0]

    def m5(i):
        return struct.unpack_from("<Q", gpu, OFF_M5STAT + 8 * i)[0]

    def rt_entry_bytes(rid, flags, mask, ray):
        e = bytearray(1088)
        o, tmin, d, tmax = ray
        struct.pack_into("<IIQIII", e, 0, RT_REQ_MAGIC, rid, tlas_off,
                         flags, mask, 1)
        struct.pack_into("<6f", e, 32, o[0], o[1], o[2],
                         d[0], d[1], d[2])
        struct.pack_into("<ff", e, 32 + 24, tmin, tmax)
        return bytes(e)

    def post_rt(rid, ray, flags=0x1, mask=0xFF):
        fab_push(fab, gpu, TUN_RT_REQ,
                 rt_entry_bytes(rid, flags, mask, ray))

    def post_rt_burst(items):
        fab_push_burst(fab, gpu, TUN_RT_REQ,
                       [rt_entry_bytes(rid, 0x1, 0xFF, ray)
                        for (rid, ray) in items])

    def read_rt_resps(n, timeout=60):
        out = []
        t0 = time.time()
        while len(out) < n and time.time() - t0 < timeout:
            rec = fab_pop(fab, gpu, TUN_RT_RESP, 1088)
            if rec is None:
                time.sleep(0.01)
                continue
            magic, rid, status = struct.unpack_from("<III", rec, 0)
            hit = struct.unpack_from("<IfffIIII", rec, 16)
            out.append((rid, status, hit))
        return out

    def warp_entry_bytes(i):
        e = bytearray(320)
        struct.pack_into("<IIQQQIII", e, 0, 1, 100 + i,
                         OFF_BUNDLE + i * 0x10000, 0, 0, 0, TILES[i], 0)
        struct.pack_into("<III", e, 40, 0, 0, 0xFFFF)
        struct.pack_into("<Q", e, 144, OFF_DSTATE + i * 512)
        return bytes(e)

    def post_warps(idxs):
        fab_push_burst(fab, gpu, TUN_FS_STAMP2,
                       [warp_entry_bytes(i) for i in idxs])

    frags = {}

    def drain_frags():
        while True:
            rec = fab_pop(fab, gpu, TUN_FRAG2, 512)
            if rec is None:
                break
            typ, tile = struct.unpack_from("<II", rec, 0)
            if typ == 4:
                cols = [struct.unpack_from("<IIII", rec, 24 + 16 * l)
                        for l in range(16)]
                frags.setdefault(tile, []).append(cols)

    def wait_frag(tile, timeout=120):
        t0 = time.time()
        while time.time() - t0 < timeout:
            drain_frags()
            if tile in frags:
                return True
            time.sleep(0.02)
        return False

    try:
        launch("rt", [os.path.join(bin_dir, "lgpu_rt"), gpu_path,
                      reg_path])
        if not wait_blk(BLK_RT):
            print("CHECK FAIL: rt block never ready")
            return 1
        print("rt block up (async service); SH launches after P0")

        # ---- P0: single-post references, then the burst -----------
        post_rt(9001, HIT_RAY)
        post_rt(9002, MISS_RAY)
        post_rt(9003, HIT2_RAY)
        ref = {r[0]: r for r in read_rt_resps(3)}
        check("P0 singles: all three reference requests OK",
              len(ref) == 3 and all(r[1] == 0 for r in ref.values()))
        if len(ref) == 3:
            print("P0 hit ref:", ref[9001][2])
            print("P0 miss ref:", ref[9002][2])
            print("P0 hit2 ref:", ref[9003][2])
            check("P0: hit ray committed a triangle hit",
                  (ref[9001][2][0] & 3) == 1)
            check("P0: miss ray committed no hit",
                  (ref[9002][2][0] & 3) == 0 and
                  ref[9002][2][1] == 100.0)
            check("P0: hit ray custom index == 7 (identity instance)",
                  ref[9001][2][6] == 7)

        base5, base6 = stat(BLK_RT, 5), stat(BLK_RT, 6)
        post_rt_burst(((9101, HIT_RAY), (9102, MISS_RAY),
                       (9103, HIT2_RAY), (9104, HIT_RAY)))
        burst = {r[0]: r for r in read_rt_resps(4)}
        check("P0 burst: all four responses received, status OK",
              len(burst) == 4 and all(r[1] == 0 for r in burst.values()))
        check("P0 burst: payloads match the single-post references "
              "per request_id (order-independent)",
              len(burst) == 4 and len(ref) == 3 and
              burst[9101][2] == ref[9001][2] and
              burst[9102][2] == ref[9002][2] and
              burst[9103][2] == ref[9003][2] and
              burst[9104][2] == ref[9001][2])
        check("P0 burst: RT in-flight peak reached 4",
              stat(BLK_RT, 5) >= 4)
        check("P0 burst: out-of-order completions observed (c[6] >= 1)",
              stat(BLK_RT, 6) - base6 >= 1)
        print("RT evidence: in-flight peak=%d, ooo=%d, requests=%d" %
              (stat(BLK_RT, 5), stat(BLK_RT, 6), stat(BLK_RT, 0)))

        launch("sh", [os.path.join(bin_dir, "lgpu_sh"), gpu_path,
                      reg_path])
        if not wait_blk(BLK_SH):
            print("CHECK FAIL: sh block never ready")
            return 1
        print("sh block up (M3 scheduler + M5 trace)")

        # ---- P1: two outstanding queries + sibling interleave -----
        m5_before = [m5(i) for i in range(6)]
        post_warps([0, 1])
        got_a = wait_frag(TILES[0])
        got_b = wait_frag(TILES[1])
        check("P1: both warps produced fragments", got_a and got_b)
        if got_a and len(ref) == 3:
            # lane color = (hit.t, hit.bary_u, miss.t, miss.hit_word)
            exp_a = [struct.unpack("<I", struct.pack(
                "<f", ref[9001][2][1]))[0],
                struct.unpack("<I", struct.pack(
                    "<f", ref[9001][2][2]))[0],
                struct.unpack("<I", struct.pack(
                    "<f", ref[9002][2][1]))[0],
                ref[9002][2][0]]
            got = list(frags[TILES[0]][0][0])
            print("P1 A frag lane0:", [hex(x) for x in got],
                  "expected:", [hex(x) for x in exp_a])
            check("P1: warp A color == (hit.t, hit.bary_u, miss.t, "
                  "miss.hit_word) from the P0 references",
                  got == exp_a)
        exp_b = [fbits(v) for v in (0.25, 0.5, 0.75, 1.0)]
        if got_b:
            check("P1: warp B color == its constant",
                  list(frags[TILES[1]][0][0]) == exp_b)
        dm = [m5(i) - m5_before[i] for i in range(6)]
        print("M5 evidence P1: trace_sends=%d trace_parks=%d "
              "trace_hwm=%d slices_while_parked=%d" %
              (dm[0], dm[1], m5(2), dm[4]))
        check("P1: warp A issued 2 trace sends", dm[0] >= 2)
        check("P1: per-warp trace outstanding peak == 2", m5(2) == 2)
        check("P1: warp parked on a pending trace result "
              "(trace_parks >= 1)", dm[1] >= 1)
        check("P1: sibling warp executed while A was parked "
              "(slices_while_parked >= 1)", dm[4] >= 1)

        # ---- P2: third query on a busy base parks at issue --------
        m5_before = [m5(i) for i in range(6)]
        post_warps([2])
        got_c = wait_frag(TILES[2])
        check("P2: warp C produced a fragment", got_c)
        if got_c and len(ref) == 3:
            exp_c = [struct.unpack("<I", struct.pack(
                "<f", ref[9003][2][1]))[0],
                struct.unpack("<I", struct.pack(
                    "<f", ref[9003][2][2]))[0],
                struct.unpack("<I", struct.pack(
                    "<f", ref[9002][2][1]))[0],
                ref[9003][2][0]]
            got = list(frags[TILES[2]][0][0])
            print("P2 C frag lane0:", [hex(x) for x in got],
                  "expected:", [hex(x) for x in exp_c])
            check("P2: warp C color == (hit2.t, hit2.bary_u, miss.t, "
                  "hit2.hit_word)", got == exp_c)
        dm = [m5(i) - m5_before[i] for i in range(6)]
        print("M5 evidence P2: trace_sends=%d trace_parks=%d" %
              (dm[0], dm[1]))
        check("P2: warp C issued 3 trace sends", dm[0] == 3)
        check("P2: an issue or consume park occurred (>= 1)",
              dm[1] >= 1)

        check("no SH hard errors", stat(BLK_SH, 4) == 0)
        check("no RT hard errors", stat(BLK_RT, 4) == 0)
    finally:
        for p in procs:
            p.terminate()
        for p in procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
        for lf in logs.values():
            lf.close()

    print("M5 ASYNC DIRECTED %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
