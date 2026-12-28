#!/usr/bin/env python3
"""tg_diff.py -- TG gate (ADR-0016/0017/0018): the lgpu_tg block vs the
host generator, bit-exact, through the real block interface.

The checker plays the firmware's producer role (the
m5_ray_diff precedent): it creates the GPU-space and register
images, programs the Q_TG ring header, launches bin/lgpu_tg,
and per job posts the request on the ring, rings the TG
doorbell, and polls the TG status word for the job seq --
exactly tg_dispatch's form in the firmware. Points are read
back from the job's GPU-memory buffer; indices are appended
through the staging FIFO into the L2 index arena (Q8.2,
ADR-0017) and read back at their arena offsets. Both compare
bit-exact against the oracle: the host CHWTessellator
(mesa auxiliary/tessellator) compiled at gate time
(tg_refd.cpp), driven over the same job list.

Coverage: 3 domains x 4 spacings (equal/pow2/fractional-odd/
fractional-even) x 4 output primitives (point/line/cw/ccw) x
directed factor sets -- minimum, L=64 quad (4225 points +
24576 indices), L=64 tri/isoline, fractional and asymmetric
factors, picture-frame epsilon, culled patches (outer 0 /
negative / NaN), clamped over-range factors. Plus protocol
checks: bad domain -> BAD_REQ with completion posted, output
capacity below generation -> OVERFLOW with no write past the
capacity (sentinel), and the stats request counter. Arena
checks (Q8.2): a multi-patch draw appending monotonically
into one arena sized from the factor-derived count sum
(offsets computable ahead, arena_next chain verified,
indices bit-exact at arena offsets), staging-FIFO boundary
cases (tail-only, exact depth/multiple, crossing, overflow
tail), arena protocol (append window outside the arena and
bad cache policy -> BAD_REQ with nothing written, generation
past the window -> OVERFLOW), and a PA-side sequential
reader form (prefetch-lookahead chunk reads, primitive
formation, global binning counts) whose stream equals the
oracle stream. Width checks (Q8.4, ADR-0018): the full
672-job differential runs at each generation width 1/2/4
points/cycle (plus the width-0 default form), bit-exact
against the scalar oracle at every width, with result
width/point-beat/index-beat/cycle fields asserted
(beats = ceil(count / width), index beats at 6*width,
cycles = max of the two); a bad width is BAD_REQ. The PA
reader is a checker form of the
consumption contract, not a PA block: PA lives inside the
geometry front-end block and tessellating-draw integration
waits on TCS/TES dispatch forms (named boundary).

Usage: tg_diff.py <run_dir> <blocks_dir>
Exit 0 iff every check passes.
"""
import math
import mmap
import os
import struct
import subprocess
import sys
import time

GPU_SIZE = 64 << 20
REG_SIZE = 4096
R_BLOCK_DB = 0x040
BLK_TG = 8
OFF_Q_TG = 0x3FF5000
RING_N = 16
OFF_POINTS = 0x2A00000   # arena2 region, checker-placed buffers
OFF_INDICES = 0x2A10000
OFF_RESULT = 0x2A20000
OFF_ARENA = 0x2A30000    # per-draw L2 index arena (Q8.2)
FIFO_DEPTH = 64          # LGPU_TG_FIFO_DEPTH indices (128 B)
WIDTH_DEFAULT = 2        # LGPU_TG_WIDTH_DEFAULT points/cycle (Q8.4)
ARENA_FLAGS = 0x1 | 0x2 | 0x4  # no-allocate|evict-first|read-once
OFF_STATS = 0x2200000
MAX_POINTS = 4225
MAX_INDICES = 24576
MESA_TESS = "/Local/chenpeng/mesa-lgpu/src/gallium/auxiliary/tessellator"

fails = []


def check(name, cond, extra=""):
    print(("check ok: " if cond else "GATE FAIL: ") + name +
          ((" (%s)" % extra) if extra else ""))
    if not cond:
        fails.append(name)


