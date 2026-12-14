#!/usr/bin/env python3
"""m3_async_diff.py — M3 directed gate for TEX asynchrony + the G7
implicit-synchronization rules (plan S6 M3 gate (b)).

Drives the real SH and TEX block binaries over the fabric stream
tunnels (fabric stage 1) with hand-assembled FS-stage warps
(pushed straight to the FS_STAMP2 tunnel, the same records RAST2
posts) and raw TEX_REQ tunnel requests. Phases:

  P0  TEX-level burst: four requests posted back-to-back must all
      be in flight together (TEX c[5] peak == 4), complete out of
      order (TEX c[6] >= 1), and return per-request-correct
      payloads matched by request_id (order-independent
      correctness). Single-post references are taken first.
  P1  Scoreboard + interleave: warp A issues TWO tex.samples
      before consuming either, runs independent ALU work, then
      parks on the first consuming read (SH c[9] >= 1, per-warp
      outstanding peak c[10] >= 2). Sibling warp B (long ALU loop)
      executes while A is parked (SH c[14] >= 1). A's fragment
      color must equal the f32 sum of the two single-post sample
      results — response order cannot change the value.
  P2  Drain at endpgm: tex.store then endpgm — the warp parks on
      the drain (SH c[11] >= 1) and the store's texels are in
      texture memory once the warp has committed.
  P3  Drain at bar.wg: tex.store, bar.wg, then tex.load of the
      same texel must observe the stored value (the load is only
      issued after the barrier's implicit drain releases).
  P4  Bounded queue: nine dquery.size ops from one warp — the ninth
      issue parks on the full per-warp queue (depth 8, SH
      c[12] >= 1); all nine results are consumed correctly.
  P5  Killed lanes (G7 iv): a tex.sample whose lanes are killed
      while it is in flight has its results dropped on arrival
      (SH c[15] == 16 participating lanes; the warp still retires,
      posts no fragment); a tex.store issued before the kill
      still lands its texels.

The load-drop in P5 is black-box-indistinguishable from the
deferred-kill suppression of the consuming rtwrite (dead lanes
never write outputs either way), so its evidence is the SH-side
counter plus the code path; the report states this plainly.

Usage: m3_async_diff.py <run_dir> <blocks_dir>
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
BLK_SH, BLK_TEX = 4, 5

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
TUN_TEX_REQ, TUN_TEX_RESP = 6, 7
BLK_GEOM, BLK_RAST, BLK_SH, BLK_TEX, BLK_BE = 2, 3, 4, 5, 6
TUN_DEPTHS = {TUN_VS_DISPATCH2: 16, TUN_FS_STAMP2: 16,
              TUN_FRAG2: 64, TUN_TEX_REQ: 16, TUN_TEX_RESP: 16}
OFF_TEXIMG = 0x2E00000
OFF_IMGTAB = 0x2F00000
OFF_SAMPTAB = 0x2F10000
OFF_BUNDLE = 0x800000      # + 0x10000 per program
OFF_DSTATE = 0x900000      # + 256 per program

RING_MAGIC = 0x52494E47
VERSION = 0x00010000
BUNDLE_MAGIC = 0x424E444C
LLVM_LIB = "/Local/chenpeng/lavapipe-demo/deps/llvm/lib/x86_64-unknown-linux-gnu"

F3_SAMPLE, F3_LOAD, F3_STORE = 0, 5, 6
DQ_SIZE = 0  # dquery funct3 (Landing 2: SIZE left the tex group)
TEXW, TEXH = 64, 64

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


def s_type(op, f3, rs1, rs2, imm):
    return (((imm >> 5) & 0x7F) << 25) | (rs2 << 20) | (rs1 << 15) | \
        (f3 << 12) | ((imm & 0x1F) << 7) | op


def b_type(op, f3, rs1, rs2, imm):
    return (((imm >> 12) & 1) << 31) | (((imm >> 5) & 0x3F) << 25) | \
        (rs2 << 20) | (rs1 << 15) | (f3 << 12) | \
        (((imm >> 1) & 0xF) << 8) | (((imm >> 11) & 1) << 7) | op


def addi(rd, rs1, imm):
    return i_type(0x13, 0, rd, rs1, imm)


def add(rd, rs1, rs2):
    return r_type(0x33, 0, 0, rd, rs1, rs2)


def lw(rd, rs1, imm):
    return i_type(0x03, 2, rd, rs1, imm)


def lui(rd, imm20):
    return ((imm20 & 0xFFFFF) << 12) | (rd << 7) | 0x37


def li(rd, val):
    """Load a 32-bit value (sign-adjusted lui+addi pair or addi)."""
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


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def fbits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def texel(x, y):
    return (x & 0xFF, y & 0xFF, (x ^ y) & 0xFF, 255)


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
        # Zfinx: a float constant in an x register is its bit
        # pattern loaded as an integer (no fmv exists).
        return self.li(frd, fbits(val))

    def done(self):
        return self.w


# ------------------------------------------------------- programs ---
def prog_two_samples():
    """A: two samples issued back-to-back, independent ALU, then
    consume both and rtwrite the sum. Landing 2 bank model: the
    coords stage into SPR source bank 0 with spr.st, the samples
    target destination banks 2 and 3 (distinct banks, so both
    ops are outstanding at once -- the per-bank tracking is
    what makes the pair independent), and the results come back
    with spr.ld.sync, which is where the consuming park lands."""
    a = Asm()
    a.emit(lw(29, 10, 16), lw(7, 10, 20))        # img handle (rs1);
                                                 # samp handle in
                                                 # the t2 staging reg
    a.fconst(8, 10.5 / 64.0).fconst(9, 20.5 / 64.0)
    a.fconst(10, 0.0).fconst(11, 0.0)
    a.emit(isa.enc_sprx(0, 0, 8, 0x03))          # u, v -> bank 0 slots 0, 1
    a.emit(isa.enc_tex(F3_SAMPLE, 2, 29, 0))  # dst bank 2
    a.fconst(16, 30.5 / 64.0).fconst(17, 40.5 / 64.0)
    a.fconst(18, 0.0).fconst(19, 0.0)
    a.emit(isa.enc_sprx(0, 0, 16, 0x03))
    a.emit(isa.enc_tex(F3_SAMPLE, 3, 29, 0))  # dst bank 3
    for _ in range(40):                          # independent work
        a.emit(addi(23, 23, 1))
    a.emit(isa.enc_sprx(3, 2, 8, 0x0F))          # bank 2 -> x8..x11
    a.emit(isa.enc_sprx(3, 3, 16, 0x0F))         # bank 3 -> x16..x19
    a.emit(fadd_s(24, 8, 16), fadd_s(25, 9, 17),
           fadd_s(26, 10, 18), fadd_s(27, 11, 19))
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


def prog_sibling():
    """B: long ALU loop, constant color."""
    a = Asm()
    a.emit(addi(23, 0, 0))
    a.li(24, 300000)
    loop_at = len(a.w)
    a.emit(addi(23, 23, 1))
    a.emit(blt(23, 24, (loop_at - len(a.w)) * 4))
    a.fconst(24, 0.25).fconst(25, 0.5).fconst(26, 0.75).fconst(27, 1.0)
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


def _store_prelude(a, tx, ty, rgba):
    # Landing 2: axis coords to source bank slots 0/1, the data
    # anchored at slots 4..7 (slot table section 6); the store
    # word names no destination bank (rd field 0).
    a.emit(lw(29, 10, 16))
    a.li(8, tx)
    a.li(9, ty)
    a.fconst(10, 0.0).fconst(11, 0.0)
    for i, v in enumerate(rgba):
        a.fconst(12 + i, v)
    a.emit(isa.enc_sprx(0, 0, 8, 0x03))
    a.emit(isa.enc_sprx(0, 0, 12, 0xF0))
    a.emit(isa.enc_tex(F3_STORE, 0, 29, 0))


def prog_store_endpgm():
    a = Asm()
    _store_prelude(a, 5, 7, (1.0, 0.5, 0.25, 1.0))
    a.fconst(24, 0.125).fconst(25, 0.375).fconst(26, 0.625)
    a.fconst(27, 0.875)
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


def prog_store_bar_load():
    a = Asm()
    _store_prelude(a, 9, 3, (0.2, 0.4, 0.6, 0.8))
    a.emit(isa.enc_barwg())
    a.li(16, 9)
    a.li(17, 3)
    a.fconst(18, 0.0).fconst(19, 0.0)
    # Load: coords to slots 0/1, the level (0, in x18) to slot 2;
    # results back from destination bank 2 into x16..x19.
    a.emit(isa.enc_sprx(0, 0, 16, 0x07))
    a.emit(isa.enc_tex(F3_LOAD, 2, 29, 0))
    a.emit(isa.enc_sprx(3, 2, 16, 0x0F))
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 16), isa.enc_endpgm())
    return a.done()


def prog_size9():
    a = Asm()
    a.emit(lw(29, 10, 16), lw(30, 10, 20))
    # dquery.size results are x-register PAIRS at rd/rd+1:
    # issue at strided bases so no issue's write set overlaps a
    # pending pair -- the queue-full park in P4 depends on all
    # nine issues going out back-to-back. rs2 (x30) carries the
    # lod operand; the sampler handle value staged there is 0,
    # which is the level these queries ask about.
    for rd in range(5, 23, 2):
        a.emit(isa.enc_dquery(DQ_SIZE, rd, 29, 30))
    a.emit(add(28, 5, 6))
    for rd in range(7, 23):
        a.emit(add(28, 28, rd))
    a.emit(addi(24, 28, 0), addi(25, 0, 0), addi(26, 0, 0),
           addi(27, 0, 0))
    a.emit(addi(29, 0, 0), isa.enc_rtwrite(29, 24), isa.enc_endpgm())
    return a.done()


def prog_killed_load():
    a = Asm()
    a.emit(lw(29, 10, 16), lw(7, 10, 20))
    a.fconst(8, 12.5 / 64.0).fconst(9, 12.5 / 64.0)
    a.fconst(10, 0.0).fconst(11, 0.0)
    a.emit(isa.enc_sprx(0, 0, 8, 0x03))
    a.emit(isa.enc_tex(F3_SAMPLE, 2, 29, 0))
    a.emit(isa.enc_kill())
    for _ in range(8):
        a.emit(addi(23, 23, 1))
    a.emit(isa.enc_sprx(3, 2, 8, 0x0F))
    a.emit(fadd_s(24, 8, 10), fadd_s(25, 9, 11),
           fadd_s(26, 10, 10), fadd_s(27, 11, 11))
    a.emit(addi(28, 0, 0), isa.enc_rtwrite(28, 24), isa.enc_endpgm())
    return a.done()


def prog_killed_store():
    a = Asm()
    _store_prelude(a, 21, 22, (0.1, 0.2, 0.3, 0.4))
    a.emit(isa.enc_kill(), isa.enc_endpgm())
    return a.done()


PROGRAMS = [prog_two_samples(), prog_sibling(), prog_store_endpgm(),
            prog_store_bar_load(), prog_size9(), prog_killed_load(),
            prog_killed_store()]
TILES = [11, 12, 13, 14, 15, 16, 17]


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
    # whole burst together (the property the ring form's single
    # head bump provided).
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
            (TUN_TEX_REQ, (BLK_SH, BLK_TEX)),
            (TUN_TEX_RESP, (BLK_TEX, BLK_SH))):
        struct.pack_into("<8I", gpu, OFF_TUNTAB + tun * 32,
                         tun, prod, cons, 1, TUN_DEPTHS[tun], 0, 0, 0)
    struct.pack_into("<I", reg, REG_TUN_COMMIT, 1)
    with open(gpu_path + ".fab", "wb") as f:
        f.truncate(FAB_SIZE)
    fabf = open(gpu_path + ".fab", "r+b")
    fab = mmap.mmap(fabf.fileno(), FAB_SIZE)

    # texture: texel(x, y) = (x, y, x^y, 255)
    for y in range(TEXH):
        for x in range(TEXW):
            struct.pack_into("<BBBB", gpu, OFF_TEXIMG + (y * TEXW + x) * 4,
                             *texel(x, y))
    # image desc (handle 0): one level
    struct.pack_into("<QIIIII4B", gpu, OFF_IMGTAB, OFF_TEXIMG, TEXW * 4,
                     TEXW * TEXH * 4, TEXW, TEXH, 1, 1, 2, 0, 1)
    # sampler desc (handle 0): NEAREST / NEAREST / mip NONE, clamp-edge
    gpu[OFF_SAMPTAB + 0] = 2
    gpu[OFF_SAMPTAB + 1] = 2
    gpu[OFF_SAMPTAB + 2] = 2
    gpu[OFF_SAMPTAB + 3] = 0
    gpu[OFF_SAMPTAB + 4] = 0
    gpu[OFF_SAMPTAB + 5] = 2

    # bundles + draw states, one per program
    for i, words in enumerate(PROGRAMS):
        boff = OFF_BUNDLE + i * 0x10000
        struct.pack_into("<IIIIIIIIII", gpu, boff, BUNDLE_MAGIC, VERSION,
                         64, 0, 64, len(words), 0, 0, 0, 1)
        for j, w in enumerate(words):
            struct.pack_into("<I", gpu, boff + 64 + 4 * j, w)
        doff = OFF_DSTATE + i * 256
        struct.pack_into("<QIIQ", gpu, doff, OFF_IMGTAB, 32, 16,
                         OFF_SAMPTAB)
        struct.pack_into("<Q", gpu, doff + 24, 0)      # handles[0] img
        struct.pack_into("<Q", gpu, doff + 32, 0)      # handles[1] samp
        struct.pack_into("<iiii", gpu, doff + 88, 0, 0, 800, 600)
        # depth_mode @104 (0); reserved[0..1] (u64) @108
        struct.pack_into("<Q", gpu, doff + 108, boff)

    procs, logs = [], {}

    def launch(name, argv, env_extra=None):
        lf = open(os.path.join(run_dir, name + ".log"), "w")
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        p = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                             text=True, env=env)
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

    def tex_entry_bytes(rid, funct3, aux, coords, lod=0.0, level=0,
                        raw=False, group=0):
        e = bytearray(1408)
        struct.pack_into("<IIIIQ", e, 0, 1, funct3, aux, group, rid)
        struct.pack_into("<QQII", e, 24, OFF_IMGTAB, OFF_SAMPTAB,
                         32, 16)
        struct.pack_into("<II", e, 48, 0xFFFFFFFF, 0)
        for l in range(32):
            struct.pack_into("<Q", e, 56 + 8 * l, 0)
            struct.pack_into("<Q", e, 312 + 8 * l, 0)
            if raw:  # LOAD/STORE: coords are integer bit patterns
                struct.pack_into("<IIII", e, 568 + 16 * l, *coords)
            else:
                struct.pack_into("<ffff", e, 568 + 16 * l, *coords)
            struct.pack_into("<f", e, 1080 + 4 * l, lod)
            struct.pack_into("<I", e, 1208 + 4 * l, level)
        return bytes(e)

    def post_tex(rid, funct3, aux, coords, lod=0.0, level=0, raw=False,
                 group=0):
        fab_push(fab, gpu, TUN_TEX_REQ,
                 tex_entry_bytes(rid, funct3, aux, coords, lod, level,
                                 raw, group))

    def post_tex_burst(reqs):
        # Atomic multi-post (fab_push_burst): TEX's ingest pass
        # drains the whole burst into its in-flight table in one
        # pass, so co-residency (and the out-of-order completion
        # that follows from the burst serve policy) is
        # deterministic, not a posting race.
        fab_push_burst(fab, gpu, TUN_TEX_REQ,
                       [tex_entry_bytes(rid, funct3, aux, coords, 0.0,
                                        0, raw, group)
                        for (rid, funct3, aux, coords, raw, group)
                        in reqs])

    def read_tex_resps(n, timeout=60):
        out = []
        t0 = time.time()
        while len(out) < n and time.time() - t0 < timeout:
            rec = fab_pop(fab, gpu, TUN_TEX_RESP, 1024)
            if rec is None:
                time.sleep(0.01)
                continue
            rid, status = struct.unpack_from("<QI", rec, 0)
            rgba = [struct.unpack_from("<IIII", rec, 16 + 16 * l)
                    for l in range(32)]
            size = struct.unpack_from("<Q", rec, 528)[0]
            out.append((rid, status, rgba, size))
        return out

    def warp_entry_bytes(i):
        e = bytearray(320)
        struct.pack_into("<IIQQQIII", e, 0, 1, 100 + i,
                         OFF_BUNDLE + i * 0x10000, 0, 0, 0, TILES[i], 0)
        struct.pack_into("<III", e, 40, 0, 0, 0xFFFF)
        struct.pack_into("<Q", e, 144, OFF_DSTATE + i * 256)
        return bytes(e)

    def post_warp(i):
        fab_push(fab, gpu, TUN_FS_STAMP2, warp_entry_bytes(i))

    def post_warps(idxs):
        # Atomic multi-post: all entries written before one head
        # publish, so the warps become resident in the same
        # scheduler pass (P1's interleave evidence depends on
        # co-residency, not on posting timing).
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
        launch("tex", [os.path.join(bin_dir, "lgpu_tex"), gpu_path,
                       reg_path],
               env_extra={"LD_LIBRARY_PATH": LLVM_LIB})
        if not wait_blk(BLK_TEX):
            print("CHECK FAIL: tex block never ready")
            return 1
        print("tex block up (async service); SH launches after P0 "
              "(the driver owns the TEX_RESP tunnel until then)")

        # ---- P0: single-post references, then the burst -----------
        s1 = (10.5 / 64.0, 20.5 / 64.0, 0.0, 0.0)
        s2 = (30.5 / 64.0, 40.5 / 64.0, 0.0, 0.0)
        post_tex(9001, F3_SAMPLE, 0, s1)
        post_tex(9002, F3_SAMPLE, 0, s2)
        post_tex(9003, F3_LOAD, 0, (12, 12, 0, 0), raw=True)
        post_tex(9004, DQ_SIZE, 0, (0.0, 0.0, 0.0, 0.0), group=8)
        ref = {r[0]: r for r in read_tex_resps(4)}
        check("P0 singles: all four reference requests OK",
              len(ref) == 4 and all(r[1] == 0 for r in ref.values()))
        exp_load = tuple(fbits(b / 255.0) for b in texel(12, 12))
        check("P0 load reference == pattern texel / 255",
              tuple(ref[9003][2][0]) == exp_load)
        exp_size = 64 | (64 << 16) | (1 << 32) | (1 << 48)
        check("P0 size reference == packed dims",
              ref[9004][3] == exp_size)

        base5 = stat(BLK_TEX, 5)
        base6 = stat(BLK_TEX, 6)
        post_tex_burst(((9101, F3_SAMPLE, 0, s1, False, 0),
                        (9102, F3_SAMPLE, 0, s2, False, 0),
                        (9103, F3_LOAD, 0, (12, 12, 0, 0), True, 0),
                        (9104, DQ_SIZE, 0, (0.0, 0.0, 0.0, 0.0),
                         False, 8)))
        burst = {r[0]: r for r in read_tex_resps(4)}
        check("P0 burst: all four responses received, status OK",
              len(burst) == 4 and all(r[1] == 0 for r in burst.values()))
        check("P0 burst: payloads match the single-post references "
              "per request_id (order-independent)",
              burst[9101][2] == ref[9001][2] and
              burst[9102][2] == ref[9002][2] and
              burst[9103][2] == ref[9003][2] and
              burst[9104][3] == ref[9004][3])
        check("P0 burst: TEX in-flight peak reached 4 (all burst "
              "requests co-resident)", stat(BLK_TEX, 5) >= 4)
        check("P0 burst: out-of-order completions observed (c[6] >= 1)",
              stat(BLK_TEX, 6) - base6 >= 1)
        print("TEX evidence: in-flight peak=%d, ooo completions=%d, "
              "responses posted=%d" % (stat(BLK_TEX, 5), stat(BLK_TEX, 6),
                                       stat(BLK_TEX, 7)))

        launch("sh", [os.path.join(bin_dir, "lgpu_sh"), gpu_path, reg_path])
        if not wait_blk(BLK_SH):
            print("CHECK FAIL: sh block never ready")
            return 1
        print("sh block up (M3 scheduler)")

        # ---- P1: scoreboard + sibling interleave ------------------
        sh_before = [stat(BLK_SH, i) for i in range(16)]
        post_warps([0, 1])
        got_a = wait_frag(TILES[0])
        got_b = wait_frag(TILES[1])
        check("P1: both warps produced fragments", got_a and got_b)
        exp_a = []
        for c in range(4):
            v1 = struct.unpack("<f", struct.pack(
                "<I", ref[9001][2][0][c]))[0]
            v2 = struct.unpack("<f", struct.pack(
                "<I", ref[9002][2][0][c]))[0]
            exp_a.append(fbits(f32(v1 + v2)))
        if got_a:
            print("P1 A frag lane0:", [hex(x) for x in frags[TILES[0]][0][0]],
                  "expected:", [hex(x) for x in exp_a])
            print("P1 A frag lane1:", [hex(x) for x in frags[TILES[0]][0][1]])
        check("P1: warp A color == f32(sample1 + sample2) per channel",
              got_a and list(frags[TILES[0]][0][0]) == exp_a)
        exp_b = [fbits(v) for v in (0.25, 0.5, 0.75, 1.0)]
        if got_b:
            print("P1 B frag lane0:", [hex(x) for x in frags[TILES[1]][0][0]],
                  "expected:", [hex(x) for x in exp_b])
        check("P1: warp B color == its constant",
              got_b and list(frags[TILES[1]][0][0]) == exp_b)
        d = [stat(BLK_SH, i) - sh_before[i] for i in range(16)]
        print("SH evidence P1: scoreboard parks=%d, outstanding peak "
              "(abs)=%d, slices=%d, slices-while-parked=%d" %
              (d[9], stat(BLK_SH, 10), d[13], d[14]))
        check("P1: per-warp outstanding peak >= 2 (SH c[10])",
              stat(BLK_SH, 10) >= 2)
        check("P1: warp A parked on a pending result (c[9] delta >= 1)",
              d[9] >= 1)
        check("P1: sibling warp B executed while A was parked "
              "(c[14] delta >= 1)", d[14] >= 1)

        # ---- P2: store -> endpgm drain ----------------------------
        sh_before = [stat(BLK_SH, i) for i in range(16)]
        post_warp(2)
        got_c = wait_frag(TILES[2])
        check("P2: warp C fragment arrived (warp retired)", got_c)
        got_texel = struct.unpack_from("<BBBB", gpu,
                                       OFF_TEXIMG + (7 * TEXW + 5) * 4)
        print("P2 texel (5,7) actual:", tuple(got_texel))
        check("P2: stored texel (5,7) == (255,128,64,255) after the "
              "endpgm drain", tuple(got_texel) == (255, 128, 64, 255))
        d11 = stat(BLK_SH, 11) - sh_before[11]
        print("SH evidence P2: drain parks delta=%d" % d11)
        check("P2: endpgm parked on the outstanding store (c[11] >= 1)",
              d11 >= 1)

        # ---- P3: store -> bar.wg -> load --------------------------
        sh_before = [stat(BLK_SH, i) for i in range(16)]
        post_warp(3)
        got_d = wait_frag(TILES[3])
        exp_d = [fbits(b / 255.0) for b in (51, 102, 153, 204)]
        if got_d:
            print("P3 D frag lane0:", [hex(x) for x in frags[TILES[3]][0][0]],
                  "expected:", [hex(x) for x in exp_d])
        check("P3: load after bar.wg observes the drained store "
              "(51,102,153,204)/255",
              got_d and list(frags[TILES[3]][0][0]) == exp_d)
        d11 = stat(BLK_SH, 11) - sh_before[11]
        print("SH evidence P3: drain parks delta=%d" % d11)
        check("P3: bar.wg parked on the outstanding store (c[11] >= 1)",
              d11 >= 1)

        # ---- P4: bounded per-warp queue ---------------------------
        sh_before = [stat(BLK_SH, i) for i in range(16)]
        post_warp(4)
        got_e = wait_frag(TILES[4])
        exp_e = (9 * ((exp_size & 0xFFFFFFFF) +
                       (exp_size >> 32))) & 0xFFFFFFFF
        check("P4: nine tex.size results consumed correctly "
              "(sum of pair words == 9 * (low + high))",
              got_e and frags[TILES[4]][0][0][0] == exp_e)
        d12 = stat(BLK_SH, 12) - sh_before[12]
        print("SH evidence P4: queue-full parks delta=%d, outstanding "
              "peak (abs)=%d" % (d12, stat(BLK_SH, 10)))
        check("P4: ninth issue parked on the full queue (c[12] >= 1)",
              d12 >= 1)

        # ---- P5: killed lanes -------------------------------------
        sh_before = [stat(BLK_SH, i) for i in range(16)]
        req_before = stat(BLK_SH, 0)
        post_warp(5)
        # warp F retires without a fragment; wait for its commit.
        t0 = time.time()
        while stat(BLK_SH, 0) == req_before and time.time() - t0 < 120:
            drain_frags()
            time.sleep(0.02)
        check("P5: killed-load warp retired (SH committed its request)",
              stat(BLK_SH, 0) > req_before)
        drain_frags()
        if TILES[5] in frags:
            print("P5 F frag present, lane0:",
                  [hex(x) for x in frags[TILES[5]][0][0]])
        check("P5: killed-load warp posted no fragment",
              TILES[5] not in frags)
        d15 = stat(BLK_SH, 15) - sh_before[15]
        print("SH evidence P5: load lanes dropped at install delta=%d"
              % d15)
        check("P5: in-flight load results dropped on arrival for the "
              "16 killed lanes (c[15] delta == 16)", d15 == 16)

        req_before = stat(BLK_SH, 0)
        post_warp(6)
        t0 = time.time()
        while stat(BLK_SH, 0) == req_before and time.time() - t0 < 120:
            time.sleep(0.02)
        got_texel = struct.unpack_from("<BBBB", gpu,
                                       OFF_TEXIMG + (22 * TEXW + 21) * 4)
        print("P5 texel (21,22) actual:", tuple(got_texel))
        check("P5: store issued before the kill still landed "
              "(texel (21,22) == (26,51,77,102))",
              tuple(got_texel) == (26, 51, 77, 102))

        check("no SH hard errors", stat(BLK_SH, 4) == 0)
        check("no TEX hard errors", stat(BLK_TEX, 4) == 0)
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

    print("M3 ASYNC DIRECTED %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