def fb(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


FACTOR_SETS = [
    (1, 1, 1, 1, 1, 1),
    (2, 2, 2, 2, 2, 2),
    (4, 3, 5, 2, 6, 3),
    (16, 16, 16, 16, 16, 16),
    (64, 64, 64, 64, 64, 64),
    (63, 63, 63, 63, 63, 63),
    (2.5, 3.7, 1.5, 63.5, 5.25, 0.5),
    (1.0000153, 4, 4, 4, 1, 1),
    (0, 4, 4, 4, 4, 4),          # culled
    (-1, 4, 4, 4, 4, 4),         # culled
    (math.nan, 4, 4, 4, 4, 4),   # culled
    (4, 4, 4, 4, 0, 0),          # inner clamped
    (100, 0.5, 65, 2, 1, 64),    # clamped over-range
    (7, 1, 7, 1, 7, 1),
]


def jobs():
    out = []
    for dom in range(3):
        for spacing in range(4):
            for outp in range(4):
                for f in FACTOR_SETS:
                    out.append((dom, spacing, outp, [fb(x) for x in f]))
    return out


def run_oracle(run_dir, job_list):
    os.makedirs(run_dir, exist_ok=True)
    refd = os.path.join(run_dir, "tg_refd")
    subprocess.run(
        ["g++", "-O2", "-I" + MESA_TESS, "-I/Local/chenpeng/mesa-lgpu/src",
         os.path.join(os.path.dirname(os.path.abspath(__file__)),
                      "tg_refd.cpp"),
         os.path.join(MESA_TESS, "tessellator.cpp"), "-o", refd],
        check=True, capture_output=True, text=True)
    inp = "".join("%d %d %d %s\n" % (d, s, o, " ".join("%08x" % x for x in f))
                  for d, s, o, f in job_list)
    r = subprocess.run([refd], input=inp, capture_output=True, text=True,
                       check=True, timeout=300)
    lines = r.stdout.splitlines()
    assert len(lines) == 2 * len(job_list), (len(lines), len(job_list))
    oracle = []
    for i in range(len(job_list)):
        npts, nidx = (int(x) for x in lines[2 * i].split())
        words = [int(x, 16) for x in lines[2 * i + 1].split()]
        assert len(words) == 2 * npts + nidx, (i, len(words), npts, nidx)
        oracle.append((npts, nidx, words[:2 * npts], words[2 * npts:]))
    return oracle


class Tg:
    def __init__(self, run_dir, blocks):
        os.makedirs(run_dir, exist_ok=True)
        self.gpu_path = os.path.join(run_dir, "gpu_space.bin")
        self.reg_path = os.path.join(run_dir, "regfile.bin")
        for p, s in ((self.gpu_path, GPU_SIZE), (self.reg_path, REG_SIZE)):
            with open(p, "wb") as f:
                f.truncate(s)
        self.regf = open(self.reg_path, "r+b")
        self.reg = mmap.mmap(self.regf.fileno(), REG_SIZE)
        struct.pack_into("<II", self.reg, 0, 0x4C475055, 0x00010000)
        self.gpuf = open(self.gpu_path, "r+b")
        self.gpu = mmap.mmap(self.gpuf.fileno(), GPU_SIZE)
        # Q_TG ring header: magic, version, n_entries, entry_size,
        # head, tail.
        struct.pack_into("<IIIIII", self.gpu, OFF_Q_TG, 0x52494E47,
                         0x00010000, RING_N, 128, 0, 0)
        self.gpu.flush()
        self.head = 0
        self.proc = subprocess.Popen(
            [os.path.join(blocks, "bin/lgpu_tg"), self.gpu_path,
             self.reg_path, "0"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.wait_status(1)

    def status(self):
        return struct.unpack_from("<I", self.reg,
                                  R_BLOCK_DB + 8 * BLK_TG + 4)[0]

    def wait_status(self, seq, timeout=60):
        t0 = time.time()
        while time.time() - t0 < timeout:
            if self.status() == seq:
                return
            if self.proc.poll() is not None:
                raise SystemExit("GATE FAIL: lgpu_tg exited %d, status "
                                 "0x%x waiting seq %d" %
                                 (self.proc.returncode, self.status(), seq))
            time.sleep(0.001)
        raise SystemExit("GATE FAIL: timeout waiting TG status %d (at %d)"
                         % (seq, self.status()))

    def post(self, seq, dom, spacing, outp, factors,
             points_cap=MAX_POINTS, indices_cap=MAX_INDICES,
             arena_base=OFF_INDICES, append_off=0, arena_cap=None,
             arena_flags=ARENA_FLAGS, width=0):
        # Arena form (ADR-0017): indices_off is the append
        # offset within the arena (indices); the descriptor
        # carries base/capacity/cache policy. Default arena is
        # exactly the append window at OFF_INDICES, so the
        # 672-job differential reads back where it always did.
        if arena_cap is None:
            arena_cap = append_off + indices_cap
        req = struct.pack(
            "<IIIIII6IQIIQIIQQII6I", 1, seq, dom, spacing, outp, width,
            *factors, OFF_POINTS, points_cap, 0,
            append_off, indices_cap, 0, OFF_RESULT,
            arena_base, arena_cap, arena_flags, *([0] * 6))
        assert len(req) == 128
        slot = OFF_Q_TG + 64 + (self.head % RING_N) * 128
        self.gpu[slot:slot + 128] = req
        self.gpu.flush()
        self.head += 1
        struct.pack_into("<I", self.gpu, OFF_Q_TG + 16, self.head)
        self.gpu.flush()
        struct.pack_into("<I", self.reg, R_BLOCK_DB + 8 * BLK_TG, seq)
        self.reg.flush()
        self.wait_status(seq)
        (magic, rseq, status, npts, nidx, arena_next, written,
         flushes, rwidth, pbeats, ibeats,
         cycles) = struct.unpack_from("<IIIIIIIIIIII", self.gpu,
                                      OFF_RESULT)
        return (magic, rseq, status, npts, nidx, arena_next, written,
                flushes, rwidth, pbeats, ibeats, cycles)

    def read_points(self, n):
        return list(struct.unpack_from("<%dI" % (2 * n), self.gpu,
                                       OFF_POINTS))

    def read_indices(self, n, arena_base=OFF_INDICES, append_off=0):
        return list(struct.unpack_from(
            "<%dH" % n, self.gpu, arena_base + append_off * 2))

    def close(self):
        self.proc.terminate()
        try:
            out, _ = self.proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            out, _ = self.proc.communicate()
        print(out, end="")


def pa_sequential_read(tg, arena_base, patches):
    """PA-side sequential reader form (ADR-0017): consume the
    arena strictly in append order, one staging-FIFO-sized
    chunk at a time with the next chunk's address prefetched
    (computable ahead from the factor-derived counts) while
    the current chunk forms primitives. Read-once: each index
    is consumed exactly once, in order. Binning is global at
    PA as in the existing tile flow, so the form reports
    per-patch primitive counts (the binning input), not a
    per-tile split. patches: [(append_off, n_indices,
    output_prim)]. Returns (stream, prim_counts, chunk_addrs).
    This is the consumption contract in checker form; there is
    no separate PA block to exercise yet."""
    arity = {0: 1, 1: 2, 2: 3, 3: 3}  # point/line/tri-cw/tri-ccw
    stream, prim_counts, chunk_addrs = [], [], []
    # Prefetch lookahead: chunk addresses for the whole draw
    # are known before consumption starts (monotonic append).
    plan = []
    for append_off, nidx, _ in patches:
        off = append_off
        while off < append_off + nidx:
            take = min(FIFO_DEPTH, append_off + nidx - off)
            plan.append((off, take))
            off += take
    for i, (off, take) in enumerate(plan):
        chunk_addrs.append(arena_base + off * 2)
        if i + 1 < len(plan):
            _prefetch_addr = arena_base + plan[i + 1][0] * 2
        stream += tg.read_indices(take, arena_base, off)
    for _, nidx, outp in patches:
        assert nidx % arity[outp] == 0, (nidx, outp)
        prim_counts.append(nidx // arity[outp])
    return stream, prim_counts, chunk_addrs


def main():
    run_dir, blocks = sys.argv[1], sys.argv[2]
    job_list = jobs()
    oracle = run_oracle(run_dir, job_list)
    tg = Tg(run_dir, blocks)
    seq = 100
    consumed = 0  # non-BAD_REQ jobs, for the stats counter
    maxpts = maxidx = 0
    # Q8.4: the full differential at each width 1/2/4, plus the
    # width-0 request form (must resolve to the default).
    for width in (1, 2, 4, 0):
        eff = width or WIDTH_DEFAULT
        bad = 0
        for (dom, spacing, outp, factors), (npts, nidx, pts, idx) in \
                zip(job_list, oracle):
            seq += 1
            (magic, rseq, status, rnpts, rnidx, arena_next, written,
             flushes, rwidth, pbeats, ibeats,
             cycles) = tg.post(seq, dom, spacing, outp, factors,
                               width=width)
            consumed += status != 1
            exp_pb = (npts + eff - 1) // eff
            exp_ib = (nidx + 6 * eff - 1) // (6 * eff)
            ok = (magic == 0x54475231 and rseq == seq and status == 0 and
                  rnpts == npts and rnidx == nidx and
                  arena_next == nidx and written == nidx and
                  flushes == (nidx + FIFO_DEPTH - 1) // FIFO_DEPTH and
                  rwidth == eff and pbeats == exp_pb and
                  ibeats == exp_ib and
                  cycles == max(exp_pb, exp_ib) and
                  tg.read_points(npts) == pts and
                  tg.read_indices(nidx) == idx)
            maxpts = max(maxpts, npts)
            maxidx = max(maxidx, nidx)
            if not ok:
                bad += 1
                if bad <= 5:
                    print("job mismatch width=%d dom=%d spacing=%d "
                          "out=%d factors=%s status=%d counts %d/%d vs "
                          "oracle %d/%d beats %d/%d cycles %d" %
                          (width, dom, spacing, outp,
                           ["%08x" % x for x in factors], status, rnpts,
                           rnidx, npts, nidx, pbeats, ibeats, cycles))
        check("tg differential bit-exact at width %d%s" %
              (eff, " (width-0 default form)" if width == 0 else ""),
              bad == 0, "%d jobs, max %d points / %d indices, %d bad" %
              (len(job_list), maxpts, maxidx, bad))

    # Protocol: bad domain completes with BAD_REQ.
    seq += 1
    _, _, status, *_ = tg.post(seq, 7, 0, 3, [fb(4)] * 6)
    check("bad domain -> BAD_REQ, completion posted", status == 1,
          "status=%d" % status)

    # Protocol (Q8.4): width outside {0,1,2,4} -> BAD_REQ.
    for bad_width in (3, 5, 0xFFFFFFFF):
        seq += 1
        _, _, status, *_ = tg.post(seq, 0, 0, 3, [fb(4)] * 6,
                                   width=bad_width)
        check("bad width %d -> BAD_REQ" % bad_width, status == 1,
              "status=%d" % status)

    # Protocol: capacity below generation -> OVERFLOW, sentinel
    # past the capacity untouched.
    sentinel = b"\xa5" * 64
    tg.gpu[OFF_POINTS + 10 * 8:OFF_POINTS + 10 * 8 + 64] = sentinel
    tg.gpu[OFF_INDICES + 10 * 2:OFF_INDICES + 10 * 2 + 64] = sentinel
    tg.gpu.flush()
    seq += 1
    (_, _, status, npts, nidx, arena_next, written,
     flushes, *_) = tg.post(seq, 0, 0, 3, [fb(16)] * 6,
                        points_cap=10, indices_cap=10)
    consumed += status != 1
    check("small capacity -> OVERFLOW with full counts",
          status == 2 and npts == 289 and nidx == 1536 and
          written == 10 and arena_next == 10 and flushes == 1,
          "status=%d counts=%d/%d written=%d next=%d flushes=%d" %
          (status, npts, nidx, written, arena_next, flushes))
    check("no write past capacity (sentinel)",
          bytes(tg.gpu[OFF_POINTS + 80:OFF_POINTS + 144]) == sentinel and
          bytes(tg.gpu[OFF_INDICES + 20:OFF_INDICES + 84]) == sentinel)

    # --- Q8.2 arena: multi-patch draw, monotonic append. The
    # arena is sized from the factor-derived count sum (the
    # oracle counts stand in for the firmware's factor sums);
    # each patch's append offset is base + sum of prior counts,
    # known before any patch runs.
    draw = [(0, 0, 3, [fb(x) for x in (4, 4, 4, 4, 4, 4)]),
            (1, 3, 2, [fb(x) for x in (8, 8, 8, 8, 8, 8)]),
            (0, 2, 3, [fb(x) for x in (2.5, 3.7, 1.5, 9, 5.25, 3)]),
            (0, 0, 3, [fb(x) for x in (0, 4, 4, 4, 4, 4)]),  # culled
            (2, 0, 1, [fb(4), fb(16)] + [fb(1)] * 4),
            (0, 1, 0, [fb(7)] * 6)]
    draw_oracle = run_oracle(run_dir, draw)
    arena_cap = sum(o[1] for o in draw_oracle)
    sentinel = b"\xa5" * 64
    tg.gpu[OFF_ARENA + arena_cap * 2:
           OFF_ARENA + arena_cap * 2 + 64] = sentinel
    tg.gpu.flush()
    append_off = 0
    chain_ok = True
    patches = []
    for (dom, spacing, outp, factors), (npts, nidx, pts, idx) in \
            zip(draw, draw_oracle):
        seq += 1
        (_, _, status, rnpts, rnidx, arena_next, written,
         flushes, *_) = tg.post(seq, dom, spacing, outp, factors,
                            indices_cap=nidx, arena_base=OFF_ARENA,
                            append_off=append_off, arena_cap=arena_cap)
        consumed += status != 1
        ok = (status == 0 and rnpts == npts and rnidx == nidx and
              written == nidx and
              arena_next == append_off + nidx and
              flushes == (nidx + FIFO_DEPTH - 1) // FIFO_DEPTH and
              tg.read_points(npts) == pts and
              tg.read_indices(nidx, OFF_ARENA, append_off) == idx)
        if not ok:
            chain_ok = False
            print("arena patch mismatch dom=%d out=%d off=%d "
                  "status=%d counts %d/%d vs oracle %d/%d next=%d" %
                  (dom, outp, append_off, status, rnpts, rnidx,
                   npts, nidx, arena_next))
        patches.append((append_off, nidx, outp))
        append_off = arena_next
    check("multi-patch draw monotonic arena append, arena_next chain",
          chain_ok and append_off == arena_cap,
          "%d patches, arena %d indices, final next %d" %
          (len(draw), arena_cap, append_off))
    check("no write past arena (sentinel)",
          bytes(tg.gpu[OFF_ARENA + arena_cap * 2:
                       OFF_ARENA + arena_cap * 2 + 64]) == sentinel)

    # PA sequential read-back of the whole draw.
    stream, prim_counts, chunk_addrs = pa_sequential_read(
        tg, OFF_ARENA, patches)
    oracle_stream = [i for o in draw_oracle for i in o[3]]
    arity = {0: 1, 1: 2, 2: 3, 3: 3}
    check("PA sequential read-back equals oracle stream",
          stream == oracle_stream and
          prim_counts == [o[1] // arity[d[2]]
                          for d, o in zip(draw, draw_oracle)] and
          "%d indices, prims %s, %d chunks" %
          (len(stream), prim_counts, len(chunk_addrs)))
    check("PA chunk addresses sequential (prefetch-computable)",
          all(b > a for a, b in zip(chunk_addrs, chunk_addrs[1:])) and
          chunk_addrs[0] == OFF_ARENA,
          "first 0x%x last 0x%x" %
          (chunk_addrs[0], chunk_addrs[-1]))

    # --- Staging-FIFO boundaries: tail-only (54), exact depth
    # (64), crossing with tail (96 = 64+32), exact multiple
    # (384 = 6x64), culled zero, overflow tail (cap 65 of 96).
    fifo_cases = [
        ("tail-only 54", (0, 0, 3, [fb(3)] * 6), None, 54, 1),
        ("exact depth 64", (2, 0, 1, [fb(1), fb(32)] + [fb(1)] * 4),
         None, 64, 1),
        ("crossing 96", (0, 0, 3, [fb(4)] * 6), None, 96, 2),
        ("exact multiple 384", (0, 0, 3, [fb(8)] * 6), None, 384, 6),
        ("culled 0", (0, 0, 3, [fb(0)] + [fb(4)] * 5), None, 0, 0),
        ("overflow tail cap65", (0, 0, 3, [fb(4)] * 6), 65, 65, 2),
    ]
    fifo_oracle = run_oracle(run_dir, [c[1] for c in fifo_cases])
    for (name, job, cap, exp_written, exp_flushes), o in \
            zip(fifo_cases, fifo_oracle):
        dom, spacing, outp, factors = job
        indices_cap = o[1] if cap is None else cap
        tg.gpu[OFF_ARENA + indices_cap * 2:
               OFF_ARENA + indices_cap * 2 + 64] = sentinel
        tg.gpu.flush()
        seq += 1
        (_, _, status, _, nidx, arena_next, written,
         flushes, *_) = tg.post(seq, dom, spacing, outp, factors,
                            indices_cap=indices_cap,
                            arena_base=OFF_ARENA, append_off=0,
                            arena_cap=indices_cap)
        consumed += status != 1
        exp_status = 2 if cap is not None else 0
        check("FIFO boundary %s" % name,
              status == exp_status and nidx == o[1] and
              written == exp_written and arena_next == exp_written and
              flushes == exp_flushes and
              tg.read_indices(written, OFF_ARENA, 0) == o[3][:written] and
              bytes(tg.gpu[OFF_ARENA + indices_cap * 2:
                           OFF_ARENA + indices_cap * 2 + 64]) == sentinel,
              "status=%d nidx=%d written=%d flushes=%d" %
              (status, nidx, written, flushes))

    # --- Arena protocol: append window outside the arena and
    # bad cache policy are BAD_REQ, nothing written, append
    # point unchanged in the result.
    tg.gpu[OFF_ARENA:OFF_ARENA + 64] = sentinel
    tg.gpu.flush()
    bad_cases = [
        ("window past arena end",
         dict(indices_cap=96, arena_base=OFF_ARENA, append_off=50,
              arena_cap=100)),
        ("append offset past arena",
         dict(indices_cap=0, arena_base=OFF_ARENA, append_off=101,
              arena_cap=100)),
        ("missing evict-first policy",
         dict(indices_cap=96, arena_base=OFF_ARENA, append_off=0,
              arena_cap=96, arena_flags=0x1 | 0x4)),
        ("unknown policy bit",
         dict(indices_cap=96, arena_base=OFF_ARENA, append_off=0,
              arena_cap=96, arena_flags=ARENA_FLAGS | 0x8)),
    ]
    for name, kw in bad_cases:
        seq += 1
        (_, _, status, _, _, arena_next, written,
         flushes, *_) = tg.post(seq, 0, 0, 3, [fb(4)] * 6, **kw)
        check("arena BAD_REQ: %s" % name,
              status == 1 and written == 0 and flushes == 0 and
              arena_next == kw["append_off"] and
              bytes(tg.gpu[OFF_ARENA:OFF_ARENA + 64]) == sentinel,
              "status=%d next=%d written=%d" %
              (status, arena_next, written))

    # Stats: requests consumed = every non-BAD_REQ job (BAD_REQ
    # jobs are errors, not consumed requests).
    reqs = struct.unpack_from("<Q", tg.gpu,
                              OFF_STATS + 128 * BLK_TG)[0]
    check("stats request counter", reqs == consumed,
          "reqs=%d consumed=%d" % (reqs, consumed))
    tg.close()
    if fails:
        print("TG GATE FAILED:", fails)
        return 1
    print("TG GATE PASSED (%d jobs)" % len(job_list))
    return 0


if __name__ == "__main__":
    sys.exit(main())
